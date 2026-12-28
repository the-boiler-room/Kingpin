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
 * gl_rmgpu.c: GPU posing and lighting of MD2 / MDX models and morph-target glTF replacements.
 *
 * Buffers per model (static, built at load):
 *   stat  per render vertex: float s, t, shadow_z                         (12 bytes)
 *   pos   per frame, per render vertex: x, y, z, normal index            (Q8: 4 unsigned bytes; glTF: 4 floats = 16 bytes)
 *   ibo   rmodel_t.indexes (GL_TRIANGLES, unsigned short)
 *   nrm   per frame, per render vertex: the normal as 4 normalised shorts (8 bytes), built when a draw first needs normals
 *         (directional lighting, reflection, shell); a model never drawn that way never pays for it
 * The frame and the old frame are the same buffer bound twice at two offsets (GLA_POSITION / GLA_POSITION_OLD).
 *
 * One vertex shader source, variants by #define (no run-time branching on the entity, no dynamic loops; the only non-constant
 * indexing is of uniform arrays): lighting BASE (shadedots row), CONST (one colour), DIR (12 lights); SHELL; REFL (reflection
 * texcoords, per-entity or per-vertex line of sight); SHADOW_MD2 / SHADOW_MDX / SHADOW_MDX_DIR. Every variant computes the
 * posed position with the same expression and declares gl_Position invariant: the reflection pass and the skin pass of a
 * reflective model draw at equal depth (GL_LEQUAL) and must agree to the bit.
 * Fog (GL_EXP) and texenv MODULATE are done in the fragment shader (fixed-function fog and texturing do not apply to a
 * program); alpha test, blending and depth state stay fixed-function.
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_rmodel.h"
#include "gl_rmgpu.h"
#include "gl_flashlight.h"

typedef struct rm_gpu_s
{
	glbuf_t		stat, pos, nrm, ibo;
	glbuf_t		tan;				// tangents (4 normalised shorts: xyz, w) per render vertex, tan_frames sets; only for a pbr normal map
	int			tan_frames;			// 0: no tangent stream; 1: static (skeletal, or morph without tangent deltas); frames: per frame
	int			pos_stride;			// 4 (Q8) or 16 (float)
	GLenum		idx_type;
	int			idx_stride;
	int			bytes;				// allocated for the model, normal stream included
	int			frames, verts;
	int			skin;				// skeletal replacement: pos holds the bind-pose skin stream (28 bytes per vertex), no per-frame positions
} rm_gpu_t;

int				rmg_check_errors, rmg_errors_seen;
int				rmg_late_progs, rmg_late_bufs;		// built / created at a draw (not at a model's load) since the map load
static int		rmg_loading;
static glbuf_t	rmg_shellstream;			// (defined with the draw below)
#ifdef KP_OPTIONAL_RAGDOLL
static glbuf_t	rmg_rd_posstream, rmg_rd_nrmstream;
#endif
static void RMG_Late (const char *what, const char *name)
{
	if (rmg_loading)
		return;
	if (*what == 'p')
		rmg_late_progs++;
	else
		rmg_late_bufs++;
	R_Printf (PRINT_ALL, "model %s %s made at a draw (frame %d)\n", what, name, r_framecount);
}

void RMG_Loading (int on)
{
	rmg_loading = on;
}

void RMG_LateReset (void)
{
	rmg_late_progs = rmg_late_bufs = 0;
}
static int		rmg_total_bytes, rmg_total_nrm_bytes, rmg_models, rmg_total_tan_bytes;

//=============================================================================
// shaders

static const char rmg_vs_body[] =
"attribute vec4 a_position;\n"
"attribute vec4 a_position_old;\n"
"attribute vec4 a_normal;\n"
"attribute vec4 a_normal_old;\n"
"attribute vec2 a_texcoord0;\n"
"attribute float a_misc;\n"
"\n"
"uniform vec3 u_frontv;\n"
"uniform vec3 u_backv;\n"
"uniform vec3 u_move;\n"
"uniform vec3 u_shade;\n"
"#ifdef MATX\n"
"uniform vec3 u_shadeb;\n"
"#endif\n"
"uniform vec3 u_ldir;\n"
"uniform float u_alpha;\n"
"uniform vec4 u_dots[64];\n"
"uniform vec3 u_lvec[12];\n"
"uniform vec3 u_lcol[12];\n"
"uniform vec4 u_pfloor;\n"
"uniform vec3 u_pdl;\n"
"uniform vec4 u_popt;\n"
"uniform float u_frac;\n"
"uniform vec3 u_rot[3];\n"
"uniform vec3 u_trans;\n"
"uniform vec3 u_vieworg;\n"
"uniform vec3 u_los;\n"
"uniform vec3 u_shadevec;\n"
"uniform float u_lheight;\n"
"uniform float u_height;\n"
"\n"
"#ifdef PROPS\n"
"uniform vec4 u_props[2];\n"
"#ifdef DLIGHTS\n"
"uniform vec4 u_dlpos[8];\n"
"uniform vec4 u_dlcol[8];\n"
"#endif\n"
"#endif\n"
"\n"
"#ifdef BLEND3\n"
"attribute vec4 a_position_3;\n"
"attribute vec4 a_normal_3;\n"
"uniform vec3 u_thirdv;\n"
"uniform vec3 u_nw;\n"
"#endif\n"
"\n"
"#ifdef SKIN\n"
"attribute vec4 a_joints;\n"
"attribute vec4 a_weights;\n"
"uniform vec4 u_bones[3 * PAL];\n"
"vec4 sk0, sk1, sk2;\n"
"void skin_add (float j, float w)\n"
"{\n"
"	int b = int (j + 0.5) * 3;\n"
"	sk0 += u_bones[b] * w;\n"
"	sk1 += u_bones[b + 1] * w;\n"
"	sk2 += u_bones[b + 2] * w;\n"
"}\n"
"#endif\n"
"\n"
"varying vec4 v_color;\n"
"varying vec2 v_st;\n"
"#if !defined(SHADOW_MD2) && !defined(SHADOW_MDX) && !defined(SHADOW_MDX_DIR) && !defined(SHELL) && !defined(OUTLINE)\n"
"varying vec3 v_fl_wpos;\n"
"varying vec3 v_fl_wnrm;\n"
"#endif\n"
"#ifdef OUTLINE\n"
"varying vec3 v_onrm;\n"
"varying vec3 v_opos;\n"
"#endif\n"
"#ifdef MATX\n"
"varying vec4 v_color2;\n"
"#endif\n"
"#ifdef SPEC\n"
"varying vec3 v_nrm;\n"
"varying vec3 v_mpos;\n"
"#ifdef ENV\n"
"varying vec3 v_enrm;\n"
"varying vec3 v_epos;\n"
"#endif\n"
"#endif\n"
"\n"
"invariant gl_Position;\n"
"\n"
"vec3 postlight (vec3 c, float nz)\n"
"{\n"
"	if (u_pfloor.w > 0.0)\n"
"		c = max (c, u_pfloor.xyz * (u_pfloor.w * (1.0 + max (nz, 0.0)) + 0.1));\n"
"	c = min (c, vec3 (1.0)) + u_pdl;\n"
"	float m = max (c.r, max (c.g, c.b));\n"
"	if (u_popt.x > 0.0 && m > 1.0)\n"
"		c *= 1.0 / m;\n"
"	c = min (c, vec3 (1.0));\n"
"	if (u_popt.y > 0.0)\n"
"		c = max (c + u_popt.z, c * u_popt.w);\n"
"	return c;\n"
"}\n"
"\n"
"vec3 safenorm (vec3 v)\n"
"{\n"
"	float l = length (v);\n"
"	return l > 0.0 ? v / l : v;\n"
"}\n"
"\n"
"vec3 rotate (vec3 v)\n"
"{\n"
"	return vec3 (dot (u_rot[0], v), dot (u_rot[1], v), dot (u_rot[2], v));\n"
"}\n"
"\n"
"float shadedot (float idx)\n"
"{\n"
"	float q = floor (idx * 0.25);\n"
"	float r = idx - q * 4.0;\n"
"	vec4 sel = max (vec4 (1.0) - abs (vec4 (0.0, 1.0, 2.0, 3.0) - r), vec4 (0.0));\n"
"	return dot (u_dots[int (q)], sel);\n"
"}\n"
"\n"
"void main ()\n"
"{\n"
"#ifdef SKIN\n"
"	sk0 = sk1 = sk2 = vec4 (0.0);\n"
"	skin_add (a_joints.x, a_weights.x);\n"
"	skin_add (a_joints.y, a_weights.y);\n"
"	skin_add (a_joints.z, a_weights.z);\n"
"	skin_add (a_joints.w, a_weights.w);\n"
"	vec4 bp = vec4 (a_position.xyz, 1.0);\n"
"	vec3 pos = vec3 (dot (sk0, bp), dot (sk1, bp), dot (sk2, bp)) + u_move;\n"
"	vec3 snrm = safenorm (vec3 (dot (sk0.xyz, a_normal.xyz), dot (sk1.xyz, a_normal.xyz), dot (sk2.xyz, a_normal.xyz)));\n"
"#elif defined(BLEND3)\n"
"	vec3 pos = a_position.xyz * u_frontv + a_position_old.xyz * u_backv + a_position_3.xyz * u_thirdv + u_move;\n"
"#else\n"
"	vec3 pos = a_position.xyz * u_frontv + a_position_old.xyz * u_backv + u_move;\n"
"#endif\n"
"#ifdef SHELL\n"
"#ifdef PROPS\n"
"#ifdef SKIN\n"
"	pos += snrm * u_props[1].x;\n"
"#else\n"
"	pos += a_normal.xyz * u_props[1].x;\n"
"#endif\n"
"#else\n"
"#ifdef SKIN\n"
"	pos += snrm * 4.0;\n"
"#else\n"
"	pos += a_normal.xyz * 4.0;\n"
"#endif\n"
"#endif\n"
"#endif\n"
"	vec3 outpos = pos;\n"
"\n"
"#if defined(SHADOW_MD2) || defined(SHADOW_MDX) || defined(SHADOW_MDX_DIR)\n"
"	v_color = vec4 (0.0, 0.0, 0.0, u_alpha);\n"
"#endif\n"
"#if defined(SHADOW_MD2)\n"
"	outpos.xy -= u_shadevec.xy * (pos.z + u_lheight);\n"
"	outpos.z = u_height;\n"
"#elif defined(SHADOW_MDX)\n"
"	outpos.xy -= u_shadevec.xy * (pos.z + u_lheight);\n"
"	outpos.z = a_misc * 0.01 + u_height;\n"
"#elif defined(SHADOW_MDX_DIR)\n"
"	outpos = rotate (pos);\n"
"	outpos.xy += (outpos.z + u_lheight) * u_shadevec.xy;\n"
"	outpos.z = a_misc * 0.01 + u_height;\n"
"	outpos += u_trans;\n"
"#else\n"
"	v_st = a_texcoord0;\n"
"#if defined(LIGHT_DIR) || defined(LIGHT_SMOOTH) || defined(SPEC) || defined(DLIGHTS) || defined(MATX) || !defined(SHELL)\n"
"#ifdef SKIN\n"
"	vec3 nlerp = snrm;\n"
"#elif defined(BLEND3)\n"
"	vec3 nlerp = safenorm (a_normal.xyz * u_nw.x + a_normal_old.xyz * u_nw.y + a_normal_3.xyz * u_nw.z);\n"
"#else\n"
"	vec3 nlerp = safenorm (a_normal.xyz * (1.0 - u_frac) + a_normal_old.xyz * u_frac);\n"
"#endif\n"
"#endif\n"
"#if !defined(SHELL) && !defined(OUTLINE)\n"
"	v_fl_wpos = rotate (pos) + u_trans;\n"
"	v_fl_wnrm = safenorm (rotate (nlerp));\n"
"#endif\n"
"#ifdef OUTLINE\n"
"	v_onrm = gl_NormalMatrix * nlerp;\n"
"	v_opos = (gl_ModelViewMatrix * vec4 (pos, 1.0)).xyz;\n"
"#endif\n"
"#ifdef SPEC\n"
"	v_nrm = nlerp;\n"
"	v_mpos = pos;\n"
"#ifdef ENV\n"
"	v_enrm = gl_NormalMatrix * nlerp;\n"
"	v_epos = (gl_ModelViewMatrix * vec4 (pos, 1.0)).xyz;\n"
"#endif\n"
"#endif\n"
"#if defined(LIGHT_BASE)\n"
"	vec3 col = u_shade * shadedot (a_position.w);\n"
"#elif defined(LIGHT_CONST)\n"
"	vec3 col = u_shade;\n"
"#elif defined(LIGHT_SMOOTH)\n"
"	float t = dot (nlerp, u_ldir);\n"
"	vec3 col = u_shade * (t >= 0.0 ? 1.0 + t : 1.0 + 0.3 * t);\n"
"#else\n"
"#ifdef PROPS\n"
"	vec3 col = u_props[0].xyz;\n"
"#else\n"
"	vec3 col = vec3 (0.05);\n"
"#endif\n"
"	for (int j = 0; j < 12; j++)\n"
"	{\n"
"		float d = dot (u_lvec[j], nlerp);\n"
"		col += (d >= 0.0 ? min (d, 1.0) : 0.0) * u_lcol[j];\n"
"	}\n"
"	col = postlight (col, nlerp.z);\n"
"#endif\n"
"#ifdef MATX\n"
"	// glTF doubleSided: the back face is lit with the normal reversed (glTF 2.0 3.9.5); the fragment shader picks the colour by facing\n"
"#if defined(LIGHT_DIR)\n"
"#ifdef PROPS\n"
"	vec3 colb = u_props[0].xyz;\n"
"#else\n"
"	vec3 colb = vec3 (0.05);\n"
"#endif\n"
"	for (int j = 0; j < 12; j++)\n"
"	{\n"
"		float d = -dot (u_lvec[j], nlerp);\n"
"		colb += (d >= 0.0 ? min (d, 1.0) : 0.0) * u_lcol[j];\n"
"	}\n"
"	colb = postlight (colb, -nlerp.z);\n"
"#elif defined(LIGHT_CONST)\n"
"	vec3 colb = u_shadeb;\n"
"#else\n"
"	float tb = -dot (nlerp, u_ldir);\n"
"	vec3 colb = u_shade * (tb >= 0.0 ? 1.0 + tb : 1.0 + 0.3 * tb);\n"
"#endif\n"
"#endif\n"
"#if defined(PROPS) && defined(DLIGHTS)\n"
"	// dlight response = vertex: the model's own formula, (intensity - distance) / divisor, from every vertex; world: the world's\n"
"	// formula (the distance to the light in the vertex's tangent plane against the intensity left after the distance to that plane, squared)\n"
"	for (int j = 0; j < 8; j++)\n"
"	{\n"
"		vec3 dd = u_dlpos[j].xyz - pos;\n"
"		float a = 0.0;\n"
"		if (u_dlcol[j].w > 1.5)\n"
"		{\n"
"			float fdist = dot (dd, nlerp);\n"
"			float frad = u_dlpos[j].w - abs (fdist);\n"
"			float fd = length (dd - nlerp * fdist);\n"
"			if (frad > 0.0 && fd < frad)\n"
"			{\n"
"				a = (frad - fd) / frad;\n"
"				a *= a;\n"
"			}\n"
"		}\n"
"		else\n"
"			a = max ((u_dlpos[j].w - length (dd)) / u_props[1].z, 0.0);\n"
"		col += a * u_dlcol[j].rgb;\n"
"#ifdef MATX\n"
"		colb += a * u_dlcol[j].rgb;\n"
"#endif\n"
"	}\n"
"#endif\n"
"#ifdef LIGHT_CONST\n"
"	v_color = vec4 (clamp (col, 0.0, 2.0), clamp (u_alpha, 0.0, 1.0));\n"
"#else\n"
"	v_color = clamp (vec4 (col, u_alpha), 0.0, 1.0);\n"
"#endif\n"
"#ifdef MATX\n"
"	v_color2 = clamp (vec4 (colb, u_alpha), 0.0, 1.0);\n"
"#endif\n"
"#if defined(PROPS) && defined(REFL)\n"
"	v_color.rgb *= u_props[1].y;\n"
"#endif\n"
"#ifdef REFL\n"
"	vec3 los = u_los;\n"
"#ifdef REFL_VLOS\n"
"	los = safenorm (rotate (pos) + u_trans - u_vieworg);\n"
"#endif\n"
"#ifdef SKIN\n"
"	vec3 rn = rotate (snrm);\n"
"#elif defined(BLEND3)\n"
"	vec3 rn = rotate (a_normal.xyz) * u_nw.x + rotate (a_normal_old.xyz) * u_nw.y + rotate (a_normal_3.xyz) * u_nw.z;\n"
"#else\n"
"	vec3 rn = rotate (a_normal.xyz) * (1.0 - u_frac) + rotate (a_normal_old.xyz) * u_frac;\n"
"#endif\n"
"	vec3 rr = safenorm (los - rn * (dot (los, rn) * 2.0));\n"
"	v_st = vec2 (rr.y * 0.5 + 0.5, 0.5 - rr.z * 0.5);\n"
"#endif\n"
"#endif\n"
"	gl_Position = gl_ModelViewProjectionMatrix * vec4 (outpos, 1.0);\n"
"	fog_vertex (gl_ModelViewMatrix * vec4 (outpos, 1.0));\n"
"}\n";

