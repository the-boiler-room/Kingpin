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
 * gl_rmgltf.c: replacement models from glTF 2.0 (.glb) files.
 *
 * When the game asks for X.mdx / X.md2 the loader also looks for X.glb. The original is always loaded first (gl_rmload.c): it
 * supplies what the game, the server and the effects code depend on, which a replacement must not change:
 *   - the frame count and numbering (the replacement must carry exactly as many frames, else it is rejected),
 *   - the sfx emitter definitions and entries (types, timing, frame masks); only their attachment is remapped,
 *   - the sub-object structure (a primitive's extras.kingpin_subobject, default 0; part hiding and part skins work by number),
 *   - the skin names (skins keep coming from the engine's rules) and the per-object bounds (r_showbbox).
 * The .glb supplies the art: render vertices, triangles, texcoords and the position / normal of every vertex in every frame.
 *
 * Supported: vertex animation as morph targets, one target per game frame (what tools/models/mdx2gltf.py writes and
 * what a shape-key animation exported from Blender gives): frame k = base shape + target k. The animation channels are not
 * consulted. A mesh without targets is one frame. A mesh with a skin (JOINTS_0 / WEIGHTS_0, animation clips) is a skeletal
 * replacement (Gltf_LoadSkinned, gl_rmskel.c): its frames are poses of the clips, mapped by X.frames.
 *
 * What a vertex is. The draw path poses, lights and reflects per pose vertex. For a replacement every glTF vertex is a pose
 * vertex (rm_vert_t.posevert == its own index): no welding of vertices that share a position. Limit RM_MAX_POSEVERTS.
 *
 * Axes and winding. glTF (x, y, z) = Quake (x, z, -y), units unchanged (mdx2gltf's convention), so Quake (x, y, z) = glTF
 * (x, -z, y). The mesh node's world matrix is applied (identity for mdx2gltf output). glTF front faces are counter-clockwise,
 * the original strips are clockwise: indices are emitted as (a, c, b) unless the node's extras say "winding_reversed": false
 * (mdx2gltf keeps the original order for a model whose triangles already agree with its normals).
 *
 * Normals. The lighting code takes a normal index (162 table entries) per vertex per frame: it is the table entry nearest to the
 * glTF normal (target NORMAL added to the base). The glTF normals of mdx2gltf output are table entries, so the index round-trips.
 *
 * Robustness. Every count and offset comes through cgltf, which checks accessors against buffers (cgltf_validate);
 * the loader adds limits of its own. A bad file never crashes: the caller gets NULL and a one-line reason, and uses the original.
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_rmodel.h"
#include "gl_rmshare.h"

#if defined _MSC_VER
#pragma warning (push, 0)
#elif defined __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "cgltf.h"
#if defined _MSC_VER
#pragma warning (pop)
#elif defined __GNUC__
#pragma GCC diagnostic pop
#endif
#include "mikktspace.h"

#define GLTF_MAX_FILE		(256 << 20)
#define GLTF_MAX_BYTES		(512u << 20)		// vertex stream of all frames
#define GLTF_MAX_INDICES	3000000				// of all drawn primitives together
#define GLTF_MAX_ELEMENTS	(1 << 24)			// of one accessor: count * 16 floats stays below 2^30 bytes
#define GLTF_MAX_COORD		1e7f					// a position beyond this (or not finite) rejects the file
#define GLTF_POS_TOL		1e-4					// units: what RM_GltfCompare accepts as the same position (float rounding of base + delta is ~2e-6)
#define GLTF_POS_ULPS		2.0					// ... or this many float ulps of the model's largest coordinate, whichever is larger (one ulp is 1.2e-4 at a coordinate of 1000 or more, as in the car and helicopter models)
#define GLTF_ATTACH_WARN	1.0f				// units (an estimate)

cvar_t	*r_gltf;

//=============================================================================
// small helpers

// external buffers and images of a .gltf (or .glb) are read through the engine's file system (pak files and mod directories
// included), with a sandbox: a game-relative path, '/' separators, no drive, no scheme, no leading '/', '..' only inside the game tree.
// The reason a path was refused or not found, for the message
static char		gl_io_msg[200];

// path: the uri already joined to the model's folder and percent-decoded (cgltf_combine_paths, cgltf_decode_uri). out: the normalised game path.
// 1 ok, 0 refused (gl_io_msg)
static int Gltf_SafePath (const char *path, char *out, int outsize)
{
	char		tmp[MAX_QPATH * 2];
	char		*seg[64];
	int			nseg = 0, i, l = 0;
	char		*p, *q;

	if ((int)strlen (path) >= (int)sizeof(tmp))
	{
		_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "the path %.60s... is too long", path);
		return 0;
	}
	if (path[0] == '/' || strchr (path, ':') || strchr (path, '\\'))
	{
		_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "'%s': only relative paths with '/' are allowed (no drive, scheme or leading '/')", path);
		return 0;
	}
	strcpy (tmp, path);
	for (p = tmp; p && *p; p = q)
	{
		q = strchr (p, '/');
		if (q)
			*q++ = 0;
		if (!*p || !strcmp (p, "."))
			continue;
		if (!strcmp (p, ".."))
		{
			if (!nseg)
			{
				_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "'%s' leaves the game directory", path);
				return 0;
			}
			nseg--;
			continue;
		}
		if (nseg == 64)
			return 0;
		seg[nseg++] = p;
	}
	out[0] = 0;
	for (i = 0; i < nseg; i++)
	{
		int		n = (int)strlen (seg[i]);

		if (l + n + 2 > outsize)
		{
			_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "'%s': the path is too long", path);
			return 0;
		}
		if (i)
			out[l++] = '/';
		memcpy (out + l, seg[i], n);
		l += n;
		out[l] = 0;
	}
	return l > 0;
}

static cgltf_result Gltf_FsRead (const struct cgltf_memory_options *m, const struct cgltf_file_options *f, const char *path, cgltf_size *size, void **data)
{
	char	gp[MAX_QPATH];
	void	*buf = NULL;
	int		n;

	(void)m; (void)f;
	if (!Gltf_SafePath (path, gp, sizeof(gp)))
		return cgltf_result_io_error;
	n = ri.FS_LoadFile (gp, &buf);
	if (n <= 0 || !buf)
	{
		if (buf)
			ri.FS_FreeFile (buf);
		_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "%s not found", gp);
		return cgltf_result_file_not_found;
	}
	if (*size && (cgltf_size)n < *size)
	{
		ri.FS_FreeFile (buf);
		_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "%s is %i bytes, the buffer says %u", gp, n, (unsigned)*size);
		return cgltf_result_data_too_short;
	}
	*size = (cgltf_size)n;
	*data = buf;
	return cgltf_result_success;
}

static void Gltf_FsRelease (const struct cgltf_memory_options *m, const struct cgltf_file_options *f, void *data, cgltf_size size)
{
	(void)m; (void)f; (void)size;
	if (data)
		ri.FS_FreeFile (data);
}

static const char *Gltf_ResultName (cgltf_result r)
{
	switch (r)
	{
	case cgltf_result_data_too_short:	return "file too short or truncated";
	case cgltf_result_unknown_format:	return "not a glTF binary (or an unsupported buffer)";
	case cgltf_result_invalid_json:		return "invalid JSON";
	case cgltf_result_invalid_gltf:		return "invalid glTF (a required property is missing or an index is out of range)";
	case cgltf_result_invalid_options:	return "invalid options";
	case cgltf_result_file_not_found:	return "file not found";
	case cgltf_result_io_error:			return "external file refused";
	case cgltf_result_out_of_memory:	return "out of memory";
	case cgltf_result_legacy_gltf:		return "glTF 1.0 (not supported)";
	case cgltf_result_success:			return "ok";
	default:							return "unknown error";
	}
}

rmodel_t *Gltf_Fail (rm_error_t *err, const char *name, const char *fmt, ...)
{
	char		msg[240];
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg), fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	Com_sprintf (err->digest_msg, sizeof(err->digest_msg), "GLTF REJECTED: %s", msg);
	Com_sprintf (err->drop_msg, sizeof(err->drop_msg), "%s: %s", name, msg);
	return NULL;
}

// [offset, offset + size) inside total bytes, without overflow
static int Gltf_RangeFits (cgltf_size offset, cgltf_size size, cgltf_size total)
{
	return offset <= total && size <= total - offset;
}

static int Gltf_ViewFits (const cgltf_buffer_view *v)
{
	return v && v->buffer && Gltf_RangeFits (v->offset, v->size, v->buffer->size);
}

// after cgltf_validate, before any accessor is read: every accessor has at most GLTF_MAX_ELEMENTS elements, and its data
// (dense and sparse) lies inside its buffer views and their buffers. 1, else 0 and msg
int Gltf_AccessorsFit (const cgltf_data *data, char *msg, int msgsize)
{
	cgltf_size	i;

	for (i = 0; i < data->accessors_count; i++)
	{
		const cgltf_accessor		*a = &data->accessors[i];
		const cgltf_accessor_sparse	*s = &a->sparse;
		const cgltf_buffer_view		*v = a->buffer_view;
		cgltf_size					es = cgltf_calc_size (a->type, a->component_type);
		int							fits = 1;

		if (a->count > GLTF_MAX_ELEMENTS)
		{
			_snprintf (msg, msgsize, "accessor %u has more than %i elements", (unsigned)i, GLTF_MAX_ELEMENTS);
			msg[msgsize - 1] = 0;
			return 0;
		}
		if (v)
			fits = Gltf_ViewFits (v) && Gltf_RangeFits (a->offset, es, v->size)
				&& (!a->stride || a->count - 1 <= (v->size - a->offset - es) / a->stride);
		if (fits && a->is_sparse)
			fits = s->count <= a->count && Gltf_ViewFits (s->indices_buffer_view) && Gltf_ViewFits (s->values_buffer_view)
				&& Gltf_RangeFits (s->indices_byte_offset, s->count * cgltf_component_size (s->indices_component_type), s->indices_buffer_view->size)
				&& Gltf_RangeFits (s->values_byte_offset, s->count * es, s->values_buffer_view->size);
		if (!fits)
		{
			_snprintf (msg, msgsize, "accessor %u does not fit its buffer view", (unsigned)i);
			msg[msgsize - 1] = 0;
			return 0;
		}
	}
	return 1;
}

//=============================================================================
// extras: real JSON parsing. cgltf has already validated the file's JSON, so the text of an extras object (cgltf_extras::data,
// the documented way to read it) is well formed; these helpers walk it member by member, nested-aware, instead of searching for a substring.
//
// All the engine's keys live in ONE object, extras.kingpin: model, subobject, emitter, frames, winding_reversed. The flat keys of
// the earlier format (kingpin_model, kingpin_subobject, kingpin_emitter, kingpin_frames, winding_reversed at the top level of the extras) are
// still read for one release, each with a deprecation line (once per file and key). extras.kingpin_skin is gone (an error that names the
// replacement). An unknown extras.kingpin key, or a key of the wrong type, rejects the file.

static const char *Json_Ws (const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

// p at the opening quote: the pointer after the closing quote, NULL when malformed
static const char *Json_SkipString (const char *p)
{
	p++;
	while (*p && *p != '"')
	{
		if (*p == '\\' && p[1])
			p++;
		p++;
	}
	return *p == '"' ? p + 1 : NULL;
}

// the pointer after the value at p (any type), NULL when malformed
static const char *Json_Skip (const char *p, int depth)
{
	if (depth > 32)
		return NULL;
	p = Json_Ws (p);
	if (*p == '"')
		return Json_SkipString (p);
	if (*p == '{' || *p == '[')
	{
		char	close = *p == '{' ? '}' : ']';

		p = Json_Ws (p + 1);
		if (*p == close)
			return p + 1;
		for (;;)
		{
			if (close == '}')
			{
				if (*p != '"' || !(p = Json_SkipString (p)))
					return NULL;
				p = Json_Ws (p);
				if (*p != ':')
					return NULL;
				p++;
			}
			p = Json_Skip (p, depth + 1);
			if (!p)
				return NULL;
			p = Json_Ws (p);
			if (*p == ',')
			{
				p = Json_Ws (p + 1);
				continue;
			}
			return *p == close ? p + 1 : NULL;
		}
	}
	if (!*p)
		return NULL;
	while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
		p++;
	return p;
}

// the string at p (opening quote) decoded into out (escapes resolved; \uXXXX above 0x7f becomes '?'); returns the length, or -1 when it does not fit
static int Json_Decode (const char *p, char *out, int size)
{
	int		n = 0;

	for (p++; *p && *p != '"'; p++)
	{
		char	c = *p;

		if (c == '\\' && p[1])
		{
			p++;
			switch (*p)
			{
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'u':
				{
					unsigned	u = 0;
					int			i;

					for (i = 1; i <= 4 && p[i]; i++)
						u = u * 16 + (unsigned)(p[i] <= '9' ? p[i] - '0' : (p[i] | 32) - 'a' + 10);
					p += 4;
					c = u < 128 && u ? (char)u : '?';
				}
				break;
			default: c = *p; break;
			}
		}
		if (n >= size - 1)
			return -1;
		out[n++] = c;
	}
	out[n] = 0;
	return n;
}

// the value of member `key` of the object at obj (which must point at '{'); NULL when absent
static const char *Json_Member (const char *obj, const char *key)
{
	const char	*p;
	char		k[64];

	if (!obj)
		return NULL;
	p = Json_Ws (obj);
	if (*p != '{')
		return NULL;
	p = Json_Ws (p + 1);
	while (*p == '"')
	{
		int		n = Json_Decode (p, k, sizeof(k));

		p = Json_SkipString (p);
		if (!p)
			return NULL;
		p = Json_Ws (p);
		if (*p != ':')
			return NULL;
		p = Json_Ws (p + 1);
		if (n >= 0 && !strcmp (k, key))
			return p;
		p = Json_Skip (p, 0);
		if (!p)
			return NULL;
		p = Json_Ws (p);
		if (*p != ',')
			break;
		p = Json_Ws (p + 1);
	}
	return NULL;
}

// walks the members of an object: *pos starts at the object, returns the next member's key (decoded into key) and the value's pointer, 0 at the end
static int Json_NextMember (const char **pos, char *key, int keysize, const char **value)
{
	const char	*p = Json_Ws (*pos);

	if (*p == '{')
		p = Json_Ws (p + 1);
	else if (*p == ',')
		p = Json_Ws (p + 1);
	else
		return 0;
	if (*p != '"')
		return 0;
	if (Json_Decode (p, key, keysize) < 0)
		key[0] = 0;
	p = Json_SkipString (p);
	if (!p)
		return 0;
	p = Json_Ws (p);
	if (*p != ':')
		return 0;
	*value = Json_Ws (p + 1);
	p = Json_Skip (*value, 0);
	if (!p)
		return 0;
	*pos = p;
	return 1;
}

// typed readers of a value: 1 ok, 0 not of that type
static int Json_Int (const char *v, int *out)
{
	char	*end;
	double	d;

	if (!v || (*v != '-' && (*v < '0' || *v > '9')))
		return 0;
	d = strtod (v, &end);
	if (end == v || d != floor (d) || d < -1e9 || d > 1e9)
		return 0;
	*out = (int)d;
	return 1;
}

static int Json_Bool (const char *v, int *out)
{
	if (!v)
		return 0;
	if (!strncmp (v, "true", 4))
		*out = 1;
	else if (!strncmp (v, "false", 5))
		*out = 0;
	else
		return 0;
	return 1;
}

// the engine's keys in the extras
enum { GK_MODEL, GK_SUBOBJECT, GK_EMITTER, GK_FRAMES, GK_WINDING, GK_MORPH, GK_DRAW, GK_SHADING, GK_EMITTER_FRAMES, GK_NUM };
static const char *const gk_name[GK_NUM] = { "model", "subobject", "emitter", "frames", "winding_reversed", "morph", "draw", "shading", "emitter_frames" };
static const char *const gk_flat[GK_NUM] = { "kingpin_model", "kingpin_subobject", "kingpin_emitter", "kingpin_frames", "winding_reversed", NULL, NULL, NULL, NULL };

static int	Gltf_FrameList (const char *s, int nframes, byte *mask, char *msg, int msgsize);
static void	Gltf_FrameText (const byte *mask, int nframes, char *out, int size);
#define GLTF_EMITTER_FRAMES_MAX	256		// characters of extras.kingpin.emitter_frames

static const char	*gl_label = "";			// the file's name in messages
static const char	*gl_gpath = "";			// the file's game path (external files are resolved against its folder)
static int			gl_report;				// diagnostics are printed (the real pass, not the sizing pass)
static unsigned		gl_depr_seen;			// deprecation lines already given for this file (bit per GK_*)

static const char *Gltf_Extras (const cgltf_extras *x)
{
	return x->data;
}

// the value of an engine key: extras.kingpin.KEY, else the deprecated flat key; NULL when absent. *where says which, for the messages.
static const char *Gltf_KpValue (const cgltf_extras *x, int k, int *flat)
{
	const char	*json = Gltf_Extras (x), *kp, *v;

	*flat = 0;
	if (!json)
		return NULL;
	kp = Json_Member (json, "kingpin");
	v = kp ? Json_Member (kp, gk_name[k]) : NULL;
	if (v)
		return v;
	v = gk_flat[k] ? Json_Member (json, gk_flat[k]) : NULL;		// (keys added in format version 1 have no flat spelling)
	if (v)
	{
		*flat = 1;
		if (gl_report && !(gl_depr_seen & (1u << k)))
		{
			gl_depr_seen |= 1u << k;
			RM_Diag (RMD_DEPRECATED, gl_label, 0, "extras key \"%s\" is deprecated (removed in the next format version): write extras.kingpin.%s", gk_flat[k], gk_name[k]);
		}
	}
	return v;
}

// 1 found, 0 absent, -1 present but not an integer
static int Gltf_KpInt (const cgltf_extras *x, int k, int *out)
{
	int			flat;
	const char	*v = Gltf_KpValue (x, k, &flat);

	if (!v)
		return 0;
	return Json_Int (v, out) ? 1 : -1;
}

static int Gltf_KpBool (const cgltf_extras *x, int k, int *out)
{
	int			flat;
	const char	*v = Gltf_KpValue (x, k, &flat);

	if (!v)
		return 0;
	return Json_Bool (v, out) ? 1 : -1;
}

// 1 found, 0 absent, -1 not a string (or too long)
static int Gltf_KpString (const cgltf_extras *x, int k, char *out, int size)
{
	int			flat;
	const char	*v = Gltf_KpValue (x, k, &flat);

	if (!v)
		return 0;
	if (*v != '"')
		return -1;
	return Json_Decode (v, out, size) >= 0 ? 1 : -1;
}

// the extras of one glTF object against the key set: an unknown extras.kingpin key, a removed key or a non-object extras.kingpin is an error.
// Returns NULL when fine, else a message (in buf).
static const char *Gltf_CheckExtras (const cgltf_extras *x, const char *what, char *buf, int size)
{
	const char	*json = Gltf_Extras (x), *pos, *v, *kp;
	char		key[64];
	int			i;

	if (!json)
		return NULL;
	pos = json;
	while (Json_NextMember (&pos, key, sizeof(key), &v))
	{
		if (!strcmp (key, "kingpin"))
		{
			const char	*kpos;
			char		k2[64];
			const char	*v2;

			kp = v;
			if (*kp != '{')
			{
				_snprintf (buf, size, "%s: extras.kingpin must be an object", what);
				buf[size - 1] = 0;
				return buf;
			}
			kpos = kp;
			while (Json_NextMember (&kpos, k2, sizeof(k2), &v2))
			{
				for (i = 0; i < GK_NUM; i++)
					if (!strcmp (k2, gk_name[i]))
						break;
				if (i == GK_NUM)
				{
					if (!strcmp (k2, "skin"))
						_snprintf (buf, size, "%s: extras.kingpin.skin does not exist: write 'skin = embedded' (or a path) in the model's X.mdx.props", what);
					else
						_snprintf (buf, size, "%s: unknown key extras.kingpin.%s (known: model, subobject, emitter, frames, winding_reversed, morph, draw, shading, emitter_frames)", what, k2);
					buf[size - 1] = 0;
					return buf;
				}
			}
		}
		else if (!strcmp (key, "kingpin_skin"))
		{
			_snprintf (buf, size, "%s: extras.kingpin_skin was removed (format version 1): write 'skin = embedded' (or 'skin = PATH') in the model's X.mdx.props", what);
			buf[size - 1] = 0;
			return buf;
		}
		else if (!strncmp (key, "kingpin_", 8))
		{
			for (i = 0; i < GK_NUM; i++)
				if (gk_flat[i] && !strcmp (key, gk_flat[i]))
					break;
			if (i == GK_NUM)
			{
				_snprintf (buf, size, "%s: unknown key extras.%s (the keys live in extras.kingpin: model, subobject, emitter, frames, winding_reversed)", what, key);
				buf[size - 1] = 0;
				return buf;
			}
		}
	}
	return NULL;
}

// glTF (x, y, z) -> Quake (x, -z, y)
static void Gltf_ToQuake (const float *g, float *q)
{
	q[0] = g[0];
	q[1] = -g[2];
	q[2] = g[1];
}

int Gltf_NormalIndex (const float *n)
{
	int		i, best = 0;
	float	bd = -1e30f;

	for (i = 0; i < NUMVERTEXNORMALS; i++)
	{
		float	d = n[0] * r_avertexnormals[i][0] + n[1] * r_avertexnormals[i][1] + n[2] * r_avertexnormals[i][2];

		if (d > bd)
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

static const cgltf_accessor *Gltf_TargetAttr (const cgltf_primitive *prim, int k, cgltf_attribute_type type)
{
	cgltf_size		i;

	for (i = 0; i < prim->targets[k].attributes_count; i++)
		if (prim->targets[k].attributes[i].type == type && prim->targets[k].attributes[i].index == 0)
			return prim->targets[k].attributes[i].data;
	return NULL;
}

// returns malloc'd floats (count * comps), or NULL
static float *Gltf_Unpack (const cgltf_accessor *a, int comps)
{
	cgltf_size	n = a->count * comps;
	float		*f;

	if (n == 0)
		return NULL;
	f = (float *)malloc (n * sizeof(float));
	if (!f)
		return NULL;
	if (cgltf_accessor_unpack_floats (a, f, n) != n)
	{
		free (f);
		return NULL;
	}
	return f;
}

// "emitter_<k>..." with k not followed by another digit (also the MD3 tag names, gl_rmmd3.c)
int Gltf_EmitterNodeNumber (const char *name)
{
	int		k = 0, n = 0;

	if (!name || strncmp (name, "emitter_", 8))
		return -1;
	name += 8;
	while (*name >= '0' && *name <= '9' && n < 6)
	{
		k = k * 10 + (*name - '0');
		name++;
		n++;
	}
	if (!n || (*name >= '0' && *name <= '9'))
		return -1;
	return k;
}

//=============================================================================
// the loader

typedef struct
{
	const cgltf_primitive	*prim;			// representative primitive of this vertex set
	int						dn;				// the drawn mesh node it belongs to
	int						base, count;
} gvset_t;

// per drawn mesh node of a morph replacement
typedef struct
{
	int		nt;							// morph targets of the node's mesh
	float	*mw;						// "animation": [frames][nt] weights (malloc'd), NULL: target k is frame k (or a static node)
	int		manim;
	float	M[16], M3[9], N3[9];		// world matrix (column-major), its linear part [row][col], the normal matrix (inverse transpose)
	int		identity;					// the world matrix is the identity (mdx2gltf output: no arithmetic touches the values)
	int		flip;						// emit triangles (a, c, b): the file's counter-clockwise faces become the engine's clockwise ones
	int		detneg;						// the linear part has a negative determinant (a mirrored node: tangent w flips)
} gmorph_t;

// what every replacement model takes from the original: the source kind, the header values the game reads, the sub-object count, the skin names
// and the per-frame sub-object boxes
void Gltf_CopyOriginal (rm_arena_t *arena, rmodel_t *rm, const rmodel_t *orig)
{
	rm->source = orig->source;
	rm->has_objects = orig->has_objects;
	rm->hdr_ofs_end = orig->hdr_ofs_end;
	rm->hdr_num_skins = orig->hdr_num_skins;
	rm->hdr_num_glcmds = orig->hdr_num_glcmds;
	rm->hdr_num_st = orig->hdr_num_st;
	rm->hdr_num_tris = orig->hdr_num_tris;
	rm->hdr_num_sfxdefines = orig->hdr_num_sfxdefines;
	rm->hdr_num_sfxentries = orig->hdr_num_sfxentries;
	rm->num_objects = orig->num_objects;
	rm->synth_origin = orig->synth_origin;
	if (orig->num_skinnames > 0)
	{
		rm->num_skinnames = orig->num_skinnames;
		rm->skinnames = (char (*)[MAX_SKINNAME])RM_AllocArray (arena, orig->num_skinnames, MAX_SKINNAME);
		memcpy (rm->skinnames, orig->skinnames, (size_t)orig->num_skinnames * MAX_SKINNAME);
	}
	if (orig->object_bounds && orig->num_objects > 0)
	{
		size_t	n = (size_t)orig->num_objects * orig->num_frames * sizeof(dmdxbbox_t);

		rm->object_bounds = (dmdxbbox_t *)RM_Alloc (arena, n);
		memcpy (rm->object_bounds, orig->object_bounds, n);
	}
}

static float Gltf_Dist2 (const float *a, const float *b)
{
	float	x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];

	return x * x + y * y + z * z;
}

// position of an original pose vertex in frame f (the decode GL_LerpVerts_SameFrame does at backlerp 0)
static void Gltf_OrigPos2 (const rmodel_t *orig, int f, int posevert, float *out)
{
	const rm_frame_t	*fr = &orig->frames[f];
	int					k;

	for (k = 0; k < 3; k++)
		out[k] = RM_FileVert (orig, f, posevert, k) * fr->scale[k] + fr->translate[k];
}

// squared distance, summed over all frames, between the path of original pose vertex opv and the path of replacement vertex v
static double Gltf_PathError (const rmodel_t *orig, int opv, const rmodel_t *rm, int v)
{
	double	sum = 0;
	int		f;

	for (f = 0; f < rm->num_frames; f++)
	{
		float	op[3];

		Gltf_OrigPos2 (orig, f, opv, op);
		sum += Gltf_Dist2 (op, rm->fpos + ((size_t)f * rm->num_poseverts + v) * 3);
	}
	return sum;
}

#define GLTF_TIE2	1e-6f		// vertices within 1e-3 units of the nearest one are ties

/*
The vertex of the replacement (frame 0) nearest to p, skipping `skip[0..nskip)`; returns its index, *d2 the squared distance.
Vertices that tie (coincide in frame 0 but belong to different parts of the animation) are told apart by how well their paths follow
the path of the original pose vertex opv (opv < 0: no tie-break, the lowest index wins).
*/
static int Gltf_Nearest (const rmodel_t *rm, const float *p, const int *skip, int nskip, const rmodel_t *orig, int opv, float *d2)
{
	int		v, k, best = -1;
	float	bd = 3.4e38f;
	double	be = 0;

	for (v = 0; v < rm->num_poseverts; v++)
	{
		float	d;

		for (k = 0; k < nskip; k++)
			if (skip[k] == v)
				break;
		if (k < nskip)
			continue;
		d = Gltf_Dist2 (rm->fpos + v * 3, p);
		if (d < bd)
		{
			bd = d;
			best = v;
		}
	}
	*d2 = bd;
	if (best < 0 || opv < 0)
		return best;
	be = Gltf_PathError (orig, opv, rm, best);
	for (v = best + 1; v < rm->num_poseverts; v++)
	{
		double	e;

		if (Gltf_Dist2 (rm->fpos + v * 3, p) > bd + GLTF_TIE2)
			continue;
		for (k = 0; k < nskip; k++)
			if (skip[k] == v)
				break;
		if (k < nskip)
			continue;
		e = Gltf_PathError (orig, opv, rm, v);
		if (e < be)
		{
			be = e;
			best = v;
		}
	}
	return best;
}

// frame-0 position of an original pose vertex (the decode the draw code uses)
static void Gltf_OrigPos (const rmodel_t *orig, int posevert, float *out)
{
	const rm_frame_t	*f = &orig->frames[0];
	int					k;

	for (k = 0; k < 3; k++)
		out[k] = RM_FileVert (orig, 0, posevert, k) * f->scale[k] + f->translate[k];
}

// the mesh nodes the model draws, for Gltf_BelongsTo
static const cgltf_node	*const *gl_dn;
static int				gl_ndn;

static int Gltf_IsDrawn (const cgltf_node *n)
{
	int		i;

	for (i = 0; i < gl_ndn; i++)
		if (gl_dn[i] == n)
			return 1;
	return 0;
}

// a node counts for the model unless it hangs under a mesh node the model does not draw (a .glb may carry several models)
static int Gltf_BelongsTo (const cgltf_node *n, const cgltf_node *mesh_node)
{
	const cgltf_node	*a;
	int					depth = 0;

	for (a = n->parent; a && depth < 64; a = a->parent, depth++)
		if (a != mesh_node && a->mesh && !Gltf_IsDrawn (a))
			return 0;
	return 1;
}

static const cgltf_node *Gltf_FindEmitterNode (const cgltf_data *data, const cgltf_node *mesh_node, int entry, float *pos_quake, const char **nodename)
{
	cgltf_size	i;

	for (i = 0; i < data->nodes_count; i++)
	{
		const cgltf_node	*n = &data->nodes[i];
		int					k = -1;
		float				m[16], g[3];

		if (Gltf_KpInt (&n->extras, GK_EMITTER, &k) != 1)
			k = Gltf_EmitterNodeNumber (n->name);
		if (k != entry || n == mesh_node || !Gltf_BelongsTo (n, mesh_node))
			continue;
		cgltf_node_transform_world (n, m);
		g[0] = m[12]; g[1] = m[13]; g[2] = m[14];
		Gltf_ToQuake (g, pos_quake);
		*nodename = n->name ? n->name : "(unnamed)";
		return n;
	}
	return NULL;
}

void Gltf_AttachEmitters (rm_arena_t *arena, rmodel_t *rm, const rmodel_t *orig, const cgltf_data *data, const cgltf_node *mesh_node, const char *name, int verbose)
{
	int		i, j;

	rm->num_emitterdefs = orig->num_emitterdefs;
	if (orig->num_emitterdefs > 0)
	{
		rm->emitterdefs = (sfxdef_t *)RM_AllocArray (arena, orig->num_emitterdefs, sizeof(sfxdef_t));
		memcpy (rm->emitterdefs, orig->emitterdefs, orig->num_emitterdefs * sizeof(sfxdef_t));
	}
	if (orig->num_emitters <= 0)
		return;
	rm->emitters = (rm_emitter_t *)RM_AllocArray (arena, orig->num_emitters, sizeof(rm_emitter_t));

	for (i = 0; i < orig->num_emitters; i++)
	{
		const rm_emitter_t	*oe = &orig->emitters[i];
		rm_emitter_t		*ne = &rm->emitters[rm->num_emitters];
		float				at[3][3], node_pos[3], maxd = 0;
		const char			*node = NULL;
		const cgltf_node	*enode = NULL;
		int					ncorner = oe->kind == 1 ? 3 : 1, chosen[3], ok = 1;

		*ne = *oe;
		for (j = 0; j < 3; j++)
			ne->posevert[j] = 0;
		ne->attach_dist = 0;

		if (oe->kind == 1 && rm->num_poseverts < 3)
			ok = 0;

		if (ok && data && (enode = Gltf_FindEmitterNode (data, mesh_node, oe->entry, node_pos, &node)) != NULL)
		{
			// explicit node: its frame-0 position is the attachment point; the vertex(es) nearest to it carry the effect through the frames
			float	d2;

			for (j = 0; j < ncorner; j++)
			{
				chosen[j] = Gltf_Nearest (rm, node_pos, chosen, j, orig, oe->posevert[j], &d2);
				if (chosen[j] < 0)
					ok = 0;
				else if (d2 > maxd)
					maxd = d2;
			}
		}
		else if (ok)
		{
			// automatic: the replacement vertex nearest, in frame 0, to the original's vertex (kind 0) or to each corner (kind 1)
			for (j = 0; j < ncorner; j++)
			{
				float	d2;

				Gltf_OrigPos (orig, oe->posevert[j], at[j]);
				chosen[j] = Gltf_Nearest (rm, at[j], chosen, j, orig, oe->posevert[j], &d2);
				if (chosen[j] < 0)
					ok = 0;
				else if (d2 > maxd)
					maxd = d2;
			}
		}
		if (!ok)
		{
			rm->report.dropped_emitters++;
			R_Printf (PRINT_ALL, "%s: warning: sfx entry %i dropped, no vertex to attach it to\n", name, oe->entry);
			memset (ne, 0, sizeof(*ne));
			continue;
		}
		for (j = 0; j < ncorner; j++)
			ne->posevert[j] = (unsigned int)chosen[j];
		ne->attach_dist = (float)sqrt (maxd);
		if (enode)
		{
			// the replacement's own frames for this entry (checked in Gltf_Preflight)
			char	fv[GLTF_EMITTER_FRAMES_MAX + 1], msg[160];
			byte	mask[128];

			if (Gltf_KpString (&enode->extras, GK_EMITTER_FRAMES, fv, sizeof(fv)) > 0 && Gltf_FrameList (fv, orig->num_frames, mask, msg, sizeof(msg)))
			{
				if (gl_report)
				{
					char	was[160], now[160];

					Gltf_FrameText (oe->framemask, orig->num_frames, was, sizeof(was));
					Gltf_FrameText (mask, orig->num_frames, now, sizeof(now));
					RM_Diag (RMD_NOTE, gl_label, 0, "sfx entry %i (type %i) plays on frames %s (extras.kingpin.emitter_frames of node '%s'); the original: %s",
						oe->entry, rm->emitterdefs ? rm->emitterdefs[oe->define].type : -1, now, node, was);
				}
				memcpy (ne->framemask, mask, sizeof(ne->framemask));
			}
		}
		if (verbose)
		{
			R_Printf (PRINT_DEVELOPER, "%s: sfx entry %i (kind %i) -> vertex %i%s at distance %.4f%s%s\n", name, oe->entry, oe->kind,
				chosen[0], ncorner == 3 ? " (+2)" : "", ne->attach_dist, node ? ", explicit node " : ", nearest to the original", node ? node : "");
			if (ne->attach_dist > GLTF_ATTACH_WARN)
				R_Printf (PRINT_ALL, "%s: warning: sfx entry %i attached %.2f units from the original attachment point\n", name, oe->entry, ne->attach_dist);
		}
		rm->num_emitters++;
	}
}

// 1 + the index of the primitive's material in the file, 0 for none
static int Gltf_PrimMaterial (const cgltf_data *data, const cgltf_primitive *p)
{
	if (!p->material || p->material < data->materials || p->material >= data->materials + data->materials_count)
		return 0;
	return (int)(p->material - data->materials) + 1;
}

// the sub-object number of a primitive (the MDX part number that hides, skins and bounds work by): extras.kingpin.subobject on the primitive, else
// on its material, else the material's name ending in ".sub<N>" (a name Blender authors can set; Blender's own ".001" duplicate suffix may follow).
// Returns 1 with *obj set; 0 when the file says nothing (*obj = 0).
int Gltf_NameSubobject (const char *name, int *obj)
{
	const char	*p, *last = NULL;
	char		*end;
	long		v;

	if (!name)
		return 0;
	for (p = name; (p = strstr (p, ".sub")) != NULL; p += 4)
		last = p;
	if (!last || last[4] < '0' || last[4] > '9')
		return 0;
	v = strtol (last + 4, &end, 10);
	if (*end == '.' && end[1] >= '0' && end[1] <= '9')
	{
		end++;
		while (*end >= '0' && *end <= '9')
			end++;
	}
	if (*end || v > 99999)
		return 0;
	*obj = (int)v;
	return 1;
}

static int Gltf_PrimSubobject (const cgltf_data *data, const cgltf_primitive *p, int *obj)
{
	*obj = 0;
	if (Gltf_KpInt (&p->extras, GK_SUBOBJECT, obj) > 0)
		return 1;
	if (p->material && p->material >= data->materials && p->material < data->materials + data->materials_count)
	{
		if (Gltf_KpInt (&p->material->extras, GK_SUBOBJECT, obj) > 0)
			return 1;
		if (Gltf_NameSubobject (p->material->name, obj))
			return 1;
	}
	*obj = 0;
	return 0;
}

//=============================================================================
// fail early: what the loader cannot honour is rejected with one message naming the problem, or, for features that are only not
// drawn yet, announced once with one console line each. Nothing is silently dropped.

#define GLTF_MAX_MATERIALS	512

// extras.kingpin.emitter_frames, "4 5", "0-3 30" or "all": the frames (below nframes) into a 128-byte frame mask (bit 0x80 >> (f & 7)
// of byte f >> 3). Returns 1, or 0 with a message (the value is quoted by the caller).

static int Gltf_FrameList (const char *s, int nframes, byte *mask, char *msg, int msgsize)
{
	const char	*p = s;
	int			any = 0;

	memset (mask, 0, 128);
	while (*p == ' ' || *p == '\t')
		p++;
	if (!strcmp (p, "all") || (!strncmp (p, "all", 3) && (p[3] == ' ' || p[3] == '\t') && !p[3 + strspn (p + 3, " \t")]))
	{
		int		f;

		for (f = 0; f < nframes && f < 1024; f++)
			mask[f >> 3] |= 0x80 >> (f & 7);
		return 1;
	}
	while (*p)
	{
		char		word[32], *end;
		int			n = 0;
		long		a, b;

		while (*p && *p != ' ' && *p != '\t')
		{
			if (n < (int)sizeof(word) - 1)
				word[n++] = *p;
			p++;
		}
		word[n] = 0;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!strcmp (word, "all"))
		{
			_snprintf (msg, msgsize, "'all' stands alone");
			msg[msgsize - 1] = 0;
			return 0;
		}
		if (!(word[0] >= '0' && word[0] <= '9'))
			goto bad;
		a = strtol (word, &end, 10);
		b = a;
		if (*end == '-')
		{
			if (!(end[1] >= '0' && end[1] <= '9'))
				goto bad;
			b = strtol (end + 1, &end, 10);
		}
		if (*end)
			goto bad;
		if (b < a)
		{
			_snprintf (msg, msgsize, "the range '%s' runs backwards", word);
			msg[msgsize - 1] = 0;
			return 0;
		}
		if (b >= nframes)
		{
			_snprintf (msg, msgsize, "frame %ld is beyond the original's %i frames (0 to %i)", b, nframes, nframes - 1);
			msg[msgsize - 1] = 0;
			return 0;
		}
		for (; a <= b; a++)
			mask[a >> 3] |= 0x80 >> (a & 7);
		any = 1;
		continue;
	bad:
		_snprintf (msg, msgsize, "'%s' is not a frame number, a range FIRST-LAST or 'all'", word);
		msg[msgsize - 1] = 0;
		return 0;
	}
	if (!any)
	{
		_snprintf (msg, msgsize, "names no frame");
		msg[msgsize - 1] = 0;
		return 0;
	}
	return 1;
}

// a frame mask as text: "4 5", "0-3 30" (runs of three or more as ranges); "none" when empty
static void Gltf_FrameText (const byte *mask, int nframes, char *out, int size)
{
	int		f = 0, n = 0;

	out[0] = 0;
	if (nframes > 1024)
		nframes = 1024;
	while (f < nframes)
	{
		int		e;

		if (!(mask[f >> 3] & (0x80 >> (f & 7))))
		{
			f++;
			continue;
		}
		for (e = f; e + 1 < nframes && (mask[(e + 1) >> 3] & (0x80 >> ((e + 1) & 7))); e++)
			;
		if (n < size - 1)
		{
			if (e - f >= 2)
				n += _snprintf (out + n, size - 1 - n, "%s%i-%i", n ? " " : "", f, e);
			else if (e > f)
				n += _snprintf (out + n, size - 1 - n, "%s%i %i", n ? " " : "", f, e);
			else
				n += _snprintf (out + n, size - 1 - n, "%s%i", n ? " " : "", f);
			if (n > size - 1)
				n = size - 1;
		}
		f = e + 1;
	}
	out[size - 1] = 0;
	if (!out[0])
		_snprintf (out, size - 1, "none");
}

// the extras of one glTF object: unknown keys, wrong types. Returns 0 after Gltf_Fail
static int Gltf_CheckExtrasOf (const cgltf_extras *x, const char *what, rm_error_t *err, const char *name)
{
	char		buf[200];
	const char	*bad;
	int			v;
	const char	*sv;

	if (!x->data)
		return 1;
	bad = Gltf_CheckExtras (x, what, buf, sizeof(buf));
	if (bad)
	{
		Gltf_Fail (err, name, "%s", bad);
		return 0;
	}
	if (Gltf_KpInt (x, GK_SUBOBJECT, &v) < 0 || Gltf_KpInt (x, GK_EMITTER, &v) < 0)
	{
		Gltf_Fail (err, name, "%s: extras.kingpin.subobject / emitter must be a whole number", what);
		return 0;
	}
	if (Gltf_KpBool (x, GK_WINDING, &v) < 0)
	{
		Gltf_Fail (err, name, "%s: extras.kingpin.winding_reversed must be true or false", what);
		return 0;
	}
	if (Gltf_KpBool (x, GK_DRAW, &v) < 0)
	{
		Gltf_Fail (err, name, "%s: extras.kingpin.draw must be true or false", what);
		return 0;
	}
	sv = Gltf_KpValue (x, GK_MODEL, &v);
	if (sv && *sv != '"')
	{
		Gltf_Fail (err, name, "%s: extras.kingpin.model must be a string", what);
		return 0;
	}
	sv = Gltf_KpValue (x, GK_FRAMES, &v);
	if (sv && *sv != '"')
	{
		Gltf_Fail (err, name, "%s: extras.kingpin.frames must be a string", what);
		return 0;
	}
	{
		char	mv[32];
		int		r = Gltf_KpString (x, GK_MORPH, mv, sizeof(mv));

		if (r < 0 || (r > 0 && strcmp (mv, "frames") && strcmp (mv, "animation")))
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.morph must be \"frames\" or \"animation\"", what);
			return 0;
		}
	}
	{
		// extras.kingpin.emitter_frames, a string frame list (the frame count is checked against the original in Gltf_Preflight)
		char	fv[GLTF_EMITTER_FRAMES_MAX + 1], msg[160];
		byte	mask[128];
		int		r = Gltf_KpString (x, GK_EMITTER_FRAMES, fv, sizeof(fv));

		if (r < 0)
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.emitter_frames must be a string of at most %i characters: frame numbers and ranges (\"4 5\", \"0-3 30\") or \"all\"",
				what, GLTF_EMITTER_FRAMES_MAX);
			return 0;
		}
		if (r > 0 && !Gltf_FrameList (fv, 1024, mask, msg, sizeof(msg)))
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.emitter_frames \"%s\": %s", what, fv, msg);
			return 0;
		}
	}
	{
		// extras.kingpin.shading = "retail" | "pbr", on a material only
		char	sv2[32];
		int		r = Gltf_KpString (x, GK_SHADING, sv2, sizeof(sv2));

		if (r < 0)
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.shading must be a string, \"retail\" or \"pbr\"", what);
			return 0;
		}
		if (r > 0 && strcmp (sv2, "retail") && strcmp (sv2, "pbr"))
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.shading is \"%s\": the values are \"retail\" and \"pbr\"", what, sv2);
			return 0;
		}
		if (r > 0 && strncmp (what, "material '", 10))
		{
			Gltf_Fail (err, name, "%s: extras.kingpin.shading belongs on a material (Blender: a custom property of the material)", what);
			return 0;
		}
	}
	return 1;
}

