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
 * glDisable and glFogfv are wrapped once after QGL_Init (and again after GLimp_EnableLogging swaps the pointers): every
 * call still goes to GL, and a copy of the matrix stacks, the blend function, the fog switch and the fog colour is kept
 * here. The matrices are multiplied in double and stored as float, in the order the code issues the calls (GL
 * post-multiplies). Where the renderer builds a matrix itself (the view in R_SetupGL, the perspective of MYgluPerspective)
 * it is computed here and loaded with glLoadMatrixf, so GL and the CPU copy hold the same floats.
 */
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_vr.h"

#define GLS_DEPTH	32

static float	gls_stack[3][GLS_DEPTH][16];	// modelview, projection, texture
static int		gls_sp[3];
static int		gls_mode;					// 0 modelview, 1 projection, 2 texture
static GLenum	gls_bsrc = GL_ONE, gls_bdst = GL_ZERO;
static int		gls_fog;
static float	gls_fogcolor[4];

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
	gls_mode = m == GL_PROJECTION ? 1 : m == GL_TEXTURE ? 2 : 0;
	o_MatrixMode (m);
}

static void APIENTRY w_LoadIdentity (void)
{
	Ident (Cur ());
	o_LoadIdentity ();
}

static void APIENTRY w_LoadMatrixf (const GLfloat *a)
{
	memcpy (Cur (), a, 16 * sizeof (float));
	o_LoadMatrixf (a);
}

static void APIENTRY w_LoadMatrixd (const GLdouble *a)
{
	int		i;

	for (i = 0; i < 16; i++)
		Cur ()[i] = (float)a[i];
	o_LoadMatrixd (a);
}

static void APIENTRY w_MultMatrixf (const GLfloat *a)
{
	double	b[16];
	int		i;

	for (i = 0; i < 16; i++)
		b[i] = a[i];
	GLS_Mul (Cur (), b);
	o_MultMatrixf (a);
}

static void APIENTRY w_MultMatrixd (const GLdouble *a)
{
	GLS_Mul (Cur (), a);
	o_MultMatrixd (a);
}

static void APIENTRY w_PushMatrix (void)
{
	if (gls_sp[gls_mode] < GLS_DEPTH - 1)
	{
		memcpy (gls_stack[gls_mode][gls_sp[gls_mode] + 1], Cur (), 16 * sizeof (float));
		gls_sp[gls_mode]++;
	}
	o_PushMatrix ();
}

static void APIENTRY w_PopMatrix (void)
{
	if (gls_sp[gls_mode] > 0)
		gls_sp[gls_mode]--;
	o_PopMatrix ();
}

static void APIENTRY w_Translatef (GLfloat x, GLfloat y, GLfloat z)		{ GLS_Translate (Cur (), x, y, z); o_Translatef (x, y, z); }
static void APIENTRY w_Translated (GLdouble x, GLdouble y, GLdouble z)	{ GLS_Translate (Cur (), x, y, z); o_Translated (x, y, z); }
static void APIENTRY w_Rotatef (GLfloat a, GLfloat x, GLfloat y, GLfloat z)		{ GLS_Rotate (Cur (), a, x, y, z); o_Rotatef (a, x, y, z); }
static void APIENTRY w_Rotated (GLdouble a, GLdouble x, GLdouble y, GLdouble z)	{ GLS_Rotate (Cur (), a, x, y, z); o_Rotated (a, x, y, z); }
static void APIENTRY w_Scalef (GLfloat x, GLfloat y, GLfloat z)			{ Scale (Cur (), x, y, z); o_Scalef (x, y, z); }
static void APIENTRY w_Scaled (GLdouble x, GLdouble y, GLdouble z)		{ Scale (Cur (), x, y, z); o_Scaled (x, y, z); }

static void APIENTRY w_Frustum (GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	double	m[16];

	GLS_FrustumMatrix (m, l, r, b, t, n, f);
	GLS_Mul (Cur (), m);
	o_Frustum (l, r, b, t, n, f);
}

static void APIENTRY w_Ortho (GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	double	m[16] = { 0 };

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
	gls_bsrc = s;
	gls_bdst = d;
	if (GL_VR_TryUIBlendFunc (s, d))
		return;
	o_BlendFunc (s, d);
}

static void APIENTRY w_Enable (GLenum c)
{
	if (c == GL_FOG)
		gls_fog = 1;
	o_Enable (c);
}

static void APIENTRY w_Disable (GLenum c)
{
	if (c == GL_FOG)
		gls_fog = 0;
	o_Disable (c);
}

static void APIENTRY w_Fogfv (GLenum p, const GLfloat *v)
{
	if (p == GL_FOG_COLOR)
		memcpy (gls_fogcolor, v, sizeof (gls_fogcolor));
	o_Fogfv (p, v);
}

#define WRAP(name)	do { if (qgl##name && qgl##name != w_##name) { o_##name = qgl##name; qgl##name = w_##name; } } while (0)

void GLS_Install (void)
{
	WRAP (MatrixMode); WRAP (LoadIdentity); WRAP (LoadMatrixf); WRAP (LoadMatrixd); WRAP (MultMatrixf); WRAP (MultMatrixd);
	WRAP (PushMatrix); WRAP (PopMatrix); WRAP (Translatef); WRAP (Translated); WRAP (Rotatef); WRAP (Rotated);
	WRAP (Scalef); WRAP (Scaled); WRAP (Frustum); WRAP (Ortho); WRAP (BlendFunc); WRAP (Enable); WRAP (Disable); WRAP (Fogfv);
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
