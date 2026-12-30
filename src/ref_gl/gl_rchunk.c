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
 * gl_rchunk.c: pre-built spatial AABB chunk renderer with static VBO/EBO,
 * 2D texture array consolidation, batched GLSL world shaders, and glMultiDrawElements.
 */
#define R_LOG_AREA	LA_MAP
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_flashlight.h"

#ifndef GL_TEXTURE_2D_ARRAY
#define GL_TEXTURE_2D_ARRAY				0x8C1A
#endif
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL			0x813D
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE				0x812F
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT	0x84FE
#endif
#ifndef GL_RGBA8
#define GL_RGBA8						0x8058
#endif

#define RC_CELL_SIZE		1024.0f
#define RC_MAX_ARRAY_LAYERS	256
#define RC_A_LAYERS			10
#define RC_VERT_BYTES		36

extern int	LM_NumPages (void);
extern void	R_BuildLightMap (msurface_t *surf, byte *dest, int stride);

enum
{
	RC_PASS_OPAQUE  = 0,
	RC_PASS_ALPHA   = 1,
	RC_PASS_TRANS33 = 2,
	RC_PASS_TRANS66 = 3,
	RC_NUM_PASSES   = 4
};

typedef struct
{
	float	xyz[3];
	float	st[2];
	float	lm[2];
	float	tex_layer;
	float	lm_layer;
} rc_vert_t;

typedef struct
{
	int		pass;
	int		bucket;
	int		first_idx;
	int		num_idx;
	int		offset_bytes;
} rc_run_t;

typedef struct
{
	vec3_t		mins, maxs;
	int			*clusters;
	int			num_clusters;
	unsigned	area_mask[(MAX_MAP_AREAS + 31) / 32];

	rc_run_t	*runs[RC_NUM_PASSES];
	int			num_runs[RC_NUM_PASSES];

	msurface_t	**sky_surfs;
	int			num_sky;
	msurface_t	**refl_surfs;
	int			num_refl;
	msurface_t	**special_surfs;
	int			num_special;
	msurface_t	**lit_opaque_surfs;
	int			num_lit_opaque;
	msurface_t	**lit_alpha_surfs;
	int			num_lit_alpha;
} rc_chunk_t;

typedef struct
{
	int			first_chunk;
	int			num_chunks;
} rc_submodel_t;

typedef struct
{
	GLuint		gltex;
	int			width, height;
	int			nlayers;
	int			nlevels;
	int			filter_min, filter_mag;
	qboolean	has_mips;
} rc_tex_array_t;

typedef struct
{
	qboolean	is_array;
	int			array_idx;
	int			texnum;
	int			lm_page;
} rc_bucket_t;

typedef struct
{
	msurface_t	*surf;
	int			style_mask;
} rc_style_surf_t;

typedef struct
{
	glprog_t		prog;
	int				u_tex;
	int				u_lm;
	int				u_fogon;
	int				u_inv_intensity;
	int				u_alpha;
	fl_uniforms_t	fl;
	qboolean		ready;
	qboolean		failed;
} rc_shader_t;

/* ---- Persistent map cache state ---- */
static qboolean			rc_built;
static qboolean			rc_built_texarray;
static model_t			*rc_model;
static const void		*rc_surfaces;

static glbuf_t			rc_vbo;
static glbuf_t			rc_ibo;

static GLuint			rc_lm_array;
static int				rc_lm_pages;
static int				rc_lm_bw, rc_lm_bh;

static rc_tex_array_t	*rc_tex_arrays;
static int				rc_num_tex_arrays;

static rc_bucket_t		*rc_buckets;
static int				rc_num_buckets;

static rc_chunk_t		*rc_chunks;
static int				rc_num_chunks;

static rc_submodel_t	*rc_submodels;
static int				rc_num_submodels;

static rc_style_surf_t	*rc_style_surfs;
static int				rc_num_style_surfs;
static float			rc_style_last[MAX_LIGHTSTYLES];
static byte				rc_style_dirty[MAX_LIGHTSTYLES];

static msurface_t		**rc_dirty_surfs;
static int				rc_num_dirty_surfs;
static int				rc_cap_dirty_surfs;

/* ---- Per-frame scratch lists ---- */
static const rc_chunk_t	**rc_vis_chunks;
static int				rc_num_vis_chunks;
static int				rc_cap_vis_chunks;
static const rc_chunk_t	**rc_vis_fl_lit;
static const rc_chunk_t	**rc_vis_fl_unlit;
static int				rc_cap_vis_fl;

static GLsizei			*rc_multi_counts;
static const void		**rc_multi_offsets;
static int				rc_multi_cap;
static int				*rc_bucket_run_counts;
static int				*rc_bucket_starts;
static int				*rc_bucket_write;
static int				*rc_bucket_tris;

typedef struct
{
	const rc_chunk_t	*ch;
	float				dist2;
} rc_trans_sort_t;
static rc_trans_sort_t	*rc_trans_order;
static int				rc_trans_cap;

static msurface_t		**rc_dl_opaque;
static int				rc_num_dl_opaque;
static int				rc_cap_dl_opaque;

static msurface_t		**rc_dl_alpha;
static int				rc_num_dl_alpha;
static int				rc_cap_dl_alpha;

/* ---- Shaders ---- */
static rc_shader_t		rc_sh_arr_opaque;
static rc_shader_t		rc_sh_arr_alpha;
static rc_shader_t		rc_sh_arr_trans;
static rc_shader_t		rc_sh_2d_opaque;
static rc_shader_t		rc_sh_2d_alpha;
static rc_shader_t		rc_sh_2d_trans;
static glprog_t			rc_sh_arr_depth_alpha;
static int				rc_sh_arr_depth_u_tex = -1;
static qboolean			rc_sh_arr_depth_ready;
static qboolean			rc_sh_arr_depth_failed;

/* ---- Shader sources ---- */
static const char rc_vs_src[] =
	"attribute vec2 a_layers;\n"
	"varying vec2 v_st, v_lm, v_layers;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tv_lm = gl_MultiTexCoord1.xy;\n"
	"\tv_layers = a_layers;\n"
	"\tv_wpos = gl_Vertex.xyz;\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char rc_fs_src[] =
	"#ifdef TEX_ARRAY\n"
	"uniform sampler2DArray u_tex;\n"
	"uniform sampler2DArray u_lm;\n"
	"#else\n"
	"uniform sampler2D u_tex;\n"
	"uniform sampler2D u_lm;\n"
	"#endif\n"
	"uniform float u_inv_intensity;\n"
	"#ifdef TRANS_BLEND\n"
	"uniform float u_alpha;\n"
	"#endif\n"
	"varying vec2 v_st, v_lm, v_layers;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"#ifdef TEX_ARRAY\n"
	"\tvec4 base = texture2DArray (u_tex, vec3 (v_st, floor (v_layers.x + 0.5)));\n"
	"#else\n"
	"\tvec4 base = texture2D (u_tex, v_st);\n"
	"#endif\n"
	"#ifdef ALPHA_MASK\n"
	"\tif (base.a <= 0.60)\n"
	"\t\tdiscard;\n"
	"#endif\n"
	"\tvec3 lm;\n"
	"\tif (v_layers.y < 0.5)\n"
	"\t\tlm = vec3 (u_inv_intensity);\n"
	"\telse\n"
	"#ifdef TEX_ARRAY\n"
	"\t\tlm = texture2DArray (u_lm, vec3 (v_lm, floor (v_layers.y + 0.5))).rgb;\n"
	"#else\n"
	"\t\tlm = texture2D (u_lm, v_lm).rgb;\n"
	"#endif\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tvec3 fn = cross (dFdx (v_wpos), dFdy (v_wpos));\n"
	"\t\tfloat fnl = length (fn);\n"
	"\t\tvec3 wn = fnl > 1e-6 ? fn / fnl : vec3 (0.0, 0.0, 1.0);\n"
	"\t\tif (dot (wn, u_fl_eye - v_wpos) < 0.0)\n"
	"\t\t\twn = -wn;\n"
	"#if defined(ALPHA_MASK) || defined(TRANS_BLEND)\n"
	"\t\tlm += fl_eval (v_wpos, wn, 1.0);\n"
	"#else\n"
	"\t\tlm += fl_eval (v_wpos, wn, 0.0);\n"
	"#endif\n"
	"\t\tfloat fl_cap = (v_layers.y < 0.5) ? max (1.75, u_inv_intensity * 1.75) : 1.75;\n"
	"\t\tfloat fl_m = max (max (lm.r, lm.g), lm.b);\n"
	"\t\tif (fl_m > fl_cap)\n"
	"\t\t\tlm *= fl_cap / fl_m;\n"
	"\t}\n"
	"\tvec3 lit = base.rgb * lm;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\tlit = fl_tonemap (lit);\n"
	"#ifdef ALPHA_MASK\n"
	"\tgl_FragColor = fog_apply (vec4 (lit, base.a));\n"
	"#else\n"
	"#ifdef TRANS_BLEND\n"
	"\tgl_FragColor = fog_apply (vec4 (lit, base.a * u_alpha));\n"
	"#else\n"
	"\tgl_FragColor = fog_apply (vec4 (lit, 1.0));\n"
	"#endif\n"
	"#endif\n"
	"}\n";

static const char rc_arr_depth_vs[] =
	"attribute vec2 a_layers;\n"
	"varying vec2 v_st;\n"
	"varying float v_layer;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tv_layer = a_layers.x;\n"
	"}\n";

static const char rc_arr_depth_fs[] =
	"uniform sampler2DArray u_tex;\n"
	"varying vec2 v_st;\n"
	"varying float v_layer;\n"
	"void main ()\n"
	"{\n"
	"\tif (texture2DArray (u_tex, vec3 (v_st, floor (v_layer + 0.5))).a <= 0.60)\n"
	"\t\tdiscard;\n"
	"\tgl_FragColor = vec4 (1.0);\n"
	"}\n";

static qboolean RC_EnsureShader (rc_shader_t *sh, const char *name, const char *defs)
{
	char		vs[4096], fs[16384];
	const char	*attribs[16];

	if (sh->ready)
		return true;
	if (sh->failed)
		return false;

	memset ((void *)attribs, 0, sizeof(attribs));
	attribs[RC_A_LAYERS] = "a_layers";
	Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, rc_vs_src);
	Com_sprintf (fs, sizeof(fs), "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), rc_fs_src);

	if (!GLP_Build (&sh->prog, name, vs, fs, defs, attribs, 11))
	{
		sh->failed = true;
		return false;
	}

	sh->u_tex = GLP_Uniform (&sh->prog, "u_tex");
	sh->u_lm = GLP_Uniform (&sh->prog, "u_lm");
	sh->u_fogon = GLP_Uniform (&sh->prog, "u_fogon");
	sh->u_inv_intensity = GLP_Uniform (&sh->prog, "u_inv_intensity");
	sh->u_alpha = GLP_Uniform (&sh->prog, "u_alpha");
	FL_QueryUniforms (&sh->prog, &sh->fl);
	sh->ready = true;
	return true;
}

static void RC_FreeShader (rc_shader_t *sh)
{
	if (sh->ready)
		GLP_Free (&sh->prog);
	memset (sh, 0, sizeof(*sh));
}

void RC_Free (void)
{
	int	i, p;

	GLB_Free (&rc_vbo);
	GLB_Free (&rc_ibo);

	if (rc_lm_array)
	{
		qglDeleteTextures (1, &rc_lm_array);
		rc_lm_array = 0;
	}
	rc_lm_pages = 0;
	rc_lm_bw = rc_lm_bh = 0;

	if (rc_tex_arrays)
	{
		for (i = 0; i < rc_num_tex_arrays; i++)
			if (rc_tex_arrays[i].gltex)
				qglDeleteTextures (1, &rc_tex_arrays[i].gltex);
		free (rc_tex_arrays);
		rc_tex_arrays = NULL;
	}
	rc_num_tex_arrays = 0;

	free (rc_buckets);
	rc_buckets = NULL;
	rc_num_buckets = 0;

	if (rc_chunks)
	{
		for (i = 0; i < rc_num_chunks; i++)
		{
			for (p = 0; p < RC_NUM_PASSES; p++)
				free (rc_chunks[i].runs[p]);
			free (rc_chunks[i].clusters);
			free (rc_chunks[i].sky_surfs);
			free (rc_chunks[i].refl_surfs);
			free (rc_chunks[i].special_surfs);
			free (rc_chunks[i].lit_opaque_surfs);
			free (rc_chunks[i].lit_alpha_surfs);
		}
		free (rc_chunks);
		rc_chunks = NULL;
	}
	rc_num_chunks = 0;

	free (rc_submodels);
	rc_submodels = NULL;
	rc_num_submodels = 0;

	free (rc_style_surfs);
	rc_style_surfs = NULL;
	rc_num_style_surfs = 0;

	rc_num_dirty_surfs = 0;
	rc_built = false;
	rc_built_texarray = false;
	rc_model = NULL;
	rc_surfaces = NULL;
}

