/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
 * gl_mdigest.c: r_modeldigest, a development command.
 *
 *     r_modeldigest <listfile> [logfile]
 *
 * <listfile>: text file, one model name per line as the engine's file system knows it ("models/props/truck/1st.mdx"; blank
 * lines and lines starting with # are ignored). The import table has no directory listing, so tools/models/mdllist.py
 * makes the list from the install (loose files and .pak contents). A relative <listfile> is tried as given, then under the
 * game directory. <logfile> defaults to <gamedir>/kpmodeldigest.txt.
 *
 * For every model it prints one line: header counts, and hashes of what the draw code submits for frame 0: the triangle list
 * in draw order with texcoords, vertex indices and object numbers (the loader's rmodel_t, gl_rmload.c), and the sfx emitters
 * active in frame 0. The loader parses the file through the "hunk image" retail's loaders built (ofs_end
 * zero bytes overlaid with the copied sections at the same offsets; source bytes beyond the end of the file zero; reads beyond
 * the image zero), so a command list with no terminating 0 runs on into the next section, and one shorter than num_glcmds stops
 * at its 0. Each such case is a note on the model's line. The hash input: for every triangle, in GL's decomposition order of
 * the file's strips and fans, the words object, then for each of its 3 vertices the vertex index, the s bits and the t bits
 * (FNV-1a 64, little-endian words).
 *
 * Not disturbing the running game: nothing here touches the model table, the hunk, the image table or any GL state. Each
 * file is read with ri.FS_LoadFile, loaded into a malloc'd arena, hashed and freed. Skins are not registered.
 *
 * Deterministic: names are sorted and de-duplicated, the log has no times or paths, so the same build on the same files
 * gives an identical log. Logs describe game data: keep them out of the repository.
 */
#include "gl_local.h"
#include "gl_prof.h"
#include "gl_rmodel.h"

#define FNV_BASIS	UINT64_C(0xcbf29ce484222325)
#define FNV_PRIME	UINT64_C(0x100000001b3)

static void Dig_Bytes (uint64_t *h, const unsigned char *p, int n)
{
	while (n-- > 0)
	{
		*h ^= *p++;
		*h *= FNV_PRIME;
	}
}

static void Dig_Word (uint64_t *h, unsigned v)
{
	unsigned char	b[4];

	memcpy (b, &v, 4);		// little-endian x86, as the walker's hash
	Dig_Bytes (h, b, 4);
}

/*
 * One model, from the rmodel_t the loader builds (gl_rmload.c): the triangle list, the emitters and the counts come from the
 * arrays the draw path uses. One line, compared as text between builds.
 */
