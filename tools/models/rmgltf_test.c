/*
 * rmgltf_test.c: offline test of the glTF replacement loader (gl_rmgltf.c) against the MDX/MD2 loader (gl_rmload.c). No game, no
 * window, no GL context: the two loaders are linked with stubs for the import table (ri) and read loose files.
 *
 * Build:  build-opt.cmd gltftest       (opt.mak target; writes build-opt\gltftest\rmgltf_test.exe)
 *
 *   rmgltf_test compare GAMEDIR GAME MODEL.mdx FILE.glb       what differs between the original and the replacement
 *   rmgltf_test fuzz    GAMEDIR GAME MODEL.mdx FILE.glb N     truncations, byte flips and random edits of FILE.glb: no crash allowed
 *   rmgltf_test load    GAMEDIR GAME MODEL.mdx FILE.glb       only load (prints the loader's message if it is rejected)
 *   rmgltf_test skel DIR [PALETTE]                               generated skeletal models (mkskel_test.py output in DIR): CPU pose vs the
 *                                                                 independently computed values, malformed ones rejected
 *   rmgltf_test skelanim DIR                                      the animation layer on the generated gun (mkskel_test.py): requests vs expected poses, a free-running
 *                                                                 fire plays forwards on every shot, a loop plays through its loop point
 *   rmgltf_test tan DIR                                           design 22.3: tangents of generated models (mktan_test.py output in DIR)
 *   rmgltf_test skelfuzz DIR MODEL.mdx NFRAMES N                  truncations, byte flips and garbage of a generated model: no crash allowed
 *   rmgltf_test digest  GAMEDIR GAME LIST.txt LOG.txt OVERLAY [OVERLAY_RANK BASE_RANK]
 *                                                                 runs r_modeldigest (gl_mdigest.c) over the models of LIST.txt; files are
 *                                                                 looked up in OVERLAY first (where X.glb lives), then GAMEDIR/GAME. The ranks
 *                                                                 stand for ri.FS_FileGamedir (default 0 and 0): a replacement from a
 *                                                                 lower-ranked directory than its original is ignored, as in the game
 *
 * GAMEDIR/GAME/MODEL.mdx is read as a loose file. Output is text on stdout. Nothing here goes into the game.
 */
#include <time.h>
#include <stdarg.h>
#include "gl_local.h"
#include "gl_rmodel.h"
#include "../../src/engine/client/cl_animcore.h"
#include <psapi.h>
#include <windows.h>

static size_t PrivateBytes (void)
{
	PROCESS_MEMORY_COUNTERS	pmc;

	pmc.cb = sizeof(pmc);
	K32GetProcessMemoryInfo (GetCurrentProcess (), &pmc, sizeof(pmc));
	return pmc.PagefileUsage;
}

#define NUMVERTEXNORMALS	162
float	r_avertexnormals[NUMVERTEXNORMALS][3] = {
#include "anorms.h"
};

refimport_t	ri;
static char	g_gamedir[512];
static int	g_quiet;

void *Hunk_Alloc (int size) { return calloc (1, size); }

void Com_sprintf (char *dest, int size, char *fmt, ...)
{
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (dest, size, fmt, ap);
	va_end (ap);
	dest[size - 1] = 0;
}

static void Stub_Con_Printf (int level, char *fmt, ...)
{
	va_list	ap;

	if (g_quiet)
		return;
	va_start (ap, fmt);
	printf ("  [%s] ", level == PRINT_DEVELOPER ? "dev" : "con");
	vprintf (fmt, ap);
	va_end (ap);
}

static void Stub_Sys_Error (int level, char *fmt, ...)
{
	va_list	ap;

	va_start (ap, fmt);
	printf ("Sys_Error: ");
	vprintf (fmt, ap);
	va_end (ap);
	exit (3);
}

static int LoadWhole (const char *path, void **buf)
{
	FILE	*f = fopen (path, "rb");
	long	len;

	if (!f)
		return -1;
	fseek (f, 0, SEEK_END);
	len = ftell (f);
	fseek (f, 0, SEEK_SET);
	if (buf)
	{
		*buf = malloc (len + 1);
		if (fread (*buf, 1, len, f) != (size_t)len)
		{
			fclose (f);
			return -1;
		}
	}
	fclose (f);
	return (int)len;
}

static char		g_overlay[512];
static int		g_overlay_rank, g_base_rank;

// the overlay directory first, then the game directory: what ri.FS_LoadFile / FS_FileGamedir stand for in the digest command
static int Stub_FindFile (char *name, char *path, size_t size)
{
	FILE	*f;

	if (g_overlay[0])
	{
		_snprintf (path, size, "%s/%s", g_overlay, name);
		f = fopen (path, "rb");
		if (f)
		{
			fclose (f);
			return g_overlay_rank;
		}
	}
	_snprintf (path, size, "%s/%s", g_gamedir, name);
	f = fopen (path, "rb");
	if (f)
	{
		fclose (f);
		return g_base_rank;
	}
	return -1;
}

static int Stub_LoadFile (char *name, void **buf)
{
	char	path[1024];

	if (Stub_FindFile (name, path, sizeof(path)) < 0)
	{
		if (buf)
			*buf = NULL;
		return -1;
	}
	return LoadWhole (path, buf);
}

static int Stub_FileGamedir (char *name)
{
	char	path[1024];

	return Stub_FindFile (name, path, sizeof(path));
}

static char	*Stub_Gamedir (void) { return g_gamedir; }
static void	(*g_cmd) (void);
static void Stub_AddCommand (char *name, void (*fn)(void)) { g_cmd = fn; }
static void Stub_RemoveCommand (char *name) { }
static char	*g_argv[8];
static int	g_argc;
static int	Stub_Argc (void) { return g_argc; }
static char	*Stub_Argv (int i) { return g_argv[i]; }

void Mdl_TestInit (void) { }
void Mdl_TestShutdown (void) { }
void Mdl_DigestInit (void);

static cvar_t	cv_one;

static cvar_t *Stub_Cvar_Get (char *name, char *value, int flags)
{
	cv_one.value = (float)atof (value);
	return &cv_one;
}

static void Stub_FreeFile (void *buf) { free (buf); }
static int Stub_Rank (char *name) { return 0; }

//=============================================================================

static unsigned FloatOrder (float f)
{
	unsigned	u;

	memcpy (&u, &f, 4);
	return (u & 0x80000000u) ? ~u : (u | 0x80000000u);
}

static unsigned UlpDist (float a, float b)
{
	unsigned	x = FloatOrder (a), y = FloatOrder (b);

	return x > y ? x - y : y - x;
}

typedef struct
{
	double		maxabs;
	unsigned	maxulp;
	long		n, exact;
} stat_t;

static void StatAdd (stat_t *s, float a, float b)
{
	double		d = fabs ((double)a - (double)b);
	unsigned	u = UlpDist (a, b);

	s->n++;
	if (u == 0)
		s->exact++;
	if (d > s->maxabs)
		s->maxabs = d;
	if (u > s->maxulp)
		s->maxulp = u;
}

static void StatPrint (const char *what, const stat_t *s)
{
	printf ("  %-44s %ld values, %ld bit-exact (%.4f%%), max |diff| %.3g, max %u ulp\n", what, s->n, s->exact,
		s->n ? 100.0 * s->exact / s->n : 100.0, s->maxabs, s->maxulp);
}

// position of an original pose vertex in frame f: the decode GL_LerpVerts_SameFrame does at backlerp 0
static void OrigPos (const rmodel_t *o, int f, int pv, float *out)
{
	const rm_frame_t	*fr = &o->frames[f];
	const dtrivertx_t	*v = &o->vframes[(size_t)f * o->num_poseverts + pv];
	int					k;

	for (k = 0; k < 3; k++)
		out[k] = v->v[k] * fr->scale[k] + fr->translate[k];
}