// the game path of an image referenced by uri (relative to the model's file); 0 refused (gl_io_msg)
static int Gltf_ImagePath (const char *uri, char *out, int outsize)
{
	char		joined[MAX_QPATH * 2];
	const char	*slash = strrchr (gl_gpath, '/');
	int			dl = slash ? (int)(slash - gl_gpath) + 1 : 0;

	if ((int)strlen (uri) + dl >= (int)sizeof(joined))
	{
		_snprintf (gl_io_msg, sizeof(gl_io_msg) - 1, "the image uri is too long");
		return 0;
	}
	memcpy (joined, gl_gpath, dl);
	strcpy (joined + dl, uri);
	cgltf_decode_uri (joined + dl);
	return Gltf_SafePath (joined, out, outsize);
}

static int Gltf_ImageOk (const cgltf_texture_view *tv, const char *slot, const cgltf_material *m, rm_error_t *err, const char *name)
{
	const cgltf_image	*im;
	const char			*mt;

	if (!tv->texture)
		return 1;
	im = tv->texture->image;
	if (!im)
	{
		Gltf_Fail (err, name, "material '%s': the %s texture has no PNG or JPEG image source (WebP, KTX2 and other sources are not supported)", m->name ? m->name : "?", slot);
		return 0;
	}
	mt = im->mime_type;
	if (im->uri && !strncmp (im->uri, "data:", 5))
	{
		// a data: URI; its media type says what it is
		if (!strncmp (im->uri, "data:image/png;", 15))
			mt = "image/png";
		else if (!strncmp (im->uri, "data:image/jpeg;", 16))
			mt = "image/jpeg";
		else
			mt = "of another type";
		if (!strstr (im->uri, ";base64,"))
		{
			Gltf_Fail (err, name, "image '%s' (%s of material '%s'): a data: URI must be base64", im->name ? im->name : "?", slot, m->name ? m->name : "?");
			return 0;
		}
	}
	else if (im->uri)
	{
		// a file beside the model, through the file system
		char		gp[MAX_QPATH];
		const char	*dot;

		if (!Gltf_ImagePath (im->uri, gp, sizeof(gp)))
		{
			Gltf_Fail (err, name, "image '%s' (%s of material '%s'): %s", im->name ? im->name : "?", slot, m->name ? m->name : "?", gl_io_msg);
			return 0;
		}
		dot = strrchr (gp, '.');
		if (!im->mime_type)
			mt = dot && !_stricmp (dot, ".png") ? "image/png" : dot && (!_stricmp (dot, ".jpg") || !_stricmp (dot, ".jpeg")) ? "image/jpeg" : NULL;
		if (ri.FS_LoadFile (gp, NULL) <= 0)
			RM_Diag (RMD_IGNORED, name, 0, "image '%s' (%s of material '%s'): %s not found (drawn without it)", im->name ? im->name : "?", slot, m->name ? m->name : "?", gp);
	}
	else if (!im->buffer_view)
	{
		Gltf_Fail (err, name, "image '%s' (%s of material '%s') has no data", im->name ? im->name : "?", slot, m->name ? m->name : "?");
		return 0;
	}
	if (!mt || (strcmp (mt, "image/png") && strcmp (mt, "image/jpeg")))
	{
		Gltf_Fail (err, name, "image '%s' (%s of material '%s') is %s: only PNG and JPEG are supported", im->name ? im->name : "?", slot, m->name ? m->name : "?",
			mt ? mt : "of an unknown type");
		return 0;
	}
	return 1;
}

// the TEXCOORD set a texture view samples: KHR_texture_transform's texCoord overrides the textureInfo's (KHR_texture_transform, "texCoord")
static int Gltf_ViewSet (const cgltf_texture_view *tv)
{
	if (tv->has_transform && tv->transform.has_texcoord)
		return tv->transform.texcoord;
	return tv->texcoord;
}

// the texture coordinates a primitive is drawn with: the set its material's textures sample (one set per material, checked by Gltf_Preflight)
static const cgltf_accessor *Gltf_PrimUv (const cgltf_primitive *p)
{
	const cgltf_material	*m = p->material;
	int						set = 0;

	if (m)
	{
		if (m->has_pbr_metallic_roughness && m->pbr_metallic_roughness.base_color_texture.texture)
			set = Gltf_ViewSet (&m->pbr_metallic_roughness.base_color_texture);
		else if (m->has_pbr_metallic_roughness && m->pbr_metallic_roughness.metallic_roughness_texture.texture)
			set = Gltf_ViewSet (&m->pbr_metallic_roughness.metallic_roughness_texture);
		else if (m->emissive_texture.texture)
			set = Gltf_ViewSet (&m->emissive_texture);
		else if (m->normal_texture.texture)
			set = Gltf_ViewSet (&m->normal_texture);			// the normal and occlusion textures are on the same set
		else if (m->occlusion_texture.texture)
			set = Gltf_ViewSet (&m->occlusion_texture);
	}
	return cgltf_find_accessor (p, cgltf_attribute_type_texcoord, set);
}

// the extensions the loader implements; a required extension outside this list rejects the file, a used one is announced
static int Gltf_ExtensionSupported (const char *ext)
{
	return !strcmp (ext, "KHR_texture_transform") || !strcmp (ext, "KHR_materials_emissive_strength");
}

//=============================================================================
// the mesh nodes a model draws. Every mesh node is drawn with its node transform (glTF 2.0 3.7.4; a skinned node
// follows its skeleton, 3.7.3), except:
//   - a node with extras.kingpin.draw = false (a helper the author keeps in the file);
//   - in a file whose nodes name models (extras.kingpin.model: one .glb holding several models, as mdx2gltf writes the Tommy gun and both
//     hands), the nodes that name THIS model are drawn; when none names it, the nodes that name no model are; when there are none, the file is
//     rejected naming the models it holds (it used to take the first node).
// Returns the count (0 after Gltf_Fail); *out is malloc'd.

static int Gltf_DrawNodes (const char *name, const cgltf_data *data, const cgltf_node ***out, rm_error_t *err)
{
	const cgltf_node	**list = (const cgltf_node **)malloc ((data->nodes_count + 1) * sizeof(*list));
	char				kname[MAX_QPATH], models[160];
	int					n = 0, pass, named = 0, mine = 0, d;
	cgltf_size			ci;

	*out = NULL;
	if (!list)
	{
		Gltf_Fail (err, name, "out of memory");
		return 0;
	}
	models[0] = 0;
	for (ci = 0; ci < data->nodes_count; ci++)
	{
		const cgltf_node	*nd = &data->nodes[ci];

		if (!nd->mesh || (Gltf_KpBool (&nd->extras, GK_DRAW, &d) > 0 && !d))
			continue;
		if (Gltf_KpString (&nd->extras, GK_MODEL, kname, sizeof(kname)) > 0)
		{
			named++;
			if (!_stricmp (kname, name))
				mine++;
			else if (!strstr (models, kname) && strlen (models) + strlen (kname) + 3 < sizeof(models))
				_snprintf (models + strlen (models), sizeof(models) - 1 - strlen (models), "%s%s", models[0] ? ", " : "", kname);
		}
	}
	for (pass = 0; pass < 1; pass++)
		for (ci = 0; ci < data->nodes_count; ci++)
		{
			const cgltf_node	*nd = &data->nodes[ci];
			int					has;

			if (!nd->mesh || (Gltf_KpBool (&nd->extras, GK_DRAW, &d) > 0 && !d))
				continue;
			has = Gltf_KpString (&nd->extras, GK_MODEL, kname, sizeof(kname)) > 0;
			if (mine ? (has && !_stricmp (kname, name)) : !has)
				list[n++] = nd;
		}
	if (!n)
	{
		free (list);
		if (named)
			Gltf_Fail (err, name, "no mesh node for this model: the file's mesh nodes are for %s (extras.kingpin.model)", models[0] ? models : "other models");
		else
			Gltf_Fail (err, name, "no mesh in the file");
		return 0;
	}
	*out = list;
	return n;
}

