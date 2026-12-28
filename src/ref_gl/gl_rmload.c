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
 * gl_rmload.c: MD2 / MDX loader producing rmodel_t.
 *
 * Retail's loaders Hunk_Alloc (ofs_end) and copy the sections of the file one by one to the same offsets, using the header's
 * offsets and counts unchecked; what is drawn is whatever that "hunk image" holds. This loader builds the same image in a
 * scratch buffer (zero bytes, overlaid with the sections in retail's order; source bytes beyond the end of the file are zero,
 * section copies beyond the image are dropped, reads beyond the image are zero) and parses rmodel_t out of it.
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_rmodel.h"
#include <limits.h>
#include <stdint.h>

#define LD_MAX_GROUP	(1 << 20)			// vertices in one group: beyond this a draw loop would leave any mapped memory
#define LD_MAX_VERTS	(1 << 24)			// vertices in the whole list

int rm_ext_limits = 0;

//=============================================================================
// arenas

void RM_ArenaInit (rm_arena_t *a, int hunk)
{
	memset (a, 0, sizeof(*a));
	a->hunk = hunk;
}

static _Noreturn void R_AllocFailed (const char *tag, size_t size);

void *RM_Alloc (rm_arena_t *a, size_t size)
{
	void	*p;

	if (size == 0)
		return NULL;
	if (size > INT_MAX)			// Hunk_Alloc takes an int
		R_AllocFailed ("RM_Alloc", size);
	a->total += (size + 31) & ~31;
	if (a->hunk)
		return Hunk_Alloc ((int)size);		// committed pages are zero
	p = R_Calloc (1, size, "RM_Alloc");
	if (a->nblocks == a->cap)
	{
		a->cap = a->cap ? a->cap * 2 : 16;
		a->blocks = (void **)R_Realloc (a->blocks, a->cap * sizeof(void *), "RM_Alloc");
	}
	a->blocks[a->nblocks++] = p;
	return p;
}

// count * size from the arena; a product that does not fit in a size_t is refused instead of wrapping to a small block
void *RM_AllocArray (rm_arena_t *a, size_t count, size_t size)
{
	if (size && count > SIZE_MAX / size)
		R_AllocFailed ("RM_AllocArray", SIZE_MAX);
	return RM_Alloc (a, count * size);
}

void RM_ArenaFree (rm_arena_t *a)
{
	int		i;

	for (i = 0; i < a->nblocks; i++)
		free (a->blocks[i]);
	free (a->blocks);
	a->blocks = NULL;
	a->nblocks = a->cap = 0;
}

//=============================================================================
// the hunk image

typedef struct
{
	unsigned char	*img;
	int				size;
	int				notes;
} ldimage_t;

typedef struct
{
	int		fan, object, first, count;	// one strip or fan: range in the temporary index list
} ldcmd_t;

static unsigned Ld_Read (const ldimage_t *im, int64_t off)
{
	unsigned	v;

	if (off < 0 || off + 4 > im->size)
		return 0;
	memcpy (&v, im->img + off, 4);
	return v;
}

static int Ld_Short (const ldimage_t *im, int64_t off)
{
	short	v;

	if (off < 0 || off + 2 > im->size)
		return 0;
	memcpy (&v, im->img + off, 2);
	return v;
}

// memcpy (hunk + ofs, file + ofs, count) as the retail loaders do it, clipped to the image, zero past the end of the file
static void Ld_Copy (ldimage_t *im, const unsigned char *file, int len, int64_t ofs, int64_t count)
{
	int64_t	hi, copy_hi;

	if (count <= 0)
		return;
	if (ofs < 0)
	{
		im->notes |= RM_NOTE_BADSECTION;
		return;
	}
	if (ofs + count > im->size)
		im->notes |= RM_NOTE_OUTSIDE;
	if (ofs + count > len)
		im->notes |= RM_NOTE_SHORTFILE;
	hi = ofs + count;
	if (hi > im->size)
		hi = im->size;
	if (ofs >= hi)
		return;
	copy_hi = (hi < len) ? hi : (int64_t)len;
	if (copy_hi > ofs)
		memcpy (im->img + ofs, file + ofs, (size_t)(copy_hi - ofs));
	if (hi > copy_hi)
	{
		int64_t zero_start = (copy_hi > ofs) ? copy_hi : ofs;
		memset (im->img + zero_start, 0, (size_t)(hi - zero_start));
	}
}

//=============================================================================
// errors

static rmodel_t *Ld_Fail (rm_error_t *err, const char *name, char *digest, int a, char *drop)
{
	Com_sprintf (err->digest_msg, sizeof(err->digest_msg), digest, a);
	Com_sprintf (err->drop_msg, sizeof(err->drop_msg), drop, name, a);
	return NULL;
}

