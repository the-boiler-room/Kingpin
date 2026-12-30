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
 * gl_rworld.c: static vertex buffer, batched draw and world lighting shader of the lightmapped world surfaces.
 *
 * At map load every surface that GL_RenderLightmappedPoly can draw (not sky, not translucent, not warped) puts its polygon's vertices
 * (x y z, s t, lightmap s t: exactly the 7 floats of glpoly_t) into one static vertex buffer. While the world (or a brush entity) is
 * traversed, a surface goes into a bucket for its (texture, lightmap page) pair instead of being drawn at once; at the end of the
 * traversal the buckets are written as one index stream (triangle fans of the polygons) and drawn with one glDrawElements per bucket.
 *
 * Two draw paths share the buffer and the buckets:
 *
 *  - The WORLD LIGHTING SHADER (when the GPU can hold it, see WL_Prepare; the load log says which path a map uses). The lightmap of every
 *    surface is kept as up to four RAW style pages (one texture per style slot, the atlas layout of the combined page), the lightstyle
 *    values are uniforms (a style change needs no upload), and the dynamic lights are evaluated per pixel with Kingpin's own formula
 *    (R_AddDynamicLights in gl_light.c: squared falloff, octagonal truncated in-plane distance in lightmap texture space, per-channel
 *    saturation at 255, negative lights multiplicative, hue-preserving rescale above 255). The vertex shader uses ftransform(), so the
 *    transform is bit-identical to the fixed-function passes that remain.
 *  - The fixed-function path (vertex and two texcoord arrays, REPLACE / MODULATE): what the surfaces use that the shader does not take
 *    (more than WL_MAXLIGHTS lights, lightpaint just applied, animated styles the original draws from the shared dynamic block) and
 *    everything when the capability check fails or gl_dynamic / gl_lightmap / saturate / mono lightmaps are set.
 */
#define R_LOG_AREA	LA_MAP		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_flashlight.h"
#include "gl_wnorm.h"

#define RW_MAXBUCKETS	16384
#define RW_HASHSIZE		32768
#define RW_HASHMASK		(RW_HASHSIZE - 1)
#define RW_HASHFN(tx, lm)	((((unsigned)(tx) * 2654435761u + (unsigned)(lm) * 40503u) >> 17) & RW_HASHMASK)
#define RW_IBO_BYTES_STOCK	(8 << 20)
#define RW_IBO_BYTES_EXT	(32 << 20)
#define WL_STRIDE		56			// 7 floats, 4 style bytes, 2 x vec3 (texinfo vecs)
#define WL_A_STYLES		10			// generic attribute locations (8 and up alias the fixed texcoords on some drivers: stay clear of 0..9)
#define WL_A_DLI		11
#define WL_A_VEC0		12
#define WL_A_VEC1		13
#define WL_A_SLI		14			// PROPS_NORMAL: up to four static light palette indices (0..31, 255 = none)
#define WL_MAXLIGHTS	4			// lights per surface the shader evaluates; more: the fixed-function path with the CPU lightmap

typedef struct
{
	msurface_t	*surf;
	int			next;				// next item of the bucket, -1 = end
} rw_item_t;

typedef struct
{
	int			texnum, lmtex;
	int			head, tail;
	int			nidx;				// indices of the bucket
	int			first;				// first index in the group's stream
	const rm_wmat_t	*wm;			// the PROPS set: the material of the bucket's first surface (one texture, one .props)
} rw_bucket_t;

typedef struct
{
	rw_item_t	*items;
	int			nitems, itemcap;
	rw_bucket_t	buckets[RW_MAXBUCKETS];
	int			nbuckets;
	int			table[RW_HASHSIZE];	// bucket index + 1, 0 = empty
} rw_set_t;

static glbuf_t		rw_vbo, rw_ibo;
static int			rw_ibo_bytes;
static const void	*rw_surfaces;		// the model's surface array the buffer was built for
static model_t		*rw_model;
static int			rw_nverts;

static rw_set_t		rw_old;
static rw_set_t		rw_wl[2], rw_wlp[2], rw_wln[2];		// [0] = 4-style, [1] = fast single-style
static rw_set_t		rw_alpha_lit, rw_alpha_unlit;
static int			rw_active;			// 1 = world traversal, 2 = brush entity
static int			wl_on;				// the shader path collects this traversal

/* ---- world lighting shader state ---- */
static glbuf_t		wl_vbo;
static unsigned		wl_dvbo;			// per-vertex light indices (dynamic), 4 bytes per vertex
static byte			*wl_dshadow;		// CPU copy of it
static int			wl_ddirty;
static unsigned		wl_svbo;			// PROPS_NORMAL: per-vertex static light palette indices (4 bytes/vert)
static byte			*wl_sshadow;
static int			wl_sdirty;
static const short	**wl_sptr_buf;
static unsigned int	*wl_sweight_buf;
static int			wl_sptr_cap;
static int			wl_map_has_props;
static int			wl_map_has_normals;
static unsigned		(*wl_slot_tex)[4];
static int			wl_slot_cap;
static GLuint		wl_black_tex;		// shared 1x1 black texture for unused style slots 1..3 (cuts style VRAM ~75%)
static int			wl_npages;
static int			wl_nbsppages;		// the BSP's pages; pages wl_nbsppages .. wl_npages - 1 belong to the map overlay
static int			wl_ready;			// the shader path is usable for the loaded map
static int			wl_deferred;		// WL_Prepare deferred because r_worldfast owns this map
static float		wl_xform[12] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0 };
static float		wl_ls[256 * 3];
static int			wl_ls_frame = -1;
static int			wl_norm_world_frame = -1;

typedef struct
{
	glprog_t		prog;
	int				ready, failed;
	int				u_tex, u_lm[4], u_ls, u_dl, u_dc, u_fogon, u_xform;
	int				u_rgb, u_env, u_eye, u_weye, u_envtex;
	int				u_nrmtex, u_nrm_mean, u_nrm_spec;
	int				u_slpos, u_slcol, u_sldir, u_sloff;
	fl_uniforms_t	fl;
	int				uniform_frame;
	const entity_t	*uniform_ent;
} wl_prog_t;

static wl_prog_t	wl_progs[3][2];		// [mode: 0=plain, 1=props, 2=props_normal][single_style: 0=4-style, 1=1-style]

static unsigned		*rw_sh_idx;
static int			rw_sh_idx_cap;
static msurface_t	**rw_sh_al_list;
static int			rw_sh_al_cap;
static msurface_t	**rw_sh_bm_al_list;
static int			rw_sh_bm_al_cap;
static int			*rw_sh_surf_vis;
static int			rw_sh_surf_vis_cap;
static int			rw_sh_visframe;
static byte			*wl_upload_tmp;
static int			wl_upload_tmp_cap;

// dlight: auto (the derived value) = no dynamic lights on a specular surface while gl_specular is on; on / off from a texture's .props
qboolean RW_NoDlights (const mtexinfo_t *ti)
{
	const rm_wmat_t	*w = ti->wmat;

	if (w->dlight == RMW_DLIGHT_AUTO)
		return gl_specular->value && w->spec && (ti->flags & SURF_SPECULAR);
	return w->dlight == RMW_DLIGHT_OFF;
}

static qboolean RW_Eligible (const msurface_t *s)
{
	const glpoly_t	*p = s->polys;
	qboolean		alpha_mask = (s->texinfo->wmat->alpha == RMW_ALPHA_MASK)
		&& !s->texinfo->image->alpha_border
		&& !(s->texinfo->flags & (SURF_NOLIGHTMAP | SURF_TRANS66))
		&& !(s->flags & (SURF_DRAWTURB | SURF_DRAWSKY | SURF_OVERLAY | SURF_CLAMP_T));
	qboolean		norm_lit = (s->texinfo->wmat->normal_image != NULL)
		&& !(s->texinfo->flags & SURF_NOLIGHTMAP)
		&& !(s->flags & (SURF_DRAWTURB | SURF_DRAWSKY | SURF_OVERLAY | SURF_UNLIT))
		&& s->lightmaptexturenum > 0;

	if (s->texinfo->flags & SURF_NOLIGHTMAP)
		return false;
	if ((s->texinfo->flags & (SURF_TRANS33 | SURF_TRANS66 | SURF_ALPHA)) && !alpha_mask && !norm_lit)
		return false;
	return p && !p->chain && !p->next && p->numverts >= 3;
}

static void WL_Free (void)
{
	int		p, k, m, s;

	for (p = 0; p < wl_npages; p++)
		for (k = 0; k < 4; k++)
			if (wl_slot_tex && wl_slot_tex[p][k] && wl_slot_tex[p][k] != wl_black_tex)
				qglDeleteTextures (1, &wl_slot_tex[p][k]);
	free (wl_slot_tex);
	wl_slot_tex = NULL;
	wl_slot_cap = 0;
	wl_npages = 0;
	wl_nbsppages = 0;
	GLB_Free (&wl_vbo);
	if (wl_dvbo)
		qglDeleteBuffers (1, &wl_dvbo);
	wl_dvbo = 0;
	free (wl_dshadow);
	wl_dshadow = NULL;
	wl_ddirty = 0;
	if (wl_svbo)
		qglDeleteBuffers (1, &wl_svbo);
	wl_svbo = 0;
	free (wl_sshadow);
	wl_sshadow = NULL;
	wl_sdirty = 0;
	wl_map_has_props = 0;
	wl_map_has_normals = 0;
	wl_ready = 0;
	wl_deferred = 0;
	wl_ls_frame = -1;
	wl_norm_world_frame = -1;
	for (m = 0; m < 3; m++)
		for (s = 0; s < 2; s++)
		{
			wl_progs[m][s].uniform_frame = -1;
			wl_progs[m][s].uniform_ent = NULL;
		}
}

void RW_Free (void)
{
	R_FreeWaterVBO ();
	RC_Free ();
	GLB_Free (&rw_vbo);
	GLB_Free (&rw_ibo);
	WL_Free ();
	rw_surfaces = NULL;
	rw_model = NULL;
	rw_nverts = 0;
	rw_active = 0;
}

// the model being freed owns the buffer?
void RW_FreeModel (model_t *m)
{
	if (m->surfaces && m->surfaces == rw_surfaces)
		RW_Free ();
}

void RW_Shutdown (void)
{
	int m, s;

	RW_Free ();
	RC_Shutdown ();
	if (wl_black_tex)
	{
		qglDeleteTextures (1, &wl_black_tex);
		wl_black_tex = 0;
	}
	for (m = 0; m < 3; m++)
		for (s = 0; s < 2; s++)
		{
			GLP_Free (&wl_progs[m][s].prog);
			memset (&wl_progs[m][s], 0, sizeof(wl_progs[m][s]));
			wl_progs[m][s].uniform_frame = -1;
		}
	free (rw_old.items);
	rw_old.items = NULL;
	rw_old.itemcap = rw_old.nitems = 0;
	for (s = 0; s < 2; s++)
	{
		free (rw_wl[s].items);
		rw_wl[s].items = NULL;
		rw_wl[s].itemcap = rw_wl[s].nitems = 0;
		free (rw_wlp[s].items);
		rw_wlp[s].items = NULL;
		rw_wlp[s].itemcap = rw_wlp[s].nitems = 0;
		free (rw_wln[s].items);
		rw_wln[s].items = NULL;
		rw_wln[s].itemcap = rw_wln[s].nitems = 0;
	}
	free ((void *)wl_sptr_buf);
	wl_sptr_buf = NULL;
	free (wl_sweight_buf);
	wl_sweight_buf = NULL;
	wl_sptr_cap = 0;
	free (rw_alpha_lit.items);
	rw_alpha_lit.items = NULL;
	rw_alpha_lit.itemcap = rw_alpha_lit.nitems = 0;
	free (rw_alpha_unlit.items);
	rw_alpha_unlit.items = NULL;
	rw_alpha_unlit.itemcap = rw_alpha_unlit.nitems = 0;
	free (rw_sh_idx);
	rw_sh_idx = NULL;
	rw_sh_idx_cap = 0;
	free (rw_sh_al_list);
	rw_sh_al_list = NULL;
	rw_sh_al_cap = 0;
	free (rw_sh_bm_al_list);
	rw_sh_bm_al_list = NULL;
	rw_sh_bm_al_cap = 0;
	free (rw_sh_surf_vis);
	rw_sh_surf_vis = NULL;
	rw_sh_surf_vis_cap = 0;
	rw_sh_visframe = 0;
	free (wl_upload_tmp);
	wl_upload_tmp = NULL;
	wl_upload_tmp_cap = 0;
}

/* ====================================================================================================================
 * world lighting shader
 * ==================================================================================================================== */