// a skeletal replacement against the original it replaces: per game frame, the distance from every posed replacement vertex to the nearest
// vertex of the original's pose of that frame (and the other way round: coverage); the clips were fitted to the original's motion
static int SkelCompare (const rmodel_t *o, const rmodel_t *g)
{
	int		f, i, j, n = g->num_poseverts, m = o->num_poseverts, bad = 0;
	double	worst_g = 0, sum_g = 0, worst_o = 0, sum_o = 0, worst_frame_g = 0;
	long	cnt_g = 0, cnt_o = 0;
	int		worst_f = 0;
	float	mats[RM_MAX_JOINTS * 12];
	float	*gp = (float *)malloc ((size_t)n * 3 * sizeof(float)), *op = (float *)malloc ((size_t)m * 3 * sizeof(float));

	if (g->skel)
		printf ("  skeletal replacement: %d vertices (original %d pose vertices), %d joints, %d clips, %d frame ranges, %d palette(s)\n", n, m,
			g->skel->num_joints, g->skel->num_clips, g->skel->num_ranges, g->skel->num_palettes);
	else
		printf ("  morph replacement, compared by nearest vertex: %d vertices (original %d pose vertices)\n", n, m);
	for (f = 0; f < o->num_frames; f++)
	{
		double	fw = 0;

		if (g->skel)
		{
			RM_SkelPose (g->skel, f, f, 0, 1, mats);
			for (i = 0; i < n; i++)
				RM_SkelSkinVert (&g->skel->verts[i], mats, gp + i * 3, NULL);
		}
		else
			memcpy (gp, g->fpos + (size_t)f * n * 3, (size_t)n * 3 * sizeof(float));		// design 20.5: a baked .mdx whose vertices are in another order
		for (j = 0; j < m; j++)
			OrigPos (o, f, j, op + j * 3);
		for (i = 0; i < n; i++)
		{
			double	best = 1e30;

			for (j = 0; j < m; j++)
			{
				double	dx = gp[i * 3] - op[j * 3], dy = gp[i * 3 + 1] - op[j * 3 + 1], dz = gp[i * 3 + 2] - op[j * 3 + 2], d = dx * dx + dy * dy + dz * dz;

				if (d < best)
					best = d;
			}
			best = sqrt (best);
			sum_g += best;
			cnt_g++;
			if (best > worst_g) worst_g = best;
			if (best > fw) fw = best;
		}
		if (getenv ("KP_VERBOSE"))
			printf ("    frame %d: worst %.3f\n", f, fw);
		if (fw > worst_frame_g)
		{
			worst_frame_g = fw;
			worst_f = f;
		}
		for (j = 0; j < m; j++)
		{
			double	best = 1e30;

			for (i = 0; i < n; i++)
			{
				double	dx = gp[i * 3] - op[j * 3], dy = gp[i * 3 + 1] - op[j * 3 + 1], dz = gp[i * 3 + 2] - op[j * 3 + 2], d = dx * dx + dy * dy + dz * dz;

				if (d < best)
					best = d;
			}
			best = sqrt (best);
			sum_o += best;
			cnt_o++;
			if (best > worst_o) worst_o = best;
		}
	}
	printf ("  replacement vertex -> nearest original vertex, all %d frames: mean %.4f, worst %.4f units (worst frame %d)\n", o->num_frames, sum_g / cnt_g, worst_g, worst_f);
	printf ("  original vertex -> nearest replacement vertex: mean %.4f, worst %.4f units\n", sum_o / cnt_o, worst_o);
	if (worst_g > 1.0 || worst_o > 1.0)
		bad++;
	// cull boxes: the replacement's box of a frame must contain the original's posed vertices (within 0.5 unit)
	{
		int		out = 0;

		for (f = 0; f < o->num_frames; f++)
			for (j = 0; j < m; j++)
			{
				float	p[3];
				int		k;

				OrigPos (o, f, j, p);
				for (k = 0; k < 3; k++)
					if (p[k] < g->frames[f].mins[k] - 0.5f || p[k] > g->frames[f].maxs[k] + 0.5f)
						out++;
			}
		printf ("  original vertices outside the replacement's cull box of their frame (by more than 0.5): %d\n", out);
		if (out)
			bad++;
	}
	free (gp);
	free (op);
	return bad;
}