//=============================================================================
// the glcmd list

typedef struct
{
	int			fan, object, count;
	int64_t		pos;					// image offset of the first vertex
} ldgroup_t;

static unsigned Ld_ReadRep (const ldimage_t *im, int64_t off, rm_report_t *rep)
{
	if (off < 0 || off + 4 > im->size)
		rep->past_image = 1;
	return Ld_Read (im, off);
}

/*
 * Walks the list the way the draw loops walk it (until a count of 0, without checking against num_glcmds or the image:
 * a list with no terminating 0 runs on into whatever follows it, and the zero-extended end of the image ends it), and
 * records every group. Returns the number of groups; *out is malloc'd.
 */
static int Ld_WalkGroups (const ldimage_t *im, int mdx, int ofs_glcmds, int num_glcmds, int num_xyz, rm_report_t *rep,
	ldgroup_t **out, int *total_verts, int *total_tris)
{
	int64_t		pos = ofs_glcmds;
	int64_t		declared_end = (int64_t)ofs_glcmds + 4 * (int64_t)num_glcmds;
	ldgroup_t	*g = NULL;
	int			ng = 0, cap = 0, count, obj, fan, k;
	unsigned	n;

	*total_verts = *total_tris = 0;
	rep->maxobj = -1;
	for ( ; ; )
	{
		count = (int)Ld_ReadRep (im, pos, rep);
		pos += 4;
		if (!count)
		{
			if (pos - 4 >= declared_end)
				rep->past_declared = 1;
			break;
		}
		fan = count < 0;
		n = fan ? (unsigned)(-(int64_t)count) : (unsigned)count;
		obj = 0;
		if (mdx)
		{
			obj = (int)Ld_ReadRep (im, pos, rep);
			pos += 4;
			if (obj > rep->maxobj)
				rep->maxobj = obj;
		}
		if (n > LD_MAX_GROUP || rep->verts + (int)n > LD_MAX_VERTS)
		{
			rep->runaway = 1;
			break;
		}
		rep->groups++;
		if (fan)
			rep->fans++;
		else
			rep->strips++;
		if (ng == cap)
		{
			cap = cap ? cap * 2 : 256;
			g = (ldgroup_t *)R_Realloc (g, cap * sizeof(ldgroup_t), "Ld_WalkGroups");
		}
		g[ng].fan = fan;
		g[ng].object = obj;
		g[ng].count = (int)n;
		g[ng].pos = pos;
		ng++;

		// the vertices: reads (and report counters) as the walker's
		for (k = 0; k < (int)n; k++)
		{
			int		idx = (int)Ld_ReadRep (im, pos + 8, rep);

			Ld_ReadRep (im, pos, rep);
			Ld_ReadRep (im, pos + 4, rep);
			pos += 12;
			rep->verts++;
			if (idx < 0 || idx >= num_xyz)
				rep->oob_index++;
			if (idx < 0 || idx >= MAX_VERTS)
				rep->oob_s_lerped++;
		}
	}
	if (rep->runaway)
		rep->past_declared = 1;
	*out = g;
	return ng;
}

//=============================================================================
// the loader

/* Returns 1 for players/<model>/body.mdx, 2 for players/<model>/legs.mdx, 0 otherwise. */
static int RM_PlayerLimbModelKind (const char *name)
{
	char	lower[MAX_QPATH];
	size_t	i;

	if (!name || !name[0])
		return 0;
	for (i = 0; name[i] && i + 1 < sizeof(lower); i++)
	{
		unsigned char c = (unsigned char)name[i];
		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		lower[i] = (char)c;
	}
	lower[i] = '\0';
	if (strncmp (lower, "players/", 8) != 0 && !strstr (lower, "/players/"))
		return 0;
	if (i >= 9 && strcmp (lower + i - 9, "/body.mdx") == 0)
		return 1;
	if (i >= 9 && strcmp (lower + i - 9, "/legs.mdx") == 0)
		return 2;
	return 0;
}

