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
 * gl_glstate.c: the GL state the renderer used to read back with glGet* on per-frame paths, tracked on the CPU instead.
 *
 * A glGet* makes a threaded driver finish the work it has queued (the lag trace found 68-100 ms stalls inside
 * glGetFloatv (GL_MODELVIEW_MATRIX) in R_SetupGL). The qgl entry points of the matrix calls, glBlendFunc, glEnable /
 * glDisable, glFogfv, glDepthMask, glCullFace, glDepthFunc, glClearColor, glShadeModel, and glTexEnv* are wrapped once
 * after QGL_Init (and again after GLimp_EnableLogging swaps the pointers): every call still goes to GL, and a copy of
 * the state is kept here. Cached glGetBooleanv / glGetIntegerv / glGetFloatv / glIsEnabled queries are answered directly
 * from CPU memory with zero driver synchronization. Also provides a low-overhead pre-barrier flush hook so gl_draw.c's
 * 2D quad batcher automatically flushes before any external GL state/draw/matrix/swap transition.
 */
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_vr.h"

#ifndef GL_SAMPLES
#define GL_SAMPLES		0x80A9
#endif

#define GLS_DEPTH			32
#define GLS_ATTRIB_DEPTH	8

typedef struct {
	GLbitfield	mask;
	GLenum		bsrc, bdst;
	GLboolean	depth_mask;
	GLenum		cull_mode, depth_func, shade_model;
	int			fog, cull_face, alpha_test, blend;
	int			tex2d[2];
	GLenum		texenv[2];
	float		fogcolor[4];
	float		clear_color[4];
} gls_attrib_t;

static float	gls_stack[3][GLS_DEPTH][16];	// modelview, projection, texture
static int		gls_sp[3];
static int		gls_mode;					// 0 modelview, 1 projection, 2 texture
static GLenum	gls_bsrc = GL_ONE, gls_bdst = GL_ZERO;
static int		gls_fog;
static float	gls_fogcolor[4];

static GLboolean	gls_depth_mask = GL_TRUE;
static int			gls_cull_face;
static GLenum		gls_cull_mode = GL_BACK;
static GLenum		gls_depth_func = GL_LESS;
static int			gls_alpha_test;
static int			gls_blend;
static int			gls_tex2d[2];
static GLenum		gls_texenv[2] = { GL_MODULATE, GL_MODULATE };
static GLenum		gls_shade_model = GL_SMOOTH;
static float		gls_clear_color[4];
static int			gls_default_samples = -1;

static gls_attrib_t	gls_attrib_stack[GLS_ATTRIB_DEPTH];
static int			gls_attrib_sp;

static void (*gls_flush_cb) (int external_barrier);
static int			gls_in_flush;

