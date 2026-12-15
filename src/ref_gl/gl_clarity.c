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
=====================================================================================================================================
gl_clarity.c: the texture clarity filter. Stronger local contrast (stains, mortar, grime) and a light sharpen on the
original world textures, done once when the texture is uploaded, so the mipmaps are built from the filtered level.

Per texture, on the luma only (no colour fringes):
    y     = 0.299 R + 0.587 G + 0.114 B           (0..1)
    rad   = max (2, round (radius * min (w, h) / 32))
    hp    = y - blur (y, rad)                      blur = 3 passes of a separable box blur, wrapping around the edges (textures tile)
    g     = 1 / (1 + (sd / limit)^2),  sd = sqrt (blur (hp * hp, rad))     less boost where the texture already has contrast
    d     = clarity * g * hp + sharpen * g * (y - blur (y, 1))
    h     = (d > 0 ? 1 - y : y) + 1e-4,  d = h * tanh (d / h)             never pushes past black or white
    out   = clamp (rgb + d)                        the same d on all three channels; alpha is untouched
=====================================================================================================================================
*/
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "gl_clarity.h"

#ifndef KP_CLARITY_TEST
#include "gl_local.h"
#endif

// one axis of a 3-pass box blur's pass: a (w x h floats) in place; line: scratch for max (w, h) floats
static void Clar_BoxAxis (float *a, int w, int h, int r, int vertical, float *line)
{
	int		n = vertical ? h : w;
	int		count = vertical ? w : h;
	int		stride = vertical ? w : 1;
	int		step = vertical ? 1 : w;
	int		i, k, l;
	double	s, inv = 1.0 / (2 * r + 1);

	for (l = 0; l < count; l++)
	{
		float	*p = a + (size_t)l * step;

		for (i = 0; i < n; i++)
			line[i] = p[(size_t)i * stride];
		s = 0;
		for (k = -r; k <= r; k++)
			s += line[((k % n) + n) % n];
		for (i = 0; i < n; i++)
		{
			p[(size_t)i * stride] = (float)(s * inv);
			s += line[(((i + r + 1) % n) + n) % n] - line[(((i - r) % n) + n) % n];
		}
	}
}

// the numpy reference: 3 passes, x then y each
static void Clar_Blur (float *a, int w, int h, int r, float *line)
{
	int		pass;

	for (pass = 0; pass < 3; pass++)
	{
		Clar_BoxAxis (a, w, h, r, 0, line);
		Clar_BoxAxis (a, w, h, r, 1, line);
	}
}

int GL_ClarityTexture (unsigned char *rgba, int w, int h, float clarity, float sharpen, float radius, float limit)
{
	size_t	n = (size_t)w * h, i;
	float	*buf, *y, *hp, *g, *t, *wt = NULL, *line;
	int		rad, m, weighted = 0;

	if (clarity <= 0 || w < 1 || h < 1 || limit <= 0)
		return 0;
	if (sharpen < 0)
		sharpen = 0;
	for (i = 0; i < n; i++)
		if (rgba[i * 4 + 3] != 255)
		{
			weighted = 1;
			break;
		}
	// y, hp, g, t (and wt when weighted), then the blur's line buffer
	buf = (float *)malloc ((n * (weighted ? 5 : 4) + (w > h ? w : h)) * sizeof(float));
	if (!buf)
		return 0;
	y = buf;
	hp = y + n;
	g = hp + n;
	t = g + n;
	wt = weighted ? t + n : NULL;
	line = buf + n * (weighted ? 5 : 4);

	for (i = 0; i < n; i++)
		y[i] = (rgba[i * 4] / 255.0f) * 0.299f + (rgba[i * 4 + 1] / 255.0f) * 0.587f + (rgba[i * 4 + 2] / 255.0f) * 0.114f;
	if (weighted)
		for (i = 0; i < n; i++)
			wt[i] = rgba[i * 4 + 3] / 255.0f;

	m = w < h ? w : h;
	rad = (int)rintf (radius * m / 32.0f);
	if (rad < 2)
		rad = 2;

	// blur (y, rad) -> hp = y - blur;  weighted: blur (wt * y) / blur (wt)
	memcpy (t, y, n * sizeof(float));
	if (weighted)
	{
		// g is the blurred weight for the whole function, t the blurred weighted luma
		memcpy (g, wt, n * sizeof(float));
		Clar_Blur (g, w, h, rad, line);
		for (i = 0; i < n; i++)
			t[i] *= wt[i];
		Clar_Blur (t, w, h, rad, line);
		for (i = 0; i < n; i++)
			t[i] = g[i] > 1e-4f ? t[i] / g[i] : y[i];
	}
	else
		Clar_Blur (t, w, h, rad, line);
	for (i = 0; i < n; i++)
		hp[i] = y[i] - t[i];

	// gain: g = 1 / (1 + (sd / limit)^2), sd = sqrt (blur (hp^2))
	if (weighted)
	{
		float	*wb = (float *)malloc (n * sizeof(float));		// the blurred weight again (g is reused for the gain)

		if (!wb)
		{
			free (buf);
			return 0;
		}
		memcpy (wb, g, n * sizeof(float));
		for (i = 0; i < n; i++)
			t[i] = hp[i] * hp[i] * wt[i];
		Clar_Blur (t, w, h, rad, line);
		for (i = 0; i < n; i++)
		{
			float	v = wb[i] > 1e-4f ? t[i] / wb[i] : 0;
			float	sd = sqrtf (v > 0 ? v : 0), q = sd / limit;

			g[i] = 1.0f / (1.0f + q * q);
		}
		// the sharpen term: y - blur (y, 1), also weighted
		memcpy (t, wt, n * sizeof(float));
		Clar_Blur (t, w, h, 1, line);
		memcpy (wb, t, n * sizeof(float));					// blur (wt, 1)
		for (i = 0; i < n; i++)
			t[i] = y[i] * wt[i];
		Clar_Blur (t, w, h, 1, line);
		for (i = 0; i < n; i++)
			t[i] = wb[i] > 1e-4f ? y[i] - t[i] / wb[i] : 0;
		free (wb);
	}
	else
	{
		for (i = 0; i < n; i++)
			t[i] = hp[i] * hp[i];
		Clar_Blur (t, w, h, rad, line);
		for (i = 0; i < n; i++)
		{
			float	sd = sqrtf (t[i] > 0 ? t[i] : 0), q = sd / limit;

			g[i] = 1.0f / (1.0f + q * q);
		}
		memcpy (t, y, n * sizeof(float));
		Clar_Blur (t, w, h, 1, line);
		for (i = 0; i < n; i++)
			t[i] = y[i] - t[i];
	}

	// t = y - blur (y, 1): combine, soft limit, add
	for (i = 0; i < n; i++)
	{
		unsigned char	*p = rgba + i * 4;
		float	d = clarity * g[i] * hp[i] + sharpen * g[i] * t[i];
		float	hh = (d > 0 ? 1.0f - y[i] : y[i]) + 1e-4f;
		int		c;

		if (weighted && p[3] == 0)
			continue;						// a fully transparent texel: its colour is not seen, keep it
		d = hh * tanhf (d / hh);
		for (c = 0; c < 3; c++)
		{
			float	o = p[c] / 255.0f + d;

			o = o < 0 ? 0 : o > 1 ? 1 : o;
			p[c] = (unsigned char)(o * 255.0f + 0.5f);
		}
	}
	free (buf);
	return 1;
}

