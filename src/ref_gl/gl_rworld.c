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

static rw_set_t		rw_old, rw_wl, rw_wlp;	// rw_wlp: surfaces whose texture's .props changed a shader value
static rw_set_t		rw_alpha_lit, rw_alpha_unlit;
static int			rw_active;			// 1 = world traversal, 2 = brush entity
static int			wl_on;				// the shader path collects this traversal

/* ---- world lighting shader state ---- */
static glbuf_t		wl_vbo;
static unsigned		wl_dvbo;			// per-vertex light indices (dynamic), 4 bytes per vertex
static byte			*wl_dshadow;		// CPU copy of it
static int			wl_ddirty;
static unsigned		(*wl_slot_tex)[4];
static int			wl_slot_cap;
static int			wl_npages;
static int			wl_nbsppages;		// the BSP's pages; pages wl_nbsppages .. wl_npages - 1 belong to the map overlay
static int			wl_ready;			// the shader path is usable for the loaded map
static glprog_t		wl_prog;
static int			wl_u_tex, wl_u_lm[4], wl_u_ls, wl_u_dl, wl_u_dc, wl_u_fogon, wl_u_xform;
static fl_uniforms_t	wl_fl;
static float		wl_xform[12] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0 };
static float		wl_ls[256 * 3];
static int			wl_uniform_frame = -1;	// r_framecount the style table and the light arrays were last uploaded for
static const entity_t	*wl_uniform_ent;	// and the brush entity (NULL: the world) the light arrays were made for
static glprog_t		wl_pprog;			// the same program with PROPS (built when a map first has such a surface)
static int			wl_pready, wl_pfailed;
static int			wlp_u_tex, wlp_u_lm[4], wlp_u_ls, wlp_u_dl, wlp_u_dc, wlp_u_fogon, wlp_u_rgb, wlp_u_env, wlp_u_eye, wlp_u_envtex, wlp_u_xform;
static fl_uniforms_t	wlp_fl;
static int			wlp_uniform_frame = -1;
static const entity_t	*wlp_uniform_ent;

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

	if (s->texinfo->flags & (SURF_NOLIGHTMAP | SURF_TRANS66))
		return false;
	if ((s->texinfo->flags & (SURF_TRANS33 | SURF_ALPHA)) && !alpha_mask)
		return false;
	return p && !p->chain && !p->next && p->numverts >= 3;
}

static void WL_Free (void)
{
	int		p, k;

	for (p = 0; p < wl_npages; p++)
		for (k = 0; k < 4; k++)
			if (wl_slot_tex && wl_slot_tex[p][k])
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
	wl_ready = 0;
	wl_uniform_frame = -1;
	wlp_uniform_frame = -1;
	wl_uniform_ent = wlp_uniform_ent = NULL;
}

void RW_Free (void)
{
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
	RW_Free ();
	RC_Shutdown ();
	GLP_Free (&wl_prog);
	free (rw_old.items);
	rw_old.items = NULL;
	rw_old.itemcap = rw_old.nitems = 0;
	free (rw_wl.items);
	rw_wl.items = NULL;
	rw_wl.itemcap = rw_wl.nitems = 0;
	free (rw_wlp.items);
	rw_wlp.items = NULL;
	rw_wlp.itemcap = rw_wlp.nitems = 0;
	free (rw_alpha_lit.items);
	rw_alpha_lit.items = NULL;
	rw_alpha_lit.itemcap = rw_alpha_lit.nitems = 0;
	free (rw_alpha_unlit.items);
	rw_alpha_unlit.items = NULL;
	rw_alpha_unlit.itemcap = rw_alpha_unlit.nitems = 0;
	GLP_Free (&wl_pprog);
	wl_pready = wl_pfailed = 0;
}

/* ====================================================================================================================
 * world lighting shader
 * ==================================================================================================================== */