static int Compare (const rmodel_t *o, const rmodel_t *g)
{
	int			bad = 0, f, i, k;
	stat_t		sp = {0}, sl = {0}, ss = {0}, sv = {0};
	long		nrm_same = 0, nrm_n = 0, st_same = 0;
	int			tri_same = 0, tri_obj_same = 1;

	printf ("  counts            original / replacement\n");
	printf ("    frames          %d / %d\n", o->num_frames, g->num_frames);
	printf ("    render verts    %d / %d\n", o->num_verts, g->num_verts);
	printf ("    pose verts      %d / %d  (replacement: one per render vertex)\n", o->num_poseverts, g->num_poseverts);
	printf ("    triangles       %d / %d\n", o->num_indexes / 3, g->num_indexes / 3);
	printf ("    meshes          %d / %d\n", o->num_meshes, g->num_meshes);
	printf ("    emitters        %d / %d\n", o->num_emitters, g->num_emitters);
	if (o->num_frames != g->num_frames) bad++;
	if (o->num_verts != g->num_verts) bad++;
	if (o->num_indexes != g->num_indexes) bad++;
	if (o->num_meshes != g->num_meshes) bad++;
	if (o->num_emitters != g->num_emitters) bad++;
	if (bad)
		return bad;

	// triangle lists in draw order: indices, objects
	tri_same = !memcmp (o->indexes, g->indexes, (size_t)o->num_indexes * sizeof(unsigned short));
	for (i = 0; i < o->num_meshes; i++)
		if (o->meshes[i].object != g->meshes[i].object || o->meshes[i].first_index != g->meshes[i].first_index
			|| o->meshes[i].num_indexes != g->meshes[i].num_indexes)
			tri_obj_same = 0;
	printf ("  index list in draw order identical: %s;  mesh (object, first, count) identical: %s\n", tri_same ? "yes" : "NO", tri_obj_same ? "yes" : "NO");
	if (!tri_same) bad++;
	if (!tri_obj_same) bad++;

	// texcoords
	for (i = 0; i < o->num_verts; i++)
		if (!memcmp (o->verts[i].st, g->verts[i].st, 8))
			st_same++;
	printf ("  texcoords bit-identical: %ld of %d render vertices\n", st_same, o->num_verts);
	if (st_same != o->num_verts) bad++;

	// positions and normal indices of every render vertex in every frame
	for (f = 0; f < o->num_frames; f++)
		for (i = 0; i < o->num_verts; i++)
		{
			float		op[3];
			const float	*gp = g->fpos + ((size_t)f * g->num_poseverts + i) * 3;

			OrigPos (o, f, o->verts[i].posevert, op);
			for (k = 0; k < 3; k++)
				StatAdd (&sp, op[k], gp[k]);
			nrm_n++;
			if (o->vframes[(size_t)f * o->num_poseverts + o->verts[i].posevert].lightnormalindex == g->vframes[(size_t)f * g->num_poseverts + i].lightnormalindex)
				nrm_same++;
		}
	StatPrint ("positions, every vertex and frame (Q8 decode)", &sp);
	printf ("  normal index equal: %ld of %ld (%.4f%%)\n", nrm_same, nrm_n, 100.0 * nrm_same / nrm_n);
	if (nrm_same != nrm_n) bad++;

	// the pose the draw code computes: same-frame (backlerp 0) and lerp, as GL_LerpVerts_SameFrame / GL_LerpVerts do it,
	// against RM_PoseFloat's arithmetic (same expressions with the scale factors)
	{
		const float	delta[3] = { 1.5f, -2.0f, 0.5f };

		for (f = 0; f < o->num_frames; f++)
		{
			int					of = f > 0 ? f - 1 : 0;
			const rm_frame_t	*fr = &o->frames[f], *ofr = &o->frames[of];
			float				back = 0.35f, front = 1.0f - back, move[3], frontv[3], backv[3], move0[3];

			for (k = 0; k < 3; k++)
			{
				move[k] = delta[k] + ofr->translate[k];
				move[k] = back * move[k] + front * fr->translate[k];
				move0[k] = 0.0f * (0.0f + ofr->translate[k]) + 1.0f * fr->translate[k];		// backlerp 0, no delta
				frontv[k] = front * fr->scale[k];
				backv[k] = back * ofr->scale[k];
			}
			for (i = 0; i < o->num_verts; i++)
			{
				const dtrivertx_t	*v = &o->vframes[(size_t)f * o->num_poseverts + o->verts[i].posevert];
				const dtrivertx_t	*ov = &o->vframes[(size_t)of * o->num_poseverts + o->verts[i].posevert];
				const float			*cur = g->fpos + ((size_t)f * g->num_poseverts + i) * 3;
				const float			*old = g->fpos + ((size_t)of * g->num_poseverts + i) * 3;

				for (k = 0; k < 3; k++)
				{
					float	a = v->v[k] * frontv[k] + ov->v[k] * backv[k] + move[k];
					float	b = cur[k] * front + old[k] * back + (back * delta[k]);
					float	c = v->v[k] * fr->scale[k] + move0[k];
					float	d = cur[k] * 1.0f + 0.0f;

					StatAdd (&sl, a, b);
					StatAdd (&ss, c, d);
				}
			}
		}
		StatPrint ("pose, lerp 0.35 with a move delta (s_lerped)", &sl);
		StatPrint ("pose, same frame (s_lerped)", &ss);
	}

	// frame bounds (the cull box): the original's is the quantisation range, the replacement's the tight box
	{
		int		outside = 0;

		for (f = 0; f < o->num_frames; f++)
			for (k = 0; k < 3; k++)
			{
				if (g->frames[f].mins[k] < o->frames[f].mins[k] - 1e-3 || g->frames[f].maxs[k] > o->frames[f].maxs[k] + 1e-3)
					outside++;
				StatAdd (&sv, g->frames[f].mins[k], o->frames[f].mins[k]);
			}
		printf ("  cull boxes: replacement box exceeds the original's in %d of %d frame axes\n", outside, o->num_frames * 3);
	}

	// emitters: the chosen vertex follows the original's pose vertex through every frame
	for (i = 0; i < o->num_emitters; i++)
	{
		const rm_emitter_t	*oe = &o->emitters[i], *ge = &g->emitters[i];
		int					nc = oe->kind == 1 ? 3 : 1;
		stat_t				se = {0};

		for (f = 0; f < o->num_frames; f++)
			for (k = 0; k < nc; k++)
			{
				float	op[3];
				int		c;

				OrigPos (o, f, oe->posevert[k], op);
				for (c = 0; c < 3; c++)
					StatAdd (&se, op[c], g->fpos[((size_t)f * g->num_poseverts + ge->posevert[k]) * 3 + c]);
			}
		printf ("  emitter %d (entry %d, kind %d, define %d): original pose vertex %d -> replacement vertex %d, frame-0 distance %.6f\n",
			i, oe->entry, oe->kind, oe->define, oe->posevert[0], ge->posevert[0], ge->attach_dist);
		StatPrint ("    emitter position, every frame", &se);
		if (oe->entry != ge->entry || oe->define != ge->define || oe->hidemask != ge->hidemask || oe->kind != ge->kind
			|| memcmp (oe->framemask, ge->framemask, 128))
		{
			printf ("    emitter definition / mask / hidemask DIFFERS\n");
			bad++;
		}
		if (se.maxabs > 1e-3)
			bad++;
	}
	if (sp.maxabs > 1e-3)
		bad++;
	{
		rm_gltfcmp_t	c;
		int				cb = RM_GltfCompare (o, g, &c);

		printf ("  RM_GltfCompare (digest / modeltest): %d failed; layout hash %016I64x / %016I64x; normals %ld/%ld; shadow_z %ld/%ld equal; max position diff %.3g, emitters %.3g, attach %.4f\n",
			cb, c.layout_o, c.layout_g, c.norm_same, c.norm_n, c.shadowz_same, c.shadowz_n, c.max_pos, c.max_emit, c.max_attach);
		if (cb)
			bad++;
	}
	return bad;
}

//=============================================================================
// fuzz

static unsigned	rng_state = 12345;
static unsigned Rnd (void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state >> 8; }

static void FuzzOne (const rmodel_t *o, const byte *buf, int len, int *accepted)
{
	rm_arena_t	arena;
	rm_error_t	err;
	rmodel_t	*g;

	RM_ArenaInit (&arena, 0);
	arena.sizing = (int)(Rnd () & 1);
	g = RM_LoadGltf (&arena, "fuzz", o, buf, len, 0, &err);
	if (g)
		(*accepted)++;
	RM_ArenaFree (&arena);
}

static void Fuzz (const rmodel_t *o, const byte *glb, int len, int iters)
{
	int		i, accepted = 0, total = 0, j;
	byte	*b = (byte *)malloc (len + 16);
	int		jsonlen = 0, binstart = 0;
	size_t	mem0;

	memcpy (&jsonlen, glb + 12, 4);
	binstart = 20 + jsonlen + 8;
	printf ("  GLB: %d bytes, JSON chunk %d bytes, BIN chunk from %d\n", len, jsonlen, binstart);
	g_quiet = 1;

	// every truncation length near the structure, then a stride over the rest
	for (i = 0; i <= len; i += (i < 80 || (i > 20 + jsonlen - 40 && i < binstart + 40)) ? 1 : (len / 400 + 1))
	{
		FuzzOne (o, glb, i, &accepted);
		total++;
	}
	printf ("  truncations: %d tried, %d accepted (only the full file should be)\n", total, accepted);

	accepted = 0;
	total = 0;
	mem0 = PrivateBytes ();
	for (i = 0; i < iters; i++)
	{
		int		nflip = 1 + Rnd () % 8;

		memcpy (b, glb, len);
		for (j = 0; j < nflip; j++)
		{
			// bias towards the JSON chunk (structure) and the start of BIN
			int		where = (Rnd () % 3) ? 12 + (int)(Rnd () % (unsigned)(jsonlen + 16)) : (int)(Rnd () % (unsigned)len);

			if (where >= len)
				where = len - 1;
			switch (Rnd () % 3)
			{
			case 0: b[where] ^= (byte)(1u << (Rnd () % 8)); break;
			case 1: b[where] = (byte)Rnd (); break;
			default: b[where] = (byte)(b[where] + 1); break;
			}
		}
		FuzzOne (o, b, len, &accepted);
		total++;
	}
	printf ("  byte flips: %d files tried, %d still accepted (flips in unused bytes or harmless values), no crash; process memory %+.1f KB over the run\n", total, accepted, ((double)PrivateBytes () - (double)mem0) / 1024.0);

	// random garbage, with and without a valid GLB header in front
	accepted = 0;
	for (i = 0; i < 200; i++)
	{
		int	n = 20 + (int)(Rnd () % 4000);

		for (j = 0; j < n; j++)
			b[j] = (byte)Rnd ();
		if (i & 1)
			memcpy (b, glb, 20);
		FuzzOne (o, b, n < len ? n : len, &accepted);
	}
	printf ("  garbage: 200 files tried, %d accepted, no crash\n", accepted);
	free (b);
	g_quiet = 0;
}