static const char rmg_fs_body[] =
"uniform sampler2D u_tex;\n"
"uniform float u_usetex;\n"
"uniform float u_alpha;\n"
"varying vec4 v_color;\n"
"varying vec2 v_st;\n"
"#if !defined(SHADOW_MD2) && !defined(SHADOW_MDX) && !defined(SHADOW_MDX_DIR) && !defined(SHELL) && !defined(OUTLINE)\n"
"varying vec3 v_fl_wpos;\n"
"varying vec3 v_fl_wnrm;\n"
"#endif\n"
"#ifdef OUTLINE\n"
"varying vec3 v_onrm;\n"
"varying vec3 v_opos;\n"
"#endif\n"
"#ifdef MATX\n"
"varying vec4 v_color2;\n"
"uniform vec3 u_bxf[2];\n"
"uniform vec3 u_mxf[2];\n"
"uniform vec3 u_exf[2];\n"
"uniform vec3 u_emis;\n"
"uniform float u_emuse;\n"
"uniform float u_ffront;\n"
"uniform sampler2D u_emtex;\n"
"vec2 xf (vec3 r[2], vec2 st)\n"
"{\n"
"	vec3 h = vec3 (st, 1.0);\n"
"	return vec2 (dot (r[0], h), dot (r[1], h));\n"
"}\n"
"#endif\n"
"#ifdef SPEC\n"
"uniform vec3 u_sdir;\n"
"uniform vec3 u_scol;\n"
"uniform vec3 u_eye;\n"
"uniform vec4 u_mat;\n"
"#ifdef MR\n"
"uniform sampler2D u_mr;\n"
"uniform float u_rf;\n"
"#endif\n"
"varying vec3 v_nrm;\n"
"varying vec3 v_mpos;\n"
"#ifdef ENV\n"
"uniform sampler2D u_env;\n"
"#ifdef PROPS\n"
"uniform float u_penv;\n"
"#endif\n"
"varying vec3 v_enrm;\n"
"varying vec3 v_epos;\n"
"#endif\n"
"#endif\n"
"\n"
"void main ()\n"
"{\n"
"#if defined(SHADOW_MD2) || defined(SHADOW_MDX) || defined(SHADOW_MDX_DIR)\n"
"	gl_FragColor = fog_apply (vec4 (0.0, 0.0, 0.0, u_alpha));\n"
"#elif defined(OUTLINE)\n"
"	if (u_alpha > 1.5)\n"
"	{\n"
"		gl_FragColor = vec4 (v_color.rgb, 1.0);\n"
"	}\n"
"	else\n"
"	{\n"
"		float onl = length (v_onrm);\n"
"		float ovl = length (v_opos);\n"
"		vec3 on = (onl > 1e-4) ? (v_onrm / onl) : vec3 (0.0, 0.0, 1.0);\n"
"		vec3 ov = (ovl > 1e-4) ? (-v_opos / ovl) : vec3 (0.0, 0.0, 1.0);\n"
"		float rim = clamp (1.0 - abs (dot (on, ov)), 0.0, 1.0);\n"
"		float edge = smoothstep (0.24, 0.72, rim);\n"
"		float a = clamp (edge * 0.92, 0.0, 0.94) * v_color.a;\n"
"		vec3 col = mix (v_color.rgb * 0.90, min (v_color.rgb * 1.25 + vec3 (0.14), vec3 (1.0)), edge);\n"
"		gl_FragColor = vec4 (col, a);\n"
"	}\n"
"#elif defined(SHELL)\n"
"	gl_FragColor = fog_apply (v_color);\n"
"#else\n"
"#ifdef MATX\n"
"	// glTF materials: the model's front face is GL's front face when u_ffront is 1 (the engine culls GL_FRONT for models, so normally 0);\n"
"	// 2: a single-sided run, whatever is drawn is a front face\n"
"	bool mfront = u_ffront > 1.5 || gl_FrontFacing == (u_ffront > 0.5);\n"
"	vec4 c = mfront ? v_color : v_color2;\n"
"	vec2 stb = xf (u_bxf, v_st);\n"
"#else\n"
"	vec4 c = v_color;\n"
"	vec2 stb = v_st;\n"
"#endif\n"
"	vec4 tx = vec4 (1.0);\n"
"	if (u_usetex > 0.5)\n"
"		tx = texture2D (u_tex, stb);\n"
"	c *= tx;\n"
"#ifdef SPEC\n"
"#ifdef MATX\n"
"	vec3 sn = normalize (v_nrm) * (mfront ? 1.0 : -1.0);\n"
"#else\n"
"	vec3 sn = normalize (v_nrm);\n"
"#endif\n"
"	vec3 sv = normalize (u_eye - v_mpos);\n"
"	vec3 sh = normalize (u_sdir + sv);\n"
"#ifdef MR\n"
"#ifdef MATX\n"
"	vec4 mrt = texture2D (u_mr, xf (u_mxf, v_st));\n"
"#else\n"
"	vec4 mrt = texture2D (u_mr, v_st);\n"
"#endif\n"
"	float rgh = max (mrt.g * u_rf, 0.05);\n"
"	float mtl = mrt.b * u_mat.x;\n"
"	float shn = clamp (2.0 / (rgh * rgh * rgh * rgh) - 2.0, 2.0, 1024.0);\n"
"#else\n"
"	float mtl = u_mat.x;\n"
"	float shn = u_mat.y;\n"
"#endif\n"
"	float sp = pow (max (dot (sn, sh), 0.0), shn) * step (0.0, dot (sn, u_sdir));\n"
"	vec3 f0 = mix (vec3 (0.04), tx.rgb, mtl);\n"
"	vec3 fr = f0 + (vec3 (1.0) - f0) * pow (1.0 - max (dot (sv, sh), 0.0), 5.0);\n"
"	c.rgb += fr * u_scol * (sp * u_mat.z);\n"
"#ifdef ENV\n"
"	vec3 er = reflect (normalize (v_epos), normalize (v_enrm));\n"
"	float em = 2.0 * sqrt (er.x * er.x + er.y * er.y + (er.z + 1.0) * (er.z + 1.0));\n"
"	vec3 env = texture2D (u_env, er.xy / em + 0.5).rgb;\n"
"#ifdef MR\n"
"#ifdef PROPS\n"
"	c.rgb = mix (c.rgb, f0 * env * u_penv, u_mat.w * mtl * fr.g);\n"
"#else\n"
"	c.rgb = mix (c.rgb, f0 * env * 1.4, u_mat.w * mtl * fr.g);\n"
"#endif\n"
"#else\n"
"#ifdef PROPS\n"
"	c.rgb = mix (c.rgb, f0 * env * u_penv, u_mat.w * fr.g);\n"
"#else\n"
"	c.rgb = mix (c.rgb, f0 * env * 1.4, u_mat.w * fr.g);\n"
"#endif\n"
"#endif\n"
"#endif\n"
"#endif\n"
"#ifdef MATX\n"
"	// emission (glTF 2.0 3.9.3, KHR_materials_emissive_strength): added after the lighting, before the fog\n"
"	vec3 emc = u_emis;\n"
"	if (u_emuse > 0.5)\n"
"		emc *= texture2D (u_emtex, xf (u_exf, v_st)).rgb;\n"
"	c.rgb += emc;\n"
"#endif\n"
"	if (u_fl_count > 0.5)\n"
"	{\n"
"		vec3 flg = cross (dFdx (v_fl_wpos), dFdy (v_fl_wpos));\n"
"		float flgl = length (flg);\n"
"		float flnl = length (v_fl_wnrm);\n"
"		vec3 flv = flnl > 1e-4 ? v_fl_wnrm / flnl : vec3 (0.0, 0.0, 1.0);\n"
"#ifdef MATX\n"
"		if (!mfront)\n"
"			flv = -flv;\n"
"#endif\n"
"		vec3 fln = flv;\n"
"		if (flgl > 1e-6)\n"
"		{\n"
"			vec3 gn = flg / flgl;\n"
"			if (dot (gn, u_fl_eye - v_fl_wpos) < 0.0)\n"
"				gn = -gn;\n"
"			if (flnl > 1e-4)\n"
"			{\n"
"				float agree = dot (flv, gn);\n"
"				if (agree <= 0.0)\n"
"					fln = gn;\n"
"				else if (agree < 0.35)\n"
"					fln = normalize (mix (gn, flv, agree / 0.35));\n"
"			}\n"
"			else\n"
"				fln = gn;\n"
"		}\n"
"		float fl_ts = (v_color.a < 0.99 || tx.a < 0.99) ? 1.0 : 0.0;\n"
"		c.rgb += tx.rgb * fl_eval (v_fl_wpos, fln, fl_ts);\n"
"	}\n"
"	gl_FragColor = fog_apply (c);\n"
"#endif\n"
"}\n";

