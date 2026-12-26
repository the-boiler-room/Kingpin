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
 * gl_post.c: the post-frame pipeline. The 3D view is drawn into an offscreen frame (RGBA8 + depth 24, multisampled as the window),
 * resolved into a texture, bloomed, and composited into the window's view rectangle before the 2D. Off (r_post 0, no capability, or no effect
 * asks for it): the view is drawn into the window as before, untouched.
 */
#include "gl_local.h"
#include "gl_core.h"
#include "gl_glstate.h"
#include "gl_prof.h"
#include "gl_vr.h"

#define PGL_FRAMEBUFFER				0x8D40
#define PGL_READ_FRAMEBUFFER		0x8CA8
#define PGL_DRAW_FRAMEBUFFER		0x8CA9
#define PGL_RENDERBUFFER			0x8D41
#define PGL_COLOR_ATTACHMENT0		0x8CE0
#define PGL_DEPTH_ATTACHMENT		0x8D00
#define PGL_DEPTH_STENCIL_ATTACHMENT	0x821A
#define PGL_FRAMEBUFFER_COMPLETE	0x8CD5
#define PGL_DEPTH24_STENCIL8		0x88F0
#define PGL_RGBA8					0x8058
#define PGL_RGBA16F					0x881A
#define PGL_HALF_FLOAT				0x140B
#define PGL_MAX_SAMPLES				0x8D57
#define PGL_SAMPLES					0x80A9
#define PGL_MAX_RENDERBUFFER_SIZE	0x84E8
#define PGL_CLAMP_TO_EDGE			0x812F
#define PGL_SRGB8_ALPHA8			0x8C43
#define PGL_FRAMEBUFFER_SRGB		0x8DB9
#define PGL_TEXTURE_SRGB_DECODE		0x8A48
#define PGL_SKIP_DECODE				0x8A4A
#define PGL_SAMPLE_LOCATION			0x8E50		// = GL_SAMPLE_POSITION
#define PGL_PROGRAMMABLE_LOCATIONS	0x9342		// GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB (_NV: the same value)

#define POST_MAXLEVELS	8
#define POST_KNEE		0.05f		// soft knee of the bloom threshold (display value): nothing below threshold - knee contributes