#ifndef KP_CLARITY_TEST
//=====================================================================================================================================
// cvars
//=====================================================================================================================================
float	gl_clarity_value, gl_clarity_radius = 2, gl_clarity_sharpen = 0.5f, gl_clarity_limit = 0.06f;	// latched at GL_InitImages

static cvar_t	*gl_tex_clarity, *gl_tex_clarity_radius, *gl_tex_sharpen, *gl_tex_clarity_limit;
static float	cv_value, cv_radius = 2, cv_sharpen = 0.5f, cv_limit = 0.06f;		// the last good values

// refused when bad (a console line; the last accepted value is kept), as the r_bloom_* cvars (gl_post.c)
static void Clar_CheckCvar (cvar_t *var, float lo, float hi, const char *what, float *good)
{
	char	*end;
	double	v;
	char	buf[32];

	if (!var || !var->modified)
		return;
	var->modified = false;
	v = strtod (var->string, &end);
	while (*end == ' ')
		end++;
	if (end == var->string || *end || !(v >= lo && v <= hi))
	{
		ri.Con_Printf (PRINT_ALL, "%s \"%s\" rejected: %s; keeping %g\n", var->name, var->string, what, *good);
		Com_sprintf (buf, sizeof(buf), "%g", *good);
		ri.Cvar_Set (var->name, buf);
		var->modified = false;
		return;
	}
	*good = (float)v;
}

void GL_ClarityCheckCvars (void)
{
	Clar_CheckCvar (gl_tex_clarity, 0, 4, "a number from 0 (off) to 4 (the strength of the local contrast; 1.4 is the preset)", &cv_value);
	Clar_CheckCvar (gl_tex_clarity_radius, 0.5f, 8, "a number from 0.5 to 8 (the blur radius, in 1/32 of the texture size)", &cv_radius);
	Clar_CheckCvar (gl_tex_sharpen, 0, 4, "a number from 0 to 4 (the strength of the light sharpen)", &cv_sharpen);
	Clar_CheckCvar (gl_tex_clarity_limit, 0.01f, 1, "a number from 0.01 to 1 (the local contrast above which the boost is reduced)", &cv_limit);
}

void GL_ClarityRegister (void)
{
	gl_tex_clarity = ri.Cvar_Get ("gl_tex_clarity", "0", CVAR_ARCHIVE);
	gl_tex_clarity_radius = ri.Cvar_Get ("gl_tex_clarity_radius", "2", CVAR_ARCHIVE);
	gl_tex_sharpen = ri.Cvar_Get ("gl_tex_sharpen", "0.5", CVAR_ARCHIVE);
	gl_tex_clarity_limit = ri.Cvar_Get ("gl_tex_clarity_limit", "0.06", CVAR_ARCHIVE);
	gl_tex_clarity->modified = gl_tex_clarity_radius->modified = gl_tex_sharpen->modified = gl_tex_clarity_limit->modified = true;
}

void GL_ClarityLatch (void)
{
	GL_ClarityCheckCvars ();
	gl_clarity_value = cv_value;
	gl_clarity_radius = cv_radius;
	gl_clarity_sharpen = cv_sharpen;
	gl_clarity_limit = cv_limit;
}
#endif