typedef struct
{
	glprog_t	prog;
	int			built, failed;
	int			thirdv, nw;
	int			pfloor, pdl, popt;
	int			frontv, backv, move, shade, alpha, dots, lvec, lcol, frac, rot, trans, vieworg, los, shadevec, lheight, height;
	int			fogon, tex, usetex;
	int			ldir, sdir, scol, eye, mat, env, mrtex, rf, bones;
	int			props, penv, dlpos, dlcol;
	int			bxf, mxf, exf, emis, emuse, emtex, ffront, shadeb;
	fl_uniforms_t	fl;
	const float	*dots_loaded;		// the shadedots row last uploaded (rows are static arrays)
} rmg_prog_t;

#define RMG_NUM_VARIANTS	32768
static rmg_prog_t	*rmg_progs[RMG_NUM_VARIANTS];
static char			*rmg_vs, *rmg_fs;

// variant key: bits 0-1 light, 2 shell, 3 refl, 4 refl_vlos, 5-6 shadow, 7 spec, 8 env, 9 metallicRoughness texture, 10 skin, 11 blend3 (third frame stream),
// 12 props (property values that differ from the compiled-in literals, as uniforms), 13 per-vertex dynamic lights (with props),
// 14 glTF material extras (double-sided lighting, emission, texture transforms; lit pass-0 draws only)
static int RMG_Key (const rmg_draw_t *d)
{
	if (d->shell == 2)
		return RMG_LIGHT_CONST | 12 | (d->skin ? 1024 : 0) | ((d->blend3 && !d->skin) ? 2048 : 0);
	return (d->light & 3) | (d->shell ? 4 : 0) | (d->refl ? 8 : 0) | (d->refl_vlos ? 16 : 0) | ((d->shadow & 3) << 5) | ((d->spec && !d->shadow) ? 128 : 0) | ((d->spec == 2 && !d->shadow) ? 256 : 0) | ((d->spec && d->mr && !d->shadow) ? 512 : 0) | (d->skin ? 1024 : 0) | ((d->blend3 && !d->skin) ? 2048 : 0)
		| ((d->props && !d->shadow) ? 4096 : 0) | ((d->props && d->dlights && !d->shadow && !d->shell) ? 8192 : 0) | ((d->matx && !d->shadow && !d->shell && !d->refl) ? 16384 : 0);
}

static rmg_prog_t *RMG_Program (int key)
{
	rmg_prog_t	*p = rmg_progs[key];
	char		defs[512], name[48];
	unsigned	prev_prog = GLP_Current ();
	static const char *lightname[] = { "LIGHT_BASE", "LIGHT_CONST", "LIGHT_DIR", "LIGHT_SMOOTH" };
	static const char *shadowname[] = { NULL, "SHADOW_MD2", "SHADOW_MDX", "SHADOW_MDX_DIR" };

	if (!p)
		p = rmg_progs[key] = (rmg_prog_t *)R_Calloc (1, sizeof (*p), "RMG_Program");
	if (p->built)
		return p;
	if (p->failed)
		return NULL;
	if (!rmg_vs)
	{
		const char *flsnip = FL_SnipFS ();
		size_t	nv = strlen (glp_snip_fog_vs) + strlen (rmg_vs_body) + 1;
		size_t	nf = strlen (glp_snip_fog_fs) + strlen (flsnip) + strlen (rmg_fs_body) + 1;

		rmg_vs = (char *)R_Malloc (nv, "RMG_Program");
		rmg_fs = (char *)R_Malloc (nf, "RMG_Program");
		sprintf (rmg_vs, "%s%s", glp_snip_fog_vs, rmg_vs_body);
		sprintf (rmg_fs, "%s%s%s", glp_snip_fog_fs, flsnip, rmg_fs_body);
	}
	defs[0] = 0;
	if (((key >> 5) & 3))
		sprintf (defs + strlen (defs), "#define %s\n", shadowname[(key >> 5) & 3]);
	else
		sprintf (defs + strlen (defs), "#define %s\n", lightname[key & 3]);
	if ((key & 12) == 12)
		strcat (defs, "#define OUTLINE\n");
	else
	{
		if (key & 4)
			strcat (defs, "#define SHELL\n");
		if (key & 8)
			strcat (defs, "#define REFL\n");
	}
	if (key & 16)
		strcat (defs, "#define REFL_VLOS\n");
	if (key & 128)
		strcat (defs, "#define SPEC\n");
	if (key & 256)
		strcat (defs, "#define ENV\n");
	if (key & 512)
		strcat (defs, "#define MR\n");
	if (key & 1024)
		sprintf (defs + strlen (defs), "#define SKIN\n#define PAL %d\n", RM_PaletteSize ());
	if (key & 2048)
		strcat (defs, "#define BLEND3\n");
	if (key & 4096)
		strcat (defs, "#define PROPS\n");
	if (key & 8192)
		strcat (defs, "#define DLIGHTS\n");
	if (key & 16384)
		strcat (defs, "#define MATX\n");
	sprintf (name, "rm_%02x", key);
	RMG_Late ("program", name);
	if (!GLP_Build (&p->prog, name, rmg_vs, rmg_fs, defs, glp_attrib_names, GLA_COUNT))
	{
		p->failed = 1;
		ri.Sys_Error (ERR_FATAL, "model shader variant %s failed to build (see the log above)", name);
		return NULL;
	}
	p->frontv = GLP_Uniform (&p->prog, "u_frontv");
	p->backv = GLP_Uniform (&p->prog, "u_backv");
	p->thirdv = GLP_Uniform (&p->prog, "u_thirdv");
	p->nw = GLP_Uniform (&p->prog, "u_nw");
	p->move = GLP_Uniform (&p->prog, "u_move");
	p->shade = GLP_Uniform (&p->prog, "u_shade");
	p->alpha = GLP_Uniform (&p->prog, "u_alpha");
	p->dots = GLP_Uniform (&p->prog, "u_dots");
	p->lvec = GLP_Uniform (&p->prog, "u_lvec");
	p->lcol = GLP_Uniform (&p->prog, "u_lcol");
	p->pfloor = GLP_Uniform (&p->prog, "u_pfloor");
	p->pdl = GLP_Uniform (&p->prog, "u_pdl");
	p->popt = GLP_Uniform (&p->prog, "u_popt");
	p->frac = GLP_Uniform (&p->prog, "u_frac");
	p->rot = GLP_Uniform (&p->prog, "u_rot");
	p->trans = GLP_Uniform (&p->prog, "u_trans");
	p->vieworg = GLP_Uniform (&p->prog, "u_vieworg");
	p->los = GLP_Uniform (&p->prog, "u_los");
	p->shadevec = GLP_Uniform (&p->prog, "u_shadevec");
	p->lheight = GLP_Uniform (&p->prog, "u_lheight");
	p->height = GLP_Uniform (&p->prog, "u_height");
	p->fogon = GLP_Uniform (&p->prog, "u_fogon");
	p->tex = GLP_Uniform (&p->prog, "u_tex");
	p->usetex = GLP_Uniform (&p->prog, "u_usetex");
	p->ldir = GLP_Uniform (&p->prog, "u_ldir");
	p->sdir = GLP_Uniform (&p->prog, "u_sdir");
	p->scol = GLP_Uniform (&p->prog, "u_scol");
	p->eye = GLP_Uniform (&p->prog, "u_eye");
	p->mat = GLP_Uniform (&p->prog, "u_mat");
	p->env = GLP_Uniform (&p->prog, "u_env");
	GLP_Set1i (&p->prog, p->tex, 0);
	p->mrtex = GLP_Uniform (&p->prog, "u_mr");
	p->rf = GLP_Uniform (&p->prog, "u_rf");
	p->bones = GLP_Uniform (&p->prog, "u_bones");
	p->props = GLP_Uniform (&p->prog, "u_props");
	p->penv = GLP_Uniform (&p->prog, "u_penv");
	p->dlpos = GLP_Uniform (&p->prog, "u_dlpos");
	p->dlcol = GLP_Uniform (&p->prog, "u_dlcol");
	p->bxf = GLP_Uniform (&p->prog, "u_bxf");
	p->mxf = GLP_Uniform (&p->prog, "u_mxf");
	p->exf = GLP_Uniform (&p->prog, "u_exf");
	p->emis = GLP_Uniform (&p->prog, "u_emis");
	p->emuse = GLP_Uniform (&p->prog, "u_emuse");
	p->emtex = GLP_Uniform (&p->prog, "u_emtex");
	p->ffront = GLP_Uniform (&p->prog, "u_ffront");
	p->shadeb = GLP_Uniform (&p->prog, "u_shadeb");
	GLP_Set1i (&p->prog, p->env, 1);
	GLP_Set1i (&p->prog, p->mrtex, 2);
	GLP_Set1i (&p->prog, p->emtex, 3);
	FL_QueryUniforms (&p->prog, &p->fl);
	GLP_UseId (prev_prog);		// the sampler setup bound it; a build at load must not leave it bound for the loading screen
	p->dots_loaded = NULL;
	p->built = 1;
	return p;
}

//=============================================================================
// per-model buffers

typedef struct { float s, t, z; } rmg_svert_t;

static void RMG_Normal16 (const float *n, short *out)
{
	out[0] = (short)(n[0] * 32767.0f + (n[0] < 0 ? -0.5f : 0.5f));
	out[1] = (short)(n[1] * 32767.0f + (n[1] < 0 ? -0.5f : 0.5f));
	out[2] = (short)(n[2] * 32767.0f + (n[2] < 0 ? -0.5f : 0.5f));
	out[3] = 0;
}

int RMG_HasTangents (const rmodel_t *rm)
{
	return rm->gpu && rm->gpu->tan.id;
}

int RMG_Bytes (const rmodel_t *rm)
{
	return rm->gpu ? rm->gpu->bytes : 0;
}

static void RMG_EnsureNormals (rmodel_t *rm);

static short	rmg_anorms16[NUMVERTEXNORMALS][4];
static int		rmg_anorms16_ready;

static void RMG_EnsureAnorms16 (void)
{
	int i;

	if (rmg_anorms16_ready)
		return;
	for (i = 0; i < NUMVERTEXNORMALS; i++)
		RMG_Normal16 (r_avertexnormals[i], rmg_anorms16[i]);
	rmg_anorms16_ready = 1;
}

// The variants an ordinary scene draws (the four lights, shells, common reflection VLOS and the three shadow styles, each with and without the third frame stream) are built at
// the first model registration, not at the first draw (it was a 0.6-1 ms hitch per variant in the middle of a frame). Others (reflection,
// specular, props, skin) still build on first use: their keys depend on the entity and its properties.
static void RMG_WarmPrograms (void)
{
	static int	done;
	static const int	keys[] = {
		0, 1, 2, 3, 4, 5, 6, 7,
		0x08, 0x09, 0x0a, 0x0b, 0x0d,
		0x10, 0x11, 0x12, 0x13,
		0x18, 0x19, 0x1a, 0x1b,
		0x20, 0x40, 0x60
	};
	int			i;

	if (done)
		return;
	done = 1;
	for (i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++)
	{
		RMG_Program (keys[i]);
		RMG_Program (keys[i] | 2048);
	}
}

