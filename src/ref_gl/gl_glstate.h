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
 * gl_glstate.h (include after gl_local.h): GL state tracked on the CPU instead of read back with glGet* (gl_glstate.c).
 */
#ifndef GL_GLSTATE_H
#define GL_GLSTATE_H

void		GLS_Install (void);			// after QGL_Init and after GLimp_EnableLogging: wraps the qgl matrix / blend / fog entry points
void		GLS_Reset (void);			// a new context: GL's initial state
const float	*GLS_Matrix (GLenum which);	// GL_MODELVIEW(_MATRIX) / GL_PROJECTION(_MATRIX): the current matrix, as GL holds it
void		GLS_BlendFunc (GLenum *src, GLenum *dst);
int			GLS_FogOn (void);
const float	*GLS_FogColor (void);
// matrix helpers (column-major, m = m * b, multiplied in double, stored as float)
void		GLS_Mul (float *m, const double *b);
void		GLS_Rotate (float *m, double angle, double x, double y, double z);
void		GLS_Translate (float *m, double x, double y, double z);
void		GLS_FrustumMatrix (double *b, double l, double r, double bottom, double top, double n, double f);

#endif