static int Gltf_Preflight (const char *name, const rmodel_t *orig, const cgltf_data *data, const cgltf_node *const *dn, int ndn, rm_error_t *err)
{
	cgltf_size		ci, pi;
	const cgltf_mesh	*mesh;
	char			what[96];
	int				d, skinned = 0, color0 = 0;

	// ---- limits
	{
		int	max_mats = rm_ext_limits ? GLTF_MAX_MATERIALS : 64;

		if (data->materials_count > (cgltf_size)max_mats)
			return Gltf_Fail (err, name, "the file has %u materials, the limit is %i", (unsigned)data->materials_count, max_mats) != NULL;
	}
	for (d = 0; d < ndn; d++)
		if (dn[d]->skin)
			skinned = 1;
	if (skinned && data->animations_count > RM_MAX_CLIPS)
		return Gltf_Fail (err, name, "the file has %u animation clips, the limit is %i", (unsigned)data->animations_count, RM_MAX_CLIPS) != NULL;
	{
		cgltf_size	total = 0;

		for (d = 0; d < ndn; d++)
			for (pi = 0; pi < dn[d]->mesh->primitives_count; pi++)
			{
				const cgltf_primitive	*p = &dn[d]->mesh->primitives[pi];
				const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
				cgltf_size				count = p->indices ? p->indices->count : pa ? pa->count : 0;

				if (count > GLTF_MAX_INDICES - total)
					return Gltf_Fail (err, name, "too many indices (more than %i)", GLTF_MAX_INDICES) != NULL;
				total += count;
			}
	}

	// ---- extras: keys and types, on every object that can carry them
	for (ci = 0; ci < data->nodes_count; ci++)
	{
		_snprintf (what, sizeof(what) - 1, "node '%s'", data->nodes[ci].name ? data->nodes[ci].name : "(unnamed)");
		what[sizeof(what) - 1] = 0;
		if (!Gltf_CheckExtrasOf (&data->nodes[ci].extras, what, err, name))
			return 0;
	}
	for (ci = 0; ci < data->materials_count; ci++)
	{
		_snprintf (what, sizeof(what) - 1, "material '%s'", data->materials[ci].name ? data->materials[ci].name : "(unnamed)");
		what[sizeof(what) - 1] = 0;
		if (!Gltf_CheckExtrasOf (&data->materials[ci].extras, what, err, name))
			return 0;
	}
	for (d = 0; d < ndn; d++)
	{
	mesh = dn[d]->mesh;
	if (!Gltf_CheckExtrasOf (&mesh->extras, "the mesh", err, name))
		return 0;
	for (pi = 0; pi < mesh->primitives_count; pi++)
	{
		_snprintf (what, sizeof(what) - 1, "primitive %u", (unsigned)pi);
		if (!Gltf_CheckExtrasOf (&mesh->primitives[pi].extras, what, err, name))
			return 0;
	}
	}

	// ---- emitter_frames on an emitter node, for an sfx entry the original has, within its frames
	for (ci = 0; ci < data->nodes_count; ci++)
	{
		const cgltf_node	*n = &data->nodes[ci];
		const char			*nn = n->name ? n->name : "(unnamed)";
		char				fv[GLTF_EMITTER_FRAMES_MAX + 1], msg[160];
		byte				mask[128];
		int					k = -1, e;
		cgltf_size			cj;

		if (Gltf_KpString (&n->extras, GK_EMITTER_FRAMES, fv, sizeof(fv)) <= 0)
			continue;
		if (Gltf_KpInt (&n->extras, GK_EMITTER, &k) != 1)
			k = Gltf_EmitterNodeNumber (n->name);
		if (k < 0 || n->mesh)
			return Gltf_Fail (err, name, "node '%s': extras.kingpin.emitter_frames belongs on an emitter node (an empty named emitter_<n>, or with extras.kingpin.emitter = n)", nn) != NULL;
		for (e = 0; e < orig->num_emitters; e++)
			if (orig->emitters[e].entry == k)
				break;
		if (e == orig->num_emitters)
			return Gltf_Fail (err, name, "node '%s': extras.kingpin.emitter_frames: the original has no sfx entry %i (%i usable entries)", nn, k, orig->num_emitters) != NULL;
		for (cj = 0; cj < ci; cj++)
		{
			int		k2 = -1;

			if (data->nodes[cj].mesh)
				continue;
			if (Gltf_KpInt (&data->nodes[cj].extras, GK_EMITTER, &k2) != 1)
				k2 = Gltf_EmitterNodeNumber (data->nodes[cj].name);
			if (k2 == k)
				return Gltf_Fail (err, name, "node '%s': extras.kingpin.emitter_frames: node '%s' comes first and marks sfx entry %i (the first one counts): put the key there or remove one",
					nn, data->nodes[cj].name ? data->nodes[cj].name : "(unnamed)", k) != NULL;
		}
		if (!Gltf_FrameList (fv, orig->num_frames, mask, msg, sizeof(msg)))
			return Gltf_Fail (err, name, "node '%s': extras.kingpin.emitter_frames \"%s\": %s", nn, fv, msg) != NULL;
	}

	// ---- sub-objects: a multi-object original needs a number on every part of the replacement
	{
		char	missing[120];
		int		nmissing = 0;

		missing[0] = 0;
		for (d = 0; d < ndn; d++)
		for (mesh = dn[d]->mesh, pi = 0; pi < mesh->primitives_count; pi++)
		{
			const cgltf_primitive	*p = &mesh->primitives[pi];
			int						obj;

			if (!Gltf_PrimSubobject (data, p, &obj))
			{
				if (orig->num_objects > 1)
				{
					int		l = (int)strlen (missing);

					nmissing++;
					if (nmissing <= 4)
					{
						if (p->material && p->material->name)
							_snprintf (missing + l, sizeof(missing) - 1 - l, "%s'%s'", l ? ", " : "", p->material->name);
						else
							_snprintf (missing + l, sizeof(missing) - 1 - l, "%sprimitive %u", l ? ", " : "", (unsigned)pi);
						missing[sizeof(missing) - 1] = 0;
					}
				}
			}
			else if (obj < 0 || obj > 31)
				return Gltf_Fail (err, name, "primitive %u: sub-object number %i is out of range (0 to 31)", (unsigned)pi, obj) != NULL;
		}
		if (nmissing)
			return Gltf_Fail (err, name, "the original has %i sub-objects but %i part(s) of the replacement have no sub-object number (%s%s): set extras.kingpin.subobject on the primitive or its material, or end the material's name in .sub<N>",
				orig->num_objects, nmissing, missing, nmissing > 4 ? ", ..." : "") != NULL;
	}

	// ---- materials of the parts that are used: images and texture coordinates (rejected when they cannot be honoured), the features that
	// are not drawn yet (announced: normal and occlusion maps; deferred with the linear-colour pipeline)
	for (d = 0; d < ndn; d++)
	for (mesh = dn[d]->mesh, pi = 0; pi < mesh->primitives_count; pi++)
	{
		const cgltf_material	*m = mesh->primitives[pi].material;
		const cgltf_texture_view	*tv[5];
		static const char		*slotname[5] = { "baseColorTexture", "metallicRoughnessTexture", "emissiveTexture", "normalTexture", "occlusionTexture" };
		cgltf_size				k;
		int						t, set = -1, set_slot = -1;

		if (cgltf_find_accessor (&mesh->primitives[pi], cgltf_attribute_type_color, 0))
			color0++;
		if (!m)
			continue;
		tv[0] = m->has_pbr_metallic_roughness ? &m->pbr_metallic_roughness.base_color_texture : NULL;
		tv[1] = m->has_pbr_metallic_roughness ? &m->pbr_metallic_roughness.metallic_roughness_texture : NULL;
		tv[2] = &m->emissive_texture;
		tv[3] = &m->normal_texture;			// honoured with shading = pbr (Gltf_Materials; RM_PbrCheck rejects them without it)
		tv[4] = &m->occlusion_texture;
		// texture coordinates (glTF 2.0 3.9.x textureInfo.texCoord, KHR_texture_transform texCoord): one set per material, and the primitive must have it
		for (t = 0; t < 5; t++)
		{
			int		s;

			if (!tv[t] || !tv[t]->texture)
				continue;
			s = Gltf_ViewSet (tv[t]);
			if (s < 0 || s > 1)
				return Gltf_Fail (err, name, "material '%s': %s uses TEXCOORD_%i: only TEXCOORD_0 and TEXCOORD_1 are read", m->name ? m->name : "(unnamed)", slotname[t], s) != NULL;
			if (set >= 0 && s != set)
				return Gltf_Fail (err, name, "material '%s': %s uses TEXCOORD_%i but %s uses TEXCOORD_%i: the textures of one material must use one set",
					m->name ? m->name : "(unnamed)", slotname[set_slot], set, slotname[t], s) != NULL;
			set = s;
			set_slot = t;
		}
		if (set >= 0 && !cgltf_find_accessor (&mesh->primitives[pi], cgltf_attribute_type_texcoord, set))
			return Gltf_Fail (err, name, "primitive %u: its material '%s' samples TEXCOORD_%i, which the primitive does not have", (unsigned)pi, m->name ? m->name : "(unnamed)", set) != NULL;
		for (k = 0; k < pi; k++)
			if (mesh->primitives[k].material == m)
				break;
		if (k < pi)
			continue;			// the rest was checked for this material already
		if ((tv[0] && !Gltf_ImageOk (tv[0], "base colour", m, err, name)) || (tv[1] && !Gltf_ImageOk (tv[1], "metallic-roughness", m, err, name))
			|| !Gltf_ImageOk (tv[2], "emissive", m, err, name) || !Gltf_ImageOk (tv[3], "normal", m, err, name) || !Gltf_ImageOk (tv[4], "occlusion", m, err, name))
			return 0;
		for (t = 0; t < 5; t++)
		{
			const cgltf_texture_transform	*x;

			if (!tv[t] || !tv[t]->texture || !tv[t]->has_transform)
				continue;
			x = &tv[t]->transform;
			if (!(fabs (x->offset[0]) < 1e6 && fabs (x->offset[1]) < 1e6 && fabs (x->rotation) < 1e6 && fabs (x->scale[0]) < 1e6 && fabs (x->scale[1]) < 1e6))
				return Gltf_Fail (err, name, "material '%s': KHR_texture_transform of %s has a value that is not finite or absurd", m->name ? m->name : "(unnamed)", slotname[t]) != NULL;
			// a rotated or mirrored normal texture would need its sampled vector turned as well, which the tangent frame does not provide
			if (t == 3 && (x->rotation != 0 || x->scale[0] <= 0 || x->scale[1] <= 0))
				return Gltf_Fail (err, name, "material '%s': KHR_texture_transform on the normalTexture may only offset and scale (positive): a rotation or a negative scale would turn the normals; rotate or mirror the image instead",
					m->name ? m->name : "(unnamed)") != NULL;
		}
		if (m->normal_texture.texture && !(fabs (m->normal_texture.scale) < 1e6))
			return Gltf_Fail (err, name, "material '%s': normalTexture.scale is not finite (or absurdly large)", m->name ? m->name : "(unnamed)") != NULL;
		if (m->occlusion_texture.texture && !(m->occlusion_texture.scale >= 0 && m->occlusion_texture.scale <= 1))
			return Gltf_Fail (err, name, "material '%s': occlusionTexture.strength must be 0 to 1", m->name ? m->name : "(unnamed)") != NULL;
		for (t = 0; t < 3; t++)
			if (!(m->emissive_factor[t] >= 0 && m->emissive_factor[t] <= 1))
				return Gltf_Fail (err, name, "material '%s': emissiveFactor must be 0 to 1", m->name ? m->name : "(unnamed)") != NULL;
		if (m->has_emissive_strength && !(m->emissive_strength.emissive_strength >= 0 && m->emissive_strength.emissive_strength < 1e6))
			return Gltf_Fail (err, name, "material '%s': KHR_materials_emissive_strength must be 0 or more", m->name ? m->name : "(unnamed)") != NULL;
		if (m->has_pbr_metallic_roughness)
			for (t = 0; t < 4; t++)
				if (!(m->pbr_metallic_roughness.base_color_factor[t] >= 0 && m->pbr_metallic_roughness.base_color_factor[t] <= 1))
					return Gltf_Fail (err, name, "material '%s': baseColorFactor must be 0 to 1", m->name ? m->name : "(unnamed)") != NULL;
	}
	if (color0 && gl_report)
		RM_Diag (RMD_IGNORED, gl_label, 0, "COLOR_0 (vertex colours) on %i primitive(s): not drawn (glTF multiplies the base colour by it; this engine does not)", color0);
	// extensions the file uses that the loader does not implement: announced (a required one was rejected before)
	for (ci = 0; ci < data->extensions_used_count; ci++)
		if (data->extensions_used[ci] && !Gltf_ExtensionSupported (data->extensions_used[ci]) && gl_report)
			RM_Diag (RMD_IGNORED, gl_label, 0, "extension %s (not supported)", data->extensions_used[ci]);
	return 1;
}

// where the PNG / JPEG image of a texture view is: a byte range of the .glb (*ofs), else bytes copied into the arena (*ptr: an image
// in an external .bin or a data: URI), else a file beside the model (path). 0 when there is none
static int Gltf_ImageSource (rm_arena_t *arena, const cgltf_texture_view *tv, const byte *glb, int len, int *ofs, int *n, const byte **ptr, char *path)
{
	const cgltf_image	*im = tv && tv->texture ? tv->texture->image : NULL;
	const byte			*d;

	*ofs = -1;
	*n = 0;
	*ptr = NULL;
	path[0] = 0;
	if (!im)
		return 0;
	if (im->uri && !strncmp (im->uri, "data:", 5))
	{
		const char	*b64 = strstr (im->uri, ";base64,");
		void		*out = NULL;
		cgltf_size	sz, l;
		cgltf_options	o;

		if (!b64)
			return 0;
		b64 += 8;
		l = strlen (b64);
		while (l && b64[l - 1] == '=')
			l--;
		sz = l * 3 / 4;
		memset (&o, 0, sizeof(o));
		if (cgltf_load_buffer_base64 (&o, sz, b64, &out) != cgltf_result_success || !out || sz <= 8)
		{
			free (out);
			return 0;
		}
		if (!arena->sizing)
		{
			byte	*copy = (byte *)RM_Alloc (arena, sz);

			memcpy (copy, out, sz);
			*ptr = copy;
		}
		else
			RM_Alloc (arena, sz);
		*n = (int)sz;
		free (out);
		return 1;
	}
	if (im->uri)
	{
		if (!Gltf_ImagePath (im->uri, path, MAX_QPATH))
		{
			path[0] = 0;
			return 0;
		}
		// a file that is not there is a slot without an image (the check reports it, from the same path)
		if (ri.FS_LoadFile (path, NULL) <= 0)
		{
			path[0] = 0;
			return 0;
		}
		return 1;
	}
	if (!im->buffer_view)
		return 0;
	d = (const byte *)cgltf_buffer_view_data (im->buffer_view);
	if (!d || im->buffer_view->size <= 8)
		return 0;
	*n = (int)im->buffer_view->size;
	if (d >= glb && d + im->buffer_view->size <= glb + len)
	{
		*ofs = (int)(d - glb);
		return 1;
	}
	// an external buffer (freed after the load): the image's bytes go into the arena
	{
		byte	*copy = (byte *)RM_Alloc (arena, im->buffer_view->size);

		if (!arena->sizing)
			memcpy (copy, d, im->buffer_view->size);
		*ptr = copy;
	}
	return 1;
}

// a texture view's sampler (glTF 2.0 3.8.4: wrapping MUST be followed, filtering SHOULD) and KHR_texture_transform, into the material's slot
static void Gltf_ViewInfo (rm_material_t *dst, int slot, const cgltf_texture_view *tv)
{
	float	*x = dst->xf[slot];

	x[0] = 1; x[1] = 0; x[2] = 0;
	x[3] = 0; x[4] = 1; x[5] = 0;
	memset (dst->samp[slot], 0, sizeof(dst->samp[slot]));
	if (!tv || !tv->texture)
		return;
	if (tv->texture->sampler)
	{
		const cgltf_sampler	*sm = tv->texture->sampler;

		dst->samp[slot][0] = (int)sm->wrap_s;
		dst->samp[slot][1] = (int)sm->wrap_t;
		dst->samp[slot][2] = (int)sm->min_filter;
		dst->samp[slot][3] = (int)sm->mag_filter;
	}
	if (tv->has_transform)
	{
		// KHR_texture_transform: uv' = T * R * S * (u, v, 1), R = mat3 (cos, sin, 0, -sin, cos, 0, 0, 0, 1) (column-major, the extension's GLSL)
		const cgltf_texture_transform	*t = &tv->transform;
		double							c = cos (t->rotation), s = sin (t->rotation);

		x[0] = (float)(c * t->scale[0]);	x[1] = (float)(-s * t->scale[1]);	x[2] = t->offset[0];
		x[3] = (float)(s * t->scale[0]);	x[4] = (float)(c * t->scale[1]);	x[5] = t->offset[1];
		if (x[0] != 1 || x[1] != 0 || x[2] != 0 || x[3] != 0 || x[4] != 1 || x[5] != 0)
			dst->has_xf = 1;
	}
}

// the materials of the file (all of them: a model has a handful): factors, the embedded images as byte ranges of the .glb, samplers,
// texture transforms, emission, double-sidedness, the texture coordinate set (Gltf_Preflight rejected what cannot be honoured)
static void Gltf_Materials (rm_arena_t *arena, rmodel_t *rm, const cgltf_data *data, const byte *glb, int len)
{
	cgltf_size	i;
	int			m;

	{
		int	max_mats = rm_ext_limits ? GLTF_MAX_MATERIALS : 64;

		if (data->materials_count == 0 || data->materials_count > (cgltf_size)max_mats)
			return;			// (more than the limit was rejected by Gltf_Preflight)
	}
	rm->num_materials = (int)data->materials_count;
	rm->materials = (rm_material_t *)RM_AllocArray (arena, data->materials_count, sizeof(rm_material_t));
	for (i = 0; i < data->materials_count; i++)
	{
		const cgltf_material	*src = &data->materials[i];
		rm_material_t			*dst = &rm->materials[i];
		const cgltf_texture_view	*bv = src->has_pbr_metallic_roughness ? &src->pbr_metallic_roughness.base_color_texture : NULL;
		const cgltf_texture_view	*mv = src->has_pbr_metallic_roughness ? &src->pbr_metallic_roughness.metallic_roughness_texture : NULL;
		float					strength = src->has_emissive_strength ? src->emissive_strength.emissive_strength : 1.0f;
		int						k;

		dst->image_ofs = -1;
		dst->mr_ofs = -1;
		dst->emis_ofs = -1;
		dst->nrm_ofs = -1;
		dst->occ_ofs = -1;
		dst->nrm_scale = 1;
		dst->occ_strength = 1;
		dst->shading = -1;
		{
			// extras.kingpin.shading (checked by Gltf_Preflight)
			char	sv[16];

			if (Gltf_KpString (&src->extras, GK_SHADING, sv, sizeof(sv)) > 0)
				dst->shading = !strcmp (sv, "pbr") ? RMP_SHADING_PBR : RMP_SHADING_RETAIL;
		}
		dst->roughness = 1;
		dst->base[0] = dst->base[1] = dst->base[2] = dst->base[3] = 1;
		if (src->name)
		{
			strncpy (dst->name, src->name, sizeof(dst->name) - 1);
			dst->name[sizeof(dst->name) - 1] = 0;
		}
		dst->alpha_mode = src->alpha_mode == cgltf_alpha_mode_mask ? 1 : src->alpha_mode == cgltf_alpha_mode_blend ? 2 : 0;
		dst->alpha_cutoff = src->alpha_cutoff;
		dst->double_sided = src->double_sided ? 1 : 0;
		Gltf_ViewInfo (dst, RM_TEX_BASE, bv);
		Gltf_ViewInfo (dst, RM_TEX_MR, mv);
		Gltf_ViewInfo (dst, RM_TEX_EMIS, &src->emissive_texture);
		Gltf_ViewInfo (dst, RM_TEX_NORMAL, &src->normal_texture);
		Gltf_ViewInfo (dst, RM_TEX_OCCL, &src->occlusion_texture);
		dst->emis_tex = src->emissive_texture.texture != NULL;
		// the normal and occlusion textures (glTF 2.0 3.9.4, 3.9.5): scale, strength; the image bytes like the other slots
		if (src->normal_texture.texture)
		{
			dst->has_nrm = 1;
			dst->nrm_scale = src->normal_texture.scale;
			Gltf_ImageSource (arena, &src->normal_texture, glb, len, &dst->nrm_ofs, &dst->nrm_len, &dst->src_ptr[RM_TEX_NORMAL], dst->src_path[RM_TEX_NORMAL]);
		}
		if (src->occlusion_texture.texture)
		{
			const cgltf_texture_view	*o = &src->occlusion_texture;

			dst->has_occ = 1;
			dst->occ_strength = o->scale;		// (cgltf keeps occlusionTexture.strength in scale)
			// the same image as the metallic-roughness texture with the same sampler, set and transform (glTF's ORM packing): one texture unit
			dst->occ_same = mv && mv->texture && (mv->texture == o->texture || (mv->texture->image == o->texture->image && mv->texture->sampler == o->texture->sampler))
				&& Gltf_ViewSet (mv) == Gltf_ViewSet (o) && !memcmp (dst->xf[RM_TEX_MR], dst->xf[RM_TEX_OCCL], sizeof(dst->xf[0]));
			Gltf_ImageSource (arena, o, glb, len, &dst->occ_ofs, &dst->occ_len, &dst->src_ptr[RM_TEX_OCCL], dst->src_path[RM_TEX_OCCL]);
		}
		dst->uvset = 0;
		if (bv && bv->texture)
			dst->uvset = Gltf_ViewSet (bv);
		else if (mv && mv->texture)
			dst->uvset = Gltf_ViewSet (mv);
		else if (src->emissive_texture.texture)
			dst->uvset = Gltf_ViewSet (&src->emissive_texture);
		else if (src->normal_texture.texture)
			dst->uvset = Gltf_ViewSet (&src->normal_texture);
		else if (src->occlusion_texture.texture)
			dst->uvset = Gltf_ViewSet (&src->occlusion_texture);
		for (k = 0; k < 3; k++)
			dst->emis[k] = src->emissive_factor[k] * strength;
		Gltf_ImageSource (arena, &src->emissive_texture, glb, len, &dst->emis_ofs, &dst->emis_len, &dst->src_ptr[RM_TEX_EMIS], dst->src_path[RM_TEX_EMIS]);
		if (!src->has_pbr_metallic_roughness)
			continue;
		dst->metallic = src->pbr_metallic_roughness.metallic_factor;
		dst->roughness = src->pbr_metallic_roughness.roughness_factor;
		memcpy (dst->base, src->pbr_metallic_roughness.base_color_factor, sizeof(dst->base));
		if (!(dst->metallic >= 0 && dst->metallic <= 1))
			dst->metallic = 0;
		if (!(dst->roughness >= 0 && dst->roughness <= 1))
			dst->roughness = 1;
		dst->spec = dst->metallic > 0.01f;
		// the metallicRoughness texture (G = roughness * roughnessFactor, B = metallic * metallicFactor) and the base colour texture
		Gltf_ImageSource (arena, mv, glb, len, &dst->mr_ofs, &dst->mr_len, &dst->src_ptr[RM_TEX_MR], dst->src_path[RM_TEX_MR]);
		Gltf_ImageSource (arena, bv, glb, len, &dst->image_ofs, &dst->image_len, &dst->src_ptr[RM_TEX_BASE], dst->src_path[RM_TEX_BASE]);
	}
	for (m = 0; m < rm->num_meshes; m++)
		if (rm->meshes[m].material > 0 && rm->materials[rm->meshes[m].material - 1].spec)
			rm->has_spec = 1;
}

// shadow_z (the MDX shadow polygons' z offset, pose vertex number % 10): the number of the original pose vertex nearest to the
// vertex in frame 0, so a replacement that keeps the original's shape keeps its shadow exactly (any value would do otherwise).
// A replacement that keeps the original's render-vertex list (same count, same texcoords vertex by vertex: an unchanged
// conversion) simply keeps the original's numbers (returns 1 then). Needs rm->fpos.
int Gltf_FitShadowZ (rmodel_t *rm, const rmodel_t *orig, int nv, int sizing)
{
	int		i, same_list = 0;

	if (!sizing && nv == orig->num_verts)
	{
		for (i = 0; i < nv; i++)
			if (memcmp (rm->verts[i].st, orig->verts[i].st, sizeof(rm->verts[i].st)))
				break;
		if (i == nv)
		{
			for (i = 0; i < nv; i++)
				rm->verts[i].shadow_z = orig->verts[i].shadow_z;
			same_list = 1;
		}
	}
	if (!same_list && !sizing && orig->num_poseverts > 0 && (double)nv * orig->num_poseverts <= 100e6)
	{
		float	*op = (float *)malloc ((size_t)orig->num_poseverts * 3 * sizeof(float));

		if (op)
		{
			int		p;

			for (p = 0; p < orig->num_poseverts; p++)
				Gltf_OrigPos (orig, p, op + p * 3);
			for (i = 0; i < nv; i++)
			{
				float	bd = 3.4e38f;
				int		best = 0;
				double	be = 0;

				for (p = 0; p < orig->num_poseverts; p++)
				{
					float	d = Gltf_Dist2 (op + p * 3, rm->fpos + i * 3);

					if (d < bd)
					{
						bd = d;
						best = p;
					}
				}
				be = Gltf_PathError (orig, best, rm, i);
				for (p = best + 1; p < orig->num_poseverts; p++)
				{
					double	e;

					if (Gltf_Dist2 (op + p * 3, rm->fpos + i * 3) > bd + GLTF_TIE2)
						continue;
					e = Gltf_PathError (orig, p, rm, i);
					if (e < be)
					{
						be = e;
						best = p;
					}
				}
				rm->verts[i].shadow_z = (byte)(best % 10);
			}
			free (op);
		}
	}
	return same_list;
}

//=============================================================================
// skeletal replacements: a skin (JOINTS_0 / WEIGHTS_0 + joints + inverse bind matrices) and animation clips.
// The frame mapping (which clip time a game frame stands for) comes from X.frames or the mesh node's extras.kingpin_frames.

#define SKEL_MAX_KEYS		(1 << 21)
#define SKEL_MAX_TEXT		65536

static const float skel_cinv[16] = { 1, 0, 0, 0,   0, 0, -1, 0,   0, 1, 0, 0,   0, 0, 0, 1 };		// Quake axes -> glTF axes (column-major)

static int Skel_JointIndex (const cgltf_skin *skin, const cgltf_node *n)
{
	cgltf_size	i;

	for (i = 0; i < skin->joints_count; i++)
		if (skin->joints[i] == n)
			return (int)i;
	return -1;
}

// skel_mapline_t, SKEL_MAX_MAPLINES: gl_rmshare.h (the MD3 loader reads the same lines)

// the text of the mapping: lines (or ';'-separated items) "range FIRST COUNT CLIP START [END]", '#' starts a comment. Times in seconds;
// END defaults to START + (COUNT - 1) / 10 (the game's frame rate); "-" also means the default.
int Skel_ParseMapping (const char *text, skel_mapline_t *lines, int *nlines, char *msg, int msgsize)
{
	const char	*p = text;
	int			lineno = 0;

	*nlines = 0;
	while (*p)
	{
		char	line[512], *tok[64];
		int		n = 0, ntok = 0, comment = 0;
		char	*q;

		while (*p && *p != '\n' && (*p != ';' || comment))		// ';' ends an item, except inside a '#' comment (which runs to the end of the line)
		{
			if (*p == '#')
				comment = 1;
			if (n < (int)sizeof(line) - 1)
				line[n++] = *p;
			p++;
		}
		if (*p)
			p++;
		line[n] = 0;
		lineno++;
		q = strchr (line, '#');
		if (q)
			*q = 0;
		for (q = line; *q; )
		{
			while (*q == ' ' || *q == '\t' || *q == '\r')
				*q++ = 0;
			if (!*q)
				break;
			if (ntok < 64)
				tok[ntok++] = q;
			else
			{
				_snprintf (msg, msgsize, "frame mapping line %i: too many items", lineno);
				return 0;
			}
			while (*q && *q != ' ' && *q != '\t' && *q != '\r')
				q++;
		}
		if (!ntok)
			continue;
		if (!_stricmp (tok[0], "use") || !_stricmp (tok[0], "states") || !_stricmp (tok[0], "state") || !_stricmp (tok[0], "blend")
			|| !_stricmp (tok[0], "blendmode") || !_stricmp (tok[0], "layer") || !_stricmp (tok[0], "skin")
			|| !_stricmp (tok[0], "event") || !_stricmp (tok[0], "mute"))
			continue;							// the animation layer's lines (gl_rmanim.c, which rejects a removed 'skin' line with the message; events are its lines too)
		if (_stricmp (tok[0], "range") || ntok < 5 || ntok > 7 - 0)
		{
			_snprintf (msg, msgsize, "frame mapping line %i: expected 'range FIRST COUNT CLIP START [END]'", lineno);
			return 0;
		}
		{
			skel_mapline_t	*m;
			char			*end;
			long			first, count;

			if (*nlines >= SKEL_MAX_MAPLINES)
			{
				_snprintf (msg, msgsize, "frame mapping: too many ranges");
				return 0;
			}
			m = &lines[(*nlines)++];
			first = strtol (tok[1], &end, 10);
			if (*end || end == tok[1])
				goto bad;
			count = strtol (tok[2], &end, 10);
			if (*end || end == tok[2])
				goto bad;
			if (first < 0 || count < 1 || first > RM_MAX_FRAMES || count > RM_MAX_FRAMES)
			{
				_snprintf (msg, msgsize, "frame mapping line %i: frames %ld + %ld out of range", lineno, first, count);
				return 0;
			}
			m->first = (int)first;
			m->count = (int)count;
			strncpy (m->clip, tok[3], sizeof(m->clip) - 1);
			m->clip[sizeof(m->clip) - 1] = 0;
			m->t0 = (float)strtod (tok[4], &end);
			if (*end || end == tok[4] || !(m->t0 >= 0 && m->t0 < 1e6f))
				goto bad;
			m->t1 = m->t0 + (count - 1) * 0.1f;
			if (ntok >= 6 && strcmp (tok[5], "-"))
			{
				m->t1 = (float)strtod (tok[5], &end);
				if (*end || end == tok[5] || !(m->t1 >= 0 && m->t1 < 1e6f))
					goto bad;
			}
			continue;
bad:
			_snprintf (msg, msgsize, "frame mapping line %i: a number is not valid", lineno);
			return 0;
		}
	}
	return 1;
}

// the value of extras.kingpin.frames, a JSON string (escapes resolved)
static int Skel_ExtrasText (const cgltf_extras *x, char *out, int size)
{
	return Gltf_KpString (x, GK_FRAMES, out, size) > 0;
}

static void Skel_MeshBounds (const rm_skel_t *sk, int nv, const float *mats, float *mins, float *maxs)
{
	int		v, k;

	for (v = 0; v < nv; v++)
	{
		float	p[3];

		RM_SkelSkinVert (&sk->verts[v], mats, p, NULL);
		for (k = 0; k < 3; k++)
		{
			if (p[k] < mins[k]) mins[k] = p[k];
			if (p[k] > maxs[k]) maxs[k] = p[k];
		}
	}
}

typedef struct
{
	float	pos[3], nrm[3], st[2];
	byte	gj[4], w[4];
	float	tan[4];						// tangent (models with a normal map)
}	skel_gvert_t;

// a general 4 x 4 inverse (column-major; Gauss-Jordan in double). 0 when singular
static int Gltf_Mat4Inverse (const float *m, float *out)
{
	double	a[4][8];
	int		r, c, k;

	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
		{
			a[r][c] = m[c * 4 + r];
			a[r][4 + c] = r == c;
		}
	for (c = 0; c < 4; c++)
	{
		int		piv = c;
		double	t;

		for (r = c + 1; r < 4; r++)
			if (fabs (a[r][c]) > fabs (a[piv][c]))
				piv = r;
		if (fabs (a[piv][c]) < 1e-20)
			return 0;
		for (k = 0; k < 8; k++)
		{
			t = a[c][k];
			a[c][k] = a[piv][k];
			a[piv][k] = t;
		}
		t = a[c][c];
		for (k = 0; k < 8; k++)
			a[c][k] /= t;
		for (r = 0; r < 4; r++)
			if (r != c)
			{
				t = a[r][c];
				for (k = 0; k < 8; k++)
					a[r][k] -= t * a[c][k];
			}
	}
	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			out[c * 4 + r] = (float)a[r][4 + c];
	return 1;
}

// a static mesh node in a skeletal model hangs under joint J (nearest joint ancestor): its vertices get weight 1 on J and the bind
// position inverse(IBM_J) * inverse(G_J at rest) * G_node at rest * v, so that the pose C * G_J(t) * IBM_J * bind = C * G_J(t) * (G_J^-1 G_node) * v follows
// the joint rigidly; a static node under no joint gets the extra "static" joint (identity in every pose) and its world position. *joint: the joint
static int Gltf_StaticBind (const cgltf_skin *skin, const cgltf_node *n, int static_joint, float *B, int *joint)
{
	const cgltf_node	*a;
	int					depth = 0, j = -1;
	float				gn[16], gj[16], ibm[16], t1[16], t2[16];

	for (a = n->parent; a && depth < 64; a = a->parent, depth++)
		if ((j = Skel_JointIndex (skin, a)) >= 0)
			break;
	cgltf_node_transform_world (n, gn);
	if (j < 0)
	{
		memcpy (B, gn, sizeof(gn));
		*joint = static_joint;
		return 1;
	}
	cgltf_node_transform_world (skin->joints[j], gj);
	if (!skin->inverse_bind_matrices || !cgltf_accessor_read_float (skin->inverse_bind_matrices, j, ibm, 16))
		return 0;
	if (!Gltf_Mat4Inverse (gj, t1))
		return 0;
	RM_Mat4Mul (t1, gn, t2);				// G_J^-1 G_node
	if (!Gltf_Mat4Inverse (ibm, t1))
		return 0;
	RM_Mat4Mul (t1, t2, B);
	*joint = j;
	return 1;
}