void RMG_Upload (rmodel_t *rm)
{
	rm_gpu_t	*g;
	int			nv = rm->num_verts, nf = rm->num_frames, np = rm->num_poseverts, f, v;
	size_t		stride = rm->fpos ? 16 : 4, bytes;
	byte		*buf;
	rmg_svert_t	*sv;

	if (rm->gpu || !glcaps.gpu_ok || nv <= 0 || rm->num_indexes <= 0)
		return;
	bytes = rm->skel ? (size_t)nv * 28 : (size_t)nf * nv * stride;
	if (bytes > (rm_ext_limits ? ((size_t)512 << 20) : ((size_t)256 << 20)))
	{
		R_Printf (PRINT_ALL, "RMG_Upload: model too large for the GPU path (%u MB), not drawn\n", (unsigned)(bytes >> 20));
		return;
	}
	g = (rm_gpu_t *)R_Calloc (1, sizeof (*g), "RMG_Upload");
	g->pos_stride = rm->skel ? 28 : (int)stride;
	g->skin = rm->skel != NULL;
	g->frames = nf;
	g->verts = nv;

	sv = (rmg_svert_t *)R_Malloc ((size_t)nv * sizeof (*sv), "RMG_Upload");
	for (v = 0; v < nv; v++)
	{
		sv[v].s = rm->verts[v].st[0];
		sv[v].t = rm->verts[v].st[1];
		sv[v].z = (float)rm->verts[v].shadow_z;
	}
	GLB_CreateStatic (&g->stat, GLC_ARRAY_BUFFER, sv, nv * (int)sizeof (*sv));
	free (sv);

	buf = (byte *)R_Malloc (bytes, "RMG_Upload");
	if (rm->skel)
	{
		// the bind pose, normal, palette-local joints and weights of every vertex; the pose is in the joint matrices of each draw
		for (v = 0; v < nv; v++)
		{
			const rm_skinvert_t	*sv2 = &rm->skel->verts[rm->verts[v].posevert];
			byte				*o = buf + (size_t)v * 28;

			memcpy (o, sv2->pos, 12);
			RMG_Normal16 (sv2->nrm, (short *)(o + 12));
			memcpy (o + 20, sv2->lj, 4);
			memcpy (o + 24, sv2->w, 4);
		}
	}
	else if (!rm->fpos)
	{
		for (f = 0; f < nf; f++)
		{
			const dtrivertx_t	*fr = rm->vframes + (size_t)f * np;
			byte				*o = buf + (size_t)f * nv * 4;

			for (v = 0; v < nv; v++, o += 4)
			{
				const dtrivertx_t *t = &fr[rm->verts[v].posevert];

				o[0] = t->v[0]; o[1] = t->v[1]; o[2] = t->v[2]; o[3] = t->lightnormalindex;
			}
		}
	}
	else
	{
		for (f = 0; f < nf; f++)
		{
			const dtrivertx_t	*fr = rm->vframes + (size_t)f * np;
			const float			*fp = rm->fpos + (size_t)f * np * 3;
			float				*o = (float *)(buf + (size_t)f * nv * 16);

			for (v = 0; v < nv; v++, o += 4)
			{
				int pv = rm->verts[v].posevert;

				o[0] = fp[pv * 3]; o[1] = fp[pv * 3 + 1]; o[2] = fp[pv * 3 + 2];
				o[3] = (float)fr[pv].lightnormalindex;
			}
		}
	}
	GLB_CreateStatic (&g->pos, GLC_ARRAY_BUFFER, buf, (int)bytes);
	free (buf);
	if (nv <= 65535)
	{
		unsigned short	*sidx = (unsigned short *)malloc ((size_t)rm->num_indexes * sizeof(unsigned short));
		int				ii;

		for (ii = 0; ii < rm->num_indexes; ii++)
			sidx[ii] = (unsigned short)rm->indexes[ii];
		GLB_CreateStatic (&g->ibo, GLC_ELEMENT_ARRAY_BUFFER, sidx, rm->num_indexes * (int)sizeof(unsigned short));
		free (sidx);
		g->idx_type = GL_UNSIGNED_SHORT;
		g->idx_stride = 2;
	}
	else
	{
		GLB_CreateStatic (&g->ibo, GLC_ELEMENT_ARRAY_BUFFER, rm->indexes, rm->num_indexes * (int)sizeof(unsigned int));
		g->idx_type = GL_UNSIGNED_INT;
		g->idx_stride = 4;
	}
	g->bytes = g->stat.size + g->pos.size + g->ibo.size;
	rm->gpu = g;
	rmg_loading = 1;
	if (!rmg_shellstream.id)
		GLB_CreateStream (&rmg_shellstream, GLC_ARRAY_BUFFER, 1 << 20);		// the shell stream at the first model's load, not at the first shell
	rmg_total_bytes += g->bytes;
	rmg_models++;
	RMG_WarmPrograms ();
	if (!g->skin)
		RMG_EnsureNormals (rm);		// the normal stream at load, not at the model's first lit draw (a 7-8 ms hitch for a large model)
	if (rm->ftan && RM_PbrNeedsTangents (rm))
	{
		// the tangent stream of a model with a pbr normal map (no stream, no memory, no attribute for any other model)
		int		tf = rm->tan_frames > 0 ? rm->tan_frames : 1;
		size_t	tb = (size_t)tf * nv * 8;
		short	*tbuf = (short *)malloc (tb);

		if (tbuf)
		{
			for (f = 0; f < tf; f++)
				for (v = 0; v < nv; v++)
				{
					const float	*t = rm->ftan + ((size_t)f * np + rm->verts[v].posevert) * 4;
					short		*o = tbuf + ((size_t)f * nv + v) * 4;

					RMG_Normal16 (t, o);
					o[3] = t[3] < 0 ? -32767 : 32767;
				}
			GLB_CreateStatic (&g->tan, GLC_ARRAY_BUFFER, tbuf, (int)tb);
			free (tbuf);
			g->tan_frames = tf;
			g->bytes += g->tan.size;
			rmg_total_bytes += g->tan.size;
			rmg_total_tan_bytes += g->tan.size;
		}
	}
	rmg_loading = 0;
	R_Printf (PRINT_DEVELOPER, "model buffers: %d vertices x %d frames, %.2f MB (%d bytes, tangent stream %d bytes)%s\n", nv, nf, g->bytes / 1048576.0,
		g->bytes, g->tan.size, rm->skel ?" (skinned: bind pose, joints, weights)" : (rm->fpos ? " (float positions)" : ""));
}

static void RMG_EnsureNormals_ (rmodel_t *rm);
static void RMG_EnsureNormals (rmodel_t *rm)
{
	PROF_BEGIN (PROF_AL_NORMALS);
	RMG_EnsureNormals_ (rm);
	PROF_END (PROF_AL_NORMALS);
}

static void RMG_EnsureNormals_ (rmodel_t *rm)
{
	rm_gpu_t	*g = rm->gpu;
	int			nv = g->verts, nf = g->frames, np = rm->num_poseverts, f, v;
	int			use_fnorm = (rm->fnorm && rm->props.normals != RMP_NORMALS_TABLE);
	short		*buf;
	size_t		bytes = (size_t)nf * nv * 8;

	if (g->nrm.id)
		return;
	RMG_Late ("buffer", "normal stream");
	if (!use_fnorm)
		RMG_EnsureAnorms16 ();
	buf = (short *)R_Malloc (bytes, "RMG_EnsureNormals_");
	if (use_fnorm)
	{
		for (f = 0; f < nf; f++)
		{
			const float	*fn = rm->fnorm + (size_t)f * np * 3;
			short		*o = buf + (size_t)f * nv * 4;

			for (v = 0; v < nv; v++, o += 4)
				RMG_Normal16 (fn + (size_t)rm->verts[v].posevert * 3, o);
		}
	}
	else
	{
		for (f = 0; f < nf; f++)
		{
			const dtrivertx_t	*fr = rm->vframes + (size_t)f * np;
			short				*o = buf + (size_t)f * nv * 4;

			for (v = 0; v < nv; v++, o += 4)
			{
				int idx = fr[rm->verts[v].posevert].lightnormalindex;

				if ((unsigned)idx < NUMVERTEXNORMALS)
					memcpy (o, rmg_anorms16[idx], 8);
				else
					o[0] = o[1] = o[2] = o[3] = 0;
			}
		}
	}
	GLB_CreateStatic (&g->nrm, GLC_ARRAY_BUFFER, buf, (int)bytes);
	free (buf);
	g->bytes += g->nrm.size;
	rmg_total_bytes += g->nrm.size;
	rmg_total_nrm_bytes += g->nrm.size;
}

void RMG_Free (rmodel_t *rm)
{
	rm_gpu_t	*g = rm->gpu;

	if (!g)
		return;
	rmg_total_bytes -= g->bytes;
	if (g->nrm.id)
		rmg_total_nrm_bytes -= g->nrm.size;
	if (g->tan.id)
		rmg_total_tan_bytes -= g->tan.size;
	rmg_models--;
	GLB_Free (&g->stat);
	GLB_Free (&g->pos);
	GLB_Free (&g->nrm);
	GLB_Free (&g->tan);
	GLB_Free (&g->ibo);
	free (g);
	rm->gpu = NULL;
}

void RMG_PrintTotals (void)
{
	char	tan[64] = "";

	r_logstats.map.model_buffers = rmg_models;		// gl_logstats.c
	r_logstats.map.model_bytes = rmg_total_bytes;
	if (rmg_total_tan_bytes)
		Com_sprintf (tan, sizeof(tan), ", tangent streams %.2f MB", rmg_total_tan_bytes / 1048576.0);		// only when a model has one
	R_Printf (PRINT_DEVELOPER, "model buffers: %d models, %.2f MB (normal streams %.2f MB%s), vertex uniform limit %d components, %d joints per draw (skeletal models); made at a draw since the map load: %d programs, %d buffers\n",
		rmg_models, rmg_total_bytes / 1048576.0, rmg_total_nrm_bytes / 1048576.0, tan, glcaps.max_vertex_uniform_components, RM_PaletteSize (), rmg_late_progs, rmg_late_bufs);
}

//=============================================================================
// the draw

static const glvattr_t rmg_a_stat[] = { { GLA_TEXCOORD0, 2, GL_FLOAT, 0, 0 }, { GLA_MISC, 1, GL_FLOAT, 0, 8 } };
static const glvformat_t rmg_f_stat = { rmg_a_stat, 2, 12 };
static const glvattr_t rmg_a_pos_q8[] = { { GLA_POSITION, 4, GL_UNSIGNED_BYTE, 0, 0 } };
static const glvattr_t rmg_a_old_q8[] = { { GLA_POSITION_OLD, 4, GL_UNSIGNED_BYTE, 0, 0 } };
static const glvformat_t rmg_f_pos_q8 = { rmg_a_pos_q8, 1, 4 }, rmg_f_old_q8 = { rmg_a_old_q8, 1, 4 };
static const glvattr_t rmg_a_pos_f[] = { { GLA_POSITION, 4, GL_FLOAT, 0, 0 } };
static const glvattr_t rmg_a_old_f[] = { { GLA_POSITION_OLD, 4, GL_FLOAT, 0, 0 } };
static const glvformat_t rmg_f_pos_f = { rmg_a_pos_f, 1, 16 }, rmg_f_old_f = { rmg_a_old_f, 1, 16 };
static const glvattr_t rmg_a_nrm[] = { { GLA_NORMAL, 4, GL_SHORT, 1, 0 } };
static const glvattr_t rmg_a_nrm_old[] = { { GLA_NORMAL_OLD, 4, GL_SHORT, 1, 0 } };
static const glvformat_t rmg_f_nrm = { rmg_a_nrm, 1, 8 }, rmg_f_nrm_old = { rmg_a_nrm_old, 1, 8 };
static const glvattr_t rmg_a_3_q8[] = { { GLA_POSITION_3, 4, GL_UNSIGNED_BYTE, 0, 0 } };
static const glvattr_t rmg_a_3_f[] = { { GLA_POSITION_3, 4, GL_FLOAT, 0, 0 } };
static const glvattr_t rmg_a_nrm_3[] = { { GLA_NORMAL_3, 4, GL_SHORT, 1, 0 } };
static const glvformat_t rmg_f_3_q8 = { rmg_a_3_q8, 1, 4 }, rmg_f_3_f = { rmg_a_3_f, 1, 16 }, rmg_f_nrm_3 = { rmg_a_nrm_3, 1, 8 };
static const glvattr_t rmg_a_skin[] = { { GLA_POSITION, 3, GL_FLOAT, 0, 0 }, { GLA_NORMAL, 4, GL_SHORT, 1, 12 }, { GLA_JOINTS, 4, GL_UNSIGNED_BYTE, 0, 20 }, { GLA_WEIGHTS, 4, GL_UNSIGNED_BYTE, 1, 24 } };
static const glvformat_t rmg_f_skin = { rmg_a_skin, 4, 28 };
static const glvattr_t rmg_a_snrm[] = { { GLA_NORMAL, 3, GL_FLOAT, 0, 0 } };
static const glvformat_t rmg_f_snrm = { rmg_a_snrm, 1, 12 };
#ifdef KP_OPTIONAL_RAGDOLL
static const glvattr_t rmg_a_snrm_old[] = { { GLA_NORMAL_OLD, 3, GL_FLOAT, 0, 0 } };
static const glvformat_t rmg_f_snrm_old = { rmg_a_snrm_old, 1, 12 };
#endif

static const glvattr_t rmg_a_tan[] = { { GLA_TANGENT, 4, GL_SHORT, 1, 0 } };
static const glvattr_t rmg_a_tan_old[] = { { GLA_TANGENT_OLD, 4, GL_SHORT, 1, 0 } };
static const glvattr_t rmg_a_tan_3[] = { { GLA_TANGENT_3, 4, GL_SHORT, 1, 0 } };
static const glvformat_t rmg_f_tan = { rmg_a_tan, 1, 8 }, rmg_f_tan_old = { rmg_a_tan_old, 1, 8 }, rmg_f_tan_3 = { rmg_a_tan_3, 1, 8 };

static glbuf_t	rmg_shellstream;

