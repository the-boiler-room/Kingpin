/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_flashlight.c: Doom 3-style projective spotlight flashlights with a shared
 * 2x2 depth shadow-map atlas (up to 4 simultaneous shadowed flashlights),
 * procedural reflector lens cookie, and soft PCF shadows across world, brush
 * entities, alpha-cutout fences/grates, and animated models/ragdolls.
 */
#define R_LOG_AREA	LA_VIDEO
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_flashlight.h"
#include <math.h>

#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER					0x8D40
#define GL_DEPTH_ATTACHMENT				0x8D00
#define GL_FRAMEBUFFER_COMPLETE			0x8CD5
#define GL_DEPTH_COMPONENT24			0x81A6
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE				0x812F
#endif
#ifndef GL_TEXTURE_COMPARE_MODE
#define GL_TEXTURE_COMPARE_MODE			0x884C
#define GL_TEXTURE_COMPARE_FUNC			0x884D
#define GL_COMPARE_R_TO_TEXTURE			0x884E
#define GL_DEPTH_TEXTURE_MODE			0x884B
#endif

static void   (APIENTRY *fl_glGenFramebuffers) (GLsizei, GLuint *);
static void   (APIENTRY *fl_glDeleteFramebuffers) (GLsizei, const GLuint *);
static void   (APIENTRY *fl_glBindFramebuffer) (GLenum, GLuint);
static void   (APIENTRY *fl_glFramebufferTexture2D) (GLenum, GLenum, GLenum, GLuint, GLint);
static GLenum (APIENTRY *fl_glCheckFramebufferStatus) (GLenum);
static void   (APIENTRY *fl_glActiveTexture) (GLenum);
static void   (APIENTRY *fl_glGenSamplers) (GLsizei, GLuint *);
static void   (APIENTRY *fl_glDeleteSamplers) (GLsizei, const GLuint *);
static void   (APIENTRY *fl_glBindSampler) (GLuint, GLuint);
static void   (APIENTRY *fl_glSamplerParameteri) (GLuint, GLenum, GLint);

static cvar_t	*r_flashlight_projected;
static cvar_t	*r_flashlight_shadows;
static cvar_t	*r_flashlight_max_shadows;
static cvar_t	*r_flashlight_shadow_res;
static cvar_t	*r_flashlight_fov;
static cvar_t	*r_flashlight_range;
static cvar_t	*r_flashlight_intensity;
static cvar_t	*r_flashlight_volumetric;

static int		fl_procs_tried;
static int		fl_fbo_ok;
static int		fl_samplers_ok;
static GLuint	fl_fbo;
static GLuint	fl_shadow_tex;
static GLuint	fl_dummy_shadow_tex;
static GLuint	fl_samp_pcf;
static GLuint	fl_samp_nearest;
static GLuint	fl_samp_raw;
static GLuint	fl_bound_sampler;
static int		fl_shadow_cmp_state = -1;
static int		fl_shadow_lin_state = -1;
static int		fl_atlas_size;
static GLuint	fl_cookie_tex;
static glbuf_t	fl_cone_vbo;
static glbuf_t	fl_cone_ibo;
static int		fl_cone_num_idx;
static int		fl_cone_vbo_ready;

static glprog_t	fl_depth_opaque_prog;
static glprog_t	fl_depth_alpha_prog;
static int		fl_depth_alpha_u_tex = -1;
static int		fl_depth_ready;
static int		fl_depth_failed;

/* Dedicated projected-flashlight surface shader for alpha/trans/water/bmodel/fallback draws */
static glprog_t		fl_surf_prog;
static int			fl_surf_u_tex = -1;
static int			fl_surf_u_lm = -1;
static int			fl_surf_u_fogon = -1;
static int			fl_surf_u_tint = -1;
static int			fl_surf_u_params = -1;
static int			fl_surf_u_xform = -1;
static fl_uniforms_t	fl_surf_fl;
static int			fl_surf_ready;
static int			fl_surf_failed;

/* Tasteful soft Fresnel volumetric cone & subtle 3rd-person lens glint shader */
static glprog_t		fl_cone_prog;
static int			fl_cone_u_eye = -1;
static int			fl_cone_u_params = -1;
static int			fl_cone_u_mat = -1;
static int			fl_cone_u_atlas = -1;
static int			fl_cone_u_shadow = -1;
static int			fl_cone_u_fogon = -1;
static int			fl_cone_ready;
static int			fl_cone_failed;

/* Unit-cone VBO volumetric cone shader (replaces 18,144 immediate-mode calls/light with 2 draws) */
static glprog_t		fl_cone_vbo_prog;
static int			fl_cvbo_u_eye = -1;
static int			fl_cvbo_u_params = -1;
static int			fl_cvbo_u_mat = -1;
static int			fl_cvbo_u_atlas = -1;
static int			fl_cvbo_u_shadow = -1;
static int			fl_cvbo_u_fogon = -1;
static int			fl_cvbo_u_org = -1;
static int			fl_cvbo_u_fwd = -1;
static int			fl_cvbo_u_right = -1;
static int			fl_cvbo_u_up = -1;
static int			fl_cvbo_u_col = -1;
static int			fl_cvbo_ready;
static int			fl_cvbo_failed;

/* Per-frame submitted flashlights & computed GPU uniform buffers */
static rflashlight_t	fl_lights[KP_MAX_FLASHLIGHTS];
static int				fl_count;
static int				fl_active_count;		/* prepared for current frame */
static float			fl_u_pos[KP_MAX_FLASHLIGHTS * 4];
static float			fl_u_col[KP_MAX_FLASHLIGHTS * 4];
static float			fl_u_mat[KP_MAX_FLASHLIGHTS * 16];
static float			fl_u_atlas[KP_MAX_FLASHLIGHTS * 4];

/* Active light culling state during shadow pass + per-light saved frustums for world render pass */
static vec3_t		fl_cull_org;
static float		fl_cull_range;
static vec3_t		fl_cull_mins;
static vec3_t		fl_cull_maxs;
static cplane_t		fl_cull_planes[5];	/* left, right, bottom, top, far */
static const byte	*fl_cull_pvs;

static vec3_t		fl_all_org[KP_MAX_FLASHLIGHTS];
static float		fl_all_range[KP_MAX_FLASHLIGHTS];
static vec3_t		fl_all_mins[KP_MAX_FLASHLIGHTS];
static vec3_t		fl_all_maxs[KP_MAX_FLASHLIGHTS];
static cplane_t		fl_all_planes[KP_MAX_FLASHLIGHTS][5];

static const char fl_depth_vs[] =
	"varying vec2 v_st;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"}\n";

static const char fl_depth_opaque_fs[] =
	"void main ()\n"
	"{\n"
	"\tgl_FragColor = vec4 (1.0);\n"
	"}\n";

static const char fl_depth_alpha_fs[] =
	"uniform sampler2D u_tex;\n"
	"varying vec2 v_st;\n"
	"void main ()\n"
	"{\n"
	"\tif (texture2D (u_tex, v_st).a <= 0.60)\n"
	"\t\tdiscard;\n"
	"\tgl_FragColor = vec4 (1.0);\n"
	"}\n";

static const char fl_snip_fs[] =
	"uniform float u_fl_count;\n"
	"uniform vec3 u_fl_eye;\n"
	"uniform vec4 u_fl_pos[4];\n"
	"uniform vec4 u_fl_col[4];\n"
	"uniform vec4 u_fl_mat[16];\n"
	"uniform vec4 u_fl_atlas[4];\n"
	"uniform sampler2DShadow u_fl_shadow;\n"
	"uniform sampler2D u_fl_cookie;\n"
	"vec3 fl_eval (vec3 wpos, vec3 wnrm, float twosided)\n"
	"{\n"
	"\tif (u_fl_count < 0.5)\n"
	"\t\treturn vec3 (0.0);\n"
	"\tvec3 sum = vec3 (0.0);\n"
	"\tfor (int i = 0; i < 4; i++)\n"
	"\t{\n"
	"\t\tif (float (i) >= u_fl_count)\n"
	"\t\t\tbreak;\n"
	"\t\tvec3 to_l = u_fl_pos[i].xyz - wpos;\n"
	"\t\tfloat dist = length (to_l);\n"
	"\t\tfloat nr = dist * u_fl_pos[i].w;\n"
	"\t\tif (nr >= 1.0 || dist < 1.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 L = to_l / dist;\n"
	"\t\tfloat ndl = dot (wnrm, L);\n"
	"\t\tif (twosided > 0.5)\n"
	"\t\t\tndl = abs (ndl);\n"
	"\t\tif (ndl <= -0.05)\n"
	"\t\t\tcontinue;\n"
	"\t\tfloat bias_n = 0.85 + dist * 0.0018;\n"
	"\t\tvec3 bn = (twosided > 0.5 && dot (wnrm, L) < 0.0) ? -wnrm : wnrm;\n"
	"\t\tvec4 wp = vec4 (wpos + bn * bias_n, 1.0);\n"
	"\t\tint m = i * 4;\n"
	"\t\tvec4 clip = vec4 (\n"
	"\t\t\tdot (u_fl_mat[m + 0], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 1], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 2], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 3], wp));\n"
	"\t\tif (clip.w <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 ndc = clip.xyz / clip.w;\n"
	"\t\tif (abs (ndc.x) > 1.0 || abs (ndc.y) > 1.0 || ndc.z < -1.0 || ndc.z > 1.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec2 uv = ndc.xy * 0.5 + 0.5;\n"
	"\t\tvec3 cookie = texture2D (u_fl_cookie, uv).rgb;\n"
	"\t\tif (max (cookie.r, max (cookie.g, cookie.b)) <= 0.001)\n"
	"\t\t\tcontinue;\n"
	"\t\tfloat att = 1.0 - nr;\n"
	"\t\tatt = att * att * (3.0 - 2.0 * nr);\n"
	"\t\t/* Soften close-range glare (especially indoors) while keeping full medium/long throw */\n"
	"\t\tfloat near_soft = mix (0.32, 0.78, smoothstep (20.0, 300.0, dist));\n"
	"\t\tatt *= near_soft;\n"
	"\t\tfloat sh = 1.0;\n"
	"\t\tif (u_fl_col[i].w > 0.5)\n"
	"\t\t{\n"
	"\t\t\tfloat z = ndc.z * 0.5 + 0.5 - 0.00045;\n"
	"\t\t\tfloat ts = u_fl_atlas[i].w;\n"
	"\t\t\tvec2 tmin = u_fl_atlas[i].xy + vec2 (ts * 1.5);\n"
	"\t\t\tvec2 tmax = u_fl_atlas[i].xy + vec2 (u_fl_atlas[i].z - ts * 1.5);\n"
	"\t\t\tvec2 suv = clamp (u_fl_atlas[i].xy + uv * u_fl_atlas[i].z, tmin, tmax);\n"
	"\t\t\tfloat o = ts * 0.85;\n"
	"\t\t\tsh  = shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 (-o, -o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 ( o, -o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 (-o,  o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 ( o,  o), tmin, tmax), z)).r;\n"
	"\t\t\tsh *= 0.25;\n"
	"\t\t}\n"
	"\t\tfloat nterm = 0.22 + 0.78 * max (ndl, 0.0);\n"
	"\t\tsum += u_fl_col[i].rgb * cookie * (att * nterm * sh);\n"
	"\t}\n"
	"\treturn sum;\n"
	"}\n"
	"void fl_eval_bump (vec3 wpos, vec3 g_wnrm, vec3 s_wnrm, vec3 V_world, float a2, float F0, float twosided, out vec3 out_diff, out vec3 out_spec)\n"
	"{\n"
	"\tout_diff = vec3 (0.0);\n"
	"\tout_spec = vec3 (0.0);\n"
	"\tif (u_fl_count < 0.5)\n"
	"\t\treturn;\n"
	"\tfloat NV = max (dot (s_wnrm, V_world), 1e-4);\n"
	"\tfor (int i = 0; i < 4; i++)\n"
	"\t{\n"
	"\t\tif (float (i) >= u_fl_count)\n"
	"\t\t\tbreak;\n"
	"\t\tvec3 to_l = u_fl_pos[i].xyz - wpos;\n"
	"\t\tfloat dist = length (to_l);\n"
	"\t\tfloat nr = dist * u_fl_pos[i].w;\n"
	"\t\tif (nr >= 1.0 || dist < 1.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 L = to_l / dist;\n"
	"\t\tfloat gndl = dot (g_wnrm, L);\n"
	"\t\tif (twosided > 0.5)\n"
	"\t\t\tgndl = abs (gndl);\n"
	"\t\tif (gndl <= -0.05)\n"
	"\t\t\tcontinue;\n"
	"\t\tfloat bias_n = 0.85 + dist * 0.0018;\n"
	"\t\tvec3 bn = (twosided > 0.5 && dot (g_wnrm, L) < 0.0) ? -g_wnrm : g_wnrm;\n"
	"\t\tvec4 wp = vec4 (wpos + bn * bias_n, 1.0);\n"
	"\t\tint m = i * 4;\n"
	"\t\tvec4 clip = vec4 (\n"
	"\t\t\tdot (u_fl_mat[m + 0], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 1], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 2], wp),\n"
	"\t\t\tdot (u_fl_mat[m + 3], wp));\n"
	"\t\tif (clip.w <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 ndc = clip.xyz / clip.w;\n"
	"\t\tif (abs (ndc.x) > 1.0 || abs (ndc.y) > 1.0 || ndc.z < -1.0 || ndc.z > 1.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec2 uv = ndc.xy * 0.5 + 0.5;\n"
	"\t\tvec3 cookie = texture2D (u_fl_cookie, uv).rgb;\n"
	"\t\tif (max (cookie.r, max (cookie.g, cookie.b)) <= 0.001)\n"
	"\t\t\tcontinue;\n"
	"\t\tfloat att = 1.0 - nr;\n"
	"\t\tatt = att * att * (3.0 - 2.0 * nr);\n"
	"\t\tfloat near_soft = mix (0.32, 0.78, smoothstep (20.0, 300.0, dist));\n"
	"\t\tatt *= near_soft;\n"
	"\t\tfloat sh = 1.0;\n"
	"\t\tif (u_fl_col[i].w > 0.5)\n"
	"\t\t{\n"
	"\t\t\tfloat z = ndc.z * 0.5 + 0.5 - 0.00045;\n"
	"\t\t\tfloat ts = u_fl_atlas[i].w;\n"
	"\t\t\tvec2 tmin = u_fl_atlas[i].xy + vec2 (ts * 1.5);\n"
	"\t\t\tvec2 tmax = u_fl_atlas[i].xy + vec2 (u_fl_atlas[i].z - ts * 1.5);\n"
	"\t\t\tvec2 suv = clamp (u_fl_atlas[i].xy + uv * u_fl_atlas[i].z, tmin, tmax);\n"
	"\t\t\tfloat o = ts * 0.85;\n"
	"\t\t\tsh  = shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 (-o, -o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 ( o, -o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 (-o,  o), tmin, tmax), z)).r;\n"
	"\t\t\tsh += shadow2D (u_fl_shadow, vec3 (clamp (suv + vec2 ( o,  o), tmin, tmax), z)).r;\n"
	"\t\t\tsh *= 0.25;\n"
	"\t\t}\n"
	"\t\tvec3 irr = u_fl_col[i].rgb * cookie * (att * sh);\n"
	"\t\tfloat sndl = dot (s_wnrm, L);\n"
	"\t\tif (twosided > 0.5 && dot (g_wnrm, L) < 0.0)\n"
	"\t\t\tsndl = -sndl;\n"
	"\t\tfloat nterm = 0.12 + 0.88 * max (sndl, 0.0);\n"
	"\t\tout_diff += irr * nterm;\n"
	"\t\tif (sndl > 0.0 && a2 > 0.0)\n"
	"\t\t{\n"
	"\t\t\tvec3 H = normalize (L + V_world);\n"
	"\t\t\tfloat NH = clamp (dot (s_wnrm, H), 0.0, 1.0);\n"
	"\t\t\tfloat F = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (V_world, H), 0.0, 1.0), 5.0);\n"
	"\t\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\t\tfloat Dg = a2 / (3.14159265 * q * q);\n"
	"\t\t\tfloat vv = sndl * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (sndl * sndl * (1.0 - a2) + a2);\n"
	"\t\t\tout_spec += irr * (F * Dg * (0.5 / max (vv, 1e-4)) * sndl);\n"
	"\t\t}\n"
	"\t}\n"
	"}\n"
	"vec3 fl_tonemap (vec3 c)\n"
	"{\n"
	"\tfloat cm = max (c.r, max (c.g, c.b));\n"
	"\tif (cm <= 0.72)\n"
	"\t\treturn c;\n"
	"\tfloat mapped = 0.72 + 0.28 * (1.0 - exp (-(cm - 0.72) * 1.85));\n"
	"\treturn c * (mapped / cm);\n"
	"}\n";