static const char wl_vs[] =
	"attribute vec4 a_styles;\n"		// WL_A_STYLES: the four style numbers of the surface (255 = none, 254 = fullbright, no data)
	"attribute vec4 a_dli;\n"			// WL_A_DLI: up to four dlight indices (255 = none)
	"attribute vec3 a_vec0;\n"			// WL_A_VEC0: texinfo vecs[0].xyz
	"attribute vec3 a_vec1;\n"			// WL_A_VEC1: texinfo vecs[1].xyz
	"#ifdef PROPS_NORMAL\n"
	"attribute vec4 a_sli;\n"			// WL_A_SLI: up to four static light palette indices (0..31, 255 = none)
	"#endif\n"
	"uniform vec3 u_ls[256];\n"			// lightstyle rgb * gl_modulate
	"uniform vec4 u_fl_xform[3];\n"		// model-to-world 3x4 transform
	"varying vec2 v_st, v_lm;\n"
	"#ifdef SINGLE_STYLE\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_vec0, v_vec1;\n"
	"#else\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_s1, v_s2, v_s3, v_vec0, v_vec1;\n"
	"#endif\n"
	"varying vec4 v_dli;\n"
	"#ifdef PROPS_NORMAL\n"
	"varying vec4 v_sli;\n"
	"#endif\n"
	"vec3 style (float s)\n"
	"{\n"
	"\tint i = int (s + 0.5);\n"
	"\treturn i >= 255 ? vec3 (0.0) : u_ls[i];\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tv_lm = gl_MultiTexCoord1.xy;\n"
	"\tv_pos = gl_Vertex.xyz;\n"
	"\tvec4 wp = vec4 (gl_Vertex.xyz, 1.0);\n"
	"\tv_wpos = vec3 (dot (u_fl_xform[0], wp), dot (u_fl_xform[1], wp), dot (u_fl_xform[2], wp));\n"
	"\tv_s0 = style (a_styles.x);\n"
	"#ifndef SINGLE_STYLE\n"
	"\tv_s1 = style (a_styles.y);\n"
	"\tv_s2 = style (a_styles.z);\n"
	"\tv_s3 = style (a_styles.w);\n"
	"#endif\n"
	"\tv_dli = a_dli;\n"
	"\tv_vec0 = a_vec0;\n"
	"\tv_vec1 = a_vec1;\n"
	"#ifdef PROPS_NORMAL\n"
	"\tv_sli = a_sli;\n"
	"#endif\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char wl_fs[] =
	"#ifdef SINGLE_STYLE\n"
	"uniform sampler2D u_tex, u_lm0;\n"
	"#else\n"
	"uniform sampler2D u_tex, u_lm0, u_lm1, u_lm2, u_lm3;\n"
	"#endif\n"
	"uniform vec4 u_dl[MAX_DLIGHTS];\n"	// xyz origin, w intensity (radius)
	"uniform vec4 u_dc[MAX_DLIGHTS];\n"	// rgb colour, w = 1 when the light is negative (any channel < 0)
	"varying vec2 v_st, v_lm;\n"
	"#ifdef SINGLE_STYLE\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_vec0, v_vec1;\n"
	"#else\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_s1, v_s2, v_s3, v_vec0, v_vec1;\n"
	"#endif\n"
	"varying vec4 v_dli;\n"
	"#ifdef PROPS\n"
	"uniform vec3 u_prgb;\n"
	"uniform vec4 u_penv;\n"
	"uniform vec3 u_eye;\n"
	"uniform sampler2D u_envtex;\n"
	"#endif\n"
	"#ifdef PROPS_NORMAL\n"
	"uniform sampler2D u_nrmtex;\n"
	"uniform vec4 u_fl_xform[3];\n"
	"uniform vec4 u_nrm_mean;\n"		// xyz: n_bar, w: relief_direct
	"uniform vec4 u_nrm_spec;\n"		// xyz: relief_spec, w: alpha^2
	"uniform vec3 u_weye;\n"
	"uniform vec4 u_slpos[WN_FRAME_LIGHTS];\n"
	"uniform vec4 u_slcol[WN_FRAME_LIGHTS];\n"
	"uniform vec4 u_sldir[WN_FRAME_LIGHTS];\n"
	"uniform float u_sloff[WN_FRAME_LIGHTS];\n"
	"varying vec4 v_sli;\n"
	"vec3 wn_dec (vec3 c)\n"
	"{\n"
	"\treturn mix (c / 12.92, pow ((c + 0.055) / 1.055, vec3 (2.4)), step (vec3 (0.04045), c));\n"
	"}\n"
	"vec3 wn_enc (vec3 x)\n"
	"{\n"
	"\tx = clamp (x, 0.0, 1.0);\n"
	"\treturn mix (x * 12.92, 1.055 * pow (x, vec3 (1.0 / 2.4)) - 0.055, step (vec3 (0.0031308), x));\n"
	"}\n"
	"#endif\n"
	"float axis_dist (vec3 dp, vec3 axis)\n"	// as R_AddDynamicLights: in world units, but under 16 texture units never longer
	"{\n"
	"\tfloat d = abs (dot (dp, axis)), k = inversesqrt (dot (axis, axis));\n"
	"\treturn floor (d >= 16.0 || k < 1.0 ? d * k : d);\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec4 base = texture2D (u_tex, v_st);\n"
	"#ifdef SINGLE_STYLE\n"
	"\tvec3 bl = texture2D (u_lm0, v_lm).rgb * v_s0;\n"
	"#else\n"
	"\tvec3 bl = texture2D (u_lm0, v_lm).rgb * v_s0 + texture2D (u_lm1, v_lm).rgb * v_s1\n"
	"\t\t+ texture2D (u_lm2, v_lm).rgb * v_s2 + texture2D (u_lm3, v_lm).rgb * v_s3;\n"
	"#endif\n"
	"\tbl *= 255.0;\n"
	"#ifdef PROPS_NORMAL\n"
	"\tvec3 pcn = cross (dFdx (v_pos), dFdy (v_pos));\n"
	"\tfloat pcnl = length (pcn);\n"
	"\tvec3 N0 = pcnl > 1e-6 ? pcn / pcnl : vec3 (0.0, 0.0, 1.0);\n"
	"\tvec3 vv = normalize (u_eye - v_pos);\n"
	"\tif (dot (N0, vv) < 0.0)\n"
	"\t\tN0 = -N0;\n"
	"\tvec3 tu = v_vec0 - N0 * dot (N0, v_vec0);\n"
	"\tfloat tul = length (tu);\n"
	"\tvec3 tv = -(v_vec1 - N0 * dot (N0, v_vec1));\n"
	"\tfloat tvl = length (tv);\n"
	"\tvec3 T_loc, B_loc;\n"
	"\tif (tul > 1e-6)\n"
	"\t{\n"
	"\t\tT_loc = tu / tul;\n"
	"\t\tvec3 bo = normalize (cross (N0, T_loc));\n"
	"\t\tfloat hw = (tvl > 1e-6 && dot (bo, tv) < 0.0) ? -1.0 : 1.0;\n"
	"\t\tB_loc = bo * hw;\n"
	"\t}\n"
	"\telse if (tvl > 1e-6)\n"
	"\t{\n"
	"\t\tB_loc = tv / tvl;\n"
	"\t\tT_loc = normalize (cross (B_loc, N0));\n"
	"\t}\n"
	"\telse\n"
	"\t{\n"
	"\t\tvec3 refv = abs (N0.z) < 0.9 ? vec3 (0.0, 0.0, 1.0) : vec3 (1.0, 0.0, 0.0);\n"
	"\t\tT_loc = normalize (cross (refv, N0));\n"
	"\t\tB_loc = cross (N0, T_loc);\n"
	"\t}\n"
	"\tvec3 wN0 = normalize (vec3 (dot (u_fl_xform[0].xyz, N0), dot (u_fl_xform[1].xyz, N0), dot (u_fl_xform[2].xyz, N0)));\n"
	"\tvec3 wT = normalize (vec3 (dot (u_fl_xform[0].xyz, T_loc), dot (u_fl_xform[1].xyz, T_loc), dot (u_fl_xform[2].xyz, T_loc)));\n"
	"\tvec3 wB = normalize (vec3 (dot (u_fl_xform[0].xyz, B_loc), dot (u_fl_xform[1].xyz, B_loc), dot (u_fl_xform[2].xyz, B_loc)));\n"
	"\tvec3 n_raw = texture2D (u_nrmtex, v_st).xyz * 2.0 - 1.0;\n"
	"\tfloat n_len = length (n_raw);\n"
	"\tvec3 lN = normalize (T_loc * n_raw.x + B_loc * n_raw.y + N0 * n_raw.z);\n"
	"\tvec3 wN = normalize (wT * n_raw.x + wB * n_raw.y + wN0 * n_raw.z);\n"
	"\tvec3 dn = n_raw - u_nrm_mean.xyz;\n"
	"\tvec3 wD = wT * dn.x + wB * dn.y + wN0 * dn.z;\n"
	"\tfloat a2 = clamp (u_nrm_spec.w + (1.0 - n_len) / max (n_len, 0.05), 1e-4, 1.0);\n"
	"\tvec3 wV = normalize (u_weye - v_wpos);\n"
	"\tfloat wNV = max (dot (wN, wV), 1e-4);\n"
	"\tfloat lm_luma = max (max (bl.r, bl.g), bl.b) / 255.0;\n"
	"\tvec3 rnum = vec3 (0.0), rden = vec3 (0.0), spec_s = vec3 (0.0);\n"
	"\tbool want_spec = (u_nrm_spec.r + u_nrm_spec.g + u_nrm_spec.b) > 0.0001;\n"
	"\tfor (int si = 0; si < 4; si++)\n"
	"\t{\n"
	"\t\tfloat sli = v_sli[si];\n"
	"\t\tif (sli > 254.0)\n"
	"\t\t\tbreak;\n"
	"\t\tint sj = int (sli + 0.5);\n"
	"\t\tfloat kind = u_slcol[sj].w;\n"
	"\t\tif (kind < 0.5)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 sL = -u_sldir[sj].xyz;\n"
	"\t\tfloat att = 1.0;\n"
	"\t\tif (kind < 2.5)\n"
	"\t\t{\n"
	"\t\t\tvec3 d = u_slpos[sj].xyz - v_wpos;\n"
	"\t\t\tfloat dd = max (dot (d, d), 1.0);\n"
	"\t\t\tsL = d * inversesqrt (dd);\n"
	"\t\t\tatt = 1.0 / dd;\n"
	"\t\t\tif (u_slpos[sj].w > 0.0)\n"
	"\t\t\t{\n"
	"\t\t\t\tfloat r = dd / (u_slpos[sj].w * u_slpos[sj].w);\n"
	"\t\t\t\tatt *= clamp (1.0 - r * r, 0.0, 1.0);\n"
	"\t\t\t}\n"
	"\t\t\tif (kind > 1.5)\n"
	"\t\t\t{\n"
	"\t\t\t\tfloat c = clamp (dot (u_sldir[sj].xyz, -sL) * u_sldir[sj].w + u_sloff[sj], 0.0, 1.0);\n"
	"\t\t\t\tatt *= c * c;\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tfloat c0 = dot (wN0, sL);\n"
	"\t\tfloat ww = smoothstep (0.0, 0.1, c0);\n"
	"\t\tif (ww <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 E = u_slcol[sj].rgb * (att * ww);\n"
	"\t\trnum += E * dot (wD, sL);\n"
	"\t\trden += E * max (c0, 0.25);\n"
	"\t\tif (want_spec)\n"
	"\t\t{\n"
	"\t\t\tfloat NL = dot (wN, sL);\n"
	"\t\t\tif (NL > 0.0)\n"
	"\t\t\t{\n"
	"\t\t\t\tvec3 H = normalize (sL + wV);\n"
	"\t\t\t\tfloat NH = clamp (dot (wN, H), 0.0, 1.0);\n"
	"\t\t\t\tfloat F = 0.04 + 0.96 * pow (1.0 - clamp (dot (wV, H), 0.0, 1.0), 5.0);\n"
	"\t\t\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\t\t\tfloat Dg = a2 / (3.14159265 * q * q);\n"
	"\t\t\t\tfloat gv = NL * sqrt (wNV * wNV * (1.0 - a2) + a2) + wNV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
	"\t\t\t\tspec_s += E * (F * Dg * (0.5 / max (gv, 1e-4)) * NL);\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t}\n"
	"\tvec3 f_rel = clamp (vec3 (1.0) + u_nrm_mean.w * rnum / max (rden, vec3 (1e-30)), 0.0, 2.0);\n"
	"\tbl *= f_rel;\n"
	"\tspec_s *= smoothstep (0.04, 0.25, lm_luma) * u_nrm_spec.rgb;\n"
	"\tif (v_dli.x < 254.0)\n"
	"\t{\n"
	"\t\tfor (int i = 0; i < 4; i++)\n"
	"\t\t{\n"
	"\t\t\tfloat li = v_dli[i];\n"
	"\t\t\tif (li > 254.0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t\tint k = int (li + 0.5);\n"
	"\t\t\tvec4 L = u_dl[k];\n"
	"\t\t\tvec4 C = u_dc[k];\n"
	"\t\t\tvec3 d = L.xyz - v_pos;\n"
	"\t\t\tfloat fdist = dot (d, N0);\n"
	"\t\t\tfloat frad = L.w - abs (fdist);\n"
	"\t\t\tif (frad < 0.0)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tvec3 dp = d - N0 * fdist;\n"
	"\t\t\tfloat sd = axis_dist (dp, v_vec0), td = axis_dist (dp, v_vec1);\n"
	"\t\t\tfloat fd = sd > td ? sd + floor (td * 0.5) : td + floor (sd * 0.5);\n"
	"\t\t\tif (fd >= frad)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tfloat f = (frad - fd) / frad;\n"
	"\t\t\tf = f * f;\n"
	"\t\t\tif (C.w > 0.5)\n"
	"\t\t\t\tbl -= floor (max (-(C.rgb * bl * f), 0.0));\n"
	"\t\t\telse\n"
	"\t\t\t{\n"
	"\t\t\t\tvec3 dl_dir = d * inversesqrt (max (dot (d, d), 1.0));\n"
	"\t\t\t\tfloat bmod = clamp (0.35 + 0.65 * max (dot (lN, dl_dir), 0.0) / max (dot (N0, dl_dir), 0.25), 0.25, 1.65);\n"
	"\t\t\t\tbl = min (C.rgb * (f * bmod * 255.0) + bl, vec3 (255.0));\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t}\n"
	"\tbl = max (bl, 0.0);\n"
	"\tfloat m = max (max (bl.r, bl.g), bl.b);\n"
	"\tif (m > 255.0)\n"
	"\t\tbl *= 255.0 / m;\n"
	"\tvec3 spec_total = spec_s;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tvec3 fl_d, fl_s;\n"
	"\t\tfloat base_luma = max (max (bl.r, bl.g), bl.b) / 255.0;\n"
	"\t\tfloat fl_headroom = clamp (1.05 - base_luma * 0.75, 0.22, 1.0);\n"
	"\t\tfl_eval_bump (v_wpos, wN0, wN, wV, a2, 0.04, 0.0, fl_d, fl_s);\n"
	"\t\tbl += fl_d * (255.0 * fl_headroom);\n"
	"\t\tfloat fm = max (max (bl.r, bl.g), bl.b);\n"
	"\t\tif (fm > 268.0)\n"
	"\t\t\tbl *= 268.0 / fm;\n"
	"\t\tspec_total += fl_s * (want_spec ? u_nrm_spec.rgb : vec3 (0.25));\n"
	"\t}\n"
	"\tvec3 lit = base.rgb * (bl / 255.0) * u_prgb;\n"
	"\tif (u_penv.x > 0.0)\n"
	"\t{\n"
	"\t\tvec3 er = reflect (-vv, lN);\n"
	"\t\tfloat em = 2.0 * sqrt (er.x * er.x + er.y * er.y + (er.z + 1.0) * (er.z + 1.0));\n"
	"\t\tvec3 env = texture2D (u_envtex, er.xy / max (em, 1e-4) + 0.5).rgb;\n"
	"\t\tlit = mix (lit, env * (bl / 255.0) * u_prgb * 2.0, u_penv.x);\n"
	"\t}\n"
	"\tif (u_penv.y > 0.0 && v_dli.x < 254.0)\n"
	"\t{\n"
	"\t\tfor (int i = 0; i < 4; i++)\n"
	"\t\t{\n"
	"\t\t\tfloat li = v_dli[i];\n"
	"\t\t\tif (li > 254.0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t\tint k = int (li + 0.5);\n"
	"\t\t\tif (u_dc[k].w > 0.5)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tvec3 d = u_dl[k].xyz - v_pos;\n"
	"\t\t\tfloat dist = max (length (d), 1.0);\n"
	"\t\t\tfloat att = clamp ((u_dl[k].w - dist) / u_dl[k].w, 0.0, 1.0);\n"
	"\t\t\tvec3 hh = normalize (d / dist + vv);\n"
	"\t\t\tlit += u_dc[k].rgb * (att * att * pow (max (dot (lN, hh), 0.0), u_penv.z) * step (0.0, dot (lN, d)));\n"
	"\t\t}\n"
	"\t}\n"
	"\tif (spec_total.r + spec_total.g + spec_total.b > 1e-5)\n"
	"\t{\n"
	"\t\tvec3 b0 = min (max (lit, 0.0), vec3 (0.996));\n"
	"\t\tvec3 b_lin = wn_dec (b0);\n"
	"\t\tvec3 xd = b_lin / (1.0 - b_lin) + spec_total;\n"
	"\t\tlit = wn_enc (xd / (1.0 + xd));\n"
	"\t}\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\tlit = fl_tonemap (lit);\n"
	"\tgl_FragColor = fog_apply (vec4 (lit, base.a * u_penv.w));\n"
	"#else\n"
	"\tif (v_dli.x < 254.0)\n"
	"\t{\n"
	"\t\tvec3 cn = cross (dFdx (v_pos), dFdy (v_pos));\n"
	"\t\tfloat cnl = length (cn);\n"
	"\t\tvec3 n = cnl > 1e-6 ? cn / cnl : vec3 (0.0, 0.0, 1.0);\n"
	"\t\tfor (int i = 0; i < 4; i++)\n"
	"\t\t{\n"
	"\t\t\tfloat li = v_dli[i];\n"
	"\t\t\tif (li > 254.0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t\tint k = int (li + 0.5);\n"
	"\t\t\tvec4 L = u_dl[k];\n"
	"\t\t\tvec4 C = u_dc[k];\n"
	"\t\t\tvec3 d = L.xyz - v_pos;\n"
	"\t\t\tfloat fdist = dot (d, n);\n"
	"\t\t\tfloat frad = L.w - abs (fdist);\n"
	"\t\t\tif (frad < 0.0)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tvec3 dp = d - n * fdist;\n"
	"\t\t\tfloat sd = axis_dist (dp, v_vec0), td = axis_dist (dp, v_vec1);\n"
	"\t\t\tfloat fd = sd > td ? sd + floor (td * 0.5) : td + floor (sd * 0.5);\n"
	"\t\t\tif (fd >= frad)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tfloat f = (frad - fd) / frad;\n"
	"\t\t\tf = f * f;\n"
	"\t\t\tif (C.w > 0.5)\n"
	"\t\t\t\tbl -= floor (max (-(C.rgb * bl * f), 0.0));\n"
	"\t\t\telse\n"
	"\t\t\t\tbl = min (C.rgb * (f * 255.0) + bl, vec3 (255.0));\n"
	"\t\t}\n"
	"\t}\n"
	"\tbl = max (bl, 0.0);\n"
	"\tfloat m = max (max (bl.r, bl.g), bl.b);\n"
	"\tif (m > 255.0)\n"
	"\t\tbl *= 255.0 / m;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tvec3 fn = cross (dFdx (v_wpos), dFdy (v_wpos));\n"
	"\t\tfloat fnl = length (fn);\n"
	"\t\tvec3 wn = fnl > 1e-6 ? fn / fnl : vec3 (0.0, 0.0, 1.0);\n"
	"\t\tif (dot (wn, u_fl_eye - v_wpos) < 0.0)\n"
	"\t\t\twn = -wn;\n"
	"\t\tfloat base_luma = max (max (bl.r, bl.g), bl.b) / 255.0;\n"
	"\t\tfloat fl_headroom = clamp (1.05 - base_luma * 0.75, 0.22, 1.0);\n"
	"\t\tbl += fl_eval (v_wpos, wn, 0.0) * (255.0 * fl_headroom);\n"
	"\t\tfloat fm = max (max (bl.r, bl.g), bl.b);\n"
	"\t\tif (fm > 268.0)\n"
	"\t\t\tbl *= 268.0 / fm;\n"
	"\t}\n"
	"#ifdef PROPS\n"
	"\t// a surface whose texture .props changed a value: lighting rgb, an environment reflection, highlights from its dynamic lights\n"
	"\tvec3 lit = base.rgb * (bl / 255.0) * u_prgb;\n"
	"\tvec3 pcn = cross (dFdx (v_pos), dFdy (v_pos));\n"
	"\tfloat pcnl = length (pcn);\n"
	"\tvec3 nn = pcnl > 1e-6 ? pcn / pcnl : vec3 (0.0, 0.0, 1.0);\n"
	"\tvec3 vv = normalize (u_eye - v_pos);\n"
	"\tif (dot (nn, vv) < 0.0)\n"
	"\t\tnn = -nn;\n"
	"\tif (u_penv.x > 0.0)\n"
	"\t{\n"
	"\t\tvec3 er = reflect (-vv, nn);\n"
	"\t\tfloat em = 2.0 * sqrt (er.x * er.x + er.y * er.y + (er.z + 1.0) * (er.z + 1.0));\n"
	"\t\tvec3 env = texture2D (u_envtex, er.xy / em + 0.5).rgb;\n"
	"\t\tlit = mix (lit, env * (bl / 255.0) * u_prgb * 2.0, u_penv.x);\n"
	"\t}\n"
	"\tif (u_penv.y > 0.0 && v_dli.x < 254.0)\n"
	"\t{\n"
	"\t\tfor (int i = 0; i < 4; i++)\n"
	"\t\t{\n"
	"\t\t\tfloat li = v_dli[i];\n"
	"\t\t\tif (li > 254.0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t\tint k = int (li + 0.5);\n"
	"\t\t\tif (u_dc[k].w > 0.5)\n"
	"\t\t\t\tcontinue;\n"
	"\t\t\tvec3 d = u_dl[k].xyz - v_pos;\n"
	"\t\t\tfloat dist = max (length (d), 1.0);\n"
	"\t\t\tfloat att = clamp ((u_dl[k].w - dist) / u_dl[k].w, 0.0, 1.0);\n"
	"\t\t\tvec3 hh = normalize (d / dist + vv);\n"
	"\t\t\tlit += u_dc[k].rgb * (att * att * pow (max (dot (nn, hh), 0.0), u_penv.z) * step (0.0, dot (nn, d)));\n"
	"\t\t}\n"
	"\t}\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\tlit = fl_tonemap (lit);\n"
	"\tgl_FragColor = fog_apply (vec4 (lit, base.a));\n"
	"#else\n"
	"\tvec3 wlit = base.rgb * (bl / 255.0);\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\twlit = fl_tonemap (wlit);\n"
	"\tgl_FragColor = fog_apply (vec4 (wlit, base.a));\n"
	"#endif\n"
	"#endif\n"
	"}\n";