void RC_FreeModel (model_t *m)
{
	if (m && m->surfaces && m->surfaces == rc_surfaces)
		RC_Free ();
}

static byte		*rc_fatvis;
static int		rc_fatvis_cap;
static byte		*rc_lm_sync_buf;
static int		rc_lm_sync_cap;

void RC_Shutdown (void)
{
	RC_Free ();
	RC_FreeShader (&rc_sh_arr_opaque);
	RC_FreeShader (&rc_sh_arr_alpha);
	RC_FreeShader (&rc_sh_arr_trans);
	RC_FreeShader (&rc_sh_2d_opaque);
	RC_FreeShader (&rc_sh_2d_alpha);
	RC_FreeShader (&rc_sh_2d_trans);
	if (rc_sh_arr_depth_ready)
		GLP_Free (&rc_sh_arr_depth_alpha);
	rc_sh_arr_depth_ready = false;
	rc_sh_arr_depth_failed = false;

	free (rc_dirty_surfs);
	rc_dirty_surfs = NULL;
	rc_num_dirty_surfs = rc_cap_dirty_surfs = 0;

	free ((void *)rc_vis_chunks);
	rc_vis_chunks = NULL;
	rc_num_vis_chunks = rc_cap_vis_chunks = 0;
	free ((void *)rc_vis_fl_lit);
	free ((void *)rc_vis_fl_unlit);
	rc_vis_fl_lit = NULL;
	rc_vis_fl_unlit = NULL;
	rc_cap_vis_fl = 0;

	free (rc_multi_counts);
	free ((void *)rc_multi_offsets);
	free (rc_bucket_run_counts);
	free (rc_bucket_starts);
	free (rc_bucket_write);
	free (rc_bucket_tris);
	free (rc_trans_order);
	rc_multi_counts = NULL;
	rc_multi_offsets = NULL;
	rc_bucket_run_counts = NULL;
	rc_bucket_starts = NULL;
	rc_bucket_write = NULL;
	rc_bucket_tris = NULL;
	rc_trans_order = NULL;
	rc_multi_cap = 0;
	rc_trans_cap = 0;

	free (rc_dl_opaque);
	free (rc_dl_alpha);
	rc_dl_opaque = NULL;
	rc_dl_alpha = NULL;
	rc_num_dl_opaque = rc_cap_dl_opaque = 0;
	rc_num_dl_alpha = rc_cap_dl_alpha = 0;

	free (rc_fatvis);
	rc_fatvis = NULL;
	rc_fatvis_cap = 0;

	free (rc_lm_sync_buf);
	rc_lm_sync_buf = NULL;
	rc_lm_sync_cap = 0;
}

static void RC_ApplyArrayTexParams (const rc_tex_array_t *arr)
{
	float	aniso;

	qglBindTexture (GL_TEXTURE_2D_ARRAY, arr->gltex);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, arr->filter_mag ? arr->filter_mag : gl_filter_max);
	if (arr->has_mips)
	{
		qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, arr->filter_min ? arr->filter_min : gl_filter_min);
		if (glcaps.max_anisotropy)
		{
			aniso = gl_anisotropy->value;
			if (aniso < 1.0f) aniso = 1.0f;
			if (aniso > glcaps.max_anisotropy) aniso = glcaps.max_anisotropy;
			qglTexParameterf (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
		}
	}
	else
	{
		qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, arr->filter_min ? arr->filter_min : gl_filter_max);
	}
}

void RC_UpdateTexParams (void)
{
	int	i;

	if (!rc_built || !rc_tex_arrays || !rc_num_tex_arrays)
		return;
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	for (i = 0; i < rc_num_tex_arrays; i++)
		RC_ApplyArrayTexParams (&rc_tex_arrays[i]);
	qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
	gl_state.currenttextures[0] = -1;
}

void RC_InvalidateSurface (msurface_t *surf)
{
	if (!rc_built || !surf)
		return;
	if (rc_num_dirty_surfs == rc_cap_dirty_surfs)
	{
		rc_cap_dirty_surfs = rc_cap_dirty_surfs ? rc_cap_dirty_surfs * 2 : 128;
		rc_dirty_surfs = (msurface_t **)R_Realloc (rc_dirty_surfs, (size_t)rc_cap_dirty_surfs * sizeof(*rc_dirty_surfs), "RC_DirtySurfs");
	}
	rc_dirty_surfs[rc_num_dirty_surfs++] = surf;
}

static qboolean RC_SurfStaticEligible (const msurface_t *s, int *out_pass)
{
	const rm_wmat_t	*mat = s->texinfo->wmat;
	const glpoly_t	*p = s->polys;

	if (!p || p->chain || p->next || p->numverts < 3)
		return false;
	if (s->texinfo->flags & (SURF_SKY | SURF_WARP | SURF_FLOWING))
		return false;
	if (s->flags & (SURF_DRAWTURB | SURF_DRAWSKY | SURF_OVERLAY | SURF_HIDDEN))
		return false;
	if (s->texinfo->next != NULL)
		return false;
	if (R_SurfaceIsAlphaMask (s))
	{
		if (mat->differs & (RMW_D_ALPHA | RMW_D_RGB | RMW_D_SHADER))
			return false;
		*out_pass = RC_PASS_ALPHA;
		return true;
	}
	if (R_SurfaceIsTranslucent (s))
	{
		if (mat->differs & (RMW_D_ALPHA | RMW_D_RGB | RMW_D_SHADER))
			return false;
		if (s->texinfo->flags & SURF_TRANS33)
		{
			*out_pass = RC_PASS_TRANS33;
			return true;
		}
		if (s->texinfo->flags & SURF_TRANS66)
		{
			*out_pass = RC_PASS_TRANS66;
			return true;
		}
		return false;
	}
	if (mat->differs & RMW_D_SHADER)
		return false;
	*out_pass = RC_PASS_OPAQUE;
	return true;
}

/* ---- Build helpers ---- */
typedef struct
{
	int		sub_idx;
	int		cx, cy, cz;
	int		chunk_idx;
} rc_cell_entry_t;

typedef struct
{
	int		surf_idx;
	int		chunk_idx;
	int		pass;
	int		bucket;
} rc_face_rec_t;

typedef struct
{
	image_t	*img;
	byte	*cpu_rgba;
	int		cpu_owned;
	int		has_mips;
	int		array_idx;
	int		layer_idx;
} rc_tex_entry_t;

static void RC_DownsampleRGBA (const byte *src, int sw, int sh, byte *dst, int dw, int dh)
{
	int x, y;

	for (y = 0; y < dh; y++)
	{
		int sy0 = y * 2;
		int sy1 = (sy0 + 1 < sh) ? (sy0 + 1) : (sh - 1);
		for (x = 0; x < dw; x++)
		{
			int sx0 = x * 2;
			int sx1 = (sx0 + 1 < sw) ? (sx0 + 1) : (sw - 1);
			const byte *p00 = src + ((size_t)sy0 * sw + sx0) * 4u;
			const byte *p10 = src + ((size_t)sy0 * sw + sx1) * 4u;
			const byte *p01 = src + ((size_t)sy1 * sw + sx0) * 4u;
			const byte *p11 = src + ((size_t)sy1 * sw + sx1) * 4u;
			byte *out = dst + ((size_t)y * dw + x) * 4u;
			out[0] = (byte)(((unsigned)p00[0] + p10[0] + p01[0] + p11[0] + 2u) >> 2);
			out[1] = (byte)(((unsigned)p00[1] + p10[1] + p01[1] + p11[1] + 2u) >> 2);
			out[2] = (byte)(((unsigned)p00[2] + p10[2] + p01[2] + p11[2] + 2u) >> 2);
			out[3] = (byte)(((unsigned)p00[3] + p10[3] + p01[3] + p11[3] + 2u) >> 2);
		}
	}
}

static int RC_FaceCmp (const void *a, const void *b)
{
	const rc_face_rec_t *fa = (const rc_face_rec_t *)a;
	const rc_face_rec_t *fb = (const rc_face_rec_t *)b;

	if (fa->chunk_idx != fb->chunk_idx) return fa->chunk_idx - fb->chunk_idx;
	if (fa->pass != fb->pass) return fa->pass - fb->pass;
	if (fa->bucket != fb->bucket) return fa->bucket - fb->bucket;
	return fa->surf_idx - fb->surf_idx;
}

static int RC_IntCmp (const void *a, const void *b)
{
	int ia = *(const int *)a;
	int ib = *(const int *)b;
	return (ia > ib) - (ia < ib);
}

static void RC_BuildLightmapArray (model_t *m, qboolean want_array, int *out_ok)
{
	int		bw = LM_BlockWidth (), bh = LM_BlockHeight ();
	int		npages = LM_NumPages ();
	byte	*scratch = NULL;
	int		p;

	*out_ok = 0;
	if (!want_array || !glcaps.texture_2d_array || !qglTexImage3D || !qglTexSubImage3D)
	{
		LM_FreeCPUStaging ();
		return;
	}
	if (npages <= 1 || npages > glcaps.max_array_texture_layers)
	{
		LM_FreeCPUStaging ();
		return;
	}

	scratch = (byte *)R_Malloc ((size_t)bw * bh * 4, "RC_LMArray");

	GL_SelectTexture (GL_TEXTURE1_SGIS);
	qglGenTextures (1, &rc_lm_array);
	qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_lm_array);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
	qglTexImage3D (GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, bw, bh, npages, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

	/* layer 0: solid white fallback */
	memset (scratch, 255, (size_t)bw * bh * 4);
	qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, bw, bh, 1, GL_RGBA, GL_UNSIGNED_BYTE, scratch);

	/* Zero-readback upload from CPU lightmap staging pages (or rebuild directly on CPU if staging was already freed) */
	for (p = 1; p < npages; p++)
	{
		const byte *cpu = LM_GetPageCPU (p);

		if (cpu)
		{
			qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, 0, 0, 0, p, bw, bh, 1, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, cpu);
		}
		else
		{
			int i;

			memset (scratch, 0, (size_t)bw * bh * 4);
			for (i = 0; i < m->numsurfaces; i++)
			{
				msurface_t	*s = &m->surfaces[i];
				int			saved_dl;
				byte		*dst;

				if (s->lightmaptexturenum != p || (s->flags & (SURF_DRAWSKY | SURF_DRAWTURB)))
					continue;
				saved_dl = s->dlightframe;
				if (saved_dl == r_framecount)
					s->dlightframe = 0;
				dst = scratch + ((size_t)s->light_t * bw + s->light_s) * 4;
				R_BuildLightMap (s, dst, bw * 4);
				s->dlightframe = saved_dl;
				R_SetCacheState (s);
			}
			qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, 0, 0, 0, p, bw, bh, 1, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, scratch);
		}
	}

	qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
	gl_state.currenttextures[1] = -1;
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	free (scratch);
	LM_FreeCPUStaging ();

	rc_lm_pages = npages;
	rc_lm_bw = bw;
	rc_lm_bh = bh;
	*out_ok = 1;
}