static const char fl_surf_vs[] =
	"uniform vec4 u_fl_xform[3];\n"
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tv_lm = gl_MultiTexCoord1.xy;\n"
	"\tvec4 wp = vec4 (gl_Vertex.xyz, 1.0);\n"
	"\tv_wpos = vec3 (dot (u_fl_xform[0], wp), dot (u_fl_xform[1], wp), dot (u_fl_xform[2], wp));\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char fl_surf_fs[] =
	"uniform sampler2D u_tex;\n"
	"uniform sampler2D u_lm;\n"
	"uniform vec4 u_tint;\n"
	"uniform vec4 u_params;\n"		/* x: use_lm, y: alpha_cutoff (>0 enables discard), z: twosided, w: cutoff_gequal */
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 base = texture2D (u_tex, v_st);\n"
	"\tif (u_params.y > 0.0)\n"
	"\t{\n"
	"\t\tif (u_params.w > 0.5)\n"
	"\t\t{\n"
	"\t\t\tif (base.a < u_params.y)\n"
	"\t\t\t\tdiscard;\n"
	"\t\t}\n"
	"\t\telse\n"
	"\t\t{\n"
	"\t\t\tif (base.a <= u_params.y)\n"
	"\t\t\t\tdiscard;\n"
	"\t\t}\n"
	"\t}\n"
	"\tvec3 lm = (u_params.x > 0.5) ? (texture2D (u_lm, v_lm).rgb * u_tint.rgb) : u_tint.rgb;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tvec3 fn = cross (dFdx (v_wpos), dFdy (v_wpos));\n"
	"\t\tfloat fnl = length (fn);\n"
	"\t\tvec3 wn = fnl > 1e-6 ? fn / fnl : vec3 (0.0, 0.0, 1.0);\n"
	"\t\tif (dot (wn, u_fl_eye - v_wpos) < 0.0)\n"
	"\t\t\twn = -wn;\n"
	"\t\tfloat base_luma = max (lm.r, max (lm.g, lm.b));\n"
	"\t\tfloat fl_headroom = clamp (1.05 - base_luma * 0.75, 0.22, 1.0);\n"
	"\t\tlm += fl_eval (v_wpos, wn, u_params.z) * fl_headroom;\n"
	"\t\tfloat fl_cap = (u_params.x > 0.5) ? 1.05 : max (1.05, max (u_tint.r, max (u_tint.g, u_tint.b)) * 1.05);\n"
	"\t\tfloat fl_m = max (max (lm.r, lm.g), lm.b);\n"
	"\t\tif (fl_m > fl_cap)\n"
	"\t\t\tlm *= fl_cap / fl_m;\n"
	"\t}\n"
	"\tvec3 out_rgb = base.rgb * lm;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\tout_rgb = fl_tonemap (out_rgb);\n"
	"\tfloat out_a = (u_params.y > 0.0) ? base.a : (base.a * u_tint.a);\n"
	"\tgl_FragColor = fog_apply (vec4 (out_rgb, out_a));\n"
	"}\n";

static const char fl_cone_vs[] =
	"varying vec3 v_wpos;\n"
	"varying vec3 v_wnrm;\n"
	"varying vec2 v_st;\n"
	"varying vec4 v_col;\n"
	"varying float v_fog_z;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 mv = gl_ModelViewMatrix * gl_Vertex;\n"
	"\tgl_Position = gl_ProjectionMatrix * mv;\n"
	"\tv_wpos = gl_Vertex.xyz;\n"
	"\tv_wnrm = gl_Normal;\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tv_col = gl_Color;\n"
	"\tv_fog_z = abs (mv.z);\n"
	"}\n";

static const char fl_cone_fs[] =
	"uniform vec3 u_eye;\n"
	"uniform vec4 u_params;\n"		/* x: mode (0=3p cone, 1=1p cone, 2=lens glint), y: has_shadow, z: near_fade0, w: near_fade1 */
	"uniform vec4 u_mat[4];\n"
	"uniform vec4 u_atlas;\n"
	"uniform sampler2D u_shadow;\n"
	"uniform float u_fogon;\n"
	"varying vec3 v_wpos;\n"
	"varying vec3 v_wnrm;\n"
	"varying vec2 v_st;\n"
	"varying vec4 v_col;\n"
	"varying float v_fog_z;\n"
	"void main ()\n"
	"{\n"
	"\tfloat fog_k = (u_fogon > 0.5) ? clamp (exp (-gl_Fog.density * v_fog_z), 0.0, 1.0) : 1.0;\n"
	"\tif (u_params.x > 1.5)\n"
	"\t{\n"
	"\t\t/* Soft warm incandescent lens glow sprite for 3rd-person flashlights */\n"
	"\t\tvec2 p = v_st * 2.0 - 1.0;\n"
	"\t\tfloat r2 = dot (p, p);\n"
	"\t\tif (r2 >= 1.0)\n"
	"\t\t\tdiscard;\n"
	"\t\tfloat r = sqrt (r2);\n"
	"\t\tfloat core = exp (-r2 * 10.0) * 0.72;\n"
	"\t\tfloat halo = pow (1.0 - r, 2.4) * 0.38;\n"
	"\t\tfloat a = v_col.a * (core + halo) * fog_k;\n"
	"\t\tgl_FragColor = vec4 (v_col.rgb * a, a);\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tvec3 V = u_eye - v_wpos;\n"
	"\tfloat vdist = length (V);\n"
	"\tV = (vdist > 1e-4) ? (V / vdist) : vec3 (0.0, 0.0, 1.0);\n"
	"\tfloat nl = length (v_wnrm);\n"
	"\tvec3 N = (nl > 1e-4) ? (v_wnrm / nl) : V;\n"
	"\tfloat edge = clamp (abs (dot (N, V)), 0.0, 1.0);\n"
	"\tfloat is_fp = (u_params.x > 0.5) ? 1.0 : 0.0;\n"
	"\t/* 1P cone is viewed nearly along its own axis (~8u off-axis), so dot(N,V) scales as ~1/vdist\n"
	"\t * and rises much more shallowly along the right flank than the left. Compensate by max(3.5, vdist/7.5)\n"
	"\t * with a single smoothstep so both flanks fill out to the 0.90 cookie rim with zero hard silhouette. */\n"
	"\tfloat edge_fp = clamp (edge * max (3.5, vdist / 7.5), 0.0, 1.0);\n"
	"\tfloat fres_fp = edge_fp * edge_fp * (3.0 - 2.0 * edge_fp);\n"
	"\tfloat fres = (is_fp > 0.5) ? fres_fp : pow (edge, 1.15);\n"
	"\tfloat t = clamp (v_st.x, 0.0, 1.0);\n"
	"\tfloat fade_in = smoothstep (0.0, (is_fp > 0.5) ? 0.008 : 0.04, t);\n"
	"\t/* Physical inverse-square concentration near the 1P lens so the cone visibly emerges from the bezel\n"
	"\t * and stays subtle/unobtrusive around the crosshair while widening out to meet the cookie edges. */\n"
	"\tfloat fade_out = (is_fp > 0.5)\n"
	"\t\t? (pow (1.0 - t, 1.20) / (1.0 + t * 3.8))\n"
	"\t\t: pow (1.0 - t, 1.35);\n"
	"\tfloat cam_fade = smoothstep (u_params.z, u_params.w, vdist);\n"
	"\tfloat occ = 1.0;\n"
	"\tif (u_params.y > 0.5)\n"
	"\t{\n"
	"\t\tvec4 wp = vec4 (v_wpos, 1.0);\n"
	"\t\tvec4 clip = vec4 (\n"
	"\t\t\tdot (u_mat[0], wp),\n"
	"\t\t\tdot (u_mat[1], wp),\n"
	"\t\t\tdot (u_mat[2], wp),\n"
	"\t\t\tdot (u_mat[3], wp));\n"
	"\t\tif (clip.w > 0.0)\n"
	"\t\t{\n"
	"\t\t\tvec3 ndc = clip.xyz / clip.w;\n"
	"\t\t\tif (abs (ndc.x) <= 1.06 && abs (ndc.y) <= 1.06 && ndc.z >= -1.0 && ndc.z <= 1.0)\n"
	"\t\t\t{\n"
	"\t\t\t\tvec2 uv = clamp (ndc.xy * 0.5 + 0.5, 0.0, 1.0);\n"
	"\t\t\t\tfloat ts = u_atlas.w;\n"
	"\t\t\t\tvec2 tmin = u_atlas.xy + vec2 (ts * 1.5);\n"
	"\t\t\t\tvec2 tmax = u_atlas.xy + vec2 (u_atlas.z - ts * 1.5);\n"
	"\t\t\t\tvec2 suv = clamp (u_atlas.xy + uv * u_atlas.z, tmin, tmax);\n"
	"\t\t\t\tfloat z = ndc.z * 0.5 + 0.5 - 0.0009;\n"
	"\t\t\t\tfloat o = ts * 1.5;\n"
	"\t\t\t\tfloat d_c = texture2D (u_shadow, suv).r;\n"
	"\t\t\t\tocc  = (z <= d_c) ? 0.36 : 0.0;\n"
	"\t\t\t\tocc += (z <= texture2D (u_shadow, clamp (suv + vec2 (-o, -o), tmin, tmax)).r) ? 0.16 : 0.0;\n"
	"\t\t\t\tocc += (z <= texture2D (u_shadow, clamp (suv + vec2 ( o, -o), tmin, tmax)).r) ? 0.16 : 0.0;\n"
	"\t\t\t\tocc += (z <= texture2D (u_shadow, clamp (suv + vec2 (-o,  o), tmin, tmax)).r) ? 0.16 : 0.0;\n"
	"\t\t\t\tocc += (z <= texture2D (u_shadow, clamp (suv + vec2 ( o,  o), tmin, tmax)).r) ? 0.16 : 0.0;\n"
	"\t\t\t\tif (is_fp > 0.5 && u_params.y > 10.0)\n"
	"\t\t\t\t{\n"
	"\t\t\t\t\tfloat zf = u_params.y;\n"
	"\t\t\t\t\tfloat zn = 3.0;\n"
	"\t\t\t\t\tfloat z_wall = (2.0 * zn * zf) / max (0.001, (zf + zn) - (d_c * 2.0 - 1.0) * (zf - zn));\n"
	"\t\t\t\t\tfloat fade_span = clamp (z_wall * 0.24, 3.0, 16.0);\n"
	"\t\t\t\t\tocc *= smoothstep (0.0, fade_span, z_wall - clip.w);\n"
	"\t\t\t\t}\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t}\n"
	"\tfloat a = v_col.a * fres * fade_in * fade_out * cam_fade * occ * fog_k;\n"
	"\tgl_FragColor = vec4 (v_col.rgb * a, a);\n"
	"}\n";

