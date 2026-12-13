/*
Copyright (C) 2026 The kp-refgl contributors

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
 * gl_rmmd3.c: replacement models from Quake III MD3 files.
 *
 * X.md3 beside an existing X.mdx / X.md2 is drawn in its place, as X.glb is (gl_rmgltf.c). The original supplies what the game depends on (the
 * frame count, the sfx emitter definitions and entries, the sub-object structure, the skin names, the per-object bounds); the MD3 supplies the
 * art. The result fills the same rmodel_t fields the glTF morph path fills (fpos, fnorm, vframes[].lightnormalindex, verts, indexes, meshes,
 * materials, emitters, gltf = 1; md3 = 1), so every consumer of a glTF replacement serves an MD3 one unchanged.
 *
 * The format (manual/modding.md "MD3 models"): little-endian; a 108-byte header, frames (56 bytes each), tags (112 bytes, frame-major),
 * then a chain of surfaces, each a 108-byte header followed by its shaders (68 bytes), triangles (3 x i32), st (2 x f32, one per vertex, shared
 * by all frames) and xyz-normals (4 x i16 per vertex per frame: xyz at 1/64 unit, the normal as latitude / longitude bytes). Offsets inside a
 * surface are relative to its header. Quake axes and units: no conversion.
 *
 * The basic rules: one render vertex and one pose vertex per MD3 vertex (no welding); indices copied as (a, b, c) (MD3 triangles
 * have the MD2 / MDX winding); one mesh per surface, merged when consecutive surfaces share sub-object and material; the
 * sub-object number from a surface name ending in `.sub<N>`; shaders[0] only, as a game image path (`.tga` appended to a name without an
 * extension); frame boxes computed from the positions; frame k of the MD3 is game frame k (the counts must be equal); the emitters by the
 * automatic nearest-vertex rule; tags are checked here and used as emitter points (below).
 *
 * MD3-only models: an X.md3 with no X.mdx / X.md2 is the model itself (RM_Md3Origin supplies the synthetic original, as RM_GltfOrigin does for glTF;
 * gl_model.c Mod_ForName), and a configstring may name X.md3 directly.
 *
 * Frame mapping (range lines): `range FIRST COUNT md3 START [END]` lines in X.frames map game frames onto the file's one implicit clip `md3` (MD3
 * frame i at i / 10 s). Md3_FramePlan turns them into a source per game frame (two MD3 frames and a weight); Md3_Bake samples positions and
 * normals (lerp, normals renormalised) into one float frame per game frame, as Gltf_MorphPlan bakes a weights animation. Without range lines
 * MD3 frame k is game frame k. The frame count of an MD3-only model is the end of the last range, else the file's.
 *
 * Tags as emitter points: a tag `emitter_<n>[_type_<t>]` attaches the original's sfx entry n, `tag_flash` entry 0
 * when no tag is named emitter_0. Each used tag becomes one marker vertex: a render and pose vertex that no index refers to, appended after
 * every surface vertex (so vertices 0 and 3, which the MD2 lighting reads, stay surface vertices), whose position in game frame g is the tag's
 * origin sampled by the frame plan (the lerp of the positions; weight 0 copies it exactly) and whose normal is the tag's forward axis (axis[0])
 * sampled the same way and renormalised (estimated to be what Quake III's R_LerpTag does: it lerps each axis and normalises; not checked
 * against its source), its table index the nearest of the 162. The entry then is a kind-0 emitter on the marker (attach distance 0), so
 * RM_SpawnEmitters and the muzzle flash read it unchanged. The frame boxes, the shadow offsets and the automatic nearest-vertex attachment
 * of the other entries are computed before the markers exist (on the surface vertices only). Entries without a tag keep the automatic
 * rule. Other tags: one note naming them.
 *
 * Robustness: the whole file is checked through one bounds-checked reader (Md3_Span, 64-bit arithmetic) before anything is
 * allocated from the arena; a bad file is rejected with one message naming the cause (the caller then uses the original). Nothing is
 * clamped or fixed silently.
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in the model log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_rmodel.h"
#include "gl_rmshare.h"

#define NUMVERTEXNORMALS	162
extern float	r_avertexnormals[NUMVERTEXNORMALS][3];

cvar_t	*r_md3;

#define MD3_IDENT			(('3' << 24) + ('P' << 16) + ('D' << 8) + 'I')
#define MD3_VERSION			15
#define MD3_HDR				108
#define MD3_FRAME			56
#define MD3_TAG				112
#define MD3_SURF			108
#define MD3_SHADER			68
#define MD3_MAX_FILE		(256 << 20)		// as GLTF_MAX_FILE
#define MD3_MAX_SURFACES	256				// parse sanity caps; Quake III's own limits (32 surfaces, 16 tags, 4096 vertices and
#define MD3_MAX_TAGS		64				// 8192 triangles per surface) only give a note: other engines will not load such a file
#define MD3_MAX_SHADERS		256
#define MD3_MAX_TRIS		1000000			// as the glTF path's 3 000 000 indices
#define MD3_MAX_MATERIALS	64				// as GLTF_MAX_MATERIALS
#define MD3_Q3_SURFACES		32
#define MD3_Q3_TAGS			16
#define MD3_Q3_VERTS		4096
#define MD3_Q3_TRIS			8192

typedef struct
{
	int		ofs;							// the surface header's offset in the file
	char	name[64];
	int		nverts, ntris, nshaders;
	int		ofs_tri, ofs_st, ofs_xyz;		// absolute offsets
	int		obj, has_obj;
	int		material;						// 1 + index into the materials, 0 = none
} md3surf_t;

typedef struct
{
	int			nframes, ntags, nsurf;
	int			ofs_frames, ofs_end, ofs_tags;
	md3surf_t	*surf;						// malloc'd [nsurf]
	int			nverts, ntris;				// totals
	int			nmat;
	char		matpath[MD3_MAX_MATERIALS][MAX_QPATH];
} md3view_t;

static const char	*md3_label = "";		// the file's game path (X.md3), for notes

//=============================================================================
// the bounds-checked reader

// 1 when count elements of size bytes from ofs lie inside [0, end)
static int Md3_Span (int end, __int64 ofs, __int64 count, __int64 size)
{
	return ofs >= 0 && count >= 0 && size >= 0 && ofs + count * size <= (__int64)end;
}

static int Md3_I32 (const byte *p)
{
	int		v;

	memcpy (&v, p, 4);
	return v;
}

static float Md3_F32 (const byte *p)
{
	float	v;

	memcpy (&v, p, 4);
	return v;
}

static short Md3_I16 (const byte *p)
{
	short	v;

	memcpy (&v, p, 2);
	return v;
}

static int Md3_Finite (float f)
{
	return f == f && f < 3.0e38f && f > -3.0e38f;
}

// a NUL inside the field
static int Md3_Str (const byte *p, int size)
{
	return memchr (p, 0, size) != NULL;
}

// a rejection: err filled as by Gltf_Fail, with the digest message "MD3 REJECTED: ..."; returns NULL
static rmodel_t *Md3_Fail (rm_error_t *err, const char *name, const char *fmt, ...)
{
	char		msg[240];
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg), fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	Gltf_Fail (err, name, "%s", msg);
	Com_sprintf (err->digest_msg, sizeof(err->digest_msg), "MD3 REJECTED: %s", msg);
	return NULL;
}

// a section [ofs, ofs + count * size) inside the file (end = the header's ofsEnd)
static int Md3_Section (rm_error_t *err, const char *name, const char *what, int end, __int64 ofs, __int64 count, __int64 size)
{
	if (Md3_Span (end, ofs, count, size))
		return 1;
	Md3_Fail (err, name, "truncated: %s needs bytes %I64d..%I64d, the file ends at %i", what, ofs, ofs + count * size, end);
	return 0;
}

// a block of a surface [ofs, ofs + count * size) after its header and inside it (offsets relative to the surface header)
static int Md3_Block (rm_error_t *err, const char *name, int s, const char *what, int surfsize, __int64 ofs, __int64 count, __int64 size)
{
	if (count == 0 || (ofs >= MD3_SURF && Md3_Span (surfsize, ofs, count, size)))
		return 1;
	Md3_Fail (err, name, "surface %i: its %s need bytes %I64d..%I64d of the surface, which has %i (the header is the first %i)", s, what, ofs, ofs + count * size, surfsize, MD3_SURF);
	return 0;
}

//=============================================================================
// the parse: every check of the file, before anything is allocated

// shader name -> game image path: a game-relative path; .tga / .png / .jpg kept, a name without an extension gets .tga
static int Md3_ShaderPath (const char *shader, char *out, int size, const char **why)
{
	const char	*slash = strrchr (shader, '/'), *dot = strrchr (shader, '.');

	if (dot && slash && dot < slash)
		dot = NULL;
	if (dot && _stricmp (dot, ".tga") && _stricmp (dot, ".png") && _stricmp (dot, ".jpg"))
	{
		*why = "has an extension other than .tga, .png or .jpg";
		return 0;
	}
	if ((int)strlen (shader) + (dot ? 0 : 4) >= size || (int)strlen (shader) + (dot ? 0 : 4) >= RMP_MAX_PATH)
	{
		*why = "is not a game-relative image path under 64 characters (with .tga added to a name without an extension)";
		return 0;
	}
	if (!RM_PropsCheckPath (shader) || strchr (shader, '\\'))
	{
		*why = "is not a game-relative image path under 64 characters (no drive, no leading /, no .., no backslash)";
		return 0;
	}
	Com_sprintf (out, size, dot ? "%s" : "%s.tga", shader);
	return 1;
}

static int Md3_Parse (const char *name, const byte *buf, int len, md3view_t *v, int report, rm_error_t *err)
{
	int			i, f, t, s, ofs_tags, ofs_surf, end, ofs, q3note = 0, extra_shaders = 0;

	memset (v, 0, sizeof(*v));
	if (len < MD3_HDR)
		return Md3_Fail (err, name, "file size %i too small (an MD3 header is %i bytes)", len, MD3_HDR) != NULL;
	if (Md3_I32 (buf) != MD3_IDENT)
		return Md3_Fail (err, name, "not an MD3 file (bad magic)") != NULL;
	if (len > MD3_MAX_FILE)
		return Md3_Fail (err, name, "file size %i not acceptable", len) != NULL;
	if (Md3_I32 (buf + 4) != MD3_VERSION)
		return Md3_Fail (err, name, "MD3 version %i, only %i is supported", Md3_I32 (buf + 4), MD3_VERSION) != NULL;
	if (!Md3_Str (buf + 8, 64))
		return Md3_Fail (err, name, "the header's name has no NUL in its 64 bytes") != NULL;
	v->nframes = Md3_I32 (buf + 76);
	v->ntags = Md3_I32 (buf + 80);
	v->nsurf = Md3_I32 (buf + 84);
	v->ofs_frames = Md3_I32 (buf + 92);
	v->ofs_tags = ofs_tags = Md3_I32 (buf + 96);
	ofs_surf = Md3_I32 (buf + 100);
	v->ofs_end = end = Md3_I32 (buf + 104);
	if (v->nframes < 1 || v->nframes > RM_MAX_FRAMES)
		return Md3_Fail (err, name, "numFrames %i (1 to %i)", v->nframes, RM_MAX_FRAMES) != NULL;
	if (v->ntags < 0 || v->ntags > MD3_MAX_TAGS)
		return Md3_Fail (err, name, "numTags %i (0 to %i)", v->ntags, MD3_MAX_TAGS) != NULL;
	if (v->nsurf < 1 || v->nsurf > MD3_MAX_SURFACES)
		return Md3_Fail (err, name, "numSurfaces %i (1 to %i)", v->nsurf, MD3_MAX_SURFACES) != NULL;
	if (end < MD3_HDR || end > len)
		return Md3_Fail (err, name, "truncated: ofsEnd is %i, the file has %i bytes", end, len) != NULL;
	if (!Md3_Section (err, name, "the frames", end, v->ofs_frames, v->nframes, MD3_FRAME)
		|| !Md3_Section (err, name, "the tags", end, ofs_tags, (__int64)v->ntags * v->nframes, MD3_TAG))
		return 0;

	// frames: the name must end in its field; bounds, local origin and radius are not used (recomputed)
	for (f = 0; f < v->nframes; f++)
		if (!Md3_Str (buf + v->ofs_frames + f * MD3_FRAME + 40, 16))
			return Md3_Fail (err, name, "frame %i name has no NUL in its 16 bytes", f) != NULL;

	// tags: checked (names, values, the same tag in every frame); used as emitter points by RM_LoadMd3 (Md3_ResolveTags)
	for (t = 0; t < v->ntags; t++)
	{
		const byte	*t0 = buf + ofs_tags + t * MD3_TAG;

		if (!Md3_Str (t0, 64))
			return Md3_Fail (err, name, "tag %i name has no NUL in its 64 bytes", t) != NULL;
		for (i = 0; i < t; i++)
			if (!strcmp ((const char *)t0, (const char *)(buf + ofs_tags + i * MD3_TAG)))
				return Md3_Fail (err, name, "two tags named '%s'", (const char *)t0) != NULL;
		for (f = 0; f < v->nframes; f++)
		{
			const byte	*tf = buf + ofs_tags + ((__int64)f * v->ntags + t) * MD3_TAG;
			int			k;

			if (!Md3_Str (tf, 64) || strcmp ((const char *)tf, (const char *)t0))
				return Md3_Fail (err, name, "tag %i of frame %i differs from tag %i of frame 0 ('%s'): a tag must be the same in every frame", t, f, t, (const char *)t0) != NULL;
			for (k = 0; k < 12; k++)
				if (!Md3_Finite (Md3_F32 (tf + 64 + k * 4)))
					return Md3_Fail (err, name, "tag '%s' in frame %i: origin or axis not finite", (const char *)t0, f) != NULL;
		}
	}

	// surfaces, in chain order
	v->surf = (md3surf_t *)calloc (v->nsurf, sizeof(md3surf_t));
	if (!v->surf)
		return Md3_Fail (err, name, "out of memory") != NULL;
	ofs = ofs_surf;
	for (s = 0; s < v->nsurf; s++)
	{
		md3surf_t	*sf = &v->surf[s];
		const byte	*h;
		int			sframes, surfsize, ofs_sh;

		if (!Md3_Span (end, ofs, 1, MD3_SURF))
			return Md3_Fail (err, name, "truncated: surface %i needs bytes %i..%I64d, the file ends at %i", s, ofs, (__int64)ofs + MD3_SURF, end) != NULL;
		h = buf + ofs;
		sf->ofs = ofs;
		if (Md3_I32 (h) != MD3_IDENT)
			return Md3_Fail (err, name, "surface %i: bad magic (not IDP3)", s) != NULL;
		if (!Md3_Str (h + 4, 64))
			return Md3_Fail (err, name, "surface %i: its name has no NUL in its 64 bytes", s) != NULL;
		memcpy (sf->name, h + 4, 64);
		sframes = Md3_I32 (h + 72);
		sf->nshaders = Md3_I32 (h + 76);
		sf->nverts = Md3_I32 (h + 80);
		sf->ntris = Md3_I32 (h + 84);
		sf->ofs_tri = Md3_I32 (h + 88);
		ofs_sh = Md3_I32 (h + 92);
		sf->ofs_st = Md3_I32 (h + 96);
		sf->ofs_xyz = Md3_I32 (h + 100);
		surfsize = Md3_I32 (h + 104);
		if (surfsize < MD3_SURF || !Md3_Span (end, ofs, 1, surfsize))
			return Md3_Fail (err, name, "surface %i ('%s'): ofsEnd %i (at least %i, inside the file, which ends at %i)", s, sf->name, surfsize, MD3_SURF, end) != NULL;
		if (sframes != v->nframes)
			return Md3_Fail (err, name, "surface %i ('%s') has %i frames, the header %i", s, sf->name, sframes, v->nframes) != NULL;
		if (sf->nshaders < 0 || sf->nshaders > MD3_MAX_SHADERS)
			return Md3_Fail (err, name, "surface %i ('%s'): numShaders %i (0 to %i)", s, sf->name, sf->nshaders, MD3_MAX_SHADERS) != NULL;
		if (sf->nverts < 1 || sf->nverts > RM_MAX_POSEVERTS)
			return Md3_Fail (err, name, "surface %i ('%s'): numVerts %i (1 to %i)", s, sf->name, sf->nverts, RM_MAX_POSEVERTS) != NULL;
		if (sf->ntris < 0 || sf->ntris > MD3_MAX_TRIS)
			return Md3_Fail (err, name, "surface %i ('%s'): numTriangles %i (0 to %i)", s, sf->name, sf->ntris, MD3_MAX_TRIS) != NULL;
		if (!Md3_Block (err, name, s, "shaders", surfsize, ofs_sh, sf->nshaders, MD3_SHADER)
			|| !Md3_Block (err, name, s, "triangles", surfsize, sf->ofs_tri, sf->ntris, 12)
			|| !Md3_Block (err, name, s, "st", surfsize, sf->ofs_st, sf->nverts, 8)
			|| !Md3_Block (err, name, s, "xyz-normals", surfsize, sf->ofs_xyz, (__int64)sf->nverts * v->nframes, 8))
			return 0;
		sf->ofs_tri += ofs;
		sf->ofs_st += ofs;
		sf->ofs_xyz += ofs;
		if ((__int64)v->nverts + sf->nverts > RM_MAX_POSEVERTS)
			return Md3_Fail (err, name, "too many vertices (more than %i in the model)", RM_MAX_POSEVERTS) != NULL;
		v->nverts += sf->nverts;
		v->ntris += sf->ntris;
		if (v->ntris > MD3_MAX_TRIS)
			return Md3_Fail (err, name, "too many triangles (more than %i)", MD3_MAX_TRIS) != NULL;
		if (sf->nverts > MD3_Q3_VERTS || sf->ntris > MD3_Q3_TRIS)
			q3note = 1;

		// triangles and texture coordinates
		for (t = 0; t < sf->ntris; t++)
			for (i = 0; i < 3; i++)
			{
				int		x = Md3_I32 (buf + sf->ofs_tri + t * 12 + i * 4);

				if (x < 0 || x >= sf->nverts)
					return Md3_Fail (err, name, "surface %i ('%s') triangle %i index %i outside 0..%i", s, sf->name, t, x, sf->nverts - 1) != NULL;
			}
		for (i = 0; i < sf->nverts * 2; i++)
			if (!Md3_Finite (Md3_F32 (buf + sf->ofs_st + i * 4)))
				return Md3_Fail (err, name, "surface %i ('%s'): texture coordinate of vertex %i not finite", s, sf->name, i / 2) != NULL;

		// shaders: every name must end in its field; shaders[0] is the surface's image
		for (i = 0; i < sf->nshaders; i++)
			if (!Md3_Str (buf + ofs + ofs_sh + i * MD3_SHADER, 64))
				return Md3_Fail (err, name, "surface %i ('%s'): shader %i name has no NUL in its 64 bytes", s, sf->name, i) != NULL;
		if (sf->nshaders > 1)
			extra_shaders++;
		if (sf->nshaders > 0 && buf[ofs + ofs_sh])
		{
			const char	*shader = (const char *)(buf + ofs + ofs_sh), *why = NULL;
			char		path[MAX_QPATH];
			int			m;

			if (!Md3_ShaderPath (shader, path, sizeof(path), &why))
				return Md3_Fail (err, name, "surface %i ('%s'): shader '%s' %s", s, sf->name, shader, why) != NULL;
			for (m = 0; m < v->nmat; m++)
				if (!strcmp (v->matpath[m], path))
					break;
			if (m == v->nmat)
			{
				if (v->nmat == MD3_MAX_MATERIALS)
					return Md3_Fail (err, name, "more than %i materials (distinct shader images)", MD3_MAX_MATERIALS) != NULL;
				strcpy (v->matpath[v->nmat++], path);
			}
			sf->material = m + 1;
		}

		// sub-object number from the name
		sf->has_obj = Gltf_NameSubobject (sf->name, &sf->obj);
		if (!sf->has_obj)
			sf->obj = 0;
		ofs += surfsize;
	}
	if (v->ntris == 0)
		return Md3_Fail (err, name, "no triangles") != NULL;

	if (report)
	{
		// notes (the engine prints them in developer mode; kpvalidate as notes)
		if (end < len)
			RM_Diag (RMD_NOTE, md3_label, 0, "%i bytes after ofsEnd are ignored", len - end);
		if (v->nsurf > MD3_Q3_SURFACES || v->ntags > MD3_Q3_TAGS || q3note)
			RM_Diag (RMD_NOTE, md3_label, 0, "beyond Quake III's limits (32 surfaces, 16 tags, 4096 vertices and 8192 triangles per surface): other engines will not load this file");
		if (extra_shaders)
			RM_Diag (RMD_NOTE, md3_label, 0, "%i surface(s) list more than one shader: only the first is used", extra_shaders);
		for (s = 0; s < v->nsurf; s++)
			if (v->surf[s].ntris == 0)
				RM_Diag (RMD_NOTE, md3_label, 0, "surface %i ('%s') has no triangles: skipped", s, v->surf[s].name);
	}
	return 1;
}

//=============================================================================
// the load

static void Md3_DecodeNormal (short code, float *n)
{
	double	lat = ((code >> 8) & 255) * (2.0 * M_PI / 256.0), lng = (code & 255) * (2.0 * M_PI / 256.0);

	n[0] = (float)(cos (lat) * sin (lng));
	n[1] = (float)(sin (lat) * sin (lng));
	n[2] = (float)cos (lng);
}

//=============================================================================
// the frame plan and the bake (frame mapping by range lines)

// game frame g samples MD3 frames a[g] and b[g]: position = a + (b - a) * w[g]; w = 0 is frame a exactly (b == a)
typedef struct
{
	int		nf;						// game frames
	int		ranged;					// 1: from range lines; 0: MD3 frame k is game frame k
	int		*a, *b;					// malloc'd [nf]
	float	*w;
} md3plan_t;

static void Md3_FreePlan (md3plan_t *pl)
{
	free (pl->a);
	free (pl->b);
	free (pl->w);
	memset (pl, 0, sizeof(*pl));
}

// the plan of a model: orignf = the original's frame count, 0 for an MD3-only model (whose count is the end of the last range, else the
// file's). name: the model's name (X.mdx, X.md2 or X.md3; the mapping is X.frames beside it). Returns 0 after Md3_Fail.
static int Md3_FramePlan (const char *name, const md3view_t *v, int orignf, md3plan_t *pl, rm_error_t *err)
{
	char			*text = NULL, msg[200];
	skel_mapline_t	*lines = NULL;
	int				nlines = 0, have, f, i, ok = 0, nf;
	float			dur = (v->nframes - 1) * 0.1f;		// the clip md3: frame i at i / 10 s

	memset (pl, 0, sizeof(*pl));
	text = (char *)malloc (MORPH_MAX_TEXT);
	lines = (skel_mapline_t *)malloc (SKEL_MAX_MAPLINES * sizeof(skel_mapline_t));
	if (!text || !lines)
	{
		Md3_Fail (err, name, "out of memory");
		goto done;
	}
	have = Gltf_MappingText (name, NULL, text, MORPH_MAX_TEXT, msg, sizeof(msg));
	if (have < 0 || (have && !Skel_ParseMapping (text, lines, &nlines, msg, sizeof(msg))))
	{
		Md3_Fail (err, name, "%s", msg);
		goto done;
	}
	if (!nlines)
	{
		// one MD3 frame per game frame
		nf = v->nframes;
		if (orignf && orignf != nf)
		{
			Md3_Fail (err, name, "the replacement has %i frames, the original %i (give range lines in X.frames, or one frame per game frame)", nf, orignf);
			goto done;
		}
	}
	else
	{
		nf = orignf;
		if (!nf)
			for (i = 0; i < nlines; i++)
				if (lines[i].first + lines[i].count > nf)
					nf = lines[i].first + lines[i].count;
		if (nf < 1 || nf > RM_MAX_FRAMES)
		{
			Md3_Fail (err, name, "frame mapping: %i frames (1 to %i)", nf, RM_MAX_FRAMES);
			goto done;
		}
	}
	pl->nf = nf;
	pl->ranged = nlines > 0;
	pl->a = (int *)malloc ((size_t)nf * sizeof(int));
	pl->b = (int *)malloc ((size_t)nf * sizeof(int));
	pl->w = (float *)malloc ((size_t)nf * sizeof(float));
	if (!pl->a || !pl->b || !pl->w)
	{
		Md3_Fail (err, name, "out of memory");
		goto done;
	}
	for (f = 0; f < nf; f++)
	{
		pl->a[f] = pl->b[f] = nlines ? -1 : f;			// (-1: in no range yet)
		pl->w[f] = 0;
	}
	for (i = 0; i < nlines; i++)
	{
		const skel_mapline_t	*m = &lines[i];

		if (_stricmp (m->clip, "md3"))
		{
			Md3_Fail (err, name, "frame mapping names the clip '%s': an MD3 file has one clip, 'md3' (MD3 frame i at i / 10 s)", m->clip);
			goto done;
		}
		if (m->first + m->count > nf)
		{
			Md3_Fail (err, name, "frame mapping: frames %i to %i, the original has %i", m->first, m->first + m->count - 1, nf);
			goto done;
		}
		if (m->t0 > dur + 1e-3f || m->t1 > dur + 1e-3f)
		{
			Md3_Fail (err, name, "frame mapping: time %.3f s is beyond the clip 'md3', which is %.3f s long (%i frames at 10 per second)",
				m->t0 > m->t1 ? m->t0 : m->t1, dur, v->nframes);
			goto done;
		}
		for (f = m->first; f < m->first + m->count; f++)
		{
			double	t, u, r;
			int		a;

			if (pl->a[f] >= 0)
			{
				Md3_Fail (err, name, "frame mapping: frame %i is in two ranges", f);
				goto done;
			}
			t = m->count > 1 ? m->t0 + ((double)m->t1 - m->t0) * (f - m->first) / (m->count - 1) : m->t0;
			u = t * 10;
			r = floor (u + 0.5);
			if (fabs (u - r) < 1e-4)
				u = r;							// a whole MD3 frame (0.3 s is 2.9999999 frames in float): that frame exactly
			if (u < 0)
				u = 0;
			if (u > v->nframes - 1)
				u = v->nframes - 1;				// (within the 1 ms the check above allows)
			a = (int)floor (u);
			pl->a[f] = a;
			pl->b[f] = a < v->nframes - 1 ? a + 1 : a;
			pl->w[f] = pl->b[f] != a ? (float)(u - a) : 0;
			if (pl->w[f] == 0)
				pl->b[f] = a;
		}
	}
	for (f = 0; f < nf; f++)
		if (pl->a[f] < 0)
			pl->a[f] = pl->b[f] = 0;			// a frame in no range shows MD3 frame 0
	ok = 1;
done:
	free (text);
	free (lines);
	if (!ok)
		Md3_FreePlan (pl);
	return ok;
}

// one vertex of one MD3 frame: its position (exact: xyz / 64) and, with n, its decoded normal
static void Md3_Vertex (const byte *buf, const md3surf_t *sf, int frame, int j, float *pos, float *n)
{
	const byte	*x = buf + sf->ofs_xyz + ((size_t)frame * sf->nverts + j) * 8;
	int			k;

	for (k = 0; k < 3; k++)
		pos[k] = Md3_I16 (x + k * 2) * (1.0f / 64.0f);
	if (n)
		Md3_DecodeNormal (Md3_I16 (x + 6), n);
}

// the bake: per game frame, positions (fpos), boxes, the frame name and (report: the real pass) normals (fnorm, lightnormalindex) sampled by the
// plan. A weight of 0 copies MD3 frame a exactly (the identity plan gives the file's frames bit for bit). Returns 1 when a normal is not (nearly)
// a table normal (rm->smooth). Md3_Markers samples the tags with the same plan.
static int Md3_Bake (rmodel_t *rm, const byte *buf, const md3view_t *v, const md3plan_t *pl, int report)
{
	int		s, f, j, k, base, nv = rm->num_poseverts, smooth = 0;

	for (f = 0; f < pl->nf; f++)
	{
		rm_frame_t	*fr = &rm->frames[f];

		fr->scale[0] = fr->scale[1] = fr->scale[2] = 1;
		fr->mins[0] = fr->mins[1] = fr->mins[2] = 3.4e38f;
		fr->maxs[0] = fr->maxs[1] = fr->maxs[2] = -3.4e38f;
		memcpy (fr->name, buf + v->ofs_frames + pl->a[f] * MD3_FRAME + 40, sizeof(fr->name) - 1);
	}
	for (s = 0, base = 0; s < v->nsurf; base += v->surf[s].nverts, s++)
	{
		const md3surf_t	*sf = &v->surf[s];

		for (f = 0; f < pl->nf; f++)
		{
			rm_frame_t	*fr = &rm->frames[f];
			int			a = pl->a[f], b = pl->b[f];
			float		w = pl->w[f];

			for (j = 0; j < sf->nverts; j++)
			{
				float	*out = rm->fpos + ((size_t)f * nv + base + j) * 3;
				float	*n = rm->fnorm + ((size_t)f * nv + base + j) * 3;
				float	pb[3], nb[3];

				Md3_Vertex (buf, sf, a, j, out, report ? n : NULL);
				if (w != 0)
				{
					Md3_Vertex (buf, sf, b, j, pb, report ? nb : NULL);
					for (k = 0; k < 3; k++)
						out[k] = out[k] + (pb[k] - out[k]) * w;
					if (report)
					{
						float	m[3], l;

						for (k = 0; k < 3; k++)
							m[k] = n[k] + (nb[k] - n[k]) * w;
						l = (float)sqrt ((double)m[0] * m[0] + (double)m[1] * m[1] + (double)m[2] * m[2]);
						if (l > 1e-6f)		// (opposite normals halfway: frame a's)
							for (k = 0; k < 3; k++)
								n[k] = m[k] / l;
					}
				}
				for (k = 0; k < 3; k++)
				{
					if (out[k] < fr->mins[k]) fr->mins[k] = out[k];
					if (out[k] > fr->maxs[k]) fr->maxs[k] = out[k];
				}
				if (report)
				{
					// the normal's table index; smooth when it is not (nearly) a table normal
					int		ni = Gltf_NormalIndex (n);

					rm->vframes[(size_t)f * nv + base + j].lightnormalindex = (byte)ni;
					if (1.0f - (n[0] * r_avertexnormals[ni][0] + n[1] * r_avertexnormals[ni][1] + n[2] * r_avertexnormals[ni][2]) > 2e-4f)
						smooth = 1;
				}
			}
		}
	}
	return smooth;
}

//=============================================================================
// tags as emitter points

#define MD3_TAGNAME(v, buf, t)	((const char *)((buf) + (v)->ofs_tags + (t) * MD3_TAG))

/*
The tags that carry sfx entries: `emitter_<n>...` attaches entry n (the glTF emitter node names, Gltf_EmitterNodeNumber), `tag_flash` entry 0
when no tag is named emitter_0. marker[t] = the marker number of tag t (0, 1, ... in tag order, tag_flash last), -1 for a tag not used;
entry[t] its entry. A tag naming an entry the original does not have, and two tags for one entry, reject the file. report: one note
naming the tags not used. Returns the number of markers, -1 after Md3_Fail.
*/
static int Md3_ResolveTags (const char *name, const byte *buf, const md3view_t *v, const rmodel_t *orig, int *marker, int *entry, int report, rm_error_t *err)
{
	int		t, u, e, k, nm = 0, flash = -1, has0 = 0, unused = 0;

	for (t = 0; t < v->ntags; t++)
	{
		const char	*tn = MD3_TAGNAME (v, buf, t);

		marker[t] = entry[t] = -1;
		k = Gltf_EmitterNodeNumber (tn);
		if (k < 0)
		{
			if (!strcmp (tn, "tag_flash"))
				flash = t;
			continue;
		}
		for (e = 0; e < orig->num_emitters; e++)
			if (orig->emitters[e].entry == k)
				break;
		if (e == orig->num_emitters)
		{
			Md3_Fail (err, name, "tag '%s' names sfx entry %i, which the original does not have (%i entries%s)", tn, k, orig->num_emitters,
				orig->md3 ? ": an MD3-only model has none" : "");
			return -1;
		}
		for (u = 0; u < t; u++)
			if (marker[u] >= 0 && entry[u] == k)
			{
				Md3_Fail (err, name, "two tags for sfx entry %i: '%s' and '%s'", k, MD3_TAGNAME (v, buf, u), tn);
				return -1;
			}
		marker[t] = nm++;
		entry[t] = k;
		if (k == 0)
			has0 = 1;
	}
	if (flash >= 0 && !has0)
		for (e = 0; e < orig->num_emitters; e++)
			if (orig->emitters[e].entry == 0)
			{
				marker[flash] = nm++;
				entry[flash] = 0;
				break;
			}
	if (report)
	{
		char	names[200];
		int		l = 0;

		names[0] = 0;
		for (t = 0; t < v->ntags; t++)
			if (marker[t] < 0)
			{
				if (l < (int)sizeof(names) - 70)
					l += _snprintf (names + l, sizeof(names) - 1 - l, "%s'%s'", unused ? ", " : "", MD3_TAGNAME (v, buf, t));
				unused++;
			}
		names[sizeof(names) - 1] = 0;
		if (unused)
			RM_Diag (RMD_NOTE, md3_label, 0, "%i tag(s) not used: %s (emitter_<n> attaches sfx entry n of the original, tag_flash entry 0 when there is no emitter_0; other tags are ignored)",
				unused, names);
	}
	return nm;
}