static void RC_PackDiffuseArrays (model_t *m, qboolean want_array, int *surf_tex_idx, int *out_tex_count, rc_tex_entry_t **out_entries)
{
	rc_tex_entry_t	*entries = NULL;
	int				num_entries = 0, cap_entries = 0;
	int				map_cap = max_gltextures > 0 ? max_gltextures : MAX_GLTEXTURES;
	int				*img_map = (int *)R_Malloc ((size_t)map_cap * sizeof(int), "RC_ImgMap");
	int				i;

	for (i = 0; i < map_cap; i++)
		img_map[i] = -1;

	for (i = 0; i < m->numsurfaces; i++)
	{
		const msurface_t *s = &m->surfaces[i];
		image_t	*img;
		int		pass, slot;

		surf_tex_idx[i] = -1;
		if (!RC_SurfStaticEligible (s, &pass))
			continue;
		img = s->texinfo->image;
		if (!img)
			continue;
		slot = (int)(img - gltextures);
		if (slot < 0 || slot >= map_cap)
			continue;
		if (img_map[slot] < 0)
		{
			if (num_entries == cap_entries)
			{
				cap_entries = cap_entries ? cap_entries * 2 : 256;
				entries = (rc_tex_entry_t *)R_Realloc (entries, (size_t)cap_entries * sizeof(*entries), "RC_TexEntries");
			}
			img_map[slot] = num_entries;
			entries[num_entries].img = img;
			entries[num_entries].cpu_rgba = NULL;
			entries[num_entries].cpu_owned = 0;
			entries[num_entries].has_mips = img->single_level ? 0 : 1;
			entries[num_entries].array_idx = -1;
			entries[num_entries].layer_idx = 0;
			num_entries++;
		}
		surf_tex_idx[i] = img_map[slot];
	}

	if (want_array && glcaps.texture_2d_array && qglTexImage3D && qglTexSubImage3D && num_entries > 0)
	{
		int		max_layers = glcaps.max_array_texture_layers < RC_MAX_ARRAY_LAYERS ? glcaps.max_array_texture_layers : RC_MAX_ARRAY_LAYERS;
		int		arr_cap = 32;
		byte	*mip_a = NULL, *mip_b = NULL;
		size_t	mip_cap = 0;

		rc_tex_arrays = (rc_tex_array_t *)R_Calloc ((size_t)arr_cap, sizeof(*rc_tex_arrays), "RC_TexArrays");
		rc_num_tex_arrays = 0;

		for (i = 0; i < num_entries; i++)
		{
			rc_tex_entry_t *e = &entries[i];
			image_t	*img = e->img;
			int		a;

			if (img->scrap || img->texnum <= 0 || img->upload_width <= 0 || img->upload_height <= 0 ||
				img->upload_width > 1024 || img->upload_height > 1024 || img == r_notexture)
				continue;

			/* Acquire CPU RGBA without any GPU readback (fast path: load-time staging; fallback: VFS decode) */
			if (img->rc_cpu_rgba && img->rc_cpu_w == img->upload_width && img->rc_cpu_h == img->upload_height)
			{
				e->cpu_rgba = img->rc_cpu_rgba;
				e->cpu_owned = 0;
			}
			else
			{
				int dw = 0, dh = 0;
				byte *decoded = GL_DecodeWallRGBA (img, &dw, &dh);

				if (!decoded || dw != img->upload_width || dh != img->upload_height)
				{
					free (decoded);
					continue;
				}
				e->cpu_rgba = decoded;
				e->cpu_owned = 1;
			}

			for (a = 0; a < rc_num_tex_arrays; a++)
			{
				if (rc_tex_arrays[a].width == img->upload_width &&
					rc_tex_arrays[a].height == img->upload_height &&
					rc_tex_arrays[a].filter_min == img->filter_min &&
					rc_tex_arrays[a].filter_mag == img->filter_mag &&
					rc_tex_arrays[a].has_mips == (e->has_mips != 0) &&
					rc_tex_arrays[a].nlayers < max_layers)
					break;
			}
			if (a == rc_num_tex_arrays)
			{
				if (rc_num_tex_arrays == arr_cap)
				{
					arr_cap *= 2;
					rc_tex_arrays = (rc_tex_array_t *)R_Realloc (rc_tex_arrays, (size_t)arr_cap * sizeof(*rc_tex_arrays), "RC_TexArrays");
				}
				memset (&rc_tex_arrays[a], 0, sizeof(rc_tex_arrays[a]));
				rc_tex_arrays[a].width = img->upload_width;
				rc_tex_arrays[a].height = img->upload_height;
				rc_tex_arrays[a].filter_min = img->filter_min;
				rc_tex_arrays[a].filter_mag = img->filter_mag;
				rc_tex_arrays[a].has_mips = (e->has_mips != 0);
				if (e->has_mips)
				{
					int mw = img->upload_width, mh = img->upload_height, lvl = 1;
					while (mw > 1 || mh > 1)
					{
						mw = mw > 1 ? mw >> 1 : 1;
						mh = mh > 1 ? mh >> 1 : 1;
						lvl++;
					}
					rc_tex_arrays[a].nlevels = lvl;
				}
				else
					rc_tex_arrays[a].nlevels = 1;
				rc_num_tex_arrays++;
			}
			e->array_idx = a;
			e->layer_idx = rc_tex_arrays[a].nlayers++;
		}

		GL_SelectTexture (GL_TEXTURE0_SGIS);
		for (i = 0; i < rc_num_tex_arrays; i++)
		{
			rc_tex_array_t	*arr = &rc_tex_arrays[i];
			int				lvl, mw = arr->width, mh = arr->height;

			qglGenTextures (1, &arr->gltex);
			RC_ApplyArrayTexParams (arr);
			qglTexParameteri (GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, arr->nlevels - 1);
			for (lvl = 0; lvl < arr->nlevels; lvl++)
			{
				qglTexImage3D (GL_TEXTURE_2D_ARRAY, lvl, GL_RGBA8, mw, mh, arr->nlayers, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
				mw = mw > 1 ? mw >> 1 : 1;
				mh = mh > 1 ? mh >> 1 : 1;
			}
		}

		for (i = 0; i < num_entries; i++)
		{
			rc_tex_entry_t *e = &entries[i];
			const rc_tex_array_t *arr;

			if (e->array_idx < 0 || !e->cpu_rgba)
				continue;
			arr = &rc_tex_arrays[e->array_idx];
			qglBindTexture (GL_TEXTURE_2D_ARRAY, arr->gltex);
			qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, 0, 0, 0, e->layer_idx, arr->width, arr->height, 1, GL_RGBA, GL_UNSIGNED_BYTE, e->cpu_rgba);
			if (arr->has_mips && !qglGenerateMipmap && arr->nlevels > 1)
			{
				int mw = arr->width, mh = arr->height, lvl;
				size_t need = (size_t)((mw > 1 ? mw >> 1 : 1) * (mh > 1 ? mh >> 1 : 1)) * 4u;
				const byte *src_p = e->cpu_rgba;
				byte *dst_p;

				if (need > mip_cap)
				{
					mip_cap = need;
					mip_a = (byte *)R_Realloc (mip_a, mip_cap, "RC_MipA");
					mip_b = (byte *)R_Realloc (mip_b, mip_cap, "RC_MipB");
				}
				dst_p = mip_a;
				for (lvl = 1; lvl < arr->nlevels; lvl++)
				{
					int nw = mw > 1 ? mw >> 1 : 1;
					int nh = mh > 1 ? mh >> 1 : 1;

					RC_DownsampleRGBA (src_p, mw, mh, dst_p, nw, nh);
					qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, lvl, 0, 0, e->layer_idx, nw, nh, 1, GL_RGBA, GL_UNSIGNED_BYTE, dst_p);
					src_p = dst_p;
					dst_p = (dst_p == mip_a) ? mip_b : mip_a;
					mw = nw;
					mh = nh;
				}
			}
			if (e->cpu_owned)
			{
				free (e->cpu_rgba);
				e->cpu_rgba = NULL;
				e->cpu_owned = 0;
			}
		}
		if (qglGenerateMipmap)
		{
			for (i = 0; i < rc_num_tex_arrays; i++)
			{
				if (rc_tex_arrays[i].has_mips && rc_tex_arrays[i].nlayers > 0)
				{
					qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_tex_arrays[i].gltex);
					qglGenerateMipmap (GL_TEXTURE_2D_ARRAY);
				}
			}
		}
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
		gl_state.currenttextures[0] = -1;
		free (mip_a);
		free (mip_b);
	}

	for (i = 0; i < num_entries; i++)
	{
		if (entries[i].cpu_owned && entries[i].cpu_rgba)
		{
			free (entries[i].cpu_rgba);
			entries[i].cpu_rgba = NULL;
			entries[i].cpu_owned = 0;
		}
	}
	GL_ReleaseWallCpuStaging ();
	free (img_map);
	*out_tex_count = num_entries;
	*out_entries = entries;
}