// raw style pages: create 0 = upload this surface's slots into the existing textures, 1 = copy them into the page buffers;
// the slots up to the first unused style (255), as the other readers of the samples take them
static void WL_UploadSlots (msurface_t *s, int create, byte **pages)
{
	int			smax = (s->extents[0] >> 4) + 1, tmax = (s->extents[1] >> 4) + 1, size = smax * tmax;
	int			bw = LM_BlockWidth (), bh = LM_BlockHeight ();
	int			k, i, j;

	if (smax <= 0 || tmax <= 0 || smax > bw || tmax > bh)
		return;
	if (!create)
	{
		int	need = size * 4;
		if (need > wl_upload_tmp_cap)
		{
			wl_upload_tmp = (byte *)R_Realloc (wl_upload_tmp, (size_t)need, "WL_UploadSlots");
			wl_upload_tmp_cap = need;
		}
	}
	for (k = 0; k < 4 && (s->samples ? s->styles[k] != 255 : k == 0); k++)
	{
		byte	*src = s->samples ? s->samples + k * size * 3 : NULL;
		byte	*dst;
		int		stride;

		if (create)
		{
			if (!pages[s->lightmaptexturenum * 4 + k])
				continue;
			dst = pages[s->lightmaptexturenum * 4 + k] + (s->light_t * bw + s->light_s) * 4;
			stride = bw * 4;
		}
		else
		{
			if (!wl_slot_tex || !wl_slot_tex[s->lightmaptexturenum][k]
				|| wl_slot_tex[s->lightmaptexturenum][k] == wl_black_tex)
				continue;
			dst = wl_upload_tmp;
			stride = smax * 4;
		}
		for (i = 0; i < tmax; i++, dst += stride)
			for (j = 0; j < smax; j++)
			{
				if (src)
				{
					dst[j * 4 + 0] = src[(i * smax + j) * 3 + 2];
					dst[j * 4 + 1] = src[(i * smax + j) * 3 + 1];
					dst[j * 4 + 2] = src[(i * smax + j) * 3 + 0];
				}
				else
					dst[j * 4 + 0] = dst[j * 4 + 1] = dst[j * 4 + 2] = 255;
				dst[j * 4 + 3] = 255;
			}
		if (!create)
		{
			GL_SelectTexture (GL_TEXTURE1_SGIS);
			qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[s->lightmaptexturenum][k]);
			gl_state.currenttextures[1] = -1;
			qglTexSubImage2D (GL_TEXTURE_2D, 0, s->light_s, s->light_t, smax, tmax, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, wl_upload_tmp);
			PROF_COUNT (PROFC_WL_LM_UPLOADS, 1);
		}
	}
}

// lightpaint rewrote surf->samples: the raw style pages follow
void WL_SurfaceChanged (msurface_t *s)
{
	if (wl_ready && s->vbo_n > 0 && s->lightmaptexturenum > 0 && s->lightmaptexturenum < wl_npages && !(s->flags & SURF_OVL_GPU))
		WL_UploadSlots (s, 0, NULL);
}

// what the shader needs: 256 vec3 in the vertex stage, 2 x MAX_DLIGHTS vec4 in the fragment stage, 5 samplers, 14 attributes, 32 varying floats
static const char *WL_Capability (void)
{
	if (!glcaps.gpu_ok)
		return "GL 2.1 / GLSL 1.20 not available";
	if (!qglSelectTextureSGIS || !qglClientActiveTextureARB || !qglMTexCoord2fSGIS)
		return "no multitexture";
	if (glcaps.max_texture_image_units < 5)
		return "fewer than 5 texture image units";
	if (glcaps.max_vertex_attribs < 14)
		return "fewer than 14 vertex attributes";
	if (glcaps.max_vertex_uniform_components < 256 * 3 + 64)
		return "vertex uniform limit too low for the lightstyle table";
	if (glcaps.max_fragment_uniform_components < 2 * MAX_DLIGHTS * 4 + 64)
		return "fragment uniform limit too low for the light arrays";
	if (glcaps.max_varying_floats < 32)
		return "fewer than 32 varying floats";
	return NULL;
}