// what the current draw's streams are (GLV_Draw consumes the recorded streams, so every run records them again)
static struct
{
	rm_gpu_t	*g;
	rmg_prog_t	*prog;
	struct rmg_pbrprog_s	*pbrprog;		// a pbr run (prog NULL then)
	int			frame, oldframe, frame3, blend3;
	int			use_nrm, use_snrm, snrm_off;
	int			use_tan;					// the tangent streams (a pbr normal map)
#ifdef KP_OPTIONAL_RAGDOLL
	int			use_rd_pos, rd_pos_off;
	int			use_rd_nrm, rd_nrm_off;
#endif
} rmg_cur;

static void RMG_SetStreams (void)
{
	rm_gpu_t	*g = rmg_cur.g;

	GLV_SetStream (&rmg_f_stat, &g->stat, 0);
	if (rmg_cur.use_tan)
	{
		// the tangents; one static set (skeletal, morph without tangent deltas) or one per frame
		int		tf = g->tan_frames > 1;

		GLV_SetStream (&rmg_f_tan, &g->tan, tf ? rmg_cur.frame * g->verts * 8 : 0);
		if (!g->skin)
		{
			GLV_SetStream (&rmg_f_tan_old, &g->tan, tf ? rmg_cur.oldframe * g->verts * 8 : 0);
			if (rmg_cur.blend3)
				GLV_SetStream (&rmg_f_tan_3, &g->tan, tf ? rmg_cur.frame3 * g->verts * 8 : 0);
		}
	}
	if (g->skin)
	{
		GLV_SetStream (&rmg_f_skin, &g->pos, 0);
		return;
	}
#ifdef KP_OPTIONAL_RAGDOLL
	if (rmg_cur.use_rd_pos)
	{
		GLV_SetStream (&rmg_f_pos_f, &rmg_rd_posstream, rmg_cur.rd_pos_off);
		GLV_SetStream (&rmg_f_old_f, &rmg_rd_posstream, rmg_cur.rd_pos_off);
	}
	else
#endif
	if (g->pos_stride == 4)
	{
		GLV_SetStream (&rmg_f_pos_q8, &g->pos, rmg_cur.frame * g->verts * 4);
		GLV_SetStream (&rmg_f_old_q8, &g->pos, rmg_cur.oldframe * g->verts * 4);
		if (rmg_cur.blend3)
			GLV_SetStream (&rmg_f_3_q8, &g->pos, rmg_cur.frame3 * g->verts * 4);
	}
	else
	{
		GLV_SetStream (&rmg_f_pos_f, &g->pos, rmg_cur.frame * g->verts * 16);
		GLV_SetStream (&rmg_f_old_f, &g->pos, rmg_cur.oldframe * g->verts * 16);
		if (rmg_cur.blend3)
			GLV_SetStream (&rmg_f_3_f, &g->pos, rmg_cur.frame3 * g->verts * 16);
	}
#ifdef KP_OPTIONAL_RAGDOLL
	if (rmg_cur.use_rd_nrm)
	{
		GLV_SetStream (&rmg_f_snrm, &rmg_rd_nrmstream, rmg_cur.rd_nrm_off);
		GLV_SetStream (&rmg_f_snrm_old, &rmg_rd_nrmstream, rmg_cur.rd_nrm_off);
	}
	else
#endif
	if (rmg_cur.use_nrm)
	{
		GLV_SetStream (&rmg_f_nrm, &g->nrm, rmg_cur.frame * g->verts * 8);
		GLV_SetStream (&rmg_f_nrm_old, &g->nrm, rmg_cur.oldframe * g->verts * 8);
		if (rmg_cur.blend3)
			GLV_SetStream (&rmg_f_nrm_3, &g->nrm, rmg_cur.frame3 * g->verts * 8);
	}
	else if (rmg_cur.use_snrm)
		GLV_SetStream (&rmg_f_snrm, &rmg_shellstream, rmg_cur.snrm_off);
}

//=============================================================================
// the pbr program (materials with shading = pbr). Its own source strings: no existing variant's text changes. Variants by
// #define: SKIN / BLEND3 (as the retail program), NMAP (a normal map: tangent streams). The light mapping (RM_PbrLights, gl_rmdraw.c)
// arrives as one block of uniforms; the BRDF is glTF 2.0 appendix B, per pixel, in linear light; the fragment ends with the exact sRGB
// encode, a clamp, the shared fog snippet, and fixed-function blending.

static const char rmg_pbr_vs_body[] =
"attribute vec4 a_position;\n"
"attribute vec4 a_position_old;\n"
"attribute vec4 a_normal;\n"
"attribute vec4 a_normal_old;\n"
"attribute vec2 a_texcoord0;\n"
"uniform vec3 u_frontv;\n"
"uniform vec3 u_backv;\n"
"uniform vec3 u_move;\n"
"uniform float u_frac;\n"
"#ifdef NMAP\n"
"attribute vec4 a_tangent;\n"
"attribute vec4 a_tangent_old;\n"
"varying vec4 v_tan;\n"
"#endif\n"
"#ifdef BLEND3\n"
"attribute vec4 a_position_3;\n"
"attribute vec4 a_normal_3;\n"
"uniform vec3 u_thirdv;\n"
"uniform vec3 u_nw;\n"
"#ifdef NMAP\n"
"attribute vec4 a_tangent_3;\n"
"#endif\n"
"#endif\n"
"#ifdef SKIN\n"
"attribute vec4 a_joints;\n"
"attribute vec4 a_weights;\n"
"uniform vec4 u_bones[3 * PAL];\n"
"vec4 sk0, sk1, sk2;\n"
"void skin_add (float j, float w)\n"
"{\n"
"	int b = int (j + 0.5) * 3;\n"
"	sk0 += u_bones[b] * w;\n"
"	sk1 += u_bones[b + 1] * w;\n"
"	sk2 += u_bones[b + 2] * w;\n"
"}\n"
"#endif\n"
"varying vec3 v_pos;\n"
"varying vec3 v_nrm;\n"
"varying vec2 v_st;\n"
"invariant gl_Position;\n"
"void main ()\n"
"{\n"
"#ifdef SKIN\n"
"	sk0 = sk1 = sk2 = vec4 (0.0);\n"
"	skin_add (a_joints.x, a_weights.x);\n"
"	skin_add (a_joints.y, a_weights.y);\n"
"	skin_add (a_joints.z, a_weights.z);\n"
"	skin_add (a_joints.w, a_weights.w);\n"
"	vec4 bp = vec4 (a_position.xyz, 1.0);\n"
"	vec3 pos = vec3 (dot (sk0, bp), dot (sk1, bp), dot (sk2, bp)) + u_move;\n"
"	vec3 n = vec3 (dot (sk0.xyz, a_normal.xyz), dot (sk1.xyz, a_normal.xyz), dot (sk2.xyz, a_normal.xyz));\n"
"#ifdef NMAP\n"
"	// the tangent's xyz goes through the blended matrix of the normal; w (the handedness) does not change\n"
"	vec4 t = vec4 (dot (sk0.xyz, a_tangent.xyz), dot (sk1.xyz, a_tangent.xyz), dot (sk2.xyz, a_tangent.xyz), a_tangent.w);\n"
"#endif\n"
"#elif defined(BLEND3)\n"
"	vec3 pos = a_position.xyz * u_frontv + a_position_old.xyz * u_backv + a_position_3.xyz * u_thirdv + u_move;\n"
"	vec3 n = a_normal.xyz * u_nw.x + a_normal_old.xyz * u_nw.y + a_normal_3.xyz * u_nw.z;\n"
"#ifdef NMAP\n"
"	vec4 t = vec4 (a_tangent.xyz * u_nw.x + a_tangent_old.xyz * u_nw.y + a_tangent_3.xyz * u_nw.z, a_tangent.w);\n"
"#endif\n"
"#else\n"
"	vec3 pos = a_position.xyz * u_frontv + a_position_old.xyz * u_backv + u_move;\n"
"	vec3 n = a_normal.xyz * (1.0 - u_frac) + a_normal_old.xyz * u_frac;\n"
"#ifdef NMAP\n"
"	vec4 t = vec4 (a_tangent.xyz * (1.0 - u_frac) + a_tangent_old.xyz * u_frac, a_tangent.w);\n"
"#endif\n"
"#endif\n"
"#ifdef NMAP\n"
"	// a morph model without tangent deltas keeps the base tangent: made perpendicular to this frame's normal (Gram-Schmidt) and given the\n"
"	// normal's length again (the MikkTSpace frame is interpolated unnormalised, with T and N of one length per vertex)\n"
"	float nn = dot (n, n);\n"
"	if (nn > 0.0)\n"
"	{\n"
"		vec3 g = t.xyz - n * (dot (n, t.xyz) / nn);\n"
"		float gg = dot (g, g);\n"
"		if (gg > 0.0)\n"
"			t.xyz = g * sqrt (nn / gg);\n"
"	}\n"
"	v_tan = t;\n"
"#endif\n"
"	v_pos = pos;\n"
"	v_nrm = n;\n"
"	v_st = a_texcoord0;\n"
"	gl_Position = gl_ModelViewProjectionMatrix * vec4 (pos, 1.0);\n"
"	fog_vertex (gl_ModelViewMatrix * vec4 (pos, 1.0));\n"
"}\n";