static void RC_BuildChunksAndBuffers (model_t *m, qboolean want_array)
{
	int				i, j, sub, nsubs;
	int				lm_arr_ok = 0;
	int				*surf_tex_idx;
	rc_tex_entry_t	*tex_entries = NULL;
	int				num_tex_entries = 0;
	int				*surf_sub;
	int				*surf_chunk;
	rc_cell_entry_t	*cells = NULL;
	int				num_cells = 0, cap_cells = 0;
	int				*surf_pass;
	int				*surf_bucket;
	rc_face_rec_t	*recs;
	int				num_recs = 0;
	int				bucket_cap = 256;
	int				total_verts = 0, total_idx = 0;
	rc_vert_t		*vbuf;
	unsigned		*ibuf;
	int				*surf_vbase;

	if (!m || !m->numsurfaces || !glcaps.gpu_ok)
	{
		LM_FreeCPUStaging ();
		GL_ReleaseWallCpuStaging ();
		return;
	}
	if (m->numovlsurfaces > 0)
	{
		LM_FreeCPUStaging ();
		GL_ReleaseWallCpuStaging ();
		return;
	}
	if (!RC_EnsureShader (&rc_sh_2d_opaque, "rc_2d_opaque", "") ||
		!RC_EnsureShader (&rc_sh_2d_alpha, "rc_2d_alpha", "#define ALPHA_MASK\n") ||
		!RC_EnsureShader (&rc_sh_2d_trans, "rc_2d_trans", "#define TRANS_BLEND\n"))
	{
		LM_FreeCPUStaging ();
		GL_ReleaseWallCpuStaging ();
		return;
	}
	if (want_array && glcaps.texture_2d_array)
	{
		if (!RC_EnsureShader (&rc_sh_arr_opaque, "rc_arr_opaque", "#extension GL_EXT_texture_array : enable\n#define TEX_ARRAY\n") ||
			!RC_EnsureShader (&rc_sh_arr_alpha, "rc_arr_alpha", "#extension GL_EXT_texture_array : enable\n#define TEX_ARRAY\n#define ALPHA_MASK\n") ||
			!RC_EnsureShader (&rc_sh_arr_trans, "rc_arr_trans", "#extension GL_EXT_texture_array : enable\n#define TEX_ARRAY\n#define TRANS_BLEND\n"))
			want_array = false;
	}
	else
		want_array = false;

	/* Bake any initial .pnt SURF_RECACHE surfaces into static lightmap pages before snapshotting arrays */
	for (i = 0; i < m->numsurfaces; i++)
	{
		msurface_t *s = &m->surfaces[i];
		if ((s->flags & 0x100) && s->samples && s->lightmaptexturenum > 0)
		{
			R_UpdateStyleRect (s);
			s->flags &= ~0x100;
		}
	}

	RC_BuildLightmapArray (m, want_array, &lm_arr_ok);
	if (want_array && !lm_arr_ok)
		want_array = false;

	surf_tex_idx = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_SurfTex");
	RC_PackDiffuseArrays (m, want_array, surf_tex_idx, &num_tex_entries, &tex_entries);

	/* Map each surface to owning submodel (0 = world, 1..N = inline bmodel) */
	nsubs = m->numsubmodels > 0 ? m->numsubmodels : 1;
	surf_sub = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_SurfSub");
	for (i = 0; i < m->numsurfaces; i++)
		surf_sub[i] = -1;
	if (m->submodels)
	{
		for (sub = 0; sub < nsubs; sub++)
		{
			int f0 = m->submodels[sub].firstface;
			int fn = m->submodels[sub].numfaces;
			for (i = 0; i < fn; i++)
			{
				if (f0 + i >= 0 && f0 + i < m->numsurfaces)
					surf_sub[f0 + i] = sub;
			}
		}
	}
	else
	{
		for (i = 0; i < m->numsurfaces; i++)
			surf_sub[i] = 0;
	}

	surf_chunk = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_SurfChunk");
	surf_pass = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_SurfPass");
	surf_bucket = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_SurfBucket");
	for (i = 0; i < m->numsurfaces; i++)
	{
		surf_chunk[i] = -1;
		surf_pass[i] = -1;
		surf_bucket[i] = -1;
	}

	rc_submodels = (rc_submodel_t *)R_Calloc ((size_t)nsubs, sizeof(*rc_submodels), "RC_Submodels");
	rc_num_submodels = nsubs;

	/* Assign every submodel surface into a spatial cell chunk inside that submodel */
	for (sub = 0; sub < nsubs; sub++)
	{
		int	f0 = m->submodels ? m->submodels[sub].firstface : 0;
		int	fn = m->submodels ? m->submodels[sub].numfaces : m->numsurfaces;
		int	sub_cell_start = num_cells;

		rc_submodels[sub].first_chunk = num_cells;
		for (i = 0; i < fn; i++)
		{
			int			sidx = f0 + i;
			msurface_t	*s;
			glpoly_t	*poly;
			vec3_t		cent;
			int			cx, cy, cz, c;

			if (sidx < 0 || sidx >= m->numsurfaces)
				continue;
			s = &m->surfaces[sidx];
			poly = s->polys;
			if (!poly || poly->numverts <= 0)
				continue;

			VectorClear (cent);
			for (j = 0; j < poly->numverts; j++)
				VectorAdd (cent, poly->verts[j], cent);
			VectorScale (cent, 1.0f / (float)poly->numverts, cent);

			if (sub > 0 && fn <= 512)
			{
				cx = cy = cz = 0;
			}
			else
			{
				cx = (int)floorf (cent[0] / RC_CELL_SIZE);
				cy = (int)floorf (cent[1] / RC_CELL_SIZE);
				cz = (int)floorf (cent[2] / RC_CELL_SIZE);
			}

			for (c = sub_cell_start; c < num_cells; c++)
			{
				if (cells[c].cx == cx && cells[c].cy == cy && cells[c].cz == cz)
					break;
			}
			if (c == num_cells)
			{
				if (num_cells == cap_cells)
				{
					cap_cells = cap_cells ? cap_cells * 2 : 128;
					cells = (rc_cell_entry_t *)R_Realloc (cells, (size_t)cap_cells * sizeof(*cells), "RC_Cells");
				}
				cells[c].sub_idx = sub;
				cells[c].cx = cx;
				cells[c].cy = cy;
				cells[c].cz = cz;
				cells[c].chunk_idx = c;
				num_cells++;
			}
			surf_chunk[sidx] = c;
		}
		rc_submodels[sub].num_chunks = num_cells - sub_cell_start;
	}

	if (num_cells <= 0)
	{
		free (surf_tex_idx);
		free (tex_entries);
		free (surf_sub);
		free (surf_chunk);
		free (surf_pass);
		free (surf_bucket);
		free (cells);
		return;
	}

	rc_num_chunks = num_cells;
	rc_chunks = (rc_chunk_t *)R_Calloc ((size_t)rc_num_chunks, sizeof(*rc_chunks), "RC_Chunks");
	for (i = 0; i < rc_num_chunks; i++)
	{
		ClearBounds (rc_chunks[i].mins, rc_chunks[i].maxs);
	}

	/* Bucket table & classify static surfaces */
	rc_buckets = (rc_bucket_t *)R_Calloc ((size_t)bucket_cap, sizeof(*rc_buckets), "RC_Buckets");
	rc_num_buckets = 0;

	recs = (rc_face_rec_t *)R_Malloc ((size_t)m->numsurfaces * sizeof(*recs), "RC_Recs");
	surf_vbase = (int *)R_Malloc ((size_t)m->numsurfaces * sizeof(int), "RC_VBase");

	/* Count dynamic / special surfaces and build tight chunk bounds */
	{
		int *sky_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_Cnt");
		int *refl_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_Cnt");
		int *spec_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_Cnt");
		int *lit_op_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_Cnt");
		int *lit_al_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_Cnt");
		int style_cnt = 0;

		for (i = 0; i < m->numsurfaces; i++)
		{
			msurface_t	*s = &m->surfaces[i];
			int			c = surf_chunk[i];
			glpoly_t	*poly = s->polys;
			int			pass, b;
			qboolean	is_arr;
			int			aidx, txnum, lmpage;

			if (c < 0 || !poly)
				continue;

			for (j = 0; j < poly->numverts; j++)
				AddPointToBounds (poly->verts[j], rc_chunks[c].mins, rc_chunks[c].maxs);

			if (s->texinfo->wmat->refl_strength > 0)
				refl_cnt[c]++;

			if (s->texinfo->flags & SURF_SKY)
			{
				sky_cnt[c]++;
				continue;
			}

			if (!RC_SurfStaticEligible (s, &pass))
			{
				spec_cnt[c]++;
				continue;
			}

			if (s->samples)
			{
				int k, mask = 0;
				for (k = 0; k < MAXLIGHTMAPS && s->styles[k] != 255; k++)
					if (s->styles[k] < MAX_LIGHTSTYLES)
						mask |= 1;
				if (mask && (s->styles[0] != 0 || s->styles[1] != 255))
					style_cnt++;
			}

			if (pass == RC_PASS_OPAQUE)
			{
				if (R_SurfaceIsLit (s) && s->lightmaptexturenum > 0)
					lit_op_cnt[c]++;
			}
			else
			{
				if (R_SurfaceIsLit (s) && s->lightmaptexturenum > 0)
					lit_al_cnt[c]++;
			}

			if (surf_tex_idx[i] < 0)
			{
				spec_cnt[c]++;
				continue;
			}

			is_arr = (tex_entries[surf_tex_idx[i]].array_idx >= 0) && lm_arr_ok;
			aidx = is_arr ? tex_entries[surf_tex_idx[i]].array_idx : -1;
			txnum = tex_entries[surf_tex_idx[i]].img->texnum;
			lmpage = (R_SurfaceIsLit (s) && s->lightmaptexturenum > 0) ? s->lightmaptexturenum : 0;

			for (b = 0; b < rc_num_buckets; b++)
			{
				if (rc_buckets[b].is_array != is_arr)
					continue;
				if (is_arr)
				{
					if (rc_buckets[b].array_idx == aidx)
						break;
				}
				else
				{
					if (rc_buckets[b].texnum == txnum && rc_buckets[b].lm_page == lmpage)
						break;
				}
			}
			if (b == rc_num_buckets)
			{
				if (rc_num_buckets == bucket_cap)
				{
					bucket_cap *= 2;
					rc_buckets = (rc_bucket_t *)R_Realloc (rc_buckets, (size_t)bucket_cap * sizeof(*rc_buckets), "RC_Buckets");
				}
				rc_buckets[b].is_array = is_arr;
				rc_buckets[b].array_idx = aidx;
				rc_buckets[b].texnum = txnum;
				rc_buckets[b].lm_page = lmpage;
				rc_num_buckets++;
			}

			surf_pass[i] = pass;
			surf_bucket[i] = b;
			surf_vbase[i] = total_verts;
			total_verts += poly->numverts;
			total_idx += (poly->numverts - 2) * 3;

			recs[num_recs].surf_idx = i;
			recs[num_recs].chunk_idx = c;
			recs[num_recs].pass = pass;
			recs[num_recs].bucket = b;
			num_recs++;
		}

		for (i = 0; i < rc_num_chunks; i++)
		{
			if (sky_cnt[i]) rc_chunks[i].sky_surfs = (msurface_t **)R_Malloc ((size_t)sky_cnt[i] * sizeof(msurface_t *), "RC_Sky");
			if (refl_cnt[i]) rc_chunks[i].refl_surfs = (msurface_t **)R_Malloc ((size_t)refl_cnt[i] * sizeof(msurface_t *), "RC_Refl");
			if (spec_cnt[i]) rc_chunks[i].special_surfs = (msurface_t **)R_Malloc ((size_t)spec_cnt[i] * sizeof(msurface_t *), "RC_Spec");
			if (lit_op_cnt[i]) rc_chunks[i].lit_opaque_surfs = (msurface_t **)R_Malloc ((size_t)lit_op_cnt[i] * sizeof(msurface_t *), "RC_LitOp");
			if (lit_al_cnt[i]) rc_chunks[i].lit_alpha_surfs = (msurface_t **)R_Malloc ((size_t)lit_al_cnt[i] * sizeof(msurface_t *), "RC_LitAl");
			rc_chunks[i].mins[0] -= 1.0f;
			rc_chunks[i].mins[1] -= 1.0f;
			rc_chunks[i].mins[2] -= 1.0f;
			rc_chunks[i].maxs[0] += 1.0f;
			rc_chunks[i].maxs[1] += 1.0f;
			rc_chunks[i].maxs[2] += 1.0f;
		}
		if (style_cnt)
			rc_style_surfs = (rc_style_surf_t *)R_Malloc ((size_t)style_cnt * sizeof(*rc_style_surfs), "RC_StyleSurfs");

		for (i = 0; i < m->numsurfaces; i++)
		{
			msurface_t	*s = &m->surfaces[i];
			int			c = surf_chunk[i];

			if (c < 0 || !s->polys)
				continue;
			if (s->texinfo->wmat->refl_strength > 0)
				rc_chunks[c].refl_surfs[rc_chunks[c].num_refl++] = s;
			if (s->texinfo->flags & SURF_SKY)
			{
				rc_chunks[c].sky_surfs[rc_chunks[c].num_sky++] = s;
				continue;
			}
			if (surf_pass[i] < 0)
			{
				rc_chunks[c].special_surfs[rc_chunks[c].num_special++] = s;
				continue;
			}
			if (surf_pass[i] == RC_PASS_OPAQUE && R_SurfaceIsLit (s) && s->lightmaptexturenum > 0)
				rc_chunks[c].lit_opaque_surfs[rc_chunks[c].num_lit_opaque++] = s;
			else if (surf_pass[i] == RC_PASS_ALPHA && R_SurfaceIsLit (s) && s->lightmaptexturenum > 0)
				rc_chunks[c].lit_alpha_surfs[rc_chunks[c].num_lit_alpha++] = s;
			if (s->samples && (s->styles[0] != 0 || s->styles[1] != 255))
			{
				rc_style_surfs[rc_num_style_surfs].surf = s;
				rc_style_surfs[rc_num_style_surfs].style_mask = 1;
				rc_num_style_surfs++;
			}
		}

		free (sky_cnt);
		free (refl_cnt);
		free (spec_cnt);
		free (lit_op_cnt);
		free (lit_al_cnt);
	}

	/* Associate world leafs' (cluster, area) with every world chunk whose surface appears in that leaf */
	if (m->numleafs > 0 && m->leafs)
	{
		int	*chunk_clust_cnt = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_ClustCnt");
		int	*chunk_clust_cap = (int *)R_Calloc ((size_t)rc_num_chunks, sizeof(int), "RC_ClustCap");
		int	wchunks = rc_submodels[0].num_chunks;

		for (i = 0; i < m->numleafs; i++)
		{
			const mleaf_t	*leaf = &m->leafs[i];
			int				clust = leaf->cluster;
			int				area = leaf->area;

			if (clust < 0)
				continue;
			for (j = 0; j < leaf->nummarksurfaces; j++)
			{
				int	sidx = (int)(leaf->firstmarksurface[j] - m->surfaces);
				int	c;

				if (sidx < 0 || sidx >= m->numsurfaces)
					continue;
				c = surf_chunk[sidx];
				if (c < 0 || c >= wchunks)
					continue;
				if (area >= 0 && area < MAX_MAP_AREAS)
					rc_chunks[c].area_mask[area >> 5] |= (1u << (area & 31));
				if (chunk_clust_cnt[c] == 0 || rc_chunks[c].clusters[chunk_clust_cnt[c] - 1] != clust)
				{
					if (chunk_clust_cnt[c] == chunk_clust_cap[c])
					{
						chunk_clust_cap[c] = chunk_clust_cap[c] ? chunk_clust_cap[c] * 2 : 16;
						rc_chunks[c].clusters = (int *)R_Realloc (rc_chunks[c].clusters, (size_t)chunk_clust_cap[c] * sizeof(int), "RC_Clusters");
					}
					rc_chunks[c].clusters[chunk_clust_cnt[c]++] = clust;
				}
			}
		}

		for (i = 0; i < wchunks; i++)
		{
			if (chunk_clust_cnt[i] > 1)
			{
				int out_n = 1;
				qsort (rc_chunks[i].clusters, (size_t)chunk_clust_cnt[i], sizeof(int), RC_IntCmp);
				for (j = 1; j < chunk_clust_cnt[i]; j++)
					if (rc_chunks[i].clusters[j] != rc_chunks[i].clusters[out_n - 1])
						rc_chunks[i].clusters[out_n++] = rc_chunks[i].clusters[j];
				rc_chunks[i].num_clusters = out_n;
			}
			else
				rc_chunks[i].num_clusters = chunk_clust_cnt[i];
		}

		free (chunk_clust_cnt);
		free (chunk_clust_cap);
	}

	/* Sort static faces into (chunk, pass, bucket) and build VBO + EBO */
	if (num_recs > 0 && total_verts > 0 && total_idx > 0)
	{
		int	r = 0, idx_pos = 0;

		qsort (recs, (size_t)num_recs, sizeof(*recs), RC_FaceCmp);

		vbuf = (rc_vert_t *)R_Malloc ((size_t)total_verts * sizeof(rc_vert_t), "RC_VBO");
		ibuf = (unsigned *)R_Malloc ((size_t)total_idx * sizeof(unsigned), "RC_IBO");

		for (i = 0; i < num_recs; i++)
		{
			int					sidx = recs[i].surf_idx;
			const msurface_t	*s = &m->surfaces[sidx];
			const glpoly_t		*poly = s->polys;
			const rc_tex_entry_t *te = &tex_entries[surf_tex_idx[sidx]];
			float				tlayer = (te->array_idx >= 0) ? (float)te->layer_idx : 0.0f;
			float				lmlayer = (R_SurfaceIsLit (s) && s->lightmaptexturenum > 0) ? (float)s->lightmaptexturenum : 0.0f;
			int					vb = surf_vbase[sidx];

			for (j = 0; j < poly->numverts; j++)
			{
				const float *sv = poly->verts[j];
				rc_vert_t	*dv = &vbuf[vb + j];
				dv->xyz[0] = sv[0];
				dv->xyz[1] = sv[1];
				dv->xyz[2] = sv[2];
				dv->st[0] = sv[3];
				dv->st[1] = sv[4];
				dv->lm[0] = sv[5];
				dv->lm[1] = sv[6];
				dv->tex_layer = tlayer;
				dv->lm_layer = lmlayer;
			}
		}

		/* Count and populate chunk runs */
		while (r < num_recs)
		{
			int	c = recs[r].chunk_idx;
			int	pass = recs[r].pass;
			int	b = recs[r].bucket;
			int	r_end = r;
			int	first_idx = idx_pos;
			rc_run_t *run;

			while (r_end < num_recs &&
				   recs[r_end].chunk_idx == c &&
				   recs[r_end].pass == pass &&
				   recs[r_end].bucket == b)
			{
				int				sidx = recs[r_end].surf_idx;
				const glpoly_t	*poly = m->surfaces[sidx].polys;
				int				vb = surf_vbase[sidx];

				for (j = 1; j < poly->numverts - 1; j++)
				{
					ibuf[idx_pos++] = (unsigned)vb;
					ibuf[idx_pos++] = (unsigned)(vb + j);
					ibuf[idx_pos++] = (unsigned)(vb + j + 1);
				}
				r_end++;
			}

			rc_chunks[c].runs[pass] = (rc_run_t *)R_Realloc (rc_chunks[c].runs[pass],
				(size_t)(rc_chunks[c].num_runs[pass] + 1) * sizeof(rc_run_t), "RC_Runs");
			run = &rc_chunks[c].runs[pass][rc_chunks[c].num_runs[pass]++];
			run->pass = pass;
			run->bucket = b;
			run->first_idx = first_idx;
			run->num_idx = idx_pos - first_idx;
			run->offset_bytes = first_idx * 4;
			r = r_end;
		}

		GLB_CreateStatic (&rc_vbo, GLC_ARRAY_BUFFER, vbuf, total_verts * (int)sizeof(rc_vert_t));
		GLB_CreateStatic (&rc_ibo, GLC_ELEMENT_ARRAY_BUFFER, ibuf, total_idx * (int)sizeof(unsigned));
		free (vbuf);
		free (ibuf);
	}

	/* Ensure bucket run counts buffer is large enough */
	{
		size_t bsz = (size_t)(rc_num_buckets ? rc_num_buckets : 1) * sizeof(int);
		rc_bucket_run_counts = (int *)R_Realloc (rc_bucket_run_counts, bsz, "RC_BucketRuns");
		rc_bucket_starts = (int *)R_Realloc (rc_bucket_starts, bsz, "RC_BucketStarts");
		rc_bucket_write = (int *)R_Realloc (rc_bucket_write, bsz, "RC_BucketWrite");
		rc_bucket_tris = (int *)R_Realloc (rc_bucket_tris, bsz, "RC_BucketTris");
	}

	for (i = 0; i < MAX_LIGHTSTYLES; i++)
		rc_style_last[i] = 3.0f;

	rc_model = m;
	rc_surfaces = m->surfaces;
	rc_built = (rc_vbo.id != 0 && rc_ibo.id != 0);
	rc_built_texarray = want_array;

	/* Evict duplicate 2D lightmap pages (and 2D wall textures only when dynamic lights cannot restore them).
	 * When gl_dynamic is active and gl_flashblend is off, R_DrawChunkDlightOpaque / R_DrawChunkDlightAlpha draw
	 * lit world faces through 2D textures; evicting 2D walls at load would cause 100-500 ms mid-gunfight stalls
	 * as GL_RestoreEvictedWall_ synchronously re-decodes and mipmaps 10-25 textures on the first shot per room. */
	if (rc_built && want_array && lm_arr_ok)
	{
		int			npages = LM_NumPages ();
		byte		*tex_keep_2d = (byte *)R_Calloc ((size_t)(num_tex_entries > 0 ? num_tex_entries : 1), 1, "RC_TexKeep2D");
		byte		*lm_keep_2d = (byte *)R_Calloc ((size_t)(npages > 0 ? npages : 1), 1, "RC_LMKeep2D");
		int			ev_tex = 0, ev_lm = 0;
		qboolean	has_props = RW_MapHasProps ();
		qboolean	dlights_need_2d = (!gl_flashblend->value && R_GLDynamicFull ()) ? true : false;

		for (i = 0; i < m->numsurfaces; i++)
		{
			const msurface_t *s = &m->surfaces[i];
			int tidx = surf_tex_idx[i];
			int pg = s->lightmaptexturenum;
			qboolean keep = false;

			if (surf_sub[i] != 0 || surf_pass[i] < 0)
				keep = true;
			else if (s->texinfo && s->texinfo->wmat && s->texinfo->wmat->refl_strength > 0)
				keep = true;
			else if (has_props && s->texinfo && (s->texinfo->flags & SURF_ALPHA))
				keep = true;
			else if (tidx < 0 || tex_entries[tidx].array_idx < 0)
				keep = true;

			if (keep)
			{
				if (tidx >= 0 && tidx < num_tex_entries)
					tex_keep_2d[tidx] = 1;
				/* Keep every frame in an animated texture ring used by brush/non-chunked surfaces */
				if (!dlights_need_2d && s->texinfo && s->texinfo->next)
				{
					const mtexinfo_t *anim = s->texinfo->next;
					int steps = 0;
					while (anim && anim != s->texinfo && steps++ < 64)
					{
						if (anim->image)
						{
							int k;
							for (k = 0; k < num_tex_entries; k++)
							{
								if (tex_entries[k].img == anim->image)
								{
									tex_keep_2d[k] = 1;
									break;
								}
							}
						}
						anim = anim->next;
					}
				}
				if (pg > 0 && pg < npages)
					lm_keep_2d[pg] = 1;
			}
		}

		if (!dlights_need_2d)
		{
			for (i = 0; i < num_tex_entries; i++)
			{
				image_t *img = tex_entries[i].img;

				if (!tex_keep_2d[i] && tex_entries[i].array_idx >= 0 && img && !img->scrap
					&& img->name[0] != '*' && img->type == it_wall)
				{
					GL_EvictWall2D (img);
					ev_tex++;
				}
			}
		}
		for (i = 1; i < npages; i++)
		{
			if (!lm_keep_2d[i])
			{
				LM_Evict2DPage (i);
				ev_lm++;
			}
		}
		free (tex_keep_2d);
		free (lm_keep_2d);
		R_Printf (PRINT_DEVELOPER, "chunked world VRAM: evicted %d/%d duplicate 2D wall textures, %d/%d duplicate 2D lightmap pages\n",
			ev_tex, num_tex_entries, ev_lm, npages > 1 ? npages - 1 : 0);
	}

	R_Printf (PRINT_DEVELOPER, "chunked world: %d chunks (%d submodels), %d tex arrays, %d buckets, lm_pages=%d lm_arr=%u multi=%d, %d verts, %d tris (%s)\n",
		rc_num_chunks, rc_num_submodels, rc_num_tex_arrays, rc_num_buckets, LM_NumPages(), (unsigned)rc_lm_array, (int)glcaps.multi_draw_elements,
		total_verts, total_idx / 3, want_array ? "texture arrays" : "2D batches");

	free (surf_tex_idx);
	free (tex_entries);
	free (surf_sub);
	free (surf_chunk);
	free (surf_pass);
	free (surf_bucket);
	free (cells);
	free (recs);
	free (surf_vbase);
}