//=============================================================================
// skeletal replacements: generated models (tools/models/mkskel_test.py) loaded through the real loader, the CPU pose checked against the
// positions and normals the generator computed independently

typedef struct
{
	int		frame, old, same, nv;
	float	back;
	float	*bind, *pos, *nrm;		// [nv][3]
}	spose_t;

static rmodel_t *SynthOrig (int nf, int emit, const float *emitpos)
{
	rmodel_t	*o = (rmodel_t *)calloc (1, sizeof(rmodel_t));
	int			f;

	o->source = RM_SRC_MD2;
	o->num_frames = nf;
	if (emit)
	{
		o->num_poseverts = 1;
		o->frames = (rm_frame_t *)calloc (nf, sizeof(rm_frame_t));
		o->vframes = (dtrivertx_t *)calloc (nf, sizeof(dtrivertx_t));
		for (f = 0; f < nf; f++)
		{
			o->frames[f].scale[0] = o->frames[f].scale[1] = o->frames[f].scale[2] = 1;
			memcpy (o->frames[f].translate, emitpos + f * 3, 3 * sizeof(float));
		}
		o->num_emitterdefs = 1;
		o->emitterdefs = (sfxdef_t *)calloc (1, sizeof(sfxdef_t));
		o->num_emitters = 1;
		o->emitters = (rm_emitter_t *)calloc (1, sizeof(rm_emitter_t));
		memset (o->emitters[0].framemask, 0xff, sizeof(o->emitters[0].framemask));
	}
	return o;
}

static int SkelPaletteCheck (const rmodel_t *g, int P)
{
	const rm_skel_t	*sk = g->skel;
	int				m, i, bad = 0;

	for (m = 0; m < sk->num_palettes; m++)
		if (sk->pal_count[m] < 1 || sk->pal_count[m] > P)
		{
			printf ("    palette %d has %d joints (limit %d)\n", m, sk->pal_count[m], P);
			bad++;
		}
	for (m = 0; m < g->num_meshes; m++)
		for (i = 0; i < g->meshes[m].num_indexes; i++)
		{
			const rm_skinvert_t	*v = &sk->verts[g->indexes[g->meshes[m].first_index + i]];
			int					k;

			if (v->palette != g->meshes[m].palette)
			{
				bad++;
				continue;
			}
			for (k = 0; k < 4; k++)
				if (v->w[k] && (v->lj[k] >= sk->pal_count[v->palette] || sk->pal_joints[sk->pal_first[v->palette] + v->lj[k]] != v->gj[k]))
					bad++;
		}
	return bad;
}

static void SkelStubs (const char *dir)
{
	Com_sprintf (g_gamedir, sizeof(g_gamedir), "%s", dir);
	Com_sprintf (g_overlay, sizeof(g_overlay), "%s", dir);
	ri.Con_Printf = Stub_Con_Printf;
	ri.Sys_Error = Stub_Sys_Error;
	ri.Cvar_Get = Stub_Cvar_Get;
	ri.FS_FreeFile = Stub_FreeFile;
	ri.FS_LoadFile = Stub_LoadFile;
	ri.FS_FileGamedir = Stub_FileGamedir;
}

static int SkelBad (const char *dir, const char *line, const char *name, int nf)
{
	char		glbpath[1024], sub[256];
	void		*gb = NULL;
	int			gl, i, rc = 0;
	rm_arena_t	a;
	rm_error_t	err;
	rmodel_t	*o, *g;
	const char	*p = strstr (line, name);

	sub[0] = 0;
	p += strlen (name);
	while (*p == ' ') p++;
	while (*p >= '0' && *p <= '9') p++;
	while (*p == ' ') p++;
	strncpy (sub, p, sizeof(sub) - 1);
	for (i = (int)strlen (sub) - 1; i >= 0 && (sub[i] == '\n' || sub[i] == '\r' || sub[i] == ' '); i--)
		sub[i] = 0;
	Com_sprintf (glbpath, sizeof(glbpath), "%s/%.*s.glb", dir, (int)strlen (name) - 4, name);
	gl = LoadWhole (glbpath, &gb);
	if (gl <= 0)
	{
		printf ("  FAIL %s: can't read\n", name);
		return 1;
	}
	o = SynthOrig (nf, 0, NULL);
	RM_ArenaInit (&a, 0);
	g_quiet = 1;
	g = RM_LoadGltf (&a, name, o, (const byte *)gb, gl, 0, &err);
	g_quiet = 0;
	if (g)
	{
		printf ("  FAIL %-34s accepted, must be rejected\n", name);
		rc = 1;
	}
	else if (!err.drop_msg[0] || (sub[0] && !strstr (err.drop_msg, sub)))
	{
		printf ("  FAIL %-34s rejected with an unexpected message: %s (wanted '%s')\n", name, err.drop_msg, sub);
		rc = 1;
	}
	else
		printf ("  ok   %-34s rejected: %s\n", name, err.drop_msg);
	RM_ArenaFree (&a);
	free (gb);
	free (o);
	return rc;
}