static const char rmg_pbr_fs_body[] =
"uniform sampler2D u_tex;\n"
"uniform sampler2D u_mr;\n"
"uniform sampler2D u_nrm;\n"
"uniform sampler2D u_emtex;\n"
"uniform vec4 u_basef;\n"
"uniform vec3 u_mrf;\n"
"uniform vec3 u_emis;\n"
"uniform float u_emuse;\n"
"uniform vec3 u_bxf[2];\n"
"uniform vec3 u_mxf[2];\n"
"uniform vec3 u_nxf[2];\n"
"uniform vec3 u_exf[2];\n"
"uniform float u_alpha;\n"
"uniform float u_ffront;\n"
"uniform vec3 u_eye;\n"
"uniform vec4 u_lmode;\n"
"uniform vec3 u_peak;\n"
"uniform vec3 u_amb;\n"
"uniform vec3 u_ldir0;\n"
"uniform vec3 u_ld[12];\n"
"uniform vec3 u_lr[12];\n"
"uniform vec4 u_dlpos[8];\n"
"uniform vec4 u_dlcol[8];\n"
"uniform float u_dldiv;\n"
"uniform sampler2D u_env;\n"
"uniform vec4 u_envp;\n"
"uniform vec3 u_aside;\n"
"uniform vec3 u_rot[3];\n"
"#ifdef PBR_FLASHLIGHT\n"
"uniform vec3 u_trans;\n"
"#endif\n"
"#ifdef OCC\n"
"uniform sampler2D u_occ;\n"
"uniform vec3 u_oxf[2];\n"
"#endif\n"
"varying vec3 v_pos;\n"
"varying vec3 v_nrm;\n"
"varying vec2 v_st;\n"
"#ifdef NMAP\n"
"varying vec4 v_tan;\n"
"#endif\n"
"const float PI = 3.14159265358979;\n"
"vec2 xf (vec3 r[2], vec2 st)\n"
"{\n"
"	vec3 h = vec3 (st, 1.0);\n"
"	return vec2 (dot (r[0], h), dot (r[1], h));\n"
"}\n"
"// the sRGB decode (IEC 61966-2-1), continued above 1 by its power segment\n"
"vec3 lin (vec3 x)\n"
"{\n"
"	vec3 lo = x / 12.92;\n"
"	vec3 hi = pow ((max (x, vec3 (0.0)) + 0.055) / 1.055, vec3 (2.4));\n"
"	return mix (lo, hi, step (vec3 (0.04045), x));\n"
"}\n"
"vec3 enc (vec3 x)\n"
"{\n"
"	x = clamp (x, 0.0, 1.0);\n"
"	vec3 lo = x * 12.92;\n"
"	vec3 hi = 1.055 * pow (x, vec3 (1.0 / 2.4)) - 0.055;\n"
"	return mix (lo, hi, step (vec3 (0.0031308), x));\n"
"}\n"
"vec3 E, dif, spe;\n"
"// the split-sum scale (of F0) and bias of appendix B's specular BRDF for a uniform environment (EnvBRDFApprox's role), as a\n"
"// Chebyshev fit T_i (roughness) T_j (sqrt N.V), i, j = 0..5, to its hemisphere integrals (tools/models/pbr_dfgfit.py: within 2.2 % for a metal,\n"
"// 4.6 % for a dielectric's specular; Karis 2014's coefficients, fitted to another BRDF, were off by up to 51 % and 79 %)\n"
"const float DFGA[36] = float[36] (\n"
"	0.70433653, 0.081904194, -0.024523457, -0.015756065, 0.010826082, -0.0011995771,\n"
"	-0.05186135, -0.4030163, 0.089752218, 0.021991247, -0.020059215, 0.0035798192,\n"
"	-0.097944593, 0.018409471, -0.051277571, 0.0073229699, 0.0067792791, -0.0028920784,\n"
"	0.0012566997, 0.013016337, 0.0087552422, -0.01624058, 0.0043954008, 0.00040559939,\n"
"	0.015137312, -0.0058331504, 0.011401406, 0.0057078761, -0.0074014624, 0.0023616546,\n"
"	-0.003921719, 0.0053626107, -0.0064954989, 0.0043760627, 0.0011790466, -0.0015576244);\n"
"const float DFGB[36] = float[36] (\n"
"	0.12575074, -0.17621231, 0.045253945, 0.015358548, -0.011906289, 0.0015419626,\n"
"	-0.15648048, 0.22415848, -0.062610787, -0.019866097, 0.018206459, -0.0031261959,\n"
"	0.050555061, -0.080136025, 0.033951881, 0.001134438, -0.0082727544, 0.0029126916,\n"
"	-0.002163963, 0.0090853376, -0.013426981, 0.007434834, 0.00021852683, -0.0014869005,\n"
"	-0.0060138469, 0.0065973651, 0.0032733774, -0.0065668298, 0.0029744373, -4.6324334e-05,\n"
"	0.0025994796, -0.0035799792, -8.2757881e-05, 0.0025262776, -0.0019534938, 0.00044540342);\n"
"vec2 envbrdf (float rough, float nv)\n"
"{\n"
"	float x = (2.0 * clamp (rough, 0.045, 1.0) - 1.045) / 0.955;\n"
"	float y = (2.0 * clamp (sqrt (max (nv, 0.0)), 0.14142136, 1.0) - 1.14142136) / 0.85857864;\n"
"	float tx[6], ty[6];\n"
"	tx[0] = 1.0; tx[1] = x; ty[0] = 1.0; ty[1] = y;\n"
"	for (int k = 2; k < 6; k++)\n"
"	{\n"
"		tx[k] = 2.0 * x * tx[k - 1] - tx[k - 2];\n"
"		ty[k] = 2.0 * y * ty[k - 1] - ty[k - 2];\n"
"	}\n"
"	vec2 r = vec2 (0.0);\n"
"	for (int i = 0; i < 6; i++)\n"
"		for (int j = 0; j < 6; j++)\n"
"			r += vec2 (DFGA[i * 6 + j], DFGB[i * 6 + j]) * (tx[i] * ty[j]);\n"
"	return r;\n"
"}\n"
"// one light of radiance R from the unit direction L: glTF 2.0 appendix B (Schlick Fresnel on |V.H|, Trowbridge-Reitz D, height-correlated\n"
"// Smith V; mix (fresnel_mix (0.04, Lambert, specular), F(base) specular, metallic)), times pi N.L R; its irradiance into E (the ceiling)\n"
"void addlight (vec3 N, vec3 V, float NV, vec3 L, vec3 R, vec3 cdiff, vec3 f0, float a2)\n"
"{\n"
"	float NL = dot (N, L);\n"
"	if (NL <= 0.0)\n"
"		return;\n"
"	vec3 H = normalize (L + V);\n"
"	float NH = clamp (dot (N, H), 0.0, 1.0);\n"
"	float VH = abs (dot (V, H));\n"
"	float s5 = pow (1.0 - VH, 5.0);\n"
"	vec3 F = f0 + (1.0 - f0) * s5;\n"
"	float Fd = 0.04 + 0.96 * s5;\n"
"	float dd = NH * NH * (a2 - 1.0) + 1.0;\n"
"	float D = a2 / (PI * dd * dd);\n"
"	float vv = NL * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
"	float Vis = vv > 0.0 ? 0.5 / vv : 0.0;\n"
"	E += R * NL;\n"
"	dif += cdiff * (1.0 - Fd) * R * NL;\n"
"	spe += F * (Vis * D * PI * NL) * R;\n"
"}\n"
"void main ()\n"
"{\n"
"	bool front = u_ffront > 1.5 || gl_FrontFacing == (u_ffront > 0.5);\n"
"	vec4 bc = texture2D (u_tex, xf (u_bxf, v_st)) * u_basef;\n"
"	vec4 mrt = texture2D (u_mr, xf (u_mxf, v_st));\n"
"	float rough = clamp (mrt.g * u_mrf.y, 0.045, 1.0);\n"
"	float metal = clamp (mrt.b * u_mrf.x, 0.0, 1.0);\n"
"	vec3 N = v_nrm;\n"
"#ifdef NMAP\n"
"	// MikkTSpace: the interpolated, unnormalised N and T, B = w cross (N, T), the mapped normal normalised (glTF 2.0 3.9.3, +Y up)\n"
"	vec3 T = v_tan.xyz;\n"
"	vec3 B = v_tan.w * cross (N, T);\n"
"	if (!front)\n"
"	{\n"
"		N = -N;\n"
"		T = -T;\n"
"		B = -B;\n"
"	}\n"
"	vec3 tn = texture2D (u_nrm, xf (u_nxf, v_st)).xyz * 2.0 - 1.0;\n"
"	tn.xy *= u_mrf.z;\n"
"	N = normalize (tn.x * T + tn.y * B + tn.z * N);\n"
"#else\n"
"	N = normalize (front ? N : -N);\n"
"#endif\n"
"	vec3 V = normalize (u_eye - v_pos);\n"
"	float NV = clamp (dot (N, V), 0.0, 1.0);\n"
"	vec3 c = bc.rgb;\n"
"	vec3 cdiff = c * (1.0 - metal);\n"
"	vec3 f0 = mix (vec3 (0.04), c, metal);\n"
"	float a2 = rough * rough;\n"
"	a2 *= a2;\n"
"	// ---- the light mapping (RM_PbrLights): the ambient A (N) and up to 12 lights in linear light ----\n"
"	vec3 A = u_amb;\n"
"	if (u_lmode.x > 0.5)\n"
"		A = lin (0.5 * u_peak * (1.0 + 0.3 * min (dot (N, u_ldir0), 0.0)));\n"
"	E = A;\n"
"	dif = vec3 (0.0);\n"
"	spe = vec3 (0.0);\n"
"	for (int j = 0; j < 12; j++)\n"
"		addlight (N, V, NV, u_ld[j], u_lr[j], cdiff, f0, a2);\n"
"	// the dynamic lights, per pixel: direction and distance from the pixel, the falloff of `dlight response`, radiance\n"
"	// lin (a colour gl_modulate lighting rgb); not in the light point, not among the 12\n"
"	vec3 ng = normalize (front ? v_nrm : -v_nrm);\n"
"	for (int j = 0; j < 8; j++)\n"
"	{\n"
"		vec3 dd = u_dlpos[j].xyz - v_pos;\n"
"		float a = 0.0;\n"
"		if (u_dlcol[j].w > 1.5)\n"
"		{\n"
"			// world: the world's formula, the distance in the surface's tangent plane against the intensity left after the distance to it\n"
"			float fdist = dot (dd, ng);\n"
"			float frad = u_dlpos[j].w - abs (fdist);\n"
"			float fd = length (dd - ng * fdist);\n"
"			if (frad > 0.0 && fd < frad)\n"
"			{\n"
"				a = (frad - fd) / frad;\n"
"				a *= a;\n"
"			}\n"
"		}\n"
"		else\n"
"			a = max ((u_dlpos[j].w - length (dd)) / u_dldiv, 0.0);\n"
"		if (a > 0.0)\n"
"			addlight (N, V, NV, normalize (dd), lin (a * u_dlcol[j].rgb), cdiff, f0, a2);\n"
"	}\n"
"	// the ambient terms, with the occlusion texture (glTF 2.0 3.9.4: R, 1 + strength (R - 1); the ambient light only)\n"
"	float ao = 1.0;\n"
"#ifdef OCC\n"
"	ao = 1.0 + u_envp.w * (texture2D (u_occ, xf (u_oxf, v_st)).r - 1.0);\n"
"#endif\n"
"	vec2 ab = envbrdf (rough, NV);\n"
"	dif += cdiff * (1.0 - (0.04 * ab.x + ab.y)) * A * ao;\n"
"	// the ambient specular term: the split-sum fit on the ambient level at the terminator, shaped by the environment (env = engine / PATH: the\n"
"	// image divided by its mean linear luminance, along the world-space reflection vector by the mapping of the reflection pass, blurred by a\n"
"	// LOD bias that grows with roughness; env = none: uniform)\n"
"	vec3 envshape = vec3 (1.0);\n"
"	if (u_envp.y > 0.0)\n"
"	{\n"
"		vec3 r = reflect (-V, N);\n"
"		vec3 rw = vec3 (dot (u_rot[0], r), dot (u_rot[1], r), dot (u_rot[2], r));\n"
"		envshape = texture2D (u_env, vec2 (rw.y * 0.5 + 0.5, 0.5 - rw.z * 0.5), rough * u_envp.z).rgb * u_envp.y;\n"
"	}\n"
"	spe += (f0 * ab.x + ab.y) * u_aside * envshape * ao * u_envp.x;\n"
"	// the 1999 ceiling: the summed diffuse irradiance is limited to 1 per channel (the vertex colour clamp of the retail path)\n"
"	if (u_lmode.y < 0.5)\n"
"		dif *= min (E, vec3 (1.0)) / max (E, vec3 (1e-6));\n"
"	// ---- end of the light mapping ----\n"
"#ifdef PBR_FLASHLIGHT\n"
"	if (u_fl_count > 0.5)\n"
"	{\n"
"		vec3 fl_wpos = vec3 (dot (u_rot[0], v_pos), dot (u_rot[1], v_pos), dot (u_rot[2], v_pos)) + u_trans;\n"
"		vec3 fl_wN0 = normalize (vec3 (dot (u_rot[0], ng), dot (u_rot[1], ng), dot (u_rot[2], ng)));\n"
"		vec3 fl_wN  = normalize (vec3 (dot (u_rot[0], N),  dot (u_rot[1], N),  dot (u_rot[2], N)));\n"
"		vec3 fl_wV  = normalize (vec3 (dot (u_rot[0], V),  dot (u_rot[1], V),  dot (u_rot[2], V)));\n"
"		float fl_ts = (u_alpha < 0.99 || bc.a < 0.99 || u_ffront < 1.5) ? 1.0 : 0.0;\n"
"		float fl_cmax = max (max (c.r, c.g), c.b);\n"
"		float fl_f0s = mix (0.04, fl_cmax, metal);\n"
"		vec3 fl_d, fl_s;\n"
"		fl_eval_bump (fl_wpos, fl_wN0, fl_wN, fl_wV, a2, fl_f0s, fl_ts, fl_d, fl_s);\n"
"		vec3 fl_dl = lin (max (fl_d, vec3 (0.0)));\n"
"		vec3 fl_lin_scale = clamp (fl_dl / max (fl_d, vec3 (0.05)), vec3 (0.0), vec3 (1.0));\n"
"		vec3 fl_spec_tint = mix (vec3 (1.0), c / max (fl_cmax, 0.04), metal);\n"
"		dif += cdiff * fl_dl;\n"
"		spe += fl_s * fl_lin_scale * fl_spec_tint;\n"
"	}\n"
"#endif\n"
"	vec3 col = dif + spe;\n"
"	vec3 emc = u_emis;\n"
"	if (u_emuse > 0.5)\n"
"		emc *= texture2D (u_emtex, xf (u_exf, v_st)).rgb;\n"
"	col += emc;\n"
"	gl_FragColor = fog_apply (vec4 (enc (col), bc.a * u_alpha));\n"
"}\n";

typedef struct rmg_pbrprog_s
{
	glprog_t	prog;
	int			built, failed;
	int			frontv, backv, move, frac, thirdv, nw, bones, fogon;
	int			tex, mr, nrm, emtex, basef, mrf, emis, emuse, bxf, mxf, nxf, exf, alpha, ffront, eye;
	int			lmode, peak, amb, ldir0, ld, lr;
	int			dlpos, dlcol, dldiv;
	int			env, occ, envp, aside, rot, oxf;
	int			trans;
	fl_uniforms_t	fl;
} rmg_pbrprog_t;

// the pbr variants: a table of its own (the retail table's 15 key bits are full): bit 0 SKIN, 1 BLEND3, 2 NMAP, 3 OCC
#define RMG_PBR_VARIANTS	16
static rmg_pbrprog_t	rmg_pbr_progs[RMG_PBR_VARIANTS];
static char				*rmg_pbr_vs, *rmg_pbr_fs;
int						rmg_pbr_builds;			// pbr programs built (r_profile, the model buffers line)

static int RMG_PbrKey (const rmg_draw_t *d)
{
	return (d->skin ? 1 : 0) | ((d->blend3 && !d->skin) ? 2 : 0) | (d->pbr_nmap ? 4 : 0) | (d->pbr_occ ? 8 : 0);
}