void RC_Build (model_t *m)
{
	qboolean want_array = (!r_worldtexarray || r_worldtexarray->value != 0);

	RC_Free ();
	RC_BuildChunksAndBuffers (m, want_array);
}

/* ---- Per-frame Lightmap Sync ---- */
static void RC_SyncOneSurfaceLM (msurface_t *s, qboolean *bound_lm_array)
{
	int w = (s->extents[0] >> 4) + 1;
	int h = (s->extents[1] >> 4) + 1;
	int bw = LM_BlockWidth ();
	int bh = LM_BlockHeight ();
	int need, saved_dl;

	if (w <= 0 || h <= 0 || w > bw || h > bh)
		return;
	need = w * h * 4;
	if (need > rc_lm_sync_cap)
	{
		rc_lm_sync_buf = (byte *)R_Realloc (rc_lm_sync_buf, (size_t)need, "RC_LMSync");
		rc_lm_sync_cap = need;
	}
	saved_dl = s->dlightframe;
	if (saved_dl == r_framecount)
		s->dlightframe = 0;
	R_BuildLightMap (s, rc_lm_sync_buf, w * 4);
	s->dlightframe = saved_dl;
	R_SetCacheState (s);

	if (rc_lm_array && s->lightmaptexturenum < rc_lm_pages)
	{
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_lm_array);
		qglTexSubImage3D (GL_TEXTURE_2D_ARRAY, 0, s->light_s, s->light_t, s->lightmaptexturenum, w, h, 1, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, rc_lm_sync_buf);
		*bound_lm_array = true;
	}
	LM_UploadPageSubRect (s->lightmaptexturenum, s->light_s, s->light_t, w, h, rc_lm_sync_buf);
}