static qboolean WL_EnsureProgram (int mode, int single)
{
	wl_prog_t	*pr;
	const char	*attribs[16], *name;
	char		vs[8192], fs[24576], defs[160];
	int			nattribs;

	if (mode < 0 || mode > 2 || single < 0 || single > 1)
		return false;
	pr = &wl_progs[mode][single];
	if (pr->ready)
		return true;
	if (pr->failed)
		return false;

	if (mode == 2 && (!wl_svbo || glcaps.max_texture_image_units < 9 || glcaps.max_vertex_attribs < 15
		|| glcaps.max_varying_floats < 40 || glcaps.max_fragment_uniform_components < 1024))
	{
		pr->failed = 1;
		return false;
	}

	memset ((void *)attribs, 0, sizeof (attribs));
	attribs[WL_A_STYLES] = "a_styles";
	attribs[WL_A_DLI] = "a_dli";
	attribs[WL_A_VEC0] = "a_vec0";
	attribs[WL_A_VEC1] = "a_vec1";
	if (mode == 2)
	{
		attribs[WL_A_SLI] = "a_sli";
		nattribs = 15;
	}
	else
		nattribs = 14;

	Com_sprintf (vs, sizeof (vs), "%s%s", glp_snip_fog_vs, wl_vs);
	Com_sprintf (fs, sizeof (fs), "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), wl_fs);

	if (mode == 2)
	{
		name = single ? "world_props_normal_1s" : "world_props_normal";
		Com_sprintf (defs, sizeof (defs), "%s#define PROPS\n#define PROPS_NORMAL\n#define MAX_DLIGHTS %d\n#define WN_FRAME_LIGHTS %d\n",
			single ? "#define SINGLE_STYLE\n" : "", MAX_DLIGHTS, WN_FRAME_LIGHTS);
	}
	else if (mode == 1)
	{
		name = single ? "world_props_1s" : "world_props";
		Com_sprintf (defs, sizeof (defs), "%s#define PROPS\n#define MAX_DLIGHTS %d\n",
			single ? "#define SINGLE_STYLE\n" : "", MAX_DLIGHTS);
	}
	else
	{
		name = single ? "world_1s" : "world";
		Com_sprintf (defs, sizeof (defs), "%s#define MAX_DLIGHTS %d\n",
			single ? "#define SINGLE_STYLE\n" : "", MAX_DLIGHTS);
	}

	if (!GLP_Build (&pr->prog, name, vs, fs, defs, attribs, nattribs))
	{
		pr->failed = 1;
		if (mode == 1 && !single)
			R_Printf (PRINT_ALL, "world lighting: the PROPS program did not build: texture .props are not drawn\n");
		else if (mode == 2 && !single)
			R_Printf (PRINT_ALL, "world lighting: the PROPS_NORMAL program did not build: world normal maps drawn flat\n");
		return false;
	}

	pr->u_tex = GLP_Uniform (&pr->prog, "u_tex");
	pr->u_lm[0] = GLP_Uniform (&pr->prog, "u_lm0");
	if (single)
	{
		pr->u_lm[1] = pr->u_lm[2] = pr->u_lm[3] = -1;
	}
	else
	{
		pr->u_lm[1] = GLP_Uniform (&pr->prog, "u_lm1");
		pr->u_lm[2] = GLP_Uniform (&pr->prog, "u_lm2");
		pr->u_lm[3] = GLP_Uniform (&pr->prog, "u_lm3");
	}
	pr->u_ls = GLP_Uniform (&pr->prog, "u_ls");
	pr->u_dl = GLP_Uniform (&pr->prog, "u_dl");
	pr->u_dc = GLP_Uniform (&pr->prog, "u_dc");
	pr->u_fogon = GLP_Uniform (&pr->prog, "u_fogon");
	pr->u_xform = GLP_Uniform (&pr->prog, "u_fl_xform");
	if (mode >= 1)
	{
		pr->u_rgb = GLP_Uniform (&pr->prog, "u_prgb");
		pr->u_env = GLP_Uniform (&pr->prog, "u_penv");
		pr->u_eye = GLP_Uniform (&pr->prog, "u_eye");
		pr->u_envtex = GLP_Uniform (&pr->prog, "u_envtex");
	}
	else
		pr->u_rgb = pr->u_env = pr->u_eye = pr->u_envtex = -1;
	if (mode == 2)
	{
		pr->u_weye = GLP_Uniform (&pr->prog, "u_weye");
		pr->u_nrmtex = GLP_Uniform (&pr->prog, "u_nrmtex");
		pr->u_nrm_mean = GLP_Uniform (&pr->prog, "u_nrm_mean");
		pr->u_nrm_spec = GLP_Uniform (&pr->prog, "u_nrm_spec");
		pr->u_slpos = GLP_Uniform (&pr->prog, "u_slpos");
		pr->u_slcol = GLP_Uniform (&pr->prog, "u_slcol");
		pr->u_sldir = GLP_Uniform (&pr->prog, "u_sldir");
		pr->u_sloff = GLP_Uniform (&pr->prog, "u_sloff");
	}
	else
		pr->u_weye = pr->u_nrmtex = pr->u_nrm_mean = pr->u_nrm_spec = pr->u_slpos = pr->u_slcol = pr->u_sldir = pr->u_sloff = -1;
	FL_QueryUniforms (&pr->prog, &pr->fl);
	pr->uniform_frame = -1;
	pr->uniform_ent = NULL;
	pr->ready = 1;
	return true;
}

static void WL_Prepare (model_t *m)
{
	int			i, p, k;
	byte		*vb, *o, **pages, *slot_used;
	const char	*why;

	why = WL_Capability ();
	if (why)
	{
		r_logstats.map.lighting_cpu = 1;	// gl_logstats.c
		Com_sprintf (r_logstats.map.lighting_reason, sizeof(r_logstats.map.lighting_reason), "%s", why);
		R_Printf (PRINT_ALL, "world lighting: CPU lightmap path (%s)\n", why);
		return;
	}
	if (!WL_EnsureProgram (0, 0))
	{
		r_logstats.map.lighting_cpu = 1;	// gl_logstats.c
		Com_sprintf (r_logstats.map.lighting_reason, sizeof(r_logstats.map.lighting_reason), "shader did not build");
		R_Printf (PRINT_ALL, "world lighting: CPU lightmap path (shader did not build)\n");
		return;
	}
	WL_EnsureProgram (0, 1);
	if (wl_map_has_props)
	{
		WL_EnsureProgram (1, 0);
		WL_EnsureProgram (1, 1);
	}
	if (wl_map_has_normals)
	{
		WL_EnsureProgram (2, 0);
		WL_EnsureProgram (2, 1);
	}
	// vertices: the 7 floats, the style bytes, the two texinfo vectors
	vb = (byte *)R_Malloc ((size_t)rw_nverts * WL_STRIDE, "WL_Prepare");
	o = vb;
	for (i = 0; i < m->numsurfaces + m->numovlsurfaces; i++)
	{
		msurface_t	*s = &m->surfaces[i];
		int			v;

		if (s->vbo_n <= 0)
			continue;
		for (v = 0; v < s->vbo_n; v++, o += WL_STRIDE)
		{
			float (*vecs)[4] = (s->texinfo->wmat && s->texinfo->wmat->normal_image) ? s->texinfo->vecs : R_LightmapVecs (s);

			memcpy (o, (const float *)s->polys->verts[0] + v * 7, 28);
			if (s->samples)
				memcpy (o + 28, s->styles, 4);
			else
			{
				o[28] = 254;
				o[29] = o[30] = o[31] = 255;
			}
			memcpy (o + 32, vecs[0], 12);
			memcpy (o + 44, vecs[1], 12);
		}
	}
	GLB_CreateStatic (&wl_vbo, GLC_ARRAY_BUFFER, vb, rw_nverts * WL_STRIDE);
	free (vb);
	wl_dshadow = (byte *)R_Malloc ((size_t)rw_nverts * 4, "WL_Prepare");
	memset (wl_dshadow, 255, (size_t)rw_nverts * 4);
	qglGenBuffers (1, &wl_dvbo);
	qglBindBuffer (GLC_ARRAY_BUFFER, wl_dvbo);
	qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, wl_dshadow, GLC_STREAM_DRAW);
	qglBindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_Invalidate ();
	wl_ddirty = 0;

	if (wl_map_has_normals)
	{
		wl_sshadow = (byte *)R_Malloc ((size_t)rw_nverts * 4, "WL_PrepareNorm");
		memset (wl_sshadow, 255, (size_t)rw_nverts * 4);
		qglGenBuffers (1, &wl_svbo);
		qglBindBuffer (GLC_ARRAY_BUFFER, wl_svbo);
		qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, wl_sshadow, GLC_STREAM_DRAW);
		qglBindBuffer (GLC_ARRAY_BUFFER, 0);
		GLV_Invalidate ();
		wl_sdirty = 0;
	}

	// raw style pages (the map overlay's after the BSP's; its loader keeps the total within 128 in stock mode)
	{
		int	ext = (kp_extlimits_world && kp_extlimits_world->value != 0);
		int	finelm = (r_logstats.map.finelm_faces > 0);
		int	bw = LM_BlockWidth (), bh = LM_BlockHeight ();
		int	used_slots = 0;

		wl_npages = wl_nbsppages = LM_NumPages ();
		if (!ext && !finelm && wl_npages > 128)
			wl_npages = wl_nbsppages = 128;
		if (ext || wl_npages + OVL_NumPages (m) <= 128)
			wl_npages += OVL_NumPages (m);
		wl_slot_cap = wl_npages > 0 ? wl_npages : 1;

		wl_slot_tex = (unsigned (*)[4])calloc ((size_t)wl_slot_cap, sizeof(*wl_slot_tex));
		pages = (byte **)calloc ((size_t)wl_nbsppages * 4, sizeof (byte *));
		slot_used = (byte *)calloc ((size_t)wl_nbsppages * 4, 1);

		for (i = 0; i < m->numsurfaces; i++)
		{
			msurface_t *s = &m->surfaces[i];

			if (s->vbo_n <= 0 || s->lightmaptexturenum <= 0 || s->lightmaptexturenum >= wl_nbsppages)
				continue;
			if (!s->samples)
				slot_used[s->lightmaptexturenum * 4 + 0] = 1;
			else
			{
				for (k = 0; k < 4; k++)
					if (s->styles[k] != 255)
						slot_used[s->lightmaptexturenum * 4 + k] = 1;
			}
		}

		for (p = 1; p < wl_nbsppages; p++)
			for (k = 0; k < 4; k++)
				if (slot_used[p * 4 + k])
				{
					pages[p * 4 + k] = (byte *)calloc ((size_t)bw * bh, 4);
					used_slots++;
				}

		for (i = 0; i < m->numsurfaces; i++)
		{
			msurface_t	*s = &m->surfaces[i];

			if (s->vbo_n > 0 && s->lightmaptexturenum > 0 && s->lightmaptexturenum < wl_nbsppages)
				WL_UploadSlots (s, 1, pages);
		}
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		if (!wl_black_tex)
		{
			byte black[4] = { 0, 0, 0, 255 };

			qglGenTextures (1, &wl_black_tex);
			qglBindTexture (GL_TEXTURE_2D, wl_black_tex);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
			qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, black);
		}
		for (p = 1; p < wl_npages; p++)
			for (k = 0; k < 4; k++)
			{
				int		w = bw, h = bh;
				byte	*px;

				if (p < wl_nbsppages)
				{
					px = pages[p * 4 + k];
					if (!px)
					{
						wl_slot_tex[p][k] = wl_black_tex;
						continue;
					}
				}
				else
				{
					px = OVL_SlotImage (p - wl_nbsppages, k, &w, &h);
					if (!px)
					{
						wl_slot_tex[p][k] = wl_black_tex;
						continue;
					}
				}
				qglGenTextures (1, &wl_slot_tex[p][k]);
				qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[p][k]);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);	// GL_CLAMP_TO_EDGE
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
				qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, px);
				free (px);
			}
		free (slot_used);
		free (pages);
		R_Printf (PRINT_DEVELOPER, "world lighting: %d active style slots (of %d possible)\n", used_slots, (wl_nbsppages > 1 ? (wl_nbsppages - 1) * 4 : 0));
	}
	gl_state.currenttextures[1] = -1;
	GL_SelectTexture (GL_TEXTURE0_SGIS);		// texture unit 1 stayed active through the rest of the map load (the loading screen)
	wl_ready = 1;
	wl_deferred = 0;
	r_logstats.map.lightmap_pages = wl_nbsppages - 1;	// gl_logstats.c
	r_logstats.map.overlay_pages = wl_npages > wl_nbsppages ? wl_npages - wl_nbsppages : 0;
	if (wl_npages > wl_nbsppages)
		R_Printf (PRINT_DEVELOPER, "world lighting: shader path (%d lightmap pages + %d of the map overlay x 4 style slots)\n", wl_nbsppages - 1, wl_npages - wl_nbsppages);
	else
		R_Printf (PRINT_DEVELOPER, "world lighting: shader path (%d lightmap pages x 4 style slots)\n", wl_npages - 1);
}

void RW_Build (model_t *m)
{
	int		i, total = 0, nsurf = 0;
	float	*buf, *o;

	RW_Free ();
	if (!m->numsurfaces || !glcaps.gpu_ok)
		return;
	R_BuildWaterVBO (m);
	for (i = 0; i < m->numsurfaces + m->numovlsurfaces; i++)		// the map overlay's surfaces after the BSP faces
		if (RW_Eligible (&m->surfaces[i]))
			total += m->surfaces[i].polys->numverts;
	if (!total || (double)total * 28 > 1.5e9)
		return;
	buf = (float *)R_Malloc ((size_t)total * 28, "RW_Build");
	o = buf;
	total = 0;
	for (i = 0; i < m->numsurfaces + m->numovlsurfaces; i++)
	{
		msurface_t	*s = &m->surfaces[i];

		s->vbo_first = 0;
		s->vbo_n = 0;
		if (!RW_Eligible (s))
			continue;
		s->vbo_first = total;
		s->vbo_n = s->polys->numverts;
		memcpy (o, s->polys->verts[0], (size_t)s->vbo_n * 28);
		o += s->vbo_n * 7;
		total += s->vbo_n;
		nsurf++;
	}
	GLB_CreateStatic (&rw_vbo, GLC_ARRAY_BUFFER, buf, total * 28);
	free (buf);
	rw_ibo_bytes = (kp_extlimits_world && kp_extlimits_world->value != 0) ? RW_IBO_BYTES_EXT : RW_IBO_BYTES_STOCK;
	GLB_CreateStream (&rw_ibo, GLC_ELEMENT_ARRAY_BUFFER, rw_ibo_bytes);
	rw_surfaces = m->surfaces;
	rw_model = m;
	rw_nverts = total;
	r_logstats.map.world_surfs = nsurf;	// gl_logstats.c
	r_logstats.map.world_verts = total;
	r_logstats.map.lightmap_pages = LM_NumPages () > 1 ? LM_NumPages () - 1 : 0;
	R_Printf (PRINT_DEVELOPER, "world vertex buffer: %d surfaces, %d vertices, %.2f MB\n", nsurf, total, total * 28 / 1048576.0);

	wl_map_has_props = 0;
	wl_map_has_normals = 0;
	for (i = 0; i < m->numtexinfo; i++)
	{
		const rm_wmat_t *w = m->texinfo[i].wmat;
		if (!w)
			continue;
		if ((w->differs & RMW_D_SHADER) || ((w->differs & RMW_D_ALPHA) && w->alpha == RMW_ALPHA_MASK))
			wl_map_has_props = 1;
		if (w->normal_image)
			wl_map_has_normals = 1;
	}

	if ((r_worldfast && r_worldfast->value) && !(r_worldshader && r_worldshader->value)
		&& m->numovlsurfaces == 0 && !wl_map_has_props && !wl_map_has_normals)
	{
		wl_deferred = 1;
		R_Printf (PRINT_DEVELOPER, "world lighting: shader style pages deferred (r_worldfast active)\n");
	}
	else
	{
		WL_Prepare (m);
	}
}

// the shader path for this frame? (the original cvars that select other lightmap paths keep their meaning)
static int WL_Mode (void)
{
	if (wl_deferred)
	{
		if (((r_worldshader && r_worldshader->value) || (!r_worldfast || !r_worldfast->value)) && rw_model)
		{
			wl_deferred = 0;
			WL_Prepare (rw_model);
		}
		else
			return 0;
	}
	if (!wl_ready || gl_lightmap->value || gl_saturatelighting->value || r_fullbright->value || gl_monolightmap->string[0] != '0' || !gl_dynamic->value)
		return 0;
	// chosen by the player, needed by this map's overlay or texture .props/normals, or active projected flashlight
	return (r_worldshader && r_worldshader->value) || (r_worldmodel && r_worldmodel->numovlsurfaces) || wl_map_has_props || wl_map_has_normals || (FL_ActiveCount () > 0);
}

qboolean RW_MapHasProps (void)
{
	return (wl_ready && (wl_map_has_props || wl_map_has_normals)) ? true : false;
}

// the map overlay is drawn while this holds (the world shader exists for the map and is selected this frame)
qboolean RW_OverlayPathOn (void)
{
	return wl_ready && !gl_lightmap->value && !gl_saturatelighting->value && !r_fullbright->value && gl_monolightmap->string[0] == '0' && gl_dynamic->value
		&& ((r_worldshader && r_worldshader->value) || (r_worldmodel && r_worldmodel->numovlsurfaces))
		&& rw_vbo.id && qglMTexCoord2fSGIS && qglClientActiveTextureARB;
}

qboolean RW_WorldShaderReady (void)
{
	return (wl_ready || wl_deferred) && rw_vbo.id;
}

// no changed style slot: the surface draws from the combined static page
qboolean RW_Plain (const msurface_t *surf)
{
	int		map;

	for (map = 0; map < MAXLIGHTMAPS && surf->styles[map] != 255; map++)
		if (r_newrefdef.lightstyles[surf->styles[map]].white != surf->cached_light[map])
			return false;
	return true;
}

// per surface: can the shader path take it? fills the four light indices
static qboolean WL_Lights (msurface_t *surf, byte idx[4])
{
	int		n = 0, i;

	idx[0] = idx[1] = idx[2] = idx[3] = 255;
	if (surf->dlightframe != r_framecount || !r_newrefdef.num_dlights)
		return true;
	if (RW_NoDlights (surf->texinfo))
		return true;		// R_AddDynamicLights skips these
	for (i = 0; i < r_newrefdef.num_dlights; i++)
	{
		if (!(surf->dlightbits & (1u << i)))
			continue;
		if (n == WL_MAXLIGHTS)
			return false;
		idx[n++] = (byte)i;
	}
	return true;
}