rmodel_t *RM_Load (rm_arena_t *arena, const char *name, const byte *file, int len, int verbose, rm_error_t *err)
{
	ldimage_t	im;
	int			ident, hdrsize, version, skinheight, mdx, i, j;
	union
	{
		dmdl_t	md2;
		dmdx_t	mdx;
	}			hdr;
	int			ofs_glcmds, num_glcmds, num_xyz, num_frames, framesize, num_skins, ofs_skins, ofs_tris, ofs_frames, ofs_end;
	int			num_st = 0, num_tris, ofs_st = 0;
	int			num_sfxdefines = 0, num_sfxentries = 0, num_subobjects = 0;
	int			ofs_vertexinfo = 0, ofs_sfxdefines = 0, ofs_sfxentries = 0, ofs_bboxframes = 0;
	rmodel_t	*rm;
	ldgroup_t	*groups = NULL;
	int			ng, total_verts, total_tris;
	int			*hash = NULL, hashsize;
	rm_vert_t	*tverts = NULL;
	unsigned int	*cmdidx = NULL, *indexes = NULL;
	int			nverts = 0, ncmd = 0, nidx = 0, nmesh = 0, copied_skins = 0;
	ldcmd_t		*cmds = NULL;
	rm_mesh_t	*meshes = NULL;
	rm_report_t	rep;

	memset (err, 0, sizeof(*err));
	if (len < 8)
		return Ld_Fail (err, name, "REJECTED: file shorter than 8 bytes", 0, "model %s: file shorter than 8 bytes");
	memcpy (&ident, file, 4);
	if (ident == IDALIASHEADER)
	{
		mdx = 0;
		hdrsize = (int)sizeof(dmdl_t);
	}
	else if (ident == IDMDXHEADER)
	{
		mdx = 1;
		hdrsize = (int)sizeof(dmdx_t);
	}
	else
		return Ld_Fail (err, name, "NOT MD2/MDX: ident 0x%08x", ident, "Mod_NumForName: unknown fileid for %s");
	if (len < hdrsize)
		return Ld_Fail (err, name, "REJECTED: file shorter than the header", 0, "model %s: file shorter than the header");
	memcpy (&hdr, file, hdrsize);

	if (mdx)
	{
		version = hdr.mdx.version;
		skinheight = hdr.mdx.skinheight;
		framesize = hdr.mdx.framesize;
		num_skins = hdr.mdx.num_skins;
		num_xyz = hdr.mdx.num_xyz;
		num_tris = hdr.mdx.num_tris;
		num_glcmds = hdr.mdx.num_glcmds;
		num_frames = hdr.mdx.num_frames;
		num_sfxdefines = hdr.mdx.num_sfxdefines;
		num_sfxentries = hdr.mdx.num_sfxentries;
		num_subobjects = hdr.mdx.num_subobjects;
		ofs_skins = hdr.mdx.ofs_skins;
		ofs_tris = hdr.mdx.ofs_tris;
		ofs_frames = hdr.mdx.ofs_frames;
		ofs_glcmds = hdr.mdx.ofs_glcmds;
		ofs_vertexinfo = hdr.mdx.ofs_vertexinfo;
		ofs_sfxdefines = hdr.mdx.ofs_sfxdefines;
		ofs_sfxentries = hdr.mdx.ofs_sfxentries;
		ofs_bboxframes = hdr.mdx.ofs_bboxframes;
		ofs_end = hdr.mdx.ofs_end;
	}
	else
	{
		version = hdr.md2.version;
		skinheight = hdr.md2.skinheight;
		framesize = hdr.md2.framesize;
		num_skins = hdr.md2.num_skins;
		num_xyz = hdr.md2.num_xyz;
		num_st = hdr.md2.num_st;
		num_tris = hdr.md2.num_tris;
		num_glcmds = hdr.md2.num_glcmds;
		num_frames = hdr.md2.num_frames;
		ofs_skins = hdr.md2.ofs_skins;
		ofs_st = hdr.md2.ofs_st;
		ofs_tris = hdr.md2.ofs_tris;
		ofs_frames = hdr.md2.ofs_frames;
		ofs_glcmds = hdr.md2.ofs_glcmds;
		ofs_end = hdr.md2.ofs_end;
	}

	if (version != (mdx ? MDX_VERSION : ALIAS_VERSION))
	{
		Com_sprintf (err->digest_msg, sizeof(err->digest_msg), "REJECTED: version %i", version);
		Com_sprintf (err->drop_msg, sizeof(err->drop_msg), "%s has wrong version number (%i should be %i)", name, version, mdx ? MDX_VERSION : ALIAS_VERSION);
		return NULL;
	}

	// the image is at most 2 MB (retail's hunk block), or at most the file when the file is bigger
	if (ofs_end <= 0 || (ofs_end > 0x200000 && ofs_end > len))
		return Ld_Fail (err, name, "REJECTED: ofs_end %i (over 2 MB and past the end of the file)", ofs_end, "Hunk_Alloc overflow (model %s, ofs_end %i)");
	if (skinheight > MAX_LBM_HEIGHT)
	{
		Com_sprintf (err->digest_msg, sizeof(err->digest_msg), "REJECTED: skin taller than %d", MAX_LBM_HEIGHT);
		Com_sprintf (err->drop_msg, sizeof(err->drop_msg), "model %s has a skin taller than %d", name, MAX_LBM_HEIGHT);
		return NULL;
	}
	if (num_xyz <= 0)
		return Ld_Fail (err, name, "REJECTED: num_xyz %i", num_xyz, "model %s has no vertices");
	if (num_xyz > MAX_VERTS)
		return Ld_Fail (err, name, "REJECTED: num_xyz %i", num_xyz, "model %s has too many vertices");
	if (!mdx && num_st <= 0)
		return Ld_Fail (err, name, "REJECTED: no st vertices", 0, "model %s has no st vertices");
	if (!mdx && num_tris <= 0)
		return Ld_Fail (err, name, "REJECTED: no triangles", 0, "model %s has no triangles");
	if (num_frames <= 0)
		return Ld_Fail (err, name, "REJECTED: no frames", 0, "model %s has no frames");

	// limits for the cases retail would crash on or silently corrupt memory with
	if (num_frames > RM_MAX_FRAMES)
		return Ld_Fail (err, name, "REJECTED: %i frames", num_frames, "model %s has too many frames (%i)");
	if (framesize < 40 + 4 * num_xyz)
		return Ld_Fail (err, name, "REJECTED: framesize %i", framesize, "model %s has a bad frame size (%i)");
	if (num_skins < 0 || num_skins > MAX_MD2SKINS)
		return Ld_Fail (err, name, "REJECTED: %i skins", num_skins, "model %s has a bad skin count (%i)");
	if (num_tris < 0 || num_glcmds < 0 || num_sfxdefines < 0 || num_sfxentries < 0 || num_subobjects < 0 || num_st < 0)
		return Ld_Fail (err, name, "REJECTED: negative count %i", 0, "model %s has a negative count");
	if (ofs_frames < 0 || ofs_glcmds < 0 || (mdx && num_xyz > 0 && ofs_vertexinfo < 0)
		|| (num_sfxdefines > 0 && ofs_sfxdefines < 0) || (num_sfxentries > 0 && ofs_sfxentries < 0)
		|| (num_subobjects > 0 && ofs_bboxframes < 0) || (num_tris > 0 && ofs_tris < 0))
		return Ld_Fail (err, name, "REJECTED: negative offset %i", 0, "model %s has a negative offset");

	// the effect and bounding box tables must fit in the model image (their sizes are computed in 64 bits: no wrap)
	if (mdx)
	{
		if ((int64_t)num_sfxdefines * (int64_t)sizeof(sfxdef_t) > ofs_end)
			return Ld_Fail (err, name, "REJECTED: %i effect definitions", num_sfxdefines, "model %s has a bad effect definition count (%i)");
		if ((int64_t)num_sfxentries * (int64_t)sizeof(sfxentry_t) > ofs_end)
			return Ld_Fail (err, name, "REJECTED: %i effect entries", num_sfxentries, "model %s has a bad effect entry count (%i)");
		if ((int64_t)num_subobjects * num_frames * (int64_t)sizeof(dmdxbbox_t) > ofs_end)
			return Ld_Fail (err, name, "REJECTED: bbox table too large (%i objects)", num_subobjects, "model %s: bbox table too large (%i objects)");
	}

	// the image: zero bytes, then the sections in the loader's order
	memset (&rep, 0, sizeof(rep));
	im.size = ofs_end;
	im.notes = 0;
	im.img = (unsigned char *)calloc (1, ofs_end);
	if (!im.img)
		return Ld_Fail (err, name, "REJECTED: out of memory", 0, "model %s: out of memory");
	Ld_Copy (&im, file, len, 0, hdrsize);
	if (!mdx)
		Ld_Copy (&im, file, len, ofs_st, (int64_t)num_st * 4);
	Ld_Copy (&im, file, len, ofs_tris, (int64_t)num_tris * 12);
	for (i = 0; i < num_frames; i++)
	{
		int64_t	fofs = (int64_t)ofs_frames + (int64_t)i * framesize;

		if (fofs >= im.size)
		{
			im.notes |= RM_NOTE_OUTSIDE;
			break;
		}
		Ld_Copy (&im, file, len, fofs, 40);
		Ld_Copy (&im, file, len, fofs + 40, (int64_t)num_xyz * 4);
	}
	Ld_Copy (&im, file, len, ofs_glcmds, (int64_t)num_glcmds * 4);
	if (mdx)
	{
		Ld_Copy (&im, file, len, ofs_vertexinfo, (int64_t)num_xyz * 4);
		Ld_Copy (&im, file, len, ofs_sfxdefines, (int64_t)num_sfxdefines * (int64_t)sizeof(sfxdef_t));
		Ld_Copy (&im, file, len, ofs_sfxentries, (int64_t)num_sfxentries * (int64_t)sizeof(sfxentry_t));
		Ld_Copy (&im, file, len, ofs_bboxframes, (int64_t)num_subobjects * num_frames * (int64_t)sizeof(dmdxbbox_t));
	}
	// the skin paths: not copied for the player/actor body parts (their skins come from R_AddModelSkin)
	if (!mdx || (!strstr (name, "actors") && !strstr (name, "players"))
		|| (!strstr (name, "head.mdx") && !strstr (name, "legs.mdx")
			&& !strstr (name, "body.mdx") && !strstr (name, "bald_head.mdx")
			&& !strstr (name, "ski_head.mdx") && !strstr (name, "weld_head.mdx")))
	{
		Ld_Copy (&im, file, len, ofs_skins, (int64_t)num_skins * MAX_SKINNAME);
		copied_skins = 1;
	}

	// a frame must lie inside the image (retail would draw from memory it did not fill)
	for (i = 0; i < num_frames; i++)
	{
		int64_t	fofs = (int64_t)ofs_frames + (int64_t)i * framesize;

		if (fofs + 40 + (int64_t)num_xyz * 4 > im.size)
		{
			free (im.img);
			Com_sprintf (err->digest_msg, sizeof(err->digest_msg), "REJECTED: frame %i lies outside the model", i);
			Com_sprintf (err->drop_msg, sizeof(err->drop_msg), "model %s: frame %i lies outside the model", name, i);
			return NULL;
		}
	}

	rm = (rmodel_t *)RM_Alloc (arena, sizeof(rmodel_t));
	rm->source = mdx ? RM_SRC_MDX : RM_SRC_MD2;
	rm->has_objects = mdx;
	rm->hdr_ofs_end = ofs_end;
	rm->hdr_num_skins = num_skins;
	rm->hdr_num_glcmds = num_glcmds;
	rm->hdr_num_st = num_st;
	rm->hdr_num_tris = num_tris;
	rm->hdr_num_sfxdefines = num_sfxdefines;
	rm->hdr_num_sfxentries = num_sfxentries;
	rm->num_frames = num_frames;
	rm->num_poseverts = num_xyz;
	rm->num_tris = num_tris;
	rm->num_objects = mdx ? num_subobjects : 0;

	// skin paths (the model loader registers them)
	if (copied_skins && num_skins > 0)
	{
		rm->num_skinnames = num_skins;
		rm->skinnames = (char (*)[MAX_SKINNAME])RM_AllocArray (arena, num_skins, MAX_SKINNAME);
		for (i = 0; i < num_skins; i++)
			for (j = 0; j < MAX_SKINNAME; j++)
				rm->skinnames[i][j] = ((int64_t)ofs_skins + (int64_t)i * MAX_SKINNAME + j < im.size && (int64_t)ofs_skins + (int64_t)i * MAX_SKINNAME + j >= 0) ? im.img[ofs_skins + i * MAX_SKINNAME + j] : 0;
	}

	// frames
	rm->frames = (rm_frame_t *)RM_AllocArray (arena, num_frames, sizeof(rm_frame_t));
	rm->vframes = (dtrivertx_t *)RM_AllocArray (arena, (size_t)num_frames * num_xyz, sizeof(dtrivertx_t));
	for (i = 0; i < num_frames; i++)
	{
		const unsigned char	*f = im.img + (int64_t)ofs_frames + (int64_t)i * framesize;
		rm_frame_t			*fr = &rm->frames[i];

		memcpy (fr->scale, f, 12);
		memcpy (fr->translate, f + 12, 12);
		memcpy (fr->name, f + 24, 16);
		for (j = 0; j < 3; j++)
		{
			// the expression the cull computed: translate, translate + scale*255
			fr->mins[j] = fr->translate[j];
			fr->maxs[j] = fr->mins[j] + fr->scale[j]*255;
		}
		memcpy (rm->vframes + (size_t)i * num_xyz, f + 40, (size_t)num_xyz * 4);
	}

	// sub-unit positions (gl_rmhd.c): the fractions of an HD file, or the de-wobble of a standard one
	if (framesize == 40 + 7 * num_xyz)
	{
		rm->fpos = (float *)RM_AllocArray (arena, (size_t)num_frames * num_xyz * 3, sizeof(float));
		RM_HdFrames (file, len, ofs_frames, framesize, num_frames, num_xyz, rm->vframes, rm->fpos);
	}
	else if (framesize == 40 + 4 * num_xyz && RM_DewobbleWanted (num_frames))
	{
		size_t	pos_bytes = (size_t)num_frames * num_xyz * 3 * sizeof(float), nrm_bytes = (size_t)num_frames * num_xyz;

		if (arena->file_only)
			arena->total += ((pos_bytes + 31) & ~(size_t)31) + ((nrm_bytes + 31) & ~(size_t)31);		// what the real load allocates below
		else
		{
			rm->fpos = (float *)RM_Alloc (arena, pos_bytes);
			rm->file_normals = (byte *)RM_Alloc (arena, nrm_bytes);
			for (i = 0; i < num_frames * num_xyz; i++)
				rm->file_normals[i] = rm->vframes[i].lightnormalindex;
			RM_Dewobble (rm->frames, rm->vframes, rm->fpos, num_frames, num_xyz);
			RM_SeamNormals (name, rm->vframes, num_frames, num_xyz);
			rm->dewobbled = 1;
		}
	}
	// MDX per-vertex mask, per-object boxes, sfx definitions
	if (mdx)
	{
		rm->vertinfo = (unsigned *)RM_AllocArray (arena, num_xyz, sizeof(unsigned));
		for (i = 0; i < num_xyz; i++)
			rm->vertinfo[i] = Ld_Read (&im, (int64_t)ofs_vertexinfo + 4 * (int64_t)i);
		if (num_subobjects > 0)
		{
			int		nb = num_subobjects * num_frames;

			rm->object_bounds = (dmdxbbox_t *)RM_AllocArray (arena, nb, sizeof(dmdxbbox_t));
			for (i = 0; i < nb * (int)(sizeof(dmdxbbox_t) / 4); i++)
			{
				unsigned	w = Ld_Read (&im, (int64_t)ofs_bboxframes + 4 * (int64_t)i);

				memcpy ((unsigned *)rm->object_bounds + i, &w, 4);
			}
		}
		if (num_sfxdefines > 0)
		{
			rm->num_emitterdefs = num_sfxdefines;
			rm->emitterdefs = (sfxdef_t *)RM_AllocArray (arena, num_sfxdefines, sizeof(sfxdef_t));
			for (i = 0; i < num_sfxdefines * (int)(sizeof(sfxdef_t) / 4); i++)
			{
				unsigned	w = Ld_Read (&im, (int64_t)ofs_sfxdefines + 4 * (int64_t)i);

				memcpy ((unsigned *)rm->emitterdefs + i, &w, 4);
			}
		}
	}

	// the glcmd list
	ng = Ld_WalkGroups (&im, mdx, ofs_glcmds, num_glcmds, num_xyz, &rep, &groups, &total_verts, &total_tris);
	rm->maxobj = rep.maxobj;
	if (mdx && rep.maxobj >= num_subobjects)
		im.notes |= RM_NOTE_MAXOBJ;
	if (rep.maxobj >= 32)
		im.notes |= RM_NOTE_OBJ32;

	// pass 2: weld render vertices, record the cmds and expand them to triangles
	{
		int		tv = 0;

		for (i = 0; i < ng; i++)
			tv += groups[i].count;
		hashsize = 1;
		while (hashsize < tv * 2 + 2)
			hashsize <<= 1;
		hash = (int *)R_Malloc (hashsize * sizeof(int), "RM_Load");
		memset (hash, 0xff, hashsize * sizeof(int));		// -1 = empty
		tverts = (rm_vert_t *)R_Malloc ((tv + 1) * sizeof(rm_vert_t), "RM_Load");
		cmdidx = (unsigned int *)R_Malloc ((tv + 1) * sizeof(unsigned int), "RM_Load");
		cmds = (ldcmd_t *)R_Malloc ((ng + 1) * sizeof(ldcmd_t), "RM_Load");
		meshes = (rm_mesh_t *)R_Calloc (ng + 1, sizeof(rm_mesh_t), "RM_Load");		// material / palette stay 0 (they were uninitialised: RM_SubmitRuns split runs at random)
		{
			int		tri_cap = 0;

			for (i = 0; i < ng; i++)
				if (groups[i].count >= 3)
					tri_cap += (groups[i].count - 2) * 3;
			indexes = (unsigned int *)R_Malloc ((tri_cap + 1) * sizeof(unsigned int), "RM_Load");
		}

		for (i = 0; i < ng; i++)
		{
			const ldgroup_t	*g = &groups[i];
			int				first = ncmd ? cmds[ncmd - 1].first + cmds[ncmd - 1].count : 0;
			int				k, bad = 0;
			int				max_rverts = rm_ext_limits ? RM_MAX_RENDERVERTS_EXT : RM_MAX_RENDERVERTS;
			unsigned int	*gidx = cmdidx + first;

			for (k = 0; k < g->count; k++)
			{
				int64_t		p = g->pos + 12 * (int64_t)k;
				unsigned	sb = Ld_Read (&im, p), tb = Ld_Read (&im, p + 4);
				int			idx = (int)Ld_Read (&im, p + 8);
				unsigned	h;
				int			slot;

				if (idx < 0 || idx >= num_xyz)
				{
					bad = 1;
					break;
				}
				h = ((unsigned)idx * 0x9E3779B1u) ^ (sb * 0x85EBCA6Bu) ^ (tb * 0xC2B2AE35u);
				h ^= h >> 15;
				slot = (int)(h & (hashsize - 1));
				for ( ; ; )
				{
					int		rv = hash[slot];

					if (rv < 0)
					{
						if (nverts >= max_rverts)
						{
							bad = 2;
							break;
						}
						rv = nverts++;
						memcpy (&tverts[rv].st[0], &sb, 4);
						memcpy (&tverts[rv].st[1], &tb, 4);
						tverts[rv].posevert = (unsigned int)idx;
						tverts[rv].shadow_z = (byte)(idx % 10);
						tverts[rv].pad = 0;
						hash[slot] = rv;
						gidx[k] = (unsigned int)rv;
						break;
					}
					if (tverts[rv].posevert == (unsigned int)idx && !memcmp (&tverts[rv].st[0], &sb, 4) && !memcmp (&tverts[rv].st[1], &tb, 4))
					{
						gidx[k] = (unsigned int)rv;
						break;
					}
					slot = (slot + 1) & (hashsize - 1);
				}
				if (bad)
					break;
			}
			if (bad == 2)
			{
				free (groups); free (hash); free (tverts); free (cmdidx); free (cmds); free (meshes); free (indexes); free (im.img);
				return Ld_Fail (err, name, "REJECTED: more than %i render vertices", max_rverts, "model %s has too many render vertices");
			}
			if (bad)
			{
				// a group with a vertex index outside the model is dropped whole; vertices it welded stay
				// unused and harmless
				rep.dropped_groups++;
				if (verbose)
					R_Printf (PRINT_DEVELOPER, "%s: glcmd group %i dropped (vertex index outside 0..%i)\n", name, i, num_xyz - 1);
				continue;
			}
			cmds[ncmd].fan = g->fan;
			cmds[ncmd].object = g->object;
			cmds[ncmd].first = first;
			cmds[ncmd].count = g->count;
			ncmd++;

			if (g->count >= 3)
			{
				// triangles in the order GL decomposes the primitive
				int		m = nmesh ? nmesh - 1 : -1;

				if (m < 0 || meshes[m].object != g->object)
				{
					m = nmesh++;
					meshes[m].object = g->object;
					meshes[m].first_index = nidx;
					meshes[m].num_indexes = 0;
				}
				for (k = 2; k < g->count; k++)
				{
					unsigned int	a, b, c;

					if (g->fan)
					{
						a = gidx[0]; b = gidx[k - 1]; c = gidx[k];
					}
					else if ((k - 2) & 1)
					{
						a = gidx[k - 1]; b = gidx[k - 2]; c = gidx[k];
					}
					else
					{
						a = gidx[k - 2]; b = gidx[k - 1]; c = gidx[k];
					}
					indexes[nidx++] = a;
					indexes[nidx++] = b;
					indexes[nidx++] = c;
					meshes[m].num_indexes += 3;
				}
			}
		}
	}
	rm->report = rep;
	rm->num_verts = nverts;
	rm->num_indexes = nidx;
	rm->num_meshes = nmesh;
	if (nverts)
	{
		rm->verts = (rm_vert_t *)RM_AllocArray (arena, nverts, sizeof(rm_vert_t));
		memcpy (rm->verts, tverts, nverts * sizeof(rm_vert_t));
	}
	if (nidx)
	{
		rm->indexes = (unsigned int *)RM_AllocArray (arena, nidx, sizeof(unsigned int));
		memcpy (rm->indexes, indexes, nidx * sizeof(unsigned int));
	}
	if (nmesh)
	{
		rm->meshes = (rm_mesh_t *)RM_AllocArray (arena, nmesh, sizeof(rm_mesh_t));
		memcpy (rm->meshes, meshes, nmesh * sizeof(rm_mesh_t));
	}
	rm->dismember_block_mask = 0;
	if (mdx && rm->num_meshes > 0)
	{
		int limb_kind = RM_PlayerLimbModelKind (name);
		if (limb_kind > 0)
		{
			unsigned int obj_idx[8];
			unsigned int best_cnt = 0;
			int best_obj = -1;
			int m_i;

			memset (obj_idx, 0, sizeof(obj_idx));
			for (m_i = 0; m_i < rm->num_meshes; m_i++)
			{
				int ob = rm->meshes[m_i].object;
				if (ob >= 0 && ob < 8)
					obj_idx[ob] += (unsigned int)rm->meshes[m_i].num_indexes;
			}
			for (m_i = 0; m_i < 8; m_i++)
			{
				if (obj_idx[m_i] > best_cnt)
				{
					best_cnt = obj_idx[m_i];
					best_obj = m_i;
				}
			}
			/* Standard Kingpin player body.mdx / legs.mdx define 7 subobjects with torso/pelvis
			 * in object 0 and limbs in 1..3 & 4..6. Custom models (<7 subobjects) or reordered
			 * exports (e.g. dewobble/Kingpin-Central female_chick/body.mdx where object 5 is the
			 * torso) must never let invisible_objects hide the torso or scrambled subobjects. */
			if (rm->num_objects < 7 || obj_idx[0] == 0 ||
				(limb_kind == 1 && best_obj != 0) ||
				(limb_kind == 2 && obj_idx[0] * 2u < best_cnt))
				rm->dismember_block_mask = 0xFF;
			else
				rm->dismember_block_mask = 0x01;
		}
	}
	free (groups);
	free (hash);
	free (tverts);
	free (cmdidx);
	free (cmds);
	free (meshes);
	free (indexes);

	// sfx entries
	if (mdx && num_sfxentries > 0)
	{
		rm->emitters = (rm_emitter_t *)RM_AllocArray (arena, num_sfxentries, sizeof(rm_emitter_t));
		for (i = 0; i < num_sfxentries; i++)
		{
			int64_t			eo = (int64_t)ofs_sfxentries + (int64_t)i * (int64_t)sizeof(sfxentry_t);
			int				vertex = (int)Ld_Read (&im, eo), define = (int)Ld_Read (&im, eo + 4), kind = (int)Ld_Read (&im, eo + 8);
			rm_emitter_t	*em = &rm->emitters[rm->num_emitters];
			int				ok = 1;

			if (kind != 0 && kind != 1)
				ok = 0;			// neither branch of the draw code takes it
			else if (define < 0 || define >= num_sfxdefines)
			{
				ok = 0;
				im.notes |= RM_NOTE_DEFINDEX;
			}
			else if (kind == 0)
			{
				if (vertex < 0 || vertex >= num_xyz)
					ok = 0;
				else
				{
					em->posevert[0] = (unsigned int)vertex;
					em->hidemask = rm->vertinfo[vertex];
				}
			}
			else
			{
				int64_t	to = (int64_t)ofs_tris + (int64_t)vertex * 12;
				int		c[3];

				if (vertex < 0 || vertex >= num_tris)
					ok = 0;
				else
				{
					for (j = 0; j < 3; j++)
					{
						c[j] = Ld_Short (&im, to + 2 * j);
						if (c[j] < 0 || c[j] >= num_xyz)
							ok = 0;
					}
					if (ok)
					{
						for (j = 0; j < 3; j++)
							em->posevert[j] = (unsigned int)c[j];
						em->hidemask = rm->vertinfo[c[0]];
					}
				}
			}
			if (!ok)
			{
				rm->report.dropped_emitters++;
				if (verbose && kind >= 0)
					R_Printf (PRINT_DEVELOPER, "%s: sfx entry %i dropped (kind %i, vertex %i, define %i)\n", name, i, kind, vertex, define);
				memset (em, 0, sizeof(*em));
				continue;
			}
			em->kind = kind;
			em->entry = i;
			em->src_vertex = vertex;
			em->define = define;
			for (j = 0; j < 128; j++)
				em->framemask[j] = (eo + 12 + j < im.size) ? im.img[eo + 12 + j] : 0;
			rm->num_emitters++;
		}
	}

	rm->report.notes = im.notes;
	free (im.img);
	return rm;
}

/*
==================
R_Malloc / R_Calloc / R_Realloc

Allocation that is checked once: the renderer has no way to go on without the block, so a failure is fatal and says what was asked for.
==================
*/
static _Noreturn void R_AllocFailed (const char *tag, size_t size)
{
	ri.Sys_Error (ERR_FATAL, "%s: out of memory (%u bytes)", tag, (unsigned)size);
	abort ();		// an ri.Sys_Error that returns must not return into the caller
}

void *R_Malloc (size_t size, const char *tag)
{
	void	*p = malloc (size ? size : 1);

	if (!p)
		R_AllocFailed (tag, size);
	return p;
}

void *R_Calloc (size_t count, size_t size, const char *tag)
{
	void	*p = (count && size) ? calloc (count, size) : calloc (1, 1);

	if (!p)
		R_AllocFailed (tag, count * size);
	return p;
}

void *R_Realloc (void *old, size_t size, const char *tag)
{
	void	*p = realloc (old, size ? size : 1);

	if (!p)
		R_AllocFailed (tag, size);
	return p;
}