static void (APIENTRY *o_MatrixMode) (GLenum);
static void (APIENTRY *o_LoadIdentity) (void);
static void (APIENTRY *o_LoadMatrixf) (const GLfloat *);
static void (APIENTRY *o_LoadMatrixd) (const GLdouble *);
static void (APIENTRY *o_MultMatrixf) (const GLfloat *);
static void (APIENTRY *o_MultMatrixd) (const GLdouble *);
static void (APIENTRY *o_PushMatrix) (void);
static void (APIENTRY *o_PopMatrix) (void);
static void (APIENTRY *o_Translatef) (GLfloat, GLfloat, GLfloat);
static void (APIENTRY *o_Translated) (GLdouble, GLdouble, GLdouble);
static void (APIENTRY *o_Rotatef) (GLfloat, GLfloat, GLfloat, GLfloat);
static void (APIENTRY *o_Rotated) (GLdouble, GLdouble, GLdouble, GLdouble);
static void (APIENTRY *o_Scalef) (GLfloat, GLfloat, GLfloat);
static void (APIENTRY *o_Scaled) (GLdouble, GLdouble, GLdouble);
static void (APIENTRY *o_Frustum) (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
static void (APIENTRY *o_Ortho) (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
static void (APIENTRY *o_BlendFunc) (GLenum, GLenum);
static void (APIENTRY *o_Enable) (GLenum);
static void (APIENTRY *o_Disable) (GLenum);
static void (APIENTRY *o_Fogfv) (GLenum, const GLfloat *);
static void (APIENTRY *o_DepthMask) (GLboolean);
static void (APIENTRY *o_CullFace) (GLenum);
static void (APIENTRY *o_DepthFunc) (GLenum);
static void (APIENTRY *o_ClearColor) (GLclampf, GLclampf, GLclampf, GLclampf);
static void (APIENTRY *o_PushAttrib) (GLbitfield);
static void (APIENTRY *o_PopAttrib) (void);
static void (APIENTRY *o_GetBooleanv) (GLenum, GLboolean *);
static void (APIENTRY *o_GetIntegerv) (GLenum, GLint *);
static void (APIENTRY *o_GetFloatv) (GLenum, GLfloat *);
static GLboolean (APIENTRY *o_IsEnabled) (GLenum);

// 2D batch pre-barrier wrappers
static void (APIENTRY *o_Viewport) (GLint, GLint, GLsizei, GLsizei);
static void (APIENTRY *o_Scissor) (GLint, GLint, GLsizei, GLsizei);
static void (APIENTRY *o_Clear) (GLbitfield);
static void (APIENTRY *o_DrawBuffer) (GLenum);
static void (APIENTRY *o_ReadPixels) (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
static void (APIENTRY *o_Finish) (void);
static void (APIENTRY *o_Flush) (void);
static void (APIENTRY *o_Begin) (GLenum);
static void (APIENTRY *o_DrawArrays) (GLenum, GLint, GLsizei);
static void (APIENTRY *o_DrawElements) (GLenum, GLsizei, GLenum, const GLvoid *);
static void (APIENTRY *o_AlphaFunc) (GLenum, GLclampf);
static void (APIENTRY *o_ColorMask) (GLboolean, GLboolean, GLboolean, GLboolean);
static void (APIENTRY *o_ShadeModel) (GLenum);
static void (APIENTRY *o_BindTexture) (GLenum, GLuint);
static void (APIENTRY *o_TexEnvf) (GLenum, GLenum, GLfloat);
static void (APIENTRY *o_TexEnvi) (GLenum, GLenum, GLint);
static void (APIENTRY *o_TexImage2D) (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
static void (APIENTRY *o_TexSubImage2D) (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
static void (APIENTRY *o_DeleteTextures) (GLsizei, const GLuint *);
static void (APIENTRY *o_Color3f) (GLfloat, GLfloat, GLfloat);
static void (APIENTRY *o_Color3fv) (const GLfloat *);
static void (APIENTRY *o_Color4f) (GLfloat, GLfloat, GLfloat, GLfloat);
static void (APIENTRY *o_Color4fv) (const GLfloat *);
static void (APIENTRY *o_Color4ubv) (const GLubyte *);

static void GLS_FlushImpl (int external_barrier)
{
	void (*fn) (int);

	if (!gls_flush_cb || gls_in_flush)
		return;
	fn = gls_flush_cb;
	gls_flush_cb = NULL;
	gls_in_flush = 1;
	fn (external_barrier);
	gls_in_flush = 0;
}

void GLS_SetPendingFlush (void (*fn) (int external_barrier))
{
	gls_flush_cb = fn;
}

void GLS_FlushPending (void)
{
	GLS_FlushImpl (1);
}

void GLS_FlushPendingInternal (void)
{
	GLS_FlushImpl (0);
}

#define GLS_BARRIER()	do { if (gls_flush_cb && !gls_in_flush) GLS_FlushImpl (1); } while (0)

static float *Cur (void)
{
	return gls_stack[gls_mode][gls_sp[gls_mode]];
}

static void Ident (float *m)
{
	int		i;

	for (i = 0; i < 16; i++)
		m[i] = (i % 5) == 0 ? 1.0f : 0.0f;
}

// m = m * b (column-major, as GL)
void GLS_Mul (float *m, const double *b)
{
	double	r[16];
	int		i, j, k;

	for (j = 0; j < 4; j++)
		for (i = 0; i < 4; i++)
		{
			double	s = 0;

			for (k = 0; k < 4; k++)
				s += (double)m[k * 4 + i] * b[j * 4 + k];
			r[j * 4 + i] = s;
		}
	for (i = 0; i < 16; i++)
		m[i] = (float)r[i];
}

static void SinCosDeg (double deg, double *s, double *c)
{
	double	q = fmod (deg, 360.0);

	if (q < 0)
		q += 360.0;
	// exact values at the quarter turns (the view set-up rotates by -90 and 90 every frame)
	if (q == 0)			{ *s = 0;	*c = 1; }
	else if (q == 90)	{ *s = 1;	*c = 0; }
	else if (q == 180)	{ *s = 0;	*c = -1; }
	else if (q == 270)	{ *s = -1;	*c = 0; }
	else
	{
		*s = sin (deg * (M_PI / 180.0));
		*c = cos (deg * (M_PI / 180.0));
	}
}

void GLS_Rotate (float *m, double angle, double x, double y, double z)
{
	double	b[16], s, c, l = sqrt (x * x + y * y + z * z), t;

	if (l <= 0)
		return;
	x /= l; y /= l; z /= l;
	SinCosDeg (angle, &s, &c);
	t = 1 - c;
	b[0] = x * x * t + c;		b[4] = x * y * t - z * s;	b[8] = x * z * t + y * s;	b[12] = 0;
	b[1] = y * x * t + z * s;	b[5] = y * y * t + c;		b[9] = y * z * t - x * s;	b[13] = 0;
	b[2] = x * z * t - y * s;	b[6] = y * z * t + x * s;	b[10] = z * z * t + c;		b[14] = 0;
	b[3] = 0;					b[7] = 0;					b[11] = 0;					b[15] = 1;
	GLS_Mul (m, b);
}

void GLS_Translate (float *m, double x, double y, double z)
{
	double	b[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };

	b[12] = x; b[13] = y; b[14] = z;
	GLS_Mul (m, b);
}

static void Scale (float *m, double x, double y, double z)
{
	double	b[16] = { 0 };

	b[0] = x; b[5] = y; b[10] = z; b[15] = 1;
	GLS_Mul (m, b);
}

void GLS_FrustumMatrix (double *b, double l, double r, double bo, double t, double n, double f)
{
	memset (b, 0, 16 * sizeof (double));
	b[0] = 2 * n / (r - l);
	b[5] = 2 * n / (t - bo);
	b[8] = (r + l) / (r - l);
	b[9] = (t + bo) / (t - bo);
	b[10] = -(f + n) / (f - n);
	b[11] = -1;
	b[14] = -2 * f * n / (f - n);
}

static void APIENTRY w_MatrixMode (GLenum m)
{
	GLS_BARRIER ();
	gls_mode = m == GL_PROJECTION ? 1 : m == GL_TEXTURE ? 2 : 0;
	o_MatrixMode (m);
}

static void APIENTRY w_LoadIdentity (void)
{
	GLS_BARRIER ();
	Ident (Cur ());
	o_LoadIdentity ();
}

static void APIENTRY w_LoadMatrixf (const GLfloat *a)
{
	GLS_BARRIER ();
	memcpy (Cur (), a, 16 * sizeof (float));
	o_LoadMatrixf (a);
}

static void APIENTRY w_LoadMatrixd (const GLdouble *a)
{
	int		i;

	GLS_BARRIER ();
	for (i = 0; i < 16; i++)
		Cur ()[i] = (float)a[i];
	o_LoadMatrixd (a);
}

static void APIENTRY w_MultMatrixf (const GLfloat *a)
{
	double	b[16];
	int		i;

	GLS_BARRIER ();
	for (i = 0; i < 16; i++)
		b[i] = a[i];
	GLS_Mul (Cur (), b);
	o_MultMatrixf (a);
}

static void APIENTRY w_MultMatrixd (const GLdouble *a)
{
	GLS_BARRIER ();
	GLS_Mul (Cur (), a);
	o_MultMatrixd (a);
}

static void APIENTRY w_PushMatrix (void)
{
	GLS_BARRIER ();
	if (gls_sp[gls_mode] < GLS_DEPTH - 1)
	{
		memcpy (gls_stack[gls_mode][gls_sp[gls_mode] + 1], Cur (), 16 * sizeof (float));
		gls_sp[gls_mode]++;
	}
	o_PushMatrix ();
}

static void APIENTRY w_PopMatrix (void)
{
	GLS_BARRIER ();
	if (gls_sp[gls_mode] > 0)
		gls_sp[gls_mode]--;
	o_PopMatrix ();
}

static void APIENTRY w_Translatef (GLfloat x, GLfloat y, GLfloat z)		{ GLS_BARRIER (); GLS_Translate (Cur (), x, y, z); o_Translatef (x, y, z); }
static void APIENTRY w_Translated (GLdouble x, GLdouble y, GLdouble z)	{ GLS_BARRIER (); GLS_Translate (Cur (), x, y, z); o_Translated (x, y, z); }
static void APIENTRY w_Rotatef (GLfloat a, GLfloat x, GLfloat y, GLfloat z)		{ GLS_BARRIER (); GLS_Rotate (Cur (), a, x, y, z); o_Rotatef (a, x, y, z); }
static void APIENTRY w_Rotated (GLdouble a, GLdouble x, GLdouble y, GLdouble z)	{ GLS_BARRIER (); GLS_Rotate (Cur (), a, x, y, z); o_Rotated (a, x, y, z); }
static void APIENTRY w_Scalef (GLfloat x, GLfloat y, GLfloat z)			{ GLS_BARRIER (); Scale (Cur (), x, y, z); o_Scalef (x, y, z); }
static void APIENTRY w_Scaled (GLdouble x, GLdouble y, GLdouble z)		{ GLS_BARRIER (); Scale (Cur (), x, y, z); o_Scaled (x, y, z); }

static void APIENTRY w_Frustum (GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	double	m[16];

	GLS_BARRIER ();
	GLS_FrustumMatrix (m, l, r, b, t, n, f);
	GLS_Mul (Cur (), m);
	o_Frustum (l, r, b, t, n, f);
}

static void APIENTRY w_Ortho (GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	double	m[16] = { 0 };

	GLS_BARRIER ();
	m[0] = 2 / (r - l);
	m[5] = 2 / (t - b);
	m[10] = -2 / (f - n);
	m[12] = -(r + l) / (r - l);
	m[13] = -(t + b) / (t - b);
	m[14] = -(f + n) / (f - n);
	m[15] = 1;
	GLS_Mul (Cur (), m);
	o_Ortho (l, r, b, t, n, f);
}

static void APIENTRY w_BlendFunc (GLenum s, GLenum d)
{
	GLS_BARRIER ();
	gls_bsrc = s;
	gls_bdst = d;
	if (GL_VR_TryUIBlendFunc (s, d))
		return;
	o_BlendFunc (s, d);
}

static void APIENTRY w_Enable (GLenum c)
{
	GLS_BARRIER ();
	switch (c)
	{
	case GL_FOG:		gls_fog = 1; break;
	case GL_CULL_FACE:	gls_cull_face = 1; break;
	case GL_ALPHA_TEST:	gls_alpha_test = 1; break;
	case GL_BLEND:		gls_blend = 1; break;
	case GL_TEXTURE_2D:	gls_tex2d[gl_state.currenttmu ? 1 : 0] = 1; break;
	default: break;
	}
	o_Enable (c);
}

static void APIENTRY w_Disable (GLenum c)
{
	GLS_BARRIER ();
	switch (c)
	{
	case GL_FOG:		gls_fog = 0; break;
	case GL_CULL_FACE:	gls_cull_face = 0; break;
	case GL_ALPHA_TEST:	gls_alpha_test = 0; break;
	case GL_BLEND:		gls_blend = 0; break;
	case GL_TEXTURE_2D:	gls_tex2d[gl_state.currenttmu ? 1 : 0] = 0; break;
	default: break;
	}
	o_Disable (c);
}

static void APIENTRY w_Fogfv (GLenum p, const GLfloat *v)
{
	GLS_BARRIER ();
	if (p == GL_FOG_COLOR && v)
		memcpy (gls_fogcolor, v, sizeof (gls_fogcolor));
	o_Fogfv (p, v);
}

static void APIENTRY w_DepthMask (GLboolean flag)
{
	GLS_BARRIER ();
	gls_depth_mask = flag ? GL_TRUE : GL_FALSE;
	o_DepthMask (flag);
}

static void APIENTRY w_CullFace (GLenum mode)
{
	GLS_BARRIER ();
	gls_cull_mode = mode;
	o_CullFace (mode);
}

static void APIENTRY w_DepthFunc (GLenum func)
{
	GLS_BARRIER ();
	gls_depth_func = func;
	o_DepthFunc (func);
}

static void APIENTRY w_ClearColor (GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
	GLS_BARRIER ();
	gls_clear_color[0] = (float)r;
	gls_clear_color[1] = (float)g;
	gls_clear_color[2] = (float)b;
	gls_clear_color[3] = (float)a;
	o_ClearColor (r, g, b, a);
}

static void APIENTRY w_PushAttrib (GLbitfield mask)
{
	GLS_BARRIER ();
	if (gls_attrib_sp < GLS_ATTRIB_DEPTH)
	{
		gls_attrib_t *s = &gls_attrib_stack[gls_attrib_sp++];
		s->mask = mask;
		s->bsrc = gls_bsrc;
		s->bdst = gls_bdst;
		s->depth_mask = gls_depth_mask;
		s->cull_mode = gls_cull_mode;
		s->depth_func = gls_depth_func;
		s->shade_model = gls_shade_model;
		s->fog = gls_fog;
		s->cull_face = gls_cull_face;
		s->alpha_test = gls_alpha_test;
		s->blend = gls_blend;
		s->tex2d[0] = gls_tex2d[0];
		s->tex2d[1] = gls_tex2d[1];
		s->texenv[0] = gls_texenv[0];
		s->texenv[1] = gls_texenv[1];
		memcpy (s->fogcolor, gls_fogcolor, sizeof (s->fogcolor));
		memcpy (s->clear_color, gls_clear_color, sizeof (s->clear_color));
	}
	o_PushAttrib (mask);
}

static void APIENTRY w_PopAttrib (void)
{
	GLS_BARRIER ();
	o_PopAttrib ();
	if (gls_attrib_sp > 0)
	{
		const gls_attrib_t *s = &gls_attrib_stack[--gls_attrib_sp];
		if (s->mask & GL_COLOR_BUFFER_BIT)
		{
			gls_bsrc = s->bsrc;
			gls_bdst = s->bdst;
			gls_blend = s->blend;
			gls_alpha_test = s->alpha_test;
			memcpy (gls_clear_color, s->clear_color, sizeof (gls_clear_color));
		}
		if (s->mask & GL_DEPTH_BUFFER_BIT)
		{
			gls_depth_mask = s->depth_mask;
			gls_depth_func = s->depth_func;
		}
		if (s->mask & GL_POLYGON_BIT)
		{
			gls_cull_face = s->cull_face;
			gls_cull_mode = s->cull_mode;
		}
		if (s->mask & GL_FOG_BIT)
		{
			gls_fog = s->fog;
			memcpy (gls_fogcolor, s->fogcolor, sizeof (gls_fogcolor));
		}
		if (s->mask & GL_LIGHTING_BIT)
		{
			gls_shade_model = s->shade_model;
		}
		if (s->mask & GL_ENABLE_BIT)
		{
			gls_fog = s->fog;
			gls_cull_face = s->cull_face;
			gls_alpha_test = s->alpha_test;
			gls_blend = s->blend;
			gls_tex2d[0] = s->tex2d[0];
			gls_tex2d[1] = s->tex2d[1];
		}
		if (s->mask & GL_TEXTURE_BIT)
		{
			gls_tex2d[0] = s->tex2d[0];
			gls_tex2d[1] = s->tex2d[1];
			gls_texenv[0] = s->texenv[0];
			gls_texenv[1] = s->texenv[1];
		}
	}
}

static void APIENTRY w_GetBooleanv (GLenum pname, GLboolean *params)
{
	if (params)
	{
		switch (pname)
		{
		case GL_DEPTH_WRITEMASK:	*params = gls_depth_mask; return;
		case GL_CULL_FACE:			*params = gls_cull_face ? GL_TRUE : GL_FALSE; return;
		case GL_ALPHA_TEST:			*params = gls_alpha_test ? GL_TRUE : GL_FALSE; return;
		case GL_BLEND:				*params = gls_blend ? GL_TRUE : GL_FALSE; return;
		case GL_FOG:				*params = gls_fog ? GL_TRUE : GL_FALSE; return;
		default: break;
		}
	}
	o_GetBooleanv (pname, params);
}

static void APIENTRY w_GetIntegerv (GLenum pname, GLint *params)
{
	if (params)
	{
		switch (pname)
		{
		case GL_CULL_FACE_MODE:		*params = (GLint)gls_cull_mode; return;
		case GL_DEPTH_FUNC:			*params = (GLint)gls_depth_func; return;
		case GL_SHADE_MODEL:		*params = (GLint)gls_shade_model; return;
		default: break;
		}
	}
	o_GetIntegerv (pname, params);
}

static void APIENTRY w_GetFloatv (GLenum pname, GLfloat *params)
{
	if (params)
	{
		switch (pname)
		{
		case GL_COLOR_CLEAR_VALUE:	memcpy (params, gls_clear_color, sizeof (gls_clear_color)); return;
		case GL_FOG_COLOR:			memcpy (params, gls_fogcolor, sizeof (gls_fogcolor)); return;
		default: break;
		}
	}
	o_GetFloatv (pname, params);
}

static GLboolean APIENTRY w_IsEnabled (GLenum cap)
{
	switch (cap)
	{
	case GL_CULL_FACE:	return gls_cull_face ? GL_TRUE : GL_FALSE;
	case GL_ALPHA_TEST:	return gls_alpha_test ? GL_TRUE : GL_FALSE;
	case GL_BLEND:		return gls_blend ? GL_TRUE : GL_FALSE;
	case GL_FOG:		return gls_fog ? GL_TRUE : GL_FALSE;
	default:			return o_IsEnabled (cap);
	}
}

static void APIENTRY w_Viewport (GLint x, GLint y, GLsizei w, GLsizei h)			{ GLS_BARRIER (); o_Viewport (x, y, w, h); }
static void APIENTRY w_Scissor (GLint x, GLint y, GLsizei w, GLsizei h)				{ GLS_BARRIER (); o_Scissor (x, y, w, h); }
static void APIENTRY w_Clear (GLbitfield mask)										{ GLS_BARRIER (); o_Clear (mask); }
static void APIENTRY w_DrawBuffer (GLenum mode)										{ GLS_BARRIER (); o_DrawBuffer (mode); }
static void APIENTRY w_ReadPixels (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, GLvoid *p) { GLS_BARRIER (); o_ReadPixels (x, y, w, h, f, t, p); }
static void APIENTRY w_Finish (void)												{ GLS_BARRIER (); o_Finish (); }
static void APIENTRY w_Flush (void)													{ GLS_BARRIER (); o_Flush (); }
static void APIENTRY w_Begin (GLenum mode)											{ GLS_BARRIER (); o_Begin (mode); }
static void APIENTRY w_DrawArrays (GLenum mode, GLint first, GLsizei count)			{ GLS_BARRIER (); o_DrawArrays (mode, first, count); }
static void APIENTRY w_DrawElements (GLenum mode, GLsizei count, GLenum type, const GLvoid *idx) { GLS_BARRIER (); o_DrawElements (mode, count, type, idx); }
static void APIENTRY w_AlphaFunc (GLenum func, GLclampf ref)						{ GLS_BARRIER (); o_AlphaFunc (func, ref); }
static void APIENTRY w_ColorMask (GLboolean r, GLboolean g, GLboolean b, GLboolean a) { GLS_BARRIER (); o_ColorMask (r, g, b, a); }
static void APIENTRY w_ShadeModel (GLenum mode)										{ GLS_BARRIER (); gls_shade_model = mode; o_ShadeModel (mode); }
static void APIENTRY w_BindTexture (GLenum target, GLuint tex)						{ GLS_BARRIER (); o_BindTexture (target, tex); }
static void APIENTRY w_TexEnvf (GLenum target, GLenum pname, GLfloat param)
{
	GLS_BARRIER ();
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
		gls_texenv[gl_state.currenttmu ? 1 : 0] = (GLenum)(int)param;
	o_TexEnvf (target, pname, param);
}
static void APIENTRY w_TexEnvi (GLenum target, GLenum pname, GLint param)
{
	GLS_BARRIER ();
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
		gls_texenv[gl_state.currenttmu ? 1 : 0] = (GLenum)param;
	o_TexEnvi (target, pname, param);
}
static void APIENTRY w_TexImage2D (GLenum t, GLint lvl, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum fmt, GLenum tp, const GLvoid *px) { GLS_BARRIER (); o_TexImage2D (t, lvl, ifmt, w, h, b, fmt, tp, px); }
static void APIENTRY w_TexSubImage2D (GLenum t, GLint lvl, GLint xo, GLint yo, GLsizei w, GLsizei h, GLenum fmt, GLenum tp, const GLvoid *px) { GLS_BARRIER (); o_TexSubImage2D (t, lvl, xo, yo, w, h, fmt, tp, px); }
static void APIENTRY w_DeleteTextures (GLsizei n, const GLuint *tex)				{ GLS_BARRIER (); o_DeleteTextures (n, tex); }
static void APIENTRY w_Color3f (GLfloat r, GLfloat g, GLfloat b)					{ GLS_BARRIER (); o_Color3f (r, g, b); }
static void APIENTRY w_Color3fv (const GLfloat *v)									{ GLS_BARRIER (); o_Color3fv (v); }
static void APIENTRY w_Color4f (GLfloat r, GLfloat g, GLfloat b, GLfloat a)			{ GLS_BARRIER (); o_Color4f (r, g, b, a); }
static void APIENTRY w_Color4fv (const GLfloat *v)									{ GLS_BARRIER (); o_Color4fv (v); }
static void APIENTRY w_Color4ubv (const GLubyte *v)									{ GLS_BARRIER (); o_Color4ubv (v); }

#define WRAP(name)	do { if (qgl##name && qgl##name != w_##name) { o_##name = qgl##name; qgl##name = w_##name; } } while (0)

void GLS_Install (void)
{
	WRAP (MatrixMode); WRAP (LoadIdentity); WRAP (LoadMatrixf); WRAP (LoadMatrixd); WRAP (MultMatrixf); WRAP (MultMatrixd);
	WRAP (PushMatrix); WRAP (PopMatrix); WRAP (Translatef); WRAP (Translated); WRAP (Rotatef); WRAP (Rotated);
	WRAP (Scalef); WRAP (Scaled); WRAP (Frustum); WRAP (Ortho); WRAP (BlendFunc); WRAP (Enable); WRAP (Disable); WRAP (Fogfv);
	WRAP (DepthMask); WRAP (CullFace); WRAP (DepthFunc); WRAP (ClearColor); WRAP (PushAttrib); WRAP (PopAttrib);
	WRAP (GetBooleanv); WRAP (GetIntegerv); WRAP (GetFloatv); WRAP (IsEnabled);
	WRAP (Viewport); WRAP (Scissor); WRAP (Clear); WRAP (DrawBuffer); WRAP (ReadPixels); WRAP (Finish); WRAP (Flush);
	WRAP (Begin); WRAP (DrawArrays); WRAP (DrawElements); WRAP (AlphaFunc); WRAP (ColorMask); WRAP (ShadeModel);
	WRAP (BindTexture); WRAP (TexEnvf); WRAP (TexEnvi); WRAP (TexImage2D); WRAP (TexSubImage2D); WRAP (DeleteTextures);
	WRAP (Color3f); WRAP (Color3fv); WRAP (Color4f); WRAP (Color4fv); WRAP (Color4ubv);
}

// a new context: GL's initial state
void GLS_Reset (void)
{
	int		k;

	for (k = 0; k < 3; k++)
	{
		gls_sp[k] = 0;
		Ident (gls_stack[k][0]);
	}
	gls_mode = 0;
	gls_bsrc = GL_ONE;
	gls_bdst = GL_ZERO;
	gls_fog = 0;
	memset (gls_fogcolor, 0, sizeof (gls_fogcolor));

	gls_depth_mask = GL_TRUE;
	gls_cull_face = 0;
	gls_cull_mode = GL_BACK;
	gls_depth_func = GL_LESS;
	gls_alpha_test = 0;
	gls_blend = 0;
	gls_tex2d[0] = gls_tex2d[1] = 0;
	gls_texenv[0] = gls_texenv[1] = GL_MODULATE;
	gls_shade_model = GL_SMOOTH;
	memset (gls_clear_color, 0, sizeof (gls_clear_color));
	gls_default_samples = -1;
	gls_attrib_sp = 0;
	gls_flush_cb = NULL;
	gls_in_flush = 0;
}

const float *GLS_Matrix (GLenum which)
{
	int		k = which == GL_PROJECTION_MATRIX || which == GL_PROJECTION ? 1 : which == GL_TEXTURE_MATRIX || which == GL_TEXTURE ? 2 : 0;

	return gls_stack[k][gls_sp[k]];
}

void GLS_BlendFunc (GLenum *s, GLenum *d)
{
	*s = gls_bsrc;
	*d = gls_bdst;
}

int GLS_FogOn (void)
{
	return gls_fog;
}

const float *GLS_FogColor (void)
{
	return gls_fogcolor;
}

GLboolean GLS_DepthMask (void)
{
	return gls_depth_mask;
}

int GLS_CullFaceOn (void)
{
	return gls_cull_face;
}

GLenum GLS_CullFaceMode (void)
{
	return gls_cull_mode;
}

GLenum GLS_DepthFunc (void)
{
	return gls_depth_func;
}

int GLS_AlphaTestOn (void)
{
	return gls_alpha_test;
}

int GLS_BlendOn (void)
{
	return gls_blend;
}

int GLS_Tex2DOn (void)
{
	return gls_tex2d[gl_state.currenttmu ? 1 : 0];
}

GLenum GLS_TexEnvMode (void)
{
	return gls_texenv[gl_state.currenttmu ? 1 : 0];
}

GLenum GLS_ShadeModel (void)
{
	return gls_shade_model;
}

void GLS_ClearColor (float out[4])
{
	if (out)
		memcpy (out, gls_clear_color, sizeof (gls_clear_color));
}

int GLS_DefaultSamples (void)
{
	if (gls_default_samples < 0)
	{
		GLint	s = 0;

		if (o_GetIntegerv)
			o_GetIntegerv (GL_SAMPLES, &s);
		else if (qglGetIntegerv)
			qglGetIntegerv (GL_SAMPLES, &s);
		gls_default_samples = s > 0 ? (int)s : 0;
	}
	return gls_default_samples;
}