static const char wl_vs[] =
	"attribute vec4 a_styles;\n"		// WL_A_STYLES: the four style numbers of the surface (255 = none, 254 = fullbright, no data)
	"attribute vec4 a_dli;\n"			// WL_A_DLI: up to four dlight indices (255 = none)
	"attribute vec3 a_vec0;\n"			// WL_A_VEC0: texinfo vecs[0].xyz
	"attribute vec3 a_vec1;\n"			// WL_A_VEC1: texinfo vecs[1].xyz
	"uniform vec3 u_ls[256];\n"			// lightstyle rgb * gl_modulate
	"uniform vec4 u_fl_xform[3];\n"		// model-to-world 3x4 transform
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_s1, v_s2, v_s3, v_vec0, v_vec1;\n"
	"varying vec4 v_dli;\n"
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
	"\tv_s1 = style (a_styles.y);\n"
	"\tv_s2 = style (a_styles.z);\n"
	"\tv_s3 = style (a_styles.w);\n"
	"\tv_dli = a_dli;\n"
	"\tv_vec0 = a_vec0;\n"
	"\tv_vec1 = a_vec1;\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char wl_fs[] =
	"uniform sampler2D u_tex, u_lm0, u_lm1, u_lm2, u_lm3;\n"
	"uniform vec4 u_dl[MAX_DLIGHTS];\n"	// xyz origin, w intensity (radius)
	"uniform vec4 u_dc[MAX_DLIGHTS];\n"	// rgb colour, w = 1 when the light is negative (any channel < 0)
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos, v_wpos, v_s0, v_s1, v_s2, v_s3, v_vec0, v_vec1;\n"
	"varying vec4 v_dli;\n"
	"#ifdef PROPS\n"
	"uniform vec3 u_prgb;\n"
	"uniform vec4 u_penv;\n"
	"uniform vec3 u_eye;\n"
	"uniform sampler2D u_envtex;\n"
	"#endif\n"
	"float axis_dist (vec3 dp, vec3 axis)\n"	// as R_AddDynamicLights: in world units, but under 16 texture units never longer
	"{\n"
	"\tfloat d = abs (dot (dp, axis)), k = inversesqrt (dot (axis, axis));\n"
	"\treturn floor (d >= 16.0 || k < 1.0 ? d * k : d);\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec4 base = texture2D (u_tex, v_st);\n"
	"\tvec3 bl = texture2D (u_lm0, v_lm).rgb * v_s0 + texture2D (u_lm1, v_lm).rgb * v_s1\n"
	"\t\t+ texture2D (u_lm2, v_lm).rgb * v_s2 + texture2D (u_lm3, v_lm).rgb * v_s3;\n"
	"\tbl *= 255.0;\n"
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
	"}\n";