static void		(APIENTRY *pglGenFramebuffers) (GLsizei, GLuint *);
static void		(APIENTRY *pglDeleteFramebuffers) (GLsizei, const GLuint *);
static void		(APIENTRY *pglBindFramebuffer) (GLenum, GLuint);
static void		(APIENTRY *pglFramebufferTexture2D) (GLenum, GLenum, GLenum, GLuint, GLint);
static void		(APIENTRY *pglFramebufferRenderbuffer) (GLenum, GLenum, GLenum, GLuint);
static GLenum	(APIENTRY *pglCheckFramebufferStatus) (GLenum);
static void		(APIENTRY *pglBlitFramebuffer) (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static void		(APIENTRY *pglGenRenderbuffers) (GLsizei, GLuint *);
static void		(APIENTRY *pglDeleteRenderbuffers) (GLsizei, const GLuint *);
static void		(APIENTRY *pglBindRenderbuffer) (GLenum, GLuint);
static void		(APIENTRY *pglRenderbufferStorage) (GLenum, GLenum, GLsizei, GLsizei);
static void		(APIENTRY *pglRenderbufferStorageMultisample) (GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void		(APIENTRY *pglGetMultisamplefv) (GLenum, GLuint, GLfloat *);					// GL 3.2 (optional)
static void		(APIENTRY *pglFramebufferParameteri) (GLenum, GLenum, GLint);				// GL 4.3 (optional)
static void		(APIENTRY *pglFramebufferSampleLocationsfv) (GLenum, GLuint, GLsizei, const GLfloat *);	// ARB / NV_sample_locations (optional)

static void POST_Unit (int unit, GLuint tex);
static void POST_UnitsDone (void);

static cvar_t	*r_post, *r_post_frame, *r_post_resolve, *r_bloom, *r_bloom_strength, *r_bloom_threshold, *r_bloom_radius, *r_bloom_emissive;

// the accepted values (a refused cvar value keeps these: post_CheckCvar)
static float	pv_post = 1, pv_frame = 0, pv_resolve = 1, pv_bloom = 1, pv_strength = 1, pv_threshold = 0.65f, pv_radius = 4, pv_emissive = 1;

static struct
{
	int		state;					// 0 not tried, 1 entry points found, -1 not available (said once)
	int		failed;					// creation or a program failed: today's path until vid_restart (said once)
	int		ztrick_said;
	int		half_float;				// RGBA16F bloom levels
	int		skip_decode;			// EXT_texture_sRGB_decode: an sRGB texture can be read as its stored bytes
	int		srgb;					// the scene is resolved gamma-correctly (sRGB storage, resolved with FRAMEBUFFER_SRGB)
	int		located;				// the frame's sample locations were set to the window's (ARB / NV_sample_locations)
	int		max_samples, max_rb;
	// the scene (window-sized)
	GLuint	fbo, rb_color, rb_depth;	// rb_color only when multisampled
	GLuint	tex;					// the resolved (or directly drawn) scene, RGBA8, nearest
	GLuint	rfbo;					// resolve target (multisampled only)
	int		w, h, samples, resolve;
	int		mode;					// 0: the view is drawn into the window and copied out (rfbo / tex); 1: drawn into fbo (r_post_frame)
	// bloom levels (view-sized)
	GLuint	btex[POST_MAXLEVELS + 1], bfbo[POST_MAXLEVELS + 1];
	int		bw[POST_MAXLEVELS + 1], bh[POST_MAXLEVELS + 1];
	int		nlevels;				// levels allocated (1..POST_MAXLEVELS)
	GLuint	rdepth, bdepth;			// the emissive source's depth: full size on rfbo, half on bfbo[1] (made when first needed)
	int		emis_failed;
	int		emis_blit_checked;		// 1 once the first depth blit succeeded (avoids per-frame glGetError sync)
	int		vw, vh;					// the view size they were made for
	// programs
	int		prog_built, prog_ok;
	glprog_t	pre, down, up, comp, compb, compa;
	int		pre_src, pre_inv, pre_org, pre_thr;
	int		down_src, down_inv;
	int		up_src, up_inv, up_gain;
	int		comp_scene, comp_inv;
	int		compb_scene, compb_bloom, compb_inv, compb_view, compb_str;
	int		compa_bloom, compa_view, compa_str;
	glprog_t	emis;
	int		emis_col, emis_fogon;
	// this frame
	int		active;					// the view is being drawn into fbo
	int		bloom;					// and gets bloom
	float	strength, threshold, radius, emissive;
	int		vx, vy, vwid, vhei;		// the view rectangle in window pixels (GL: origin bottom left)
} post;

/*
=====================================================================================================================================
Cvars: refused when bad (a console line; the last accepted value is kept), as cl_demofov
=====================================================================================================================================
*/
static void post_CheckCvar (cvar_t *var, float lo, float hi, int integer, const char *what, float *good)
{
	char	*end;
	double	v;
	char	buf[32];

	if (!var->modified)
		return;
	var->modified = false;
	v = strtod (var->string, &end);
	while (*end == ' ')
		end++;
	if (end == var->string || *end || !(v >= lo && v <= hi) || (integer && v != (int)v))
	{
		ri.Con_Printf (PRINT_ALL, "%s \"%s\" rejected: %s; keeping %g\n", var->name, var->string, what, *good);
		Com_sprintf (buf, sizeof(buf), "%g", *good);
		ri.Cvar_Set (var->name, buf);
		var->modified = false;
		return;
	}
	*good = (float)v;
}

static void POST_CheckCvars (void)
{
	post_CheckCvar (r_post, 0, 2, 1, "0 (never), 1 (when an effect needs it) or 2 (always: the identity test)", &pv_post);
	post_CheckCvar (r_post_frame, 0, 1, 1, "0 (the view is drawn into the window; the bloom is added onto it) or 1 (into an offscreen frame, composited)", &pv_frame);
	post_CheckCvar (r_post_resolve, 0, 1, 1, "0 (average the samples as stored) or 1 (average in linear light, as NVIDIA's gamma-correct antialiasing)", &pv_resolve);
	post_CheckCvar (r_bloom, 0, 2, 1, "0 (off), 1 (where the map's overlay asks for it) or 2 (every map, with the r_bloom_* values)", &pv_bloom);
	post_CheckCvar (r_bloom_strength, 0, 4, 0, "a number from 0 to 4 (the share of the bright light spread as glow)", &pv_strength);
	post_CheckCvar (r_bloom_threshold, 0, 1, 0, "a number from 0 to 1 (the display value above which a pixel glows)", &pv_threshold);
	post_CheckCvar (r_bloom_radius, 0.5f, 25, 0, "a number from 0.5 to 25 (the glow's reach in % of the view height)", &pv_radius);
	post_CheckCvar (r_bloom_emissive, 0, 16, 0, "a number from 0 to 16 (the glow of an overlay's emissive surfaces per unit of emission)", &pv_emissive);
}

void POST_Register (void)
{
	r_post = ri.Cvar_Get ("r_post", "1", CVAR_ARCHIVE);
	r_post_frame = ri.Cvar_Get ("r_post_frame", "0", 0);
	r_post_resolve = ri.Cvar_Get ("r_post_resolve", "1", 0);
	r_bloom = ri.Cvar_Get ("r_bloom", "0", CVAR_ARCHIVE);
	r_bloom_strength = ri.Cvar_Get ("r_bloom_strength", "1", CVAR_ARCHIVE);
	r_bloom_threshold = ri.Cvar_Get ("r_bloom_threshold", "0.65", CVAR_ARCHIVE);
	r_bloom_radius = ri.Cvar_Get ("r_bloom_radius", "4", CVAR_ARCHIVE);
	r_bloom_emissive = ri.Cvar_Get ("r_bloom_emissive", "1", CVAR_ARCHIVE);
	r_post->modified = r_post_frame->modified = r_post_resolve->modified = r_bloom->modified = r_bloom_strength->modified = r_bloom_threshold->modified = r_bloom_radius->modified = r_bloom_emissive->modified = true;
	POST_CheckCvars ();
}

/*
=====================================================================================================================================
GL objects
=====================================================================================================================================
*/
static int POST_Entry (void)
{
	if (post.state)
		return post.state > 0;
	post.state = -1;
#define PLOAD(v, n)	(*(void **)&(v) = QGL_GetProcAddress (n))
	// each group is fetched only when the version or the extension has it (a stub for an unknown name is not NULL; qgl.h)
	pglGenFramebuffers = NULL;
	if (GLC_Version (3, 0) || GLC_Extension ("GL_ARB_framebuffer_object"))
	{
		PLOAD (pglGenFramebuffers, "glGenFramebuffers");
		PLOAD (pglDeleteFramebuffers, "glDeleteFramebuffers");
		PLOAD (pglBindFramebuffer, "glBindFramebuffer");
		PLOAD (pglFramebufferTexture2D, "glFramebufferTexture2D");
		PLOAD (pglFramebufferRenderbuffer, "glFramebufferRenderbuffer");
		PLOAD (pglCheckFramebufferStatus, "glCheckFramebufferStatus");
		PLOAD (pglBlitFramebuffer, "glBlitFramebuffer");
		PLOAD (pglGenRenderbuffers, "glGenRenderbuffers");
		PLOAD (pglDeleteRenderbuffers, "glDeleteRenderbuffers");
		PLOAD (pglBindRenderbuffer, "glBindRenderbuffer");
		PLOAD (pglRenderbufferStorage, "glRenderbufferStorage");
		PLOAD (pglRenderbufferStorageMultisample, "glRenderbufferStorageMultisample");
	}
	pglGetMultisamplefv = NULL;
	if (GLC_Version (3, 2) || GLC_Extension ("GL_ARB_texture_multisample"))
		PLOAD (pglGetMultisamplefv, "glGetMultisamplefv");
	pglFramebufferParameteri = NULL;
	if (GLC_Version (4, 3) || GLC_Extension ("GL_ARB_framebuffer_no_attachments"))
		PLOAD (pglFramebufferParameteri, "glFramebufferParameteri");
	pglFramebufferSampleLocationsfv = NULL;
	if (GLC_Extension ("GL_ARB_sample_locations"))
		PLOAD (pglFramebufferSampleLocationsfv, "glFramebufferSampleLocationsfvARB");
	if (!pglFramebufferSampleLocationsfv && GLC_Extension ("GL_NV_sample_locations"))
		PLOAD (pglFramebufferSampleLocationsfv, "glFramebufferSampleLocationsfvNV");
#undef PLOAD
	if (!pglGenFramebuffers || !pglDeleteFramebuffers || !pglBindFramebuffer || !pglFramebufferTexture2D || !pglFramebufferRenderbuffer
		|| !pglCheckFramebufferStatus || !pglBlitFramebuffer || !pglGenRenderbuffers || !pglDeleteRenderbuffers || !pglBindRenderbuffer
		|| !pglRenderbufferStorage || !pglRenderbufferStorageMultisample || !GLC_OkForGpuPath () || !qglSelectTextureSGIS)
	{
		ri.Con_Printf (PRINT_ALL, "post effects: no framebuffer objects (OpenGL 3.0 / ARB_framebuffer_object) or no GPU path: bloom off, "
			"the frame is drawn as before\n");
		return 0;
	}
	{
		GLint	v = 0;

		while (qglGetError () != GL_NO_ERROR)
			;
		qglGetIntegerv (PGL_MAX_SAMPLES, &v);
		post.max_samples = v > 0 ? v : 1;
		v = 0;
		qglGetIntegerv (PGL_MAX_RENDERBUFFER_SIZE, &v);
		post.max_rb = v > 0 ? v : 4096;
		while (qglGetError () != GL_NO_ERROR)
			;
	}
	// EXT_texture_sRGB_decode: tried on a scratch texture (the extension string a 1999 game sees may be cut short by the driver)
	{
		GLuint	t = 0;
		GLint	got = 0;

		while (qglGetError () != GL_NO_ERROR)
			;
		qglGenTextures (1, &t);
		POST_Unit (2, t);
		qglTexParameteri (GL_TEXTURE_2D, PGL_TEXTURE_SRGB_DECODE, PGL_SKIP_DECODE);
		qglGetTexParameteriv (GL_TEXTURE_2D, PGL_TEXTURE_SRGB_DECODE, &got);
		post.skip_decode = qglGetError () == GL_NO_ERROR && got == PGL_SKIP_DECODE;
		POST_UnitsDone ();
		qglDeleteTextures (1, &t);
	}
	post.half_float = glcaps.version_major >= 3 || (GLC_Extension ("GL_ARB_texture_float")
		&& GLC_Extension ("GL_ARB_half_float_pixel"));
	if (!post.half_float)
		ri.Con_Printf (PRINT_ALL, "post effects: no half-float textures: bloom levels are 8 bit (faint glow may band)\n");
	post.state = 1;
	return 1;
}

static void POST_FreeScene (void)
{
	if (post.fbo)
		pglDeleteFramebuffers (1, &post.fbo);
	if (post.rfbo)
		pglDeleteFramebuffers (1, &post.rfbo);
	if (post.rb_color)
		pglDeleteRenderbuffers (1, &post.rb_color);
	if (post.rb_depth)
		pglDeleteRenderbuffers (1, &post.rb_depth);
	if (post.tex)
		qglDeleteTextures (1, &post.tex);
	if (post.rdepth)
		pglDeleteRenderbuffers (1, &post.rdepth);
	post.fbo = post.rfbo = post.rb_color = post.rb_depth = post.tex = post.rdepth = 0;
	post.w = post.h = post.samples = 0;
	post.emis_blit_checked = 0;
}

static void POST_FreeLevels (void)
{
	int		i;

	for (i = 1; i <= POST_MAXLEVELS; i++)
	{
		if (post.bfbo[i])
			pglDeleteFramebuffers (1, &post.bfbo[i]);
		if (post.btex[i])
			qglDeleteTextures (1, &post.btex[i]);
		post.bfbo[i] = post.btex[i] = 0;
		post.bw[i] = post.bh[i] = 0;
	}
	if (post.bdepth)
		pglDeleteRenderbuffers (1, &post.bdepth);
	post.bdepth = 0;
	post.nlevels = 0;
	post.vw = post.vh = 0;
	post.emis_blit_checked = 0;
}

static void POST_TexParams (GLenum filter)
{
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, PGL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, PGL_CLAMP_TO_EDGE);
}

// texture work on unit 2, outside the engine's two-unit cache (as gl_rovl.c's relief); back to the cached unit afterwards
static void POST_Unit (int unit, GLuint tex)
{
	qglSelectTextureSGIS (GL_TEXTURE0_SGIS + unit);
	qglBindTexture (GL_TEXTURE_2D, tex);
}

static void POST_UnitsDone (void)
{
	POST_Unit (3, 0);
	POST_Unit (2, 0);
	qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
}

static int POST_Fail (const char *what, GLenum err)
{
	ri.Con_Printf (PRINT_ALL, "post effects: %s (GL error 0x%x): bloom off, the frame is drawn as before until vid_restart\n", what, err);
	post.failed = 1;
	pglBindFramebuffer (PGL_FRAMEBUFFER, 0);
	POST_UnitsDone ();
	POST_FreeScene ();
	POST_FreeLevels ();
	return 0;
}

// the window-sized scene frame, with the window's sample count
static int POST_Scene (void)
{
	int		s, samples;
	GLenum	err;

	s = GLS_DefaultSamples ();		// cached once per context (zero per-frame glGetIntegerv stall)
	samples = s > 1 ? s : 0;
	if (samples > post.max_samples)
		samples = post.max_samples;
	if (post.rfbo && post.w == vid.width && post.h == vid.height && post.samples == samples && post.mode == (int)pv_frame
		&& (post.mode == 0 || post.resolve == (int)pv_resolve))
		return 1;
	POST_FreeScene ();
	if (vid.width > post.max_rb || vid.height > post.max_rb)
		return POST_Fail ("the window is larger than the largest framebuffer", 0);
	if (pv_frame == 0)
	{
		// r_post_frame 0: the view stays in the window, drawn exactly as before; its rectangle is copied (resolved) into a texture
		// for the bloom, and the glow is added onto the window
		while (qglGetError () != GL_NO_ERROR)
			;
		qglGenTextures (1, &post.tex);
		POST_Unit (2, post.tex);
		qglTexImage2D (GL_TEXTURE_2D, 0, PGL_RGBA8, vid.width, vid.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		POST_TexParams (GL_NEAREST);
		POST_UnitsDone ();
		pglGenFramebuffers (1, &post.rfbo);
		pglBindFramebuffer (PGL_FRAMEBUFFER, post.rfbo);
		pglFramebufferTexture2D (PGL_FRAMEBUFFER, PGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, post.tex, 0);
		if ((err = qglGetError ()) != GL_NO_ERROR)
			return POST_Fail ("the copy of the view could not be made (out of memory?)", err);
		if (pglCheckFramebufferStatus (PGL_FRAMEBUFFER) != PGL_FRAMEBUFFER_COMPLETE)
			return POST_Fail ("the copy framebuffer is incomplete", 0);
		pglBindFramebuffer (PGL_FRAMEBUFFER, 0);
		post.w = vid.width;
		post.h = vid.height;
		post.samples = samples;
		post.mode = 0;
		post.srgb = post.located = 0;
		R_Printf (PRINT_DEVELOPER, "post effects: the view is drawn into the window (%d x %d%s) and copied out for the bloom, %.1f MB\n", post.w, post.h,
			samples ? ", multisampled" : "", (double)post.w * post.h * 4 / (1024.0 * 1024.0));
		return 1;
	}
	while (qglGetError () != GL_NO_ERROR)
		;
	qglGenTextures (1, &post.tex);
	POST_Unit (2, post.tex);
	// multisampled: stored as sRGB (written and blended as plain bytes: FRAMEBUFFER_SRGB stays off while the view is drawn) so the resolve can
	// average in linear light, as the driver's resolve of the window does (NVIDIA's gamma-correct antialiasing, measured); read back
	// as the stored bytes (sRGB decode skipped)
	post.srgb = samples && post.skip_decode && pv_resolve == 1;
	qglTexImage2D (GL_TEXTURE_2D, 0, post.srgb ? PGL_SRGB8_ALPHA8 : PGL_RGBA8, vid.width, vid.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	POST_TexParams (GL_NEAREST);
	if (post.srgb)
		qglTexParameteri (GL_TEXTURE_2D, PGL_TEXTURE_SRGB_DECODE, PGL_SKIP_DECODE);
	POST_UnitsDone ();
	pglGenFramebuffers (1, &post.fbo);
	pglGenRenderbuffers (1, &post.rb_depth);
	pglBindFramebuffer (PGL_FRAMEBUFFER, post.fbo);
	pglBindRenderbuffer (PGL_RENDERBUFFER, post.rb_depth);
	if (samples)
	{
		pglGenRenderbuffers (1, &post.rb_color);
		pglRenderbufferStorageMultisample (PGL_RENDERBUFFER, samples, PGL_DEPTH24_STENCIL8, vid.width, vid.height);
		pglBindRenderbuffer (PGL_RENDERBUFFER, post.rb_color);
		pglRenderbufferStorageMultisample (PGL_RENDERBUFFER, samples, post.srgb ? PGL_SRGB8_ALPHA8 : PGL_RGBA8, vid.width, vid.height);
		pglFramebufferRenderbuffer (PGL_FRAMEBUFFER, PGL_COLOR_ATTACHMENT0, PGL_RENDERBUFFER, post.rb_color);
		// the window's sample locations, read with the window bound, given to the frame: a renderbuffer's default pattern is the window's
		// mirrored in y (measured on an RTX 5070), so edges would be covered by other samples
		post.located = 0;
		if (pglGetMultisamplefv && pglFramebufferParameteri && pglFramebufferSampleLocationsfv && samples <= 32)
		{
			GLfloat	loc[64];
			int		k;

			pglBindFramebuffer (PGL_FRAMEBUFFER, 0);
			for (k = 0; k < samples; k++)
				pglGetMultisamplefv (PGL_SAMPLE_LOCATION, k, loc + 2 * k);
			pglBindFramebuffer (PGL_FRAMEBUFFER, post.fbo);
			if (qglGetError () == GL_NO_ERROR)
			{
				pglFramebufferParameteri (PGL_FRAMEBUFFER, PGL_PROGRAMMABLE_LOCATIONS, GL_TRUE);
				pglFramebufferSampleLocationsfv (PGL_FRAMEBUFFER, 0, samples, loc);
				post.located = qglGetError () == GL_NO_ERROR;
			}
		}
	}
	else
	{
		pglRenderbufferStorage (PGL_RENDERBUFFER, PGL_DEPTH24_STENCIL8, vid.width, vid.height);
		pglFramebufferTexture2D (PGL_FRAMEBUFFER, PGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, post.tex, 0);
	}
	pglFramebufferRenderbuffer (PGL_FRAMEBUFFER, PGL_DEPTH_STENCIL_ATTACHMENT, PGL_RENDERBUFFER, post.rb_depth);
	pglBindRenderbuffer (PGL_RENDERBUFFER, 0);
	if ((err = qglGetError ()) != GL_NO_ERROR)
		return POST_Fail ("the offscreen frame could not be made (out of memory?)", err);
	if (pglCheckFramebufferStatus (PGL_FRAMEBUFFER) != PGL_FRAMEBUFFER_COMPLETE)
		return POST_Fail ("the offscreen frame is incomplete", 0);
	// the resolve target (multisampled), or the frame itself again (single-sampled: tex is its colour; rfbo then only marks "made")
	pglGenFramebuffers (1, &post.rfbo);
	pglBindFramebuffer (PGL_FRAMEBUFFER, post.rfbo);
	pglFramebufferTexture2D (PGL_FRAMEBUFFER, PGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, post.tex, 0);
	if (pglCheckFramebufferStatus (PGL_FRAMEBUFFER) != PGL_FRAMEBUFFER_COMPLETE)
		return POST_Fail ("the resolve framebuffer is incomplete", 0);
	pglBindFramebuffer (PGL_FRAMEBUFFER, 0);
	post.w = vid.width;
	post.h = vid.height;
	post.samples = samples;
	post.mode = 1;
	post.resolve = (int)pv_resolve;
	R_Printf (PRINT_DEVELOPER, "post effects: offscreen frame %d x %d, %s, %.1f MB\n", post.w, post.h,
		samples ? (post.srgb ? (post.located ? "multisampled as the window (its sample locations), resolved in linear light (gamma-correct)"
			: "multisampled as the window (default sample locations), resolved in linear light (gamma-correct)")
			: (post.located ? "multisampled as the window (its sample locations), resolved linearly" : "multisampled as the window (default sample locations), resolved linearly"))
		: "single-sampled",
		(double)post.w * post.h * 4 * (samples ? 2 * samples + 1 : 2) / (1024.0 * 1024.0));
	return 1;
}

// the bloom levels for a view of vw x vh: level 1 is half size, each next one half again, as many as POST_MAXLEVELS allows down to 2 pixels
static int POST_Levels (int vw, int vh)
{
	int		i, w, h;
	GLenum	err;

	if (post.nlevels && post.vw == vw && post.vh == vh)
		return 1;
	POST_FreeLevels ();
	while (qglGetError () != GL_NO_ERROR)
		;
	w = vw;
	h = vh;
	for (i = 1; i <= POST_MAXLEVELS; i++)
	{
		w /= 2;
		h /= 2;
		if (w < 2 || h < 2)
			break;
		post.bw[i] = w;
		post.bh[i] = h;
		qglGenTextures (1, &post.btex[i]);
		POST_Unit (2, post.btex[i]);
		if (post.half_float)
			qglTexImage2D (GL_TEXTURE_2D, 0, PGL_RGBA16F, w, h, 0, GL_RGBA, PGL_HALF_FLOAT, NULL);
		else
			qglTexImage2D (GL_TEXTURE_2D, 0, PGL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		POST_TexParams (GL_LINEAR);
		pglGenFramebuffers (1, &post.bfbo[i]);
		pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[i]);
		pglFramebufferTexture2D (PGL_FRAMEBUFFER, PGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, post.btex[i], 0);
		if (pglCheckFramebufferStatus (PGL_FRAMEBUFFER) != PGL_FRAMEBUFFER_COMPLETE)
			return POST_Fail ("a bloom level framebuffer is incomplete", 0);
		post.nlevels = i;
	}
	POST_UnitsDone ();
	pglBindFramebuffer (PGL_FRAMEBUFFER, post.active ? post.fbo : 0);
	if ((err = qglGetError ()) != GL_NO_ERROR)
		return POST_Fail ("the bloom levels could not be made", err);
	if (!post.nlevels)
		return 0;
	post.vw = vw;
	post.vh = vh;
	return 1;
}

/*
=====================================================================================================================================
Programs (GLSL 1.20). Every pass draws one quad in clip space (no matrices); texel addresses come from gl_FragCoord.
=====================================================================================================================================
*/
static const char post_vs[] =
	"varying vec2 v_uv;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = vec4 (gl_Vertex.xy, 0.0, 1.0);\n"
	"\tv_uv = gl_MultiTexCoord0.xy;\n"
	"}\n";

// scene -> level 1: the mean of each 2 x 2 block of scene texels, each thresholded first (soft knee) on its largest channel
static const char post_pre_fs[] =
	"uniform sampler2D u_src;\n"
	"uniform float u_inv[2];\n"				// 1 / scene size
	"uniform float u_org[2];\n"				// the view's bottom-left texel in the scene
	"uniform float u_thr[2];\n"				// threshold, knee
	"vec3 pick (vec2 t)\n"
	"{\n"
	"\tvec3 c = texture2D (u_src, (t + 0.5) * vec2 (u_inv[0], u_inv[1])).rgb;\n"
	"\tfloat b = max (c.r, max (c.g, c.b));\n"
	"\tfloat s = clamp (b - u_thr[0] + u_thr[1], 0.0, 2.0 * u_thr[1]);\n"
	"\ts = s * s / (4.0 * u_thr[1] + 1e-5);\n"
	"\treturn c * (max (s, b - u_thr[0]) / max (b, 1e-5));\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec2 p = floor (gl_FragCoord.xy) * 2.0 + vec2 (u_org[0], u_org[1]);\n"
	"\tgl_FragColor = vec4 (0.25 * (pick (p) + pick (p + vec2 (1.0, 0.0)) + pick (p + vec2 (0.0, 1.0)) + pick (p + vec2 (1.0, 1.0))), 0.0);\n"
	"}\n";

// level i -> i + 1: the 13-tap filter of Jimenez 2014 (Call of Duty: Advanced Warfare)
static const char post_down_fs[] =
	"uniform sampler2D u_src;\n"
	"uniform float u_inv[2];\n"				// 1 / source size
	"varying vec2 v_uv;\n"
	"vec3 T (float x, float y)\n"
	"{\n"
	"\treturn texture2D (u_src, v_uv + vec2 (x, y) * vec2 (u_inv[0], u_inv[1])).rgb;\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec3 c = T (0.0, 0.0) * 0.125;\n"
	"\tc += (T (-2.0, 2.0) + T (2.0, 2.0) + T (-2.0, -2.0) + T (2.0, -2.0)) * 0.03125;\n"
	"\tc += (T (0.0, 2.0) + T (-2.0, 0.0) + T (2.0, 0.0) + T (0.0, -2.0)) * 0.0625;\n"
	"\tc += (T (-1.0, 1.0) + T (1.0, 1.0) + T (-1.0, -1.0) + T (1.0, -1.0)) * 0.125;\n"
	"\tgl_FragColor = vec4 (c, 0.0);\n"
	"}\n";

// level i + 1 -> added onto level i: a 3 x 3 tent, times the level's weight
static const char post_up_fs[] =
	"uniform sampler2D u_src;\n"
	"uniform float u_inv[2];\n"				// 1 / source size
	"uniform float u_gain;\n"
	"varying vec2 v_uv;\n"
	"vec3 T (float x, float y)\n"
	"{\n"
	"\treturn texture2D (u_src, v_uv + vec2 (x, y) * vec2 (u_inv[0], u_inv[1])).rgb;\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec3 c = T (0.0, 0.0) * 4.0;\n"
	"\tc += (T (-1.0, 0.0) + T (1.0, 0.0) + T (0.0, -1.0) + T (0.0, 1.0)) * 2.0;\n"
	"\tc += T (-1.0, -1.0) + T (1.0, -1.0) + T (-1.0, 1.0) + T (1.0, 1.0);\n"
	"\tgl_FragColor = vec4 (c * (u_gain / 16.0), 0.0);\n"
	"}\n";

// the composite into the window: the scene texel at this pixel (nearest, 1:1), plus the bloom (BLOOM)
static const char post_comp_fs[] =
	"uniform sampler2D u_scene;\n"
	"uniform float u_inv[2];\n"				// 1 / scene size
	"#if defined (BLOOM) || defined (ADD)\n"
	"uniform sampler2D u_bloom;\n"
	"uniform vec4 u_view;\n"			// the view rectangle: x, y, 1 / width, 1 / height (window pixels)
	"uniform float u_str;\n"			// strength / the sum of the level weights
	"#endif\n"
	"void main ()\n"
	"{\n"
	"#ifdef ADD\n"
	"\tgl_FragColor = vec4 (texture2D (u_bloom, (gl_FragCoord.xy - u_view.xy) * u_view.zw).rgb * u_str, 0.0);\n"
	"#else\n"
	"\tvec4 c = texture2D (u_scene, gl_FragCoord.xy * vec2 (u_inv[0], u_inv[1]));\n"
	"#ifdef BLOOM\n"
	"\tc.rgb += texture2D (u_bloom, (gl_FragCoord.xy - u_view.xy) * u_view.zw).rgb * u_str;\n"
	"#endif\n"
	"\tgl_FragColor = c;\n"
	"#endif\n"
	"}\n";

// the emissive source: an overlay's emissive surfaces drawn into level 1 with the scene's depth, their glow times the fog's transmittance
static const char post_emis_vs[] =
	"varying float v_fogz;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_fogz = abs ((gl_ModelViewMatrix * gl_Vertex).z);\n"
	"}\n";
static const char post_emis_fs[] =
	"varying float v_fogz;\n"
	"uniform float u_fogon;\n"
	"uniform vec3 u_col;\n"
	"void main ()\n"
	"{\n"
	"\tfloat g = mix (1.0, clamp (exp (-gl_Fog.density * v_fogz), 0.0, 1.0), u_fogon);\n"
	"\tgl_FragColor = vec4 (u_col * g, 0.0);\n"
	"}\n";

static int POST_Programs (void)
{
	if (post.prog_built)
		return post.prog_ok;
	post.prog_built = 1;
	post.prog_ok = GLP_Build (&post.pre, "post_bloom_prefilter", post_vs, post_pre_fs, NULL, NULL, 0)
		&& GLP_Build (&post.down, "post_bloom_down", post_vs, post_down_fs, NULL, NULL, 0)
		&& GLP_Build (&post.up, "post_bloom_up", post_vs, post_up_fs, NULL, NULL, 0)
		&& GLP_Build (&post.comp, "post_composite", post_vs, post_comp_fs, NULL, NULL, 0)
		&& GLP_Build (&post.compb, "post_composite_bloom", post_vs, post_comp_fs, "#define BLOOM\n", NULL, 0)
		&& GLP_Build (&post.compa, "post_bloom_add", post_vs, post_comp_fs, "#define ADD\n", NULL, 0)
		&& GLP_Build (&post.emis, "post_bloom_emissive", post_emis_vs, post_emis_fs, NULL, NULL, 0);
	if (!post.prog_ok)
	{
		ri.Con_Printf (PRINT_ALL, "post effects: a post program did not build (the log is above): bloom off, the frame is drawn as before\n");
		return 0;
	}
	post.pre_src = GLP_Uniform (&post.pre, "u_src");
	post.pre_inv = GLP_Uniform (&post.pre, "u_inv");
	post.pre_org = GLP_Uniform (&post.pre, "u_org");
	post.pre_thr = GLP_Uniform (&post.pre, "u_thr");
	post.down_src = GLP_Uniform (&post.down, "u_src");
	post.down_inv = GLP_Uniform (&post.down, "u_inv");
	post.up_src = GLP_Uniform (&post.up, "u_src");
	post.up_inv = GLP_Uniform (&post.up, "u_inv");
	post.up_gain = GLP_Uniform (&post.up, "u_gain");
	post.comp_scene = GLP_Uniform (&post.comp, "u_scene");
	post.comp_inv = GLP_Uniform (&post.comp, "u_inv");
	post.compb_scene = GLP_Uniform (&post.compb, "u_scene");
	post.compb_bloom = GLP_Uniform (&post.compb, "u_bloom");
	post.compb_inv = GLP_Uniform (&post.compb, "u_inv");
	post.compb_view = GLP_Uniform (&post.compb, "u_view");
	post.compb_str = GLP_Uniform (&post.compb, "u_str");
	post.compa_bloom = GLP_Uniform (&post.compa, "u_bloom");
	post.compa_view = GLP_Uniform (&post.compa, "u_view");
	post.compa_str = GLP_Uniform (&post.compa, "u_str");
	post.emis_col = GLP_Uniform (&post.emis, "u_col");
	post.emis_fogon = GLP_Uniform (&post.emis, "u_fogon");
	return 1;
}

static void POST_FullQuad (void)
{
	// clip space, so it covers the viewport whatever the matrices; texture (0,0) is the bottom left
	qglBegin (GL_QUADS);
	qglTexCoord2f (0, 0);
	qglVertex2f (-1, -1);
	qglTexCoord2f (1, 0);
	qglVertex2f (1, -1);
	qglTexCoord2f (1, 1);
	qglVertex2f (1, 1);
	qglTexCoord2f (0, 1);
	qglVertex2f (-1, 1);
	qglEnd ();
}

/*
=====================================================================================================================================
The frame
=====================================================================================================================================
*/

static float	post_emis_scale;

static void POST_EmisColor (const float *rgb)
{
	float	c[3];

	c[0] = rgb[0] * post_emis_scale;
	c[1] = rgb[1] * post_emis_scale;
	c[2] = rgb[2] * post_emis_scale;
	GLP_Set3fv (&post.emis, post.emis_col, c);
}

/*
The emissive source: the scene's depth copied (resolved) out of the frame it was drawn into, scaled to level 1, and the overlay's
visible emissive surfaces drawn into level 1 on top of the thresholded scene, depth-tested, added. The bulb's glow then follows its emission
(KHR_materials_emissive_strength), not its display value, which the fog and the 8-bit frame cap below the threshold.
*/
static void POST_Emissive (GLuint src)
{
	GLenum	err;
	GLboolean	dm = GL_TRUE;
	int		x0 = post.vx, y0 = post.vy;

	if (post.emissive <= 0 || post.emis_failed || !OVL_HasEmissive ())
		return;
	if (!post.rdepth || !post.bdepth)
	{
		while (qglGetError () != GL_NO_ERROR)
			;
		if (!post.rdepth)
		{
			pglGenRenderbuffers (1, &post.rdepth);
			pglBindRenderbuffer (PGL_RENDERBUFFER, post.rdepth);
			pglRenderbufferStorage (PGL_RENDERBUFFER, PGL_DEPTH24_STENCIL8, post.w, post.h);
			pglBindFramebuffer (PGL_FRAMEBUFFER, post.rfbo);
			pglFramebufferRenderbuffer (PGL_FRAMEBUFFER, PGL_DEPTH_ATTACHMENT, PGL_RENDERBUFFER, post.rdepth);
		}
		if (!post.bdepth)
		{
			pglGenRenderbuffers (1, &post.bdepth);
			pglBindRenderbuffer (PGL_RENDERBUFFER, post.bdepth);
			pglRenderbufferStorage (PGL_RENDERBUFFER, PGL_DEPTH24_STENCIL8, post.bw[1], post.bh[1]);
			pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[1]);
			pglFramebufferRenderbuffer (PGL_FRAMEBUFFER, PGL_DEPTH_ATTACHMENT, PGL_RENDERBUFFER, post.bdepth);
		}
		pglBindRenderbuffer (PGL_RENDERBUFFER, 0);
		err = qglGetError ();
		if (err != GL_NO_ERROR || pglCheckFramebufferStatus (PGL_FRAMEBUFFER) != PGL_FRAMEBUFFER_COMPLETE)
		{
			ri.Con_Printf (PRINT_ALL, "post effects: the emissive glow's depth could not be made (GL error 0x%x): bulbs glow by their display value only\n", err);
			post.emis_failed = 1;
			return;
		}
	}
	if (!post.emis_blit_checked)
	{
		while (qglGetError () != GL_NO_ERROR)
			;
	}
	pglBindFramebuffer (PGL_READ_FRAMEBUFFER, src);
	pglBindFramebuffer (PGL_DRAW_FRAMEBUFFER, post.rfbo);
	pglBlitFramebuffer (x0, y0, x0 + post.vwid, y0 + post.vhei, x0, y0, x0 + post.vwid, y0 + post.vhei, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	pglBindFramebuffer (PGL_READ_FRAMEBUFFER, post.rfbo);
	pglBindFramebuffer (PGL_DRAW_FRAMEBUFFER, post.bfbo[1]);
	pglBlitFramebuffer (x0, y0, x0 + post.vwid, y0 + post.vhei, 0, 0, post.bw[1], post.bh[1], GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	if (!post.emis_blit_checked)
	{
		if ((err = qglGetError ()) != GL_NO_ERROR)
		{
			ri.Con_Printf (PRINT_ALL, "post effects: the scene's depth could not be copied (GL error 0x%x): bulbs glow by their display value only\n", err);
			post.emis_failed = 1;
			pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[1]);
			return;
		}
		post.emis_blit_checked = 1;
	}
	pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[1]);
	R_SetupGL ();							// the view's projection and modelview (R_Flash left 2D ones); its viewport is replaced
	qglViewport (0, 0, post.bw[1], post.bh[1]);
	dm = GLS_DepthMask ();
	qglDisable (GL_CULL_FACE);
	qglEnable (GL_DEPTH_TEST);
	qglDepthFunc (GL_LEQUAL);
	qglDepthMask (GL_FALSE);
	qglEnable (GL_POLYGON_OFFSET_FILL);
	qglPolygonOffset (-1, -8);				// the half-size depth is the nearest texel's: the surface itself must pass
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_ONE, GL_ONE);
	GLP_Use (&post.emis);
	GLP_Set1f (&post.emis, post.emis_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	post_emis_scale = post.emissive;
	OVL_DrawEmissive (POST_EmisColor);
	qglDisable (GL_BLEND);
	qglDisable (GL_POLYGON_OFFSET_FILL);
	qglDepthMask (dm);
	qglDisable (GL_DEPTH_TEST);
	qglMatrixMode (GL_MODELVIEW);
}

// what this frame's bloom is: r_bloom 2 the cvars, 1 the map's overlay (asset.extras.kingpin.bloom), 0 none
static int POST_BloomWanted (void)
{
	float	v[4];

	if (pv_bloom == 2)
	{
		post.strength = pv_strength;
		post.threshold = pv_threshold;
		post.radius = pv_radius;
		post.emissive = pv_emissive;
	}
	else if (pv_bloom == 1)
	{
		v[0] = pv_strength;
		v[1] = pv_threshold;
		v[2] = pv_radius;
		v[3] = pv_emissive;
		if (!OVL_Bloom (v))
			return 0;
		post.strength = v[0];
		post.threshold = v[1];
		post.radius = v[2];
		post.emissive = v[3];
	}
	else
		return 0;
	return post.strength > 0;
}

unsigned int POST_SceneFramebuffer (void)
{
	return post.active && post.mode == 1 ? post.fbo : GL_VR_CurrentFBO ();
}

/*
POST_Begin (R_RenderView, before anything of the view is drawn): decides whether this view goes through the offscreen frame and binds it.
*/
void POST_Begin (void)
{
	int		need;

	post.active = post.bloom = 0;
	if (GL_VR_EyeActive () || GL_VR_UIActive ())
		return;
	if (!r_post)
		return;
	POST_CheckCvars ();
	if (pv_post == 0 || post.failed)
		return;
	if (!r_worldmodel || (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA)) || r_newrefdef.width <= 0 || r_newrefdef.height <= 0)
		return;
	if (gl_state.stereo_enabled)
		return;
	post.bloom = POST_BloomWanted ();
	need = post.bloom || pv_post == 2;
	if (!need)
		return;
	if (gl_ztrick->value)
	{
		if (!post.ztrick_said)
			ri.Con_Printf (PRINT_ALL, "post effects: off while gl_ztrick is set\n");
		post.ztrick_said = 1;
		post.bloom = 0;
		return;
	}
	if (!POST_Entry () || !POST_Programs () || !POST_Scene ())
	{
		post.bloom = 0;
		return;
	}
	post.vx = r_newrefdef.x;
	post.vwid = r_newrefdef.width;
	post.vhei = r_newrefdef.height;
	post.vy = vid.height - r_newrefdef.y - r_newrefdef.height;
	if (post.vx < 0 || post.vy < 0 || post.vx + post.vwid > post.w || post.vy + post.vhei > post.h)
	{
		post.bloom = 0;
		return;
	}
	if (post.bloom && !POST_Levels (post.vwid, post.vhei))
	{
		post.bloom = 0;
		if (post.failed || pv_post != 2)
			return;
	}
	post.active = 1;
	if (post.mode == 0)
		return;					// the window stays the target
	pglBindFramebuffer (PGL_FRAMEBUFFER, post.fbo);
	// the window got R_Clear in R_BeginFrame (gl_ztrick is off here): the same for this frame
	{
		GLboolean	dm = GLS_DepthMask ();

		if (!dm)
			qglDepthMask (GL_TRUE);
		qglClear (gl_clear->value ? (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) : (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
		if (!dm)
			qglDepthMask (GL_FALSE);
	}
}

/*
POST_End (R_RenderView, after R_Flash): resolve, bloom, and the composite into the window's view rectangle. Leaves the window bound, no program, the
blend function as it found it; R_SetGL2D follows.
*/
void POST_End (void)
{
	GLenum	sb, db;
	float	inv[2], v4[4];
	int		i, n, x0, y0;
	float	reach, lv, frac, wsum = 1;

	if (!post.active)
		return;
	post.active = 0;
	x0 = post.vx;
	y0 = post.vy;
	if (post.mode == 0)
	{
		// the view's rectangle out of the window (resolved when the window is multisampled)
		pglBindFramebuffer (PGL_READ_FRAMEBUFFER, 0);
		pglBindFramebuffer (PGL_DRAW_FRAMEBUFFER, post.rfbo);
		pglBlitFramebuffer (x0, y0, x0 + post.vwid, y0 + post.vhei, x0, y0, x0 + post.vwid, y0 + post.vhei, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	}
	else if (post.samples)
	{
		pglBindFramebuffer (PGL_READ_FRAMEBUFFER, post.fbo);
		pglBindFramebuffer (PGL_DRAW_FRAMEBUFFER, post.rfbo);
		if (post.srgb)
			qglEnable (PGL_FRAMEBUFFER_SRGB);
		pglBlitFramebuffer (x0, y0, x0 + post.vwid, y0 + post.vhei, x0, y0, x0 + post.vwid, y0 + post.vhei, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		if (post.srgb)
			qglDisable (PGL_FRAMEBUFFER_SRGB);
	}
	GLS_BlendFunc (&sb, &db);
	qglDisable (GL_DEPTH_TEST);
	qglDisable (GL_CULL_FACE);
	qglDisable (GL_BLEND);
	qglDisable (GL_ALPHA_TEST);
	qglDisable (GL_SCISSOR_TEST);
	qglColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	inv[0] = 1.0f / post.w;
	inv[1] = 1.0f / post.h;

	if (post.bloom)
	{
		// levels used: the reach in pixels of the view height, N = log2 (reach) - 1, the deepest weighted by the fraction
		reach = post.radius * 0.01f * post.vhei;
		lv = (float)(log (reach > 2 ? reach : 2) / log (2.0)) - 1;
		if (lv < 1)
			lv = 1;
		if (lv > post.nlevels)
			lv = (float)post.nlevels;
		n = (int)ceil (lv);
		frac = lv - (n - 1);			// weight of level n (1 when lv is a whole number)
		if (n < 1)
			n = 1;
		wsum = (n - 1) + frac;
		if (n == 1)
			wsum = 1;

		// 1: the prefilter, scene -> level 1
		pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[1]);
		qglViewport (0, 0, post.bw[1], post.bh[1]);
		GLP_Use (&post.pre);
		GLP_Set1i (&post.pre, post.pre_src, 2);
		GLP_Set1fv (&post.pre, post.pre_inv, 2, inv);
		v4[0] = (float)x0;
		v4[1] = (float)y0;
		GLP_Set1fv (&post.pre, post.pre_org, 2, v4);
		v4[0] = post.threshold;
		v4[1] = POST_KNEE;
		GLP_Set1fv (&post.pre, post.pre_thr, 2, v4);
		POST_Unit (2, post.tex);
		POST_FullQuad ();
		POST_Emissive (post.mode == 1 ? post.fbo : 0);

		// 2: down the chain
		GLP_Use (&post.down);
		GLP_Set1i (&post.down, post.down_src, 2);
		for (i = 1; i < n; i++)
		{
			pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[i + 1]);
			qglViewport (0, 0, post.bw[i + 1], post.bh[i + 1]);
			v4[0] = 1.0f / post.bw[i];
			v4[1] = 1.0f / post.bh[i];
			GLP_Set1fv (&post.down, post.down_inv, 2, v4);
			POST_Unit (2, post.btex[i]);
			POST_FullQuad ();
		}

		// 3: up the chain, each level added onto the one above (the deepest with its fractional weight)
		if (n > 1)
		{
			qglEnable (GL_BLEND);
			qglBlendFunc (GL_ONE, GL_ONE);
			GLP_Use (&post.up);
			GLP_Set1i (&post.up, post.up_src, 2);
			for (i = n - 1; i >= 1; i--)
			{
				pglBindFramebuffer (PGL_FRAMEBUFFER, post.bfbo[i]);
				qglViewport (0, 0, post.bw[i], post.bh[i]);
				v4[0] = 1.0f / post.bw[i + 1];
				v4[1] = 1.0f / post.bh[i + 1];
				GLP_Set1fv (&post.up, post.up_inv, 2, v4);
				GLP_Set1f (&post.up, post.up_gain, i == n - 1 ? frac : 1.0f);
				POST_Unit (2, post.btex[i + 1]);
				POST_FullQuad ();
			}
			qglDisable (GL_BLEND);
		}
	}

	// 4: the composite into the window's view rectangle
	pglBindFramebuffer (PGL_FRAMEBUFFER, 0);
	qglViewport (x0, y0, post.vwid, post.vhei);
	v4[0] = (float)x0;
	v4[1] = (float)y0;
	v4[2] = 1.0f / post.vwid;
	v4[3] = 1.0f / post.vhei;
	if (post.mode == 0)
	{
		// the window holds the view as drawn: only the glow is added (where it is 0 the pixel is not changed)
		if (post.bloom)
		{
			qglEnable (GL_BLEND);
			qglBlendFunc (GL_ONE, GL_ONE);
			GLP_Use (&post.compa);
			GLP_Set1i (&post.compa, post.compa_bloom, 3);
			GLP_Set4fv (&post.compa, post.compa_view, v4);
			GLP_Set1f (&post.compa, post.compa_str, post.strength / wsum);
			POST_Unit (3, post.btex[1]);
			POST_FullQuad ();
			qglDisable (GL_BLEND);
		}
	}
	else if (post.bloom)
	{
		GLP_Use (&post.compb);
		GLP_Set1i (&post.compb, post.compb_scene, 2);
		GLP_Set1i (&post.compb, post.compb_bloom, 3);
		GLP_Set1fv (&post.compb, post.compb_inv, 2, inv);
		GLP_Set4fv (&post.compb, post.compb_view, v4);
		GLP_Set1f (&post.compb, post.compb_str, post.strength / wsum);
		POST_Unit (3, post.btex[1]);
	}
	else
	{
		GLP_Use (&post.comp);
		GLP_Set1i (&post.comp, post.comp_scene, 2);
		GLP_Set1fv (&post.comp, post.comp_inv, 2, inv);
	}
	if (post.mode == 1)
	{
		POST_Unit (2, post.tex);
		POST_FullQuad ();
	}

	GLP_Use (NULL);
	POST_UnitsDone ();
	qglBlendFunc (sb, db);
}

/*
POST_Shutdown (R_Shutdown, the context still current): the GL objects go; the programs are deleted by GLP_FreeAll (GLC_Shutdown), here forgotten.
*/
void POST_Shutdown (void)
{
	Draw_Shutdown ();
	if (post.state > 0)
	{
		POST_FreeScene ();
		POST_FreeLevels ();
	}
	memset (&post, 0, sizeof(post));
}