/*
The marker vertices: the surface vertices were baked (Md3_Bake) and fitted (shadow offsets, the automatic attachment) with nv = the surface
vertex count as the stride of fpos, fnorm and vframes, in arrays allocated for nv + nm vertices per frame. Here each frame's rows move up to
the stride nv + nm (from the last frame down, so nothing is overwritten before it moved) and the nm marker rows are filled: the tag's origin
sampled by the plan (weight 0: the origin exactly), its forward axis the same way, renormalised (a zero axis stays zero: its table index is
then whatever Gltf_NormalIndex gives a zero vector; a Quake III tag has unit axes). The render vertices of the markers: st 0, their own pose
vertex. Sets num_verts, num_poseverts and num_markers.
*/
static void Md3_Markers (rmodel_t *rm, const byte *buf, const md3view_t *v, const md3plan_t *pl, const int *marker, int nm, int report)
{
	int		nv = rm->num_poseverts, S = nv + nm, f, t, k;

	for (f = pl->nf - 1; f > 0; f--)
	{
		memmove (rm->fpos + (size_t)f * S * 3, rm->fpos + (size_t)f * nv * 3, (size_t)nv * 3 * sizeof(float));
		memmove (rm->fnorm + (size_t)f * S * 3, rm->fnorm + (size_t)f * nv * 3, (size_t)nv * 3 * sizeof(float));
		memmove (rm->vframes + (size_t)f * S, rm->vframes + (size_t)f * nv, (size_t)nv * sizeof(dtrivertx_t));
	}
	for (t = 0; t < v->ntags; t++)
	{
		int		m = marker[t], pv;

		if (m < 0)
			continue;
		pv = nv + m;
		rm->verts[pv].posevert = (unsigned short)pv;
		rm->verts[pv].shadow_z = (byte)(pv % 10);
		for (f = 0; f < pl->nf; f++)
		{
			const byte	*ta = buf + v->ofs_tags + ((size_t)pl->a[f] * v->ntags + t) * MD3_TAG, *tb = buf + v->ofs_tags + ((size_t)pl->b[f] * v->ntags + t) * MD3_TAG;
			float		*out = rm->fpos + ((size_t)f * S + pv) * 3, *n = rm->fnorm + ((size_t)f * S + pv) * 3, w = pl->w[f], l;
			double		ll;

			for (k = 0; k < 3; k++)
			{
				out[k] = Md3_F32 (ta + 64 + k * 4);
				n[k] = Md3_F32 (ta + 76 + k * 4);
				if (w != 0)
				{
					out[k] = out[k] + (Md3_F32 (tb + 64 + k * 4) - out[k]) * w;
					n[k] = n[k] + (Md3_F32 (tb + 76 + k * 4) - n[k]) * w;
				}
			}
			ll = sqrt ((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);
			l = (float)ll;
			if (l > 1e-6f)
				for (k = 0; k < 3; k++)
					n[k] = n[k] / l;
			if (report)
				rm->vframes[(size_t)f * S + pv].lightnormalindex = (byte)Gltf_NormalIndex (n);
		}
	}
	rm->num_verts = rm->num_poseverts = S;
	rm->num_markers = nm;
}

int RM_Md3Name (const char *name, char *out, int outsize)
{
	int		len = (int)strlen (name);

	if (len < 5 || len + 1 > outsize)
		return 0;
	if (_stricmp (name + len - 4, ".mdx") && _stricmp (name + len - 4, ".md2"))
		return 0;
	memcpy (out, name, len - 4);
	strcpy (out + len - 4, ".md3");
	return 1;
}

rmodel_t *RM_LoadMd3 (rm_arena_t *arena, const char *name, const rmodel_t *orig, const byte *buf, int len, int verbose, rm_error_t *err)
{
	md3view_t		v;
	md3plan_t		plan;
	rmodel_t		*rm;
	int				s, f, i, k, nv, nf, base, nidx = 0, nmesh = 0, maxobj = -1, smooth = 0, report = !arena->sizing, nm;
	int				marker[MD3_MAX_TAGS], entry[MD3_MAX_TAGS];
	static char		label[MAX_QPATH + 8];

	memset (err, 0, sizeof(*err));
	if (!RM_Md3Name (name, label, sizeof(label)))
		Com_sprintf (label, sizeof(label), "%s", name);
	md3_label = label;
	memset (&v, 0, sizeof(v));
	if (!orig)
		return Md3_Fail (err, name, "no original model");
	if (!buf || !Md3_Parse (name, buf, len, &v, report, err))
	{
		free (v.surf);
		return NULL;
	}
	nv = v.nverts;
	if (!Md3_FramePlan (name, &v, orig->num_frames, &plan, err))		// (the original's count: range lines map onto it, else the counts are equal)
	{
		free (v.surf);
		return NULL;
	}
	nf = plan.nf;
	// tags -> sfx entries: the number of marker vertices
	nm = Md3_ResolveTags (name, buf, &v, orig, marker, entry, report, err);
	if (nm >= 0 && nv + nm > RM_MAX_POSEVERTS)
	{
		Md3_Fail (err, name, "too many vertices (%i surface vertices and %i tag markers, more than %i in the model)", nv, nm, RM_MAX_POSEVERTS);
		nm = -1;
	}
	if (nm < 0)
	{
		free (v.surf);
		Md3_FreePlan (&plan);
		return NULL;
	}
	// sub-objects: numbers 0..31; a multi-object original needs a number on every surface
	{
		char	missing[120];
		int		nmissing = 0;

		missing[0] = 0;
		for (s = 0; s < v.nsurf; s++)
		{
			if (v.surf[s].has_obj && (v.surf[s].obj < 0 || v.surf[s].obj > 31))
			{
				Md3_Fail (err, name, "surface %i ('%s'): sub-object number %i is out of range (0 to 31)", s, v.surf[s].name, v.surf[s].obj);
				free (v.surf);
				Md3_FreePlan (&plan);
				return NULL;
			}
			if (!v.surf[s].has_obj && orig->num_objects > 1 && !orig->md3)		// (an MD3-only model's own surfaces: no number is sub-object 0)
			{
				int		l = (int)strlen (missing);

				if (++nmissing <= 4)
					_snprintf (missing + l, sizeof(missing) - 1 - l, "%s'%s'", l ? ", " : "", v.surf[s].name);
				missing[sizeof(missing) - 1] = 0;
			}
		}
		if (nmissing)
		{
			Md3_Fail (err, name, "the original has %i sub-objects but %i surface(s) of the replacement have no sub-object number (%s%s): end the surface's name in .sub<N>",
				orig->num_objects, nmissing, missing, nmissing > 4 ? ", ..." : "");
			free (v.surf);
			Md3_FreePlan (&plan);
			return NULL;
		}
	}

	// ---- the model (the fields RM_LoadGltf copies from the original, gl_rmgltf.c)
	rm = (rmodel_t *)Gltf_Alloc (arena, sizeof(rmodel_t));
	rm->source = orig->source;
	rm->has_objects = orig->has_objects;
	rm->gltf = 1;
	rm->md3 = 1;
	rm->num_gltf_frames = nf;
	rm->hdr_ofs_end = orig->hdr_ofs_end;
	rm->hdr_num_skins = orig->hdr_num_skins;
	rm->hdr_num_glcmds = orig->hdr_num_glcmds;
	rm->hdr_num_st = orig->hdr_num_st;
	rm->hdr_num_tris = orig->hdr_num_tris;
	rm->hdr_num_sfxdefines = orig->hdr_num_sfxdefines;
	rm->hdr_num_sfxentries = orig->hdr_num_sfxentries;
	rm->num_frames = nf;
	rm->num_poseverts = nv;
	rm->num_objects = orig->num_objects;
	if (orig->num_skinnames > 0)
	{
		rm->num_skinnames = orig->num_skinnames;
		rm->skinnames = (char (*)[MAX_SKINNAME])Gltf_Alloc (arena, (size_t)orig->num_skinnames * MAX_SKINNAME);
		memcpy (rm->skinnames, orig->skinnames, (size_t)orig->num_skinnames * MAX_SKINNAME);
	}
	if (orig->object_bounds && orig->num_objects > 0)
	{
		size_t	n = (size_t)orig->num_objects * orig->num_frames * 6 * sizeof(float);

		rm->object_bounds = (float *)Gltf_Alloc (arena, n);
		memcpy (rm->object_bounds, orig->object_bounds, n);
	}
	rm->num_verts = nv;			// (the surface vertices; Md3_Markers appends the nm markers, for which the arrays have room)
	rm->verts = (rm_vert_t *)Gltf_Alloc (arena, (size_t)(nv + nm) * sizeof(rm_vert_t));
	rm->frames = (rm_frame_t *)Gltf_Alloc (arena, (size_t)nf * sizeof(rm_frame_t));
	rm->vframes = (dtrivertx_t *)Gltf_Alloc (arena, (size_t)nf * (nv + nm) * sizeof(dtrivertx_t));
	rm->fpos = (float *)Gltf_Alloc (arena, (size_t)nf * (nv + nm) * 3 * sizeof(float));
	rm->fnorm = (float *)Gltf_Alloc (arena, (size_t)nf * (nv + nm) * 3 * sizeof(float));

	// frames: positions at 1/64 (exact in float) sampled by the plan, boxes from them, the MD3 frame names, normals
	smooth = Md3_Bake (rm, buf, &v, &plan, report);
	for (s = 0, base = 0; s < v.nsurf; base += v.surf[s].nverts, s++)
	{
		int		j;

		for (j = 0; j < v.surf[s].nverts; j++)
		{
			rm_vert_t	*rv = &rm->verts[base + j];

			rv->st[0] = Md3_F32 (buf + v.surf[s].ofs_st + j * 8);
			rv->st[1] = Md3_F32 (buf + v.surf[s].ofs_st + j * 8 + 4);
			rv->posevert = (unsigned short)(base + j);
			rv->shadow_z = (byte)((base + j) % 10);
		}
	}

	// the file's frame bounds, local origin and radius are not used (the boxes above are computed); wrong or non-finite ones are a note
	if (report)
	{
		int		nbad = 0, first = -1;

		for (f = 0; f < v.nframes; f++)		// the file's frames (under range lines a game frame is not an MD3 frame)
		{
			const byte	*fb = buf + v.ofs_frames + f * MD3_FRAME;
			float		mn[3] = { 3.4e38f, 3.4e38f, 3.4e38f }, mx[3] = { -3.4e38f, -3.4e38f, -3.4e38f };
			int			bad = 0, j;

			for (s = 0; s < v.nsurf; s++)
				for (j = 0; j < v.surf[s].nverts; j++)
				{
					float	p[3];

					Md3_Vertex (buf, &v.surf[s], f, j, p, NULL);
					for (k = 0; k < 3; k++)
					{
						if (p[k] < mn[k]) mn[k] = p[k];
						if (p[k] > mx[k]) mx[k] = p[k];
					}
				}
			for (k = 0; k < 10; k++)
				if (!Md3_Finite (Md3_F32 (fb + k * 4)))
					bad = 1;
			for (k = 0; k < 3 && !bad; k++)
				if (fabs (Md3_F32 (fb + k * 4) - mn[k]) > 1.0 / 16 || fabs (Md3_F32 (fb + 12 + k * 4) - mx[k]) > 1.0 / 16)
					bad = 1;
			if (bad && !nbad++)
				first = f;
		}
		if (nbad)
			RM_Diag (RMD_NOTE, md3_label, 0, "%i frame(s) (the first: frame %i) have bounds in the file that do not match their vertices, or are not finite: the engine computes its own (other engines cull with the file's)",
				nbad, first);
	}

	// triangles in file order, (a, b, c) as stored; one mesh per surface, consecutive surfaces with the same sub-object and material merged
	rm->num_indexes = v.ntris * 3;
	rm->indexes = (unsigned int *)Gltf_Alloc (arena, (size_t)rm->num_indexes * sizeof(unsigned int));
	{
		int		lobj = -1, lmat = -1;		// the last surface with triangles (surfaces without any are skipped and do not split a mesh)

		for (s = 0; s < v.nsurf; s++)
			if (v.surf[s].ntris)
			{
				if (!nmesh || v.surf[s].obj != lobj || v.surf[s].material != lmat)
					nmesh++;
				lobj = v.surf[s].obj;
				lmat = v.surf[s].material;
			}
	}
	rm->meshes = (rm_mesh_t *)Gltf_Alloc (arena, (size_t)nmesh * sizeof(rm_mesh_t));
	nmesh = 0;
	for (s = 0, base = 0; s < v.nsurf; base += v.surf[s].nverts, s++)
	{
		const md3surf_t	*sf = &v.surf[s];
		int				t;

		if (!sf->ntris)
			continue;
		if (sf->obj > maxobj)
			maxobj = sf->obj;
		if (nmesh == 0 || rm->meshes[nmesh - 1].object != sf->obj || rm->meshes[nmesh - 1].material != sf->material)
		{
			rm->meshes[nmesh].object = sf->obj;
			rm->meshes[nmesh].first_index = nidx;
			rm->meshes[nmesh].material = sf->material;
			nmesh++;
		}
		for (t = 0; t < sf->ntris * 3; t++)
			rm->indexes[nidx++] = (unsigned int)(base + Md3_I32 (buf + sf->ofs_tri + t * 4));
		rm->meshes[nmesh - 1].num_indexes += sf->ntris * 3;
	}
	rm->num_meshes = nmesh;
	rm->num_tris = v.ntris;
	rm->maxobj = maxobj;
	rm->report.groups = v.nsurf;
	rm->report.maxobj = maxobj;
	rm->smooth = smooth;

	// materials: one per distinct shader image; the name is the image's file name without the extension (`material NAME:` blocks),
	// a duplicate gets _N; the image is a game file (src_path), loaded by Mod_PropsImages with the engine's image rules
	if (v.nmat > 0)
	{
		rm->num_materials = v.nmat;
		rm->materials = (rm_material_t *)Gltf_Alloc (arena, (size_t)v.nmat * sizeof(rm_material_t));
		for (i = 0; i < v.nmat; i++)
		{
			rm_material_t	*m = &rm->materials[i];
			const char		*p = strrchr (v.matpath[i], '/'), *dot;
			int				j, n;

			p = p ? p + 1 : v.matpath[i];
			dot = strrchr (p, '.');
			n = dot ? (int)(dot - p) : (int)strlen (p);
			if (n > (int)sizeof(m->name) - 1)
				n = (int)sizeof(m->name) - 1;
			memcpy (m->name, p, n);
			m->name[n] = 0;
			{
				int		tries, suffix = 2;

				for (tries = 0; tries < 200; tries++)
				{
					for (j = 0; j < i; j++)
						if (!strcmp (rm->materials[j].name, m->name))
							break;
					if (j == i)
						break;
					{
						char	sfx[8];
						int		sl, keep = n;

						Com_sprintf (sfx, sizeof(sfx), "_%i", suffix++);
						sl = (int)strlen (sfx);
						if (keep + sl > (int)sizeof(m->name) - 1)
							keep = (int)sizeof(m->name) - 1 - sl;
						memcpy (m->name, p, keep);
						strcpy (m->name + keep, sfx);
					}
				}
			}
			m->image_ofs = m->mr_ofs = m->emis_ofs = m->nrm_ofs = m->occ_ofs = -1;
			m->nrm_scale = m->occ_strength = 1;
			m->shading = -1;
			m->roughness = 1;
			m->base[0] = m->base[1] = m->base[2] = m->base[3] = 1;
			for (j = 0; j < RM_TEX_SLOTS; j++)
			{
				m->xf[j][0] = 1;
				m->xf[j][4] = 1;
			}
			Com_sprintf (m->src_path[RM_TEX_BASE], sizeof(m->src_path[RM_TEX_BASE]), "%s", v.matpath[i]);
		}
	}
	// shadow offsets and the original's emitters, on the surface vertices (the markers do not exist yet)
	Gltf_FitShadowZ (rm, orig, nv, arena->sizing);
	Gltf_AttachEmitters (arena, rm, orig, NULL, NULL, name, verbose && report && !nm);

	// tags as emitter points: the marker vertices, and the tagged entries moved onto them (kind 0, attach distance 0; the original's frame mask and hidemask kept,
	// as Gltf_AttachEmitters keeps them for an explicit glTF emitter node)
	if (nm)
	{
		Md3_Markers (rm, buf, &v, &plan, marker, nm, report);
		for (i = 0; i < rm->num_emitters; i++)
		{
			rm_emitter_t	*ne = &rm->emitters[i];
			int				t;

			for (t = 0; t < v.ntags; t++)
				if (marker[t] >= 0 && entry[t] == ne->entry)
					break;
			if (t < v.ntags)
			{
				ne->kind = 0;
				ne->posevert[0] = (unsigned short)(nv + marker[t]);
				ne->posevert[1] = ne->posevert[2] = 0;
				ne->attach_dist = 0;
			}
			if (verbose && report)
			{
				if (t < v.ntags)
				{
					const float	*p = rm->fpos + (size_t)(nv + marker[t]) * 3;
					float		d = 0;

					for (k = 0; k < orig->num_emitters; k++)
						if (orig->emitters[k].entry == ne->entry)
						{
							const rm_frame_t	*of = &orig->frames[0];
							int					j;

							for (j = 0; j < 3; j++)
							{
								float	q = RM_FileVert (orig, 0, orig->emitters[k].posevert[0], j) * of->scale[j] + of->translate[j] - p[j];

								d += q * q;
							}
							break;
						}
					R_Printf (PRINT_DEVELOPER, "%s: sfx entry %i -> tag '%s' (marker vertex %i), %.4f units from the original attachment point in frame 0\n",
						name, ne->entry, MD3_TAGNAME (&v, buf, t), nv + marker[t], sqrt (d));
				}
				else
					R_Printf (PRINT_DEVELOPER, "%s: sfx entry %i (kind %i) -> vertex %i%s at distance %.4f, nearest to the original\n", name, ne->entry, ne->kind,
						ne->posevert[0], ne->kind == 1 ? " (+2)" : "", ne->attach_dist);
			}
		}
	}
	free (v.surf);
	Md3_FreePlan (&plan);

	if (verbose && report)
		R_Printf (PRINT_DEVELOPER, "%s: MD3 replacement: %i surface(s), %i vertices, %i tag marker(s), %i triangles, %i frames, %i meshes, %i material(s), %i emitters%s\n",
			name, v.nsurf, nv, nm, v.ntris, nf, nmesh, v.nmat, rm->num_emitters, smooth ? ", smooth normals" : "");
	return rm;
}

/*
=================
MD3-only models

RM_Md3Origin: the synthetic original of an X.md3 that has no X.mdx / X.md2 (the RM_GltfOrigin of an MD3): MDX rules (sub-object hiding,
the 12-light directional lighting, MDX shadows), the frame count (the end of the last range line of X.frames, else the file's), sub-objects
0..the highest .sub<N> of its surfaces, no skins, no emitters. The file and its mapping are checked here as RM_LoadMd3 checks them, so a bad
file is rejected with the same message.
=================
*/
rmodel_t *RM_Md3Origin (rm_arena_t *arena, const char *name, const byte *buf, int len, rm_error_t *err)
{
	md3view_t	v;
	md3plan_t	plan;
	rmodel_t	*o;
	int			s, nf, maxobj = 0;

	memset (err, 0, sizeof(*err));
	memset (&v, 0, sizeof(v));
	if (!buf || !Md3_Parse (name, buf, len, &v, 0, err))
	{
		free (v.surf);
		return NULL;
	}
	for (s = 0; s < v.nsurf; s++)
		if (v.surf[s].has_obj)
		{
			if (v.surf[s].obj < 0 || v.surf[s].obj > 31)
			{
				Md3_Fail (err, name, "surface %i ('%s'): sub-object number %i is out of range (0 to 31)", s, v.surf[s].name, v.surf[s].obj);
				free (v.surf);
				return NULL;
			}
			if (v.surf[s].obj > maxobj)
				maxobj = v.surf[s].obj;
		}
	if (!Md3_FramePlan (name, &v, 0, &plan, err))
	{
		free (v.surf);
		return NULL;
	}
	free (v.surf);
	nf = plan.nf;
	Md3_FreePlan (&plan);
	o = (rmodel_t *)Gltf_Alloc (arena, sizeof(rmodel_t));
	o->source = RM_SRC_MDX;
	o->has_objects = 1;
	o->num_frames = nf;
	o->num_objects = maxobj + 1;
	o->maxobj = maxobj;
	o->md3 = 1;					// (RM_LoadMd3: a surface without .sub<N> is sub-object 0, not an error)
	return o;
}

// the format of a replacement kind, for messages ("glTF-only model", "MD3-only model")
const char *RM_RepFormat (int kind)
{
	return kind == RM_REP_MD3 ? "MD3" : "glTF";
}

/*
=================
RM_Md3Compare

The round-trip comparison of an MD3 converted from the original. Unlike RM_GltfCompare it does not ask for equal
vertex lists (an MD3 vertex belongs to one surface, so a vertex shared by two surfaces is two): it walks the triangle corners of both
models in draw order (the meshes in order, their indexes in order) and compares each corner of the replacement with the same corner
of the original in every frame: the position with the original's decode (byte * scale + translate, as the draw code), the table normal
index. The layout hash is RM_GltfCompare's (object, s, t per corner). Returns the number of failed checks (0: near).
=================
*/
static void Md3_OrigPos (const rmodel_t *o, int f, int pv, float *out)
{
	const rm_frame_t	*fr = &o->frames[f];
	int					k;

	for (k = 0; k < 3; k++)
		out[k] = RM_FileVert (o, f, pv, k) * fr->scale[k] + fr->translate[k];
}

// the index (into verts) of draw-order corner n, and the triangle's object, or -1 past the end
static int Md3_Corner (const rmodel_t *m, int n, int *object)
{
	int		i;

	for (i = 0; i < m->num_meshes; i++)
	{
		if (n < m->meshes[i].num_indexes)
		{
			*object = m->meshes[i].object;
			return m->indexes[m->meshes[i].first_index + n];
		}
		n -= m->meshes[i].num_indexes;
	}
	return -1;
}

int RM_Md3Compare (const rmodel_t *o, const rmodel_t *g, rm_md3cmp_t *c)
{
	rm_gltfcmp_t	gc;
	int				bad = 0, n, f, k, i;

	memset (c, 0, sizeof(*c));
	RM_GltfCompare (o, g, &gc);				// (the layout hashes)
	c->layout_o = gc.layout_o;
	c->layout_g = gc.layout_g;
	for (i = 0; i < o->num_meshes; i++)
		c->corners_o += o->meshes[i].num_indexes;
	for (i = 0; i < g->num_meshes; i++)
		c->corners_g += g->meshes[i].num_indexes;
	if (c->layout_o != c->layout_g)
		bad++;
	if (g->smooth)
		bad++;
	if (o->num_frames != g->num_frames || c->corners_o != c->corners_g || !g->fpos || !o->vframes || !g->vframes)
		return bad + 1;

	c->objects_same = 1;
	for (n = 0; n < c->corners_o; n++)
	{
		int		oo, go, ov = Md3_Corner (o, n, &oo), gv = Md3_Corner (g, n, &go);
		int		pv = o->verts[ov].posevert;

		if (oo != go)
			c->objects_same = 0;
		for (f = 0; f < o->num_frames; f++)
		{
			float		op[3];
			const float	*gp = g->fpos + ((size_t)f * g->num_poseverts + gv) * 3;
			int			over = 0;

			Md3_OrigPos (o, f, pv, op);
			for (k = 0; k < 3; k++)
			{
				double	d = fabs ((double)op[k] - (double)gp[k]);

				if (d > c->max_pos)
					c->max_pos = d;
				if (d > MD3_NEAR_POS)
					over = 1;
			}
			c->pos_over += over;
			c->norm_n++;
			if (RM_FileNormal (o, f, pv) == g->vframes[(size_t)f * g->num_poseverts + gv].lightnormalindex)
				c->norm_same++;
		}
	}
	if (!c->objects_same)
		bad++;
	if (c->pos_over || c->norm_same != c->norm_n)
		bad++;

	c->emit_same = o->num_emitters == g->num_emitters;
	for (i = 0; c->emit_same && i < o->num_emitters; i++)
	{
		const rm_emitter_t	*oe = &o->emitters[i], *ge = &g->emitters[i];

		if (oe->entry != ge->entry || oe->define != ge->define || oe->kind != ge->kind || oe->hidemask != ge->hidemask
			|| memcmp (oe->framemask, ge->framemask, sizeof(oe->framemask)))
			c->emit_same = 0;
		for (f = 0; f < o->num_frames; f++)
			for (k = 0; k < (oe->kind == 1 ? 3 : 1); k++)
			{
				float		op[3];
				const float	*gp = g->fpos + ((size_t)f * g->num_poseverts + ge->posevert[k]) * 3;
				double		d;

				Md3_OrigPos (o, f, oe->posevert[k], op);
				d = sqrt (((double)op[0] - gp[0]) * ((double)op[0] - gp[0]) + ((double)op[1] - gp[1]) * ((double)op[1] - gp[1])
					+ ((double)op[2] - gp[2]) * ((double)op[2] - gp[2]));
				if (d > c->max_marker)
					c->max_marker = d;
			}
	}
	if (!c->emit_same || c->max_marker > MD3_NEAR_POS)
		bad++;
	c->is_near = !bad;
	return bad;
}