// raw style pages: create 0 = upload this surface's slots into the existing textures, 1 = copy them into the page buffers
static void WL_UploadSlots (msurface_t *s, int create, byte **pages)
{
	int		smax = (s->extents[0] >> 4) + 1, tmax = (s->extents[1] >> 4) + 1, size = smax * tmax;
	int		k, i, j;
	byte	tmp[34 * 34 * 4];

	for (k = 0; k < 4; k++)
	{
		byte	*src = s->samples ? s->samples + k * size * 3 : NULL;
		byte	*dst;
		int		stride;
		int		valid = s->samples ? (s->styles[k] != 255) : (k == 0);

		if (!valid)
			continue;
		int		bw = LM_BlockWidth ();

		if (create)
		{
			dst = pages[s->lightmaptexturenum * 4 + k] + (s->light_t * bw + s->light_s) * 4;
			stride = bw * 4;
		}
		else
		{
			dst = tmp;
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
			qglTexSubImage2D (GL_TEXTURE_2D, 0, s->light_s, s->light_t, smax, tmax, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, tmp);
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

static void WL_Prepare (model_t *m)
{
	int			i, p, k;
	byte		*vb, *o, **pages;
	const char	*attribs[16], *why;

	why = WL_Capability ();
	if (why)
	{
		r_logstats.map.lighting_cpu = 1;	// gl_logstats.c
		Com_sprintf (r_logstats.map.lighting_reason, sizeof(r_logstats.map.lighting_reason), "%s", why);
		R_Printf (PRINT_ALL, "world lighting: CPU lightmap path (%s)\n", why);
		return;
	}
	if (!wl_prog.id)
	{
		char	vs[8192], fs[12288], defs[64];

		memset ((void *)attribs, 0, sizeof (attribs));
		attribs[WL_A_STYLES] = "a_styles";
		attribs[WL_A_DLI] = "a_dli";
		attribs[WL_A_VEC0] = "a_vec0";
		attribs[WL_A_VEC1] = "a_vec1";
		sprintf (vs, "%s%s", glp_snip_fog_vs, wl_vs);
		sprintf (fs, "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), wl_fs);
		sprintf (defs, "#define MAX_DLIGHTS %d\n", MAX_DLIGHTS);
		if (!GLP_Build (&wl_prog, "world", vs, fs, defs, attribs, 14))
		{
			r_logstats.map.lighting_cpu = 1;	// gl_logstats.c
			Com_sprintf (r_logstats.map.lighting_reason, sizeof(r_logstats.map.lighting_reason), "shader did not build");
			R_Printf (PRINT_ALL, "world lighting: CPU lightmap path (shader did not build)\n");
			return;
		}
		wl_u_tex = GLP_Uniform (&wl_prog, "u_tex");
		wl_u_lm[0] = GLP_Uniform (&wl_prog, "u_lm0");
		wl_u_lm[1] = GLP_Uniform (&wl_prog, "u_lm1");
		wl_u_lm[2] = GLP_Uniform (&wl_prog, "u_lm2");
		wl_u_lm[3] = GLP_Uniform (&wl_prog, "u_lm3");
		wl_u_ls = GLP_Uniform (&wl_prog, "u_ls");
		wl_u_dl = GLP_Uniform (&wl_prog, "u_dl");
		wl_u_dc = GLP_Uniform (&wl_prog, "u_dc");
		wl_u_fogon = GLP_Uniform (&wl_prog, "u_fogon");
		wl_u_xform = GLP_Uniform (&wl_prog, "u_fl_xform");
		FL_QueryUniforms (&wl_prog, &wl_fl);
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
			memcpy (o, (const float *)s->polys->verts[0] + v * 7, 28);
			if (s->samples)
				memcpy (o + 28, s->styles, 4);
			else
			{
				o[28] = 254;
				o[29] = o[30] = o[31] = 255;
			}
			memcpy (o + 32, s->texinfo->vecs[0], 12);
			memcpy (o + 44, s->texinfo->vecs[1], 12);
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

	// raw style pages (the map overlay's after the BSP's; its loader keeps the total within 128 in stock mode)
	{
		int	ext = (kp_extlimits_world && kp_extlimits_world->value != 0);
		int	bw = LM_BlockWidth (), bh = LM_BlockHeight ();

		wl_npages = wl_nbsppages = LM_NumPages ();
		if (!ext && wl_npages > 128)
			wl_npages = wl_nbsppages = 128;
		if (ext || wl_npages + OVL_NumPages (m) <= 128)
			wl_npages += OVL_NumPages (m);
		wl_slot_cap = wl_npages > 0 ? wl_npages : 1;
		wl_slot_tex = (unsigned (*)[4])calloc ((size_t)wl_slot_cap, sizeof(*wl_slot_tex));
		pages = (byte **)calloc ((size_t)wl_nbsppages * 4, sizeof (byte *));
		for (p = 1; p < wl_nbsppages; p++)
			for (k = 0; k < 4; k++)
				pages[p * 4 + k] = (byte *)calloc ((size_t)bw * bh, 4);
		for (i = 0; i < m->numsurfaces; i++)
		{
			msurface_t	*s = &m->surfaces[i];

			if (s->vbo_n > 0 && s->lightmaptexturenum > 0 && s->lightmaptexturenum < wl_nbsppages)
				WL_UploadSlots (s, 1, pages);
		}
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		for (p = 1; p < wl_npages; p++)
			for (k = 0; k < 4; k++)
			{
				int		w = bw, h = bh;
				byte	*px, black[4] = { 0, 0, 0, 255 };

				if (p < wl_nbsppages)
					px = pages[p * 4 + k];
				else
				{
					px = OVL_SlotImage (p - wl_nbsppages, k, &w, &h);
					if (!px)
					{
						w = h = 1;		// an empty style slot
						px = black;
					}
				}
				qglGenTextures (1, &wl_slot_tex[p][k]);
				qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[p][k]);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);	// GL_CLAMP_TO_EDGE
				qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
				qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, px);
				if (px != black)
					free (px);
			}
		free (pages);
	}
	gl_state.currenttextures[1] = -1;
	GL_SelectTexture (GL_TEXTURE0_SGIS);		// texture unit 1 stayed active through the rest of the map load (the loading screen)
	wl_ready = 1;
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
	R_Printf (PRINT_DEVELOPER, "world vertex buffer: %d surfaces, %d vertices, %.2f MB\n", nsurf, total, total * 28 / 1048576.0);
	WL_Prepare (m);
}

// the shader path for this frame? (the original cvars that select other lightmap paths keep their meaning)
static int WL_Mode (void)
{
	if (!wl_ready || gl_lightmap->value || gl_saturatelighting->value || gl_monolightmap->string[0] != '0' || !gl_dynamic->value)
		return 0;
	// chosen by the player, needed by this map's overlay, or active projected flashlight
	return (r_worldshader && r_worldshader->value) || (r_worldmodel && r_worldmodel->numovlsurfaces) || (FL_ActiveCount () > 0);
}

// the map overlay is drawn while this holds (the world shader exists for the map and is selected this frame)
qboolean RW_OverlayPathOn (void)
{
	return wl_ready && !gl_lightmap->value && !gl_saturatelighting->value && gl_monolightmap->string[0] == '0' && gl_dynamic->value
		&& ((r_worldshader && r_worldshader->value) || (r_worldmodel && r_worldmodel->numovlsurfaces))
		&& rw_vbo.id && qglMTexCoord2fSGIS && qglClientActiveTextureARB;
}

qboolean RW_WorldShaderReady (void)
{
	return wl_ready && rw_vbo.id;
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
		return true;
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

// the PROPS program, built the first time a surface needs it
static qboolean WL_PropsReady (void)
{
	const char	*attribs[16];
	char		vs[8192], fs[12288], defs[64];

	if (wl_pready)
		return true;
	if (wl_pfailed)
		return false;
	memset ((void *)attribs, 0, sizeof (attribs));
	attribs[WL_A_STYLES] = "a_styles";
	attribs[WL_A_DLI] = "a_dli";
	attribs[WL_A_VEC0] = "a_vec0";
	attribs[WL_A_VEC1] = "a_vec1";
	sprintf (vs, "%s%s", glp_snip_fog_vs, wl_vs);
	sprintf (fs, "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), wl_fs);
	sprintf (defs, "#define PROPS\n#define MAX_DLIGHTS %d\n", MAX_DLIGHTS);
	if (!GLP_Build (&wl_pprog, "world_props", vs, fs, defs, attribs, 14))
	{
		R_Printf (PRINT_ALL, "world lighting: the PROPS program did not build: texture .props are not drawn\n");
		wl_pfailed = 1;
		return false;
	}
	wlp_u_tex = GLP_Uniform (&wl_pprog, "u_tex");
	wlp_u_lm[0] = GLP_Uniform (&wl_pprog, "u_lm0");
	wlp_u_lm[1] = GLP_Uniform (&wl_pprog, "u_lm1");
	wlp_u_lm[2] = GLP_Uniform (&wl_pprog, "u_lm2");
	wlp_u_lm[3] = GLP_Uniform (&wl_pprog, "u_lm3");
	wlp_u_ls = GLP_Uniform (&wl_pprog, "u_ls");
	wlp_u_dl = GLP_Uniform (&wl_pprog, "u_dl");
	wlp_u_dc = GLP_Uniform (&wl_pprog, "u_dc");
	wlp_u_fogon = GLP_Uniform (&wl_pprog, "u_fogon");
	wlp_u_rgb = GLP_Uniform (&wl_pprog, "u_prgb");
	wlp_u_env = GLP_Uniform (&wl_pprog, "u_penv");
	wlp_u_eye = GLP_Uniform (&wl_pprog, "u_eye");
	wlp_u_envtex = GLP_Uniform (&wl_pprog, "u_envtex");
	wlp_u_xform = GLP_Uniform (&wl_pprog, "u_fl_xform");
	FL_QueryUniforms (&wl_pprog, &wlp_fl);
	wl_pready = 1;
	return true;
}

// take the surface into the shader path; false: the caller draws it the old way
qboolean WL_Queue (msurface_t *surf, image_t *image)
{
	rw_set_t	*set;
	byte		light_idx[4], *vert_idx;
	unsigned	slot;
	int			bucket, vertnum;
	int			lm_page = surf->lightmaptexturenum;

	if (!wl_on || surf->vbo_n <= 0 || lm_page <= 0 || lm_page >= wl_npages || (surf->flags & SURF_RECACHE))
		return false;

	if (WL_PropsSurface (surf->texinfo->wmat) && WL_PropsReady ())
	{
		set = &rw_wlp;
		WL_LightsAny (surf, light_idx);
	}
	else if (surf->flags & SURF_OVL_GPU)
	{
		// no CPU lightmap for it: the shader takes it whatever lights it has
		if (surf->dlightframe != r_framecount && RW_Plain (surf))
			return false;
		set = &rw_wl;
		WL_LightsAny (surf, light_idx);
	}
	else
	{
		set = &rw_wl;
		if (!WL_TakesSurface (surf) || !WL_Lights (surf, light_idx))
			return false;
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
		WL_SetIdentityXform ();
		rw_active = 1;
		rw_old.nitems = 0;
		rw_old.nbuckets = 0;
		wl_on = WL_Mode ();
		rw_wl.nitems = 0;
		rw_wl.nbuckets = 0;
		rw_wlp.nitems = 0;
		rw_wlp.nbuckets = 0;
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
		WL_SetBrushEntityXform (currententity);
		rw_active = 2;
		wl_on = WL_Mode ();
		rw_old.nitems = 0;
		rw_old.nbuckets = 0;
		rw_wl.nitems = 0;
		rw_wl.nbuckets = 0;
		rw_wlp.nitems = 0;
		rw_wlp.nbuckets = 0;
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
	return RW_AddToSet (&rw_old, surf, image->texnum, lmtex, 0);
}

qboolean RW_AddAlphaMask (msurface_t *surf, image_t *image, int lmtex)
{
	if (rw_active != 1)
		return false;
	return RW_AddToSet (&rw_alpha_lit, surf, image->texnum, lmtex, 1);
}

qboolean RW_AddAlphaMaskUnlit (msurface_t *surf, image_t *image)
{
	if (rw_active != 1)
		return false;
	return RW_AddToSet (&rw_alpha_unlit, surf, image->texnum, -1, 2);
}

// the material of a PROPS bucket (on = 1 before its draw, 0 after: the alpha test goes back to the engine's default)
static void WL_BucketProps (const rm_wmat_t *w, int on)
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
	GLP_Set3fv (&wl_pprog, wlp_u_rgb, w->rgb);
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
	GLP_Set4fv (&wl_pprog, wlp_u_env, env);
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

// writes the buckets as index streams and draws them; wl: through the world shader (state set up by the caller), 2 = its PROPS program
static void RW_DrawSet (rw_set_t *S, int wl)
{
	int		b, group_first, off;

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
				WL_BucketProps (S->buckets[b].wm, 1);
			if (wl)
			{
				int		kk, pg = S->buckets[b].lmtex;

				GL_MBind (GL_TEXTURE0_SGIS, S->buckets[b].texnum);
				GL_MBind (GL_TEXTURE1_SGIS, wl_slot_tex[pg][0]);
				for (kk = 1; kk < 4; kk++)
				{
					qglSelectTextureSGIS (gl_texture0 + 1 + kk);
					qglBindTexture (GL_TEXTURE_2D, wl_slot_tex[pg][kk]);
				}
				qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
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
				WL_BucketProps (S->buckets[b].wm, 0);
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
	RW_DrawSet (S, 0);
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
		qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PREVIOUS);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
		qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
		qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS);
		qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
	}
	else
		GL_TexEnv (GL_MODULATE);

	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglEnable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
	qglDepthMask (1);
	qglEnable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.60f);

	if (!gl_lightmap->value && FL_ActiveCount () > 0)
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

	if (!gl_lightmap->value && FL_ActiveCount () > 0)
		fl_sh = FL_BeginSurfShader (0, 0.60f, 0, 1.0f, tint, NULL);

	GLV_BindBuffer (GLC_ARRAY_BUFFER, rw_vbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 28, (const void *)0);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, 28, (const void *)12);
	RW_DrawSet (S, 0);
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

// the style table holds for the whole frame, the light arrays for the frame and the brush entity (or the world) drawn: each uploaded by
// the first flush that needs it
static void WL_FrameUniforms (void)
{
	int			i;
	float		dl[MAX_DLIGHTS * 4], dc[MAX_DLIGHTS * 4];
	const lightstyle_t	*ls = r_newrefdef.lightstyles;

	if (wl_uniform_frame == r_framecount && wl_uniform_ent == r_dlight_ent)
		return;
	GLP_Use (&wl_prog);
	if (wl_uniform_frame != r_framecount)
	{
		for (i = 0; i < 256; i++)
		{
			wl_ls[i * 3 + 0] = ls[i].rgb[0] * gl_modulate->value;
			wl_ls[i * 3 + 1] = ls[i].rgb[1] * gl_modulate->value;
			wl_ls[i * 3 + 2] = ls[i].rgb[2] * gl_modulate->value;
		}
		wl_ls[254 * 3 + 0] = wl_ls[254 * 3 + 1] = wl_ls[254 * 3 + 2] = 1.0f;		// fullbright surface without lightmap data
		GLP_Set3fvN (&wl_prog, wl_u_ls, 256, wl_ls);
	}
	wl_uniform_frame = r_framecount;
	wl_uniform_ent = r_dlight_ent;
	WL_LightArrays (dl, dc);
	GLP_Set4fvN (&wl_prog, wl_u_dl, MAX_DLIGHTS, dl);
	GLP_Set4fvN (&wl_prog, wl_u_dc, MAX_DLIGHTS, dc);
}

// the frame's style table and lights for the PROPS program (only on frames that draw such a surface)
static void WL_FrameUniformsProps (void)
{
	float		dl[MAX_DLIGHTS * 4], dc[MAX_DLIGHTS * 4];

	WL_FrameUniforms ();			// fills wl_ls and uploads the plain program's (the arrays below are made the same way)
	if (wlp_uniform_frame == r_framecount && wlp_uniform_ent == r_dlight_ent)
		return;
	GLP_Use (&wl_pprog);
	if (wlp_uniform_frame != r_framecount)
		GLP_Set3fvN (&wl_pprog, wlp_u_ls, 256, wl_ls);
	wlp_uniform_frame = r_framecount;
	wlp_uniform_ent = r_dlight_ent;
	WL_LightArrays (dl, dc);
	GLP_Set4fvN (&wl_pprog, wlp_u_dl, MAX_DLIGHTS, dl);
	GLP_Set4fvN (&wl_pprog, wlp_u_dc, MAX_DLIGHTS, dc);
}

static void WL_Draw (int props)
{
	rw_set_t	*S = props ? &rw_wlp : &rw_wl;
	glprog_t	*pr = props ? &wl_pprog : &wl_prog;

	if (!S->nbuckets)
		return;
	PROF_BEGIN (PROF_WLFLUSH);
	if (props)
	{
		WL_FrameUniformsProps ();
		GLP_Use (pr);
		GLP_Set1i (pr, wlp_u_tex, 0);
		GLP_Set1i (pr, wlp_u_lm[0], 1);
		GLP_Set1i (pr, wlp_u_lm[1], 2);
		GLP_Set1i (pr, wlp_u_lm[2], 3);
		GLP_Set1i (pr, wlp_u_lm[3], 4);
		GLP_Set1i (pr, wlp_u_envtex, 5);
		GLP_Set1f (pr, wlp_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set3fv (pr, wlp_u_eye, R_ModelOrg ());
		GLP_Set4fvN (pr, wlp_u_xform, 3, wl_xform);
		FL_ApplyUniforms (pr, &wlp_fl, 1);
	}
	else
	{
	GLP_Use (&wl_prog);
	WL_FrameUniforms ();
	GLP_Set1i (&wl_prog, wl_u_tex, 0);
	GLP_Set1i (&wl_prog, wl_u_lm[0], 1);
	GLP_Set1i (&wl_prog, wl_u_lm[1], 2);
	GLP_Set1i (&wl_prog, wl_u_lm[2], 3);
	GLP_Set1i (&wl_prog, wl_u_lm[3], 4);
	GLP_Set1f (&wl_prog, wl_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fvN (&wl_prog, wl_u_xform, 3, wl_xform);
	FL_ApplyUniforms (&wl_prog, &wl_fl, 1);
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

	RW_DrawSet (S, props ? 2 : 1);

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
	PROF_END (PROF_WLFLUSH);
}

void RW_Flush (void)
{
	if (!rw_active)
		return;
	if (wl_on)
	{
		WL_Draw (0);
		RW_Clear (&rw_wl);
		if (rw_wlp.nbuckets)
		{
			WL_Draw (1);
			RW_Clear (&rw_wlp);
		}
	}
	if (rw_old.nbuckets)
	{
		qboolean fl_sh = false;
		if (!gl_lightmap->value && FL_ActiveCount () > 0)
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

/* ---- Flashlight shadow-map depth pass helpers (static world + moving brush models) ---- */
static unsigned	*rw_sh_idx;
static int		rw_sh_idx_cap;

static void RW_EnsureShadowIdx (int need)
{
	if (need <= rw_sh_idx_cap)
		return;
	rw_sh_idx_cap = rw_sh_idx_cap ? rw_sh_idx_cap * 2 : 16384;
	while (rw_sh_idx_cap < need)
		rw_sh_idx_cap *= 2;
	rw_sh_idx = (unsigned *)R_Realloc (rw_sh_idx, (size_t)rw_sh_idx_cap * sizeof(unsigned), "RW_ShadowIdx");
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
	{
		int flags;
		if (surf->vbo_n < 3)
			continue;
		flags = surf->texinfo ? surf->texinfo->flags : 0;
		if (flags & (SURF_SKY | SURF_NODRAW | SURF_WARP))
			continue;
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
			continue;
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

	RW_CollectShadowNode (node->children[1], op_n, al_list, al_n, al_cap);
}

void RW_DrawShadowDepth (void)
{
	static msurface_t	**al_list;
	static int			al_cap;
	int					op_n = 0, al_n = 0, i;

	if (!rw_vbo.id || !r_worldmodel || rw_surfaces != r_worldmodel->surfaces)
		return;

	RW_CollectShadowNode (r_worldmodel->nodes, &op_n, &al_list, &al_n, &al_cap);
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
		qglDrawElements (GL_TRIANGLES, op_n, GL_UNSIGNED_INT, rw_sh_idx);
	}

	if (al_n > 0)
	{
		FL_UseDepthShader (1);
		qglDisable (GL_CULL_FACE);
		for (i = 0; i < al_n; i++)
		{
			msurface_t *s = al_list[i];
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
			GL_Bind (s->texinfo->image->texnum);
			qglDrawElements (GL_TRIANGLES, n, GL_UNSIGNED_INT, rw_sh_idx);
		}
		qglEnable (GL_CULL_FACE);
	}

	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
}

void RW_DrawBrushShadowDepth (entity_t *ent)
{
	static msurface_t	**al_list;
	static int			al_cap;
	model_t				*mod;
	msurface_t			*surf;
	int					i, op_n = 0, al_n = 0;

	if (!ent || !ent->model || !rw_vbo.id || !r_worldmodel || rw_surfaces != r_worldmodel->surfaces)
		return;
	mod = (model_t *)ent->model;
	if (!mod->nummodelsurfaces)
		return;

	surf = &mod->surfaces[mod->firstmodelsurface];
	for (i = 0; i < mod->nummodelsurfaces; i++, surf++)
	{
		int flags, v;
		if (surf->vbo_n < 3)
			continue;
		flags = surf->texinfo ? surf->texinfo->flags : 0;
		if (flags & (SURF_SKY | SURF_NODRAW | SURF_WARP))
			continue;
		if (flags & SURF_ALPHA)
		{
			if (al_n == al_cap)
			{
				al_cap = al_cap ? al_cap * 2 : 128;
				al_list = (msurface_t **)R_Realloc (al_list, (size_t)al_cap * sizeof(msurface_t *), "RW_BModelShadowAlpha");
			}
			al_list[al_n++] = surf;
			continue;
		}
		if (flags & (SURF_TRANS33 | SURF_TRANS66))
			continue;
		RW_EnsureShadowIdx (op_n + (surf->vbo_n - 2) * 3);
		for (v = 2; v < surf->vbo_n; v++)
		{
			rw_sh_idx[op_n++] = (unsigned)surf->vbo_first;
			rw_sh_idx[op_n++] = (unsigned)(surf->vbo_first + v - 1);
			rw_sh_idx[op_n++] = (unsigned)(surf->vbo_first + v);
		}
	}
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
		qglDrawElements (GL_TRIANGLES, op_n, GL_UNSIGNED_INT, rw_sh_idx);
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
			msurface_t *s = al_list[i];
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
			GL_Bind (s->texinfo->image->texnum);
			qglDrawElements (GL_TRIANGLES, n, GL_UNSIGNED_INT, rw_sh_idx);
		}
		qglEnable (GL_CULL_FACE);
		qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	}

	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);

	qglPopMatrix ();
}