// Which surfaces the shader takes. The original draws three kinds of surface differently:
//  - plain: no dynamic light and no changed style slot -> the combined static page. Stays on the fixed-function path (batched as before), so
//    every frame region without dynamic lights or style changes is pixel-identical to the previous build.
//  - lit by a dynamic light, or whose first changed style slot is a switchable / constant style (0, 32..255): rebuilt on the CPU every frame
//    or per change. The shader takes these (raw style pages, per-pixel lights).
//  - whose first changed style slot is an animated style (1..31) and not lit: built into the shared dynamic lightmap block, whose texels
//    around the surface are not its own (dark edges on narrow surfaces). The shader samples the real atlas, so these stay on the
//    fixed-function path with the CPU lightmap to keep their picture.
static qboolean WL_TakesSurface (const msurface_t *surf)
{
	int		map;

	if (FL_ActiveCount () > 0)
	{
		if (rw_active != 1 || (r_fl_opt && r_fl_opt->value == 0.0f)
			|| FL_AnyAffectsPlane (surf->plane, (surf->flags & SURF_PLANEBACK) != 0))
			return true;
	}
	if (surf->dlightframe == r_framecount)
		return true;
	for (map = 0; map < MAXLIGHTMAPS && surf->styles[map] != 255; map++)
		if (r_newrefdef.lightstyles[surf->styles[map]].white != surf->cached_light[map])
			break;
	if (map == MAXLIGHTMAPS || surf->styles[map] == 255)
		return false;										// plain
	return surf->styles[map] >= 32 || surf->styles[map] == 0;
}

// a lightmapped surface takes the PROPS program when its texture's .props changed a value the shader holds (lighting rgb,
// specular / roughness, env), or made an opaque surface alpha-tested (alpha = mask)
static qboolean WL_PropsSurface (const rm_wmat_t *w)
{
	return (w->differs & RMW_D_SHADER) || ((w->differs & RMW_D_ALPHA) && w->alpha == RMW_ALPHA_MASK);
}

// the first WL_MAXLIGHTS lights of the surface (the PROPS program takes the surface with more lights too)
static void WL_LightsAny (msurface_t *surf, byte idx[4])
{
	int		n = 0, i;

	idx[0] = idx[1] = idx[2] = idx[3] = 255;
	if (surf->dlightframe != r_framecount || !r_newrefdef.num_dlights || RW_NoDlights (surf->texinfo))
		return;
	for (i = 0; i < r_newrefdef.num_dlights && n < WL_MAXLIGHTS; i++)
		if (surf->dlightbits & (1u << i))
			idx[n++] = (byte)i;
}

static int WL_SurfIsSingleStyle (const msurface_t *surf)
{
	if (!surf->samples)
		return 1;
	return (surf->styles[1] == 255 && surf->styles[2] == 255 && surf->styles[3] == 255) ? 1 : 0;
}

// take the surface into the shader path; false: the caller draws it the old way
qboolean WL_Queue (msurface_t *surf, image_t *image)
{
	rw_set_t	*set;
	byte		light_idx[4], *vert_idx;
	unsigned	slot;
	int			bucket, vertnum, single;
	int			lm_page = surf->lightmaptexturenum;

	if (!wl_on || surf->vbo_n <= 0 || lm_page <= 0 || lm_page >= wl_npages || (surf->flags & SURF_RECACHE))
		return false;
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);

	single = WL_SurfIsSingleStyle (surf);
	if (surf->texinfo->wmat->normal_image && WN_Enabled () && (WL_EnsureProgram (2, single) || (single && (single = 0, WL_EnsureProgram (2, 0)))))
	{
		set = &rw_wln[single];
		WL_LightsAny (surf, light_idx);
	}
	else if (WL_PropsSurface (surf->texinfo->wmat) && (WL_EnsureProgram (1, single) || (single && (single = 0, WL_EnsureProgram (1, 0)))))
	{
		set = &rw_wlp[single];
		WL_LightsAny (surf, light_idx);
	}
	else if (surf->flags & SURF_OVL_GPU)
	{
		// no CPU lightmap for it: the shader takes it whatever lights it has
		if (surf->dlightframe != r_framecount && RW_Plain (surf))
			return false;
		if (single && !wl_progs[0][1].ready)
			single = 0;
		set = &rw_wl[single];
		WL_LightsAny (surf, light_idx);
	}
	else
	{
		if (!WL_TakesSurface (surf) || !WL_Lights (surf, light_idx))
			return false;
		if (single && !wl_progs[0][1].ready)
			single = 0;
		set = &rw_wl[single];
	}

	// the surface's light indices, per vertex, queued for one streamed upload per flush
	vert_idx = wl_dshadow + (size_t)surf->vbo_first * 4;
	if (memcmp (vert_idx, light_idx, 4))
	{
		for (vertnum = 0; vertnum < surf->vbo_n; vertnum++)
			memcpy (vert_idx + vertnum * 4, light_idx, 4);
		wl_ddirty = 1;
	}
	// the bucket of (texture, lightmap page), found by open addressing
	slot = RW_HASHFN (image->texnum, lm_page);
	for (;;)
	{
		bucket = set->table[slot] - 1;
		if (bucket < 0 || (set->buckets[bucket].texnum == image->texnum && set->buckets[bucket].lmtex == lm_page))
			break;
		slot = (slot + 1) & RW_HASHMASK;
	}
	if (bucket < 0)
	{
		if (set->nbuckets == RW_MAXBUCKETS)
			return false;
		bucket = set->nbuckets++;
		set->buckets[bucket].texnum = image->texnum;
		set->buckets[bucket].lmtex = lm_page;
		set->buckets[bucket].head = set->buckets[bucket].tail = -1;
		set->buckets[bucket].nidx = 0;
		set->buckets[bucket].wm = surf->texinfo->wmat;
		set->table[slot] = (short)(bucket + 1);
	}

	// append the surface to the bucket's list
	if (set->nitems == set->itemcap)
	{
		set->itemcap = set->itemcap ? set->itemcap * 2 : 4096;
		set->items = (rw_item_t *)R_Realloc (set->items, set->itemcap * sizeof (rw_item_t), "WL_Queue");
	}
	set->items[set->nitems].surf = surf;
	set->items[set->nitems].next = -1;
	if (set->buckets[bucket].tail >= 0)
		set->items[set->buckets[bucket].tail].next = set->nitems;
	else
		set->buckets[bucket].head = set->nitems;
	set->buckets[bucket].tail = set->nitems;
	set->nitems++;
	set->buckets[bucket].nidx += (surf->vbo_n - 2) * 3;

	c_brush_polys++;
	PROF_COUNT (PROFC_WL_SURFS, 1);
	if (rw_active == 2)
		PROF_COUNT (PROFC_WL_ENT_SURFS, 1);
	return true;
}

/* ==================================================================================================================== */

static void WL_SetIdentityXform (void)
{
	wl_xform[0] = 1; wl_xform[1] = 0; wl_xform[2] = 0; wl_xform[3] = 0;
	wl_xform[4] = 0; wl_xform[5] = 1; wl_xform[6] = 0; wl_xform[7] = 0;
	wl_xform[8] = 0; wl_xform[9] = 0; wl_xform[10] = 1; wl_xform[11] = 0;
}

static void WL_SetBrushEntityXform (const entity_t *ent)
{
	if (!ent)
	{
		WL_SetIdentityXform ();
		return;
	}
	if (ent->angles[0] || ent->angles[1] || ent->angles[2])
	{
		vec3_t fwd, right, up, ang;
		VectorCopy (ent->angles, ang);
		AngleVectors (ang, fwd, right, up);
		wl_xform[0] = fwd[0]; wl_xform[1] = -right[0]; wl_xform[2] = up[0]; wl_xform[3] = ent->origin[0];
		wl_xform[4] = fwd[1]; wl_xform[5] = -right[1]; wl_xform[6] = up[1]; wl_xform[7] = ent->origin[1];
		wl_xform[8] = fwd[2]; wl_xform[9] = -right[2]; wl_xform[10] = up[2]; wl_xform[11] = ent->origin[2];
	}
	else
	{
		WL_SetIdentityXform ();
		wl_xform[3] = ent->origin[0];
		wl_xform[7] = ent->origin[1];
		wl_xform[11] = ent->origin[2];
	}
}

// start collecting: callers that draw through GL_RenderLightmappedPoly with the usual texture environment (REPLACE, MODULATE)
void RW_Begin (void)
{
	if (rw_vbo.id && qglMTexCoord2fSGIS && qglClientActiveTextureARB && !gl_lightmap->value && rw_surfaces == r_worldmodel->surfaces)
	{
		int s;

		WL_SetIdentityXform ();
		rw_active = 1;
		rw_old.nitems = 0;
		rw_old.nbuckets = 0;
		wl_on = WL_Mode ();
		for (s = 0; s < 2; s++)
		{
			rw_wl[s].nitems = rw_wl[s].nbuckets = 0;
			rw_wlp[s].nitems = rw_wlp[s].nbuckets = 0;
			rw_wln[s].nitems = rw_wln[s].nbuckets = 0;
		}
		rw_alpha_lit.nitems = 0;
		rw_alpha_lit.nbuckets = 0;
		rw_alpha_unlit.nitems = 0;
		rw_alpha_unlit.nbuckets = 0;
	}
}

// a brush entity (door, lift): collect through VBO (fixed-function or world shader)
void RW_BeginEntity (void)
{
	if (rw_vbo.id && qglMTexCoord2fSGIS && qglClientActiveTextureARB && !gl_lightmap->value && rw_surfaces == r_worldmodel->surfaces && !rw_active
		&& !(currententity->flags & RF_TRANSLUCENT) && !(currententity->renderfx2 & RF2_SURF_ALPHA))
	{
		int s;

		WL_SetBrushEntityXform (currententity);
		rw_active = 2;
		wl_on = WL_Mode ();
		rw_old.nitems = 0;
		rw_old.nbuckets = 0;
		for (s = 0; s < 2; s++)
		{
			rw_wl[s].nitems = rw_wl[s].nbuckets = 0;
			rw_wlp[s].nitems = rw_wlp[s].nbuckets = 0;
			rw_wln[s].nitems = rw_wln[s].nbuckets = 0;
		}
		rw_alpha_lit.nitems = 0;
		rw_alpha_lit.nbuckets = 0;
		rw_alpha_unlit.nitems = 0;
		rw_alpha_unlit.nbuckets = 0;
	}
}

static void RW_Draw (rw_set_t *S);
static void RW_DrawAlphaLit (rw_set_t *S);
static void RW_DrawAlphaUnlit (rw_set_t *S);

// empties the table: the used slots are found through the buckets
static void RW_Clear (rw_set_t *S)
{
	int		b;

	for (b = 0; b < S->nbuckets; b++)
	{
		unsigned	h = RW_HASHFN (S->buckets[b].texnum, S->buckets[b].lmtex);

		while (S->table[h] != b + 1)
			h = (h + 1) & RW_HASHMASK;
		S->table[h] = 0;
	}
	S->nbuckets = 0;
	S->nitems = 0;
}

static qboolean RW_AddToSet (rw_set_t *S, msurface_t *surf, int texnum, int lmtex, int flush_mode)
{
	unsigned	h;
	int			b;

	if (!rw_active || surf->vbo_n <= 0)
		return false;
	h = RW_HASHFN (texnum, lmtex);
	for (;;)
	{
		b = S->table[h] - 1;
		if (b < 0 || (S->buckets[b].texnum == texnum && S->buckets[b].lmtex == lmtex))
			break;
		h = (h + 1) & RW_HASHMASK;
	}
	if (b < 0)
	{
		if (S->nbuckets == RW_MAXBUCKETS)
		{
			if (flush_mode == 1)
				RW_DrawAlphaLit (S);
			else if (flush_mode == 2)
				RW_DrawAlphaUnlit (S);
			else
				RW_Draw (S);
			RW_Clear (S);
			h = RW_HASHFN (texnum, lmtex);
		}
		b = S->nbuckets++;
		S->buckets[b].texnum = texnum;
		S->buckets[b].lmtex = lmtex;
		S->buckets[b].head = S->buckets[b].tail = -1;
		S->buckets[b].nidx = 0;
		S->table[h] = b + 1;
	}
	if (S->nitems == S->itemcap)
	{
		S->itemcap = S->itemcap ? S->itemcap * 2 : 4096;
		S->items = (rw_item_t *)R_Realloc (S->items, S->itemcap * sizeof (rw_item_t), "RW_AddToSet");
	}
	S->items[S->nitems].surf = surf;
	S->items[S->nitems].next = -1;
	if (S->buckets[b].tail >= 0)
		S->items[S->buckets[b].tail].next = S->nitems;
	else
		S->buckets[b].head = S->nitems;
	S->buckets[b].tail = S->nitems;
	S->nitems++;
	S->buckets[b].nidx += (surf->vbo_n - 2) * 3;
	PROF_COUNT (PROFC_WORLD_BATCHED, 1);
	return true;
}

// takes the surface into its bucket; false: draw it the old way
qboolean RW_Add (msurface_t *surf, image_t *image, int lmtex)
{
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);
	return RW_AddToSet (&rw_old, surf, image->texnum, lmtex, 0);
}

qboolean RW_AddAlphaMask (msurface_t *surf, image_t *image, int lmtex)
{
	if (rw_active != 1)
		return false;
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);
	return RW_AddToSet (&rw_alpha_lit, surf, image->texnum, lmtex, 1);
}

qboolean RW_AddAlphaMaskUnlit (msurface_t *surf, image_t *image)
{
	if (rw_active != 1)
		return false;
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);
	return RW_AddToSet (&rw_alpha_unlit, surf, image->texnum, -1, 2);
}

