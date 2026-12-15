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

// gl_clarity.h: the texture clarity filter (local contrast + light sharpen at upload). gl_clarity.c
#ifndef GL_CLARITY_H
#define GL_CLARITY_H

// The filter itself: no GL, no engine. Runs in place on w x h RGBA8 texels (alpha is never changed).
//   clarity   strength of the local contrast (0 = untouched, the usual range 0..4)
//   sharpen   strength of the light sharpen, used with clarity (0..4)
//   radius    the blur radius scale: radius = max (2, round (radius * min (w, h) / 32)) texels
//   limit     the local contrast above which the boost is reduced (adaptive gain 1 / (1 + (sd / limit)^2))
// Returns 1 when the texels were filtered, 0 when nothing was done (strength 0, a 0-size texture or no memory for the work buffers).
// Textures tile: the blurs wrap around the edges. A texture with any alpha below 255 is filtered with the blurs weighted by alpha / 255, so
// the transparent texels contribute nothing and a cut-out edge gets no halo; texels with alpha 0 are left as they are.
int GL_ClarityTexture (unsigned char *rgba, int w, int h, float clarity, float sharpen, float radius, float limit);

// the cvars gl_tex_clarity, gl_tex_clarity_radius, gl_tex_sharpen, gl_tex_clarity_limit
void GL_ClarityRegister (void);		// R_Register
void GL_ClarityCheckCvars (void);	// every frame: a bad value is refused with one console line, the last good value is kept
void GL_ClarityLatch (void);		// GL_InitImages: the values the uploads of this renderer session use (they take effect on vid_restart)

// the values latched by GL_ClarityLatch
extern float	gl_clarity_value, gl_clarity_radius, gl_clarity_sharpen, gl_clarity_limit;

#define GL_CLARITY_PRESET	1.4f	// the strength an image's .props gets when it opts in without a `texture clarity` line and gl_tex_clarity is 0

#endif