static const char fl_cone_vbo_vs[] =
	"uniform vec4 u_cone_org;\n"		/* xyz: origin, w: z_start */
	"uniform vec4 u_cone_fwd;\n"		/* xyz: fwd,    w: length */
	"uniform vec4 u_cone_right;\n"		/* xyz: right,  w: start_r */
	"uniform vec4 u_cone_up;\n"			/* xyz: up,     w: tan_half */
	"uniform vec4 u_cone_col;\n"		/* rgb, alpha */
	"varying vec3 v_wpos;\n"
	"varying vec3 v_wnrm;\n"
	"varying vec2 v_st;\n"
	"varying vec4 v_col;\n"
	"varying float v_fog_z;\n"
	"void main ()\n"
	"{\n"
	"\tvec3 rad_dir = gl_Vertex.x * u_cone_right.xyz + gl_Vertex.y * u_cone_up.xyz;\n"
	"\tfloat t = gl_Vertex.z;\n"
	"\tfloat z = u_cone_org.w + t * u_cone_fwd.w;\n"
	"\tfloat r = u_cone_right.w + t * u_cone_fwd.w * u_cone_up.w;\n"
	"\tvec3 wp = u_cone_org.xyz + z * u_cone_fwd.xyz + r * rad_dir;\n"
	"\tvec3 wn = normalize (rad_dir - u_cone_up.w * u_cone_fwd.xyz);\n"
	"\tvec4 mv = gl_ModelViewMatrix * vec4 (wp, 1.0);\n"
	"\tgl_Position = gl_ProjectionMatrix * mv;\n"
	"\tv_wpos = wp;\n"
	"\tv_wnrm = wn;\n"
	"\tv_st = vec2 (t, 0.0);\n"
	"\tv_col = u_cone_col;\n"
	"\tv_fog_z = abs (mv.z);\n"
	"}\n";

static void *FL_Proc (const char *name)
{
	return QGL_GetProcAddress (name);
}

static void FL_LoadProcs (void)
{
	if (fl_procs_tried)
		return;
	fl_procs_tried = 1;

	*(void **)&fl_glGenFramebuffers = FL_Proc ("glGenFramebuffers");
	if (!fl_glGenFramebuffers)
		*(void **)&fl_glGenFramebuffers = FL_Proc ("glGenFramebuffersEXT");
	*(void **)&fl_glDeleteFramebuffers = FL_Proc ("glDeleteFramebuffers");
	if (!fl_glDeleteFramebuffers)
		*(void **)&fl_glDeleteFramebuffers = FL_Proc ("glDeleteFramebuffersEXT");
	*(void **)&fl_glBindFramebuffer = FL_Proc ("glBindFramebuffer");
	if (!fl_glBindFramebuffer)
		*(void **)&fl_glBindFramebuffer = FL_Proc ("glBindFramebufferEXT");
	*(void **)&fl_glFramebufferTexture2D = FL_Proc ("glFramebufferTexture2D");
	if (!fl_glFramebufferTexture2D)
		*(void **)&fl_glFramebufferTexture2D = FL_Proc ("glFramebufferTexture2DEXT");
	*(void **)&fl_glCheckFramebufferStatus = FL_Proc ("glCheckFramebufferStatus");
	if (!fl_glCheckFramebufferStatus)
		*(void **)&fl_glCheckFramebufferStatus = FL_Proc ("glCheckFramebufferStatusEXT");
	*(void **)&fl_glActiveTexture = FL_Proc ("glActiveTexture");
	if (!fl_glActiveTexture)
		*(void **)&fl_glActiveTexture = FL_Proc ("glActiveTextureARB");

	fl_fbo_ok = (fl_glGenFramebuffers && fl_glDeleteFramebuffers && fl_glBindFramebuffer
		&& fl_glFramebufferTexture2D && fl_glCheckFramebufferStatus && fl_glActiveTexture) ? 1 : 0;

	fl_samplers_ok = 0;
	if (GLC_Version (3, 3) || GLC_Extension ("GL_ARB_sampler_objects"))
	{
		*(void **)&fl_glGenSamplers = FL_Proc ("glGenSamplers");
		*(void **)&fl_glDeleteSamplers = FL_Proc ("glDeleteSamplers");
		*(void **)&fl_glBindSampler = FL_Proc ("glBindSampler");
		*(void **)&fl_glSamplerParameteri = FL_Proc ("glSamplerParameteri");
		fl_samplers_ok = (fl_glGenSamplers && fl_glDeleteSamplers
			&& fl_glBindSampler && fl_glSamplerParameteri) ? 1 : 0;
	}
}

static float FL_SmoothStep (float e0, float e1, float x)
{
	float t = (x - e0) / (e1 - e0);
	if (t < 0.0f)
		t = 0.0f;
	else if (t > 1.0f)
		t = 1.0f;
	return t * t * (3.0f - 2.0f * t);
}

static void FL_BuildCookieTexture (void)
{
	byte	*pix;
	int		x, y;
	const int sz = 256;

	if (fl_cookie_tex)
		return;

	pix = (byte *)R_Malloc ((size_t)sz * sz * 4, "FL_Cookie");
	for (y = 0; y < sz; y++)
	{
		float ny = ((float)y + 0.5f) / (sz * 0.5f) - 1.0f;
		for (x = 0; x < sz; x++)
		{
			float nx = ((float)x + 0.5f) / (sz * 0.5f) - 1.0f;
			float r = sqrtf (nx * nx + ny * ny);
			float cr = 0.0f, cg = 0.0f, cb = 0.0f;
			int idx = (y * sz + x) * 4;

			if (r < 0.90f)
			{
				/* Classic incandescent Maglite beam: warm focused hotspot with subtle filament dimple,
				 * soft twin reflector caustic rings, and feathered spill matched 1:1 to the volumetric cone rim */
				float ang = atan2f (ny, nx);
				float rwob = 0.006f * sinf (ang * 3.0f + 0.5f) + 0.003f * cosf (ang * 5.0f - 1.3f);
				float bwob = 1.0f + 0.06f * sinf (ang * 2.0f + 0.4f) + 0.04f * cosf (ang * 3.0f - 0.8f);
				float edge = FL_SmoothStep (0.90f, 0.58f, r);
				float spill = 0.32f * powf (1.0f - r / 0.90f, 1.05f) * edge;
				float r_core = r + rwob * 0.4f;
				float core = FL_SmoothStep (0.62f, 0.14f, r_core) * 0.52f + expf (-r_core * r_core * 3.2f) * 0.08f;
				float dimple_d = r / 0.16f;
				float dimple_k = expf (-dimple_d * dimple_d);
				float moat_d = (r - 0.50f) / 0.08f;
				float moat = 1.0f - 0.06f * expf (-moat_d * moat_d);
				float r1 = r + rwob;
				float d1 = (r1 - 0.575f) / 0.075f;
				float d2 = (r1 - 0.720f) / 0.070f;
				float ring1 = expf (-d1 * d1) * 0.082f * bwob * edge;
				float ring2 = expf (-d2 * d2) * 0.065f * (2.0f - bwob) * edge;
				float outer_cool = FL_SmoothStep (0.34f, 0.66f, r) * edge;
				float cw_d = (r - 0.32f) / 0.15f;
				float ring_warm = (ring1 + ring2) * 1.08f + expf (-cw_d * cw_d) * 0.05f;
				float base;

				core *= (1.0f - 0.21f * dimple_k);
				base = spill * moat + core;

				cr = base * (1.00f - 0.08f * dimple_k) * (1.0f - 0.20f * outer_cool) + ring_warm * 1.10f;
				cg = base * (0.98f - 0.05f * dimple_k) * (1.0f - 0.04f * outer_cool) + ring_warm * 1.00f;
				cb = base * (0.94f + 0.07f * dimple_k) * (1.0f + 0.22f * outer_cool) + ring_warm * 0.68f;

				if (cr > 1.0f) cr = 1.0f; else if (cr < 0.0f) cr = 0.0f;
				if (cg > 1.0f) cg = 1.0f; else if (cg < 0.0f) cg = 0.0f;
				if (cb > 1.0f) cb = 1.0f; else if (cb < 0.0f) cb = 0.0f;
			}
			pix[idx + 0] = (byte)(cr * 255.0f + 0.5f);
			pix[idx + 1] = (byte)(cg * 255.0f + 0.5f);
			pix[idx + 2] = (byte)(cb * 255.0f + 0.5f);
			pix[idx + 3] = 255;
		}
	}

	qglGenTextures (1, &fl_cookie_tex);
	qglBindTexture (GL_TEXTURE_2D, fl_cookie_tex);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, sz, sz, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
	gl_state.currenttextures[gl_state.currenttmu] = -1;
	free (pix);
}

static int FL_DesiredAtlasSize (void)
{
	int res = r_flashlight_shadow_res ? (int)r_flashlight_shadow_res->value : 1024;
	if (res <= 512)
		return 512;
	if (res >= 2048)
		return 2048;
	return 1024;
}

static void FL_EnsureDummyShadowTex (void)
{
	static const unsigned int one = 0xffffffffu;

	if (fl_dummy_shadow_tex)
		return;
	qglGenTextures (1, &fl_dummy_shadow_tex);
	qglBindTexture (GL_TEXTURE_2D, fl_dummy_shadow_tex);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 1, 1, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &one);
	gl_state.currenttextures[gl_state.currenttmu] = -1;
}