static void RC_SyncLightmaps (void)
{
	int			i, any_style = 0, k;
	qboolean	bound_lm_array = false;
	const lightstyle_t *ls = r_newrefdef.lightstyles;

	if (ls)
	{
		for (i = 0; i < MAX_LIGHTSTYLES; i++)
		{
			if (ls[i].white != rc_style_last[i])
			{
				rc_style_last[i] = ls[i].white;
				rc_style_dirty[i] = 1;
				any_style = 1;
			}
			else
				rc_style_dirty[i] = 0;
		}
	}

	if (any_style && rc_num_style_surfs > 0)
	{
		for (i = 0; i < rc_num_style_surfs; i++)
		{
			msurface_t	*s = rc_style_surfs[i].surf;
			qboolean	changed = false;

			if (!s->samples || s->lightmaptexturenum <= 0)
				continue;
			for (k = 0; k < MAXLIGHTMAPS && s->styles[k] != 255; k++)
			{
				if (s->styles[k] < MAX_LIGHTSTYLES && rc_style_dirty[s->styles[k]])
				{
					changed = true;
					break;
				}
			}
			if (!changed)
				continue;
			RC_SyncOneSurfaceLM (s, &bound_lm_array);
		}
	}

	if (rc_num_dirty_surfs > 0)
	{
		for (i = 0; i < rc_num_dirty_surfs; i++)
		{
			msurface_t *s = rc_dirty_surfs[i];

			if (!s || !(s->flags & 0x100) || !s->samples || s->lightmaptexturenum <= 0)
				continue;
			s->flags &= ~0x100;
			RC_SyncOneSurfaceLM (s, &bound_lm_array);
		}
		rc_num_dirty_surfs = 0;
	}
	if (bound_lm_array)
	{
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
		gl_state.currenttextures[1] = -1;
		GL_SelectTexture (GL_TEXTURE0_SGIS);
	}
}

/* ---- Visibility & Batch Submission ---- */
static void RC_PushVisChunk (const rc_chunk_t *ch)
{
	if (rc_num_vis_chunks == rc_cap_vis_chunks)
	{
		rc_cap_vis_chunks = rc_cap_vis_chunks ? rc_cap_vis_chunks * 2 : 512;
		rc_vis_chunks = (const rc_chunk_t **)R_Realloc ((void *)rc_vis_chunks, (size_t)rc_cap_vis_chunks * sizeof(*rc_vis_chunks), "RC_Vis");
	}
	rc_vis_chunks[rc_num_vis_chunks++] = ch;
}

static qboolean RC_ChunkAreaVisible (const rc_chunk_t *ch)
{
	int	w;

	if (!r_newrefdef.areabits)
		return true;
	for (w = 0; w < (MAX_MAP_AREAS + 31) / 32; w++)
	{
		unsigned ab;
		memcpy (&ab, &r_newrefdef.areabits[w * 4], 4);
		if (ch->area_mask[w] & ab)
			return true;
	}
	return false;
}

static qboolean RC_ChunkPVSVisible (const rc_chunk_t *ch, const byte *pvs)
{
	int	i;

	if (!pvs)
		return true;
	for (i = 0; i < ch->num_clusters; i++)
	{
		int c = ch->clusters[i];
		if (pvs[c >> 3] & (1 << (c & 7)))
			return true;
	}
	return false;
}

static qboolean RC_BoxOverlapsDlight (const vec3_t mins, const vec3_t maxs)
{
	int	i, nd = r_newrefdef.num_dlights > MAX_DLIGHTS ? MAX_DLIGHTS : r_newrefdef.num_dlights;

	for (i = 0; i < nd; i++)
	{
		const dlight_t *dl = &r_newrefdef.dlights[i];
		float r = dl->intensity;
		if (dl->origin[0] + r >= mins[0] && dl->origin[0] - r <= maxs[0] &&
			dl->origin[1] + r >= mins[1] && dl->origin[1] - r <= maxs[1] &&
			dl->origin[2] + r >= mins[2] && dl->origin[2] - r <= maxs[2])
			return true;
	}
	return false;
}

static void RC_DrawPassSubset (int pass, const rc_chunk_t *const *chunks, int nchunks, int allow_fl)
{
	rc_shader_t	*sh_arr = (pass == RC_PASS_ALPHA) ? &rc_sh_arr_alpha : &rc_sh_arr_opaque;
	rc_shader_t	*sh_2d = (pass == RC_PASS_ALPHA) ? &rc_sh_2d_alpha : &rc_sh_2d_opaque;
	int			total_runs = 0, b, i, j, cur_pos = 0;
	qboolean	using_arr = rc_built_texarray && rc_lm_array && sh_arr->ready;
	rc_shader_t	*active_sh = NULL;

	if (!nchunks || !rc_num_buckets)
		return;

	memset (rc_bucket_run_counts, 0, (size_t)rc_num_buckets * sizeof(int));
	memset (rc_bucket_tris, 0, (size_t)rc_num_buckets * sizeof(int));
	for (i = 0; i < nchunks; i++)
	{
		const rc_chunk_t *ch = chunks[i];
		for (j = 0; j < ch->num_runs[pass]; j++)
		{
			const rc_run_t *run = &ch->runs[pass][j];
			rc_bucket_run_counts[run->bucket]++;
			rc_bucket_tris[run->bucket] += run->num_idx / 3;
			total_runs++;
		}
	}
	if (!total_runs)
		return;

	if (total_runs > rc_multi_cap)
	{
		rc_multi_cap = total_runs;
		rc_multi_counts = (GLsizei *)R_Realloc (rc_multi_counts, (size_t)rc_multi_cap * sizeof(GLsizei), "RC_MCounts");
		rc_multi_offsets = (const void **)R_Realloc ((void *)rc_multi_offsets, (size_t)rc_multi_cap * sizeof(void *), "RC_MOffs");
	}

	for (b = 0; b < rc_num_buckets; b++)
	{
		rc_bucket_starts[b] = cur_pos;
		rc_bucket_write[b] = cur_pos;
		cur_pos += rc_bucket_run_counts[b];
	}

	for (i = 0; i < nchunks; i++)
	{
		const rc_chunk_t *ch = chunks[i];
		for (j = 0; j < ch->num_runs[pass]; j++)
		{
			const rc_run_t *run = &ch->runs[pass][j];
			int pos = rc_bucket_write[run->bucket]++;
			rc_multi_counts[pos] = (GLsizei)run->num_idx;
			rc_multi_offsets[pos] = (const void *)(size_t)run->offset_bytes;
		}
	}

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rc_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, rc_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, RC_VERT_BYTES, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, RC_VERT_BYTES, (const void *)12);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, RC_VERT_BYTES, (const void *)20);
	qglEnableVertexAttribArray (RC_A_LAYERS);
	qglVertexAttribPointer (RC_A_LAYERS, 2, GL_FLOAT, GL_FALSE, RC_VERT_BYTES, (const void *)28);

	/* Submit one MultiDraw per non-empty bucket */
	for (b = 0; b < rc_num_buckets; b++)
	{
		const rc_bucket_t	*bk = &rc_buckets[b];
		rc_shader_t			*want_sh;
		int					nruns = rc_bucket_run_counts[b];
		int					start = rc_bucket_starts[b];

		if (nruns <= 0)
			continue;

		want_sh = (using_arr && bk->is_array) ? sh_arr : sh_2d;
		if (want_sh != active_sh)
		{
			active_sh = want_sh;
			GLP_Use (&active_sh->prog);
			GLP_Set1i (&active_sh->prog, active_sh->u_tex, 0);
			GLP_Set1i (&active_sh->prog, active_sh->u_lm, 1);
			GLP_Set1f (&active_sh->prog, active_sh->u_fogon, R_FogOn () ? 1.0f : 0.0f);
			GLP_Set1f (&active_sh->prog, active_sh->u_inv_intensity, gl_state.inverse_intensity);
			FL_ApplyUniforms (&active_sh->prog, &active_sh->fl, allow_fl);

			if (active_sh == sh_arr)
			{
				GL_SelectTexture (GL_TEXTURE1_SGIS);
				qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_lm_array);
			}
		}

		if (active_sh == sh_arr)
		{
			GL_SelectTexture (GL_TEXTURE0_SGIS);
			qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_tex_arrays[bk->array_idx].gltex);
		}
		else
		{
			GL_MBind (GL_TEXTURE0_SGIS, bk->texnum);
			GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (bk->lm_page > 0 ? bk->lm_page : 1));
		}

		if (glcaps.multi_draw_elements && qglMultiDrawElements)
		{
			qglMultiDrawElements (GL_TRIANGLES, &rc_multi_counts[start], GL_UNSIGNED_INT, &rc_multi_offsets[start], nruns);
			PROF_COUNT (PROFC_WORLD_DRAWS, 1);
			if (pass == RC_PASS_ALPHA)
				PROF_COUNT (PROFC_ALPHA_DRAWS, 1);
		}
		else
		{
			int k;
			for (k = 0; k < nruns; k++)
			{
				qglDrawElements (GL_TRIANGLES, rc_multi_counts[start + k], GL_UNSIGNED_INT, rc_multi_offsets[start + k]);
				PROF_COUNT (PROFC_WORLD_DRAWS, 1);
				if (pass == RC_PASS_ALPHA)
					PROF_COUNT (PROFC_ALPHA_DRAWS, 1);
			}
		}
		PROF_COUNT (PROFC_WORLD_TRIS, rc_bucket_tris[b]);
	}

	if (rc_built_texarray)
	{
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
	}
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
	GL_SelectTexture (GL_TEXTURE0_SGIS);

	GLP_Use (NULL);
	qglDisableVertexAttribArray (RC_A_LAYERS);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLV_Invalidate ();
}

static void RC_DrawPass (int pass)
{
	if (!rc_num_vis_chunks || !rc_num_buckets)
		return;

	/* When projected flashlights are active, partition visible chunks so chunks outside all flashlight cones skip shadow/cookie math */
	if (FL_ActiveCount () > 0 && (!r_fl_opt || r_fl_opt->value != 0.0f))
	{
		int i, n_lit = 0, n_unlit = 0;

		if (rc_num_vis_chunks > rc_cap_vis_fl)
		{
			rc_cap_vis_fl = rc_num_vis_chunks;
			rc_vis_fl_lit = (const rc_chunk_t **)R_Realloc ((void *)rc_vis_fl_lit, (size_t)rc_cap_vis_fl * sizeof(*rc_vis_fl_lit), "RC_VisFlLit");
			rc_vis_fl_unlit = (const rc_chunk_t **)R_Realloc ((void *)rc_vis_fl_unlit, (size_t)rc_cap_vis_fl * sizeof(*rc_vis_fl_unlit), "RC_VisFlUnlit");
		}
		for (i = 0; i < rc_num_vis_chunks; i++)
		{
			const rc_chunk_t *ch = rc_vis_chunks[i];
			if (FL_AnyCullBox (ch->mins, ch->maxs))
				rc_vis_fl_unlit[n_unlit++] = ch;
			else
				rc_vis_fl_lit[n_lit++] = ch;
		}
		if (n_unlit > 0)
			RC_DrawPassSubset (pass, rc_vis_fl_unlit, n_unlit, 0);
		if (n_lit > 0)
			RC_DrawPassSubset (pass, rc_vis_fl_lit, n_lit, 1);
		return;
	}

	RC_DrawPassSubset (pass, rc_vis_chunks, rc_num_vis_chunks, 1);
}

static void RC_QueueChunkExtras (const rc_chunk_t *ch, qboolean check_dlights)
{
	int	j;

	for (j = 0; j < ch->num_sky; j++)
		R_AddSkySurface (ch->sky_surfs[j]);
	for (j = 0; j < ch->num_refl; j++)
		R_AddReflSurface (ch->refl_surfs[j]);
	for (j = 0; j < ch->num_special; j++)
	{
		msurface_t *s = ch->special_surfs[j];
		if (s->plane)
		{
			float dist = DotProduct (r_origin, s->plane->normal) - s->plane->dist;
			int side_flag = (dist >= 0.0f) ? 0 : SURF_PLANEBACK;
			if ((s->flags & SURF_PLANEBACK) != side_flag)
				continue;
		}
		R_QueueDynamicWorldSurface (s);
	}

	if (check_dlights && RC_BoxOverlapsDlight (ch->mins, ch->maxs))
	{
		for (j = 0; j < ch->num_lit_opaque; j++)
		{
			msurface_t *s = ch->lit_opaque_surfs[j];
			if (s->dlightframe == r_framecount)
			{
				if (rc_num_dl_opaque == rc_cap_dl_opaque)
				{
					rc_cap_dl_opaque = rc_cap_dl_opaque ? rc_cap_dl_opaque * 2 : 128;
					rc_dl_opaque = (msurface_t **)R_Realloc (rc_dl_opaque, (size_t)rc_cap_dl_opaque * sizeof(*rc_dl_opaque), "RC_DLOp");
				}
				rc_dl_opaque[rc_num_dl_opaque++] = s;
			}
		}
		for (j = 0; j < ch->num_lit_alpha; j++)
		{
			msurface_t *s = ch->lit_alpha_surfs[j];
			if (s->dlightframe == r_framecount)
			{
				if (rc_num_dl_alpha == rc_cap_dl_alpha)
				{
					rc_cap_dl_alpha = rc_cap_dl_alpha ? rc_cap_dl_alpha * 2 : 128;
					rc_dl_alpha = (msurface_t **)R_Realloc (rc_dl_alpha, (size_t)rc_cap_dl_alpha * sizeof(*rc_dl_alpha), "RC_DLAl");
				}
				rc_dl_alpha[rc_num_dl_alpha++] = s;
			}
		}
	}
}