// the material of a PROPS bucket (on = 1 before its draw, 0 after: the alpha test goes back to the engine's default)
static void WL_BucketProps (wl_prog_t *wpr, const rm_wmat_t *w, int on)
{
	float		env[4];
	image_t		*ei;

	if (!on)
	{
		if (w->alpha == RMW_ALPHA_MASK)
		{
			qglDisable (GL_ALPHA_TEST);
			qglAlphaFunc (GL_GREATER, 0.666f);
		}
		return;
	}
	GLP_Set3fv (&wpr->prog, wpr->u_rgb, w->rgb);
	ei = w->env == 2 ? w->env_image : w->env == 1 ? env_refl_image : NULL;
	if (glcaps.max_texture_image_units < 6)
		ei = NULL;
	env[0] = (ei && (w->differs & RMW_D_ENV)) ? w->env_strength : 0;		// the environment term only where the .props asks for it
	env[1] = (w->spec && (w->differs & RMW_D_SPEC)) ? 1.0f : 0;
	{
		float	a = w->roughness < 0.05f ? 0.05f : w->roughness, n;

		a *= a;
		n = 2.0f / (a * a) - 2.0f;			// Blinn-Phong exponent of roughness^2 (as the models)
		env[2] = n < 2.0f ? 2.0f : n > 1024.0f ? 1024.0f : n;
	}
	env[3] = 0;
	GLP_Set4fv (&wpr->prog, wpr->u_env, env);
	if (env[0] > 0)
	{
		qglSelectTextureSGIS (gl_texture0 + 5);
		qglBindTexture (GL_TEXTURE_2D, ei->texnum);
		qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	}
	if (w->alpha == RMW_ALPHA_MASK)
	{
		qglEnable (GL_ALPHA_TEST);
		qglAlphaFunc (GL_GEQUAL, w->alpha_value);
	}
}

// the material of a PROPS_NORMAL bucket (on = 1 before its draw, 0 after)
static void WL_BucketNormProps (wl_prog_t *wpr, const rm_wmat_t *w, int on, const float *rgb_override, float alpha_mul, qboolean skip_alpha_test)
{
	float		env[4], nmean[4], nspec[4];
	float		rough, a, n;
	image_t		*ei;

	if (!on)
	{
		if (!skip_alpha_test && w->alpha == RMW_ALPHA_MASK)
		{
			qglDisable (GL_ALPHA_TEST);
			qglAlphaFunc (GL_GREATER, 0.666f);
		}
		return;
	}
	GLP_Set3fv (&wpr->prog, wpr->u_rgb, rgb_override ? rgb_override : w->rgb);
	ei = w->env == 2 ? w->env_image : w->env == 1 ? env_refl_image : NULL;
	if (glcaps.max_texture_image_units < 6)
		ei = NULL;
	env[0] = (ei && (w->differs & RMW_D_ENV)) ? w->env_strength : 0.0f;
	env[1] = (w->spec && (w->differs & RMW_D_SPEC)) ? 1.0f : 0.0f;
	rough = w->roughness_set ? w->roughness : 0.35f;
	if (rough < 0.05f)
		rough = 0.05f;
	a = rough * rough;
	n = 2.0f / (a * a) - 2.0f;
	env[2] = n < 2.0f ? 2.0f : (n > 1024.0f ? 1024.0f : n);
	env[3] = alpha_mul;
	GLP_Set4fv (&wpr->prog, wpr->u_env, env);

	nmean[0] = w->normal_mean[0];
	nmean[1] = w->normal_mean[1];
	nmean[2] = w->normal_mean[2];
	nmean[3] = w->relief_direct;
	GLP_Set4fv (&wpr->prog, wpr->u_nrm_mean, nmean);

	nspec[0] = w->relief_spec[0];
	nspec[1] = w->relief_spec[1];
	nspec[2] = w->relief_spec[2];
	nspec[3] = a * a;
	GLP_Set4fv (&wpr->prog, wpr->u_nrm_spec, nspec);

	if (env[0] > 0.0f)
	{
		qglSelectTextureSGIS (gl_texture0 + 5);
		qglBindTexture (GL_TEXTURE_2D, ei->texnum);
	}
	if (w->normal_image)
	{
		qglSelectTextureSGIS (gl_texture0 + 8);
		qglBindTexture (GL_TEXTURE_2D, w->normal_image->texnum);
	}
	qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);

	if (!skip_alpha_test && w->alpha == RMW_ALPHA_MASK)
	{
		qglEnable (GL_ALPHA_TEST);
		qglAlphaFunc (GL_GEQUAL, w->alpha_value);
	}
}

// writes the buckets as index streams and draws them; wl: through the world shader (state set up by the caller), 2 = PROPS, 3 = PROPS_NORMAL
static void RW_DrawSet (rw_set_t *S, int wl, int single)
{
	int			b, group_first, off;
	wl_prog_t	*wpr = (wl > 0) ? &wl_progs[wl - 1][single] : NULL;

	if (!S->nbuckets)
		return;
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, rw_ibo.id);

	for (group_first = 0; group_first < S->nbuckets; )
	{
		int			group_last = group_first, bytes = 0, k;
		unsigned	*idx;

		// as many buckets as fit the stream buffer in one allocation
		while (group_last < S->nbuckets && bytes + S->buckets[group_last].nidx * 4 <= rw_ibo_bytes / 2)
			bytes += S->buckets[group_last++].nidx * 4;
		if (group_last == group_first)
			group_last++, bytes = S->buckets[group_first].nidx * 4;		// one bucket alone: larger than half the buffer
		if (bytes > rw_ibo_bytes)
			break;
		idx = (unsigned *)GLB_StreamAlloc (&rw_ibo, bytes, 4, &off);
		if (!idx)
			break;
		k = 0;
		for (b = group_first; b < group_last; b++)
		{
			int		it;

			S->buckets[b].first = k;
			for (it = S->buckets[b].head; it >= 0; it = S->items[it].next)
			{
				const msurface_t	*s = S->items[it].surf;
				int					base = s->vbo_first, n = s->vbo_n, j;

				for (j = 1; j < n - 1; j++)
				{
					idx[k++] = base;
					idx[k++] = base + j;
					idx[k++] = base + j + 1;
				}
			}
		}
		GLB_StreamCommit (&rw_ibo);
		for (b = group_first; b < group_last; b++)
		{
			if (wl == 2)
				WL_BucketProps (wpr, S->buckets[b].wm, 1);
			else if (wl == 3)
				WL_BucketNormProps (wpr, S->buckets[b].wm, 1, NULL, 1.0f, false);
			if (wl)
			{
				int		pg = S->buckets[b].lmtex;

				GL_MBind (GL_TEXTURE0_SGIS, S->buckets[b].texnum);
				GL_MBind (GL_TEXTURE1_SGIS, wl_slot_tex[pg][0]);
				if (!single)
				{
					int kk;

					for (kk = 1; kk < 4; kk++)
					{
						qglSelectTextureSGIS (gl_texture0 + 1 + kk);
						qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[pg][kk]);
					}
					qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
				}
			}
			else
			{
				if (S->buckets[b].lmtex >= 0)
				{
					GL_MBind (GL_TEXTURE0_SGIS, S->buckets[b].texnum);
					GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum(S->buckets[b].lmtex));
				}
				else
				{
					GL_Bind (S->buckets[b].texnum);
				}
			}
			qglDrawElements (GL_TRIANGLES, S->buckets[b].nidx, GL_UNSIGNED_INT, (const void *)(size_t)(off + S->buckets[b].first * 4));
			PROF_COUNT (PROFC_WORLD_DRAWS, 1);
			PROF_COUNT (PROFC_WORLD_TRIS, S->buckets[b].nidx / 3);
			if (wl == 2)
				WL_BucketProps (wpr, S->buckets[b].wm, 0);
			else if (wl == 3)
				WL_BucketNormProps (wpr, S->buckets[b].wm, 0, NULL, 1.0f, false);
		}
		group_first = group_last;
	}
}

static void RW_Draw (rw_set_t *S)
{
	if (!S->nbuckets)
		return;
	GLV_BindBuffer (GLC_ARRAY_BUFFER, rw_vbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 28, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)12);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)20);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	RW_DrawSet (S, 0, 0);
	// back to what the immediate-mode code expects: no arrays, no buffers
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);			// unit 1
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
}

#ifndef GL_COMBINE
#define GL_COMBINE			0x8570
#endif
#ifndef GL_COMBINE_RGB
#define GL_COMBINE_RGB		0x8571
#endif
#ifndef GL_COMBINE_ALPHA
#define GL_COMBINE_ALPHA	0x8572
#endif
#ifndef GL_SOURCE0_RGB
#define GL_SOURCE0_RGB		0x8580
#endif
#ifndef GL_SOURCE1_RGB
#define GL_SOURCE1_RGB		0x8581
#endif
#ifndef GL_SOURCE0_ALPHA
#define GL_SOURCE0_ALPHA	0x8588
#endif
#ifndef GL_OPERAND0_RGB
#define GL_OPERAND0_RGB		0x8590
#endif
#ifndef GL_OPERAND1_RGB
#define GL_OPERAND1_RGB		0x8591
#endif
#ifndef GL_OPERAND0_ALPHA
#define GL_OPERAND0_ALPHA	0x8598
#endif
#ifndef GL_PREVIOUS
#define GL_PREVIOUS			0x8578
#endif

static void RW_DrawAlphaLit (rw_set_t *S)
{
	qboolean	fl_sh = false;
	const float	tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

	if (!S->nbuckets)
		return;
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (GL_MODULATE);
	GL_SelectTexture (GL_TEXTURE1_SGIS);
	if (gl_lightmap->value)
		GL_TexEnv (GL_REPLACE);
	else if (LM_InternalFormat () == 4 || LM_InternalFormat () == GL_INTENSITY8)
	{
		GL_TexEnv (GL_COMBINE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB, gl_saturatelighting->value ? GL_ADD : GL_MODULATE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PREVIOUS);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
		qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
	}
	else
		GL_TexEnv (gl_saturatelighting->value ? GL_ADD : GL_MODULATE);

	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglEnable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
	qglDepthMask (1);
	qglEnable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.60f);

	if (!gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
		fl_sh = FL_BeginSurfShader (1, 0.60f, 0, 1.0f, tint, NULL);

	RW_Draw (S);

	if (fl_sh)
		FL_EndSurfShader ();

	qglDisable (GL_ALPHA_TEST);
	qglDisable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (GL_REPLACE);
	GL_SelectTexture (GL_TEXTURE1_SGIS);
	GL_TexEnv (GL_MODULATE);
}

static void RW_DrawAlphaUnlit (rw_set_t *S)
{
	qboolean	fl_sh = false;
	float		tint[4];

	if (!S->nbuckets)
		return;
	tint[0] = tint[1] = tint[2] = gl_state.inverse_intensity;
	tint[3] = 1.0f;
	GL_EnableMultitexture (false);
	GL_TexEnv (GL_MODULATE);
	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglEnable (GL_BLEND);
	qglColor4f (gl_state.inverse_intensity, gl_state.inverse_intensity, gl_state.inverse_intensity, 1.0f);
	qglDepthMask (1);
	qglEnable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.60f);

	if (!gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
		fl_sh = FL_BeginSurfShader (0, 0.60f, 0, 1.0f, tint, NULL);

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rw_vbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 28, (const void *)0);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)12);
	RW_DrawSet (S, 0, 0);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);

	if (fl_sh)
		FL_EndSurfShader ();

	qglDisable (GL_ALPHA_TEST);
	qglDisable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
	GL_EnableMultitexture (true);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (GL_REPLACE);
	GL_SelectTexture (GL_TEXTURE1_SGIS);
	GL_TexEnv (GL_MODULATE);
}

// the frame's dynamic lights as the shader reads them: origins in the space of the surfaces drawn (a brush entity's own space, see
// R_DlightOrigin), radius, colour and the sign flag
static void WL_LightArrays (float *dl, float *dc)
{
	int		i;

	memset (dl, 0, MAX_DLIGHTS * 4 * sizeof (float));
	memset (dc, 0, MAX_DLIGHTS * 4 * sizeof (float));
	for (i = 0; i < r_newrefdef.num_dlights; i++)
	{
		const dlight_t	*l = &r_newrefdef.dlights[i];

		R_DlightOrigin (l, &dl[i * 4]);
		dl[i * 4 + 3] = l->intensity;
		dc[i * 4 + 0] = l->color[0];
		dc[i * 4 + 1] = l->color[1];
		dc[i * 4 + 2] = l->color[2];
		dc[i * 4 + 3] = (l->color[0] < 0 || l->color[1] < 0 || l->color[2] < 0) ? 1.0f : 0.0f;
	}
}

// the style table holds for the whole frame, the light arrays for the frame and the brush entity (or the world) drawn
static void WL_FrameUniformsFor (wl_prog_t *wpr)
{
	float		dl[MAX_DLIGHTS * 4], dc[MAX_DLIGHTS * 4];

	if (wl_ls_frame != r_framecount)
	{
		int					i;
		const lightstyle_t	*ls = r_newrefdef.lightstyles;

		for (i = 0; i < 256; i++)
		{
			wl_ls[i * 3 + 0] = ls[i].rgb[0] * gl_modulate->value;
			wl_ls[i * 3 + 1] = ls[i].rgb[1] * gl_modulate->value;
			wl_ls[i * 3 + 2] = ls[i].rgb[2] * gl_modulate->value;
		}
		wl_ls[254 * 3 + 0] = wl_ls[254 * 3 + 1] = wl_ls[254 * 3 + 2] = 1.0f;		// fullbright surface without lightmap data
		wl_ls_frame = r_framecount;
	}
	if (wpr->uniform_frame == r_framecount && wpr->uniform_ent == r_dlight_ent)
		return;
	GLP_Use (&wpr->prog);
	if (wpr->uniform_frame != r_framecount)
		GLP_Set3fvN (&wpr->prog, wpr->u_ls, 256, wl_ls);
	wpr->uniform_frame = r_framecount;
	wpr->uniform_ent = r_dlight_ent;
	WL_LightArrays (dl, dc);
	GLP_Set4fvN (&wpr->prog, wpr->u_dl, MAX_DLIGHTS, dl);
	GLP_Set4fvN (&wpr->prog, wpr->u_dc, MAX_DLIGHTS, dc);
}