static void Mdl_DigestModel (FILE *log, const char *name, const unsigned char *file, int len)
{
	rm_arena_t			arena;
	rm_error_t			err;
	rmodel_t			*rm;
	uint64_t	geomhash = FNV_BASIS, emithash = FNV_BASIS, filehash = FNV_BASIS;
	int					i, j, k, mdx;
	int					groups = 0, strips = 0, fans = 0, verts = 0;
	int					emit_vert = 0, emit_muzzle = 0, emit_tri = 0;
	int					notes_bits;
	char				notes[200];

	RM_ArenaInit (&arena, 0);
	rm = RM_Load (&arena, name, file, len, 0, &err);
	if (!rm)
	{
		fprintf (log, "%s | %s\n", name, err.digest_msg);
		RM_ArenaFree (&arena);
		return;
	}
	mdx = rm->source == RM_SRC_MDX;

	groups = rm->report.groups - rm->report.dropped_groups;
	strips = rm->report.strips;
	fans = rm->report.fans;
	verts = rm->report.verts;
	for (i = 0; i < rm->num_meshes; i++)
	{
		const rm_mesh_t	*m = &rm->meshes[i];

		for (j = 0; j < m->num_indexes; j += 3)
		{
			Dig_Word (&geomhash, (unsigned)m->object);
			for (k = 0; k < 3; k++)
			{
				const rm_vert_t	*v = &rm->verts[rm->indexes[m->first_index + j + k]];
				unsigned		sb, tb;

				memcpy (&sb, &v->st[0], 4);
				memcpy (&tb, &v->st[1], 4);
				Dig_Word (&geomhash, (unsigned)v->posevert);
				Dig_Word (&geomhash, sb);
				Dig_Word (&geomhash, tb);
			}
		}
	}
	// sfx emitters active in frame 0 (bit 0x80 of framemask[0])
	for (i = 0; i < rm->num_emitters; i++)
	{
		const rm_emitter_t	*em = &rm->emitters[i];
		const sfxdef_t		*def = &rm->emitterdefs[em->define];

		if (!(em->framemask[0] & 0x80))
			continue;
		Dig_Word (&emithash, (unsigned)em->kind);
		Dig_Word (&emithash, (unsigned)em->src_vertex);
		Dig_Word (&emithash, (unsigned)em->define);
		for (k = 0; k < (int)(sizeof(sfxdef_t) / 4); k++)
			Dig_Word (&emithash, ((const unsigned *)def)[k]);
		if (em->kind == 0)
		{
			Dig_Word (&emithash, em->hidemask);
			if (def->type >= 99 && def->type <= 109)
				emit_muzzle++;
			else
				emit_vert++;
		}
		else
		{
			for (k = 0; k < 3; k++)
				Dig_Word (&emithash, (unsigned)em->posevert[k]);
			Dig_Word (&emithash, em->hidemask);
			emit_tri++;
		}
	}
	Dig_Bytes (&filehash, file, len);

	notes_bits = rm->report.notes;
	notes[0] = 0;
#define NOTE(cond, text)	do { if (cond) { if (notes[0]) strcat (notes, ","); strcat (notes, text); } } while (0)
	NOTE (rm->report.past_declared, "glcmds-no-0-within-num_glcmds");
	NOTE (rm->report.past_image, "glcmds-read-past-image");
	NOTE (rm->report.runaway, "glcmds-runaway");
	NOTE (rm->report.oob_index, "vertex-index-outside-num_xyz");
	NOTE (rm->report.oob_s_lerped, "vertex-index-outside-s_lerped");
	NOTE (notes_bits & RM_NOTE_MAXOBJ, "object>=num_subobjects");
	NOTE (notes_bits & RM_NOTE_OBJ32, "object>=32");
	NOTE (notes_bits & RM_NOTE_SHORTFILE, "section-beyond-file");
	NOTE (notes_bits & RM_NOTE_OUTSIDE, "section-beyond-ofs_end");
	NOTE (notes_bits & RM_NOTE_BADSECTION, "bad-section");
	NOTE (notes_bits & RM_NOTE_DEFINDEX, "sfx-define-index");
#undef NOTE

	fprintf (log, "%s | %s | file=%i ofs_end=%i xyz=%i %s=%i tris=%i frames=%i skins=%i glcmds=%i",
		name, mdx ? "mdx" : "md2", len, rm->hdr_ofs_end, rm->num_poseverts, mdx ? "objects" : "st",
		mdx ? rm->num_objects : rm->hdr_num_st, rm->hdr_num_tris, rm->num_frames, rm->hdr_num_skins, rm->hdr_num_glcmds);
	if (mdx)
		fprintf (log, " sfxdef=%i sfxent=%i", rm->hdr_num_sfxdefines, rm->hdr_num_sfxentries);
	fprintf (log, " | groups=%i strips=%i fans=%i drawn_tris=%i verts=%i maxobj=%i oob_idx=%i oob_lerp=%i",
		groups, strips, fans, rm->num_indexes / 3, verts, rm->maxobj, rm->report.oob_index, rm->report.oob_s_lerped);
	fprintf (log, " | emit=%i muzzle=%i tri_emit=%i | geom=%016" PRIx64 " emit=%016" PRIx64 " file=%016" PRIx64 " | notes=%s\n",
		emit_vert, emit_muzzle, emit_tri, geomhash, emithash, filehash, notes[0] ? notes : "-");

	// the resolved properties: with no .props file these are the values derived from the file
	{
		static char	pline[16384];

		RM_PropsResolve (rm, name, 0);
		RM_PropsFormat (rm, pline, sizeof(pline));
		fprintf (log, "%s | props | %s\n", name, pline);
		RM_PropsFree (rm);
	}

	// an animation declaration in the sidecar X.frames: a line with its tables. Models without one print nothing here.
	{
		char	amsg[160];
		int		ar = RM_AnimAttach (rm, name, amsg, sizeof(amsg));

		if (ar < 0)
			fprintf (log, "%s | anim | REJECTED | %s\n", name, amsg);
		else if (ar > 0)
		{
			const ranim_def_t	*d = rm->anim;
			int					i;

			fprintf (log, "%s | anim | hash=%08x states=%i blends=%i layers=%i blendmode=%s |", name, d->hash, d->num_states, d->num_blends, d->num_layers,
				d->blendmode == RANIM_BLEND_LINEAR ? "linear" : "local");
			for (i = 0; i < d->num_states; i++)
				fprintf (log, " %s:%i+%i%s%s", d->states[i].name, d->states[i].first, d->states[i].count, (d->states[i].flags & RANIM_LOOP) ? ":loop" : "",
					(d->states[i].flags & RANIM_FREE) ? ":free" : "");
			fprintf (log, " |");
			for (i = 0; i < d->num_layers; i++)
				fprintf (log, " %s:%s", d->layers[i].name, d->layers[i].control == RANIM_HOLD ? "hold" : "shot");
			fprintf (log, "\n");
			RM_AnimFree (rm);
		}
	}

	// a replacement X.glb: a second line compares it with the original just loaded (RM_GltfCompare). For an
	// unchanged mdx2gltf conversion the verdict is IDENTICAL: same triangles in draw order (layout hash: object, s, t), texcoords,
	// normal indices, shadow offsets, and positions within 1e-4 units of the original's decode (float rounding, ~2e-6 in practice)
	{
		int		glblen = 0, kind = 0;
		byte	*glb = RM_FindReplacement (name, &glblen, &kind);

		if (glb && kind == RM_REP_MD3)
		{
			// an X.md3 replacement: its counts, layout hash and emitters beside the original's;
			// with tags as emitter points: verts = the original's / the replacement's surface vertices, markers = its tag marker vertices
			rm_arena_t			marena;
			rmodel_t			*g;
			rm_gltfcmp_t		c;
			rm_error_t			gerr;
			uint64_t	mfile = FNV_BASIS;

			Dig_Bytes (&mfile, glb, glblen);
			RM_ArenaInit (&marena, 0);
			g = RM_LoadMd3 (&marena, name, rm, glb, glblen, 0, &gerr);
			if (!g)
				fprintf (log, "%s | md3 | file=%i md3file=%016" PRIx64 " | %s\n", name, glblen, mfile, gerr.digest_msg);
			else
			{
				int			e;
				float		attach = 0;
				rm_md3cmp_t	mc;

				RM_GltfCompare (rm, g, &c);			// (for the layout hashes only)
				RM_Md3Compare (rm, g, &mc);			// the round-trip comparison, per triangle corner in draw order: the verdict NEAR / DIFFERS
				for (e = 0; e < g->num_emitters; e++)
					if (g->emitters[e].attach_dist > attach)
						attach = g->emitters[e].attach_dist;
				fprintf (log, "%s | md3 | file=%i md3file=%016" PRIx64 " | frames=%i verts=%i/%i markers=%i tris=%i/%i meshes=%i/%i materials=%i emit=%i/%i | layout=%016" PRIx64 "/%016" PRIx64 " | smooth=%i attach=%.4f | maxpos=%.5f normals=%ld/%ld marker=%.5f | %s\n",
					name, glblen, mfile, g->num_frames, rm->num_verts, g->num_verts - g->num_markers, g->num_markers, rm->num_indexes / 3, g->num_indexes / 3, rm->num_meshes, g->num_meshes,
					g->num_materials, rm->num_emitters, g->num_emitters, c.layout_o, c.layout_g, g->smooth, attach, mc.max_pos, mc.norm_same, mc.norm_n, mc.max_marker,
					mc.is_near ? "NEAR" : "DIFFERS");
			}
			RM_ArenaFree (&marena);
			ri.FS_FreeFile (glb);
			glb = NULL;
		}
		if (glb)
		{
			rm_arena_t		garena;
			rmodel_t		*g;
			rm_gltfcmp_t	c;
			rm_error_t		gerr;
			uint64_t	gfile = FNV_BASIS;

			Dig_Bytes (&gfile, glb, glblen);
			RM_ArenaInit (&garena, 0);
			g = RM_LoadGltf (&garena, name, rm, glb, glblen, 0, &gerr);
			if (!g)
				fprintf (log, "%s | gltf | file=%i gltffile=%016" PRIx64 " | %s\n", name, glblen, gfile, gerr.digest_msg);
			else
			{
				int		bad = RM_GltfCompare (rm, g, &c);

				if (c.skeletal)
				{
					fprintf (log, "%s | gltf | file=%i gltffile=%016" PRIx64 " | skeletal frames=%i verts=%i/%i tris=%i/%i joints=%i clips=%i ranges=%i palettes=%i (<= %i joints) emit=%i/%i attach=%.4f | %s\n",
						name, glblen, gfile, g->num_frames, rm->num_verts, g->num_verts, rm->num_indexes / 3, g->num_indexes / 3, g->skel->num_joints, g->skel->num_clips,
						g->skel->num_ranges, g->skel->num_palettes, g->skel->max_palette, rm->num_emitters, g->num_emitters, c.max_attach, bad ? "DIFFERS" : "SKELETAL");
					RM_ArenaFree (&garena);
					ri.FS_FreeFile (glb);
					goto skeletal_done;
				}

				fprintf (log, "%s | gltf | file=%i gltffile=%016" PRIx64 " | frames=%i verts=%i/%i tris=%i/%i meshes=%i/%i emit=%i/%i | layout=%016" PRIx64 "/%016" PRIx64 " idx=%s | normals=%ld/%ld shadowz=%ld/%ld | maxpos=%.3g maxemit=%.3g attach=%.4f | %s\n",
					name, glblen, gfile, g->num_frames, rm->num_verts, g->num_verts, rm->num_indexes / 3, g->num_indexes / 3, rm->num_meshes, g->num_meshes,
					rm->num_emitters, g->num_emitters, c.layout_o, c.layout_g, c.same_indexes ? "same" : "differ", c.norm_same, c.norm_n, c.shadowz_same, c.shadowz_n,
					c.max_pos, c.max_emit, c.max_attach, bad ? "DIFFERS" : "IDENTICAL");
				{
					static char	pline[16384];

					RM_PropsResolve (g, name, 0);
					RM_PropsFormat (g, pline, sizeof(pline));
					fprintf (log, "%s | props gltf | %s\n", name, pline);
					RM_PropsFree (g);
				}
			}
			RM_ArenaFree (&garena);
			ri.FS_FreeFile (glb);
		}
	}
skeletal_done:
	RM_ArenaFree (&arena);
}