qboolean RC_DrawWorld (void)
{
	qboolean	want_texarray = (!r_worldtexarray || r_worldtexarray->value != 0);
	qboolean	check_dlights;
	const byte	*pvs = NULL;
	int			i, k, nsubs;

	if (!r_worldfast || !r_worldfast->value
		|| !glcaps.gpu_ok || !qglMTexCoord2fSGIS || !qglClientActiveTextureARB
		|| gl_lightmap->value || gl_saturatelighting->value || r_fullbright->value || gl_showtris->value
		|| gl_monolightmap->string[0] != '0'
		|| (r_worldshader && r_worldshader->value) || RW_OverlayPathOn () || R_HideFacesActive ()
		|| !r_worldmodel || r_worldmodel->numovlsurfaces > 0)
	{
		GL_RestoreAllEvictedWalls ();
		LM_RestoreAllEvictedPages ();
		return false;
	}

	if (!rc_built || rc_surfaces != r_worldmodel->surfaces || rc_built_texarray != want_texarray)
	{
		if (rc_built && rc_surfaces == r_worldmodel->surfaces && rc_built_texarray && !want_texarray)
		{
			GL_RestoreAllEvictedWalls ();
			LM_RestoreAllEvictedPages ();
		}
		RC_Free ();
		RC_BuildChunksAndBuffers (r_worldmodel, want_texarray);
		if (!rc_built)
		{
			GL_RestoreAllEvictedWalls ();
			LM_RestoreAllEvictedPages ();
			return false;
		}
	}

	RC_SyncLightmaps ();

	rc_num_vis_chunks = 0;
	rc_num_dl_opaque = 0;
	rc_num_dl_alpha = 0;
	check_dlights = (!gl_flashblend->value && R_GLDynamicFull () && r_newrefdef.num_dlights > 0);

	/* Resolve PVS if enabled */
	if (!r_novis->value && r_viewcluster != -1 && r_worldmodel->vis)
	{
		pvs = Mod_ClusterPVS (r_viewcluster, r_worldmodel);
		if (r_viewcluster2 != r_viewcluster)
		{
			int bytes = (r_worldmodel->vis->numclusters + 7) / 8;
			int numlongs = (bytes + 3) / 4;
			int need = numlongs * 4;
			const byte *pvs2;

			if (need < 4) need = 4;
			if (need > rc_fatvis_cap)
			{
				rc_fatvis = (byte *)R_Realloc (rc_fatvis, (size_t)need, "RC_FatPVS");
				rc_fatvis_cap = need;
			}
			memset (rc_fatvis, 0, (size_t)need);
			memcpy (rc_fatvis, pvs, (size_t)bytes);
			pvs2 = Mod_ClusterPVS (r_viewcluster2, r_worldmodel);
			for (i = 0; i < numlongs; i++)
				((int *)rc_fatvis)[i] |= ((const int *)pvs2)[i];
			pvs = rc_fatvis;
		}
	}

	/* Ensure the opaque world shader is ready before claiming ownership of world drawing */
	if (!RC_EnsureShader (&rc_sh_2d_opaque, "rc_2d_opaque", ""))
	{
		GL_RestoreAllEvictedWalls ();
		LM_RestoreAllEvictedPages ();
		return false;
	}
	if (rc_built_texarray && !RC_EnsureShader (&rc_sh_arr_opaque, "rc_arr_opaque", "#extension GL_EXT_texture_array : enable\n#define TEX_ARRAY\n"))
	{
		GL_RestoreAllEvictedWalls ();
		LM_RestoreAllEvictedPages ();
		return false;
	}

	/* Collect visible world chunks (*0). When the map has .tga.props shader/normal materials,
	 * open RW_Begin so special_surfs queue cleanly into the world PROPS/NORMAL shader batches. */
	if (RW_MapHasProps ())
		RW_Begin ();

	nsubs = rc_submodels ? rc_num_submodels : 0;
	if (nsubs > 0)
	{
		int c0 = rc_submodels[0].first_chunk;
		int cn = rc_submodels[0].num_chunks;
		for (i = 0; i < cn; i++)
		{
			rc_chunk_t *ch = &rc_chunks[c0 + i];
			if (!RC_ChunkAreaVisible (ch))
				continue;
			if (pvs && !RC_ChunkPVSVisible (ch, pvs))
				continue;
			if (R_CullBox (ch->mins, ch->maxs))
				continue;
			RC_PushVisChunk (ch);
			RC_QueueChunkExtras (ch, check_dlights);
		}
	}

	/* Reset merged entity flags and collect identity-transform static submodels (*1..*N) */
	R_MarkEntityMergedInWorld (-1, r_newrefdef.num_entities);
	if (r_drawentities->value && r_newrefdef.num_entities > 0)
	{
		for (i = 0; i < r_newrefdef.num_entities; i++)
		{
			entity_t	*ent = &r_newrefdef.entities[i];
			model_t		*mod;
			int			sub_idx, c0, cn, nd;

			if (!R_IsIdentityStaticBModel (ent))
				continue;

			mod = (model_t *)ent->model;
			if (!mod->submodels || !mod->nummodelsurfaces)
				continue;

			/* Locate submodel index from submodel face offset */
			sub_idx = -1;
			if (mod->name[0] == '*')
			{
				int cand = atoi (mod->name + 1);
				if (cand > 0 && cand < nsubs &&
					r_worldmodel->submodels[cand].firstface == mod->firstmodelsurface &&
					r_worldmodel->submodels[cand].numfaces == mod->nummodelsurfaces)
					sub_idx = cand;
			}
			if (sub_idx < 0)
			{
				for (sub_idx = 1; sub_idx < nsubs; sub_idx++)
				{
					if (r_worldmodel->submodels[sub_idx].firstface == mod->firstmodelsurface &&
						r_worldmodel->submodels[sub_idx].numfaces == mod->nummodelsurfaces)
						break;
				}
			}
			if (sub_idx < 0 || sub_idx >= nsubs)
				continue;

			R_MarkEntityMergedInWorld (i, r_newrefdef.num_entities);
			if (R_CullBox (mod->mins, mod->maxs))
				continue;

			if (check_dlights && mod->firstnode >= 0 && RC_BoxOverlapsDlight (mod->mins, mod->maxs))
			{
				nd = r_newrefdef.num_dlights > MAX_DLIGHTS ? MAX_DLIGHTS : r_newrefdef.num_dlights;
				for (k = 0; k < nd; k++)
					R_MarkLights (&r_newrefdef.dlights[k], r_newrefdef.dlights[k].origin, 1u << k, mod->nodes + mod->firstnode);
			}

			c0 = rc_submodels[sub_idx].first_chunk;
			cn = rc_submodels[sub_idx].num_chunks;
			for (k = 0; k < cn; k++)
			{
				rc_chunk_t *ch = &rc_chunks[c0 + k];
				if (R_CullBox (ch->mins, ch->maxs))
					continue;
				RC_PushVisChunk (ch);
				RC_QueueChunkExtras (ch, check_dlights);
			}
		}
	}

	/* Draw opaque world + static submodels */
	qglDisable (GL_BLEND);
	qglDepthMask (1);
	RC_DrawPass (RC_PASS_OPAQUE);

	/* Flush batched .tga.props / normal-mapped opaque surfaces */
	if (RW_MapHasProps ())
	{
		GL_EnableMultitexture (true);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : GL_MODULATE);
		RW_Flush ();
		GL_EnableMultitexture (false);
	}

	/* Dynamic light overlay for lit opaque faces */
	if (rc_num_dl_opaque > 0)
	{
		qglDepthFunc (GL_EQUAL);
		qglDepthMask (0);
		GL_EnableMultitexture (true);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : GL_MODULATE);
		for (i = 0; i < rc_num_dl_opaque; i++)
			R_DrawChunkDlightOpaque (rc_dl_opaque[i]);
		GL_EnableMultitexture (false);
		qglDepthMask (1);
		qglDepthFunc (GL_LEQUAL);
	}

	return true;
}

void RC_FlushAlpha (void)
{
	int	i;

	if (!rc_num_vis_chunks)
		return;

	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglEnable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
	qglDepthMask (1);

	RC_DrawPass (RC_PASS_ALPHA);

	qglDisable (GL_BLEND);

	if (rc_num_dl_alpha > 0)
	{
		qglDepthFunc (GL_EQUAL);
		qglDepthMask (0);
		for (i = 0; i < rc_num_dl_alpha; i++)
			R_DrawChunkDlightAlpha (rc_dl_alpha[i]);
		qglDepthMask (1);
		qglDepthFunc (GL_LEQUAL);
	}
}

static int RC_TransCmp (const void *a, const void *b)
{
	const rc_trans_sort_t *ta = (const rc_trans_sort_t *)a;
	const rc_trans_sort_t *tb = (const rc_trans_sort_t *)b;
	if (ta->dist2 > tb->dist2) return -1;
	if (ta->dist2 < tb->dist2) return 1;
	return 0;
}