static qboolean FL_EnsureShadowSamplers (void)
{
	GLuint	s[3] = { 0, 0, 0 };

	if (!fl_samplers_ok)
		return false;
	if (fl_samp_pcf && fl_samp_nearest && fl_samp_raw)
		return true;

	fl_glGenSamplers (3, s);
	if (!s[0] || !s[1] || !s[2])
	{
		if (s[0] || s[1] || s[2])
			fl_glDeleteSamplers (3, s);
		fl_samplers_ok = 0;
		return false;
	}

	fl_samp_pcf = s[0];
	fl_samp_nearest = s[1];
	fl_samp_raw = s[2];

	/* Hardware PCF shadow compare sampler (GL_LINEAR) */
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
	fl_glSamplerParameteri (fl_samp_pcf, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);

	/* Nearest shadow compare sampler (for r_fl_opt 0 diagnostic mode) */
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
	fl_glSamplerParameteri (fl_samp_nearest, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);

	/* Raw linearizable depth sampler for volumetric cone wall feathering */
	fl_glSamplerParameteri (fl_samp_raw, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	fl_glSamplerParameteri (fl_samp_raw, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	fl_glSamplerParameteri (fl_samp_raw, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_raw, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	fl_glSamplerParameteri (fl_samp_raw, GL_TEXTURE_COMPARE_MODE, GL_NONE);

	fl_bound_sampler = 0;
	return true;
}

static void FL_SetShadowCompareMode (int enable_compare, int linear_pcf)
{
	int		want_cmp = enable_compare ? 1 : 0;
	int		want_lin = (want_cmp && linear_pcf) ? 1 : 0;
	GLint	filt = want_lin ? GL_LINEAR : GL_NEAREST;

	/* Fast path (OpenGL 3.3 / ARB_sampler_objects): switch immutable sampler objects on
	 * FL_SHADOW_UNIT without mutating fl_shadow_tex via glTexParameteri every frame. */
	if (FL_EnsureShadowSamplers ())
	{
		GLuint want_samp = !want_cmp ? fl_samp_raw : (want_lin ? fl_samp_pcf : fl_samp_nearest);
		if (fl_bound_sampler != want_samp)
		{
			fl_glBindSampler (FL_SHADOW_UNIT, want_samp);
			fl_bound_sampler = want_samp;
		}
		return;
	}

	/* Legacy pre-GL 3.3 fallback: cache state to avoid redundant glTexParameteri stalls */
	if (!fl_shadow_tex || !fl_glActiveTexture)
		return;
	if (fl_shadow_cmp_state == want_cmp && fl_shadow_lin_state == want_lin)
		return;

	fl_glActiveTexture (GL_TEXTURE0_SGIS + FL_SHADOW_UNIT);
	qglBindTexture (GL_TEXTURE_2D, fl_shadow_tex);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, want_cmp ? GL_COMPARE_R_TO_TEXTURE : GL_NONE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	qglTexParameteri (GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
	fl_glActiveTexture (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	fl_shadow_cmp_state = want_cmp;
	fl_shadow_lin_state = want_lin;
}

static qboolean FL_EnsureShadowAtlas (void)
{
	int want;
	GLenum status;

	FL_LoadProcs ();
	if (!fl_fbo_ok || !glcaps.gpu_ok || glcaps.max_texture_image_units < 8)
		return false;

	FL_BuildCookieTexture ();

	if (!fl_depth_ready && !fl_depth_failed)
	{
		if (GLP_Build (&fl_depth_opaque_prog, "fl_depth_opaque", fl_depth_vs, fl_depth_opaque_fs, "", NULL, 0)
			&& GLP_Build (&fl_depth_alpha_prog, "fl_depth_alpha", fl_depth_vs, fl_depth_alpha_fs, "", NULL, 0))
		{
			fl_depth_alpha_u_tex = GLP_Uniform (&fl_depth_alpha_prog, "u_tex");
			fl_depth_ready = 1;
		}
		else
		{
			GLP_Free (&fl_depth_opaque_prog);
			GLP_Free (&fl_depth_alpha_prog);
			fl_depth_failed = 1;
		}
	}

	want = FL_DesiredAtlasSize ();
	if (fl_fbo && fl_shadow_tex && fl_atlas_size == want)
		return true;

	if (fl_fbo)
	{
		fl_glDeleteFramebuffers (1, &fl_fbo);
		fl_fbo = 0;
	}
	if (fl_shadow_tex)
	{
		qglDeleteTextures (1, &fl_shadow_tex);
		fl_shadow_tex = 0;
	}

	qglGenTextures (1, &fl_shadow_tex);
	qglBindTexture (GL_TEXTURE_2D, fl_shadow_tex);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, 0x813C /* GL_TEXTURE_BASE_LEVEL */, 0);
	qglTexParameteri (GL_TEXTURE_2D, 0x813D /* GL_TEXTURE_MAX_LEVEL */, 0);
	qglTexParameteri (GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, want, want, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
	gl_state.currenttextures[gl_state.currenttmu] = -1;
	fl_shadow_cmp_state = 1;
	fl_shadow_lin_state = 1;

	fl_glGenFramebuffers (1, &fl_fbo);
	fl_glBindFramebuffer (GL_FRAMEBUFFER, fl_fbo);
	fl_glFramebufferTexture2D (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, fl_shadow_tex, 0);
	qglDrawBuffer (GL_NONE);
	qglReadBuffer (GL_NONE);
	status = fl_glCheckFramebufferStatus (GL_FRAMEBUFFER);
	{
		GLuint restore_fbo = (GLuint)POST_SceneFramebuffer ();
		fl_glBindFramebuffer (GL_FRAMEBUFFER, restore_fbo);
		if (!restore_fbo)
		{
			qglDrawBuffer (GL_BACK);
			qglReadBuffer (GL_BACK);
		}
	}

	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		R_Printf (PRINT_ALL, "FL_EnsureShadowAtlas: incomplete FBO (0x%x)\n", (unsigned)status);
		fl_glDeleteFramebuffers (1, &fl_fbo);
		qglDeleteTextures (1, &fl_shadow_tex);
		fl_fbo = 0;
		fl_shadow_tex = 0;
		fl_fbo_ok = 0;
		return false;
	}

	fl_atlas_size = want;
	return true;
}

void FL_Register (void)
{
	r_flashlight_projected = ri.Cvar_Get ("r_flashlight_projected", "1", CVAR_ARCHIVE);
	r_flashlight_shadows = ri.Cvar_Get ("r_flashlight_shadows", "1", CVAR_ARCHIVE);
	r_flashlight_max_shadows = ri.Cvar_Get ("r_flashlight_max_shadows", "4", CVAR_ARCHIVE);
	r_flashlight_shadow_res = ri.Cvar_Get ("r_flashlight_shadow_res", "1024", CVAR_ARCHIVE);
	r_flashlight_fov = ri.Cvar_Get ("r_flashlight_fov", "60", CVAR_ARCHIVE);
	if (r_flashlight_fov && r_flashlight_fov->string
		&& (!strcmp (r_flashlight_fov->string, "54") || !strcmp (r_flashlight_fov->string, "76")))
		ri.Cvar_Set ("r_flashlight_fov", "60");
	r_flashlight_range = ri.Cvar_Get ("r_flashlight_range", "900", CVAR_ARCHIVE);
	r_flashlight_intensity = ri.Cvar_Get ("r_flashlight_intensity", "1.65", CVAR_ARCHIVE);
	r_flashlight_volumetric = ri.Cvar_Get ("r_flashlight_volumetric", "1", CVAR_ARCHIVE);
}

void FL_OnContextRestore (void)
{
	fl_bound_sampler = 0;
	fl_shadow_cmp_state = -1;
	fl_shadow_lin_state = -1;
}

void FL_Shutdown (void)
{
	if (fl_samplers_ok && fl_glBindSampler)
		fl_glBindSampler (FL_SHADOW_UNIT, 0);
	if (fl_samplers_ok && fl_glDeleteSamplers)
	{
		GLuint s[3] = { fl_samp_pcf, fl_samp_nearest, fl_samp_raw };
		if (s[0] || s[1] || s[2])
			fl_glDeleteSamplers (3, s);
	}
	if (fl_fbo && fl_glDeleteFramebuffers)
		fl_glDeleteFramebuffers (1, &fl_fbo);
	if (fl_shadow_tex)
		qglDeleteTextures (1, &fl_shadow_tex);
	if (fl_dummy_shadow_tex)
		qglDeleteTextures (1, &fl_dummy_shadow_tex);
	if (fl_cookie_tex)
		qglDeleteTextures (1, &fl_cookie_tex);
	GLB_Free (&fl_cone_vbo);
	GLB_Free (&fl_cone_ibo);
	GLP_Free (&fl_depth_opaque_prog);
	GLP_Free (&fl_depth_alpha_prog);
	GLP_Free (&fl_surf_prog);
	GLP_Free (&fl_cone_prog);
	GLP_Free (&fl_cone_vbo_prog);

	fl_fbo = 0;
	fl_shadow_tex = 0;
	fl_dummy_shadow_tex = 0;
	fl_cookie_tex = 0;
	fl_samp_pcf = 0;
	fl_samp_nearest = 0;
	fl_samp_raw = 0;
	fl_bound_sampler = 0;
	fl_shadow_cmp_state = -1;
	fl_shadow_lin_state = -1;
	fl_samplers_ok = 0;
	fl_glGenSamplers = NULL;
	fl_glDeleteSamplers = NULL;
	fl_glBindSampler = NULL;
	fl_glSamplerParameteri = NULL;
	fl_cone_num_idx = 0;
	fl_cone_vbo_ready = 0;
	fl_atlas_size = 0;
	fl_depth_ready = 0;
	fl_depth_failed = 0;
	fl_surf_ready = 0;
	fl_surf_failed = 0;
	fl_cone_ready = 0;
	fl_cone_failed = 0;
	fl_cvbo_ready = 0;
	fl_cvbo_failed = 0;
	fl_procs_tried = 0;
	fl_fbo_ok = 0;
	fl_count = 0;
	fl_active_count = 0;
	fl_cull_pvs = NULL;
}

int FL_IsProjectedReady (void)
{
	if (!R_GLDynamicActive ())
		return 0;
	if (!r_flashlight_projected || !r_flashlight_projected->value)
		return 0;
	if (!glcaps.gpu_ok || glcaps.max_texture_image_units < 8)
		return 0;
	FL_LoadProcs ();
	if (!fl_glActiveTexture)
		return 0;
	return 1;
}

int FL_SetFlashlights (const rflashlight_t *lights, int count)
{
	if (!lights || count <= 0)
	{
		fl_count = 0;
		return FL_IsProjectedReady ();
	}
	if (count > KP_MAX_FLASHLIGHTS)
		count = KP_MAX_FLASHLIGHTS;
	memcpy (fl_lights, lights, (size_t)count * sizeof(rflashlight_t));
	fl_count = count;
	return FL_IsProjectedReady ();
}

int FL_ActiveCount (void)
{
	return fl_active_count;
}

/* CPU evaluation of active projected flashlights at a world point (for blood/puffs/dollars).
 * Uses the same cone projection, radial Maglite cookie, and range falloff as fl_snip_fs,
 * plus a BSP solid-ray occlusion check so walls block flashlight beams on decals behind them. */
void FL_EvalPointN (const vec3_t pos, const vec3_t normal, vec3_t out_rgb)
{
	int			i;
	qboolean	check_bsp;

	out_rgb[0] = out_rgb[1] = out_rgb[2] = 0.0f;
	if (fl_active_count <= 0 || !R_GLDynamicActive ())
		return;

	check_bsp = (r_worldmodel && r_worldmodel->nodes && r_worldmodel->submodels
		&& !(r_newrefdef.rdflags & RDF_NOWORLDMODEL)) ? true : false;

	for (i = 0; i < fl_active_count; i++)
	{
		const float	*lp = &fl_u_pos[i * 4];
		const float	*lc = &fl_u_col[i * 4];
		const float	*m = &fl_u_mat[i * 16];
		vec3_t		to_l, wp, lorg;
		float		dist, inv_rng, nr, nterm;
		float		cx, cy, cz, cw, nx, ny, nz, r;
		float		edge, spill, core, cookie, att, k;

		lorg[0] = lp[0];
		lorg[1] = lp[1];
		lorg[2] = lp[2];
		inv_rng = lp[3];

		VectorSubtract (lorg, pos, to_l);
		dist = VectorLength (to_l);
		nr = dist * inv_rng;
		if (nr >= 1.0f || dist < 1.0f)
			continue;

		if (normal && (normal[0] || normal[1] || normal[2]))
		{
			float ndl = DotProduct (normal, to_l) / dist;
			float bias = 0.85f + dist * 0.0018f;
			if (ndl <= -0.05f)
				continue;
			nterm = 0.22f + 0.78f * (ndl > 0.0f ? ndl : 0.0f);
			VectorMA ((float *)pos, bias, (float *)normal, wp);
		}
		else
		{
			nterm = 0.85f;
			VectorCopy (pos, wp);
		}

		cx = m[0]  * wp[0] + m[1]  * wp[1] + m[2]  * wp[2] + m[3];
		cy = m[4]  * wp[0] + m[5]  * wp[1] + m[6]  * wp[2] + m[7];
		cz = m[8]  * wp[0] + m[9]  * wp[1] + m[10] * wp[2] + m[11];
		cw = m[12] * wp[0] + m[13] * wp[1] + m[14] * wp[2] + m[15];
		if (cw <= 0.0f)
			continue;

		nx = cx / cw;
		ny = cy / cw;
		nz = cz / cw;
		if (fabsf (nx) > 1.0f || fabsf (ny) > 1.0f || nz < -1.0f || nz > 1.0f)
			continue;

		r = sqrtf (nx * nx + ny * ny);
		if (r >= 0.90f)
			continue;

		if (check_bsp && OVL_SolidFrac (r_worldmodel, lorg, wp) < 0.98f)
			continue;

		edge = FL_SmoothStep (0.90f, 0.58f, r);
		spill = 0.32f * powf (1.0f - r / 0.90f, 1.05f) * edge;
		core = FL_SmoothStep (0.62f, 0.14f, r) * 0.52f + expf (-r * r * 3.2f) * 0.08f;
		cookie = spill + core;
		if (cookie > 1.0f)
			cookie = 1.0f;

		att = 1.0f - nr;
		att = att * att * (3.0f - 2.0f * nr);
		att *= (0.32f + 0.46f * FL_SmoothStep (20.0f, 300.0f, dist));
		k = cookie * att * nterm;

		out_rgb[0] += lc[0] * k;
		out_rgb[1] += lc[1] * k;
		out_rgb[2] += lc[2] * k;
	}
}

void FL_EvalPoint (const vec3_t pos, vec3_t out_rgb)
{
	FL_EvalPointN (pos, NULL, out_rgb);
}

const char *FL_SnipFS (void)
{
	return fl_snip_fs;
}

void FL_QueryUniforms (glprog_t *prog, fl_uniforms_t *u)
{
	memset (u, 0, sizeof(*u));
	u->u_count = GLP_Uniform (prog, "u_fl_count");
	u->u_pos = GLP_Uniform (prog, "u_fl_pos");
	u->u_col = GLP_Uniform (prog, "u_fl_col");
	u->u_mat = GLP_Uniform (prog, "u_fl_mat");
	u->u_atlas = GLP_Uniform (prog, "u_fl_atlas");
	u->u_shadow = GLP_Uniform (prog, "u_fl_shadow");
	u->u_cookie = GLP_Uniform (prog, "u_fl_cookie");
	u->u_eye = GLP_Uniform (prog, "u_fl_eye");
	u->last_frame = -1;
	u->last_enabled = -1;
}

void FL_ApplyUniforms (glprog_t *prog, fl_uniforms_t *u, int enabled)
{
	int eff = (enabled && fl_active_count > 0 && fl_cookie_tex) ? fl_active_count : 0;

	if (u->u_count < 0)
		return;
	if (eff == 0)
	{
		if (u->last_frame != r_framecount || u->last_enabled != 0)
		{
			GLP_Set1f (prog, u->u_count, 0.0f);
			/* Always bind flashlight samplers away from unit 0 so sampler2DShadow never collides with unit 0 / 2DArray */
			if (u->u_shadow >= 0)
			{
				if (fl_glActiveTexture)
				{
					GLuint stex = fl_shadow_tex;
					if (!stex)
					{
						FL_EnsureDummyShadowTex ();
						stex = fl_dummy_shadow_tex;
					}
					if (stex)
					{
						fl_glActiveTexture (GL_TEXTURE0_SGIS + FL_SHADOW_UNIT);
						qglBindTexture (GL_TEXTURE_2D, stex);
						FL_SetShadowCompareMode (1, (!r_fl_opt || r_fl_opt->value != 0.0f) ? 1 : 0);
						fl_glActiveTexture (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
					}
				}
				GLP_Set1i (prog, u->u_shadow, FL_SHADOW_UNIT);
			}
			if (u->u_cookie >= 0)
				GLP_Set1i (prog, u->u_cookie, FL_COOKIE_UNIT);
			u->last_frame = r_framecount;
			u->last_enabled = 0;
		}
		return;
	}

	if (fl_glActiveTexture)
	{
		GLuint stex = fl_shadow_tex;
		if (!stex)
		{
			FL_EnsureDummyShadowTex ();
			stex = fl_dummy_shadow_tex;
		}
		if (stex)
		{
			fl_glActiveTexture (GL_TEXTURE0_SGIS + FL_SHADOW_UNIT);
			qglBindTexture (GL_TEXTURE_2D, stex);
			FL_SetShadowCompareMode (1, (!r_fl_opt || r_fl_opt->value != 0.0f) ? 1 : 0);
		}
		fl_glActiveTexture (GL_TEXTURE0_SGIS + FL_COOKIE_UNIT);
		qglBindTexture (GL_TEXTURE_2D, fl_cookie_tex);
		fl_glActiveTexture (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	}

	if (u->last_frame != r_framecount || u->last_enabled != eff)
	{
		GLP_Set1f (prog, u->u_count, (float)eff);
		GLP_Set4fvN (prog, u->u_pos, KP_MAX_FLASHLIGHTS, fl_u_pos);
		GLP_Set4fvN (prog, u->u_col, KP_MAX_FLASHLIGHTS, fl_u_col);
		GLP_Set4fvN (prog, u->u_mat, KP_MAX_FLASHLIGHTS * 4, fl_u_mat);
		GLP_Set4fvN (prog, u->u_atlas, KP_MAX_FLASHLIGHTS, fl_u_atlas);
		GLP_Set1i (prog, u->u_shadow, FL_SHADOW_UNIT);
		GLP_Set1i (prog, u->u_cookie, FL_COOKIE_UNIT);
		if (u->u_eye >= 0)
			GLP_Set3fv (prog, u->u_eye, r_newrefdef.vieworg);
		u->last_frame = r_framecount;
		u->last_enabled = eff;
	}
}

void FL_BuildBrushXform (const entity_t *ent, float out_xform[12])
{
	if (!ent || (!ent->origin[0] && !ent->origin[1] && !ent->origin[2] &&
		!ent->angles[0] && !ent->angles[1] && !ent->angles[2]))
	{
		out_xform[0] = 1; out_xform[1] = 0; out_xform[2] = 0; out_xform[3] = 0;
		out_xform[4] = 0; out_xform[5] = 1; out_xform[6] = 0; out_xform[7] = 0;
		out_xform[8] = 0; out_xform[9] = 0; out_xform[10] = 1; out_xform[11] = 0;
		return;
	}
	if (ent->angles[0] || ent->angles[1] || ent->angles[2])
	{
		/* Matches R_DrawBrushModel_: angles[0] and angles[2] negated before R_RotateForEntity -> Rz(yaw) * Ry(pitch) * Rx(+roll) */
		const float d2r = (float)(M_PI / 180.0);
		float yaw = ent->angles[YAW] * d2r;
		float pitch = ent->angles[PITCH] * d2r;
		float roll = ent->angles[ROLL] * d2r;
		float cy = cosf (yaw), sy = sinf (yaw);
		float cp = cosf (pitch), sp = sinf (pitch);
		float cr = cosf (roll), sr = sinf (roll);

		out_xform[0] = cy * cp;  out_xform[1] = cy * sp * sr - sy * cr;  out_xform[2] = cy * sp * cr + sy * sr;  out_xform[3] = ent->origin[0];
		out_xform[4] = sy * cp;  out_xform[5] = sy * sp * sr + cy * cr;  out_xform[6] = sy * sp * cr - cy * sr;  out_xform[7] = ent->origin[1];
		out_xform[8] = -sp;      out_xform[9] = cp * sr;                 out_xform[10] = cp * cr;                out_xform[11] = ent->origin[2];
	}
	else
	{
		out_xform[0] = 1; out_xform[1] = 0; out_xform[2] = 0; out_xform[3] = ent->origin[0];
		out_xform[4] = 0; out_xform[5] = 1; out_xform[6] = 0; out_xform[7] = ent->origin[1];
		out_xform[8] = 0; out_xform[9] = 0; out_xform[10] = 1; out_xform[11] = ent->origin[2];
	}
}

static qboolean FL_EnsureSurfShader (void)
{
	char vs[4096], fs[20480];

	if (fl_surf_ready)
		return true;
	if (fl_surf_failed || !glcaps.gpu_ok)
		return false;

	Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, fl_surf_vs);
	Com_sprintf (fs, sizeof(fs), "%s%s%s", glp_snip_fog_fs, fl_snip_fs, fl_surf_fs);
	if (!GLP_Build (&fl_surf_prog, "fl_surf", vs, fs, "", NULL, 0))
	{
		fl_surf_failed = 1;
		return false;
	}
	fl_surf_u_tex = GLP_Uniform (&fl_surf_prog, "u_tex");
	fl_surf_u_lm = GLP_Uniform (&fl_surf_prog, "u_lm");
	fl_surf_u_fogon = GLP_Uniform (&fl_surf_prog, "u_fogon");
	fl_surf_u_tint = GLP_Uniform (&fl_surf_prog, "u_tint");
	fl_surf_u_params = GLP_Uniform (&fl_surf_prog, "u_params");
	fl_surf_u_xform = GLP_Uniform (&fl_surf_prog, "u_fl_xform");
	FL_QueryUniforms (&fl_surf_prog, &fl_surf_fl);
	fl_surf_ready = 1;
	return true;
}

qboolean FL_BeginSurfShader (int use_lm, float alpha_cutoff, int cutoff_gequal, float twosided, const float tint[4], const entity_t *ent)
{
	float xform[12];
	float params[4];

	if (fl_active_count <= 0 || !fl_cookie_tex || !FL_EnsureSurfShader ())
		return false;

	FL_BuildBrushXform (ent, xform);
	params[0] = use_lm ? 1.0f : 0.0f;
	params[1] = alpha_cutoff;
	params[2] = twosided;
	params[3] = cutoff_gequal ? 1.0f : 0.0f;

	GLP_Use (&fl_surf_prog);
	GLP_Set1i (&fl_surf_prog, fl_surf_u_tex, 0);
	GLP_Set1i (&fl_surf_prog, fl_surf_u_lm, 1);
	GLP_Set1f (&fl_surf_prog, fl_surf_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fv (&fl_surf_prog, fl_surf_u_tint, tint);
	GLP_Set4fv (&fl_surf_prog, fl_surf_u_params, params);
	GLP_Set4fvN (&fl_surf_prog, fl_surf_u_xform, 3, xform);
	FL_ApplyUniforms (&fl_surf_prog, &fl_surf_fl, 1);
	return true;
}

void FL_EndSurfShader (void)
{
	GLP_Use (NULL);
}

/* Build right-handed OpenGL column-major View, Proj, and ViewProj matrices for a spotlight */
static void FL_BuildLightMatrices (const rflashlight_t *L, float fov_deg, float znear, float zfar,
	float out_proj[16], float out_view[16], float out_vp[16])
{
	float f = 1.0f / tanf (fov_deg * (float)(M_PI / 360.0));
	float nf = 1.0f / (znear - zfar);
	vec3_t r, u, fwd;
	int col, row, k;

	VectorCopy (L->forward, fwd);
	VectorNormalize (fwd);
	VectorCopy (L->right, r);
	if (VectorLength (r) < 0.01f)
	{
		vec3_t tmp = { 0.0f, 0.0f, 1.0f };
		if (fabsf (fwd[2]) > 0.95f)
			VectorSet (tmp, 1.0f, 0.0f, 0.0f);
		CrossProduct (fwd, tmp, r);
	}
	VectorNormalize (r);
	CrossProduct (r, fwd, u);
	VectorNormalize (u);

	/* Projection matrix (column-major) */
	memset (out_proj, 0, sizeof(float) * 16);
	out_proj[0]  = f;
	out_proj[5]  = f;
	out_proj[10] = (zfar + znear) * nf;
	out_proj[11] = -1.0f;
	out_proj[14] = (2.0f * zfar * znear) * nf;

	/* View matrix: eye X = right, eye Y = up, eye Z = -forward (column-major) */
	memset (out_view, 0, sizeof(float) * 16);
	out_view[0]  = r[0];   out_view[4]  = r[1];   out_view[8]  = r[2];   out_view[12] = -DotProduct (r, L->origin);
	out_view[1]  = u[0];   out_view[5]  = u[1];   out_view[9]  = u[2];   out_view[13] = -DotProduct (u, L->origin);
	out_view[2]  = -fwd[0]; out_view[6]  = -fwd[1]; out_view[10] = -fwd[2]; out_view[14] =  DotProduct (fwd, L->origin);
	out_view[15] = 1.0f;

	/* out_vp = out_proj * out_view (column-major) */
	for (col = 0; col < 4; col++)
	{
		for (row = 0; row < 4; row++)
		{
			float s = 0.0f;
			for (k = 0; k < 4; k++)
				s += out_proj[k * 4 + row] * out_view[col * 4 + k];
			out_vp[col * 4 + row] = s;
		}
	}
}

/* Extract 5 inward-facing frustum planes from column-major ViewProj matrix */
static void FL_SetupCullFrustum (const rflashlight_t *L, float range, const float vp[16])
{
	int i;
	float r0[4], r1[4], r2[4], r3[4];
	float eq[5][4];

	VectorCopy (L->origin, fl_cull_org);
	fl_cull_range = range;
	for (i = 0; i < 3; i++)
	{
		fl_cull_mins[i] = L->origin[i] - range;
		fl_cull_maxs[i] = L->origin[i] + range;
	}

	for (i = 0; i < 4; i++)
	{
		r0[i] = vp[i * 4 + 0];
		r1[i] = vp[i * 4 + 1];
		r2[i] = vp[i * 4 + 2];
		r3[i] = vp[i * 4 + 3];
	}

	for (i = 0; i < 4; i++)
	{
		eq[0][i] = r3[i] + r0[i];	/* left */
		eq[1][i] = r3[i] - r0[i];	/* right */
		eq[2][i] = r3[i] + r1[i];	/* bottom */
		eq[3][i] = r3[i] - r1[i];	/* top */
		eq[4][i] = r3[i] - r2[i];	/* far */
	}

	for (i = 0; i < 5; i++)
	{
		float len = sqrtf (eq[i][0] * eq[i][0] + eq[i][1] * eq[i][1] + eq[i][2] * eq[i][2]);
		if (len > 1e-6f)
		{
			fl_cull_planes[i].normal[0] = eq[i][0] / len;
			fl_cull_planes[i].normal[1] = eq[i][1] / len;
			fl_cull_planes[i].normal[2] = eq[i][2] / len;
			fl_cull_planes[i].dist = -eq[i][3] / len;
		}
		else
		{
			VectorSet (fl_cull_planes[i].normal, 0.0f, 0.0f, 1.0f);
			fl_cull_planes[i].dist = -1e9f;
		}
		fl_cull_planes[i].type = 5;
		fl_cull_planes[i].signbits =
			(fl_cull_planes[i].normal[0] < 0 ? 1 : 0) |
			(fl_cull_planes[i].normal[1] < 0 ? 2 : 0) |
			(fl_cull_planes[i].normal[2] < 0 ? 4 : 0);
	}
}

qboolean FL_CullBox (const vec3_t mins, const vec3_t maxs)
{
	int i;

	if (maxs[0] < fl_cull_mins[0] || mins[0] > fl_cull_maxs[0]
		|| maxs[1] < fl_cull_mins[1] || mins[1] > fl_cull_maxs[1]
		|| maxs[2] < fl_cull_mins[2] || mins[2] > fl_cull_maxs[2])
		return true;

	for (i = 0; i < 5; i++)
	{
		if (BOX_ON_PLANE_SIDE ((float *)mins, (float *)maxs, &fl_cull_planes[i]) == 2)
			return true;
	}
	return false;
}

qboolean FL_CullSphere (const vec3_t org, float radius)
{
	int i;
	vec3_t d;

	VectorSubtract (org, fl_cull_org, d);
	if (DotProduct (d, d) > (fl_cull_range + radius) * (fl_cull_range + radius))
		return true;

	for (i = 0; i < 5; i++)
	{
		if (DotProduct (org, fl_cull_planes[i].normal) - fl_cull_planes[i].dist < -radius)
			return true;
	}
	return false;
}

const byte *FL_CullPVS (void)
{
	return fl_cull_pvs;
}

qboolean FL_AnyCullBox (const vec3_t mins, const vec3_t maxs)
{
	int l, i;

	if (fl_active_count <= 0)
		return true;
	for (l = 0; l < fl_active_count; l++)
	{
		qboolean culled = false;
		if (maxs[0] < fl_all_mins[l][0] || mins[0] > fl_all_maxs[l][0]
			|| maxs[1] < fl_all_mins[l][1] || mins[1] > fl_all_maxs[l][1]
			|| maxs[2] < fl_all_mins[l][2] || mins[2] > fl_all_maxs[l][2])
			continue;
		for (i = 0; i < 5; i++)
		{
			if (BOX_ON_PLANE_SIDE ((float *)mins, (float *)maxs, &fl_all_planes[l][i]) == 2)
			{
				culled = true;
				break;
			}
		}
		if (!culled)
			return false;
	}
	return true;
}

qboolean FL_AnyAffectsPlane (const cplane_t *plane, qboolean planeback)
{
	int l;

	if (fl_active_count <= 0 || !plane)
		return false;
	for (l = 0; l < fl_active_count; l++)
	{
		float d = DotProduct (fl_all_org[l], plane->normal) - plane->dist;
		if (planeback)
			d = -d;
		if (d >= -2.0f && d <= fl_all_range[l] + 2.0f)
			return true;
	}
	return false;
}

void FL_UseDepthShader (int alpha_mask)
{
	if (!fl_depth_ready)
	{
		GLP_Use (NULL);
		return;
	}
	if (alpha_mask)
	{
		GLP_Use (&fl_depth_alpha_prog);
		GLP_Set1i (&fl_depth_alpha_prog, fl_depth_alpha_u_tex, 0);
	}
	else
	{
		GLP_Use (&fl_depth_opaque_prog);
	}
}

void FL_RenderShadowMaps (void)
{
	int		i, e, max_sh, want_sh;
	int		tile_sz;
	float	proj[KP_MAX_FLASHLIGHTS][16];
	float	view[KP_MAX_FLASHLIGHTS][16];
	float	vp[KP_MAX_FLASHLIGHTS][16];
	float	ranges[KP_MAX_FLASHLIGHTS];
	float	intensity_scale;
	float	default_fov, default_range;
	int		shadow_count = 0;
	int		fl_opt = (!r_fl_opt || r_fl_opt->value != 0.0f) ? 1 : 0;
	int		single_full;

	fl_active_count = 0;
	fl_cull_pvs = NULL;

	if (fl_count <= 0 || !FL_IsProjectedReady ())
		return;
	if (!r_worldmodel || (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA)))
		return;

	FL_BuildCookieTexture ();

	intensity_scale = r_flashlight_intensity ? r_flashlight_intensity->value : 1.65f;
	if (intensity_scale < 0.1f)
		intensity_scale = 0.1f;
	default_fov = r_flashlight_fov ? r_flashlight_fov->value : 60.0f;
	if (default_fov < 20.0f)
		default_fov = 20.0f;
	else if (default_fov > 115.0f)
		default_fov = 115.0f;
	default_range = r_flashlight_range ? r_flashlight_range->value : 900.0f;
	if (default_range < 128.0f)
		default_range = 128.0f;

	want_sh = (r_flashlight_shadows && r_flashlight_shadows->value != 0.0f) ? 1 : 0;
	max_sh = r_flashlight_max_shadows ? (int)r_flashlight_max_shadows->value : KP_MAX_FLASHLIGHTS;
	if (max_sh < 0)
		max_sh = 0;
	else if (max_sh > KP_MAX_FLASHLIGHTS)
		max_sh = KP_MAX_FLASHLIGHTS;
	if (!want_sh || max_sh == 0 || !FL_EnsureShadowAtlas ())
		max_sh = 0;

	shadow_count = (fl_count < max_sh) ? fl_count : max_sh;
	single_full = (fl_opt && shadow_count == 1) ? 1 : 0;
	tile_sz = (fl_atlas_size > 0) ? (single_full ? fl_atlas_size : (fl_atlas_size / 2)) : 512;

	memset (fl_u_pos, 0, sizeof(fl_u_pos));
	memset (fl_u_col, 0, sizeof(fl_u_col));
	memset (fl_u_mat, 0, sizeof(fl_u_mat));
	memset (fl_u_atlas, 0, sizeof(fl_u_atlas));

	for (i = 0; i < fl_count; i++)
	{
		const rflashlight_t *L = &fl_lights[i];
		float fov = (L->fov_deg > 10.0f) ? L->fov_deg : default_fov;
		float rng = (L->range > 64.0f) ? L->range : default_range;
		int has_sh = (i < shadow_count) ? 1 : 0;
		int row;

		ranges[i] = rng;
		FL_BuildLightMatrices (L, fov, 3.0f, rng, proj[i], view[i], vp[i]);

		/* Save per-light frustum planes for render-pass world/chunk culling (FL_AnyCullBox) */
		FL_SetupCullFrustum (L, rng, vp[i]);
		VectorCopy (fl_cull_org, fl_all_org[i]);
		fl_all_range[i] = fl_cull_range;
		VectorCopy (fl_cull_mins, fl_all_mins[i]);
		VectorCopy (fl_cull_maxs, fl_all_maxs[i]);
		memcpy (fl_all_planes[i], fl_cull_planes, sizeof(fl_cull_planes));

		fl_u_pos[i * 4 + 0] = L->origin[0];
		fl_u_pos[i * 4 + 1] = L->origin[1];
		fl_u_pos[i * 4 + 2] = L->origin[2];
		fl_u_pos[i * 4 + 3] = 1.0f / rng;

		fl_u_col[i * 4 + 0] = L->color[0] * intensity_scale;
		fl_u_col[i * 4 + 1] = L->color[1] * intensity_scale;
		fl_u_col[i * 4 + 2] = L->color[2] * intensity_scale;
		fl_u_col[i * 4 + 3] = has_sh ? 1.0f : 0.0f;

		/* Store column-major vp[i] as 4 row vec4s for dot() in GLSL */
		for (row = 0; row < 4; row++)
		{
			fl_u_mat[(i * 4 + row) * 4 + 0] = vp[i][0 + row];
			fl_u_mat[(i * 4 + row) * 4 + 1] = vp[i][4 + row];
			fl_u_mat[(i * 4 + row) * 4 + 2] = vp[i][8 + row];
			fl_u_mat[(i * 4 + row) * 4 + 3] = vp[i][12 + row];
		}

		if (single_full)
		{
			fl_u_atlas[i * 4 + 0] = 0.0f;
			fl_u_atlas[i * 4 + 1] = 0.0f;
			fl_u_atlas[i * 4 + 2] = 1.0f;
		}
		else
		{
			fl_u_atlas[i * 4 + 0] = (i & 1) ? 0.5f : 0.0f;
			fl_u_atlas[i * 4 + 1] = (i & 2) ? 0.5f : 0.0f;
			fl_u_atlas[i * 4 + 2] = 0.5f;
		}
		fl_u_atlas[i * 4 + 3] = (fl_atlas_size > 0) ? (1.0f / (float)fl_atlas_size) : (1.0f / 1024.0f);
	}

	fl_active_count = fl_count;

	if (shadow_count <= 0 || !fl_fbo || !fl_depth_ready)
		return;

	/* ---- Shadow-map depth pass into full atlas (1 light) or 2x2 atlas (2..4 lights) ---- */
	fl_glBindFramebuffer (GL_FRAMEBUFFER, fl_fbo);
	qglDrawBuffer (GL_NONE);
	qglReadBuffer (GL_NONE);
	qglColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	qglEnable (GL_DEPTH_TEST);
	qglDepthMask (GL_TRUE);
	qglDepthFunc (GL_LEQUAL);
	qglDepthRange (0.0, 1.0);
	qglEnable (GL_CULL_FACE);
	qglCullFace (GL_FRONT);
	qglDisable (GL_BLEND);
	qglDisable (GL_ALPHA_TEST);
	qglDisable (GL_FOG);
	qglEnable (GL_POLYGON_OFFSET_FILL);
	qglPolygonOffset (2.2f, 4.0f);
	qglEnable (GL_SCISSOR_TEST);
	GL_EnableMultitexture (false);
	GL_SelectTexture (GL_TEXTURE0_SGIS);

	for (i = 0; i < shadow_count; i++)
	{
		const rflashlight_t *L = &fl_lights[i];
		int vx = single_full ? 0 : ((i & 1) * tile_sz);
		int vy = single_full ? 0 : (((i >> 1) & 1) * tile_sz);

		qglViewport (vx, vy, tile_sz, tile_sz);
		qglScissor (vx, vy, tile_sz, tile_sz);
		qglClearDepth (1.0);
		qglClear (GL_DEPTH_BUFFER_BIT);

		qglMatrixMode (GL_PROJECTION);
		qglLoadMatrixf (proj[i]);
		qglMatrixMode (GL_MODELVIEW);
		qglLoadMatrixf (view[i]);

		FL_SetupCullFrustum (L, ranges[i], vp[i]);

		/* Resolve BSP PVS from flashlight origin so shadow pass skips rooms behind opaque walls */
		fl_cull_pvs = NULL;
		if (fl_opt && !r_novis->value && r_worldmodel && r_worldmodel->vis)
		{
			mleaf_t *leaf = Mod_PointInLeaf ((float *)L->origin, r_worldmodel);
			if (!leaf || leaf->cluster < 0 || (leaf->contents & CONTENTS_SOLID))
			{
				vec3_t probe;
				VectorMA (L->origin, 4.0f, L->forward, probe);
				leaf = Mod_PointInLeaf (probe, r_worldmodel);
			}
			if (leaf && leaf->cluster >= 0 && !(leaf->contents & CONTENTS_SOLID))
				fl_cull_pvs = Mod_ClusterPVS (leaf->cluster, r_worldmodel);
		}

		/* 1. Static world + static func_walls + alpha-cutout fences/grates */
		if (!RC_DrawShadowDepth ())
			RW_DrawShadowDepth ();

		/* 2. Dynamic brush entities (doors, moving crates, platforms) & mesh entities (players, NPCs, props, ragdolls, view weapons) */
		for (e = 0; e < r_newrefdef.num_entities; e++)
		{
			entity_t *ent = &r_newrefdef.entities[e];

			if (!ent->model)
				continue;
			if (ent->flags & (RF_BEAM | RF_TRANSLUCENT))
				continue;
			if ((ent->flags & RF_WEAPONMODEL) && (ent->renderfx2 & RF2_NOSHADOW))
				continue;
			if ((L->flags & RFL_LOCAL) && (ent->flags & RF_VIEWERMODEL))
				continue;

			if (ent->model->type == mod_brush)
			{
				extern void RW_DrawBrushShadowDepth (entity_t *ent);
				vec3_t mins, maxs;
				float rad = ent->model->radius > 0 ? ent->model->radius : 128.0f;

				if (ent->angles[0] || ent->angles[1] || ent->angles[2])
				{
					VectorSet (mins, ent->origin[0] - rad, ent->origin[1] - rad, ent->origin[2] - rad);
					VectorSet (maxs, ent->origin[0] + rad, ent->origin[1] + rad, ent->origin[2] + rad);
				}
				else
				{
					VectorAdd (ent->origin, ent->model->mins, mins);
					VectorAdd (ent->origin, ent->model->maxs, maxs);
				}
				if (FL_CullBox (mins, maxs))
					continue;
				RW_DrawBrushShadowDepth (ent);
			}
			else if (ent->model->type == mod_alias && ent->model->rm)
			{
				vec3_t d;
				float rad = ent->model->radius > 0 ? ent->model->radius : 64.0f;

				if (ent->scale != 0.0f)
				{
					float grow = ent->scale + 1.0f;
					if (grow < 0.01f)
						grow = 0.01f;
					rad *= grow;
				}
				VectorSubtract (ent->origin, L->origin, d);
				/* Skip the light owner's own body parts so they don't occlude their own beam
				 * (but keep 1st-person view weapons so shining a flashlight across a held gun casts shadows!) */
				if ((L->flags & RFL_LOCAL) && !(ent->flags & RF_WEAPONMODEL) && DotProduct (d, d) < 28.0f * 28.0f)
					continue;
				if (!(L->flags & RFL_LOCAL) && L->owner_entnum > 0 && DotProduct (d, d) < 30.0f * 30.0f)
					continue;
				if ((ent->flags & RF_WEAPONMODEL) && rad < 48.0f)
					rad = 48.0f;
				if (FL_CullSphere (ent->origin, rad))
					continue;
				RM_DrawShadowDepth (ent);
			}
		}
	}

	/* Restore GL state cleanly */
	fl_cull_pvs = NULL;
	GLP_Use (NULL);
	GLV_Invalidate ();
	qglDisable (GL_SCISSOR_TEST);
	qglDisable (GL_POLYGON_OFFSET_FILL);
	qglColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	{
		GLuint restore_fbo = (GLuint)POST_SceneFramebuffer ();
		fl_glBindFramebuffer (GL_FRAMEBUFFER, restore_fbo);
		if (!restore_fbo)
		{
			qglDrawBuffer (GL_BACK);
			qglReadBuffer (GL_BACK);
			qglViewport (0, 0, vid.width, vid.height);
		}
	}
	FL_SetShadowCompareMode (1, fl_opt);
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
}

static qboolean FL_EnsureConeVBO (void)
{
	const int segs = 28;
	const int rings = 18;
	float verts[(18 + 1) * (28 + 1) * 3];
	unsigned short idx[18 * 28 * 6];
	int r, i, vn = 0, in = 0;

	if (fl_cone_vbo_ready && fl_cone_vbo.id && fl_cone_ibo.id)
		return true;
	if (!glcaps.gpu_ok)
		return false;

	for (r = 0; r <= rings; r++)
	{
		float u = (float)r / (float)rings;
		float t = u * (0.25f + 0.75f * u);
		for (i = 0; i <= segs; i++)
		{
			float a = (float)i * (float)(2.0 * M_PI / segs);
			verts[vn++] = cosf (a);
			verts[vn++] = sinf (a);
			verts[vn++] = t;
		}
	}
	for (r = 0; r < rings; r++)
	{
		for (i = 0; i < segs; i++)
		{
			unsigned short v00 = (unsigned short)(r * (segs + 1) + i);
			unsigned short v10 = (unsigned short)(v00 + 1);
			unsigned short v01 = (unsigned short)(v00 + (segs + 1));
			unsigned short v11 = (unsigned short)(v01 + 1);
			idx[in++] = v00; idx[in++] = v11; idx[in++] = v01;
			idx[in++] = v00; idx[in++] = v10; idx[in++] = v11;
		}
	}

	GLB_CreateStatic (&fl_cone_vbo, GLC_ARRAY_BUFFER, verts, (int)sizeof(verts));
	GLB_CreateStatic (&fl_cone_ibo, GLC_ELEMENT_ARRAY_BUFFER, idx, (int)sizeof(idx));
	fl_cone_num_idx = in;
	fl_cone_vbo_ready = (fl_cone_vbo.id != 0 && fl_cone_ibo.id != 0) ? 1 : 0;
	return fl_cone_vbo_ready ? true : false;
}

static qboolean FL_EnsureConeVBOShader (void)
{
	if (fl_cvbo_ready)
		return true;
	if (fl_cvbo_failed || !glcaps.gpu_ok)
		return false;
	if (!GLP_Build (&fl_cone_vbo_prog, "fl_cone_vbo", fl_cone_vbo_vs, fl_cone_fs, "", NULL, 0))
	{
		fl_cvbo_failed = 1;
		return false;
	}
	fl_cvbo_u_eye = GLP_Uniform (&fl_cone_vbo_prog, "u_eye");
	fl_cvbo_u_params = GLP_Uniform (&fl_cone_vbo_prog, "u_params");
	fl_cvbo_u_mat = GLP_Uniform (&fl_cone_vbo_prog, "u_mat");
	fl_cvbo_u_atlas = GLP_Uniform (&fl_cone_vbo_prog, "u_atlas");
	fl_cvbo_u_shadow = GLP_Uniform (&fl_cone_vbo_prog, "u_shadow");
	fl_cvbo_u_fogon = GLP_Uniform (&fl_cone_vbo_prog, "u_fogon");
	fl_cvbo_u_org = GLP_Uniform (&fl_cone_vbo_prog, "u_cone_org");
	fl_cvbo_u_fwd = GLP_Uniform (&fl_cone_vbo_prog, "u_cone_fwd");
	fl_cvbo_u_right = GLP_Uniform (&fl_cone_vbo_prog, "u_cone_right");
	fl_cvbo_u_up = GLP_Uniform (&fl_cone_vbo_prog, "u_cone_up");
	fl_cvbo_u_col = GLP_Uniform (&fl_cone_vbo_prog, "u_cone_col");
	fl_cvbo_ready = 1;
	return true;
}

static void FL_DrawConeShellVBO (const vec3_t origin, const vec3_t fwd, const vec3_t right, const vec3_t up,
	float z_start, float length, float start_r, float tan_half, const float rgb[3], float alpha,
	const float params[4], const float mat[16], const float atlas[4])
{
	float uorg[4], ufwd[4], uright[4], uup[4], ucol[4];

	if (length <= 4.0f || alpha <= 0.0005f)
		return;

	uorg[0] = origin[0]; uorg[1] = origin[1]; uorg[2] = origin[2]; uorg[3] = z_start;
	ufwd[0] = fwd[0];    ufwd[1] = fwd[1];    ufwd[2] = fwd[2];    ufwd[3] = length;
	uright[0] = right[0]; uright[1] = right[1]; uright[2] = right[2]; uright[3] = start_r;
	uup[0] = up[0];      uup[1] = up[1];      uup[2] = up[2];      uup[3] = tan_half;
	ucol[0] = rgb[0];    ucol[1] = rgb[1];    ucol[2] = rgb[2];    ucol[3] = alpha;

	GLP_Use (&fl_cone_vbo_prog);
	GLP_Set3fv (&fl_cone_vbo_prog, fl_cvbo_u_eye, r_newrefdef.vieworg);
	GLP_Set1i (&fl_cone_vbo_prog, fl_cvbo_u_shadow, FL_SHADOW_UNIT);
	GLP_Set1f (&fl_cone_vbo_prog, fl_cvbo_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_params, params);
	GLP_Set4fvN (&fl_cone_vbo_prog, fl_cvbo_u_mat, 4, mat);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_atlas, atlas);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_org, uorg);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_fwd, ufwd);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_right, uright);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_up, uup);
	GLP_Set4fv (&fl_cone_vbo_prog, fl_cvbo_u_col, ucol);

	GLV_BindBuffer (GLC_ARRAY_BUFFER, fl_cone_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, fl_cone_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 12, (const void *)0);
	qglDrawElements (GL_TRIANGLES, fl_cone_num_idx, GL_UNSIGNED_SHORT, (const void *)0);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
}