static int SkelGood (const char *dir, FILE *f, const char *name, int nf, int np)
{
	char		line[4096], glbpath[1024];
	spose_t		*poses = (spose_t *)calloc (np, sizeof(spose_t));
	float		*emitpos = (float *)calloc (nf * 3, sizeof(float)), ebind[3] = {0, 0, 0};
	int			have_emit = 0, i, nvx, gl, rc = 0;
	void		*gb = NULL;
	rm_arena_t	a, sa;
	rm_error_t	err;
	rmodel_t	*o, *g;
	double		maxpos = 0, maxnrm = 0;
	int			unmatched = 0, ppos = 0;

	for (i = 0; i < np; i++)
	{
		spose_t	*p = &poses[i];
		char	how[32];
		int		cap = 0;

		if (!fgets (line, sizeof(line), f) || sscanf (line, "pose %d %d %f %d %31s", &p->frame, &p->old, &p->back, &p->same, how) != 5)
		{
			printf ("  bad expect file at pose %d of %s\n", i, name);
			return 1;
		}
		for (;;)
		{
			long	pos = ftell (f);
			float	v[9];

			if (!fgets (line, sizeof(line), f))
				break;
			if (strncmp (line, "v ", 2))
			{
				fseek (f, pos, SEEK_SET);
				break;
			}
			if (sscanf (line + 2, "%f %f %f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8) != 9)
				return 1;
			if (p->nv == cap)
			{
				cap = cap ? cap * 2 : 64;
				p->bind = (float *)realloc (p->bind, cap * 3 * sizeof(float));
				p->pos = (float *)realloc (p->pos, cap * 3 * sizeof(float));
				p->nrm = (float *)realloc (p->nrm, cap * 3 * sizeof(float));
			}
			memcpy (p->bind + p->nv * 3, v, 12);
			memcpy (p->pos + p->nv * 3, v + 3, 12);
			memcpy (p->nrm + p->nv * 3, v + 6, 12);
			p->nv++;
		}
	}
	for (;;)
	{
		long	pos = ftell (f);
		int		fr;
		float	e[3];

		if (!fgets (line, sizeof(line), f))
			break;
		if (!strncmp (line, "emitter ", 8))
		{
			sscanf (line + 8, "%f %f %f", ebind, ebind + 1, ebind + 2);
			have_emit = 1;
		}
		else if (!strncmp (line, "emitpos ", 8))
		{
			if (sscanf (line + 8, "%d %f %f %f", &fr, e, e + 1, e + 2) == 4 && fr >= 0 && fr < nf)
				memcpy (emitpos + fr * 3, e, 12);
		}
		else
		{
			fseek (f, pos, SEEK_SET);
			break;
		}
	}
	Com_sprintf (glbpath, sizeof(glbpath), "%s/%.*s.glb", dir, (int)strlen (name) - 4, name);
	gl = LoadWhole (glbpath, &gb);
	if (gl <= 0)
	{
		printf ("  FAIL %s: can't read %s\n", name, glbpath);
		return 1;
	}
	o = SynthOrig (nf, have_emit, emitpos);
	RM_ArenaInit (&a, 0);
	{
		clock_t	t0 = clock ();

		g = RM_LoadGltf (&a, name, o, (const byte *)gb, gl, 1, &err);
		printf ("  %s: load %.2f ms, %u bytes\n", name, 1000.0 * (clock () - t0) / CLOCKS_PER_SEC, (unsigned)a.total);
	}
	if (!g || !g->skel)
	{
		printf ("  FAIL %s: rejected: %s\n", name, g ? "no skeleton" : err.drop_msg);
		return 1;
	}
	RM_ArenaInit (&sa, 0);
	sa.sizing = 1;
	{
		rm_error_t	serr;
		rmodel_t	*sg = RM_LoadGltf (&sa, name, o, (const byte *)gb, gl, 0, &serr);

		if (!sg || sa.total != a.total)
		{
			printf ("  FAIL %s: sizing pass %u bytes, real pass %u\n", name, (unsigned)sa.total, (unsigned)a.total);
			rc = 1;
		}
	}
	RM_ArenaFree (&sa);
	nvx = g->num_poseverts;
	printf ("    %d vertices (%d in the file's list), %d triangles, %d joints, %d palette(s), %d meshes, %d clips, %d frame ranges\n", nvx,
		poses[0].nv, g->num_indexes / 3, g->skel->num_joints, g->skel->num_palettes, g->num_meshes, g->skel->num_clips, g->skel->num_ranges);
	{
		int	pb = SkelPaletteCheck (g, RM_PaletteSize ());

		if (pb)
		{
			printf ("  FAIL %s: palette data inconsistent (%d)\n", name, pb);
			rc = 1;
		}
	}
	for (i = 0; i < np; i++)
	{
		spose_t	*p = &poses[i];
		float	mats[RM_MAX_JOINTS * 12];
		int		v, j, pm = 0, pu = 0;
		double	pmax = 0, nmax = 0;

		RM_SkelPose (g->skel, p->frame, p->old, p->back, p->same, mats);
		for (v = 0; v < nvx; v++)
		{
			float	pos[3], nrm[3], l;
			int		k, hit = -1;

			RM_SkelSkinVert (&g->skel->verts[v], mats, pos, nrm);
			l = (float)sqrt (nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
			for (k = 0; k < 3; k++)
				nrm[k] /= l;
			for (j = 0; j < p->nv; j++)
			{
				const float	*b = p->bind + j * 3;

				if (fabs (b[0] - g->skel->verts[v].pos[0]) < 1e-4 && fabs (b[1] - g->skel->verts[v].pos[1]) < 1e-4 && fabs (b[2] - g->skel->verts[v].pos[2]) < 1e-4)
				{
					hit = j;
					break;
				}
			}
			if (hit < 0)
			{
				pu++;
				continue;
			}
			for (k = 0; k < 3; k++)
			{
				double	d = fabs ((double)pos[k] - p->pos[hit * 3 + k]), dn = fabs ((double)nrm[k] - p->nrm[hit * 3 + k]);

				if (d > pmax) pmax = d;
				if (dn > nmax) nmax = dn;
			}
			pm++;
		}
		printf ("    pose frame %d old %d back %.3g same %d: %d vertices checked, %d without an expected row, max position error %.3g, normal %.3g\n",
			p->frame, p->old, p->back, p->same, pm, pu, pmax, nmax);
		if (pmax > maxpos) maxpos = pmax;
		if (nmax > maxnrm) maxnrm = nmax;
		unmatched += pu;
		ppos += pm;
	}
	if (unmatched || maxpos > 3e-4 || maxnrm > 2e-3 || !ppos)
	{
		printf ("  FAIL %s: max position error %.3g, normal %.3g, %d vertices without expected values\n", name, maxpos, maxnrm, unmatched);
		rc = 1;
	}
	else
		printf ("  ok   %s: %d vertex poses, max position error %.3g, normal %.3g\n", name, ppos, maxpos, maxnrm);
	{
		// the cost of one pose (what every drawn entity pays per frame): continuous time between neighbours, and a blend of two poses
		float	mats[RM_MAX_JOINTS * 12];
		LARGE_INTEGER	t0, t1, fq;
		int		n, reps = 20000;
		double	us_cont, us_blend;

		QueryPerformanceFrequency (&fq);
		QueryPerformanceCounter (&t0);
		for (n = 0; n < reps; n++)
			RM_SkelPose (g->skel, 3 + (n & 1), 2 + (n & 1), 0.5f, 0, mats);
		QueryPerformanceCounter (&t1);
		us_cont = 1e6 * (double)(t1.QuadPart - t0.QuadPart) / fq.QuadPart / reps;
		QueryPerformanceCounter (&t0);
		for (n = 0; n < reps; n++)
			RM_SkelPose (g->skel, 1 + (n & 1), nf - 1, 0.5f, 0, mats);
		QueryPerformanceCounter (&t1);
		us_blend = 1e6 * (double)(t1.QuadPart - t0.QuadPart) / fq.QuadPart / reps;
		printf ("    pose cost, %d joints: %.2f us continuous (one clip sample), %.2f us blended (two samples)\n", g->skel->num_joints, us_cont, us_blend);
	}
	if (have_emit)
	{
		const rm_emitter_t	*e = &g->emitters[0];
		const float			*b = g->skel->verts[e->posevert[0]].pos;
		double				d = fabs (b[0] - ebind[0]) + fabs (b[1] - ebind[1]) + fabs (b[2] - ebind[2]);

		if (g->num_emitters != 1 || d > 1e-3)
		{
			printf ("  FAIL %s: emitter attached to the wrong vertex (bind distance %.3g, %d emitters)\n", name, d, g->num_emitters);
			rc = 1;
		}
		else
			printf ("  ok   %s: emitter on the expected vertex, attach distance %.5f\n", name, e->attach_dist);
	}
	RM_ArenaFree (&a);
	free (gb);
	for (i = 0; i < np; i++)
	{
		free (poses[i].bind); free (poses[i].pos); free (poses[i].nrm);
	}
	free (poses);
	free (emitpos);
	return rc;
}

static int SkelTest (const char *dir, int palette)
{
	char		path[1024], line[4096];
	FILE		*f;
	int			nfail = 0, ngood = 0, nbad = 0;

	SkelStubs (dir);
	rm_palette_size_override = palette;
	Com_sprintf (path, sizeof(path), "%s/expect.txt", dir);
	f = fopen (path, "rb");
	if (!f)
	{
		printf ("can't read %s\n", path);
		return 2;
	}
	printf ("skeletal test: palette size %d\n", RM_PaletteSize ());
	for (;;)
	{
		char	kind[16], name[256];
		int		nf = 0, np = 0;

		if (!fgets (line, sizeof(line), f))
			break;
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
			continue;
		if (sscanf (line, "%15s %255s %d %d", kind, name, &nf, &np) < 3)
			continue;
		if (!strcmp (kind, "bad"))
		{
			nbad++;
			nfail += SkelBad (dir, line, name, nf);
		}
		else if (!strcmp (kind, "good"))
		{
			ngood++;
			nfail += SkelGood (dir, f, name, nf, np);
		}
	}
	fclose (f);
	printf ("skeletal test: %d good models, %d malformed models, %d failures\n", ngood, nbad, nfail);
	return nfail ? 1 : 0;
}

// skelfuzz DIR MODEL.mdx NFRAMES N: damaged copies of a generated model: no crash, whatever the verdict
static int SkelFuzz (const char *dir, const char *name, int nf, int iters)
{
	char		glbpath[1024];
	void		*gb = NULL;
	int			gl;
	rmodel_t	*o;

	SkelStubs (dir);
	Com_sprintf (glbpath, sizeof(glbpath), "%s/%.*s.glb", dir, (int)strlen (name) - 4, name);
	gl = LoadWhole (glbpath, &gb);
	if (gl <= 0)
	{
		printf ("can't read %s\n", glbpath);
		return 2;
	}
	o = SynthOrig (nf, 0, NULL);
	Fuzz (o, (const byte *)gb, gl, iters);
	return 0;
}

// ---- the animation layer on a skeletal model (design section 13, stage A1): poses of requests against the generator's expected values, and the
// tracker's request stream of a Tommy-gun-like fire: `free` plays the fire clip forwards on every shot, where the plain frame lerp plays 5 -> 4 backwards
static int SkelAnimTest (const char *dir)
{
	char		path[1024], line[4096], name[256], msg[200];
	FILE		*f;
	int			nf = 0, rc = 0, nreq = 0, checks = 0, gl, i, k;
	void		*gb = NULL;
	rm_arena_t	a;
	rm_error_t	err;
	rmodel_t	*o, *g;
	float		mats[RM_MAX_JOINTS * 12];
	double		maxd = 0;

	SkelStubs (dir);
	Com_sprintf (path, sizeof(path), "%s/expect_anim.txt", dir);
	f = fopen (path, "rb");
	if (!f || !fgets (line, sizeof(line), f) || sscanf (line, "model %255s %d", name, &nf) != 2)
	{
		printf ("can't read %s\n", path);
		return 2;
	}
	Com_sprintf (path, sizeof(path), "%s/%.*s.glb", dir, (int)strlen (name) - 4, name);
	gl = LoadWhole (path, &gb);
	if (gl <= 0)
	{
		printf ("can't read %s\n", path);
		return 2;
	}
	o = SynthOrig (nf, 0, NULL);
	RM_ArenaInit (&a, 0);
	g = RM_LoadGltf (&a, name, o, (const byte *)gb, gl, 0, &err);
	if (!g || !g->skel)
	{
		printf ("  FAIL %s rejected: %s\n", name, g ? "no skeleton" : err.drop_msg);
		return 1;
	}
	if (RM_AnimAttach (g, name, msg, sizeof(msg)) != 1 || !g->anim || g->anim->num_states != 2)
	{
		printf ("  FAIL animation declaration of %s: %s\n", name, msg);
		return 1;
	}
	printf ("skeletal animation test: %s, %d joints, %d states\n", name, g->skel->num_joints, g->anim->num_states);

	// requests against the expected poses
	{
		ranim_req_t	rq;
		int			haveq = 0, nv = 0;
		float		exp[64][3];

		memset (&rq, 0, sizeof(rq));
		for (;;)
		{
			int		eof = !fgets (line, sizeof(line), f);

			if (eof || !strncmp (line, "req ", 4))
			{
				if (haveq)
				{
					RM_SkelPoseReq (g->skel, nf, &rq, mats);
					for (i = 0; i < nv && i < g->num_poseverts; i++)
					{
						float	p[3];

						RM_SkelSkinVert (&g->skel->verts[i], mats, p, NULL);
						for (k = 0; k < 3; k++)
						{
							double	d = fabs (p[k] - exp[i][k]);

							if (d > maxd)
								maxd = d;
						}
						checks++;
						if (fabs (p[0] - exp[i][0]) > 1e-4 || fabs (p[1] - exp[i][1]) > 1e-4 || fabs (p[2] - exp[i][2]) > 1e-4)
						{
							printf ("  FAIL request %d vertex %d: got (%g %g %g), expected (%g %g %g)\n", nreq, i, p[0], p[1], p[2], exp[i][0], exp[i][1], exp[i][2]);
							rc = 1;
						}
					}
				}
				if (eof)
					break;
				memset (&rq, 0, sizeof(rq));
				rq.blendmode = strstr (line, "linear") ? RANIM_BLEND_LINEAR : RANIM_BLEND_LOCAL;
				nv = 0;
				haveq = 1;
				nreq++;
			}
			else if (!strncmp (line, "sample ", 7))
			{
				ranim_sample_t	*s = &rq.samples[rq.num_samples++];
				float			ps;
				int				fi, co, fl;

				sscanf (line + 7, "%f %d %d %d %f", &ps, &fi, &co, &fl, &s->weight);
				s->pos = ps;
				s->first = (short)fi;
				s->count = (short)co;
				s->flags = fl ? RANIM_LOOP : 0;
			}
			else if (!strncmp (line, "v ", 2))
			{
				float	v[9];

				sscanf (line + 2, "%f %f %f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8);
				if (nv < 64)
					memcpy (exp[nv++], v + 3, 12);
			}
		}
	}
	printf ("  %d requests, %d vertex positions checked, largest difference %.2g\n", nreq, checks, maxd);

	// the stream: idle (through the loop point), the first shot, alternating 4 / 5, the release
	{
		static const int stream[] = { 38, 39, 40, 30, 31, 35, 5, 4, 5, 4, 5, 30, 31 };
		const int		n = sizeof(stream) / sizeof(stream[0]);
		const rm_skel_t	*sk = g->skel;
		int				idle_clip = -1, wrap_seen = 0, fire_obs = 0, legacy_back = 0, new_back = 0;
		cla_t			A;

		for (i = 0; i < sk->num_clips; i++)
			if (!_stricmp (sk->clips[i].name, "idle"))
				idle_clip = i;
		CLA_Clear (&A);
		for (i = 0; i < n; i++)
		{
			cla_obs_t	ob;
			int			sf = 100 + i, uk;
			float		xnew[11], xold[11];

			memset (&ob, 0, sizeof(ob));
			ob.serverframe = sf;
			ob.servertime = sf * 100;
			ob.frame_msec = 100;
			ob.frame = stream[i];
			ob.snap = 0;
			ob.identity = 1;
			ob.force_reset = 0;
			CLA_Observe (&A, g->anim, &ob);
			memset (xold, 0, sizeof(xold));
			for (uk = 0; uk <= 10; uk++)
			{
				ranim_req_t	rq;
				float		u = uk / 10.0f, p[3];

				CLA_Evaluate (&A, (sf - 1) * 100.0f + u * 100.0f, &rq);
				RM_SkelPoseReq (sk, nf, &rq, mats);
				RM_SkelSkinVert (&sk->verts[0], mats, p, NULL);				// vertex 0: bound to the root only; its x is the fire clip's slide
				xnew[uk] = p[0];
				if (i > 0)
				{
					float	lm[RM_MAX_JOINTS * 12];

					RM_SkelPose (sk, stream[i], stream[i - 1], 1.0f - u, 0, lm);
					RM_SkelSkinVert (&sk->verts[0], lm, p, NULL);
					xold[uk] = p[0];
				}
				// the loop wrap: 40 -> 30 runs on through the loop point (the idle clip at 1.05 s at u = 0.5); the plain lerp blends the poses of
				// frames 40 and 30 (clip times 1.0 and 0.0), which is not that
				if (i > 0 && stream[i] == 30 && stream[i - 1] == 40 && uk == 5)
				{
					float	ref[RM_MAX_JOINTS * 12], lerp[RM_MAX_JOINTS * 12], dmax = 0, dlerp = 0;

					RM_SkelPoseClip (sk, idle_clip, 1.05f, ref);
					RM_SkelPose (sk, 30, 40, 0.5f, 0, lerp);
					for (k = 0; k < sk->num_joints * 12; k++)
					{
						if (fabs (mats[k] - ref[k]) > dmax)
							dmax = (float)fabs (mats[k] - ref[k]);
						if (fabs (lerp[k] - ref[k]) > dlerp)
							dlerp = (float)fabs (lerp[k] - ref[k]);
					}
					checks++;
					if (dmax > 1e-5f || dlerp < 1e-3f)
					{
						printf ("  FAIL loop wrap: the request differs from the clip at 1.05 s by %g (must be 0), the plain lerp by %g (must be > 0)\n", dmax, dlerp);
						rc = 1;
					}
					wrap_seen = 1;
				}
			}
			if (A.cls == CLA_FREE)
			{
				// every shot plays the fire clip forwards: x = u (the scale is 1), the end of the cycle wraps to 0
				fire_obs++;
				for (uk = 0; uk < 10; uk++)
				{
					checks++;
					if (fabs (xnew[uk] - uk / 10.0f) > 1e-4)
					{
						printf ("  FAIL shot at server frame %d: x(%.1f) = %g, expected %.1f\n", sf, uk / 10.0f, xnew[uk], uk / 10.0f);
						rc = 1;
					}
				}
				if (xnew[10] > 1e-4f)
				{
					printf ("  FAIL shot at server frame %d: the cycle does not wrap to the start (x(1) = %g)\n", sf, xnew[10]);
					rc = 1;
				}
				// the plain frame lerp runs 5 -> 4 backwards
				if (stream[i] == 4 && xold[9] < xold[1])
					legacy_back++;
				if (xnew[9] < xnew[1])
					new_back++;
			}
		}
		printf ("  stream: %d fire observations; the plain frame lerp ran backwards %d times, the request %d times; loop wrap %s\n", fire_obs, legacy_back, new_back, wrap_seen ? "seen" : "NOT SEEN");
		if (!wrap_seen || new_back || fire_obs < 3 || !legacy_back)
			rc = 1;
	}
	fclose (f);
	printf ("skeletal animation test: %d checks, %s\n", checks, rc ? "FAILED" : "0 failures");
	return rc;
}

//=============================================================================

#include <direct.h>
#include "rmgltf_test_props.c"
#include "rmgltf_test_tan.c"

static void PutU32 (byte *p, unsigned v)
{
	p[0] = (byte)(v & 0xff);
	p[1] = (byte)((v >> 8) & 0xff);
	p[2] = (byte)((v >> 16) & 0xff);
	p[3] = (byte)((v >> 24) & 0xff);
}

static int HighpolyTest (void)
{
	const int nv = 70000, nidx = 6;
	byte md2[68 + 60 + 52 + 16];
	byte glcmds[16];
	dmdl_t hdr;
	byte *glb;
	char json[1024];
	int jlen, jpad, pos_bytes, nrm_bytes, uv_bytes, idx_bytes, bin_bytes, bin_pad, total_glb;
	byte *bin;
	rm_arena_t oa, ga, sa;
	rm_error_t err;
	rmodel_t *o, *g;
	int i, rc = 0;

	ri.Con_Printf = Stub_Con_Printf;
	ri.Sys_Error = Stub_Sys_Error;
	ri.Cvar_Get = Stub_Cvar_Get;
	ri.FS_FreeFile = Stub_FreeFile;
	ri.FS_FileGamedir = Stub_Rank;

	/* Minimal valid 1-frame 3-vert MD2 original in memory */
	memset(md2, 0, sizeof(md2));
	memset(&hdr, 0, sizeof(hdr));
	hdr.ident = IDALIASHEADER;
	hdr.version = ALIAS_VERSION;
	hdr.skinwidth = 8;
	hdr.skinheight = 8;
	hdr.framesize = 40 + 3 * sizeof(dtrivertx_t);
	hdr.num_xyz = 3;
	hdr.num_st = 3;
	hdr.num_tris = 1;
	hdr.num_glcmds = 11;
	hdr.num_frames = 1;
	hdr.ofs_frames = sizeof(dmdl_t);
	hdr.ofs_glcmds = hdr.ofs_frames + hdr.framesize;
	hdr.ofs_end = hdr.ofs_glcmds + 44;
	/* frames: scale (1,1,1) */
	{
		float sc[3] = { 1.0f, 1.0f, 1.0f };
		memcpy(md2, &hdr, sizeof(hdr));
		memcpy(md2 + hdr.ofs_frames, sc, 12);
	}
	/* glcmds: 1 triangle strip (3 verts + terminator) */
	{
		int cmds[11] = { 3, 0, 0, 0, 0, 0, 1, 0, 0, 2, 0 };
		memcpy(md2 + hdr.ofs_glcmds, cmds, 44);
	}
	(void)glcmds;

	RM_ArenaInit(&oa, 0);
	o = RM_Load(&oa, "models/test/highpoly.md2", md2, hdr.ofs_end, 0, &err);
	if (!o)
	{
		printf("highpoly: MD2 orig failed: %s\n", err.drop_msg);
		return 1;
	}

	pos_bytes = nv * 12;
	nrm_bytes = nv * 12;
	uv_bytes  = nv * 8;
	idx_bytes = nidx * 4;
	bin_bytes = pos_bytes + nrm_bytes + uv_bytes + idx_bytes;
	bin_pad   = (bin_bytes + 3) & ~3;

	jlen = sprintf(json,
		"{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
		"\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
		"\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,1]}}],"
		"\"buffers\":[{\"byteLength\":%d}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":%d},{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d},{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d},{\"buffer\":0,\"byteOffset\":%d,\"byteLength\":%d}],"
		"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[10,10,10]},"
		"{\"bufferView\":1,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"},"
		"{\"bufferView\":2,\"componentType\":5126,\"count\":%d,\"type\":\"VEC2\"},"
		"{\"bufferView\":3,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}]}",
		bin_bytes,
		pos_bytes, pos_bytes, nrm_bytes, pos_bytes + nrm_bytes, uv_bytes, pos_bytes + nrm_bytes + uv_bytes, idx_bytes,
		nv, nv, nv, nidx);
	jpad = (jlen + 3) & ~3;
	total_glb = 12 + 8 + jpad + 8 + bin_pad;
	glb = (byte *)calloc(1, (size_t)total_glb);
	PutU32(glb + 0, 0x46546C67u);
	PutU32(glb + 4, 2u);
	PutU32(glb + 8, (unsigned)total_glb);
	PutU32(glb + 12, (unsigned)jpad);
	PutU32(glb + 16, 0x4E4F534Au);
	memcpy(glb + 20, json, (size_t)jlen);
	for (i = jlen; i < jpad; i++)
		glb[20 + i] = ' ';
	PutU32(glb + 20 + jpad, (unsigned)bin_pad);
	PutU32(glb + 20 + jpad + 4, 0x004E4942u);
	bin = glb + 20 + jpad + 8;
	for (i = 0; i < nv; i++)
	{
		float *pos = (float *)(bin + i * 12);
		float *nrm = (float *)(bin + pos_bytes + i * 12);
		pos[0] = (float)(i % 10);
		pos[1] = (float)((i / 10) % 10);
		pos[2] = 0.0f;
		nrm[0] = 0.0f; nrm[1] = 0.0f; nrm[2] = 1.0f;
	}
	{
		unsigned int *ix = (unsigned int *)(bin + pos_bytes + nrm_bytes + uv_bytes);
		ix[0] = 0; ix[1] = 1; ix[2] = 2;
		ix[3] = 69997u; ix[4] = 69998u; ix[5] = 69999u;
	}

	rm_ext_limits = 0;
	RM_ArenaInit(&ga, 0);
	g = RM_LoadGltf(&ga, "models/test/highpoly.md2", o, glb, total_glb, 0, &err);
	if (g != NULL)
	{
		printf("highpoly: FAIL expected rejection when rm_ext_limits=0\n");
		rc++;
	}
	RM_ArenaFree(&ga);

	rm_ext_limits = 1;
	RM_ArenaInit(&ga, 0);
	g = RM_LoadGltf(&ga, "models/test/highpoly.md2", o, glb, total_glb, 1, &err);
	if (!g)
	{
		printf("highpoly: FAIL rejected with rm_ext_limits=1: %s\n", err.drop_msg);
		rc++;
	}
	else
	{
		if (g->num_verts != nv || g->num_poseverts != nv || g->num_indexes != nidx)
		{
			printf("highpoly: FAIL counts mismatch (%d, %d, %d)\n", g->num_verts, g->num_poseverts, g->num_indexes);
			rc++;
		}
		if (g->indexes[3] != 69997u || g->indexes[4] != 69999u || g->indexes[5] != 69998u || g->verts[69999].posevert != 69999u)
		{
			printf("highpoly: FAIL >65535 indices corrupted (%u,%u,%u,%u)\n", g->indexes[3], g->indexes[4], g->indexes[5], g->verts[69999].posevert);
			rc++;
		}
		RM_ArenaInit(&sa, 0);
		sa.sizing = 1;
		if (!RM_LoadGltf(&sa, "models/test/highpoly.md2", o, glb, total_glb, 0, &err) || sa.total != ga.total)
		{
			printf("highpoly: FAIL sizing mismatch (%u vs %u)\n", (unsigned)sa.total, (unsigned)ga.total);
			rc++;
		}
		RM_ArenaFree(&sa);
	}
	RM_ArenaFree(&ga);
	RM_ArenaFree(&oa);
	free(glb);
	printf("highpoly test: %s\n", rc ? "FAILED" : "OK (70k verts, 32-bit indices)");
	return rc ? 1 : 0;
}

int main (int argc, char **argv)
{
	char		path[1024];
	void		*obuf = NULL, *gbuf = NULL;
	int			olen, glen, rc = 0;
	rm_arena_t	oa, ga;
	rm_error_t	err;
	rmodel_t	*o, *g;
	const char	*cmd, *model;

	if (argc > 1 && !strcmp (argv[1], "highpoly"))
		return HighpolyTest ();
	if (argc > 2 && !strcmp (argv[1], "skel"))
		return SkelTest (argv[2], argc > 3 ? atoi (argv[3]) : 0);
	if (argc > 2 && !strcmp (argv[1], "tan"))
		return TanTest (argv[2]);
	if (argc > 4 && !strcmp (argv[1], "props"))
		return PropsTest (argv[2], argv[3], argv[4], argc > 5 ? atoi (argv[5]) : 20000);
	if (argc > 2 && !strcmp (argv[1], "skelanim"))
		return SkelAnimTest (argv[2]);
	if (argc > 5 && !strcmp (argv[1], "skelfuzz"))
		return SkelFuzz (argv[2], argv[3], atoi (argv[4]), atoi (argv[5]));
	if (argc < 6 && !(argc > 1 && !strcmp (argv[1], "digest")))
	{
		printf ("usage: rmgltf_test compare|fuzz|load GAMEDIR GAME MODEL.mdx FILE.glb [N]\n");
		return 2;
	}
	cmd = argv[1];
	if (!strcmp (cmd, "digest"))
	{
		Com_sprintf (g_gamedir, sizeof(g_gamedir), "%s/%s", argv[2], argv[3]);
		Com_sprintf (g_overlay, sizeof(g_overlay), "%s", argc > 6 ? argv[6] : "");
		g_overlay_rank = argc > 7 ? atoi (argv[7]) : 0;
		g_base_rank = argc > 8 ? atoi (argv[8]) : 0;
		ri.Con_Printf = Stub_Con_Printf;
		ri.Sys_Error = Stub_Sys_Error;
		ri.Cvar_Get = Stub_Cvar_Get;
		ri.FS_FreeFile = Stub_FreeFile;
		ri.FS_LoadFile = Stub_LoadFile;
		ri.FS_FileGamedir = Stub_FileGamedir;
		ri.FS_Gamedir = Stub_Gamedir;
		ri.Cmd_AddCommand = Stub_AddCommand;
		ri.Cmd_RemoveCommand = Stub_RemoveCommand;
		ri.Cmd_Argc = Stub_Argc;
		ri.Cmd_Argv = Stub_Argv;
		Mdl_DigestInit ();
		g_argv[0] = "r_modeldigest";
		g_argv[1] = argv[4];
		g_argv[2] = argv[5];
		g_argc = 3;
		g_cmd ();
		return 0;
	}
	model = argv[4];
	Com_sprintf (g_gamedir, sizeof(g_gamedir), "%s/%s", argv[2], argv[3]);
	ri.Con_Printf = Stub_Con_Printf;
	ri.Sys_Error = Stub_Sys_Error;
	ri.Cvar_Get = Stub_Cvar_Get;
	ri.FS_FreeFile = Stub_FreeFile;
	ri.FS_FileGamedir = Stub_Rank;
	if (getenv ("KP_OVERLAY"))
	{
		// sidecar files (X.frames) of the replacement are read from this directory (the install-like tree the glb came from)
		Com_sprintf (g_overlay, sizeof(g_overlay), "%s", getenv ("KP_OVERLAY"));
		ri.FS_LoadFile = Stub_LoadFile;
	}

	Com_sprintf (path, sizeof(path), "%s/%s", g_gamedir, model);
	olen = LoadWhole (path, &obuf);
	if (olen <= 0)
	{
		printf ("can't read %s\n", path);
		return 2;
	}
	glen = LoadWhole (argv[5], &gbuf);
	if (glen <= 0)
	{
		printf ("can't read %s\n", argv[5]);
		return 2;
	}
	RM_ArenaInit (&oa, 0);
	o = RM_Load (&oa, model, (const byte *)obuf, olen, 0, &err);
	if (!o)
	{
		printf ("original rejected: %s\n", err.drop_msg);
		return 2;
	}
	printf ("%s: original %s, %d frames, %d poseverts, %d emitters; replacement file %d bytes\n", model, o->source == RM_SRC_MDX ? "MDX" : "MD2",
		o->num_frames, o->num_poseverts, o->num_emitters, glen);

	if (!strcmp (cmd, "fuzz"))
	{
		Fuzz (o, (const byte *)gbuf, glen, argc > 6 ? atoi (argv[6]) : 2000);
		return 0;
	}

	RM_ArenaInit (&ga, 0);
	{
		clock_t	t0 = clock ();

		g = RM_LoadGltf (&ga, model, o, (const byte *)gbuf, glen, 1, &err);
		printf ("  load time %.1f ms, %u bytes in the arena\n", 1000.0 * (clock () - t0) / CLOCKS_PER_SEC, (unsigned)ga.total);
	}
	if (!g)
	{
		printf ("  REJECTED: %s\n", err.drop_msg);
		return 1;
	}
	if (!strcmp (cmd, "compare") || !strcmp (cmd, "near"))
	{
		rc = g->skel || !strcmp (cmd, "near") ? SkelCompare (o, g) : Compare (o, g);
		{
			rm_arena_t	sa;
			rm_error_t	serr;

			RM_ArenaInit (&sa, 0);
			sa.sizing = 1;
			if (!RM_LoadGltf (&sa, model, o, (const byte *)gbuf, glen, 0, &serr) || sa.total != ga.total)
			{
				printf ("  hunk sizing pass: %u bytes, real pass %u: MISMATCH\n", (unsigned)sa.total, (unsigned)ga.total);
				rc++;
			}
			else
				printf ("  hunk sizing pass predicts the real pass exactly (%u bytes)\n", (unsigned)ga.total);
			RM_ArenaFree (&sa);
		}
		printf ("  RESULT: %s (%d failed checks)\n", rc ? "DIFFERS" : "OK", rc);
	}
	return rc ? 1 : 0;
}