void RC_FlushTrans (void)
{
	int			i, j, p, k = 0;
	qboolean	using_arr = rc_built_texarray && rc_lm_array && rc_sh_arr_trans.ready;
	rc_shader_t	*active_sh = NULL;
	float		active_alpha = -1.0f;
	int			active_fl = -1;
	int			fl_has = FL_ActiveCount () > 0 ? 1 : 0;
	int			fl_cull_en = (fl_has && (!r_fl_opt || r_fl_opt->value != 0.0f)) ? 1 : 0;

	if (!rc_num_vis_chunks || !rc_num_buckets || !rc_sh_2d_trans.ready)
		return;

	for (i = 0; i < rc_num_vis_chunks; i++)
	{
		const rc_chunk_t *ch = rc_vis_chunks[i];
		float dx, dy, dz;

		if (ch->num_runs[RC_PASS_TRANS33] == 0 && ch->num_runs[RC_PASS_TRANS66] == 0)
			continue;
		if (k == rc_trans_cap)
		{
			rc_trans_cap = rc_trans_cap ? rc_trans_cap * 2 : 64;
			rc_trans_order = (rc_trans_sort_t *)R_Realloc (rc_trans_order, (size_t)rc_trans_cap * sizeof(*rc_trans_order), "RC_TransSort");
		}
		dx = 0.5f * (ch->mins[0] + ch->maxs[0]) - r_origin[0];
		dy = 0.5f * (ch->mins[1] + ch->maxs[1]) - r_origin[1];
		dz = 0.5f * (ch->mins[2] + ch->maxs[2]) - r_origin[2];
		rc_trans_order[k].ch = ch;
		rc_trans_order[k].dist2 = dx * dx + dy * dy + dz * dz;
		k++;
	}

	if (!k)
		return;

	if (k > 1)
		qsort (rc_trans_order, (size_t)k, sizeof(*rc_trans_order), RC_TransCmp);

	qglDepthMask (0);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, rc_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, rc_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, RC_VERT_BYTES, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, RC_VERT_BYTES, (const void *)12);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, RC_VERT_BYTES, (const void *)20);
	qglEnableVertexAttribArray (RC_A_LAYERS);
	qglVertexAttribPointer (RC_A_LAYERS, 2, GL_FLOAT, GL_FALSE, RC_VERT_BYTES, (const void *)28);

	for (i = 0; i < k; i++)
	{
		const rc_chunk_t *ch = rc_trans_order[i].ch;
		int want_fl = fl_has ? (fl_cull_en ? (!FL_AnyCullBox (ch->mins, ch->maxs) ? 1 : 0) : 1) : 0;
		for (p = RC_PASS_TRANS33; p <= RC_PASS_TRANS66; p++)
		{
			float a = (p == RC_PASS_TRANS33) ? 0.33f : 0.66f;
			for (j = 0; j < ch->num_runs[p]; j++)
			{
				const rc_run_t		*run = &ch->runs[p][j];
				const rc_bucket_t	*bk = &rc_buckets[run->bucket];
				rc_shader_t			*want_sh = (using_arr && bk->is_array) ? &rc_sh_arr_trans : &rc_sh_2d_trans;

				if (want_sh != active_sh)
				{
					active_sh = want_sh;
					GLP_Use (&active_sh->prog);
					GLP_Set1i (&active_sh->prog, active_sh->u_tex, 0);
					GLP_Set1i (&active_sh->prog, active_sh->u_lm, 1);
					GLP_Set1f (&active_sh->prog, active_sh->u_fogon, R_FogOn () ? 1.0f : 0.0f);
					GLP_Set1f (&active_sh->prog, active_sh->u_inv_intensity, gl_state.inverse_intensity);
					FL_ApplyUniforms (&active_sh->prog, &active_sh->fl, want_fl);
					active_fl = want_fl;
					active_alpha = -1.0f;
					if (active_sh == &rc_sh_arr_trans)
					{
						GL_SelectTexture (GL_TEXTURE1_SGIS);
						qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_lm_array);
					}
				}
				else if (want_fl != active_fl)
				{
					FL_ApplyUniforms (&active_sh->prog, &active_sh->fl, want_fl);
					active_fl = want_fl;
				}
				if (a != active_alpha)
				{
					active_alpha = a;
					GLP_Set1f (&active_sh->prog, active_sh->u_alpha, a);
				}

				if (active_sh == &rc_sh_arr_trans)
				{
					GL_SelectTexture (GL_TEXTURE0_SGIS);
					qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_tex_arrays[bk->array_idx].gltex);
				}
				else
				{
					GL_MBind (GL_TEXTURE0_SGIS, bk->texnum);
					GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (bk->lm_page > 0 ? bk->lm_page : 1));
				}

				qglDrawElements (GL_TRIANGLES, run->num_idx, GL_UNSIGNED_INT, (const void *)(size_t)run->offset_bytes);
				PROF_COUNT (PROFC_ALPHA_DRAWS, 1);
				PROF_COUNT (PROFC_WORLD_TRIS, run->num_idx / 3);
			}
		}
	}

	if (rc_built_texarray)
	{
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
	}
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
	GL_SelectTexture (GL_TEXTURE0_SGIS);

	GLP_Use (NULL);
	qglDisableVertexAttribArray (RC_A_LAYERS);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLV_Invalidate ();

	qglDepthMask (1);
	GL_TexEnv (GL_MODULATE);
	qglColor4f (1, 1, 1, 1);
}

static qboolean RC_EnsureArrDepthShader (void)
{
	const char *attribs[16];

	if (rc_sh_arr_depth_ready)
		return true;
	if (rc_sh_arr_depth_failed || !glcaps.texture_2d_array)
		return false;

	memset ((void *)attribs, 0, sizeof(attribs));
	attribs[RC_A_LAYERS] = "a_layers";
	if (!GLP_Build (&rc_sh_arr_depth_alpha, "rc_arr_depth_alpha", rc_arr_depth_vs, rc_arr_depth_fs,
		"#extension GL_EXT_texture_array : enable\n", attribs, 11))
	{
		rc_sh_arr_depth_failed = true;
		return false;
	}
	rc_sh_arr_depth_u_tex = GLP_Uniform (&rc_sh_arr_depth_alpha, "u_tex");
	rc_sh_arr_depth_ready = true;
	return true;
}

void RC_WarmShadowShader (void)
{
	if (rc_built && rc_built_texarray && r_worldfast && r_worldfast->value)
		RC_EnsureArrDepthShader ();
}

qboolean RC_DrawShadowDepth (void)
{
	int			i, j, b, nsubs, total_op = 0, total_al = 0;
	int			saved_vis = rc_num_vis_chunks;
	qboolean	using_arr = rc_built_texarray && RC_EnsureArrDepthShader ();
	const byte	*fl_pvs = (!r_fl_opt || r_fl_opt->value != 0.0f) ? FL_CullPVS () : NULL;

	if (!rc_built || !r_worldmodel || rc_surfaces != r_worldmodel->surfaces || !rc_vbo.id || !rc_ibo.id)
		return false;
	if (!r_worldfast || !r_worldfast->value)
		return false;
	if (RW_MapHasProps ())
		return false;		/* let RW_DrawShadowDepth cast shadows for all .tga.props / normal-mapped special_surfs too */

	rc_num_vis_chunks = 0;

	/* World chunks (*0) */
	nsubs = rc_submodels ? rc_num_submodels : 0;
	if (nsubs > 0)
	{
		int c0 = rc_submodels[0].first_chunk;
		int cn = rc_submodels[0].num_chunks;
		for (i = 0; i < cn; i++)
		{
			rc_chunk_t *ch = &rc_chunks[c0 + i];
			if (fl_pvs && !RC_ChunkPVSVisible (ch, fl_pvs))
				continue;
			if (FL_CullBox (ch->mins, ch->maxs))
				continue;
			RC_PushVisChunk (ch);
		}
	}

	/* Identity-transform static bmodels (*1..*N) */
	if (r_drawentities->value && r_newrefdef.num_entities > 0)
	{
		for (i = 0; i < r_newrefdef.num_entities; i++)
		{
			entity_t	*ent = &r_newrefdef.entities[i];
			model_t		*mod;
			int			sub_idx, c0, cn;

			if (!R_IsIdentityStaticBModel (ent))
				continue;
			mod = (model_t *)ent->model;
			if (!mod->submodels || !mod->nummodelsurfaces)
				continue;
			sub_idx = -1;
			for (j = 1; j < nsubs && j < mod->numsubmodels; j++)
			{
				if (mod->submodels[j].firstface == mod->firstmodelsurface &&
					mod->submodels[j].numfaces == mod->nummodelsurfaces)
				{
					sub_idx = j;
					break;
				}
			}
			if (sub_idx <= 0 || sub_idx >= nsubs)
				continue;
			c0 = rc_submodels[sub_idx].first_chunk;
			cn = rc_submodels[sub_idx].num_chunks;
			for (j = 0; j < cn; j++)
			{
				rc_chunk_t *ch = &rc_chunks[c0 + j];
				if (FL_CullBox (ch->mins, ch->maxs))
					continue;
				RC_PushVisChunk (ch);
			}
		}
	}

	if (!rc_num_vis_chunks)
	{
		rc_num_vis_chunks = saved_vis;
		return true;
	}

	for (i = 0; i < rc_num_vis_chunks; i++)
	{
		total_op += rc_vis_chunks[i]->num_runs[RC_PASS_OPAQUE];
		total_al += rc_vis_chunks[i]->num_runs[RC_PASS_ALPHA];
	}

	if (total_op > rc_multi_cap || total_al > rc_multi_cap)
	{
		rc_multi_cap = (total_op > total_al ? total_op : total_al);
		rc_multi_counts = (GLsizei *)R_Realloc (rc_multi_counts, (size_t)rc_multi_cap * sizeof(GLsizei), "RC_ShMCounts");
		rc_multi_offsets = (const void **)R_Realloc ((void *)rc_multi_offsets, (size_t)rc_multi_cap * sizeof(void *), "RC_ShMOffs");
	}

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rc_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, rc_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, RC_VERT_BYTES, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, RC_VERT_BYTES, (const void *)12);
	qglEnableVertexAttribArray (RC_A_LAYERS);
	qglVertexAttribPointer (RC_A_LAYERS, 2, GL_FLOAT, GL_FALSE, RC_VERT_BYTES, (const void *)28);

	/* Opaque shadow geometry: single MultiDrawElements call across all visible chunks! */
	if (total_op > 0)
	{
		int k = 0;
		for (i = 0; i < rc_num_vis_chunks; i++)
		{
			const rc_chunk_t *ch = rc_vis_chunks[i];
			for (j = 0; j < ch->num_runs[RC_PASS_OPAQUE]; j++)
			{
				const rc_run_t *run = &ch->runs[RC_PASS_OPAQUE][j];
				rc_multi_counts[k] = (GLsizei)run->num_idx;
				rc_multi_offsets[k] = (const void *)(size_t)run->offset_bytes;
				k++;
			}
		}
		FL_UseDepthShader (0);
		if (glcaps.multi_draw_elements && qglMultiDrawElements)
			qglMultiDrawElements (GL_TRIANGLES, rc_multi_counts, GL_UNSIGNED_INT, rc_multi_offsets, k);
		else
		{
			for (i = 0; i < k; i++)
				qglDrawElements (GL_TRIANGLES, rc_multi_counts[i], GL_UNSIGNED_INT, rc_multi_offsets[i]);
		}
	}

	/* Alpha-cutout shadow geometry (chain-link fences, grates, foliage) */
	if (total_al > 0 && rc_num_buckets > 0)
	{
		int cur_pos = 0;
		memset (rc_bucket_run_counts, 0, (size_t)rc_num_buckets * sizeof(int));
		for (i = 0; i < rc_num_vis_chunks; i++)
		{
			const rc_chunk_t *ch = rc_vis_chunks[i];
			for (j = 0; j < ch->num_runs[RC_PASS_ALPHA]; j++)
				rc_bucket_run_counts[ch->runs[RC_PASS_ALPHA][j].bucket]++;
		}
		for (b = 0; b < rc_num_buckets; b++)
		{
			rc_bucket_starts[b] = cur_pos;
			rc_bucket_write[b] = cur_pos;
			cur_pos += rc_bucket_run_counts[b];
		}
		for (i = 0; i < rc_num_vis_chunks; i++)
		{
			const rc_chunk_t *ch = rc_vis_chunks[i];
			for (j = 0; j < ch->num_runs[RC_PASS_ALPHA]; j++)
			{
				const rc_run_t *run = &ch->runs[RC_PASS_ALPHA][j];
				int pos = rc_bucket_write[run->bucket]++;
				rc_multi_counts[pos] = (GLsizei)run->num_idx;
				rc_multi_offsets[pos] = (const void *)(size_t)run->offset_bytes;
			}
		}

		qglDisable (GL_CULL_FACE);
		for (b = 0; b < rc_num_buckets; b++)
		{
			const rc_bucket_t *bk = &rc_buckets[b];
			int nruns = rc_bucket_run_counts[b];
			int start = rc_bucket_starts[b];

			if (nruns <= 0)
				continue;
			if (using_arr && bk->is_array)
			{
				GLP_Use (&rc_sh_arr_depth_alpha);
				GLP_Set1i (&rc_sh_arr_depth_alpha, rc_sh_arr_depth_u_tex, 0);
				GL_SelectTexture (GL_TEXTURE0_SGIS);
				qglBindTexture (GL_TEXTURE_2D_ARRAY, rc_tex_arrays[bk->array_idx].gltex);
			}
			else
			{
				FL_UseDepthShader (1);
				GL_SelectTexture (GL_TEXTURE0_SGIS);
				GL_Bind (bk->texnum);
			}
			if (glcaps.multi_draw_elements && qglMultiDrawElements)
				qglMultiDrawElements (GL_TRIANGLES, &rc_multi_counts[start], GL_UNSIGNED_INT, &rc_multi_offsets[start], nruns);
			else
			{
				for (i = 0; i < nruns; i++)
					qglDrawElements (GL_TRIANGLES, rc_multi_counts[start + i], GL_UNSIGNED_INT, rc_multi_offsets[start + i]);
			}
		}
		if (using_arr)
		{
			GL_SelectTexture (GL_TEXTURE0_SGIS);
			qglBindTexture (GL_TEXTURE_2D_ARRAY, 0);
		}
		qglEnable (GL_CULL_FACE);
	}

	GLP_Use (NULL);
	qglDisableVertexAttribArray (RC_A_LAYERS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLV_Invalidate ();
	rc_num_vis_chunks = saved_vis;
	return true;
}