static rmg_pbrprog_t *RMG_PbrProgram (int key)
{
	rmg_pbrprog_t	*p = &rmg_pbr_progs[key & (RMG_PBR_VARIANTS - 1)];
	char			defs[256], name[48];
	unsigned		prev_prog = GLP_Current ();

	if (p->built)
		return p;
	if (p->failed)
		return NULL;
	if (!rmg_pbr_vs)
	{
		const char	*flsnip = FL_SnipFS ();
		size_t		nv = strlen (glp_snip_fog_vs) + strlen (rmg_pbr_vs_body) + 1;
		size_t		nf = strlen (glp_snip_fog_fs) + strlen (flsnip) + strlen (rmg_pbr_fs_body) + 64;

		rmg_pbr_vs = (char *)R_Malloc (nv, "RMG_PbrProgram");
		rmg_pbr_fs = (char *)R_Malloc (nf, "RMG_PbrProgram");
		sprintf (rmg_pbr_vs, "%s%s", glp_snip_fog_vs, rmg_pbr_vs_body);
		sprintf (rmg_pbr_fs, "%s#ifdef PBR_FLASHLIGHT\n%s#endif\n%s", glp_snip_fog_fs, flsnip, rmg_pbr_fs_body);
	}
	defs[0] = 0;
	if (key & 1)
		sprintf (defs + strlen (defs), "#define SKIN\n#define PAL %d\n", RM_PaletteSize ());
	if (key & 2)
		strcat (defs, "#define BLEND3\n");
	if (key & 4)
		strcat (defs, "#define NMAP\n");
	if (key & 8)
		strcat (defs, "#define OCC\n");
	if (glcaps.max_texture_image_units >= 8 && glcaps.max_fragment_uniform_components >= PBR_FS_UNIFORM_COMPONENTS + 116)
		strcat (defs, "#define PBR_FLASHLIGHT\n");
	sprintf (name, "rm_pbr_%x", key);
	RMG_Late ("program", name);
	if (!GLP_Build (&p->prog, name, rmg_pbr_vs, rmg_pbr_fs, defs, glp_attrib_names, GLA_COUNT))
	{
		p->failed = 1;
		ri.Sys_Error (ERR_FATAL, "model shader variant %s failed to build (see the log above)", name);
		return NULL;
	}
	p->frontv = GLP_Uniform (&p->prog, "u_frontv");
	p->backv = GLP_Uniform (&p->prog, "u_backv");
	p->move = GLP_Uniform (&p->prog, "u_move");
	p->frac = GLP_Uniform (&p->prog, "u_frac");
	p->thirdv = GLP_Uniform (&p->prog, "u_thirdv");
	p->nw = GLP_Uniform (&p->prog, "u_nw");
	p->bones = GLP_Uniform (&p->prog, "u_bones");
	p->fogon = GLP_Uniform (&p->prog, "u_fogon");
	p->tex = GLP_Uniform (&p->prog, "u_tex");
	p->mr = GLP_Uniform (&p->prog, "u_mr");
	p->nrm = GLP_Uniform (&p->prog, "u_nrm");
	p->emtex = GLP_Uniform (&p->prog, "u_emtex");
	p->basef = GLP_Uniform (&p->prog, "u_basef");
	p->mrf = GLP_Uniform (&p->prog, "u_mrf");
	p->emis = GLP_Uniform (&p->prog, "u_emis");
	p->emuse = GLP_Uniform (&p->prog, "u_emuse");
	p->bxf = GLP_Uniform (&p->prog, "u_bxf");
	p->mxf = GLP_Uniform (&p->prog, "u_mxf");
	p->nxf = GLP_Uniform (&p->prog, "u_nxf");
	p->exf = GLP_Uniform (&p->prog, "u_exf");
	p->alpha = GLP_Uniform (&p->prog, "u_alpha");
	p->ffront = GLP_Uniform (&p->prog, "u_ffront");
	p->eye = GLP_Uniform (&p->prog, "u_eye");
	p->lmode = GLP_Uniform (&p->prog, "u_lmode");
	p->peak = GLP_Uniform (&p->prog, "u_peak");
	p->amb = GLP_Uniform (&p->prog, "u_amb");
	p->ldir0 = GLP_Uniform (&p->prog, "u_ldir0");
	p->ld = GLP_Uniform (&p->prog, "u_ld");
	p->lr = GLP_Uniform (&p->prog, "u_lr");
	p->dlpos = GLP_Uniform (&p->prog, "u_dlpos");
	p->dlcol = GLP_Uniform (&p->prog, "u_dlcol");
	p->dldiv = GLP_Uniform (&p->prog, "u_dldiv");
	p->env = GLP_Uniform (&p->prog, "u_env");
	p->occ = GLP_Uniform (&p->prog, "u_occ");
	p->envp = GLP_Uniform (&p->prog, "u_envp");
	p->aside = GLP_Uniform (&p->prog, "u_aside");
	p->rot = GLP_Uniform (&p->prog, "u_rot");
	p->oxf = GLP_Uniform (&p->prog, "u_oxf");
	p->trans = GLP_Uniform (&p->prog, "u_trans");
	FL_QueryUniforms (&p->prog, &p->fl);
	GLP_Set1i (&p->prog, p->env, 1);
	GLP_Set1i (&p->prog, p->occ, 5);
	GLP_Set1i (&p->prog, p->tex, 0);
	GLP_Set1i (&p->prog, p->mr, 2);
	GLP_Set1i (&p->prog, p->emtex, 3);
	GLP_Set1i (&p->prog, p->nrm, 4);
	GLP_UseId (prev_prog);		// as RMG_Program
	p->built = 1;
	rmg_pbr_builds++;
	return p;
}

// texture unit u (2 and up: outside the engine's two-unit state cache, as the metallicRoughness and emissive textures of the retail program)
static void RMG_BindUnit (int u, const image_t *img)
{
	qglSelectTextureSGIS (gl_texture0 + u);
	qglBindTexture (GL_TEXTURE_2D, img->texnum);
	qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
}