static void WL_Draw (int mode, int single)
{
	rw_set_t	*S = (mode == 2) ? &rw_wln[single] : (mode == 1 ? &rw_wlp[single] : &rw_wl[single]);
	wl_prog_t	*wpr = &wl_progs[mode][single];
	glprog_t	*pr = &wpr->prog;

	if (!S->nbuckets || !wpr->ready)
		return;
	PROF_BEGIN (PROF_WLFLUSH);
	if (mode == 2)
	{
		int			palette[WN_FRAME_LIGHTS];
		signed char	map_to_slot[WN_MAX_MAP_LIGHTS];
		float		slpos[WN_FRAME_LIGHTS * 4], slcol[WN_FRAME_LIGHTS * 4];
		float		sldir[WN_FRAME_LIGHTS * 4], sloff[WN_FRAME_LIGHTS];
		int			n_pal = 0, total_lights = WN_MapLightCount (), i, k, v;
		int			keep_frame = (rw_active == 2 || wl_norm_world_frame == r_framecount) ? 1 : 0;
		const msurface_t *base_surfs = r_worldmodel ? r_worldmodel->surfaces : NULL;

		if (S->nitems > wl_sptr_cap)
		{
			wl_sptr_cap = S->nitems + 256;
			wl_sptr_buf = (const short **)R_Realloc ((void *)wl_sptr_buf, (size_t)wl_sptr_cap * sizeof (const short *), "WL_NormPtrs");
			wl_sweight_buf = (unsigned int *)R_Realloc (wl_sweight_buf, (size_t)wl_sptr_cap * sizeof (unsigned int), "WL_NormWeights");
		}
		for (i = 0; i < S->nitems; i++)
		{
			const msurface_t *surf = S->items[i].surf;
			int sidx = base_surfs ? (int)(surf - base_surfs) : -1;
			unsigned int wt = 1u;

			wl_sptr_buf[i] = WN_SurfaceLights (sidx);
			if (surf->polys && surf->polys->numverts > 0)
			{
				const float *v0 = surf->polys->verts[0];
				float wx = wl_xform[0] * v0[0] + wl_xform[1] * v0[1] + wl_xform[2] * v0[2] + wl_xform[3];
				float wy = wl_xform[4] * v0[0] + wl_xform[5] * v0[1] + wl_xform[6] * v0[2] + wl_xform[7];
				float wz = wl_xform[8] * v0[0] + wl_xform[9] * v0[1] + wl_xform[10] * v0[2] + wl_xform[11];
				float dx = wx - r_origin[0], dy = wy - r_origin[1], dz = wz - r_origin[2];
				float d2 = dx * dx + dy * dy + dz * dz;
				float fwd = dx * vpn[0] + dy * vpn[1] + dz * vpn[2];

				if (fwd > -192.0f)
				{
					if (d2 < 384.0f * 384.0f)
						wt = 64u;
					else if (d2 < 768.0f * 768.0f)
						wt = 20u;
					else if (d2 < 1536.0f * 1536.0f)
						wt = 6u;
					else
						wt = 2u;
				}
			}
			wl_sweight_buf[i] = wt;
		}
		if (total_lights > WN_MAX_MAP_LIGHTS)
			total_lights = WN_MAX_MAP_LIGHTS;
		if (total_lights > 0)
			n_pal = WN_BuildStableLightPalette (wl_sptr_buf, wl_sweight_buf, S->nitems, WN_SURF_LIGHTS, total_lights,
				keep_frame, palette, WN_FRAME_LIGHTS, map_to_slot);
		if (rw_active == 1)
			wl_norm_world_frame = r_framecount;

		for (i = 0; i < S->nitems; i++)
		{
			const msurface_t *surf = S->items[i].surf;
			const short *sl = wl_sptr_buf[i];
			byte s_idx[4] = { 255, 255, 255, 255 };
			byte *dst = wl_sshadow + (size_t)surf->vbo_first * 4;
			int out_n = 0;

			if (sl && total_lights > 0)
			{
				for (k = 0; k < WN_SURF_LIGHTS && out_n < 4; k++)
				{
					int lid = sl[k];
					if (lid >= 0 && lid < total_lights && map_to_slot[lid] >= 0)
						s_idx[out_n++] = (byte)map_to_slot[lid];
				}
			}
			if (memcmp (dst, s_idx, 4))
			{
				for (v = 0; v < surf->vbo_n; v++)
					memcpy (dst + v * 4, s_idx, 4);
				wl_sdirty = 1;
			}
		}

		WN_FillLightUniforms (palette, n_pal, WN_FRAME_LIGHTS, slpos, slcol, sldir, sloff);

		WL_FrameUniformsFor (wpr);
		GLP_Use (pr);
		GLP_Set1i (pr, wpr->u_tex, 0);
		GLP_Set1i (pr, wpr->u_lm[0], 1);
		if (!single)
		{
			GLP_Set1i (pr, wpr->u_lm[1], 2);
			GLP_Set1i (pr, wpr->u_lm[2], 3);
			GLP_Set1i (pr, wpr->u_lm[3], 4);
		}
		GLP_Set1i (pr, wpr->u_envtex, 5);
		GLP_Set1i (pr, wpr->u_nrmtex, 8);
		GLP_Set1f (pr, wpr->u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set3fv (pr, wpr->u_eye, R_ModelOrg ());
		GLP_Set3fv (pr, wpr->u_weye, r_newrefdef.vieworg);
		GLP_Set4fvN (pr, wpr->u_xform, 3, wl_xform);
		GLP_Set4fvN (pr, wpr->u_slpos, WN_FRAME_LIGHTS, slpos);
		GLP_Set4fvN (pr, wpr->u_slcol, WN_FRAME_LIGHTS, slcol);
		GLP_Set4fvN (pr, wpr->u_sldir, WN_FRAME_LIGHTS, sldir);
		GLP_Set1fv (pr, wpr->u_sloff, WN_FRAME_LIGHTS, sloff);
		FL_ApplyUniforms (pr, &wpr->fl, 1);
	}
	else if (mode == 1)
	{
		WL_FrameUniformsFor (wpr);
		GLP_Use (pr);
		GLP_Set1i (pr, wpr->u_tex, 0);
		GLP_Set1i (pr, wpr->u_lm[0], 1);
		if (!single)
		{
			GLP_Set1i (pr, wpr->u_lm[1], 2);
			GLP_Set1i (pr, wpr->u_lm[2], 3);
			GLP_Set1i (pr, wpr->u_lm[3], 4);
		}
		GLP_Set1i (pr, wpr->u_envtex, 5);
		GLP_Set1f (pr, wpr->u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set3fv (pr, wpr->u_eye, R_ModelOrg ());
		GLP_Set4fvN (pr, wpr->u_xform, 3, wl_xform);
		FL_ApplyUniforms (pr, &wpr->fl, 1);
	}
	else
	{
		WL_FrameUniformsFor (wpr);
		GLP_Use (pr);
		GLP_Set1i (pr, wpr->u_tex, 0);
		GLP_Set1i (pr, wpr->u_lm[0], 1);
		if (!single)
		{
			GLP_Set1i (pr, wpr->u_lm[1], 2);
			GLP_Set1i (pr, wpr->u_lm[2], 3);
			GLP_Set1i (pr, wpr->u_lm[3], 4);
		}
		GLP_Set1f (pr, wpr->u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set4fvN (pr, wpr->u_xform, 3, wl_xform);
		FL_ApplyUniforms (pr, &wpr->fl, 1);
	}

	GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_vbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, WL_STRIDE, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, WL_STRIDE, (const void *)12);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, WL_STRIDE, (const void *)20);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglVertexAttribPointer (WL_A_STYLES, 4, GL_UNSIGNED_BYTE, GL_FALSE, WL_STRIDE, (const void *)28);
	qglEnableVertexAttribArray (WL_A_STYLES);
	qglVertexAttribPointer (WL_A_VEC0, 3, GL_FLOAT, GL_FALSE, WL_STRIDE, (const void *)32);
	qglEnableVertexAttribArray (WL_A_VEC0);
	qglVertexAttribPointer (WL_A_VEC1, 3, GL_FLOAT, GL_FALSE, WL_STRIDE, (const void *)44);
	qglEnableVertexAttribArray (WL_A_VEC1);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_dvbo);
	if (wl_ddirty)
	{
		qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, NULL, GLC_STREAM_DRAW);
		qglBufferSubData (GLC_ARRAY_BUFFER, 0, (glc_sizeiptr)rw_nverts * 4, wl_dshadow);
		wl_ddirty = 0;
	}
	qglVertexAttribPointer (WL_A_DLI, 4, GL_UNSIGNED_BYTE, GL_FALSE, 4, (const void *)0);
	qglEnableVertexAttribArray (WL_A_DLI);

	if (mode == 2)
	{
		GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_svbo);
		if (wl_sdirty)
		{
			qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, NULL, GLC_STREAM_DRAW);
			qglBufferSubData (GLC_ARRAY_BUFFER, 0, (glc_sizeiptr)rw_nverts * 4, wl_sshadow);
			wl_sdirty = 0;
		}
		qglVertexAttribPointer (WL_A_SLI, 4, GL_UNSIGNED_BYTE, GL_FALSE, 4, (const void *)0);
		qglEnableVertexAttribArray (WL_A_SLI);
	}

	RW_DrawSet (S, mode == 2 ? 3 : (mode == 1 ? 2 : 1), single);

	if (mode == 2)
		qglDisableVertexAttribArray (WL_A_SLI);
	qglDisableVertexAttribArray (WL_A_DLI);
	qglDisableVertexAttribArray (WL_A_VEC1);
	qglDisableVertexAttribArray (WL_A_VEC0);
	qglDisableVertexAttribArray (WL_A_STYLES);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);			// unit 1
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLP_Use (NULL);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLV_Invalidate ();
	PROF_END (PROF_WLFLUSH);
}

void RW_Flush (void)
{
	if (!rw_active)
		return;
	if (wl_on)
	{
		int s;

		for (s = 1; s >= 0; s--)
		{
			if (rw_wl[s].nbuckets)
			{
				WL_Draw (0, s);
				RW_Clear (&rw_wl[s]);
			}
		}
		for (s = 1; s >= 0; s--)
		{
			if (rw_wlp[s].nbuckets)
			{
				WL_Draw (1, s);
				RW_Clear (&rw_wlp[s]);
			}
		}
		for (s = 1; s >= 0; s--)
		{
			if (rw_wln[s].nbuckets)
			{
				WL_Draw (2, s);
				RW_Clear (&rw_wln[s]);
			}
		}
	}
	if (rw_old.nbuckets)
	{
		qboolean fl_sh = false;
		if (!gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
		{
			const float tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			fl_sh = FL_BeginSurfShader (1, 0.0f, 0, 0.0f, tint, rw_active == 2 ? currententity : NULL);
		}
		RW_Draw (&rw_old);
		if (fl_sh)
			FL_EndSurfShader ();
	}
	RW_Clear (&rw_old);
	rw_active = 0;
	wl_on = 0;
}

void RW_FlushAlpha (void)
{
	if (!rw_alpha_lit.nbuckets && !rw_alpha_unlit.nbuckets)
		return;
	if (!rw_vbo.id || !qglMTexCoord2fSGIS || !qglClientActiveTextureARB)
	{
		RW_Clear (&rw_alpha_lit);
		RW_Clear (&rw_alpha_unlit);
		return;
	}
	GL_EnableMultitexture (true);
	RW_DrawAlphaLit (&rw_alpha_lit);
	RW_Clear (&rw_alpha_lit);
	RW_DrawAlphaUnlit (&rw_alpha_unlit);
	RW_Clear (&rw_alpha_unlit);
	GL_EnableMultitexture (false);
}

/* Lit translucent or alpha-masked normal-mapped world/bmodel surface (R_DrawAlphaSurface). */
qboolean RW_DrawAlphaNormalSurface (msurface_t *surf, image_t *image, const float tint[4], qboolean alpha_tested, const entity_t *ent)
{
	const rm_wmat_t	*w;
	const short		*sl;
	wl_prog_t		*wpr;
	float			xform[12], eye_loc[3];
	float			slpos[WN_FRAME_LIGHTS * 4], slcol[WN_FRAME_LIGHTS * 4];
	float			sldir[WN_FRAME_LIGHTS * 4], sloff[WN_FRAME_LIGHTS];
	int				palette[WN_FRAME_LIGHTS], pcnt = 0;
	byte			d_idx[4], s_idx[4] = { 255, 255, 255, 255 };
	byte			*ddst, *sdst;
	int				lm_page, sidx, k, v, ntris, single, ibo_off = 0;
	qboolean		used_ibo = false;
	unsigned		fan_stack[192], *fan_idx = fan_stack;

	if (!WN_Enabled () || !wl_ready || gl_lightmap->value || gl_saturatelighting->value || r_fullbright->value || gl_monolightmap->string[0] != '0' || !gl_dynamic->value)
		return false;
	if (!surf || !image || surf->vbo_n < 3 || (surf->flags & SURF_RECACHE))
		return false;
	single = WL_SurfIsSingleStyle (surf);
	if (!WL_EnsureProgram (2, single))
	{
		if (!single || !WL_EnsureProgram (2, 0))
			return false;
		single = 0;
	}
	wpr = &wl_progs[2][single];
	lm_page = surf->lightmaptexturenum;
	if (lm_page <= 0 || lm_page >= wl_npages)
		return false;
	w = surf->texinfo ? surf->texinfo->wmat : NULL;
	if (!w || !w->normal_image)
		return false;

	WL_LightsAny (surf, d_idx);
	ddst = wl_dshadow + (size_t)surf->vbo_first * 4;
	if (memcmp (ddst, d_idx, 4))
	{
		for (v = 0; v < surf->vbo_n; v++)
			memcpy (ddst + v * 4, d_idx, 4);
		GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_dvbo);
		qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, NULL, GLC_STREAM_DRAW);
		qglBufferSubData (GLC_ARRAY_BUFFER, 0, (glc_sizeiptr)rw_nverts * 4, wl_dshadow);
		wl_ddirty = 0;
	}

	sidx = (r_worldmodel && r_worldmodel->surfaces) ? (int)(surf - r_worldmodel->surfaces) : -1;
	sl = WN_SurfaceLights (sidx);
	WN_ResolveSurfaceSlots (sl, palette, &pcnt, s_idx);
	sdst = wl_sshadow + (size_t)surf->vbo_first * 4;
	if (memcmp (sdst, s_idx, 4))
	{
		for (v = 0; v < surf->vbo_n; v++)
			memcpy (sdst + v * 4, s_idx, 4);
		GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_svbo);
		qglBufferData (GLC_ARRAY_BUFFER, (glc_sizeiptr)rw_nverts * 4, NULL, GLC_STREAM_DRAW);
		qglBufferSubData (GLC_ARRAY_BUFFER, 0, (glc_sizeiptr)rw_nverts * 4, wl_sshadow);
		wl_sdirty = 0;
	}

	WN_FillLightUniforms (palette, pcnt, WN_FRAME_LIGHTS, slpos, slcol, sldir, sloff);
	FL_BuildBrushXform (ent, xform);
	if (ent)
		R_BrushEntitySpace (ent, r_newrefdef.vieworg, eye_loc);
	else
		VectorCopy (r_newrefdef.vieworg, eye_loc);

	WL_FrameUniformsFor (wpr);
	GLP_Use (&wpr->prog);
	GLP_Set1i (&wpr->prog, wpr->u_tex, 0);
	GLP_Set1i (&wpr->prog, wpr->u_lm[0], 1);
	if (!single)
	{
		GLP_Set1i (&wpr->prog, wpr->u_lm[1], 2);
		GLP_Set1i (&wpr->prog, wpr->u_lm[2], 3);
		GLP_Set1i (&wpr->prog, wpr->u_lm[3], 4);
	}
	GLP_Set1i (&wpr->prog, wpr->u_envtex, 5);
	GLP_Set1i (&wpr->prog, wpr->u_nrmtex, 8);
	GLP_Set1f (&wpr->prog, wpr->u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set3fv (&wpr->prog, wpr->u_eye, eye_loc);
	GLP_Set3fv (&wpr->prog, wpr->u_weye, r_newrefdef.vieworg);
	GLP_Set4fvN (&wpr->prog, wpr->u_xform, 3, xform);
	GLP_Set4fvN (&wpr->prog, wpr->u_slpos, WN_FRAME_LIGHTS, slpos);
	GLP_Set4fvN (&wpr->prog, wpr->u_slcol, WN_FRAME_LIGHTS, slcol);
	GLP_Set4fvN (&wpr->prog, wpr->u_sldir, WN_FRAME_LIGHTS, sldir);
	GLP_Set1fv (&wpr->prog, wpr->u_sloff, WN_FRAME_LIGHTS, sloff);
	FL_ApplyUniforms (&wpr->prog, &wpr->fl, 1);

	WL_BucketNormProps (wpr, w, 1, tint, alpha_tested ? 1.0f : tint[3], true);

	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	if (surf->flags & SURF_CLAMP_T)
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
	GL_MBind (GL_TEXTURE1_SGIS, wl_slot_tex[lm_page][0]);
	if (!single)
	{
		for (k = 1; k < 4; k++)
		{
			qglSelectTextureSGIS (gl_texture0 + 1 + k);
			qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[lm_page][k]);
		}
		qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	}

	ntris = surf->vbo_n - 2;
	if (rw_ibo.id && ntris * 12 <= rw_ibo_bytes / 2)
	{
		unsigned *dst_idx = (unsigned *)GLB_StreamAlloc (&rw_ibo, ntris * 12, 4, &ibo_off);
		if (dst_idx)
		{
			for (v = 0; v < ntris; v++)
			{
				dst_idx[v * 3 + 0] = (unsigned)surf->vbo_first;
				dst_idx[v * 3 + 1] = (unsigned)(surf->vbo_first + v + 1);
				dst_idx[v * 3 + 2] = (unsigned)(surf->vbo_first + v + 2);
			}
			GLB_StreamCommit (&rw_ibo);
			used_ibo = true;
		}
	}
	if (!used_ibo)
	{
		if (ntris * 3 > (int)(sizeof (fan_stack) / sizeof (fan_stack[0])))
			fan_idx = (unsigned *)R_Malloc ((size_t)ntris * 3 * sizeof (unsigned), "RW_AlphaNormIdx");
		for (v = 0; v < ntris; v++)
		{
			fan_idx[v * 3 + 0] = (unsigned)surf->vbo_first;
			fan_idx[v * 3 + 1] = (unsigned)(surf->vbo_first + v + 1);
			fan_idx[v * 3 + 2] = (unsigned)(surf->vbo_first + v + 2);
		}
	}

	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, used_ibo ? rw_ibo.id : 0);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_vbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, WL_STRIDE, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, WL_STRIDE, (const void *)12);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, WL_STRIDE, (const void *)20);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglVertexAttribPointer (WL_A_STYLES, 4, GL_UNSIGNED_BYTE, GL_FALSE, WL_STRIDE, (const void *)28);
	qglEnableVertexAttribArray (WL_A_STYLES);
	qglVertexAttribPointer (WL_A_VEC0, 3, GL_FLOAT, GL_FALSE, WL_STRIDE, (const void *)32);
	qglEnableVertexAttribArray (WL_A_VEC0);
	qglVertexAttribPointer (WL_A_VEC1, 3, GL_FLOAT, GL_FALSE, WL_STRIDE, (const void *)44);
	qglEnableVertexAttribArray (WL_A_VEC1);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_dvbo);
	qglVertexAttribPointer (WL_A_DLI, 4, GL_UNSIGNED_BYTE, GL_FALSE, 4, (const void *)0);
	qglEnableVertexAttribArray (WL_A_DLI);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, wl_svbo);
	qglVertexAttribPointer (WL_A_SLI, 4, GL_UNSIGNED_BYTE, GL_FALSE, 4, (const void *)0);
	qglEnableVertexAttribArray (WL_A_SLI);

	qglDrawElements (GL_TRIANGLES, ntris * 3, GL_UNSIGNED_INT, used_ibo ? (const void *)(size_t)ibo_off : (const void *)fan_idx);

	qglDisableVertexAttribArray (WL_A_SLI);
	qglDisableVertexAttribArray (WL_A_DLI);
	qglDisableVertexAttribArray (WL_A_VEC1);
	qglDisableVertexAttribArray (WL_A_VEC0);
	qglDisableVertexAttribArray (WL_A_STYLES);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLP_Use (NULL);
	GLV_Invalidate ();

	if (surf->flags & SURF_CLAMP_T)
	{
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	}
	if (fan_idx != fan_stack)
		free (fan_idx);

	c_brush_polys++;
	PROF_COUNT (PROFC_WORLD_TRIS, ntris);
	return true;
}