// a NORMAL value the pbr rules reject (zero, not finite, not of unit length within 0.01); retail shading normalises it silently
static void Gltf_NoteNormal (const float *n, int v, int *count, char *msg, int size)
{
	double	l = sqrt ((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);

	if (l >= 0.99 && l <= 1.01)
		return;
	if (!(*count)++)
	{
		_snprintf (msg, size - 1, "vertex %i (%g, %g, %g)", v, n[0], n[1], n[2]);
		msg[size - 1] = 0;
	}
}

// triangles with zero texture coordinate area under a normal map (their tangent space is undefined)
static int Gltf_ZeroUvTri (const cgltf_primitive *p, const cgltf_size *ix)
{
	const cgltf_accessor	*ta = Gltf_PrimUv (p);
	float					uv[3][2];
	int						k;

	if (!p->material || !p->material->normal_texture.texture || !ta)
		return 0;
	for (k = 0; k < 3; k++)
		if (!cgltf_accessor_read_float (ta, ix[k], uv[k], 2))
			return 0;
	return fabs ((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[2][0] - uv[0][0]) * (uv[1][1] - uv[0][1])) < 1e-12;
}

//=============================================================================
// tangents. A model whose materials have a normalTexture gets one tangent per render vertex: the file's TANGENT (glTF 2.0,
// Meshes: VEC4, xyz unit, w = +-1 the handedness) where a primitive has it, otherwise MikkTSpace (mikktspace.c, unmodified) from the
// positions, normals and the texture coordinates of the material's one UV set, as glTF asks ("client implementations SHOULD calculate
// tangents using default MikkTSpace algorithms"). Generated per mesh node, in the node's own glTF space (before its transform and the
// axes change), over the triangles of all its primitives (MikkTSpace welds equal corners across them, as Blender computes tangents per
// mesh). MikkTSpace returns one tangent per triangle corner: a vertex whose corners got different tangents is split (render vertices
// are appended; the corners point at them). The node transform turns xyz like a position direction and flips w when its determinant
// is negative; the axes change is a rotation.

typedef struct
{
	const float	*pos, *nrm, *uv;		// node-local vertex arrays (glTF space)
	const int	*tris;					// corners -> vertex
	int			ntri;
	float		*ctan;					// out: [ntri * 3][4]
} gtan_ctx_t;

static int Gtan_NumFaces (const SMikkTSpaceContext *c) { return ((const gtan_ctx_t *)c->m_pUserData)->ntri; }
static int Gtan_NumVerts (const SMikkTSpaceContext *c, const int f) { return 3; }
static void Gtan_Pos (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	const gtan_ctx_t	*g = (const gtan_ctx_t *)c->m_pUserData;

	memcpy (out, g->pos + g->tris[f * 3 + v] * 3, 3 * sizeof(float));
}
static void Gtan_Nrm (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	const gtan_ctx_t	*g = (const gtan_ctx_t *)c->m_pUserData;

	memcpy (out, g->nrm + g->tris[f * 3 + v] * 3, 3 * sizeof(float));
}
static void Gtan_Uv (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	const gtan_ctx_t	*g = (const gtan_ctx_t *)c->m_pUserData;

	// glTF's v runs down the image; the baker's MikkTSpace (Blender's) ran on v up: (u, 1 - v), so the bitangent (+Y of the normal map, glTF 2.0
	// 3.9.3: "up") points up the image and w agrees with a file's TANGENT written by that baker (rmgltf_test tan: given = generated)
	out[0] = g->uv[g->tris[f * 3 + v] * 2];
	out[1] = 1.0f - g->uv[g->tris[f * 3 + v] * 2 + 1];
}
static void Gtan_Set (const SMikkTSpaceContext *c, const float t[], const float sign, const int f, const int v)
{
	const gtan_ctx_t	*g = (const gtan_ctx_t *)c->m_pUserData;
	float				*o = g->ctan + (f * 3 + v) * 4;

	o[0] = t[0]; o[1] = t[1]; o[2] = t[2]; o[3] = sign;
}

// the file's TANGENT of one primitive's vertices against the rules of the format; 1 ok, else 0 and msg
static int Gltf_TangentAttrOk (const cgltf_accessor *ta, const cgltf_accessor *pa, char *msg, int size)
{
	if (ta->type != cgltf_type_vec4 || ta->component_type != cgltf_component_type_r_32f || ta->normalized)
		_snprintf (msg, size, "TANGENT is not VEC4 float");
	else if (ta->count != pa->count)
		_snprintf (msg, size, "TANGENT has %u values, POSITION %u", (unsigned)ta->count, (unsigned)pa->count);
	else
		return 1;
	msg[size - 1] = 0;
	return 0;
}

static int Gltf_TangentValueOk (const float *t, int v, char *msg, int size)
{
	double	l;

	if (!(fabs (t[0]) < 1e6 && fabs (t[1]) < 1e6 && fabs (t[2]) < 1e6 && fabs (t[3]) < 1e6))
	{
		_snprintf (msg, size, "TANGENT of vertex %i is not finite", v);
		msg[size - 1] = 0;
		return 0;
	}
	l = sqrt ((double)t[0] * t[0] + (double)t[1] * t[1] + (double)t[2] * t[2]);
	if (l < 0.99 || l > 1.01)
		_snprintf (msg, size, "TANGENT of vertex %i has an xyz length of %g (1 +- 0.01 is required)", v, l);
	else if (t[3] != 1.0f && t[3] != -1.0f)
		_snprintf (msg, size, "TANGENT of vertex %i has w = %g (glTF: +1 or -1, the handedness)", v, t[3]);
	else
		return 1;
	msg[size - 1] = 0;
	return 0;
}

// the most corners of the triangles whose tangents are generated that may be at one position
#define	GLTF_TANGENT_MAX_SHARED	1024

typedef struct { float p[3]; } gtan_key_t;

// the order of two positions (their values are finite): 0 when they are equal
static int Gtan_KeyCompare (const void *a, const void *b)
{
	const gtan_key_t	*ka = (const gtan_key_t *)a, *kb = (const gtan_key_t *)b;
	int					k;

	for (k = 0; k < 3; k++)
	{
		if (ka->p[k] < kb->p[k])
			return -1;
		if (ka->p[k] > kb->p[k])
			return 1;
	}
	return 0;
}

/*
Tangents of one mesh node. n vertices (pos, nrm, uv: glTF node space; given: the file's TANGENT per vertex, or a value with w == 0 where the
primitive has none), ntri triangles (tris: corners -> vertex; gen[t]: the triangle's tangents are generated). Out: *vt, (n + extra) x 4 (the
tangent of every vertex, then of the split copies), *src (the vertex each copy duplicates), corner (ntri * 3, the vertex a corner now uses).
Returns the number of copies, or -1 with msg.
*/
static int Gltf_NodeTangents (const float *pos, const float *nrm, const float *uv, const float *given, int n, const int *tris, int ntri,
	float **vt, int **src, int *corner, char *msg, int size)
{
	SMikkTSpaceInterface	iface;
	SMikkTSpaceContext		ctx;
	gtan_ctx_t				g;
	float					*ctan = NULL, *out = NULL;
	gtan_key_t				*keys = NULL;
	int						*gtris = NULL, *gidx = NULL, *srcv = NULL, *first = NULL, *next = NULL;
	int						ngt = 0, t, k, cap, nx = 0;

	*vt = NULL;
	*src = NULL;
	cap = n + 16;
	out = (float *)malloc ((size_t)cap * 4 * sizeof(float));
	srcv = (int *)malloc ((size_t)cap * sizeof(int));
	first = (int *)malloc (((size_t)n + 1) * sizeof(int));			// per vertex: the first copy made of it (-1), copies chained by next[]
	next = (int *)malloc ((size_t)cap * sizeof(int));
	gidx = (int *)malloc (((size_t)ntri + 1) * sizeof(int));
	gtris = (int *)malloc (((size_t)ntri * 3 + 1) * sizeof(int));
	ctan = (float *)malloc (((size_t)ntri * 12 + 1) * sizeof(float));
	if (!out || !srcv || !first || !next || !gidx || !gtris || !ctan)
		goto nomem;
	for (k = 0; k < n; k++)
	{
		out[k * 4 + 3] = 0;			// "no tangent yet"
		first[k] = -1;
		srcv[k] = k;
	}
	// the given tangents, and a check that one triangle has one handedness (glTF: else its tangent space is undefined)
	for (t = 0; t < ntri; t++)
	{
		const int	*c = tris + t * 3;

		if (given[c[0] * 4 + 3] != 0)
		{
			if (given[c[0] * 4 + 3] != given[c[1] * 4 + 3] || given[c[0] * 4 + 3] != given[c[2] * 4 + 3])
			{
				_snprintf (msg, size, "TANGENT: the vertices %i, %i, %i of one triangle have different handedness (w); glTF leaves its tangent space undefined", c[0], c[1], c[2]);
				msg[size - 1] = 0;
				goto fail;
			}
			for (k = 0; k < 3; k++)
			{
				memcpy (out + c[k] * 4, given + c[k] * 4, 4 * sizeof(float));
				corner[t * 3 + k] = c[k];
			}
		}
		else
		{
			gidx[ngt] = t;
			memcpy (gtris + ngt * 3, c, 3 * sizeof(int));
			ngt++;
		}
	}
	if (ngt)
	{
		// a value that is not a number is refused (every comparison with it fails, so no corner would be welded)
		for (t = 0; t < ngt; t++)
			for (k = 0; k < 3; k++)
			{
				const int	v = gtris[t * 3 + k];

				if (!isfinite (pos[v * 3]) || !isfinite (pos[v * 3 + 1]) || !isfinite (pos[v * 3 + 2]) || !isfinite (nrm[v * 3]) || !isfinite (nrm[v * 3 + 1])
					|| !isfinite (nrm[v * 3 + 2]) || !isfinite (uv[v * 2]) || !isfinite (uv[v * 2 + 1]))
				{
					_snprintf (msg, size, "vertex %i has a position, normal or texture coordinate that is not a finite number: no tangents can be generated", v);
					msg[size - 1] = 0;
					goto fail;
				}
			}
		// MikkTSpace compares the corners of one position in pairs: a model with more of them than a mesh needs is refused
		keys = (gtan_key_t *)malloc ((size_t)ngt * 3 * sizeof(*keys));
		if (!keys)
			goto nomem;
		for (t = 0; t < ngt * 3; t++)
			for (k = 0; k < 3; k++)
				keys[t].p[k] = pos[gtris[t] * 3 + k];
		qsort (keys, (size_t)ngt * 3, sizeof(*keys), Gtan_KeyCompare);
		for (t = 1, k = 1; t < ngt * 3; t++)
		{
			k = Gtan_KeyCompare (&keys[t - 1], &keys[t]) ? 1 : k + 1;
			if (k > GLTF_TANGENT_MAX_SHARED)
			{
				_snprintf (msg, size, "more than %i triangle corners at one position: no tangents can be generated", GLTF_TANGENT_MAX_SHARED);
				msg[size - 1] = 0;
				goto fail;
			}
		}
		free (keys);
		keys = NULL;
		memset (&iface, 0, sizeof(iface));
		iface.m_getNumFaces = Gtan_NumFaces;
		iface.m_getNumVerticesOfFace = Gtan_NumVerts;
		iface.m_getPosition = Gtan_Pos;
		iface.m_getNormal = Gtan_Nrm;
		iface.m_getTexCoord = Gtan_Uv;
		iface.m_setTSpaceBasic = Gtan_Set;
		g.pos = pos;
		g.nrm = nrm;
		g.uv = uv;
		g.tris = gtris;
		g.ntri = ngt;
		g.ctan = ctan;
		ctx.m_pInterface = &iface;
		ctx.m_pUserData = &g;
		if (!genTangSpaceDefault (&ctx))
		{
			_snprintf (msg, size, "MikkTSpace could not generate the tangents (out of memory?)");
			msg[size - 1] = 0;
			goto fail;
		}
		// one tangent per vertex; a corner whose tangent differs from its vertex's uses a copy of the vertex with that tangent
		for (t = 0; t < ngt; t++)
			for (k = 0; k < 3; k++)
			{
				const float	*ct = ctan + (t * 3 + k) * 4;
				int			v = gtris[t * 3 + k], u;

				if (out[v * 4 + 3] == 0)
				{
					memcpy (out + v * 4, ct, 4 * sizeof(float));
					u = v;
				}
				else
				{
					for (u = v; u >= 0; u = (u == v) ? first[v] : next[u])
						if (out[u * 4 + 3] == ct[3] && fabs (out[u * 4] - ct[0]) < 1e-5f && fabs (out[u * 4 + 1] - ct[1]) < 1e-5f && fabs (out[u * 4 + 2] - ct[2]) < 1e-5f)
							break;
					if (u < 0)
					{
						if (n + nx == cap)
						{
							cap *= 2;
							float	*o2 = (float *)realloc (out, (size_t)cap * 4 * sizeof(float));
							int		*s2, *n2;

							if (o2)
								out = o2;
							s2 = (int *)realloc (srcv, (size_t)cap * sizeof(int));
							if (s2)
								srcv = s2;
							n2 = (int *)realloc (next, (size_t)cap * sizeof(int));
							if (n2)
								next = n2;
							if (!o2 || !s2 || !n2)
								goto nomem;
						}
						u = n + nx++;
						memcpy (out + u * 4, ct, 4 * sizeof(float));
						srcv[u] = v;
						next[u] = first[v];
						first[v] = u;
					}
				}
				corner[gidx[t] * 3 + k] = u;
			}
	}
	// vertices no triangle uses: any unit tangent perpendicular to the normal (never drawn)
	for (k = 0; k < n; k++)
		if (out[k * 4 + 3] == 0)
		{
			const float	*nn = nrm + k * 3;

			out[k * 4 + 0] = fabs (nn[0]) < 0.9f ? 1.0f : 0.0f;
			out[k * 4 + 1] = fabs (nn[0]) < 0.9f ? 0.0f : 1.0f;
			out[k * 4 + 2] = 0;
			out[k * 4 + 3] = 1;
		}
	free (ctan); free (gtris); free (gidx); free (first); free (next);
	*vt = out;
	*src = srcv;
	return nx;

nomem:
	_snprintf (msg, size, "out of memory (tangents)");
	msg[size - 1] = 0;
fail:
	free (keys); free (ctan); free (gtris); free (gidx); free (first); free (next); free (out); free (srcv);
	return -1;
}

// a node's tangent (glTF node space, w) into Quake model space: xyz by the node's linear part M3 (row-major; NULL = identity), w flipped
// by a negative determinant, the axes change, normalised
static void Gltf_TangentToQuake (const float *t, const float *M3, int detneg, float *out)
{
	float	g[3], l;
	int		j;

	if (M3)
		for (j = 0; j < 3; j++)
			g[j] = M3[j * 3] * t[0] + M3[j * 3 + 1] * t[1] + M3[j * 3 + 2] * t[2];
	else
		VectorCopy (t, g);
	Gltf_ToQuake (g, out);
	l = (float)sqrt ((double)out[0] * out[0] + (double)out[1] * out[1] + (double)out[2] * out[2]);
	if (l > 1e-12f)
	{
		out[0] /= l; out[1] /= l; out[2] /= l;
	}
	else
	{
		out[0] = 1; out[1] = out[2] = 0;
	}
	out[3] = detneg ? -t[3] : t[3];
}

// does any drawn primitive's material have a normalTexture (then the model gets tangents)
static int Gltf_NeedTangents (const cgltf_node *const *dnl, int ndn)
{
	int			d;
	cgltf_size	ci;

	for (d = 0; d < ndn; d++)
		for (ci = 0; ci < dnl[d]->mesh->primitives_count; ci++)
			if (dnl[d]->mesh->primitives[ci].material && dnl[d]->mesh->primitives[ci].material->normal_texture.texture)
				return 1;
	return 0;
}

static void Gltf_FreeCorners (int **pc, int nparts);

// the tangents of a skeletal replacement, per mesh node, on the bind-pose vertices gv (Quake axes, converted back to glTF axes
// for MikkTSpace: the axes change is an exact permutation with one sign). A static node's TANGENT is turned by its bind transform like its
// positions (w flips with a negative determinant); a skinned node's vertices are in the mesh's space (glTF 2.0 3.7.3.2). Split copies are
// appended to gv (*gv, *ngv grow); pcorner[part]: the gv vertex of every triangle corner. 1 ok, else 0 (err filled).
static int Gltf_SkinTangents (const char *name, const cgltf_node *const *dnl, int ndn, const float *pbind, skel_gvert_t **gv_io, int *ngv_io,
	int ***pcorner_out, int *gen_out, rm_error_t *err)
{
	skel_gvert_t	*gv = *gv_io;
	int				ngv = *ngv_io, nparts = 0, part = 0, pb = 0, d, k, v;
	int				**pcorner;
	char			msg[200];

	*gen_out = 0;
	for (d = 0; d < ndn; d++)
		nparts += (int)dnl[d]->mesh->primitives_count;
	pcorner = (int **)calloc ((size_t)nparts + 1, sizeof(int *));
	*pcorner_out = NULL;
	if (!pcorner)
		goto nomem;
	for (d = 0; d < ndn; d++)
	{
		const cgltf_mesh	*mesh = dnl[d]->mesh;
		int					g0 = pb, nd = 0, ntri = 0, t, nx, part0 = part;
		float				*pos = NULL, *nrm = NULL, *uv = NULL, *given = NULL, *vt = NULL;
		int					*tris = NULL, *corner = NULL, *src = NULL;
		cgltf_size			ci;
		const float			*B = dnl[d]->skin ? NULL : pbind + d * 16;
		double				bdet = 1;

		if (B)
			bdet = (double)B[0] * (B[5] * B[10] - B[9] * B[6]) - (double)B[4] * (B[1] * B[10] - B[9] * B[2]) + (double)B[8] * (B[1] * B[6] - B[5] * B[2]);
		for (ci = 0; ci < mesh->primitives_count; ci++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;

			nd += (int)cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;
			ntri += (int)(count / 3);
		}
		pos = (float *)malloc ((size_t)(nd + 1) * 3 * sizeof(float));
		nrm = (float *)malloc ((size_t)(nd + 1) * 3 * sizeof(float));
		uv = (float *)malloc ((size_t)(nd + 1) * 2 * sizeof(float));
		given = (float *)calloc ((size_t)(nd + 1) * 4, sizeof(float));
		tris = (int *)malloc (((size_t)ntri * 3 + 1) * sizeof(int));
		corner = (int *)malloc (((size_t)ntri * 3 + 1) * sizeof(int));
		if (!pos || !nrm || !uv || !given || !tris || !corner)
		{
			free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
			goto nomem;
		}
		for (v = 0; v < nd; v++)
		{
			const skel_gvert_t	*g = &gv[g0 + v];

			// Quake (x, y, z) -> glTF (x, z, -y): exact
			pos[v * 3] = g->pos[0]; pos[v * 3 + 1] = g->pos[2]; pos[v * 3 + 2] = -g->pos[1];
			nrm[v * 3] = g->nrm[0]; nrm[v * 3 + 1] = g->nrm[2]; nrm[v * 3 + 2] = -g->nrm[1];
			uv[v * 2] = g->st[0]; uv[v * 2 + 1] = g->st[1];
		}
		// the file's TANGENT, primitive by primitive
		t = 0;
		for (ci = 0, k = 0; ci < mesh->primitives_count; ci++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
			const cgltf_accessor	*tg = cgltf_find_accessor (p, cgltf_attribute_type_tangent, 0);
			cgltf_size				count = p->indices ? p->indices->count : pa->count, q;

			if (tg)
			{
				if (!Gltf_TangentAttrOk (tg, pa, msg, sizeof(msg)))
					goto bad;
				for (v = 0; v < (int)pa->count; v++)
				{
					float	*o = given + (k + v) * 4, tt[3];

					cgltf_accessor_read_float (tg, v, o, 4);
					if (!Gltf_TangentValueOk (o, g0 + k + v, msg, sizeof(msg)))
						goto bad;
					if (B)
					{
						int		r;

						for (r = 0; r < 3; r++)
							tt[r] = B[r] * o[0] + B[4 + r] * o[1] + B[8 + r] * o[2];
						VectorCopy (tt, o);
						if (bdet < 0)
							o[3] = -o[3];
					}
				}
			}
			for (q = 0; q + 2 < count; q += 3, t++)
				for (v = 0; v < 3; v++)
				{
					cgltf_size	ix = p->indices ? cgltf_accessor_read_index (p->indices, q + v) : q + v;

					tris[t * 3 + v] = k + (int)(ix < pa->count ? ix : 0);
				}
			k += (int)pa->count;
		}
		for (v = 0; v < nd; v++)
			if (given[v * 4 + 3] == 0)
				*gen_out = 1;
		nx = Gltf_NodeTangents (pos, nrm, uv, given, nd, tris, ntri, &vt, &src, corner, msg, sizeof(msg));
		if (nx < 0)
			goto bad;
		if (nx)
		{
			// the copies go after every vertex of the model (gv's numbering of the file's vertices is kept)
			skel_gvert_t	*g2 = (skel_gvert_t *)realloc (gv, ((size_t)ngv + nx + 1) * sizeof(skel_gvert_t));

			if (!g2)
			{
				free (vt); free (src);
				free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
				goto nomem;
			}
			gv = g2;
			for (v = 0; v < nx; v++)
			{
				gv[ngv + v] = gv[g0 + src[nd + v]];
				memcpy (gv[ngv + v].tan, vt + (nd + v) * 4, 4 * sizeof(float));
			}
		}
		for (v = 0; v < nd; v++)
			memcpy (gv[g0 + v].tan, vt + v * 4, 4 * sizeof(float));
		t = 0;
		for (ci = 0, part = part0; ci < mesh->primitives_count; ci++, part++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count, q;

			pcorner[part] = (int *)malloc (((size_t)count + 1) * sizeof(int));
			if (!pcorner[part])
			{
				free (vt); free (src);
				free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
				goto nomem;
			}
			for (q = 0; q + 2 < count; q += 3, t++)
				for (v = 0; v < 3; v++)
				{
					int		c = corner[t * 3 + v];

					pcorner[part][q + v] = c < nd ? g0 + c : ngv + (c - nd);
				}
		}
		ngv += nx;
		pb += nd;
		free (vt); free (src);
		free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
		continue;
bad:
		free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
		Gltf_Fail (err, name, "node '%s': %s", dnl[d]->name ? dnl[d]->name : "(unnamed)", msg);
		goto fail;
	}
	// glTF axes -> Quake axes (the node transforms are in the vertices already)
	for (v = 0; v < ngv; v++)
	{
		float	q[4];

		Gltf_TangentToQuake (gv[v].tan, NULL, 0, q);
		memcpy (gv[v].tan, q, sizeof(q));
	}
	*gv_io = gv;
	*ngv_io = ngv;
	*pcorner_out = pcorner;
	return 1;

nomem:
	Gltf_Fail (err, name, "out of memory (tangents)");
fail:
	*gv_io = gv;
	Gltf_FreeCorners (pcorner, nparts);
	return 0;
}

static rmodel_t *Gltf_LoadSkinned (rm_arena_t *arena, const char *name, const rmodel_t *orig, const cgltf_data *data, const cgltf_node *const *dnl, int ndn,
	const byte *glb, int len, int verbose, rm_error_t *err)
{
	int					badn = 0, zuv = 0;
	char				badmsg[96] = "";
	const cgltf_node	*node = NULL;
	const cgltf_skin	*skin;
	const cgltf_mesh	*mesh;
	int					d, nskin, has_static_free = 0, nparts = 0, *pjoint = NULL;
	float				*pbind = NULL;			// per drawn node: the static bind transform (Gltf_StaticBind), unused for skinned nodes
	rmodel_t			*rm = NULL;
	rm_skel_t			*sk = NULL;
	skel_gvert_t		*gv = NULL;
	rm_skinvert_t		*fv = NULL;
	int					*fsrc = NULL, *vmap = NULL;
	unsigned int		*indexes = NULL;
	rm_mesh_t			*meshes = NULL;
	unsigned char		*palj = NULL;
	int					*palfirst = NULL, *palcount = NULL;
	float				*fmats = NULL, *tpos = NULL;
	skel_mapline_t		*maplines = NULL;
	char				*text = NULL;
	int					nj, nf = orig->num_frames, ngv = 0, nfv = 0, nfvcap = 0, nidx = 0, nmesh = 0, ntri = 0, npal = 0, palcap = 0, pjn = 0;
	int					P = RM_PaletteSize (), curcount = 0, curpal = -1, slot[256], maxobj = -1, nmap = 0;
	int					i, j, k, f, flip, have_flag, flag_value, need_fpos;
	cgltf_size			ci;
	char				msg[160];
	size_t				total_idx = 0;
	int					need_tan = 0, tan_gen = 0, ngv0 = 0, nparts_all = 0, **pcs = NULL;	// tangents

#define SK_FAIL(...)	do { Gltf_Fail (err, name, __VA_ARGS__); goto fail; } while (0)

	memset (slot, 0xff, sizeof(slot));
	for (d = 0; d < ndn; d++)
		if (dnl[d]->skin && !node)
			node = dnl[d];
	if (!node)
		SK_FAIL ("no skinned node");
	skin = node->skin;
	nskin = (int)skin->joints_count;
	pjoint = (int *)calloc (ndn, sizeof(int));
	pbind = (float *)calloc ((size_t)ndn * 16, sizeof(float));
	if (!pjoint || !pbind)
		SK_FAIL ("out of memory");
	for (d = 0; d < ndn; d++)
	{
		const cgltf_node	*n = dnl[d];

		nparts += (int)n->mesh->primitives_count;
		if (n->skin && n->skin != skin)
			SK_FAIL ("mesh nodes '%s' and '%s' use different skins: one skeleton per model", node->name ? node->name : "(unnamed)", n->name ? n->name : "(unnamed)");
		if (!n->skin)
		{
			if (!Gltf_StaticBind (skin, n, nskin, pbind + d * 16, &pjoint[d]))
				SK_FAIL ("static mesh node '%s': its joint's transform cannot be inverted", n->name ? n->name : "(unnamed)");
			if (pjoint[d] == nskin)
				has_static_free = 1;
		}
	}
	nj = nskin + has_static_free;		// one more joint (identity in every pose) for static nodes under no joint
	if (nskin < 1 || nj > RM_MAX_JOINTS)
		SK_FAIL ("the skin has %i joints (1 to %i supported%s)", nskin, RM_MAX_JOINTS, has_static_free ? ", one used by the static mesh nodes" : "");
	if (!skin->inverse_bind_matrices || skin->inverse_bind_matrices->type != cgltf_type_mat4 || (int)skin->inverse_bind_matrices->count < nskin)
		SK_FAIL ("the skin has no inverse bind matrices (export the armature with its bind pose; identity binds are not supported)");
	if (nf > RM_MAX_FRAMES || nf < 1)
		SK_FAIL ("bad frame count %i", nf);
	for (d = 0; d < ndn; d++)
		if (dnl[d]->mesh->primitives_count == 0)
			SK_FAIL ("node '%s': mesh without primitives", dnl[d]->name ? dnl[d]->name : "(unnamed)");

	// ---- vertices of all primitives (bind pose, Quake axes), triangles ----
	for (d = 0; d < ndn; d++)
	for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++)
	{
		const cgltf_primitive	*p = &mesh->primitives[ci];
		const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
		const cgltf_accessor	*na = cgltf_find_accessor (p, cgltf_attribute_type_normal, 0);
		const cgltf_accessor	*ta = Gltf_PrimUv (p);
		const cgltf_accessor	*ja = cgltf_find_accessor (p, cgltf_attribute_type_joints, 0);
		const cgltf_accessor	*wa = cgltf_find_accessor (p, cgltf_attribute_type_weights, 0);

		if (p->type != cgltf_primitive_type_triangles)
			SK_FAIL ("primitive %i is not a triangle list", (int)ci);
		if (p->has_draco_mesh_compression)
			SK_FAIL ("Draco compression is not supported");
		if (!pa || pa->type != cgltf_type_vec3)
			SK_FAIL ("primitive %i has no POSITION (vec3)", (int)ci);
		if (!na || na->type != cgltf_type_vec3)
			SK_FAIL ("primitive %i has no NORMAL (vec3)", (int)ci);
		if (ta && ta->type != cgltf_type_vec2)
			SK_FAIL ("primitive %i: its TEXCOORD set is not a vec2", (int)ci);
		if (!dnl[d]->skin)
		{
			// a static node
			if (ja || wa)
				SK_FAIL ("node '%s' has JOINTS_0 / WEIGHTS_0 but no skin: skin it, or remove the weights", dnl[d]->name ? dnl[d]->name : "(unnamed)");
			ja = wa = pa;		// (only the counts below)
		}
		else
		{
		if (!ja || !wa)
			SK_FAIL ("primitive %i of a skinned mesh has no JOINTS_0 / WEIGHTS_0", (int)ci);
		if (ja->type != cgltf_type_vec4 || wa->type != cgltf_type_vec4)
			SK_FAIL ("primitive %i: JOINTS_0 / WEIGHTS_0 are not vec4", (int)ci);
		if (ja->component_type != cgltf_component_type_r_8u && ja->component_type != cgltf_component_type_r_16u)
			SK_FAIL ("primitive %i: JOINTS_0 is not unsigned byte or short", (int)ci);
		}
		if (cgltf_find_accessor (p, cgltf_attribute_type_joints, 1) || cgltf_find_accessor (p, cgltf_attribute_type_weights, 1))
			SK_FAIL ("more than %i joint influences per vertex (JOINTS_1) are not supported", RM_MAX_INFLUENCE);
		if (p->targets_count > 0)
			SK_FAIL ("a skinned mesh with morph targets is not supported");
		if (pa->count != na->count || pa->count != ja->count || pa->count != wa->count || (ta && pa->count != ta->count))
			SK_FAIL ("primitive %i: attribute counts differ", (int)ci);
		if ((int64_t)ngv + (int64_t)pa->count > (rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS))
			SK_FAIL ("too many vertices (limit %i)", rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS);
		ngv += (int)pa->count;
		total_idx += p->indices ? p->indices->count : pa->count;
	}
	gv = (skel_gvert_t *)calloc ((size_t)ngv + 1, sizeof(skel_gvert_t));
	indexes = (unsigned int *)malloc ((total_idx + 3) * sizeof(unsigned int));
	meshes = (rm_mesh_t *)calloc (total_idx / 3 + nparts + 2, sizeof(rm_mesh_t));		// a palette split starts a mesh in the middle of a primitive
	vmap = (int *)malloc (((size_t)ngv + 1) * sizeof(int));
	nfvcap = ngv + 16;
	fv = (rm_skinvert_t *)malloc ((size_t)nfvcap * sizeof(rm_skinvert_t));
	fsrc = (int *)malloc ((size_t)nfvcap * sizeof(int));
	if (!gv || !indexes || !meshes || !vmap || !fv || !fsrc)
		SK_FAIL ("out of memory");

	{
		int		base = 0;

		for (d = 0; d < ndn; d++)
		for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
			const cgltf_accessor	*na = cgltf_find_accessor (p, cgltf_attribute_type_normal, 0);
			const cgltf_accessor	*ta = Gltf_PrimUv (p);
			const cgltf_accessor	*ja = cgltf_find_accessor (p, cgltf_attribute_type_joints, 0);
			const cgltf_accessor	*wa = cgltf_find_accessor (p, cgltf_attribute_type_weights, 0);
			int						cnt = (int)pa->count, v;

			for (v = 0; v < cnt; v++)
			{
				skel_gvert_t	*g = &gv[base + v];
				float			gp[3], gn[3], q[3], l, w[4], sum = 0;
				cgltf_uint		jj[4];
				int				best = 0;

				if (!cgltf_accessor_read_float (pa, v, gp, 3) || !cgltf_accessor_read_float (na, v, gn, 3)
					|| (dnl[d]->skin && (!cgltf_accessor_read_uint (ja, v, jj, 4) || !cgltf_accessor_read_float (wa, v, w, 4))))
					SK_FAIL ("primitive %i: unreadable vertex data", (int)ci);
				Gltf_NoteNormal (gn, base + v, &badn, badmsg, sizeof(badmsg));
				if (!dnl[d]->skin)
				{
					// static node: its bind position and normal (Gltf_StaticBind), weight 1 on its joint
					const float	*B = pbind + d * 16;
					float		bp[3], bn[3], inv[16], nm[16];
					int			r;

					for (r = 0; r < 3; r++)
						bp[r] = B[r] * gp[0] + B[4 + r] * gp[1] + B[8 + r] * gp[2] + B[12 + r];
					if (!Gltf_Mat4Inverse (B, inv))
						memcpy (inv, B, sizeof(inv));
					for (r = 0; r < 16; r++)
						nm[r] = inv[(r % 4) * 4 + r / 4];		// transpose
					for (r = 0; r < 3; r++)
						bn[r] = nm[r] * gn[0] + nm[4 + r] * gn[1] + nm[8 + r] * gn[2];
					VectorCopy (bp, gp);
					VectorCopy (bn, gn);
					jj[0] = (cgltf_uint)pjoint[d];
					jj[1] = jj[2] = jj[3] = 0;
					w[0] = 1;
					w[1] = w[2] = w[3] = 0;
				}
				if (ta)
				{
					cgltf_accessor_read_float (ta, v, g->st, 2);
					if (!(fabs (g->st[0]) < GLTF_MAX_COORD && fabs (g->st[1]) < GLTF_MAX_COORD))
						g->st[0] = g->st[1] = 0;
				}
				Gltf_ToQuake (gp, q);
				if (!(fabs (q[0]) < GLTF_MAX_COORD && fabs (q[1]) < GLTF_MAX_COORD && fabs (q[2]) < GLTF_MAX_COORD))
					SK_FAIL ("a vertex position is not finite or out of range");
				VectorCopy (q, g->pos);
				Gltf_ToQuake (gn, q);
				l = (float)sqrt ((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2]);
				if (l > 1e-6f && l < 1e6f)
				{
					g->nrm[0] = q[0] / l; g->nrm[1] = q[1] / l; g->nrm[2] = q[2] / l;
				}
				else
				{
					g->nrm[0] = 0; g->nrm[1] = 0; g->nrm[2] = 1;
				}
				for (k = 0; k < 4; k++)
				{
					if (jj[k] >= (cgltf_uint)(dnl[d]->skin ? nskin : nj))
						SK_FAIL ("vertex %i: joint index %u is outside the skin (%i joints)", base + v, (unsigned)jj[k], nskin);
					if (!(w[k] >= 0 && w[k] <= 1.0001f))
						SK_FAIL ("vertex %i: weight %g is not in 0..1", base + v, w[k]);
					sum += w[k];
				}
				if (!(sum > 0.99f && sum < 1.01f))
					SK_FAIL ("vertex %i: the weights sum to %g, not 1", base + v, sum);
				{
					int		q8[4], tot = 0;

					for (k = 0; k < 4; k++)
					{
						q8[k] = (int)(w[k] / sum * 255.0f + 0.5f);
						tot += q8[k];
						if (q8[k] > q8[best])
							best = k;
					}
					q8[best] += 255 - tot;		// the weights sum to 255 exactly
					if (q8[best] < 0 || q8[best] > 255)
						SK_FAIL ("vertex %i: weights cannot be quantised", base + v);
					for (k = 0; k < 4; k++)
					{
						g->w[k] = (byte)q8[k];
						g->gj[k] = q8[k] ? (byte)jj[k] : 0;
					}
				}
			}
			base += cnt;
		}
	}

	// tangents for a model whose materials have a normal map (split copies of vertices are appended to gv)
	need_tan = Gltf_NeedTangents (dnl, ndn);
	ngv0 = ngv;
	nparts_all = nparts;
	if (need_tan)
	{
		int	max_pv = rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS;
		int	max_rv = rm_ext_limits ? RM_MAX_RENDERVERTS_EXT : 65535;
		int	lim = max_pv < max_rv ? max_pv : max_rv;

		if (!Gltf_SkinTangents (name, dnl, ndn, pbind, &gv, &ngv, &pcs, &tan_gen, err))
			goto fail;
		if (ngv > lim)
			SK_FAIL ("%i vertices after the tangent split (%i added where the tangents of one vertex differ): the limit is %i", ngv, ngv - ngv0, lim);
		{
			int	*vm = (int *)realloc (vmap, ((size_t)ngv + 1) * sizeof(int));

			if (!vm)
				SK_FAIL ("out of memory");
			vmap = vm;
		}
	}

	// triangles in file order; a new palette (and a new mesh) whenever the joints a triangle needs do not fit the current one
	{
		int		pbase = 0, part = 0;

		for (d = 0; d < ndn; d++)
		for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;
			cgltf_size				t, vcount = cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;
			int						obj = 0, mat = Gltf_PrimMaterial (data, p);

			have_flag = Gltf_KpBool (&dnl[d]->extras, GK_WINDING, &flag_value) > 0;
			flip = !(have_flag && !flag_value);			// (the node transform of a skinned mesh is ignored: glTF 2.0 3.7.3.2)

			Gltf_PrimSubobject (data, p, &obj);
			if (obj > maxobj)
				maxobj = obj;
			if (count % 3)
				count -= count % 3;
			for (t = 0; t < count; t += 3)
			{
				cgltf_size	ix[3];
				unsigned char	uj[12];
				int			nu = 0, add = 0, a;

				for (k = 0; k < 3; k++)
				{
					ix[k] = p->indices ? cgltf_accessor_read_index (p->indices, t + k) : t + k;
					if (ix[k] >= vcount)
						SK_FAIL ("index %u outside the vertex array", (unsigned)ix[k]);
				}
				zuv += Gltf_ZeroUvTri (p, ix);
				for (k = 0; k < 3; k++)
				{
					for (a = 0; a < 4; a++)
					{
						int		u;

						if (!gv[pbase + ix[k]].w[a])
							continue;
						for (u = 0; u < nu; u++)
							if (uj[u] == gv[pbase + ix[k]].gj[a])
								break;
						if (u == nu)
							uj[nu++] = gv[pbase + ix[k]].gj[a];
					}
				}
				for (a = 0; a < nu; a++)
					if (curpal < 0 || slot[uj[a]] < 0)
						add++;
				if (curpal < 0 || curcount + add > P)
				{
					// start a palette
					if (npal >= RM_MAX_PALETTES)
						SK_FAIL ("too many joint palettes (more than %i)", RM_MAX_PALETTES);
					if (npal == palcap)
					{
						palcap = palcap ? palcap * 2 : 8;
						int	*pf = (int *)realloc (palfirst, palcap * sizeof(int)), *pc;

						if (pf)
							palfirst = pf;
						pc = (int *)realloc (palcount, palcap * sizeof(int));
						if (pc)
							palcount = pc;
						if (!pf || !pc)
							SK_FAIL ("out of memory");
					}
					curpal = npal++;
					curcount = 0;
					palfirst[curpal] = pjn;
					palcount[curpal] = 0;
					for (a = 0; a < 256; a++)
						slot[a] = -1;
					memset (vmap, 0xff, ((size_t)ngv + 1) * sizeof(int));
				}
				for (a = 0; a < nu; a++)
					if (slot[uj[a]] < 0)
					{
						unsigned char	*pj = (unsigned char *)realloc (palj, (size_t)pjn + 1);

						if (!pj)
							SK_FAIL ("out of memory");
						palj = pj;
						palj[pjn++] = uj[a];
						slot[uj[a]] = curcount++;
					}
				palcount[curpal] = curcount;
				if (nmesh == 0 || meshes[nmesh - 1].object != obj || meshes[nmesh - 1].material != mat || meshes[nmesh - 1].palette != curpal)
				{
					meshes[nmesh].object = obj;
					meshes[nmesh].first_index = nidx;
					meshes[nmesh].num_indexes = 0;
					meshes[nmesh].material = mat;
					meshes[nmesh].palette = curpal;
					nmesh++;
				}
				for (k = 0; k < 3; k++)
				{
					int		src = (pcs && pcs[part]) ? pcs[part][t + k] : pbase + (int)ix[k], id;		// (the corner's vertex after the tangent split)

					if (vmap[src] < 0)
					{
						rm_skinvert_t	*o;

						int	max_pv = rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS;

						if (nfv >= max_pv)
							SK_FAIL ("too many vertices after splitting for palettes (limit %i)", max_pv);
						if (nfv == nfvcap)
						{
							nfvcap *= 2;
							rm_skinvert_t	*f2 = (rm_skinvert_t *)realloc (fv, (size_t)nfvcap * sizeof(rm_skinvert_t));
							int			*s2;

							if (f2)
								fv = f2;
							s2 = (int *)realloc (fsrc, (size_t)nfvcap * sizeof(int));
							if (s2)
								fsrc = s2;
							if (!f2 || !s2)
								SK_FAIL ("out of memory");
						}
						o = &fv[nfv];
						memset (o, 0, sizeof(*o));
						VectorCopy (gv[src].pos, o->pos);
						VectorCopy (gv[src].nrm, o->nrm);
						for (a = 0; a < 4; a++)
						{
							o->gj[a] = gv[src].gj[a];
							o->w[a] = gv[src].w[a];
							o->lj[a] = gv[src].w[a] ? (byte)slot[gv[src].gj[a]] : 0;
						}
						o->palette = curpal;
						fsrc[nfv] = src;
						vmap[src] = nfv++;
					}
					id = vmap[src];
					ix[k] = (cgltf_size)id;
				}
				if (nfv > (rm_ext_limits ? RM_MAX_RENDERVERTS_EXT : 65535))
					SK_FAIL ("too many vertices (%i)", nfv);
				indexes[nidx++] = (unsigned int)ix[0];
				indexes[nidx++] = (unsigned int)ix[flip ? 2 : 1];
				indexes[nidx++] = (unsigned int)ix[flip ? 1 : 2];
				meshes[nmesh - 1].num_indexes += 3;
				ntri++;
			}
			pbase += (int)vcount;
			part++;
		}
	}
	if (ntri == 0)
		SK_FAIL ("no triangles");
	if (npal == 1)
	{
		// one palette: the vertices keep the file's numbering (what "vertex 3" or an emitter's vertex means does not depend on triangle order);
		// vertices no triangle uses come along, with the influences whose joint is not in the palette dropped (they are never drawn)
		rm_skinvert_t	*fv2 = (rm_skinvert_t *)calloc ((size_t)ngv + 1, sizeof(rm_skinvert_t));

		if (!fv2)
			SK_FAIL ("out of memory");
		for (i = 0; i < ngv; i++)
		{
			rm_skinvert_t	*o = &fv2[i];

			VectorCopy (gv[i].pos, o->pos);
			VectorCopy (gv[i].nrm, o->nrm);
			for (k = 0; k < 4; k++)
				if (gv[i].w[k] && slot[gv[i].gj[k]] >= 0)
				{
					o->gj[k] = gv[i].gj[k];
					o->w[k] = gv[i].w[k];
					o->lj[k] = (byte)slot[gv[i].gj[k]];
				}
			o->palette = 0;
		}
		for (i = 0; i < nidx; i++)
			indexes[i] = (unsigned int)fsrc[indexes[i]];
		for (i = 0; i < ngv; i++)
			fsrc[i] = i;
		free (fv);
		fv = fv2;
		nfv = ngv;
	}

	// ---- the model ----
	rm = (rmodel_t *)RM_Alloc (arena, sizeof(rmodel_t));
	Gltf_CopyOriginal (arena, rm, orig);
	rm->gltf = 1;
	rm->num_gltf_frames = nf;
	rm->num_frames = nf;
	rm->num_poseverts = nfv;
	rm->num_verts = nfv;
	rm->verts = (rm_vert_t *)RM_AllocArray (arena, nfv, sizeof(rm_vert_t));
	rm->frames = (rm_frame_t *)RM_AllocArray (arena, nf, sizeof(rm_frame_t));
	if ((double)nf * nfv * sizeof(dtrivertx_t) > (double)GLTF_MAX_BYTES)
		SK_FAIL ("model too large (%i frames x %i vertices)", nf, nfv);
	rm->vframes = (dtrivertx_t *)RM_AllocArray (arena, (size_t)nf * nfv, sizeof(dtrivertx_t));
	for (i = 0; i < nfv; i++)
	{
		rm->verts[i].st[0] = gv[fsrc[i]].st[0];
		rm->verts[i].st[1] = gv[fsrc[i]].st[1];
		rm->verts[i].posevert = (unsigned int)i;
		rm->verts[i].shadow_z = (byte)(i % 10);
	}
	if (need_tan)
	{
		// one static set, the bind pose (the vertex shader skins it with the normal's matrix)
		rm->tan_frames = 1;
		rm->ftan = (float *)RM_AllocArray (arena, (size_t)nfv * 4, sizeof(float));
		for (i = 0; i < nfv; i++)
			memcpy (rm->ftan + (size_t)i * 4, gv[fsrc[i]].tan, 4 * sizeof(float));
		rm->tan_generated = tan_gen;
		rm->tan_split = ngv - ngv0;
	}
	for (f = 0; f < nf; f++)
	{
		rm_frame_t	*fr = &rm->frames[f];

		fr->scale[0] = fr->scale[1] = fr->scale[2] = 1;
	}

	rm->num_tris = ntri;
	rm->maxobj = maxobj;
	rm->num_indexes = nidx;
	rm->indexes = (unsigned int *)RM_AllocArray (arena, nidx, sizeof(unsigned int));
	memcpy (rm->indexes, indexes, (size_t)nidx * sizeof(unsigned int));
	rm->num_meshes = nmesh;
	rm->meshes = (rm_mesh_t *)RM_AllocArray (arena, nmesh, sizeof(rm_mesh_t));
	memcpy (rm->meshes, meshes, (size_t)nmesh * sizeof(rm_mesh_t));
	rm->report.groups = nparts;
	rm->report.maxobj = maxobj;
	rm->smooth = 1;			// real normals: skinned in the shader, the table lighting does not apply
	rm->bad_normals = badn;
	strcpy (rm->bad_normal_msg, badmsg);
	rm->zero_uv_tris = zuv;
	Gltf_Materials (arena, rm, data, glb, len);		// (skeletal replacements carry materials too: the base-colour image for skin = embedded, the specular term)

	// ---- the skeleton ----
	sk = (rm_skel_t *)RM_Alloc (arena, sizeof(rm_skel_t));
	rm->skel = sk;
	sk->num_joints = nj;
	sk->parent = (int *)RM_AllocArray (arena, nj, sizeof(int));
	sk->order = (int *)RM_AllocArray (arena, nj, sizeof(int));
	sk->pre = (float *)RM_AllocArray (arena, (size_t)nj * 16, sizeof(float));
	sk->rest = (float *)RM_AllocArray (arena, (size_t)nj * 10, sizeof(float));
	sk->k = (float *)RM_AllocArray (arena, (size_t)nj * 16, sizeof(float));
	sk->verts = (rm_skinvert_t *)RM_AllocArray (arena, nfv, sizeof(rm_skinvert_t));
	memcpy (sk->verts, fv, (size_t)nfv * sizeof(rm_skinvert_t));
	sk->max_palette = P;
	sk->num_palettes = npal;
	sk->pal_first = (int *)RM_AllocArray (arena, npal, sizeof(int));
	sk->pal_count = (int *)RM_AllocArray (arena, npal, sizeof(int));
	sk->pal_joints = (unsigned char *)RM_Alloc (arena, (size_t)pjn);
	memcpy (sk->pal_first, palfirst, (size_t)npal * sizeof(int));
	memcpy (sk->pal_count, palcount, (size_t)npal * sizeof(int));
	memcpy (sk->pal_joints, palj, (size_t)pjn);
	sk->frame_range = (int *)RM_AllocArray (arena, nf, sizeof(int));
	sk->frame_t = (float *)RM_AllocArray (arena, nf, sizeof(float));

	if (has_static_free)
	{
		// the static joint: no parent, rest identity, k = the axes change only, so its pose matrix is the identity
		j = nskin;
		sk->parent[j] = -1;
		memset (sk->rest + j * 10, 0, 10 * sizeof(float));
		sk->rest[j * 10 + 6] = 1;
		sk->rest[j * 10 + 7] = sk->rest[j * 10 + 8] = sk->rest[j * 10 + 9] = 1;
		for (i = 0; i < 16; i++)
			sk->pre[j * 16 + i] = (i % 5) == 0 ? 1.0f : 0.0f;
		memcpy (sk->k + j * 16, skel_cinv, sizeof(skel_cinv));
	}
	for (j = 0; j < nskin; j++)
	{
		const cgltf_node	*jn = skin->joints[j];
		const cgltf_node	*a;
		float				ibm[16], pre[16], loc[16];
		int					depth = 0;

		if (jn->has_matrix)
			SK_FAIL ("joint %i (%s) is placed by a matrix (use translation / rotation / scale)", j, jn->name ? jn->name : "unnamed");
		if (!cgltf_accessor_read_float (skin->inverse_bind_matrices, j, ibm, 16))
			SK_FAIL ("unreadable inverse bind matrix %i", j);
		for (i = 0; i < 16; i++)
			if (!(fabs (ibm[i]) < 1e7f))
				SK_FAIL ("inverse bind matrix %i is not finite", j);
		RM_Mat4Mul (ibm, skel_cinv, sk->k + j * 16);
		sk->rest[j * 10 + 0] = jn->has_translation ? jn->translation[0] : 0;
		sk->rest[j * 10 + 1] = jn->has_translation ? jn->translation[1] : 0;
		sk->rest[j * 10 + 2] = jn->has_translation ? jn->translation[2] : 0;
		sk->rest[j * 10 + 3] = jn->has_rotation ? jn->rotation[0] : 0;
		sk->rest[j * 10 + 4] = jn->has_rotation ? jn->rotation[1] : 0;
		sk->rest[j * 10 + 5] = jn->has_rotation ? jn->rotation[2] : 0;
		sk->rest[j * 10 + 6] = jn->has_rotation ? jn->rotation[3] : 1;
		sk->rest[j * 10 + 7] = jn->has_scale ? jn->scale[0] : 1;
		sk->rest[j * 10 + 8] = jn->has_scale ? jn->scale[1] : 1;
		sk->rest[j * 10 + 9] = jn->has_scale ? jn->scale[2] : 1;
		{
			float	*q = sk->rest + j * 10 + 3;
			float	l = (float)sqrt ((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);

			if (!(l > 1e-6f && l < 1e6f))
				SK_FAIL ("joint %i has a rotation that is not a quaternion", j);
			q[0] /= l; q[1] /= l; q[2] /= l; q[3] /= l;
		}
		// nearest joint ancestor, and the product of the plain nodes in between (outermost first)
		sk->parent[j] = -1;
		memcpy (pre, "\0\0\0\0", 0);
		for (i = 0; i < 16; i++)
			pre[i] = (i % 5) == 0 ? 1.0f : 0.0f;
		for (a = jn->parent; a && depth < 64; a = a->parent, depth++)
		{
			int		pj = Skel_JointIndex (skin, a);

			if (pj >= 0)
			{
				sk->parent[j] = pj;
				break;
			}
			cgltf_node_transform_local (a, loc);
			RM_Mat4Mul (loc, pre, pre);			// the node is outside what is already collected
		}
		if (depth >= 64)
			SK_FAIL ("joint %i: node hierarchy too deep", j);
		memcpy (sk->pre + j * 16, pre, sizeof(pre));
	}
	{
		// parents first: by depth in the joint tree
		int		*depth = (int *)calloc (nj, sizeof(int)), n = 0, d, any;

		if (!depth)
			SK_FAIL ("out of memory");
		for (j = 0; j < nj; j++)
		{
			int		p = sk->parent[j], dd = 0;

			while (p >= 0 && dd <= nj)
			{
				dd++;
				p = sk->parent[p];
			}
			if (dd > nj)
			{
				free (depth);
				SK_FAIL ("the joint hierarchy has a cycle");
			}
			depth[j] = dd;
		}
		for (d = 0; n < nj; d++)
		{
			any = 0;
			for (j = 0; j < nj; j++)
				if (depth[j] == d)
				{
					sk->order[n++] = j;
					any = 1;
				}
			if (!any && d > nj)
				break;
		}
		free (depth);
	}

	// ---- animation clips ----
	{
		int		nkeys = 0;

		sk->clips = NULL;
		if (data->animations_count > 0)
		{
			sk->num_clips = (int)data->animations_count > RM_MAX_CLIPS ? RM_MAX_CLIPS : (int)data->animations_count;
			sk->clips = (rm_clip_t *)RM_AllocArray (arena, sk->num_clips, sizeof(rm_clip_t));
		}
		for (i = 0; i < sk->num_clips; i++)
		{
			const cgltf_animation	*an = &data->animations[i];
			rm_clip_t				*cl = &sk->clips[i];

			if (an->name && an->name[0])
				strncpy (cl->name, an->name, sizeof(cl->name) - 1);
			else
				_snprintf (cl->name, sizeof(cl->name) - 1, "clip%d", i);
			cl->tracks = (rm_track_t *)RM_AllocArray (arena, (size_t)nj * 3, sizeof(rm_track_t));
			for (ci = 0; ci < an->channels_count; ci++)
			{
				const cgltf_animation_channel	*ch = &an->channels[ci];
				const cgltf_animation_sampler	*sm = ch->sampler;
				int								jn, path, comps, nk, ncomp_out;
				rm_track_t						*tr;
				float							*times, *vals;
				int								cubic;

				if (!ch->target_node || !sm || !sm->input || !sm->output)
					continue;
				jn = Skel_JointIndex (skin, ch->target_node);
				if (jn < 0)
					continue;			// a channel of a node that is not a joint (or of another skin): not used
				if (ch->target_path == cgltf_animation_path_type_translation)
					path = 0;
				else if (ch->target_path == cgltf_animation_path_type_rotation)
					path = 1;
				else if (ch->target_path == cgltf_animation_path_type_scale)
					path = 2;
				else
					continue;
				comps = path == 1 ? 4 : 3;
				cubic = sm->interpolation == cgltf_interpolation_type_cubic_spline;
				nk = (int)sm->input->count;
				if (sm->input->type != cgltf_type_scalar || nk < 1 || sm->output->type != (comps == 4 ? cgltf_type_vec4 : cgltf_type_vec3))
					SK_FAIL ("animation %s: a channel has the wrong accessor types", cl->name);
				ncomp_out = (int)sm->output->count;
				if (ncomp_out != (cubic ? 3 * nk : nk))
					SK_FAIL ("animation %s: a sampler's input and output counts disagree", cl->name);
				nkeys += nk;
				if (nkeys > SKEL_MAX_KEYS)
					SK_FAIL ("too many animation keys");
				tr = &cl->tracks[jn * 3 + path];
				if (tr->count)
					continue;			// the first channel for a joint and path wins
				times = (float *)RM_AllocArray (arena, nk, sizeof(float));
				vals = (float *)RM_AllocArray (arena, (size_t)ncomp_out * comps, sizeof(float));
				if (cgltf_accessor_unpack_floats (sm->input, times, nk) != (cgltf_size)nk
					|| cgltf_accessor_unpack_floats (sm->output, vals, (cgltf_size)ncomp_out * comps) != (cgltf_size)ncomp_out * comps)
					SK_FAIL ("animation %s: unreadable keyframes", cl->name);
				for (k = 0; k < nk; k++)
					if (!(fabs (times[k]) < 1e6f) || times[k] < 0 || (k && times[k] < times[k - 1]))
						SK_FAIL ("animation %s: keyframe times are not increasing", cl->name);
				for (k = 0; k < ncomp_out * comps; k++)
					if (!(fabs (vals[k]) < 1e7f))
						SK_FAIL ("animation %s: a keyframe value is not finite", cl->name);
				if (path == 1)
					for (k = 0; k < ncomp_out; k++)
					{
						float	*q = vals + k * 4, l;

						if (cubic && (k % 3) != 1)
							continue;			// tangents are not normalised
						l = (float)sqrt ((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);
						if (!(l > 1e-6f))
							SK_FAIL ("animation %s: a rotation key is not a quaternion", cl->name);
						q[0] /= l; q[1] /= l; q[2] /= l; q[3] /= l;
					}
				tr->count = nk;
				tr->interp = cubic ? 2 : (sm->interpolation == cgltf_interpolation_type_step ? 1 : 0);
				tr->times = times;
				tr->vals = vals;
				if (times[nk - 1] > cl->duration)
					cl->duration = times[nk - 1];
			}
		}
	}

	// ---- the frame mapping (of the first skinned node) ----
	text = (char *)malloc (SKEL_MAX_TEXT + 1);
	maplines = (skel_mapline_t *)malloc (SKEL_MAX_MAPLINES * sizeof(skel_mapline_t));
	if (!text || !maplines)
		SK_FAIL ("out of memory");
	text[0] = 0;
	{
		char	side[MAX_QPATH + 8];
		void	*buf = NULL;
		int		n = -1, have_text = 0, nl = (int)strlen (name);

		if (ri.FS_LoadFile && nl > 4 && nl + 8 < (int)sizeof(side))
		{
			memcpy (side, name, nl - 4);
			strcpy (side + nl - 4, ".frames");
			n = ri.FS_LoadFile (side, &buf);
			if (n > 0 && buf)
			{
				if (n > SKEL_MAX_TEXT)
				{
					ri.FS_FreeFile (buf);
					SK_FAIL ("%s is larger than %i bytes", side, SKEL_MAX_TEXT);
				}
				memcpy (text, buf, n);
				text[n] = 0;
				have_text = 1;
			}
			if (buf)
				ri.FS_FreeFile (buf);
		}
		if (!have_text && Skel_ExtrasText (&node->extras, text, SKEL_MAX_TEXT))
			have_text = 1;
		if (have_text && !Skel_ParseMapping (text, maplines, &nmap, msg, sizeof(msg)))
			SK_FAIL ("%s", msg);
		if (!have_text && sk->num_clips > 0)
		{
			// no mapping: frame k plays the first clip at k / 10 s
			nmap = 1;
			maplines[0].first = 0;
			maplines[0].count = nf;
			strcpy (maplines[0].clip, sk->clips[0].name);
			maplines[0].t0 = 0;
			maplines[0].t1 = (nf - 1) * 0.1f;
		}
	}
	for (f = 0; f < nf; f++)
		sk->frame_range[f] = -1;
	if (nmap > 0)
	{
		sk->num_ranges = nmap;
		sk->ranges = (rm_range_t *)RM_AllocArray (arena, nmap, sizeof(rm_range_t));
	}
	for (i = 0; i < nmap; i++)
	{
		const skel_mapline_t	*m = &maplines[i];
		rm_range_t				*r = &sk->ranges[i];
		int						c;

		for (c = 0; c < sk->num_clips; c++)
			if (!_stricmp (sk->clips[c].name, m->clip))
				break;
		if (c == sk->num_clips)
			SK_FAIL ("frame mapping names the clip '%s', which the file does not have", m->clip);
		if (m->first + m->count > nf)
			SK_FAIL ("frame mapping: frames %i to %i, the original has %i", m->first, m->first + m->count - 1, nf);
		r->first = m->first;
		r->count = m->count;
		r->clip = c;
		r->t0 = m->t0;
		r->t1 = m->t1;
		if (r->t0 > sk->clips[c].duration + 1e-3f || r->t1 > sk->clips[c].duration + 1e-3f)
			SK_FAIL ("frame mapping: '%s' ends at %.3f s, the clip is %.3f s long", m->clip, r->t0 > r->t1 ? r->t0 : r->t1, sk->clips[c].duration);
		for (f = m->first; f < m->first + m->count; f++)
		{
			if (sk->frame_range[f] >= 0)
				SK_FAIL ("frame mapping: frame %i is in two ranges", f);
			sk->frame_range[f] = i;
			sk->frame_t[f] = m->count > 1 ? m->t0 + (m->t1 - m->t0) * (f - m->first) / (m->count - 1) : m->t0;
		}
	}

	// ---- what the CPU needs of the posed vertices: emitters (nearest vertex), bounds, normal indices ----
	need_fpos = orig->num_emitters > 0 || (!arena->sizing && orig->num_poseverts > 0);
	if (need_fpos || !arena->sizing)
	{
		size_t	nm = (size_t)nf * nj * 12;

		fmats = (float *)malloc (nm * sizeof(float));
		if (!fmats)
			SK_FAIL ("out of memory");
		for (f = 0; f < nf; f++)
			RM_SkelPose (sk, f, f, 0, 1, fmats + (size_t)f * nj * 12);
	}
	if (need_fpos)
	{
		size_t	nbytes = (size_t)nf * nfv * 3 * sizeof(float);

		if (nbytes > (size_t)GLTF_MAX_BYTES)
			SK_FAIL ("model too large (%i frames x %i vertices)", nf, nfv);
		tpos = (float *)malloc (nbytes);
		if (!tpos)
			SK_FAIL ("out of memory");
		for (f = 0; f < nf; f++)
			for (i = 0; i < nfv; i++)
				RM_SkelSkinVert (&sk->verts[i], fmats + (size_t)f * nj * 12, tpos + ((size_t)f * nfv + i) * 3, NULL);
		rm->fpos = tpos;
		Gltf_FitShadowZ (rm, orig, nfv, arena->sizing);
		Gltf_AttachEmitters (arena, rm, orig, data, node, name, verbose && !arena->sizing);
		rm->fpos = NULL;
	}
	else
		Gltf_AttachEmitters (arena, rm, orig, data, node, name, 0);		// no emitters, no shadow data to fit: only the copies
	if (!arena->sizing)
	{
		// per frame bounds: the exact pose of the frame and the stretches of the clip up to its neighbours in the mapping (the cull
		// box of a frame pair is the union of two such boxes, and the pose in between must lie in it)
		for (f = 0; f < nf; f++)
		{
			rm_frame_t	*fr = &rm->frames[f];
			int			side;

			fr->mins[0] = fr->mins[1] = fr->mins[2] = 3.4e38f;
			fr->maxs[0] = fr->maxs[1] = fr->maxs[2] = -3.4e38f;
			Skel_MeshBounds (sk, nfv, fmats + (size_t)f * nj * 12, fr->mins, fr->maxs);
			for (side = -1; side <= 1; side += 2)
			{
				int		g = f + side;

				if (g < 0 || g >= nf || sk->frame_range[f] < 0 || sk->frame_range[g] != sk->frame_range[f])
					continue;
				{
					float	t0 = sk->frame_t[f], t1 = sk->frame_t[g], dt = (float)fabs (t1 - t0);
					int		nsub = (int)ceil (dt * 30.0f), s;
					float	sub[RM_MAX_JOINTS * 12];

					if (nsub < 1) nsub = 1;
					if (nsub > 8) nsub = 8;
					for (s = 1; s < nsub; s++)
					{
						RM_SkelPoseClip (sk, sk->ranges[sk->frame_range[f]].clip, t0 + (t1 - t0) * s / nsub, sub);
						Skel_MeshBounds (sk, nfv, sub, fr->mins, fr->maxs);
					}
				}
			}
			if (!(fr->mins[0] <= fr->maxs[0]))
				fr->mins[0] = fr->mins[1] = fr->mins[2] = fr->maxs[0] = fr->maxs[1] = fr->maxs[2] = 0;
		}
		// the table normal index of the vertices the CPU reads: the emitters' (effect direction) and vertices 0 and 3 (MD2 directional light)
		{
			int		*need = (int *)calloc ((size_t)nfv, sizeof(int)), e;

			if (need)
			{
				if (nfv > 0) need[0] = 1;
				if (nfv > 3) need[3] = 1;
				for (e = 0; e < rm->num_emitters; e++)
					for (k = 0; k < (rm->emitters[e].kind == 1 ? 3 : 1); k++)
						if (rm->emitters[e].posevert[k] < nfv)
							need[rm->emitters[e].posevert[k]] = 1;
				for (i = 0; i < nfv; i++)
					if (need[i])
						for (f = 0; f < nf; f++)
						{
							float	p[3], n[3], l;

							RM_SkelSkinVert (&sk->verts[i], fmats + (size_t)f * nj * 12, p, n);
							l = (float)sqrt ((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);
							if (l > 1e-6f)
							{
								n[0] /= l; n[1] /= l; n[2] /= l;
							}
							rm->vframes[(size_t)f * nfv + i].lightnormalindex = (byte)Gltf_NormalIndex (n);
						}
				free (need);
			}
		}
	}
	rm->report.dropped_emitters += 0;

	if (verbose && !arena->sizing)
		R_Printf (PRINT_DEVELOPER, "%s: skeletal glTF replacement: %i vertices (%i before palette splits), %i triangles, %i joints, %i clips, %i frame ranges, %i palette(s) of at most %i joints, %i emitters\n",
			name, nfv, ngv, ntri, nj, sk->num_clips, sk->num_ranges, npal, P, rm->num_emitters);

	free (gv); free (fv); free (fsrc); free (vmap); free (indexes); free (meshes); free (palj); free (palfirst); free (palcount);
	free (fmats); free (tpos); free (maplines); free (text); free (pjoint); free (pbind);
	Gltf_FreeCorners (pcs, nparts_all);
	return rm;

fail:
	free (gv); free (fv); free (fsrc); free (vmap); free (indexes); free (meshes); free (palj); free (palfirst); free (palcount);
	free (fmats); free (tpos); free (maplines); free (text); free (pjoint); free (pbind);
	Gltf_FreeCorners (pcs, nparts_all);
	return NULL;
#undef SK_FAIL
}

//=============================================================================
// morph targets driven by the `weights` animation. Which convention a morph file uses, and the weights of every game frame.
//
// "frames": game frame k = base + morph target k (what tools/models/mdx2gltf.py writes; the fast path, unchanged arithmetic).
// "animation": game frame k = base + sum of target i x weight i, the weights sampled from the node's `weights` channel at the frame's clip time
//   (glTF 2.0 3.7.2.2 / 3.11), the clip time from the frame mapping (X.frames or extras.kingpin.frames, the `range` lines; default: the
//   first clip with a weights channel at k / 10 s); a clip without a weights channel for the node, or a frame in no range, uses node.weights,
//   else mesh.weights, else zeros (3.7.4).
// Which one: extras.kingpin.morph on the mesh node says it; else a file without a weights channel is "frames"; else the weights animation is
// sampled at the game frames: when it gives exactly target k at frame k (one-hot, within 1e-4: mdx2gltf output, whose "frames" clip steps through
// the targets at 10 Hz) the two agree and "frames" is used; when the file has as many targets as the original has frames but the animation is
// not one target per frame, the file is ambiguous and rejected; otherwise "animation".

// MORPH_MAX_TEXT: gl_rmshare.h

static void Gltf_FreeDeltas (float ***tdp, float ***tdn, int n)
{
	int		k;

	for (k = 0; k < n; k++)
	{
		if (*tdp)
			free ((*tdp)[k]);
		if (*tdn)
			free ((*tdn)[k]);
	}
	free (*tdp);
	free (*tdn);
	*tdp = *tdn = NULL;
}

// the frame mapping text of a model: X.frames beside the original, else extras.kingpin.frames of the node (node NULL: X.frames only, as for an
// MD3). 1 found, 0 none, -1 error (msg)
int Gltf_MappingText (const char *name, const cgltf_node *node, char *text, int size, char *msg, int msgsize)
{
	char	side[MAX_QPATH + 8];
	void	*buf = NULL;
	int		n, nl = (int)strlen (name);

	text[0] = 0;
	if (ri.FS_LoadFile && nl > 4 && nl + 8 < (int)sizeof(side))
	{
		memcpy (side, name, nl - 4);
		strcpy (side + nl - 4, ".frames");
		n = ri.FS_LoadFile (side, &buf);
		if (n > 0 && buf)
		{
			if (n >= size)
			{
				ri.FS_FreeFile (buf);
				_snprintf (msg, msgsize, "%s is larger than %i bytes", side, size - 1);
				return -1;
			}
			memcpy (text, buf, n);
			text[n] = 0;
			ri.FS_FreeFile (buf);
			return 1;
		}
		if (buf)
			ri.FS_FreeFile (buf);
	}
	return node ? Gltf_KpString (&node->extras, GK_FRAMES, text, size) > 0 : 0;
}

// the animation's channel for the node's weights (NULL: none)
static const cgltf_animation_channel *Gltf_WeightsChannel (const cgltf_animation *an, const cgltf_node *node)
{
	cgltf_size	i;

	for (i = 0; i < an->channels_count; i++)
		if (an->channels[i].target_node == node && an->channels[i].target_path == cgltf_animation_path_type_weights && an->channels[i].sampler)
			return &an->channels[i];
	return NULL;
}

// the weights of a channel at time t (clamped to the keys; LINEAR, STEP, CUBICSPLINE: glTF 2.0 Appendix C). 0 when the accessors do not fit (msg)
static int Gltf_SampleWeights (const cgltf_animation_sampler *sm, float t, int n, float *out, char *msg, int msgsize)
{
	int			nk = (int)sm->input->count, cubic = sm->interpolation == cgltf_interpolation_type_cubic_spline, per = cubic ? 3 : 1;
	int			k, a, b, i;
	float		ta, tb, u;
	float		*times, *vals;

	if (sm->input->type != cgltf_type_scalar || sm->output->type != cgltf_type_scalar || nk < 1 || n < 1
		|| sm->output->count % ((cgltf_size)per * n) || sm->output->count / per / n != (cgltf_size)nk)
	{
		_snprintf (msg, msgsize, "a weights animation does not fit the %i morph targets (keys and values disagree)", n);
		return 0;
	}
	times = (float *)malloc ((size_t)nk * sizeof(float));
	vals = (float *)malloc ((size_t)nk * per * n * sizeof(float));
	if (!times || !vals || cgltf_accessor_unpack_floats (sm->input, times, nk) != (cgltf_size)nk
		|| cgltf_accessor_unpack_floats (sm->output, vals, (cgltf_size)nk * per * n) != (cgltf_size)nk * per * n)
	{
		free (times); free (vals);
		_snprintf (msg, msgsize, "a weights animation is unreadable");
		return 0;
	}
	for (k = 0; k < nk; k++)
		if (!(times[k] >= 0 && times[k] < 1e6f) || (k && times[k] < times[k - 1]))
		{
			free (times); free (vals);
			_snprintf (msg, msgsize, "a weights animation's key times are not increasing");
			return 0;
		}
	for (k = 0; k < nk * per * n; k++)
		if (!(fabs (vals[k]) < 1e6f))
		{
			free (times); free (vals);
			_snprintf (msg, msgsize, "a weights animation has a value that is not finite");
			return 0;
		}
	// the key interval
	if (t <= times[0] || nk == 1)
		a = b = 0, u = 0;
	else if (t >= times[nk - 1])
		a = b = nk - 1, u = 0;
	else
	{
		for (a = 0; a + 1 < nk && times[a + 1] <= t; a++)
			;
		b = a + 1;
		ta = times[a];
		tb = times[b];
		u = tb > ta ? (t - ta) / (tb - ta) : 0;
	}
	for (i = 0; i < n; i++)
	{
		if (a == b || sm->interpolation == cgltf_interpolation_type_step)
			out[i] = vals[(a * per + (cubic ? 1 : 0)) * n + i];
		else if (cubic)
		{
			float	d = times[b] - times[a], u2 = u * u, u3 = u2 * u;
			float	p0 = vals[(a * 3 + 1) * n + i], m0 = vals[(a * 3 + 2) * n + i], p1 = vals[(b * 3 + 1) * n + i], m1 = vals[(b * 3) * n + i];

			out[i] = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * d * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * d * m1;
		}
		else
			out[i] = vals[a * n + i] + (vals[b * n + i] - vals[a * n + i]) * u;
	}
	free (times);
	free (vals);
	return 1;
}

// the plan for a morph node: *wout NULL = "frames" (target k is frame k); else [nf][nt] weights (malloc'd). nf: the frames the model must have.
// Returns 0 after Gltf_Fail.
static int Gltf_MorphPlan (const char *name, const cgltf_data *data, const cgltf_node *node, int nf, int nt, float **wout, int *animated, rm_error_t *err)
{
	char			mode[32], msg[200];
	char			*text = NULL;
	skel_mapline_t	*lines = NULL;
	int				nlines = 0, have, f, i, k, first = -1, explicit = 0, agree;
	int				*fclip = NULL;
	float			*ft = NULL, *W = NULL, *dflt = NULL;
	const cgltf_mesh	*mesh = node->mesh;

#define MP_FAIL(...)	do { Gltf_Fail (err, name, __VA_ARGS__); goto fail; } while (0)

	*wout = NULL;
	*animated = 0;
	mode[0] = 0;
	if (Gltf_KpString (&node->extras, GK_MORPH, mode, sizeof(mode)) > 0)
		explicit = 1;
	for (i = 0; i < (int)data->animations_count; i++)
		if (Gltf_WeightsChannel (&data->animations[i], node))
		{
			first = i;
			break;
		}
	if (explicit && !strcmp (mode, "frames"))
		return 1;
	if (!explicit && first < 0)
		return 1;			// no weights animation: one target per frame
	if (nt < 1)
		MP_FAIL ("extras.kingpin.morph is \"animation\" but the mesh has no morph targets");
	if (first < 0)
		MP_FAIL ("extras.kingpin.morph is \"animation\" but no animation has a weights channel for node '%s'", node->name ? node->name : "(unnamed)");

	// the frame times
	text = (char *)malloc (MORPH_MAX_TEXT);
	lines = (skel_mapline_t *)malloc (SKEL_MAX_MAPLINES * sizeof(skel_mapline_t));
	fclip = (int *)malloc ((size_t)nf * sizeof(int));
	ft = (float *)malloc ((size_t)nf * sizeof(float));
	W = (float *)malloc ((size_t)nf * nt * sizeof(float));
	dflt = (float *)calloc ((size_t)nt, sizeof(float));
	if (!text || !lines || !fclip || !ft || !W || !dflt)
		MP_FAIL ("out of memory");
	have = Gltf_MappingText (name, node, text, MORPH_MAX_TEXT, msg, sizeof(msg));
	if (have < 0)
		MP_FAIL ("%s", msg);
	if (have && !Skel_ParseMapping (text, lines, &nlines, msg, sizeof(msg)))
		MP_FAIL ("%s", msg);
	for (f = 0; f < nf; f++)
	{
		fclip[f] = have ? -1 : first;
		ft[f] = have ? 0 : f * 0.1f;
	}
	for (i = 0; i < nlines; i++)
	{
		const skel_mapline_t	*m = &lines[i];
		int						c;
		float					dur = 0;

		for (c = 0; c < (int)data->animations_count; c++)
		{
			char	cn[32];

			if (data->animations[c].name && data->animations[c].name[0])
				strncpy (cn, data->animations[c].name, sizeof(cn) - 1), cn[sizeof(cn) - 1] = 0;
			else
				_snprintf (cn, sizeof(cn) - 1, "clip%d", c), cn[sizeof(cn) - 1] = 0;
			if (!_stricmp (cn, m->clip))
				break;
		}
		if (c == (int)data->animations_count)
			MP_FAIL ("frame mapping names the clip '%s', which the file does not have", m->clip);
		if (m->first + m->count > nf)
			MP_FAIL ("frame mapping: frames %i to %i, the original has %i", m->first, m->first + m->count - 1, nf);
		{
			cgltf_size	ci;

			for (ci = 0; ci < data->animations[c].channels_count; ci++)
			{
				const cgltf_animation_sampler	*sm = data->animations[c].channels[ci].sampler;

				if (sm && sm->input && sm->input->count > 0)
				{
					float	last = 0;

					cgltf_accessor_read_float (sm->input, sm->input->count - 1, &last, 1);
					if (last > dur)
						dur = last;
				}
			}
		}
		if (m->t0 > dur + 1e-3f || m->t1 > dur + 1e-3f)
			MP_FAIL ("frame mapping: '%s' ends at %.3f s, the clip is %.3f s long", m->clip, m->t0 > m->t1 ? m->t0 : m->t1, dur);
		for (f = m->first; f < m->first + m->count; f++)
		{
			if (fclip[f] >= 0 && have)
				MP_FAIL ("frame mapping: frame %i is in two ranges", f);
			fclip[f] = c;
			ft[f] = m->count > 1 ? m->t0 + (m->t1 - m->t0) * (f - m->first) / (m->count - 1) : m->t0;
		}
	}

	// the default weights (glTF 2.0 3.7.4: node.weights, else mesh.weights, else zeros)
	if (node->weights_count == (cgltf_size)nt)
		for (k = 0; k < nt; k++)
			dflt[k] = node->weights[k];
	else if (mesh->weights_count == (cgltf_size)nt)
		for (k = 0; k < nt; k++)
			dflt[k] = mesh->weights[k];

	agree = nt == nf;
	for (f = 0; f < nf; f++)
	{
		const cgltf_animation_channel	*ch = fclip[f] >= 0 ? Gltf_WeightsChannel (&data->animations[fclip[f]], node) : NULL;
		float							*w = W + (size_t)f * nt;

		if (ch)
		{
			if (!Gltf_SampleWeights (ch->sampler, ft[f], nt, w, msg, sizeof(msg)))
				MP_FAIL ("%s", msg);
		}
		else
			memcpy (w, dflt, (size_t)nt * sizeof(float));
		for (k = 0; k < nt && agree; k++)
			if (fabs (w[k] - (k == f ? 1.0f : 0.0f)) > 1e-4f)
				agree = 0;
	}
	if (!explicit)
	{
		if (agree)
			goto frames;		// the animation steps through the targets one per frame: the two conventions agree
		if (nt == nf)
			MP_FAIL ("the mesh has %i morph targets and the original %i frames, and its weights animation is not one target per frame: set extras.kingpin.morph to \"frames\" (target k is frame k) or \"animation\" (the weights animation is sampled)", nt, nf);
	}
	*wout = W;
	*animated = 1;
	W = NULL;
frames:
	free (text); free (lines); free (fclip); free (ft); free (W); free (dflt);
	return 1;
fail:
	free (text); free (lines); free (fclip); free (ft); free (W); free (dflt);
	return 0;
#undef MP_FAIL
}

// the node's world matrix, normal matrix and winding (glTF 2.0 3.7.4: a negative determinant reverses the winding)
static void Gltf_NodeXform (const cgltf_node *node, gmorph_t *P)
{
	float	*M = P->M, *M3 = P->M3, *N3 = P->N3;
	int		i, j, have_flag, flag_value = 0;
	double	det;

	cgltf_node_transform_world (node, M);
	P->identity = 1;
	for (i = 0; i < 16; i++)
		if (M[i] != ((i % 5) == 0 ? 1.0f : 0.0f))
			P->identity = 0;
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
			M3[i * 3 + j] = M[j * 4 + i];		// M3[row][col], from column-major
	// the normal matrix is the inverse transpose of the linear part: it differs from M3 when the node scale is not uniform.
	// cofactor / determinant; a singular matrix keeps M3 (the geometry has collapsed anyway)
	det = (double)M3[0] * (M3[4] * M3[8] - M3[5] * M3[7]) - (double)M3[1] * (M3[3] * M3[8] - M3[5] * M3[6]) + (double)M3[2] * (M3[3] * M3[7] - M3[4] * M3[6]);
	if (fabs (det) > 1e-20)
	{
		N3[0] = (float)((M3[4] * M3[8] - M3[5] * M3[7]) / det);
		N3[1] = (float)(-(M3[3] * M3[8] - M3[5] * M3[6]) / det);
		N3[2] = (float)((M3[3] * M3[7] - M3[4] * M3[6]) / det);
		N3[3] = (float)(-(M3[1] * M3[8] - M3[2] * M3[7]) / det);
		N3[4] = (float)((M3[0] * M3[8] - M3[2] * M3[6]) / det);
		N3[5] = (float)(-(M3[0] * M3[7] - M3[1] * M3[6]) / det);
		N3[6] = (float)((M3[1] * M3[5] - M3[2] * M3[4]) / det);
		N3[7] = (float)(-(M3[0] * M3[5] - M3[2] * M3[3]) / det);
		N3[8] = (float)((M3[0] * M3[4] - M3[1] * M3[3]) / det);
	}
	else
		memcpy (N3, M3, sizeof(P->N3));
	have_flag = Gltf_KpBool (&node->extras, GK_WINDING, &flag_value) > 0;
	P->flip = !(have_flag && !flag_value);
	if (det < 0)
		P->flip = !P->flip;
	P->detneg = det < 0;
}

static void Gltf_FreePlans (gmorph_t *pl, int n)
{
	int		d;

	if (!pl)
		return;
	for (d = 0; d < n; d++)
		free (pl[d].mw);
	free (pl);
}


// the tangents of a morph replacement, per mesh node over its vertex sets (contiguous in the global numbering). Out: btan, the
// base tangent of every vertex (glTF node space, [nv + extra][4]), the split copies (xsrc: the vertex each copies), per part the vertex of
// every triangle corner (pcorner[part], NULL for a part without triangles), whether some tangent was generated and whether some morph target
// has TANGENT deltas (VEC3, glTF 2.0 3.7.2.2). 1 ok, else 0 (err filled).
static int Gltf_MorphTangents (const char *name, const cgltf_node *const *dnl, int ndn, const gvset_t *vsets, int nvsets, const int *pset, int nv,
	float **btan_out, int **xsrc_out, int ***pcorner_out, int *nextra_out, int *gen_out, int *deltas_out, rm_error_t *err)
{
	float		*btan = (float *)malloc ((size_t)(nv + 1) * 4 * sizeof(float));
	int			*xsrc = NULL, **pcorner, nextra = 0, part0 = 0, d, s, k, nparts = 0;
	char		msg[200];

	for (d = 0; d < ndn; d++)
		nparts += (int)dnl[d]->mesh->primitives_count;
	pcorner = (int **)calloc ((size_t)nparts + 1, sizeof(int *));
	*btan_out = NULL;
	*xsrc_out = NULL;
	*pcorner_out = NULL;
	*nextra_out = *gen_out = *deltas_out = 0;
	if (!btan || !pcorner)
		goto nomem;
	for (d = 0; d < ndn; d++)
	{
		const cgltf_mesh	*mesh = dnl[d]->mesh;
		int					g0 = -1, nd = 0, ntri = 0, t, nx, part;
		float				*pos = NULL, *nrm = NULL, *uv = NULL, *given = NULL, *vt = NULL;
		int					*tris = NULL, *corner = NULL, *src = NULL;
		cgltf_size			ci;

		for (s = 0; s < nvsets; s++)
			if (vsets[s].dn == d)
			{
				if (g0 < 0)
					g0 = vsets[s].base;
				nd += vsets[s].count;
			}
		for (ci = 0; ci < mesh->primitives_count; ci++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;

			ntri += (int)(count / 3);
		}
		pos = (float *)malloc ((size_t)(nd + 1) * 3 * sizeof(float));
		nrm = (float *)malloc ((size_t)(nd + 1) * 3 * sizeof(float));
		uv = (float *)calloc ((size_t)(nd + 1) * 2, sizeof(float));
		given = (float *)calloc ((size_t)(nd + 1) * 4, sizeof(float));
		tris = (int *)malloc (((size_t)ntri * 3 + 1) * sizeof(int));
		corner = (int *)malloc (((size_t)ntri * 3 + 1) * sizeof(int));
		if (!pos || !nrm || !uv || !given || !tris || !corner)
		{
			free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
			goto nomem;
		}
		// the node's vertices, base pose, glTF node space
		for (s = 0; s < nvsets; s++)
		{
			const cgltf_primitive	*p = vsets[s].prim;
			const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
			const cgltf_accessor	*na = cgltf_find_accessor (p, cgltf_attribute_type_normal, 0);
			const cgltf_accessor	*ta = Gltf_PrimUv (p);
			const cgltf_accessor	*tg = cgltf_find_accessor (p, cgltf_attribute_type_tangent, 0);
			int						o = vsets[s].base - g0, v;

			if (vsets[s].dn != d)
				continue;
			if (tg && !Gltf_TangentAttrOk (tg, pa, msg, sizeof(msg)))
				goto bad;
			for (v = 0; v < vsets[s].count; v++)
			{
				cgltf_accessor_read_float (pa, v, pos + (o + v) * 3, 3);
				cgltf_accessor_read_float (na, v, nrm + (o + v) * 3, 3);
				if (ta)
					cgltf_accessor_read_float (ta, v, uv + (o + v) * 2, 2);
				if (tg)
				{
					cgltf_accessor_read_float (tg, v, given + (o + v) * 4, 4);
					if (!Gltf_TangentValueOk (given + (o + v) * 4, vsets[s].base + v, msg, sizeof(msg)))
						goto bad;
				}
			}
			// morph-target TANGENT deltas: VEC3 float, one per vertex
			for (k = 0; k < (int)p->targets_count; k++)
			{
				const cgltf_accessor	*dt = Gltf_TargetAttr (p, k, cgltf_attribute_type_tangent);

				if (!dt)
					continue;
				if (!tg)
				{
					// a target attribute adds to the primitive's own; the Khronos glTF-Validator reports this as an error
					// (MESH_PRIMITIVE_MORPH_TARGET_NO_BASE_ACCESSOR)
					_snprintf (msg, sizeof(msg), "morph target %i has TANGENT deltas but the primitive has no TANGENT (a target attribute adds to the "
						"primitive's own: export the tangents, or leave out the deltas)", k);
					goto bad;
				}
				if (dt->type != cgltf_type_vec3 || dt->component_type != cgltf_component_type_r_32f || dt->normalized || dt->count != pa->count)
				{
					_snprintf (msg, sizeof(msg), "morph target %i: TANGENT is not VEC3 float with one value per vertex (glTF 2.0 3.7.2.2)", k);
					goto bad;
				}
				*deltas_out = 1;
			}
		}
		// the node's triangles (all its primitives)
		t = 0;
		for (ci = 0, part = part0; ci < mesh->primitives_count; ci++, part++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count, q;
			int						o = vsets[pset[part]].base - g0;

			for (q = 0; q + 2 < count; q += 3, t++)
				for (k = 0; k < 3; k++)
				{
					cgltf_size	ix = p->indices ? cgltf_accessor_read_index (p->indices, q + k) : q + k;

					tris[t * 3 + k] = o + (int)(ix < (cgltf_size)vsets[pset[part]].count ? ix : 0);		// (an index outside is rejected by the loader later)
				}
		}
		for (k = 0; k < nd; k++)
			if (given[k * 4 + 3] == 0)
				*gen_out = 1;
		nx = Gltf_NodeTangents (pos, nrm, uv, given, nd, tris, ntri, &vt, &src, corner, msg, sizeof(msg));
		if (nx < 0)
			goto bad;
		if (nx)
		{
			float	*b2 = (float *)realloc (btan, (size_t)(nv + nextra + nx + 1) * 4 * sizeof(float));
			int		*x2 = (int *)realloc (xsrc, (size_t)(nextra + nx + 1) * sizeof(int));

			if (b2)
				btan = b2;
			if (x2)
				xsrc = x2;
			if (!b2 || !x2)
			{
				free (vt); free (src);
				free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
				goto nomem;
			}
			btan = b2;
			xsrc = x2;
		}
		memcpy (btan + (size_t)g0 * 4, vt, (size_t)nd * 4 * sizeof(float));
		for (k = 0; k < nx; k++)
		{
			memcpy (btan + (size_t)(nv + nextra + k) * 4, vt + (size_t)(nd + k) * 4, 4 * sizeof(float));
			xsrc[nextra + k] = g0 + src[nd + k];
		}
		// corners: node-local -> global (a copy is numbered after every vertex of the model)
		t = 0;
		for (ci = 0, part = part0; ci < mesh->primitives_count; ci++, part++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count, q;

			pcorner[part] = (int *)malloc (((size_t)count + 1) * sizeof(int));
			if (!pcorner[part])
			{
				free (vt); free (src);
				free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
				goto nomem;
			}
			for (q = 0; q + 2 < count; q += 3, t++)
				for (k = 0; k < 3; k++)
				{
					int		c = corner[t * 3 + k];

					pcorner[part][q + k] = c < nd ? g0 + c : nv + nextra + (c - nd);
				}
		}
		nextra += nx;
		part0 += (int)mesh->primitives_count;
		free (vt); free (src);
		free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
		continue;
bad:
		free (pos); free (nrm); free (uv); free (given); free (tris); free (corner);
		Gltf_Fail (err, name, "node '%s': %s", dnl[d]->name ? dnl[d]->name : "(unnamed)", msg);
		goto fail;
	}
	*btan_out = btan;
	*xsrc_out = xsrc;
	*pcorner_out = pcorner;
	*nextra_out = nextra;
	return 1;

nomem:
	Gltf_Fail (err, name, "out of memory (tangents)");
fail:
	free (btan);
	free (xsrc);
	if (pcorner)
		for (k = 0; k < nparts; k++)
			free (pcorner[k]);
	free (pcorner);
	return 0;
}

static void Gltf_FreeCorners (int **pc, int nparts)
{
	int		k;

	if (!pc)
		return;
	for (k = 0; k < nparts; k++)
		free (pc[k]);
	free (pc);
}


// the tangent of every vertex in every tangent frame (Quake model space, unit xyz, w): the base tangent plus the frame's
// TANGENT deltas (weighted as the position deltas are), through the node transform. deltas 0: the base pose only (tframes 1); a one-frame
// model whose target has tangent deltas has one set with them.
static int Gltf_MorphTangentFrames (rmodel_t *rm, const gvset_t *vsets, int nvsets, const gmorph_t *pl, const float *btan, const int *xsrc,
	int nv0, int nextra, int tframes, int deltas)
{
	int		s, f, v, k, e, nv = rm->num_poseverts;

	for (s = 0; s < nvsets; s++)
	{
		const cgltf_primitive	*p = vsets[s].prim;
		const gmorph_t			*P = &pl[vsets[s].dn];
		int						base = vsets[s].base, cnt = vsets[s].count, nt = P->nt;
		float					**dt = (float **)calloc ((size_t)nt + 1, sizeof(float *));
		float					t[4];

		if (!dt)
			return 0;
		for (k = 0; k < nt && deltas; k++)
		{
			const cgltf_accessor	*a = Gltf_TargetAttr (p, k, cgltf_attribute_type_tangent);

			dt[k] = a ? Gltf_Unpack (a, 3) : NULL;
		}
		for (f = 0; f < tframes; f++)
		{
			const float	*w = P->manim ? P->mw + (size_t)f * nt : NULL;

			for (v = 0; v < cnt + nextra; v++)
			{
				int		src, dst;

				if (v < cnt)
				{
					src = v;
					dst = base + v;
				}
				else
				{
					e = v - cnt;
					if (xsrc[e] < base || xsrc[e] >= base + cnt)
						continue;
					src = xsrc[e] - base;
					dst = nv0 + e;
				}
				memcpy (t, btan + (size_t)dst * 4, 4 * sizeof(float));
				if (deltas)
				{
					if (w)
					{
						for (k = 0; k < nt; k++)
							if (w[k] != 0 && dt[k])
							{
								t[0] += w[k] * dt[k][src * 3];
								t[1] += w[k] * dt[k][src * 3 + 1];
								t[2] += w[k] * dt[k][src * 3 + 2];
							}
					}
					else if (f < nt && dt[f])
					{
						t[0] += dt[f][src * 3];
						t[1] += dt[f][src * 3 + 1];
						t[2] += dt[f][src * 3 + 2];
					}
				}
				Gltf_TangentToQuake (t, P->identity ? NULL : P->M3, P->detneg, rm->ftan + ((size_t)f * nv + dst) * 4);
			}
		}
		for (k = 0; k < nt; k++)
			free (dt[k]);
		free (dt);
	}
	return 1;
}
rmodel_t *RM_LoadGltf (rm_arena_t *arena, const char *name, const rmodel_t *orig, const byte *glb, int len, int verbose, rm_error_t *err)
{
	cgltf_options	opt;
	cgltf_data		*data = NULL;
	cgltf_result	res;
	const cgltf_node	*node = NULL;
	const cgltf_node	**dnl = NULL;		// the mesh nodes drawn
	int				ndn = 0, d, nparts = 0, part;
	gmorph_t		*pl = NULL;			// per drawn node: morph plan and transform
	const cgltf_mesh	*mesh;
	rmodel_t		*rm = NULL;
	gvset_t			*vsets = NULL;
	int				nvsets = 0, nv = 0, nframes, ntargets = 0, i, j, k, f;
	int				flip, any_frames = 0;
	cgltf_size		ci;
	float			*tpos = NULL, *tnrm = NULL, *bpos = NULL, *bnrm = NULL, *buv = NULL, *dpos = NULL, *dnrm = NULL;
	unsigned int	*indexes = NULL;
	rm_mesh_t		*meshes = NULL;
	int				ntri = 0, nidx = 0, nmesh = 0, maxobj = -1;
	size_t			bytes;
	float			*prev_n = NULL;
	byte			*prev_i = NULL;
	int				*pset = NULL;
	int				bad_value = 0, smooth = 0;
	int				manim = 0;
	float			**tdp = NULL, **tdn = NULL;	// "animation": every target's deltas of the vertex set
	int				badn = 0, zuv = 0;
	char			badmsg[96] = "";
	int				need_tan = 0, nv0 = 0, nextra = 0, tan_deltas = 0, tan_gen = 0, tan_nd = 0, nparts_all = 0;	// tangents
	float			*btan = NULL;
	int				*xsrc = NULL, **pcorner = NULL;

	memset (err, 0, sizeof(*err));
	{
		static char	label[MAX_QPATH + 8];

		if (!RM_GltfName (name, label, sizeof(label)))
			Com_sprintf (label, sizeof(label), "%s", name);
		gl_label = label;
		gl_report = !arena->sizing;			// the console lines are given by the real pass only
		gl_depr_seen = 0;
	}
	if (!orig)
		return Gltf_Fail (err, name, "no original model");
	if (len < 20 || len > GLTF_MAX_FILE)
		return Gltf_Fail (err, name, "file size %i not acceptable", len);

	memset (&opt, 0, sizeof(opt));
	opt.type = (!memcmp (glb, "glTF", 4)) ? cgltf_file_type_glb : cgltf_file_type_gltf;		// a .gltf is JSON
	opt.file.read = Gltf_FsRead;
	opt.file.release = Gltf_FsRelease;
	gl_io_msg[0] = 0;
	{
		static char	gpath[MAX_QPATH + 8];

		// the file's own game path: external files are resolved against its folder
		if (!RM_GltfName (name, gpath, sizeof(gpath)))
			Com_sprintf (gpath, sizeof(gpath), "%s", name);
		else if (opt.type == cgltf_file_type_gltf)
			strcpy (gpath + strlen (gpath) - 4, ".gltf");
		gl_gpath = gpath;
		if (opt.type == cgltf_file_type_gltf)
			gl_label = gpath;
	}
	res = cgltf_parse (&opt, glb, (cgltf_size)len, &data);
	if (res != cgltf_result_success)
		return Gltf_Fail (err, name, "glTF parse: %s", Gltf_ResultName (res));
	res = cgltf_load_buffers (&opt, data, gl_gpath);		// the GLB's BIN chunk, base64 data: URIs, files beside the model
	if (res != cgltf_result_success)
	{
		if (gl_io_msg[0])
			Gltf_Fail (err, name, "glTF buffers: %s", gl_io_msg);
		else
			Gltf_Fail (err, name, "glTF buffers: %s", Gltf_ResultName (res));
		goto fail;
	}
	res = cgltf_validate (data);
	if (res != cgltf_result_success)
	{
		Gltf_Fail (err, name, "glTF validation: %s", Gltf_ResultName (res));
		goto fail;
	}

	// unsupported required features
	for (ci = 0; ci < data->extensions_required_count; ci++)
		if (!data->extensions_required[ci] || !Gltf_ExtensionSupported (data->extensions_required[ci]))
		{
			Gltf_Fail (err, name, "required extension %s is not supported", data->extensions_required[ci] ? data->extensions_required[ci] : "?");
			goto fail;
		}
	for (ci = 0; ci < data->buffer_views_count; ci++)
		if (data->buffer_views[ci].has_meshopt_compression)
		{
			Gltf_Fail (err, name, "meshopt compression is not supported");
			goto fail;
		}
	{
		char	msg[96];

		if (!Gltf_AccessorsFit (data, msg, sizeof(msg)))
		{
			Gltf_Fail (err, name, "%s", msg);
			goto fail;
		}
	}

	// the mesh nodes
	ndn = Gltf_DrawNodes (name, data, &dnl, err);
	if (!ndn)
		goto fail;
	gl_dn = dnl;
	gl_ndn = ndn;
	node = dnl[0];
	if (!Gltf_Preflight (name, orig, data, dnl, ndn, err))
		goto fail;
	for (d = 0; d < ndn; d++)
		if (dnl[d]->skin)
			break;
	if (d < ndn)
	{
		// skeletal replacement
		rm = Gltf_LoadSkinned (arena, name, orig, data, dnl, ndn, glb, len, verbose, err);
		if (!rm)
			goto fail;
		free (dnl);
		gl_dn = NULL;
		gl_ndn = 0;
		cgltf_free (data);
		return rm;
	}

	// per node: the morph plan and the node transform
	pl = (gmorph_t *)calloc ((unsigned)ndn, sizeof(gmorph_t));		// ndn > 0 here
	if (!pl)
	{
		Gltf_Fail (err, name, "out of memory");
		goto fail;
	}
	nframes = orig->num_frames;
	for (d = 0; d < ndn; d++)
	{
		mesh = dnl[d]->mesh;
		if (mesh->primitives_count == 0)
		{
			Gltf_Fail (err, name, "node '%s': mesh without primitives", dnl[d]->name ? dnl[d]->name : "(unnamed)");
			goto fail;
		}
		pl[d].nt = (int)mesh->primitives[0].targets_count;
		if (!Gltf_MorphPlan (name, data, dnl[d], nframes, pl[d].nt, &pl[d].mw, &pl[d].manim, err))
			goto fail;
		if (!pl[d].manim && pl[d].nt > 0 && pl[d].nt != nframes)
		{
			Gltf_Fail (err, name, "node '%s' has %i morph targets (one per frame), the original %i frames: give one target per frame, or a weights animation",
				dnl[d]->name ? dnl[d]->name : "(unnamed)", pl[d].nt, nframes);
			goto fail;
		}
		if (pl[d].manim || pl[d].nt > 0)
			any_frames = 1;
		if (pl[d].manim)
			manim = 1;
		if (pl[d].nt > ntargets)
			ntargets = pl[d].nt;
		Gltf_NodeXform (dnl[d], &pl[d]);
		nparts += (int)mesh->primitives_count;
	}
	if (!any_frames && nframes != 1)
	{
		Gltf_Fail (err, name, "the replacement has 1 frame (no morph targets, no weights animation), the original %i", nframes);
		goto fail;
	}
	if (nframes > RM_MAX_FRAMES)
	{
		Gltf_Fail (err, name, "too many frames (%i)", nframes);
		goto fail;
	}
	mesh = dnl[0]->mesh;

	// primitives: checks, vertex sets (primitives that share their attribute accessors share the vertices)
	vsets = (gvset_t *)calloc (nparts, sizeof(gvset_t));
	pset = (int *)calloc (nparts, sizeof(int));
	{
		if (!vsets || !pset)
		{
			Gltf_Fail (err, name, "out of memory");
			goto fail;
		}
		part = 0;
		for (d = 0; d < ndn; d++)
		for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++, part++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
			const cgltf_accessor	*na = cgltf_find_accessor (p, cgltf_attribute_type_normal, 0);
			const cgltf_accessor	*ta = Gltf_PrimUv (p);
			int						s;

			if (p->type != cgltf_primitive_type_triangles)
			{
				Gltf_Fail (err, name, "primitive %i is not a triangle list", (int)ci);
				goto fail;
			}
			if (p->has_draco_mesh_compression)
			{
				Gltf_Fail (err, name, "Draco compression is not supported");
				goto fail;
			}
			if (cgltf_find_accessor (p, cgltf_attribute_type_joints, 0) || cgltf_find_accessor (p, cgltf_attribute_type_weights, 0))
			{
				Gltf_Fail (err, name, "the primitive has JOINTS_0 / WEIGHTS_0 but its mesh node has no skin: a skeletal replacement needs the node to use a skin (in Blender, parent the mesh to the armature with an Armature modifier); a morph replacement must not have joint weights");
				goto fail;
			}
			if (!pa || pa->type != cgltf_type_vec3)
			{
				Gltf_Fail (err, name, "primitive %i has no POSITION (vec3)", (int)ci);
				goto fail;
			}
			if (!na || na->type != cgltf_type_vec3)
			{
				Gltf_Fail (err, name, "primitive %i has no NORMAL (vec3)", (int)ci);
				goto fail;
			}
			if (ta && ta->type != cgltf_type_vec2)
			{
				Gltf_Fail (err, name, "primitive %i: its TEXCOORD set is not a vec2", (int)ci);
				goto fail;
			}
			if (p->targets_count != mesh->primitives[0].targets_count)
			{
				Gltf_Fail (err, name, "primitives disagree on the number of morph targets");
				goto fail;
			}
			for (k = 0; k < (int)p->targets_count; k++)
			{
				const cgltf_accessor	*tp = Gltf_TargetAttr (p, k, cgltf_attribute_type_position);
				const cgltf_accessor	*tn = Gltf_TargetAttr (p, k, cgltf_attribute_type_normal);

				if ((tp && tp->type != cgltf_type_vec3) || (tn && tn->type != cgltf_type_vec3))
				{
						Gltf_Fail (err, name, "morph target %i: POSITION / NORMAL are not vec3", k);
					goto fail;
				}
			}
			// same vertex set as an earlier primitive of the same node?
			for (s = 0; s < nvsets; s++)
			{
				const cgltf_primitive	*q = vsets[s].prim;
				int						same = vsets[s].dn == d && cgltf_find_accessor (q, cgltf_attribute_type_position, 0) == pa
											&& cgltf_find_accessor (q, cgltf_attribute_type_normal, 0) == na
											&& Gltf_PrimUv (q) == ta;

				for (k = 0; same && k < (int)p->targets_count; k++)
					same = Gltf_TargetAttr (q, k, cgltf_attribute_type_position) == Gltf_TargetAttr (p, k, cgltf_attribute_type_position)
						&& Gltf_TargetAttr (q, k, cgltf_attribute_type_normal) == Gltf_TargetAttr (p, k, cgltf_attribute_type_normal);
				if (same)
					break;
			}
			if (s == nvsets)
			{
				vsets[s].prim = p;
				vsets[s].dn = d;
				vsets[s].base = nv;
				vsets[s].count = (int)pa->count;
				if ((int64_t)nv + (int64_t)pa->count > (rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS))
				{
					Gltf_Fail (err, name, "too many vertices (limit %i)", rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS);
					goto fail;
				}
				nv += (int)pa->count;
				nvsets++;
			}
			pset[part] = s;
		}
		mesh = dnl[0]->mesh;			// (frame names come from the first node's mesh)

		// tangents for a model whose materials have a normal map; split copies of vertices are numbered after the others
		nparts_all = nparts;
		need_tan = Gltf_NeedTangents (dnl, ndn);
		nv0 = nv;
		if (need_tan)
		{
			int	max_pv = rm_ext_limits ? RM_MAX_POSEVERTS_EXT : RM_MAX_POSEVERTS;
			int	max_rv = rm_ext_limits ? RM_MAX_RENDERVERTS_EXT : 65535;
			int	lim = max_pv < max_rv ? max_pv : max_rv;

			if (!Gltf_MorphTangents (name, dnl, ndn, vsets, nvsets, pset, nv, &btan, &xsrc, &pcorner, &nextra, &tan_gen, &tan_deltas, err))
				goto fail;
			if (nv + nextra > lim)
			{
				Gltf_Fail (err, name, "%i render vertices after the tangent split (%i added where the tangents of one vertex differ): the limit is %i",
					nv + nextra, nextra, lim);
				goto fail;
			}
			nv += nextra;
			for (i = 0; i < nvsets && !tan_deltas; i++)
				for (k = 0; k < (int)vsets[i].prim->targets_count; k++)
					if (Gltf_TargetAttr (vsets[i].prim, k, cgltf_attribute_type_normal))
						tan_nd = 1;
		}
		bytes = (size_t)nframes * (size_t)nv * (sizeof(float) * 3 + sizeof(dtrivertx_t));
		if (bytes > GLTF_MAX_BYTES)
		{
			Gltf_Fail (err, name, "model too large (%i frames x %i vertices)", nframes, nv);
			goto fail;
		}

		// ---- the model ----
		rm = (rmodel_t *)RM_Alloc (arena, sizeof(rmodel_t));
		Gltf_CopyOriginal (arena, rm, orig);
		rm->gltf = 1;
		rm->num_gltf_frames = nframes;
		rm->num_frames = nframes;
		rm->num_poseverts = nv;

		rm->num_verts = nv;
		rm->verts = (rm_vert_t *)RM_AllocArray (arena, nv, sizeof(rm_vert_t));
		rm->frames = (rm_frame_t *)RM_AllocArray (arena, nframes, sizeof(rm_frame_t));
		rm->vframes = (dtrivertx_t *)RM_AllocArray (arena, (size_t)nframes * nv, sizeof(dtrivertx_t));
		rm->fpos = (float *)RM_AllocArray (arena, (size_t)nframes * nv * 3, sizeof(float));
		rm->fnorm = (float *)RM_AllocArray (arena, (size_t)nframes * nv * 3, sizeof(float));
		if (need_tan)
		{
			rm->tan_frames = tan_deltas ? nframes : 1;
			rm->ftan = (float *)RM_AllocArray (arena, (size_t)rm->tan_frames * nv * 4, sizeof(float));
			rm->tan_generated = tan_gen;
			rm->tan_split = nextra;
			rm->tan_nodelta = tan_nd;
		}

		for (f = 0; f < nframes; f++)
		{
			rm_frame_t	*fr = &rm->frames[f];

			fr->scale[0] = fr->scale[1] = fr->scale[2] = 1;
			fr->translate[0] = fr->translate[1] = fr->translate[2] = 0;
			fr->mins[0] = fr->mins[1] = fr->mins[2] = 3.4e38f;
			fr->maxs[0] = fr->maxs[1] = fr->maxs[2] = -3.4e38f;
			if (mesh->target_names && (cgltf_size)f < mesh->target_names_count && mesh->target_names[f])
			{
				strncpy (fr->name, mesh->target_names[f], sizeof(fr->name) - 1);
				fr->name[sizeof(fr->name) - 1] = 0;
			}
		}

		// vertex sets: static attributes, then every frame
		if (!arena->sizing)
		{
			prev_n = NULL;
			prev_i = NULL;
		}
		for (i = 0; i < nvsets; i++)
		{
			const cgltf_primitive	*p = vsets[i].prim;
			const cgltf_accessor	*pa = cgltf_find_accessor (p, cgltf_attribute_type_position, 0);
			const cgltf_accessor	*na = cgltf_find_accessor (p, cgltf_attribute_type_normal, 0);
			const cgltf_accessor	*ta = Gltf_PrimUv (p);
			int						base = vsets[i].base, cnt = vsets[i].count, v;
			const gmorph_t			*P = &pl[vsets[i].dn];		// the node's plan and transform
			const int				identity = P->identity, vnt = P->nt, vanim = P->manim;
			const float				*M = P->M, *M3 = P->M3, *N3 = P->N3, *mw = P->mw;

			bpos = Gltf_Unpack (pa, 3);
			bnrm = Gltf_Unpack (na, 3);
			buv = ta ? Gltf_Unpack (ta, 2) : NULL;
			tpos = (float *)malloc ((size_t)cnt * 3 * sizeof(float));
			tnrm = (float *)malloc ((size_t)cnt * 3 * sizeof(float));
			if (!bpos || !bnrm || (ta && !buv) || !tpos || !tnrm)
			{
				Gltf_Fail (err, name, "out of memory or unreadable vertex data");
					goto fail;
			}
			if (!arena->sizing)
			{
				prev_n = (float *)calloc ((size_t)cnt * 3, sizeof(float));
				prev_i = (byte *)calloc ((size_t)cnt, 1);
			}
			for (v = 0; v < cnt; v++)
				Gltf_NoteNormal (bnrm + v * 3, base + v, &badn, badmsg, sizeof(badmsg));

			for (v = 0; v < cnt; v++)
			{
				rm_vert_t	*rv = &rm->verts[base + v];

				if (buv)
				{
					rv->st[0] = buv[v * 2];
					rv->st[1] = buv[v * 2 + 1];
					if (!(fabs (rv->st[0]) < GLTF_MAX_COORD && fabs (rv->st[1]) < GLTF_MAX_COORD))
						rv->st[0] = rv->st[1] = 0;		// not finite
				}
				rv->posevert = (unsigned int)(base + v);
				rv->shadow_z = (byte)((base + v) % 10);
			}

			if (vanim)
			{
				// every target's deltas, summed with the frame's weights below
				tdp = (float **)calloc ((size_t)vnt, sizeof(float *));
				tdn = (float **)calloc ((size_t)vnt, sizeof(float *));
				if (!tdp || !tdn)
				{
					Gltf_Fail (err, name, "out of memory");
					goto fail;
				}
				for (k = 0; k < vnt; k++)
				{
					const cgltf_accessor	*ta2 = Gltf_TargetAttr (p, k, cgltf_attribute_type_position), *tn2 = Gltf_TargetAttr (p, k, cgltf_attribute_type_normal);

					tdp[k] = ta2 ? Gltf_Unpack (ta2, 3) : NULL;
					tdn[k] = tn2 ? Gltf_Unpack (tn2, 3) : NULL;
					if ((ta2 && !tdp[k]) || (tn2 && !tdn[k]))
					{
						Gltf_Fail (err, name, "out of memory or unreadable morph target");
						goto fail;
					}
				}
			}
			for (f = 0; f < nframes; f++)
			{
				rm_frame_t	*fr = &rm->frames[f];

				if (vanim)
				{
					// glTF 2.0 3.7.2.2: base + sum of weight x delta
					const float	*w = mw + (size_t)f * vnt;

					for (v = 0; v < cnt * 3; v++)
					{
						float	sp = bpos[v], sn = bnrm[v];

						for (k = 0; k < vnt; k++)
							if (w[k] != 0)
							{
								if (tdp[k])
									sp += w[k] * tdp[k][v];
								if (tdn[k])
									sn += w[k] * tdn[k][v];
							}
						tpos[v] = sp;
						tnrm[v] = sn;
					}
				}
				else
				{
					dpos = vnt > 0 && Gltf_TargetAttr (p, f, cgltf_attribute_type_position) ? Gltf_Unpack (Gltf_TargetAttr (p, f, cgltf_attribute_type_position), 3) : NULL;
					dnrm = vnt > 0 && Gltf_TargetAttr (p, f, cgltf_attribute_type_normal) ? Gltf_Unpack (Gltf_TargetAttr (p, f, cgltf_attribute_type_normal), 3) : NULL;
					for (v = 0; v < cnt * 3; v++)
					{
						tpos[v] = bpos[v] + (dpos ? dpos[v] : 0.0f);
						tnrm[v] = bnrm[v] + (dnrm ? dnrm[v] : 0.0f);
					}
					free (dpos);
					free (dnrm);
					dpos = dnrm = NULL;
				}

				for (v = 0; v < cnt; v++)
				{
					float	g[3], q[3], n[3];
					float	*out = rm->fpos + ((size_t)f * nv + base + v) * 3;

					if (identity)
					{
						g[0] = tpos[v * 3]; g[1] = tpos[v * 3 + 1]; g[2] = tpos[v * 3 + 2];
					}
					else
					{
						for (j = 0; j < 3; j++)
							g[j] = M3[j * 3] * tpos[v * 3] + M3[j * 3 + 1] * tpos[v * 3 + 1] + M3[j * 3 + 2] * tpos[v * 3 + 2] + M[12 + j];
					}
					Gltf_ToQuake (g, q);
					if (!(fabs (q[0]) < GLTF_MAX_COORD && fabs (q[1]) < GLTF_MAX_COORD && fabs (q[2]) < GLTF_MAX_COORD))
					{
						bad_value = 1;		// NaN, infinity or absurdly large: the file is rejected after the frame loop
						q[0] = q[1] = q[2] = 0;
					}
					out[0] = q[0]; out[1] = q[1]; out[2] = q[2];
					for (j = 0; j < 3; j++)
					{
						if (q[j] < fr->mins[j]) fr->mins[j] = q[j];
						if (q[j] > fr->maxs[j]) fr->maxs[j] = q[j];
					}

					if (!arena->sizing)
					{
						const float	*gn = tnrm + v * 3;

						float	*fnp = rm->fnorm + ((size_t)f * nv + base + v) * 3;

						if (f > 0 && !memcmp (gn, prev_n + v * 3, 3 * sizeof(float)))
						{
							rm->vframes[(size_t)f * nv + base + v].lightnormalindex = prev_i[v];
							memcpy (fnp, fnp - (size_t)nv * 3, 3 * sizeof(float));
						}
						else
						{
							if (identity)
							{
								g[0] = gn[0]; g[1] = gn[1]; g[2] = gn[2];
							}
							else
							{
								for (j = 0; j < 3; j++)
									g[j] = N3[j * 3] * gn[0] + N3[j * 3 + 1] * gn[1] + N3[j * 3 + 2] * gn[2];
							}
							Gltf_ToQuake (g, n);
							prev_i[v] = (byte)Gltf_NormalIndex (n);
							memcpy (prev_n + v * 3, gn, 3 * sizeof(float));
							{
								// the real normal, unit length (a zero or non-finite one becomes +z); a normal that is not
								// (nearly) a table normal makes the model's BASE lighting smooth
								float	len = (float)sqrt ((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);
								float	dev;

								if (len > 1e-6f && len < 1e6f)
								{
									fnp[0] = n[0] / len; fnp[1] = n[1] / len; fnp[2] = n[2] / len;
								}
								else
								{
									fnp[0] = 0; fnp[1] = 0; fnp[2] = 1;
								}
								dev = 1.0f - (fnp[0] * r_avertexnormals[prev_i[v]][0] + fnp[1] * r_avertexnormals[prev_i[v]][1] + fnp[2] * r_avertexnormals[prev_i[v]][2]);
								if (dev > 2e-4f)
									smooth = 1;
							}
							rm->vframes[(size_t)f * nv + base + v].lightnormalindex = prev_i[v];
						}
					}
				}
			}
			free (bpos); free (bnrm); free (buv); free (tpos); free (tnrm); free (prev_n); free (prev_i);
			bpos = bnrm = buv = tpos = tnrm = NULL;
			prev_n = NULL;
			prev_i = NULL;
			Gltf_FreeDeltas (&tdp, &tdn, vnt);
		}

		if (nextra)
		{
			// the split copies take every frame of the vertex they copy
			int		e;

			for (e = 0; e < nextra; e++)
			{
				int		dst = nv0 + e, src = xsrc[e];

				rm->verts[dst] = rm->verts[src];
				rm->verts[dst].posevert = (unsigned int)dst;
				rm->verts[dst].shadow_z = (byte)(dst % 10);
				for (f = 0; f < nframes; f++)
				{
					memcpy (rm->fpos + ((size_t)f * nv + dst) * 3, rm->fpos + ((size_t)f * nv + src) * 3, 3 * sizeof(float));
					memcpy (rm->fnorm + ((size_t)f * nv + dst) * 3, rm->fnorm + ((size_t)f * nv + src) * 3, 3 * sizeof(float));
					rm->vframes[(size_t)f * nv + dst] = rm->vframes[(size_t)f * nv + src];
				}
			}
		}
		if (need_tan && !arena->sizing && !Gltf_MorphTangentFrames (rm, vsets, nvsets, pl, btan, xsrc, nv0, nextra, rm->tan_frames, tan_deltas))
		{
			Gltf_Fail (err, name, "out of memory (tangent frames)");
			goto fail;
		}
		Gltf_FitShadowZ (rm, orig, nv, arena->sizing);

		if (bad_value)
		{
			Gltf_Fail (err, name, "a vertex position is not finite or out of range");
			goto fail;
		}

		// triangles, per primitive in file order; consecutive primitives with the same sub-object form one mesh
		{
			size_t	total_idx = 0;

			for (d = 0; d < ndn; d++)
				for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++)
					total_idx += mesh->primitives[ci].indices ? mesh->primitives[ci].indices->count
						: cgltf_find_accessor (&mesh->primitives[ci], cgltf_attribute_type_position, 0)->count;
			indexes = (unsigned int *)malloc ((total_idx + 3) * sizeof(unsigned int));
			meshes = (rm_mesh_t *)calloc (nparts + 1, sizeof(rm_mesh_t));
			if (!indexes || !meshes)
			{
				Gltf_Fail (err, name, "out of memory");
				goto fail;
			}
		}
		part = 0;
		for (d = 0; d < ndn; d++)
		for (mesh = dnl[d]->mesh, ci = 0; ci < mesh->primitives_count; ci++, part++)
		{
			const cgltf_primitive	*p = &mesh->primitives[ci];
			cgltf_size				count = p->indices ? p->indices->count : cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;
			cgltf_size				t, vcount = cgltf_find_accessor (p, cgltf_attribute_type_position, 0)->count;
			int						obj = 0, base = vsets[pset[part]].base;

			flip = pl[d].flip;
			Gltf_PrimSubobject (data, p, &obj);
			if (obj > maxobj)
				maxobj = obj;
			if (count % 3)
				count -= count % 3;
			if (!count)
				continue;
			if (nmesh == 0 || meshes[nmesh - 1].object != obj || meshes[nmesh - 1].material != Gltf_PrimMaterial (data, p))
			{
				meshes[nmesh].object = obj;
				meshes[nmesh].first_index = nidx;
				meshes[nmesh].num_indexes = 0;
				meshes[nmesh].material = Gltf_PrimMaterial (data, p);
				nmesh++;
			}
			for (t = 0; t < count; t += 3)
			{
				cgltf_size	ix[3];

				for (k = 0; k < 3; k++)
				{
					ix[k] = p->indices ? cgltf_accessor_read_index (p->indices, t + k) : t + k;
					if (ix[k] >= vcount)
					{
								Gltf_Fail (err, name, "index %u outside the vertex array", (unsigned)ix[k]);
						goto fail;
					}
				}
				zuv += Gltf_ZeroUvTri (p, ix);
				if (pcorner && pcorner[part])
				{
					// the corner's vertex after the tangent split
					indexes[nidx++] = (unsigned int)pcorner[part][t];
					indexes[nidx++] = (unsigned int)pcorner[part][t + (flip ? 2 : 1)];
					indexes[nidx++] = (unsigned int)pcorner[part][t + (flip ? 1 : 2)];
				}
				else
				{
					indexes[nidx++] = (unsigned int)(base + ix[0]);
					indexes[nidx++] = (unsigned int)(base + ix[flip ? 2 : 1]);
					indexes[nidx++] = (unsigned int)(base + ix[flip ? 1 : 2]);
				}
				meshes[nmesh - 1].num_indexes += 3;
				ntri++;
			}
		}
	}
	if (ntri == 0)
	{
		Gltf_Fail (err, name, "no triangles");
		goto fail;
	}
	rm->num_tris = ntri;
	rm->maxobj = maxobj;
	rm->num_indexes = nidx;
	rm->indexes = (unsigned int *)RM_AllocArray (arena, nidx, sizeof(unsigned int));
	memcpy (rm->indexes, indexes, (size_t)nidx * sizeof(unsigned int));
	rm->num_meshes = nmesh;
	rm->meshes = (rm_mesh_t *)RM_AllocArray (arena, nmesh, sizeof(rm_mesh_t));
	memcpy (rm->meshes, meshes, (size_t)nmesh * sizeof(rm_mesh_t));
	rm->report.groups = nparts;
	rm->report.maxobj = maxobj;
	rm->smooth = smooth;
	rm->bad_normals = badn;
	strcpy (rm->bad_normal_msg, badmsg);
	rm->zero_uv_tris = zuv;
	Gltf_Materials (arena, rm, data, glb, len);

	Gltf_AttachEmitters (arena, rm, orig, data, node, name, verbose && !arena->sizing);

	if (verbose && !arena->sizing)
		R_Printf (PRINT_DEVELOPER, "%s: glTF replacement: %i mesh node(s), %i vertices, %i triangles, %i frames (%s), %i meshes, winding %s, %i emitters\n",
			name, ndn, nv, ntri, nframes, manim ? "weights animation" : "one morph target per frame", nmesh, pl[0].flip ? "flipped" : "kept", rm->num_emitters);

	free (indexes);
	free (meshes);
	free (vsets);
	free (pset);
	free (btan);
	free (xsrc);
	Gltf_FreeCorners (pcorner, nparts_all);
	Gltf_FreePlans (pl, ndn);
	free (dnl);
	gl_dn = NULL;
	gl_ndn = 0;
	cgltf_free (data);
	return rm;

fail:
	free (bpos); free (bnrm); free (buv); free (tpos); free (tnrm); free (dpos); free (dnrm); free (prev_n); free (prev_i);
	free (btan);
	free (xsrc);
	Gltf_FreeCorners (pcorner, nparts_all);
	Gltf_FreeDeltas (&tdp, &tdn, ntargets);
	Gltf_FreePlans (pl, ndn);
	free (dnl);
	gl_dn = NULL;
	gl_ndn = 0;
	free (indexes);
	free (meshes);
	free (vsets);
	free (pset);
	cgltf_free (data);
	return NULL;
}

//=============================================================================
// how the glTF colours of a replacement are drawn, said once at load (after the properties are resolved)

void RM_GltfColourCheck (const rmodel_t *rm, const char *name)
{
	char	label[MAX_QPATH + 8];
	int		m, k, said_note = 0;

	if (!rm->gltf || rm->num_materials <= 0 || !rm->mats)
		return;
	if (!RM_GltfName (name, label, sizeof(label)))
		Com_sprintf (label, sizeof(label), "%s", name);
	for (m = 0; m < rm->num_materials; m++)
	{
		const rm_material_t		*mat = &rm->materials[m];
		const rm_matprops_t		*mp = &rm->mats[m + 1];
		int						used = 0, white, own;

		if (mp->shading == RMP_SHADING_PBR)
			continue;			// a pbr material's colours (RM_PbrCheck says how they are drawn)
		for (k = 0; k < rm->num_meshes; k++)
			if (rm->meshes[k].material == m + 1)
				used = 1;
		if (!used)
			continue;
		white = mat->base[0] == 1 && mat->base[1] == 1 && mat->base[2] == 1 && mat->base[3] == 1;
		// the material's own base colour is drawn with skin = embedded, or by default when the original names no skin
		own = mp->skin == RMP_SKIN_EMBEDDED || (mp->skin == RMP_SKIN_ENGINE && rm->num_skinnames == 0);
		if (!white && !own)
			RM_Diag (RMD_WARN, label, 0, "material '%s': baseColorFactor (%.3g, %.3g, %.3g, %.3g) is not drawn: %s (write 'skin = embedded' in the model's .props to draw the glTF base colour)",
				mat->name[0] ? mat->name : "(unnamed)", mat->base[0], mat->base[1], mat->base[2], mat->base[3],
				mp->skin == RMP_SKIN_PATH ? "its skin = PATH image replaces the glTF base colour" : "the original's skin is drawn (skin = engine)");
		if (own && (mat->image_ofs >= 0 || !white) && !said_note)
		{
			said_note = 1;
			RM_Diag (RMD_NOTE, label, 0, "material '%s': its glTF base colour is drawn in the 1999 colour path (sRGB values as display values, brightened like a skin by gamma and intensity, 1999 lighting): see the guide, Models, Colour",
				mat->name[0] ? mat->name : "(unnamed)");
		}
	}
}

//=============================================================================
// finding the replacement

int RM_GltfName (const char *name, char *out, int outsize)
{
	int		len = (int)strlen (name);

	if (len < 5 || len + 1 > outsize)
		return 0;
	if (_stricmp (name + len - 4, ".mdx") && _stricmp (name + len - 4, ".md2"))
		return 0;
	memcpy (out, name, len - 4);
	strcpy (out + len - 4, ".glb");
	return 1;
}

/*
=================
RM_FindReplacement

The replacement of a model among X.glb, X.gltf (r_gltf 1) and X.md3 (r_md3 1): the candidate from the highest-priority game
directory is used; two or more in that one directory are an error and none is used. *kind is RM_REP_*. With only set there is
no original (RM_FindReplacementOnly), so there is no rank to compare with.
=================
*/
static byte *RM_FindRep (const char *name, int *len, int *kind, int only)
{
	char	cand[3][MAX_QPATH + 8];
	void	*buf = NULL;
	int		orank, rrank, n, has[3], rank[3], c, best = -1, nbest = 0;

	if (!r_gltf)
		r_gltf = ri.Cvar_Get ("r_gltf", "1", CVAR_ARCHIVE);
	if (!r_md3)
		r_md3 = ri.Cvar_Get ("r_md3", "1", CVAR_ARCHIVE);
	if (!RM_GltfName (name, cand[0], sizeof(cand[0])))
		return NULL;
	strcpy (cand[1], cand[0]);
	strcpy (cand[1] + strlen (cand[1]) - 4, ".gltf");
	RM_Md3Name (name, cand[2], sizeof(cand[2]));
	for (c = 0; c < 3; c++)
	{
		has[c] = (c < 2 ? r_gltf->value != 0 : r_md3->value != 0) && ri.FS_LoadFile (cand[c], NULL) > 0;
		rank[c] = has[c] ? ri.FS_FileGamedir (cand[c]) : -1;
		if (has[c] && (best < 0 || rank[c] > rank[best]))
			best = c;
	}
	if (best < 0)
		return NULL;
	for (c = 0; c < 3; c++)
		if (has[c] && rank[c] == rank[best])
			nbest++;
	if (nbest == 3)
	{
		R_Printf (PRINT_ALL, "Mod_ForName: %s, %s and %s exist in one game directory: none is used (remove two)\n", cand[0], cand[1], cand[2]);
		return NULL;
	}
	if (nbest == 2)
	{
		int		a = -1, b = -1;

		for (c = 0; c < 3; c++)
			if (has[c] && rank[c] == rank[best])
			{
				if (a < 0)
					a = c;
				else
					b = c;
			}
		R_Printf (PRINT_ALL, "Mod_ForName: both %s and %s exist in one game directory: neither is used (remove one)\n", cand[a], cand[b]);
		return NULL;
	}
	orank = only ? -1 : ri.FS_FileGamedir ((char *)name);
	rrank = rank[best];
	if (orank >= 0 && rrank < orank)
	{
		R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s ignored, %s comes from a higher-priority game directory\n", cand[best], name);
		return NULL;
	}
	n = ri.FS_LoadFile (cand[best], &buf);
	if (n <= 0 || !buf)
		return NULL;
	*len = n;
	*kind = best == 0 ? RM_REP_GLB : best == 1 ? RM_REP_GLTF : RM_REP_MD3;
	return (byte *)buf;
}

byte *RM_FindReplacement (const char *name, int *len, int *kind)
{
	return RM_FindRep (name, len, kind, 0);
}

// no X.mdx / X.md2 (the caller found no file): X.glb, X.gltf or X.md3 beside the name is the model (the same candidates,
// cvars and one-directory rule; the highest-priority game directory wins)
byte *RM_FindReplacementOnly (const char *name, int *len, int *kind)
{
	return RM_FindRep (name, len, kind, 1);
}

// the glTF replacement of the model (RM_FindReplacement; NULL when there is none, or the replacement in use is an X.md3)
byte *RM_FindGltf (const char *name, int *len)
{
	int		kind = 0, n = 0;
	byte	*buf = RM_FindReplacement (name, &n, &kind);

	if (buf && kind == RM_REP_MD3)
	{
		ri.FS_FreeFile (buf);
		return NULL;
	}
	if (buf)
		*len = n;
	return buf;
}


/*
=================
glTF-only models

RM_FindGltfOnly: the requested X.mdx / X.md2 does not exist (the caller found no file); X.glb or X.gltf beside the name is the model
(RM_FindReplacementOnly restricted to glTF: NULL when the file in use would be an X.md3).
=================
*/
byte *RM_FindGltfOnly (const char *name, int *len)
{
	int		kind = 0, n = 0;
	byte	*buf = RM_FindReplacementOnly (name, &n, &kind);

	if (buf && kind == RM_REP_MD3)
	{
		ri.FS_FreeFile (buf);
		return NULL;
	}
	if (buf)
		*len = n;
	return buf;
}

// the duration of an animation (its last key time, all channels; with node: only the node's weights channels)
static float Gltf_ClipDuration (const cgltf_animation *an, const cgltf_node *node)
{
	float		d = 0;
	cgltf_size	i;

	for (i = 0; i < an->channels_count; i++)
	{
		const cgltf_animation_channel	*ch = &an->channels[i];
		float							last = 0;

		if (node && (ch->target_node != node || ch->target_path != cgltf_animation_path_type_weights))
			continue;
		if (ch->sampler && ch->sampler->input && ch->sampler->input->count > 0 && cgltf_accessor_read_float (ch->sampler->input, ch->sampler->input->count - 1, &last, 1) && last > d)
			d = last;
	}
	return d;
}

rmodel_t *RM_GltfOrigin (rm_arena_t *arena, const char *name, const byte *glb, int len, rm_error_t *err)
{
	cgltf_options		opt;
	cgltf_data			*data = NULL;
	cgltf_result		res;
	const cgltf_node	**dnl = NULL;
	rmodel_t			*o;
	int					ndn, d, nf = 0, maxobj = 0, skinned = 0, maxt = 0, wclip = -1;
	const cgltf_node	*wnode = NULL;
	cgltf_size			ci, pi;
	char				*text = NULL, msg[200];
	skel_mapline_t		*lines = NULL;
	int					nlines = 0, have;
	static char			gpath[MAX_QPATH + 8];

	memset (err, 0, sizeof(*err));
	if (len < 20 || len > GLTF_MAX_FILE)
		return Gltf_Fail (err, name, "file size %i not acceptable", len);
	memset (&opt, 0, sizeof(opt));
	opt.type = (!memcmp (glb, "glTF", 4)) ? cgltf_file_type_glb : cgltf_file_type_gltf;
	opt.file.read = Gltf_FsRead;
	opt.file.release = Gltf_FsRelease;
	gl_io_msg[0] = 0;
	if (!RM_GltfName (name, gpath, sizeof(gpath)))
		Com_sprintf (gpath, sizeof(gpath), "%s", name);
	else if (opt.type == cgltf_file_type_gltf)
		strcpy (gpath + strlen (gpath) - 4, ".gltf");
	gl_gpath = gpath;
	res = cgltf_parse (&opt, glb, (cgltf_size)len, &data);
	if (res != cgltf_result_success)
		return Gltf_Fail (err, name, "glTF parse: %s", Gltf_ResultName (res));
	res = cgltf_load_buffers (&opt, data, gl_gpath);
	if (res == cgltf_result_success)
		res = cgltf_validate (data);
	if (res != cgltf_result_success)
	{
		Gltf_Fail (err, name, "glTF: %s", gl_io_msg[0] ? gl_io_msg : Gltf_ResultName (res));
		goto fail;
	}
	if (!Gltf_AccessorsFit (data, msg, sizeof(msg)))
	{
		Gltf_Fail (err, name, "%s", msg);
		goto fail;
	}
	ndn = Gltf_DrawNodes (name, data, &dnl, err);
	if (!ndn)
		goto fail;
	// the sub-objects the file numbers, and what kind of model it is
	for (d = 0; d < ndn; d++)
	{
		const cgltf_mesh	*mesh = dnl[d]->mesh;

		if (dnl[d]->skin)
			skinned = 1;
		for (pi = 0; pi < mesh->primitives_count; pi++)
		{
			int		obj;

			if (Gltf_PrimSubobject (data, &mesh->primitives[pi], &obj) && obj > maxobj && obj < 32)
				maxobj = obj;
			if ((int)mesh->primitives[pi].targets_count > maxt)
				maxt = (int)mesh->primitives[pi].targets_count;
		}
		if (!skinned)
			for (ci = 0; ci < data->animations_count && wclip < 0; ci++)
				if (Gltf_WeightsChannel (&data->animations[ci], dnl[d]))
				{
					wclip = (int)ci;
					wnode = dnl[d];
				}
	}
	// the frame count (the same rule as tools/models/gltf2mdx.py): one target per frame; else the frame mapping's last range; else the first clip at 10 Hz
	{
		char	mv[32];

		mv[0] = 0;
		Gltf_KpString (&dnl[0]->extras, GK_MORPH, mv, sizeof(mv));
		if (!skinned && (wclip < 0 || !strcmp (mv, "frames")))
			nf = maxt > 0 ? maxt : 1;
		else
		{
			text = (char *)malloc (MORPH_MAX_TEXT);
			lines = (skel_mapline_t *)malloc (SKEL_MAX_MAPLINES * sizeof(skel_mapline_t));
			if (!text || !lines)
			{
				Gltf_Fail (err, name, "out of memory");
				goto fail;
			}
			have = Gltf_MappingText (name, dnl[0], text, MORPH_MAX_TEXT, msg, sizeof(msg));
			if (have < 0 || (have && !Skel_ParseMapping (text, lines, &nlines, msg, sizeof(msg))))
			{
				Gltf_Fail (err, name, "%s", msg);
				goto fail;
			}
			for (d = 0; d < nlines; d++)
				if (lines[d].first + lines[d].count > nf)
					nf = lines[d].first + lines[d].count;
			if (!nf)
			{
				float	dur = 0;
				double	frames;

				if (skinned && data->animations_count > 0)
					dur = Gltf_ClipDuration (&data->animations[0], NULL);
				else if (!skinned && wclip >= 0)
					dur = Gltf_ClipDuration (&data->animations[wclip], wnode);
				frames = floor (dur * 10 + 1e-4) + 1;
				if (frames > RM_MAX_FRAMES)
				{
					Gltf_Fail (err, name, "the animation is %g s long: more than %i frames", dur, RM_MAX_FRAMES);
					goto fail;
				}
				nf = (int)frames;
				// (one target per frame or the animation's weights: both give the same frames for a one-hot animation)
			}
		}
	}
	if (nf < 1 || nf > RM_MAX_FRAMES)
	{
		Gltf_Fail (err, name, "%i frames (1 to %i)", nf, RM_MAX_FRAMES);
		goto fail;
	}
	o = (rmodel_t *)RM_Alloc (arena, sizeof(rmodel_t));
	o->source = RM_SRC_MDX;				// MDX rules: sub-object hiding and part skins by number, the 12-light directional lighting, MDX shadows
	o->has_objects = 1;
	o->num_frames = nf;
	o->num_objects = maxobj + 1;
	o->maxobj = maxobj;
	o->synth_origin = 1;
	free (text);
	free (lines);
	free (dnl);
	gl_dn = NULL;
	gl_ndn = 0;
	cgltf_free (data);
	return o;
fail:
	free (text);
	free (lines);
	free (dnl);
	gl_dn = NULL;
	gl_ndn = 0;
	cgltf_free (data);
	return NULL;
}

//=============================================================================
// comparison of a replacement with its original (r_modeldigest, tools/models/rmgltf_test.c)

static void Gltf_HashWord (uint64_t *h, unsigned v)
{
	int		k;

	for (k = 0; k < 4; k++)
	{
		*h ^= (v >> (8 * k)) & 0xff;
		*h *= UINT64_C(0x100000001b3);
	}
}

// FNV-1a 64 over the draw-order triangles: object, then s and t bits of each corner (no vertex numbers: they differ by design)
static uint64_t Gltf_LayoutHash (const rmodel_t *rm)
{
	uint64_t	h = UINT64_C(0xcbf29ce484222325);
	int					i, j, k;

	for (i = 0; i < rm->num_meshes; i++)
		for (j = 0; j < rm->meshes[i].num_indexes; j += 3)
		{
			Gltf_HashWord (&h, (unsigned)rm->meshes[i].object);
			for (k = 0; k < 3; k++)
			{
				const rm_vert_t	*v = &rm->verts[rm->indexes[rm->meshes[i].first_index + j + k]];
				unsigned		sb, tb;

				memcpy (&sb, &v->st[0], 4);
				memcpy (&tb, &v->st[1], 4);
				Gltf_HashWord (&h, sb);
				Gltf_HashWord (&h, tb);
			}
		}
	return h;
}

/*
Compares the replacement g with the original o (both built by the loaders): everything that is meant to be identical for an
unchanged conversion. Returns the number of failed checks (0 = the replacement is the original's art, within *pos_tol*); the
numbers are for the report. Positions are compared with the Q8 decode of the original (byte * scale + translate in float).
*/
// the largest difference accepted between two positions of a model whose coordinates reach `extent`: the glTF position is base + delta
// in float, so its error is that of the intermediate values (a vertex near the origin of a model 1500 units wide still carries 1.2e-4)
static double Gltf_PosTol (double extent)
{
	double	t = extent * 1.1920929e-7 * GLTF_POS_ULPS;

	return t > GLTF_POS_TOL ? t : GLTF_POS_TOL;
}

int RM_GltfCompare (const rmodel_t *o, const rmodel_t *g, rm_gltfcmp_t *c)
{
	int		f, i, k, bad = 0, pos_bad = 0;
	double	extent = 0, tol;

	memset (c, 0, sizeof(*c));
	c->layout_o = Gltf_LayoutHash (o);
	c->layout_g = Gltf_LayoutHash (g);
	if (g->skel)
	{
		// skeletal replacement: the art differs by design; what must agree with the original is the frame count and the emitter definitions
		c->skeletal = 1;
		c->emitters_o = o->num_emitters;
		c->emitters_g = g->num_emitters;
		if (o->num_frames != g->num_frames)
			bad++;
		if (o->num_emitters != g->num_emitters)
			bad++;
		else
			for (i = 0; i < o->num_emitters; i++)
				if (o->emitters[i].entry != g->emitters[i].entry || o->emitters[i].define != g->emitters[i].define
					|| o->emitters[i].kind != g->emitters[i].kind || o->emitters[i].hidemask != g->emitters[i].hidemask
					|| memcmp (o->emitters[i].framemask, g->emitters[i].framemask, sizeof(o->emitters[i].framemask)))
					bad++;
		for (i = 0; i < g->num_emitters; i++)
			if (g->emitters[i].attach_dist > c->max_attach)
				c->max_attach = g->emitters[i].attach_dist;
		return bad;
	}
	if (o->num_frames != g->num_frames || o->num_indexes != g->num_indexes || o->num_meshes != g->num_meshes || !g->fpos)
		return 1;
	c->same_counts = o->num_verts == g->num_verts;
	c->same_layout = c->layout_o == c->layout_g;
	c->same_indexes = o->num_verts == g->num_verts && !memcmp (o->indexes, g->indexes, (size_t)o->num_indexes * sizeof(unsigned int));
	if (!c->same_counts || !c->same_layout || !c->same_indexes)
		bad++;
	if (o->num_verts != g->num_verts)
		return bad ? bad : 1;

	for (f = 0; f < g->num_frames; f++)
		for (k = 0; k < 3; k++)
		{
			if (fabs (g->frames[f].mins[k]) > extent)
				extent = fabs (g->frames[f].mins[k]);
			if (fabs (g->frames[f].maxs[k]) > extent)
				extent = fabs (g->frames[f].maxs[k]);
		}
	tol = Gltf_PosTol (extent);

	for (f = 0; f < o->num_frames; f++)
		for (i = 0; i < o->num_verts; i++)
		{
			float		op[3];
			const float	*gp = g->fpos + ((size_t)f * g->num_poseverts + i) * 3;
			int			pv = o->verts[i].posevert;

			Gltf_OrigPos2 (o, f, pv, op);
			for (k = 0; k < 3; k++)
			{
				double	d = fabs ((double)op[k] - (double)gp[k]);

				if (d > c->max_pos)
					c->max_pos = d;
				if (d > tol)
					pos_bad = 1;
			}
			c->norm_n++;
			if (RM_FileNormal (o, f, pv) == g->vframes[(size_t)f * g->num_poseverts + i].lightnormalindex)
				c->norm_same++;
			if (f == 0)
			{
				c->shadowz_n++;
				if (o->verts[i].shadow_z == g->verts[i].shadow_z)
					c->shadowz_same++;
			}
		}
	if (c->norm_same != c->norm_n || pos_bad)
		bad++;

	c->emitters_o = o->num_emitters;
	c->emitters_g = g->num_emitters;
	if (o->num_emitters != g->num_emitters)
		bad++;
	else
		for (i = 0; i < o->num_emitters; i++)
		{
			const rm_emitter_t	*oe = &o->emitters[i], *ge = &g->emitters[i];
			int					nc = oe->kind == 1 ? 3 : 1;

			if (oe->entry != ge->entry || oe->define != ge->define || oe->kind != ge->kind || oe->hidemask != ge->hidemask
				|| memcmp (oe->framemask, ge->framemask, sizeof(oe->framemask)))
				bad++;
			if (ge->attach_dist > c->max_attach)
				c->max_attach = ge->attach_dist;
			for (f = 0; f < o->num_frames; f++)
				for (k = 0; k < nc; k++)
				{
					float	op[3];
					int		a;

					Gltf_OrigPos2 (o, f, oe->posevert[k], op);
					for (a = 0; a < 3; a++)
					{
						double	d = fabs ((double)op[a] - (double)g->fpos[((size_t)f * g->num_poseverts + ge->posevert[k]) * 3 + a]);

						if (d > c->max_emit)
							c->max_emit = d;
						if (d > tol)
							pos_bad = 1;
					}
				}
		}
	if (pos_bad)
		bad++;
	return bad;
}