static int RMG_BeginPbr (const rmg_draw_t *d)
{
	rmodel_t		*rm = d->rm;
	rm_gpu_t		*g = rm->gpu;
	rmg_pbrprog_t	*p = RMG_PbrProgram (RMG_PbrKey (d));
	float			lmode[4] = { 0, 0, 0, 0 };

	if (!p)
		return 0;
	GLP_Use (&p->prog);
	GLP_Set3fv (&p->prog, p->frontv, d->frontv);
	GLP_Set3fv (&p->prog, p->backv, d->backv);
	GLP_Set3fv (&p->prog, p->move, d->move);
	GLP_Set1f (&p->prog, p->frac, d->backlerp);
	if (d->blend3 && !d->skin)
	{
		GLP_Set3fv (&p->prog, p->thirdv, d->thirdv);
		GLP_Set3fv (&p->prog, p->nw, d->nw);
	}
	GLP_Set1f (&p->prog, p->fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fv (&p->prog, p->basef, d->pbr_basef);
	GLP_Set3fv (&p->prog, p->mrf, d->pbr_mrf);
	GLP_Set3fv (&p->prog, p->emis, d->pbr_emisf);
	GLP_Set1f (&p->prog, p->emuse, d->pbr_emis ? 1.0f : 0.0f);
	GLP_Set3fvN (&p->prog, p->bxf, 2, d->pbr_xf[0]);
	GLP_Set3fvN (&p->prog, p->mxf, 2, d->pbr_xf[1]);
	GLP_Set3fvN (&p->prog, p->nxf, 2, d->pbr_xf[2]);
	GLP_Set3fvN (&p->prog, p->exf, 2, d->pbr_xf[3]);
	GLP_Set1f (&p->prog, p->alpha, d->alpha);
	GLP_Set1f (&p->prog, p->ffront, (float)d->ffront);
	GLP_Set3fv (&p->prog, p->eye, d->eye);
	lmode[0] = d->pbr_lmode == 0 ? 1.0f : 0.0f;
	lmode[1] = d->pbr_noceil ? 1.0f : 0.0f;
	GLP_Set4fv (&p->prog, p->lmode, lmode);
	GLP_Set3fv (&p->prog, p->peak, d->pbr_peak);
	GLP_Set3fv (&p->prog, p->amb, d->pbr_amb);
	GLP_Set3fv (&p->prog, p->ldir0, d->pbr_ldir0);
	GLP_Set3fvN (&p->prog, p->ld, RMG_NUM_LIGHTS, &d->pbr_ld[0][0]);
	GLP_Set3fvN (&p->prog, p->lr, RMG_NUM_LIGHTS, &d->pbr_lr[0][0]);
	{
		// the dynamic lights (RM_PropsDraw: model space, w the intensity / the formula); none: zero intensity
		static const float	zero[8][4] = { { 0 } };

		GLP_Set4fvN (&p->prog, p->dlpos, 8, d->dlights ? &d->dlpos[0][0] : &zero[0][0]);
		GLP_Set4fvN (&p->prog, p->dlcol, 8, d->dlights ? &d->dlcol[0][0] : &zero[0][0]);
		GLP_Set1f (&p->prog, p->dldiv, d->pvec[6] > 0 ? d->pvec[6] : 256.0f);
	}
	// the ambient terms
	GLP_Set4fv (&p->prog, p->envp, d->pbr_envp);
	GLP_Set3fv (&p->prog, p->aside, d->pbr_aside);
	GLP_Set3fvN (&p->prog, p->rot, 3, d->rot);
	if (p->fl.u_count >= 0)
	{
		if (!d->shell && !d->no_flashlight && FL_ActiveCount () > 0)
		{
			GLP_Set3fv (&p->prog, p->trans, d->trans);
			FL_ApplyUniforms (&p->prog, &p->fl, 1);
		}
		else
		{
			FL_ApplyUniforms (&p->prog, &p->fl, 0);
		}
	}
	RMG_BindUnit (2, d->pbr_mr);
	if (d->pbr_emis)
		RMG_BindUnit (3, d->pbr_emis);
	if (d->pbr_nmap)
		RMG_BindUnit (4, d->pbr_nrm);
	RMG_BindUnit (1, d->pbr_env);
	if (d->pbr_occ)
	{
		GLP_Set3fvN (&p->prog, p->oxf, 2, d->pbr_xf[4]);
		GLP_Set1i (&p->prog, p->occ, d->pbr_occ == d->pbr_mr ? 2 : 5);		// the same image as the metallic-roughness texture: its unit
		if (d->pbr_occ != d->pbr_mr)
			RMG_BindUnit (5, d->pbr_occ);
	}

	rmg_cur.g = g;
	rmg_cur.prog = NULL;
	rmg_cur.pbrprog = p;
	rmg_cur.frame = d->frame;
	rmg_cur.oldframe = d->oldframe;
	rmg_cur.frame3 = d->frame3;
	rmg_cur.blend3 = d->blend3 && !d->skin;
	rmg_cur.use_snrm = 0;
	rmg_cur.use_nrm = 0;
#ifdef KP_OPTIONAL_RAGDOLL
	rmg_cur.use_rd_pos = 0;
	rmg_cur.use_rd_nrm = 0;
#endif
	rmg_cur.use_tan = d->pbr_nmap && g->tan.id;
	if (!g->skin)
	{
		RMG_EnsureNormals (rm);
		rmg_cur.use_nrm = 1;
	}
	return 1;
}

// the program a run selects, built without drawing (RM_WarmModel); with an animation declaration also its third-stream twin
void RMG_Warm (const rmg_draw_t *d)
{
	if (!d->rm->gpu)
		return;
	if (d->pbr)
	{
		RMG_PbrProgram (RMG_PbrKey (d));
		if (d->rm->anim && !d->skin)
			RMG_PbrProgram (RMG_PbrKey (d) | 2);
		return;
	}
	RMG_Program (RMG_Key (d));
	if (d->rm->anim && !d->skin)
		RMG_Program (RMG_Key (d) | 2048);
}

int RMG_Begin (const rmg_draw_t *d)
{
	rmodel_t	*rm = d->rm;
	rm_gpu_t	*g = rm->gpu;
	rmg_prog_t	*p;
	int			shadow = d->shadow != 0;

	if (!g)
		return 0;
	if (d->pbr)
		return RMG_BeginPbr (d);
	p = RMG_Program (RMG_Key (d));
	if (!p)
		return 0;

	GLP_Use (&p->prog);
	GLP_Set3fv (&p->prog, p->frontv, d->frontv);
	GLP_Set3fv (&p->prog, p->backv, d->backv);
	if (d->blend3 && !d->skin)
	{
		GLP_Set3fv (&p->prog, p->thirdv, d->thirdv);
		GLP_Set3fv (&p->prog, p->nw, d->nw);
	}
	GLP_Set3fv (&p->prog, p->move, d->move);
	GLP_Set1f (&p->prog, p->fogon, GLS_FogOn () ? 1.0f : 0.0f);

	if (shadow)
	{
		GLP_Set1f (&p->prog, p->alpha, d->alpha);
		GLP_Set3fv (&p->prog, p->shadevec, d->shadevec);
		GLP_Set1f (&p->prog, p->lheight, d->lheight);
		GLP_Set1f (&p->prog, p->height, d->height);
		GLP_Set1f (&p->prog, p->alpha, d->alpha);
		if (d->shadow == 3)
		{
			GLP_Set3fvN (&p->prog, p->rot, 3, d->rot);
			GLP_Set3fv (&p->prog, p->trans, d->trans);
		}
	}
	else
	{
		GLP_Set3fv (&p->prog, p->shade, d->shade);
		GLP_Set1f (&p->prog, p->alpha, d->alpha);
		GLP_Set1f (&p->prog, p->usetex, (d->notex || d->shell) ? 0.0f : 1.0f);
		if (d->light == RMG_LIGHT_BASE && p->dots >= 0 && p->dots_loaded != d->dots)
		{
			GLP_Set4fvN (&p->prog, p->dots, 64, d->dots);
			p->dots_loaded = d->dots;
		}
		if (d->light == RMG_LIGHT_DIR)
		{
			GLP_Set3fvN (&p->prog, p->lvec, RMG_NUM_LIGHTS, &d->lightvec[0][0]);
			GLP_Set3fvN (&p->prog, p->lcol, RMG_NUM_LIGHTS, &d->lightcol[0][0]);
			GLP_Set4fv (&p->prog, p->pfloor, d->post_floor);
			GLP_Set3fv (&p->prog, p->pdl, d->post_dlight);
			GLP_Set4fv (&p->prog, p->popt, d->post_opt);
		}
		if (d->light == RMG_LIGHT_SMOOTH || (p->ldir >= 0 && d->matx))
			GLP_Set3fv (&p->prog, p->ldir, d->ldir);
		if (d->matx && p->bxf >= 0)
		{
			// glTF material extras: texture transforms (rows of 3), emission, which GL facing is the model's front
			GLP_Set3fvN (&p->prog, p->bxf, 2, d->xf[0]);
			GLP_Set3fvN (&p->prog, p->mxf, 2, d->xf[1]);
			GLP_Set3fvN (&p->prog, p->exf, 2, d->xf[2]);
			GLP_Set3fv (&p->prog, p->emis, d->emis);
			GLP_Set1f (&p->prog, p->emuse, d->emis_tex ? 1.0f : 0.0f);
			GLP_Set1f (&p->prog, p->ffront, (float)d->ffront);
			if (p->shadeb >= 0)
				GLP_Set3fv (&p->prog, p->shadeb, d->shade_b);
			if (d->emis_tex)
			{
				// texture unit 3, outside the engine's two-unit state cache (as the metallicRoughness texture on unit 2)
				qglSelectTextureSGIS (gl_texture0 + 3);
				qglBindTexture (GL_TEXTURE_2D, d->emis_tex->texnum);
				qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
			}
		}
		if (d->light == RMG_LIGHT_DIR || d->light == RMG_LIGHT_SMOOTH || d->refl || d->spec || (d->props && d->dlights) || d->matx)
			GLP_Set1f (&p->prog, p->frac, d->backlerp);
		if (d->props)
		{
			GLP_Set4fvN (&p->prog, p->props, 2, d->pvec);
			if (p->penv >= 0)
				GLP_Set1f (&p->prog, p->penv, d->penv);
			if (d->dlights && p->dlpos >= 0)
			{
				GLP_Set4fvN (&p->prog, p->dlpos, 8, &d->dlpos[0][0]);
				GLP_Set4fvN (&p->prog, p->dlcol, 8, &d->dlcol[0][0]);
			}
		}
		if (d->spec)
		{
			GLP_Set3fv (&p->prog, p->sdir, d->sdir);
			GLP_Set3fv (&p->prog, p->scol, d->scol);
			GLP_Set3fv (&p->prog, p->eye, d->eye);
			GLP_Set4fv (&p->prog, p->mat, d->spec_mat);
			if (d->mr)
			{
				// texture unit 2 is outside the engine's two-unit state cache: bound here, unit 0 re-selected
				GLP_Set1f (&p->prog, p->rf, d->mr_rough);
				qglSelectTextureSGIS (gl_texture0 + 2);
				qglBindTexture (GL_TEXTURE_2D, d->mr->texnum);
				qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
			}
			if (d->spec == 2 && d->env)
			{
				GL_SelectTexture (GL_TEXTURE1_SGIS);
				GL_Bind (d->env->texnum);
				GL_SelectTexture (GL_TEXTURE0_SGIS);
			}
		}
		if (d->refl)
		{
			GLP_Set3fvN (&p->prog, p->rot, 3, d->rot);
			GLP_Set3fv (&p->prog, p->trans, d->trans);
			GLP_Set3fv (&p->prog, p->vieworg, d->vieworg);
			GLP_Set3fv (&p->prog, p->los, d->los);
		}
		if (!d->shell && !d->no_flashlight && FL_ActiveCount () > 0)
		{
			GLP_Set3fvN (&p->prog, p->rot, 3, d->rot);
			GLP_Set3fv (&p->prog, p->trans, d->trans);
			GLP_Set1f (&p->prog, p->frac, d->backlerp);
			FL_ApplyUniforms (&p->prog, &p->fl, 1);
		}
		else
		{
			FL_ApplyUniforms (&p->prog, &p->fl, 0);
		}
	}

	rmg_cur.g = g;
	rmg_cur.prog = p;
	rmg_cur.pbrprog = NULL;
	rmg_cur.use_tan = 0;
	rmg_cur.frame = d->frame;
	rmg_cur.oldframe = d->oldframe;
	rmg_cur.frame3 = d->frame3;
	rmg_cur.blend3 = d->blend3 && !d->skin;
	rmg_cur.use_nrm = rmg_cur.use_snrm = 0;
#ifdef KP_OPTIONAL_RAGDOLL
	rmg_cur.use_rd_pos = rmg_cur.use_rd_nrm = 0;
	if (d->rd_override && d->rd_points && !g->skin)
	{
		int		off, n = g->verts * 16, v;
		float	*dst;

		if (!rmg_rd_posstream.id)
			GLB_CreateStream (&rmg_rd_posstream, GLC_ARRAY_BUFFER, 4 << 20);
		dst = (float *)GLB_StreamAlloc (&rmg_rd_posstream, n, 4, &off);
		if (dst)
		{
			for (v = 0; v < g->verts; v++)
			{
				const float *p = d->rd_points[rm->verts[v].posevert];
				dst[v * 4 + 0] = p[0];
				dst[v * 4 + 1] = p[1];
				dst[v * 4 + 2] = p[2];
				dst[v * 4 + 3] = 0.0f;
			}
			GLB_StreamCommit (&rmg_rd_posstream);
			rmg_cur.use_rd_pos = 1;
			rmg_cur.rd_pos_off = off;
		}
	}
#endif
	if (g->skin)
	{
		// normals come from the skin stream
	}
	else if (!shadow && (d->shell == 2 || d->light == RMG_LIGHT_DIR || d->light == RMG_LIGHT_SMOOTH || d->refl || d->spec || (d->props && d->dlights && !d->shell) || (d->matx && !d->shell) || (!d->shell && !d->no_flashlight && FL_ActiveCount () > 0)))
	{
#ifdef KP_OPTIONAL_RAGDOLL
		if (d->rd_override && d->rd_normals)
		{
			int		off, n = g->verts * 12, v;
			float	*dst;

			if (!rmg_rd_nrmstream.id)
				GLB_CreateStream (&rmg_rd_nrmstream, GLC_ARRAY_BUFFER, 4 << 20);
			dst = (float *)GLB_StreamAlloc (&rmg_rd_nrmstream, n, 4, &off);
			if (dst)
			{
				for (v = 0; v < g->verts; v++)
				{
					const float *nm = d->rd_normals[rm->verts[v].posevert];
					dst[v * 3 + 0] = nm[0];
					dst[v * 3 + 1] = nm[1];
					dst[v * 3 + 2] = nm[2];
				}
				GLB_StreamCommit (&rmg_rd_nrmstream);
				rmg_cur.use_rd_nrm = 1;
				rmg_cur.rd_nrm_off = off;
			}
		}
		else
#endif
		{
			RMG_EnsureNormals (rm);
			rmg_cur.use_nrm = 1;
		}
	}
	else if (d->shell)
	{
#ifdef KP_OPTIONAL_RAGDOLL
		if (d->rd_override && d->rd_normals)
		{
			int		off, n = g->verts * 12, v;
			float	*dst;

			if (!rmg_rd_nrmstream.id)
				GLB_CreateStream (&rmg_rd_nrmstream, GLC_ARRAY_BUFFER, 4 << 20);
			dst = (float *)GLB_StreamAlloc (&rmg_rd_nrmstream, n, 4, &off);
			if (dst)
			{
				for (v = 0; v < g->verts; v++)
				{
					const float *nm = d->rd_normals[rm->verts[v].posevert];
					dst[v * 3 + 0] = nm[0];
					dst[v * 3 + 1] = nm[1];
					dst[v * 3 + 2] = nm[2];
				}
				GLB_StreamCommit (&rmg_rd_nrmstream);
				rmg_cur.use_rd_nrm = 1;
				rmg_cur.rd_nrm_off = off;
			}
		}
		else
#endif
		if (d->shell_normals)
		{
			// retail's same-frame shell offset (U6): normals of other vertices than the drawn one, supplied per render vertex
			int		off, n = g->verts * 12;
			float	*dst;

			if (!rmg_shellstream.id)
			{
				RMG_Late ("buffer", "shell stream");
				GLB_CreateStream (&rmg_shellstream, GLC_ARRAY_BUFFER, 1 << 20);
			}
			dst = (float *)GLB_StreamAlloc (&rmg_shellstream, n, 4, &off);
			if (dst)
			{
				memcpy (dst, d->shell_normals, n);
				GLB_StreamCommit (&rmg_shellstream);
				rmg_cur.use_snrm = 1;
				rmg_cur.snrm_off = off;
			}
		}
		else
		{
			RMG_EnsureNormals (rm);
			rmg_cur.use_nrm = 1;
		}
	}
	return 1;
}

// the joint matrices of one palette of the skeletal model of the current draw (d->mats: all joints; the palette picks and orders its own)
void RMG_SetPalette (const rmg_draw_t *d, int palette)
{
	const rm_skel_t	*sk = d->rm->skel;
	float			rows[128 * 12];
	int				i, n;

	glprog_t		*gp = rmg_cur.pbrprog ? &rmg_cur.pbrprog->prog : rmg_cur.prog ? &rmg_cur.prog->prog : NULL;
	int				bones = rmg_cur.pbrprog ? rmg_cur.pbrprog->bones : rmg_cur.prog ? rmg_cur.prog->bones : -1;

	if (!sk || !gp || bones < 0 || palette < 0 || palette >= sk->num_palettes)
		return;
	n = sk->pal_count[palette];
	if (n > 128)
		n = 128;
	for (i = 0; i < n; i++)
		memcpy (rows + i * 12, d->mats + sk->pal_joints[sk->pal_first[palette] + i] * 12, 12 * sizeof(float));
	GLP_Set4fvN (gp, bones, n * 3, rows);
}

void RMG_DrawRun (const rmodel_t *rm, int first_index, int num_indexes)
{
	RMG_SetStreams ();
	GLV_Draw (GL_TRIANGLES, num_indexes, rm->gpu->idx_type, &rm->gpu->ibo, first_index * rm->gpu->idx_stride);
	if (rmg_check_errors)
	{
		GLenum e = qglGetError ();

		if (e != GL_NO_ERROR)
		{
			if (rmg_errors_seen++ < 8)
				R_Printf (PRINT_ALL, "RMG_DrawRun: glGetError 0x%x\n", e);
		}
	}
}

void RMG_End (void)
{
	rmg_cur.g = NULL;
	rmg_cur.pbrprog = NULL;
	rmg_cur.use_tan = 0;
#ifdef KP_OPTIONAL_RAGDOLL
	rmg_cur.use_rd_pos = 0;
	rmg_cur.use_rd_nrm = 0;
#endif
	GLV_Reset ();
}

void RMG_Shutdown (void)
{
	int i;

	for (i = 0; i < RMG_NUM_VARIANTS; i++)
	{
		if (rmg_progs[i] && rmg_progs[i]->built)
			GLP_Free (&rmg_progs[i]->prog);
		free (rmg_progs[i]);
		rmg_progs[i] = NULL;
	}
	free (rmg_vs); rmg_vs = NULL;
	free (rmg_fs); rmg_fs = NULL;
	for (i = 0; i < RMG_PBR_VARIANTS; i++)
	{
		if (rmg_pbr_progs[i].built)
			GLP_Free (&rmg_pbr_progs[i].prog);
		memset (&rmg_pbr_progs[i], 0, sizeof(rmg_pbr_progs[i]));
	}
	free (rmg_pbr_vs); rmg_pbr_vs = NULL;
	free (rmg_pbr_fs); rmg_pbr_fs = NULL;
	GLB_Free (&rmg_shellstream);
	memset (&rmg_shellstream, 0, sizeof (rmg_shellstream));
#ifdef KP_OPTIONAL_RAGDOLL
	GLB_Free (&rmg_rd_posstream);
	memset (&rmg_rd_posstream, 0, sizeof (rmg_rd_posstream));
	GLB_Free (&rmg_rd_nrmstream);
	memset (&rmg_rd_nrmstream, 0, sizeof (rmg_rd_nrmstream));
#endif
}