/* ---- Flashlight shadow-map depth pass helpers (static world + moving brush models) ---- */
static void RW_EnsureShadowIdx (int need)
{
	if (need <= rw_sh_idx_cap)
		return;
	rw_sh_idx_cap = rw_sh_idx_cap ? rw_sh_idx_cap * 2 : 16384;
	while (rw_sh_idx_cap < need)
		rw_sh_idx_cap *= 2;
	rw_sh_idx = (unsigned *)R_Realloc (rw_sh_idx, (size_t)rw_sh_idx_cap * sizeof(unsigned), "RW_ShadowIdx");
}

static void RW_AppendShadowSurf (msurface_t *surf, int *op_n, msurface_t ***al_list, int *al_n, int *al_cap)
{
	int flags;

	if (surf->vbo_n < 3)
		return;
	flags = surf->texinfo ? surf->texinfo->flags : 0;
	if (flags & (SURF_SKY | SURF_NODRAW | SURF_WARP))
		return;
	if (flags & SURF_ALPHA)
	{
		if (*al_n == *al_cap)
		{
			*al_cap = (*al_cap) ? (*al_cap) * 2 : 256;
			*al_list = (msurface_t **)R_Realloc (*al_list, (size_t)(*al_cap) * sizeof(msurface_t *), "RW_ShadowAlpha");
		}
		(*al_list)[(*al_n)++] = surf;
	}
	else if (flags & (SURF_TRANS33 | SURF_TRANS66))
	{
		return;
	}
	else
	{
		int v, need = *op_n + (surf->vbo_n - 2) * 3;
		RW_EnsureShadowIdx (need);
		for (v = 2; v < surf->vbo_n; v++)
		{
			rw_sh_idx[(*op_n)++] = (unsigned)surf->vbo_first;
			rw_sh_idx[(*op_n)++] = (unsigned)(surf->vbo_first + v - 1);
			rw_sh_idx[(*op_n)++] = (unsigned)(surf->vbo_first + v);
		}
	}
}

static void RW_CollectShadowNode (mnode_t *node, int *op_n, msurface_t ***al_list, int *al_n, int *al_cap)
{
	int c;
	msurface_t *surf;

	if (!node || node->contents == CONTENTS_SOLID)
		return;
	if (FL_CullBox (node->minmaxs, node->minmaxs + 3))
		return;

	if (node->contents != -1)
		return;

	RW_CollectShadowNode (node->children[0], op_n, al_list, al_n, al_cap);

	surf = r_worldmodel->surfaces + node->firstsurface;
	for (c = 0; c < node->numsurfaces; c++, surf++)
		RW_AppendShadowSurf (surf, op_n, al_list, al_n, al_cap);

	RW_CollectShadowNode (node->children[1], op_n, al_list, al_n, al_cap);
}

static void RW_CollectShadowPVS (const byte *pvs, int *op_n, msurface_t ***al_list, int *al_n, int *al_cap)
{
	int c, k, m, nclust = r_worldmodel->num_vis_clusters;

	if (r_worldmodel->numsurfaces > rw_sh_surf_vis_cap)
	{
		int newcap = r_worldmodel->numsurfaces;
		rw_sh_surf_vis = (int *)R_Realloc (rw_sh_surf_vis, (size_t)newcap * sizeof(int), "RW_ShSurfVis");
		memset (rw_sh_surf_vis + rw_sh_surf_vis_cap, 0, (size_t)(newcap - rw_sh_surf_vis_cap) * sizeof(int));
		rw_sh_surf_vis_cap = newcap;
	}
	if (++rw_sh_visframe <= 0)
	{
		memset (rw_sh_surf_vis, 0, (size_t)rw_sh_surf_vis_cap * sizeof(int));
		rw_sh_visframe = 1;
	}

	for (c = 0; c < nclust; c++)
	{
		int start, end;

		if (!(pvs[c >> 3] & (1 << (c & 7))))
			continue;
		start = r_worldmodel->cluster_leaf_offsets[c];
		end = r_worldmodel->cluster_leaf_offsets[c + 1];
		for (k = start; k < end; k++)
		{
			mleaf_t *leaf = &r_worldmodel->leafs[r_worldmodel->cluster_leafs[k]];

			if (FL_CullBox (leaf->minmaxs, leaf->minmaxs + 3))
				continue;
			for (m = 0; m < leaf->nummarksurfaces; m++)
			{
				msurface_t *surf = leaf->firstmarksurface[m];
				int sidx = (int)(surf - r_worldmodel->surfaces);

				if (sidx < 0 || sidx >= r_worldmodel->numsurfaces)
					continue;
				if (rw_sh_surf_vis[sidx] == rw_sh_visframe)
					continue;
				rw_sh_surf_vis[sidx] = rw_sh_visframe;
				RW_AppendShadowSurf (surf, op_n, al_list, al_n, al_cap);
			}
		}
	}
}

static void RW_DrawShadowIndices (int count)
{
	int			bytes = count * 4;
	int			off = 0;
	unsigned	*dst;

	if (rw_ibo.id && bytes > 0 && bytes <= rw_ibo_bytes / 2)
	{
		dst = (unsigned *)GLB_StreamAlloc (&rw_ibo, bytes, 4, &off);
		if (dst)
		{
			memcpy (dst, rw_sh_idx, (size_t)bytes);
			GLB_StreamCommit (&rw_ibo);
			GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, rw_ibo.id);
			qglDrawElements (GL_TRIANGLES, count, GL_UNSIGNED_INT, (const void *)(size_t)off);
			GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
			return;
		}
	}
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	qglDrawElements (GL_TRIANGLES, count, GL_UNSIGNED_INT, rw_sh_idx);
}

void RW_DrawShadowDepth (void)
{
	const byte	*fl_pvs;
	int			op_n = 0, al_n = 0, i;

	if (!rw_vbo.id || !r_worldmodel || rw_surfaces != r_worldmodel->surfaces)
		return;

	fl_pvs = (!r_fl_opt || r_fl_opt->value != 0.0f) ? FL_CullPVS () : NULL;
	if (fl_pvs && r_worldmodel->cluster_leaf_offsets && r_worldmodel->cluster_leafs && r_worldmodel->num_vis_clusters > 0)
		RW_CollectShadowPVS (fl_pvs, &op_n, &rw_sh_al_list, &al_n, &rw_sh_al_cap);
	else
		RW_CollectShadowNode (r_worldmodel->nodes, &op_n, &rw_sh_al_list, &al_n, &rw_sh_al_cap);
	if (op_n == 0 && al_n == 0)
		return;

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rw_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 28, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)12);

	if (op_n > 0)
	{
		FL_UseDepthShader (0);
		RW_DrawShadowIndices (op_n);
	}

	if (al_n > 0)
	{
		FL_UseDepthShader (1);
		qglDisable (GL_CULL_FACE);
		for (i = 0; i < al_n; i++)
		{
			msurface_t *s = rw_sh_al_list[i];
			int v, n = 0;
			if (!s->texinfo || !s->texinfo->image)
				continue;
			RW_EnsureShadowIdx ((s->vbo_n - 2) * 3);
			for (v = 2; v < s->vbo_n; v++)
			{
				rw_sh_idx[n++] = (unsigned)s->vbo_first;
				rw_sh_idx[n++] = (unsigned)(s->vbo_first + v - 1);
				rw_sh_idx[n++] = (unsigned)(s->vbo_first + v);
			}
			if (s->texinfo->image->rc_evicted_2d)
				GL_RestoreEvictedWall_ (s->texinfo->image);
			GL_Bind (s->texinfo->image->texnum);
			RW_DrawShadowIndices (n);
		}
		qglEnable (GL_CULL_FACE);
	}

	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
}

void RW_DrawBrushShadowDepth (entity_t *ent)
{
	model_t		*mod;
	msurface_t	*surf;
	int			i, op_n = 0, al_n = 0;

	if (!ent || !ent->model || !rw_vbo.id || !r_worldmodel || rw_surfaces != r_worldmodel->surfaces)
		return;
	mod = (model_t *)ent->model;
	if (!mod->nummodelsurfaces)
		return;

	surf = &mod->surfaces[mod->firstmodelsurface];
	for (i = 0; i < mod->nummodelsurfaces; i++, surf++)
		RW_AppendShadowSurf (surf, &op_n, &rw_sh_bm_al_list, &al_n, &rw_sh_bm_al_cap);
	if (op_n == 0 && al_n == 0)
		return;

	qglPushMatrix ();
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];
	R_RotateForEntity (ent);
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rw_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 28, (const void *)0);

	if (op_n > 0)
	{
		FL_UseDepthShader (0);
		RW_DrawShadowIndices (op_n);
	}

	if (al_n > 0)
	{
		qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
		qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
		qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)12);
		FL_UseDepthShader (1);
		qglDisable (GL_CULL_FACE);
		for (i = 0; i < al_n; i++)
		{
			msurface_t *s = rw_sh_bm_al_list[i];
			int v, n = 0;
			if (!s->texinfo || !s->texinfo->image)
				continue;
			RW_EnsureShadowIdx ((s->vbo_n - 2) * 3);
			for (v = 2; v < s->vbo_n; v++)
			{
				rw_sh_idx[n++] = (unsigned)s->vbo_first;
				rw_sh_idx[n++] = (unsigned)(s->vbo_first + v - 1);
				rw_sh_idx[n++] = (unsigned)(s->vbo_first + v);
			}
			if (s->texinfo->image->rc_evicted_2d)
				GL_RestoreEvictedWall_ (s->texinfo->image);
			GL_Bind (s->texinfo->image->texnum);
			RW_DrawShadowIndices (n);
		}
		qglEnable (GL_CULL_FACE);
		qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	}

	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);

	qglPopMatrix ();
}