static qboolean FL_EnsureConeShader (void)
{
	if (fl_cone_ready)
		return true;
	if (fl_cone_failed || !glcaps.gpu_ok)
		return false;
	if (!GLP_Build (&fl_cone_prog, "fl_cone", fl_cone_vs, fl_cone_fs, "", NULL, 0))
	{
		fl_cone_failed = 1;
		return false;
	}
	fl_cone_u_eye = GLP_Uniform (&fl_cone_prog, "u_eye");
	fl_cone_u_params = GLP_Uniform (&fl_cone_prog, "u_params");
	fl_cone_u_mat = GLP_Uniform (&fl_cone_prog, "u_mat");
	fl_cone_u_atlas = GLP_Uniform (&fl_cone_prog, "u_atlas");
	fl_cone_u_shadow = GLP_Uniform (&fl_cone_prog, "u_shadow");
	fl_cone_u_fogon = GLP_Uniform (&fl_cone_prog, "u_fogon");
	fl_cone_ready = 1;
	return true;
}

/* Emit one open tapered volumetric cone shell with CW outer winding (matches Quake2 GL_FRONT culling) */
static void FL_EmitConeShell (const vec3_t origin, const vec3_t fwd, const vec3_t right, const vec3_t up,
	float z_start, float length, float start_r, float tan_half, const float rgb[3], float alpha)
{
	const int segs = 28;
	const int rings = 18;
	float cs[29], sn[29];
	int i, r;
	float inv_nlen = 1.0f / sqrtf (1.0f + tan_half * tan_half);

	if (length <= 4.0f || alpha <= 0.0005f)
		return;

	for (i = 0; i <= segs; i++)
	{
		float a = (float)i * (float)(2.0 * M_PI / segs);
		cs[i] = cosf (a);
		sn[i] = sinf (a);
	}

	qglColor4f (rgb[0], rgb[1], rgb[2], alpha);
	qglBegin (GL_TRIANGLES);
	for (r = 0; r < rings; r++)
	{
		float u0 = (float)r / (float)rings;
		float u1 = (float)(r + 1) / (float)rings;
		float t0 = u0 * (0.25f + 0.75f * u0);
		float t1 = u1 * (0.25f + 0.75f * u1);
		float z0 = z_start + t0 * length;
		float z1 = z_start + t1 * length;
		float ring_r0 = start_r + t0 * length * tan_half;
		float ring_r1 = start_r + t1 * length * tan_half;

		for (i = 0; i < segs; i++)
		{
			int i1 = i + 1;
			vec3_t n0, n1, p00, p01, p10, p11;
			int k;

			for (k = 0; k < 3; k++)
			{
				float d0 = cs[i]  * right[k] + sn[i]  * up[k];
				float d1 = cs[i1] * right[k] + sn[i1] * up[k];
				n0[k] = (d0 - tan_half * fwd[k]) * inv_nlen;
				n1[k] = (d1 - tan_half * fwd[k]) * inv_nlen;
				p00[k] = origin[k] + z0 * fwd[k] + ring_r0 * d0;
				p01[k] = origin[k] + z1 * fwd[k] + ring_r1 * d0;
				p10[k] = origin[k] + z0 * fwd[k] + ring_r0 * d1;
				p11[k] = origin[k] + z1 * fwd[k] + ring_r1 * d1;
			}

			/* Triangle 1: p00 -> p11 -> p01 (CW viewed from outside -> kept by Quake2 GL_FRONT culling) */
			qglNormal3fv (n0); qglTexCoord2f (t0, 0.0f); qglVertex3fv (p00);
			qglNormal3fv (n1); qglTexCoord2f (t1, 0.0f); qglVertex3fv (p11);
			qglNormal3fv (n0); qglTexCoord2f (t1, 0.0f); qglVertex3fv (p01);

			/* Triangle 2: p00 -> p10 -> p11 */
			qglNormal3fv (n0); qglTexCoord2f (t0, 0.0f); qglVertex3fv (p00);
			qglNormal3fv (n1); qglTexCoord2f (t0, 0.0f); qglVertex3fv (p10);
			qglNormal3fv (n1); qglTexCoord2f (t1, 0.0f); qglVertex3fv (p11);
		}
	}
	qglEnd ();
}