/*
 * The command.
 */
static int Dig_Compare (const void *a, const void *b)
{
	int	c = _stricmp (*(char *const *)a, *(char *const *)b);

	return c ? c : strcmp (*(char *const *)a, *(char *const *)b);
}

static void Mdl_Digest_f (void)
{
	char	path[MAX_OSPATH], *text, **names = NULL, *s, *e;
	FILE	*f, *log;
	long	flen;
	int		n = 0, i, nout = 0, nmiss = 0, count;

	if (ri.Cmd_Argc () < 2)
	{
		ri.Con_Printf (PRINT_ALL, "usage: r_modeldigest <listfile> [logfile]  (see tools/models/mdllist.py)\n");
		return;
	}
	f = fopen (ri.Cmd_Argv (1), "rb");
	if (!f)
	{
		Com_sprintf (path, sizeof(path), "%s/%s", ri.FS_Gamedir (), ri.Cmd_Argv (1));
		f = fopen (path, "rb");
	}
	if (!f)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeldigest: can't open %s\n", ri.Cmd_Argv (1));
		return;
	}
	fseek (f, 0, SEEK_END);
	flen = ftell (f);
	fseek (f, 0, SEEK_SET);
	text = flen < 0 ? NULL : (char *)malloc (flen + 1);
	if (!text || (long)fread (text, 1, flen, f) != flen)
	{
		fclose (f);
		free (text);
		ri.Con_Printf (PRINT_ALL, "r_modeldigest: can't read %s\n", ri.Cmd_Argv (1));
		return;
	}
	fclose (f);
	text[flen] = 0;

	count = 1;
	for (s = text; *s; s++)
		if (*s == '\n')
			count++;
	names = (char **)R_Malloc (count * sizeof(char *), "Mdl_Digest_f");
	for (s = text; *s; )
	{
		e = s;
		while (*e && *e != '\n')
			e++;
		if (*e)
			*e++ = 0;
		while (*s == ' ' || *s == '\t')
			s++;
		{
			char *t = s + strlen (s);

			while (t > s && (t[-1] == '\r' || t[-1] == ' ' || t[-1] == '\t'))
				*--t = 0;
		}
		if (*s && *s != '#')
			names[n++] = s;
		s = e;
	}
	qsort (names, n, sizeof(char *), Dig_Compare);

	if (ri.Cmd_Argc () > 2)
		Com_sprintf (path, sizeof(path), "%s", ri.Cmd_Argv (2));
	else
		Com_sprintf (path, sizeof(path), "%s/kpmodeldigest.txt", ri.FS_Gamedir ());
	log = fopen (path, "wb");
	if (!log)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeldigest: can't write %s\n", path);
		free (names);
		free (text);
		return;
	}
	fprintf (log, "# kpmodeldigest 1: per model, what the current draw code submits for frame 0\n");
	fprintf (log, "# geom = FNV-1a 64 over the drawn triangles (object, then index/s/t bits of 3 vertices each), emit = over the frame-0 sfx emitters, file = over the file bytes\n");

	for (i = 0; i < n; i++)
	{
		void	*buf = NULL;
		int		len;

		if (i && !strcmp (names[i], names[i - 1]))
			continue;
		len = ri.FS_LoadFile (names[i], &buf);
		if (len <= 0 || !buf)
		{
			fprintf (log, "%s | NOT FOUND\n", names[i]);
			nmiss++;
			continue;
		}
		Mdl_DigestModel (log, names[i], (const unsigned char *)buf, len);
		ri.FS_FreeFile (buf);
		nout++;
	}
	fclose (log);
	free (names);
	free (text);
	ri.Con_Printf (PRINT_ALL, "r_modeldigest: %i models, %i not found, written to %s\n", nout, nmiss, path);
}

void Mdl_DigestInit (void)
{
	ri.Cmd_AddCommand ("r_modeldigest", Mdl_Digest_f);
	Mdl_TestInit ();
}

void Mdl_DigestShutdown (void)
{
	ri.Cmd_RemoveCommand ("r_modeldigest");
	Mdl_TestShutdown ();
}