void FL_DrawVolumetricCones (void)
{
	float		vol_scale;
	float		default_fov, default_range;
	GLenum		saved_src, saved_dst;
	qboolean	check_bsp;
	qboolean	use_vbo;
	int			fl_opt = (!r_fl_opt || r_fl_opt->value != 0.0f) ? 1 : 0;
	int			i;

	if (fl_active_count <= 0 || !R_GLDynamicActive ())
		return;
	if (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		return;
	vol_scale = r_flashlight_volumetric ? r_flashlight_volumetric->value : 1.0f;
	if (vol_scale <= 0.01f)
		return;
	if (vol_scale > 2.5f)
		vol_scale = 2.5f;
	if (!FL_EnsureConeShader ())
		return;

	use_vbo = (fl_opt && FL_EnsureConeVBO () && FL_EnsureConeVBOShader ()) ? true : false;

	default_fov = r_flashlight_fov ? r_flashlight_fov->value : 60.0f;
	if (default_fov < 20.0f) default_fov = 20.0f;
	else if (default_fov > 115.0f) default_fov = 115.0f;
	default_range = r_flashlight_range ? r_flashlight_range->value : 900.0f;
	if (default_range < 128.0f) default_range = 128.0f;

	check_bsp = (r_worldmodel && r_worldmodel->nodes && r_worldmodel->submodels) ? true : false;

	GLS_BlendFunc (&saved_src, &saved_dst);
	qglLoadMatrixf (r_world_matrix);
	GL_EnableMultitexture (false);
	qglDisable (GL_TEXTURE_2D);
	qglDisable (GL_ALPHA_TEST);
	qglEnable (GL_DEPTH_TEST);
	qglDepthMask (GL_FALSE);
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_ONE, GL_ONE);
	qglEnable (GL_CULL_FACE);
	qglCullFace (GL_FRONT);

	/* Volumetric cone shader reads raw linearizable depth for wall feathering; bind shadow atlas and raw sampler temporarily */
	if (fl_glActiveTexture && fl_shadow_tex)
	{
		fl_glActiveTexture (GL_TEXTURE0_SGIS + FL_SHADOW_UNIT);
		qglBindTexture (GL_TEXTURE_2D, fl_shadow_tex);
		FL_SetShadowCompareMode (0, 0);
		fl_glActiveTexture (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	}

	if (!use_vbo)
	{
		GLP_Use (&fl_cone_prog);
		GLP_Set3fv (&fl_cone_prog, fl_cone_u_eye, r_newrefdef.vieworg);
		GLP_Set1i (&fl_cone_prog, fl_cone_u_shadow, FL_SHADOW_UNIT);
		GLP_Set1f (&fl_cone_prog, fl_cone_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	}

	for (i = 0; i < fl_active_count; i++)
	{
		const rflashlight_t *L = &fl_lights[i];
		vec3_t	fwd, right, up, cone_org;
		float	fov = (L->fov_deg > 10.0f) ? L->fov_deg : default_fov;
		float	rng = (L->range > 64.0f) ? L->range : default_range;
		float	has_sh = (fl_u_col[i * 4 + 3] > 0.5f && fl_shadow_tex) ? 1.0f : 0.0f;
		float	params[4];
		float	core_rgb[3], spill_rgb[3];
		float	max_len;
		qboolean is_fp = (L->flags & RFL_FIRSTPERSON) ? true : false;

		VectorCopy (L->forward, fwd);
		if (VectorNormalize (fwd) < 0.01f)
			continue;
		VectorCopy (L->right, right);
		if (VectorNormalize (right) < 0.01f)
		{
			vec3_t tmp = { 0.0f, 0.0f, 1.0f };
			if (fabsf (fwd[2]) > 0.95f)
				VectorSet (tmp, 1.0f, 0.0f, 0.0f);
			CrossProduct (fwd, tmp, right);
			VectorNormalize (right);
		}
		CrossProduct (right, fwd, up);
		VectorNormalize (up);

		if (!use_vbo)
		{
			GLP_Set4fvN (&fl_cone_prog, fl_cone_u_mat, 4, &fl_u_mat[i * 16]);
			GLP_Set4fv (&fl_cone_prog, fl_cone_u_atlas, &fl_u_atlas[i * 4]);
		}

		core_rgb[0] = L->color[0] * 1.00f;
		core_rgb[1] = L->color[1] * 0.95f;
		core_rgb[2] = L->color[2] * 0.85f;
		spill_rgb[0] = L->color[0] * 0.94f;
		spill_rgb[1] = L->color[1] * 0.92f;
		spill_rgb[2] = L->color[2] * 0.88f;

		if (is_fp)
		{
			/* Use the EXACT same 3D apex (L->origin) and axis (L->forward) as the projected cookie frustum!
			 * Starting at z_start = d_apex with start_r = z_start * tan_half means ring_r(z) == z * tan_half
			 * everywhere, so the cone surface and projected cookie rim coincide identically at every wall distance & FOV. */
			float gun_fovy = (r_newrefdef.gun_fov_y > 10.0f) ? r_newrefdef.gun_fov_y : r_newrefdef.fov_y;
			float fov_ratio = 1.0f;
			float tan_full = tanf (fov * (float)(M_PI / 360.0));
			float tan_outer = tan_full * 0.92f;
			float tan_inner = tan_full * 0.62f;
			float tan_edge = tan_full * 0.90f;
			float z_start;
			vec3_t endpt;

			if (gun_fovy > 10.0f && r_newrefdef.fov_y > 10.0f)
				fov_ratio = tanf (r_newrefdef.fov_y * (float)(M_PI / 360.0))
					/ tanf (gun_fovy * (float)(M_PI / 360.0));

			z_start = (tan_edge > 0.05f) ? ((1.55f * fov_ratio) / tan_edge) : 2.98f;
			VectorCopy (L->origin, cone_org);

			max_len = (rng * 0.45f < 260.0f) ? (rng * 0.45f) : 260.0f;
			if (check_bsp && has_sh < 0.5f)
			{
				float frac;
				VectorMA (cone_org, z_start + max_len, fwd, endpt);
				frac = OVL_SolidFrac (r_worldmodel, cone_org, endpt);
				if (frac < 1.0f)
				{
					float hit = frac * (z_start + max_len) - z_start;
					if (hit < max_len)
						max_len = hit;
				}
			}

			params[0] = 1.0f;
			params[1] = (has_sh > 0.5f) ? rng : 0.0f;
			params[2] = 6.0f;
			params[3] = 14.0f;

			/* Co-apical cone shells: 0.92 outer shell matches the exact 0.90 cookie rim cleanly on both flanks
			 * without overhanging above the cookie, with shadow-depth wall feathering erasing the intersection seam. */
			if (use_vbo)
			{
				FL_DrawConeShellVBO (cone_org, fwd, right, up, z_start, max_len,
					z_start * tan_outer, tan_outer, spill_rgb, 0.090f * vol_scale,
					params, &fl_u_mat[i * 16], &fl_u_atlas[i * 4]);
				FL_DrawConeShellVBO (cone_org, fwd, right, up, z_start, max_len * 0.85f,
					z_start * tan_inner, tan_inner, core_rgb, 0.022f * vol_scale,
					params, &fl_u_mat[i * 16], &fl_u_atlas[i * 4]);
			}
			else
			{
				GLP_Use (&fl_cone_prog);
				GLP_Set4fv (&fl_cone_prog, fl_cone_u_params, params);
				FL_EmitConeShell (cone_org, fwd, right, up, z_start, max_len,
					z_start * tan_outer, tan_outer, spill_rgb, 0.090f * vol_scale);
				FL_EmitConeShell (cone_org, fwd, right, up, z_start, max_len * 0.85f,
					z_start * tan_inner, tan_inner, core_rgb, 0.022f * vol_scale);
			}

			/* Front-facing directional bulb lightflare (visible ONLY when looking at the front lens,
			 * e.g. shining your VR off-hand flashlight back into your own face -> blinding glare).
			 * Drawn in the weapon depth range (R_GunPerspective + RF_DEPTHHACK) with depth test ON
			 * so the flashlight housing and held weapon physically occlude the bulb. */
			{
				vec3_t gpos, to_eye;
				float eye_dist, facing;

				VectorMA (cone_org, z_start + 0.45f, fwd, gpos);
				VectorSubtract (r_newrefdef.vieworg, gpos, to_eye);
				eye_dist = VectorNormalize (to_eye);
				facing = DotProduct (fwd, to_eye);

				if (facing > 0.06f && eye_dist > 1.5f
					&& (!check_bsp || OVL_SolidFrac (r_worldmodel, r_newrefdef.vieworg, gpos) >= 0.99f))
				{
					float core_a, glare_a, r_core, r_glare, close_fac;
					vec3_t p0, p1, p2, p3;

					close_fac = 1.0f - FL_SmoothStep (6.0f, 52.0f, eye_dist);
					core_a  = (0.45f + 1.55f * powf (facing, 1.35f)) * (0.75f + 0.75f * close_fac);
					r_core  = (1.65f + 1.10f * facing) * (0.85f + 0.35f * close_fac);
					glare_a = 1.15f * powf (facing, 2.8f) * (0.20f + 0.95f * close_fac);
					r_glare = (4.5f + 10.5f * powf (facing, 1.5f)) * (0.55f + 0.85f * close_fac);
					if (r_glare > eye_dist * 1.45f)
						r_glare = eye_dist * 1.45f;

					params[0] = 2.0f;
					params[1] = 0.0f;
					params[2] = 0.0f;
					params[3] = 1.0f;
					GLP_Use (&fl_cone_prog);
					GLP_Set3fv (&fl_cone_prog, fl_cone_u_eye, r_newrefdef.vieworg);
					GLP_Set1i (&fl_cone_prog, fl_cone_u_shadow, FL_SHADOW_UNIT);
					GLP_Set1f (&fl_cone_prog, fl_cone_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
					GLP_Set4fv (&fl_cone_prog, fl_cone_u_params, params);

					qglMatrixMode (GL_PROJECTION);
					qglPushMatrix ();
					qglLoadIdentity ();
					R_GunPerspective (R_GunNear ());
					qglMatrixMode (GL_MODELVIEW);
					qglDepthRange (gldepthmin, gldepthmin + 0.3 * (gldepthmax - gldepthmin));
					qglDisable (GL_CULL_FACE);

					/* Crisp incandescent bulb core seated right on the front lens glass */
					qglColor4f (core_rgb[0], core_rgb[1], core_rgb[2], core_a);
					VectorMA (gpos, -r_core, vright, p0); VectorMA (p0, -r_core, vup, p0);
					VectorMA (gpos,  r_core, vright, p1); VectorMA (p1, -r_core, vup, p1);
					VectorMA (gpos,  r_core, vright, p2); VectorMA (p2,  r_core, vup, p2);
					VectorMA (gpos, -r_core, vright, p3); VectorMA (p3,  r_core, vup, p3);
					qglBegin (GL_QUADS);
					qglTexCoord2f (0.0f, 0.0f); qglVertex3fv (p0);
					qglTexCoord2f (1.0f, 0.0f); qglVertex3fv (p1);
					qglTexCoord2f (1.0f, 1.0f); qglVertex3fv (p2);
					qglTexCoord2f (0.0f, 1.0f); qglVertex3fv (p3);
					qglEnd ();

					/* Wide blinding glare bloom when aimed directly into your eyes */
					if (glare_a > 0.02f)
					{
						vec3_t bpos;
						VectorMA (gpos, 0.35f, to_eye, bpos);
						qglColor4f (core_rgb[0], core_rgb[1], core_rgb[2], glare_a);
						VectorMA (bpos, -r_glare, vright, p0); VectorMA (p0, -r_glare, vup, p0);
						VectorMA (bpos,  r_glare, vright, p1); VectorMA (p1, -r_glare, vup, p1);
						VectorMA (bpos,  r_glare, vright, p2); VectorMA (p2,  r_glare, vup, p2);
						VectorMA (bpos, -r_glare, vright, p3); VectorMA (p3,  r_glare, vup, p3);
						qglBegin (GL_QUADS);
						qglTexCoord2f (0.0f, 0.0f); qglVertex3fv (p0);
						qglTexCoord2f (1.0f, 0.0f); qglVertex3fv (p1);
						qglTexCoord2f (1.0f, 1.0f); qglVertex3fv (p2);
						qglTexCoord2f (0.0f, 1.0f); qglVertex3fv (p3);
						qglEnd ();
					}

					qglEnable (GL_CULL_FACE);
					qglDepthRange (gldepthmin, gldepthmax);
					qglMatrixMode (GL_PROJECTION);
					qglPopMatrix ();
					qglMatrixMode (GL_MODELVIEW);
				}
			}
		}
		else
		{
			/* 3rd-person player flashlight: dual-shell dust shaft matched to projected cookie outer edge (0.90) & hotspot (0.54) */
			vec3_t endpt, to_eye;
			float eye_dist, facing;
			float tan_full = tanf (fov * (float)(M_PI / 360.0));

			VectorCopy (L->origin, cone_org);
			max_len = (rng * 0.62f < 440.0f) ? (rng * 0.62f) : 440.0f;
			if (check_bsp && has_sh < 0.5f)
			{
				float frac;
				VectorMA (cone_org, max_len, fwd, endpt);
				frac = OVL_SolidFrac (r_worldmodel, cone_org, endpt);
				if (frac < 1.0f)
				{
					float hit = frac * max_len;
					if (hit < max_len)
						max_len = hit;
				}
			}

			params[0] = 0.0f;
			params[1] = has_sh;
			params[2] = 8.0f;
			params[3] = 32.0f;

			if (use_vbo)
			{
				FL_DrawConeShellVBO (cone_org, fwd, right, up, 1.0f, max_len,
					1.5f, tan_full * 0.90f, spill_rgb, 0.038f * vol_scale,
					params, &fl_u_mat[i * 16], &fl_u_atlas[i * 4]);
				FL_DrawConeShellVBO (cone_org, fwd, right, up, 0.8f, max_len * 0.88f,
					0.95f, tan_full * 0.54f, core_rgb, 0.044f * vol_scale,
					params, &fl_u_mat[i * 16], &fl_u_atlas[i * 4]);
			}
			else
			{
				GLP_Use (&fl_cone_prog);
				GLP_Set4fv (&fl_cone_prog, fl_cone_u_params, params);
				FL_EmitConeShell (cone_org, fwd, right, up, 1.0f, max_len,
					1.5f, tan_full * 0.90f, spill_rgb, 0.038f * vol_scale);
				FL_EmitConeShell (cone_org, fwd, right, up, 0.8f, max_len * 0.88f,
					0.95f, tan_full * 0.54f, core_rgb, 0.044f * vol_scale);
			}

			/* Directional front bulb flare when another player/NPC aims their flashlight toward us */
			VectorSubtract (r_newrefdef.vieworg, cone_org, to_eye);
			eye_dist = VectorNormalize (to_eye);
			facing = DotProduct (fwd, to_eye);
			if (facing > 0.06f && eye_dist > 10.0f)
			{
				vec3_t gpos;
				VectorMA (cone_org, 1.5f, fwd, gpos);
				if (!check_bsp || OVL_SolidFrac (r_worldmodel, r_newrefdef.vieworg, gpos) >= 0.99f)
				{
					float close_fac = 1.0f - FL_SmoothStep (18.0f, 180.0f, eye_dist);
					float glint_a = (0.36f + 0.55f * close_fac) * powf (facing, 1.35f) * FL_SmoothStep (10.0f, 28.0f, eye_dist) * vol_scale;
					float r_g = 3.8f + 2.4f * facing + 3.0f * facing * close_fac;
					vec3_t p0, p1, p2, p3;

					params[0] = 2.0f;
					params[1] = 0.0f;
					params[2] = 0.0f;
					params[3] = 1.0f;
					GLP_Use (&fl_cone_prog);
					GLP_Set3fv (&fl_cone_prog, fl_cone_u_eye, r_newrefdef.vieworg);
					GLP_Set1i (&fl_cone_prog, fl_cone_u_shadow, FL_SHADOW_UNIT);
					GLP_Set1f (&fl_cone_prog, fl_cone_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
					GLP_Set4fv (&fl_cone_prog, fl_cone_u_params, params);

					qglDisable (GL_CULL_FACE);
					qglColor4f (core_rgb[0], core_rgb[1], core_rgb[2], glint_a);
					VectorMA (gpos, -r_g, vright, p0); VectorMA (p0, -r_g, vup, p0);
					VectorMA (gpos,  r_g, vright, p1); VectorMA (p1, -r_g, vup, p1);
					VectorMA (gpos,  r_g, vright, p2); VectorMA (p2,  r_g, vup, p2);
					VectorMA (gpos, -r_g, vright, p3); VectorMA (p3,  r_g, vup, p3);
					qglBegin (GL_QUADS);
					qglTexCoord2f (0.0f, 0.0f); qglVertex3fv (p0);
					qglTexCoord2f (1.0f, 0.0f); qglVertex3fv (p1);
					qglTexCoord2f (1.0f, 1.0f); qglVertex3fv (p2);
					qglTexCoord2f (0.0f, 1.0f); qglVertex3fv (p3);
					qglEnd ();
					qglEnable (GL_CULL_FACE);
				}
			}
		}
	}

	if (fl_glActiveTexture && fl_shadow_tex)
		FL_SetShadowCompareMode (1, fl_opt);

	GLP_Use (NULL);
	qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
	qglEnable (GL_CULL_FACE);
	qglCullFace (GL_FRONT);
	qglBlendFunc (saved_src, saved_dst);
	qglDisable (GL_BLEND);
	qglDepthMask (GL_TRUE);
	qglEnable (GL_TEXTURE_2D);
}

/* Pre-compile projective flashlight & shadow shaders behind the map loading plaque
 * so the first flashlight toggle mid-match never triggers a cold driver shader-compile hitch. */
void FL_WarmShaders (void)
{
	unsigned prev_prog;

	if (!r_flashlight_projected || !r_flashlight_projected->value || !R_GLDynamicActive () || !glcaps.gpu_ok)
		return;
	if (!qglSelectTextureSGIS || glcaps.max_texture_image_units < 8)
		return;

	prev_prog = GLP_Current ();
	FL_LoadProcs ();
	if (fl_fbo_ok && !fl_depth_ready && !fl_depth_failed)
	{
		if (GLP_Build (&fl_depth_opaque_prog, "fl_depth_opaque", fl_depth_vs, fl_depth_opaque_fs, "", NULL, 0)
			&& GLP_Build (&fl_depth_alpha_prog, "fl_depth_alpha", fl_depth_vs, fl_depth_alpha_fs, "", NULL, 0))
		{
			fl_depth_alpha_u_tex = GLP_Uniform (&fl_depth_alpha_prog, "u_tex");
			fl_depth_ready = 1;
		}
		else
		{
			GLP_Free (&fl_depth_opaque_prog);
			GLP_Free (&fl_depth_alpha_prog);
			fl_depth_failed = 1;
		}
	}
	FL_EnsureSurfShader ();
	if (r_flashlight_volumetric && r_flashlight_volumetric->value)
	{
		FL_EnsureConeVBOShader ();
		FL_EnsureConeShader ();
	}
	RC_WarmShadowShader ();
	GLP_UseId (prev_prog);
}
