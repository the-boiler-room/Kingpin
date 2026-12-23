/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wnormcore.c: Pure-C world normal-map math, BSP entity light parser,
 * per-surface light selection, and frame light-palette packing.
 */
#include "gl_wnormcore.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int wn_stricmp (const char *a, const char *b)
{
	unsigned char ca, cb;

	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	for (;;)
	{
		ca = (unsigned char)tolower ((unsigned char)*a++);
		cb = (unsigned char)tolower ((unsigned char)*b++);
		if (ca != cb)
			return (int)ca - (int)cb;
		if (ca == 0)
			return 0;
	}
}

static float wn_dot3 (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void wn_cross3 (const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float wn_norm3 (float v[3])
{
	float l = (float)sqrt ((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);

	if (l > 1e-12f)
	{
		float inv = 1.0f / l;
		v[0] *= inv;
		v[1] *= inv;
		v[2] *= inv;
	}
	return l;
}

int WN_ComputeFaceFrame (const float plane_normal[3], int plane_back,
	const float vec0[3], const float vec1[3],
	float out_n[3], float out_t[3], float out_b[3], float *out_w)
{
	float	n[3], u[3], v[3], t[3], b_ortho[3];
	float	dn, ul, vl, w = 1.0f;
	int		i;

	for (i = 0; i < 3; i++)
		n[i] = plane_back ? -plane_normal[i] : plane_normal[i];
	if (wn_norm3 (n) < 1e-6f)
	{
		n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f;
	}

	/* Project +vec0 (+s right) and -vec1 (+Y up in OpenGL normal maps) onto face plane */
	dn = wn_dot3 (vec0, n);
	for (i = 0; i < 3; i++)
		u[i] = vec0[i] - n[i] * dn;
	dn = wn_dot3 (vec1, n);
	for (i = 0; i < 3; i++)
		v[i] = -(vec1[i] - n[i] * dn);

	ul = wn_norm3 (u);
	vl = wn_norm3 (v);

	if (ul > 1e-6f)
	{
		t[0] = u[0]; t[1] = u[1]; t[2] = u[2];
		wn_cross3 (n, t, b_ortho);
		wn_norm3 (b_ortho);
		if (vl > 1e-6f && wn_dot3 (b_ortho, v) < 0.0f)
			w = -1.0f;
		for (i = 0; i < 3; i++)
		{
			out_n[i] = n[i];
			out_t[i] = t[i];
			out_b[i] = b_ortho[i] * w;
		}
		if (out_w)
			*out_w = w;
		return 1;
	}
	if (vl > 1e-6f)
	{
		wn_cross3 (v, n, t);
		wn_norm3 (t);
		wn_cross3 (n, t, b_ortho);
		wn_norm3 (b_ortho);
		w = (wn_dot3 (b_ortho, v) < 0.0f) ? -1.0f : 1.0f;
		for (i = 0; i < 3; i++)
		{
			out_n[i] = n[i];
			out_t[i] = t[i];
			out_b[i] = b_ortho[i] * w;
		}
		if (out_w)
			*out_w = w;
		return 1;
	}

	/* Degenerate UV axes: build arbitrary orthonormal fallback basis */
	{
		float ref[3];
		if ((float)fabs (n[2]) < 0.9f)
		{
			ref[0] = 0.0f; ref[1] = 0.0f; ref[2] = 1.0f;
		}
		else
		{
			ref[0] = 1.0f; ref[1] = 0.0f; ref[2] = 0.0f;
		}
		wn_cross3 (ref, n, t);
		wn_norm3 (t);
		wn_cross3 (n, t, b_ortho);
		wn_norm3 (b_ortho);
		for (i = 0; i < 3; i++)
		{
			out_n[i] = n[i];
			out_t[i] = t[i];
			out_b[i] = b_ortho[i];
		}
		if (out_w)
			*out_w = 1.0f;
		return 0;
	}
}

void WN_MangleToDir (float yaw_deg, float pitch_deg, float out_dir[3])
{
	double yaw = (double)yaw_deg * (M_PI / 180.0);
	double pitch = (double)pitch_deg * (M_PI / 180.0);
	double cp = cos (pitch);

	out_dir[0] = (float)(cp * cos (yaw));
	out_dir[1] = (float)(cp * sin (yaw));
	out_dir[2] = (float)sin (pitch);
	wn_norm3 (out_dir);
}

/* ---- BSP entity lump scanner ---- */

typedef struct
{
	char	name[64];
	float	origin[3];
} wn_target_t;

#define WN_MAX_TARGETS 1024

static int wn_parse_floats (const char *s, float *out, int max_n)
{
	const char	*p = s;
	int			n = 0;

	if (!s)
		return 0;
	while (*p && n < max_n)
	{
		char	*end = NULL;
		double	v;

		while (*p && (isspace ((unsigned char)*p) || *p == ','))
			p++;
		if (!*p)
			break;
		v = strtod (p, &end);
		if (end == p || !(v == v) || v > 1e12 || v < -1e12)
			break;
		out[n++] = (float)v;
		p = end;
	}
	return n;
}

static void wn_norm_color (float rgb[3])
{
	float peak = rgb[0];
	int i;

	for (i = 0; i < 3; i++)
		if (rgb[i] < 0.0f)
			rgb[i] = 0.0f;
	if (rgb[1] > peak) peak = rgb[1];
	if (rgb[2] > peak) peak = rgb[2];
	if (peak > 1.0f)
	{
		float inv = (peak <= 255.0f) ? (1.0f / 255.0f) : (1.0f / peak);
		for (i = 0; i < 3; i++)
			rgb[i] *= inv;
	}
}

static int wn_next_token (const char **pp, const char *end, char *buf, int bufsize)
{
	const char	*p = *pp;
	int			len = 0;

	while (p < end)
	{
		while (p < end && (unsigned char)*p <= ' ')
			p++;
		if (p >= end)
			break;
		if (p + 1 < end && p[0] == '/' && p[1] == '/')
		{
			while (p < end && *p != '\n')
				p++;
			continue;
		}
		break;
	}
	if (p >= end)
	{
		*pp = p;
		return 0;
	}
	if (*p == '"')
	{
		p++;
		while (p < end && *p != '"')
		{
			if (len + 1 < bufsize)
				buf[len++] = *p;
			p++;
		}
		if (p < end && *p == '"')
			p++;
		buf[len] = 0;
		*pp = p;
		return 1;
	}
	if (*p == '{' || *p == '}')
	{
		buf[0] = *p++;
		buf[1] = 0;
		*pp = p;
		return 1;
	}
	while (p < end && (unsigned char)*p > ' ' && *p != '"' && *p != '{' && *p != '}')
	{
		if (len + 1 < bufsize)
			buf[len++] = *p;
		p++;
	}
	buf[len] = 0;
	*pp = p;
	return 1;
}

static int wn_is_light_classname (const char *cn)
{
	if (!cn || !cn[0])
		return 0;
	if (!wn_stricmp (cn, "light") ||
		!wn_stricmp (cn, "junior") ||
		!wn_stricmp (cn, "light_mine1") ||
		!wn_stricmp (cn, "light_mine2") ||
		!wn_stricmp (cn, "light_fluoro") ||
		!wn_stricmp (cn, "light_fluorospark"))
		return 1;
	return 0;
}

static void wn_setup_spot_cone (wn_light_t *l, float outer_full_deg, float inner_full_deg)
{
	float outer_half, inner_half, c_out, c_in, denom;

	if (outer_full_deg <= 1.0f)
		outer_full_deg = 40.0f;
	if (outer_full_deg > 178.0f)
		outer_full_deg = 178.0f;
	outer_half = outer_full_deg * 0.5f;
	if (inner_full_deg > 0.0f && inner_full_deg < outer_full_deg)
		inner_half = inner_full_deg * 0.5f;
	else
		inner_half = outer_half * 0.55f;

	c_out = (float)cos ((double)outer_half * (M_PI / 180.0));
	c_in = (float)cos ((double)inner_half * (M_PI / 180.0));
	denom = c_in - c_out;
	if (denom < 1e-4f)
		denom = 1e-4f;
	l->spot_scale = 1.0f / denom;
	l->spot_offset = -c_out * l->spot_scale;
}

static int wn_emit_sun (wn_light_t *out, int count, int max_out,
	float strength, const float color[3], const float dir[3], int style)
{
	wn_light_t	*l;
	float		luma, scale;

	if (count >= max_out || strength <= 0.0f)
		return count;
	luma = 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2];
	if (luma <= 1e-6f)
		return count;

	l = &out[count];
	memset (l, 0, sizeof (*l));
	l->kind = WN_LIGHT_DIR;
	l->dir[0] = dir[0];
	l->dir[1] = dir[1];
	l->dir[2] = dir[2];
	if (wn_norm3 (l->dir) < 1e-6f)
	{
		l->dir[0] = 0.0f; l->dir[1] = 0.0f; l->dir[2] = -1.0f;
	}
	scale = strength / 110.0f;
	l->rad[0] = color[0] * scale;
	l->rad[1] = color[1] * scale;
	l->rad[2] = color[2] * scale;
	l->range = 0.0f;
	l->style = (style >= 0 && style < 256) ? style : 0;
	return count + 1;
}

int WN_ParseEntityLights (const char *ent_text, size_t ent_len, wn_light_t *out, int max_out)
{
	wn_target_t	*targets;
	int			ntargets = 0;
	const char	*p, *end;
	char		tok[256], val[256];
	int			count = 0;

	if (!ent_text || ent_len == 0 || !out || max_out <= 0)
		return 0;

	end = ent_text + ent_len;
	targets = (wn_target_t *)calloc (WN_MAX_TARGETS, sizeof (*targets));

	/* Pass 1: collect targetname -> origin for spotlight targets */
	if (targets)
	{
		p = ent_text;
		while (wn_next_token (&p, end, tok, sizeof (tok)))
		{
			char	tname[64];
			float	org[3];
			int		has_org = 0;

			if (tok[0] != '{' || tok[1] != 0)
				continue;
			tname[0] = 0;
			while (wn_next_token (&p, end, tok, sizeof (tok)))
			{
				if (tok[0] == '}' && tok[1] == 0)
					break;
				if (!wn_next_token (&p, end, val, sizeof (val)))
					break;
				if (!wn_stricmp (tok, "targetname"))
				{
					strncpy (tname, val, sizeof (tname) - 1);
					tname[sizeof (tname) - 1] = 0;
				}
				else if (!wn_stricmp (tok, "origin"))
				{
					if (wn_parse_floats (val, org, 3) == 3)
						has_org = 1;
				}
			}
			if (tname[0] && has_org && ntargets < WN_MAX_TARGETS)
			{
				strcpy (targets[ntargets].name, tname);
				targets[ntargets].origin[0] = org[0];
				targets[ntargets].origin[1] = org[1];
				targets[ntargets].origin[2] = org[2];
				ntargets++;
			}
		}
	}

	/* Pass 2: parse worldspawn suns and light/junior entities */
	p = ent_text;
	while (wn_next_token (&p, end, tok, sizeof (tok)))
	{
		char	classname[64], target[64];
		float	origin[3] = { 0, 0, 0 };
		float	color[3] = { 1, 1, 1 };
		float	mangle[3] = { 0, -90, 0 };
		float	intensity = 300.0f, wait = 1.0f, falloff = 0.0f;
		float	angle = 0.0f, softangle = 0.0f;
		int		has_origin = 0, has_mangle = 0, has_target = 0, has_sun = 0;
		int		delay = 0, style = 0;
		/* worldspawn suns */
		float	sun1 = 0.0f, sun1_mangle[3] = { 0, -90, 0 }, sun1_col[3] = { 1, 1, 1 };
		float	sun2 = 0.0f, sun2_mangle[3] = { 0, -90, 0 }, sun2_col[3] = { 1, 1, 1 };
		int		has_sun1_col = 0, has_sun2_col = 0;

		if (tok[0] != '{' || tok[1] != 0)
			continue;
		classname[0] = 0;
		target[0] = 0;

		while (wn_next_token (&p, end, tok, sizeof (tok)))
		{
			float tmp[4];
			int nf;

			if (tok[0] == '}' && tok[1] == 0)
				break;
			if (!wn_next_token (&p, end, val, sizeof (val)))
				break;

			if (!wn_stricmp (tok, "classname"))
			{
				strncpy (classname, val, sizeof (classname) - 1);
				classname[sizeof (classname) - 1] = 0;
			}
			else if (!wn_stricmp (tok, "origin"))
			{
				if (wn_parse_floats (val, origin, 3) == 3)
					has_origin = 1;
			}
			else if (!wn_stricmp (tok, "light") || !wn_stricmp (tok, "_light"))
			{
				nf = wn_parse_floats (val, tmp, 4);
				if (nf >= 4)
				{
					color[0] = tmp[0]; color[1] = tmp[1]; color[2] = tmp[2];
					wn_norm_color (color);
					intensity = tmp[3];
				}
				else if (nf >= 1)
				{
					intensity = tmp[0];
				}
			}
			else if (!wn_stricmp (tok, "_color") || !wn_stricmp (tok, "color"))
			{
				if (wn_parse_floats (val, tmp, 3) == 3)
				{
					color[0] = tmp[0]; color[1] = tmp[1]; color[2] = tmp[2];
					wn_norm_color (color);
				}
			}
			else if (!wn_stricmp (tok, "wait"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					wait = tmp[0];
			}
			else if (!wn_stricmp (tok, "delay"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					delay = (int)tmp[0];
			}
			else if (!wn_stricmp (tok, "_falloff"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					falloff = tmp[0];
			}
			else if (!wn_stricmp (tok, "style"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					style = (int)tmp[0];
			}
			else if (!wn_stricmp (tok, "mangle"))
			{
				nf = wn_parse_floats (val, tmp, 3);
				if (nf >= 2)
				{
					mangle[0] = tmp[0];
					mangle[1] = tmp[1];
					mangle[2] = (nf >= 3) ? tmp[2] : 0.0f;
					has_mangle = 1;
				}
			}
			else if (!wn_stricmp (tok, "target"))
			{
				strncpy (target, val, sizeof (target) - 1);
				target[sizeof (target) - 1] = 0;
				has_target = target[0] != 0;
			}
			else if (!wn_stricmp (tok, "angle") || !wn_stricmp (tok, "_cone"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					angle = tmp[0];
			}
			else if (!wn_stricmp (tok, "_softangle"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					softangle = tmp[0];
			}
			else if (!wn_stricmp (tok, "_sun"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1 && tmp[0] != 0.0f)
					has_sun = 1;
			}
			/* worldspawn directional suns */
			else if (!wn_stricmp (tok, "_sunlight"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					sun1 = tmp[0];
			}
			else if (!wn_stricmp (tok, "_sun_mangle") || !wn_stricmp (tok, "_sunlight_mangle"))
			{
				nf = wn_parse_floats (val, tmp, 3);
				if (nf >= 2)
				{
					sun1_mangle[0] = tmp[0];
					sun1_mangle[1] = tmp[1];
					sun1_mangle[2] = (nf >= 3) ? tmp[2] : 0.0f;
				}
			}
			else if (!wn_stricmp (tok, "_sunlight_color"))
			{
				if (wn_parse_floats (val, tmp, 3) == 3)
				{
					sun1_col[0] = tmp[0]; sun1_col[1] = tmp[1]; sun1_col[2] = tmp[2];
					wn_norm_color (sun1_col);
					has_sun1_col = 1;
				}
			}
			else if (!wn_stricmp (tok, "_sun2"))
			{
				if (wn_parse_floats (val, tmp, 1) == 1)
					sun2 = tmp[0];
			}
			else if (!wn_stricmp (tok, "_sun2_mangle"))
			{
				nf = wn_parse_floats (val, tmp, 3);
				if (nf >= 2)
				{
					sun2_mangle[0] = tmp[0];
					sun2_mangle[1] = tmp[1];
					sun2_mangle[2] = (nf >= 3) ? tmp[2] : 0.0f;
				}
			}
			else if (!wn_stricmp (tok, "_sun2_color"))
			{
				if (wn_parse_floats (val, tmp, 3) == 3)
				{
					sun2_col[0] = tmp[0]; sun2_col[1] = tmp[1]; sun2_col[2] = tmp[2];
					wn_norm_color (sun2_col);
					has_sun2_col = 1;
				}
			}
		}

		if (!wn_stricmp (classname, "worldspawn"))
		{
			float sdir[3];
			if (sun1 > 0.0f)
			{
				WN_MangleToDir (sun1_mangle[0], sun1_mangle[1], sdir);
				count = wn_emit_sun (out, count, max_out, sun1, has_sun1_col ? sun1_col : color, sdir, 0);
			}
			if (sun2 > 0.0f)
			{
				WN_MangleToDir (sun2_mangle[0], sun2_mangle[1], sdir);
				count = wn_emit_sun (out, count, max_out, sun2, has_sun2_col ? sun2_col : color, sdir, 0);
			}
			continue;
		}

		if (!wn_is_light_classname (classname))
			continue;
		if (intensity <= 0.0f || count >= max_out)
			continue;
		if (0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2] <= 1e-6f)
			continue;

		/* Entity-defined directional sun ("_sun" "1") */
		if (has_sun)
		{
			float sdir[3] = { 0.0f, 0.0f, -1.0f };

			if (has_mangle)
				WN_MangleToDir (mangle[0], mangle[1], sdir);
			else if (has_target && has_origin && targets)
			{
				int t;
				for (t = 0; t < ntargets; t++)
				{
					if (!wn_stricmp (targets[t].name, target))
					{
						sdir[0] = targets[t].origin[0] - origin[0];
						sdir[1] = targets[t].origin[1] - origin[1];
						sdir[2] = targets[t].origin[2] - origin[2];
						wn_norm3 (sdir);
						break;
					}
				}
			}
			count = wn_emit_sun (out, count, max_out, intensity, color, sdir, style);
			continue;
		}

		if (!has_origin)
			continue;

		{
			wn_light_t	*l = &out[count];
			float		w_clamp, eff_i, rng, flux;
			int			is_spot = 0;
			float		sdir[3] = { 0.0f, 0.0f, -1.0f };

			if (has_mangle)
			{
				WN_MangleToDir (mangle[0], mangle[1], sdir);
				is_spot = 1;
			}
			else if (has_target && targets)
			{
				int t;
				for (t = 0; t < ntargets; t++)
				{
					if (!wn_stricmp (targets[t].name, target))
					{
						sdir[0] = targets[t].origin[0] - origin[0];
						sdir[1] = targets[t].origin[1] - origin[1];
						sdir[2] = targets[t].origin[2] - origin[2];
						if (wn_norm3 (sdir) > 1e-6f)
							is_spot = 1;
						break;
					}
				}
			}

			memset (l, 0, sizeof (*l));
			l->kind = is_spot ? WN_LIGHT_SPOT : WN_LIGHT_POINT;
			l->pos[0] = origin[0];
			l->pos[1] = origin[1];
			l->pos[2] = origin[2];
			if (is_spot)
			{
				l->dir[0] = sdir[0];
				l->dir[1] = sdir[1];
				l->dir[2] = sdir[2];
				wn_setup_spot_cone (l, angle, softangle);
			}

			w_clamp = (wait < 0.05f) ? 0.05f : (wait > 20.0f ? 20.0f : wait);
			eff_i = intensity / w_clamp;
			if (falloff > 16.0f)
				rng = falloff;
			else if (delay == 2 || delay == 5)
				rng = (eff_i * 1.5f > 256.0f) ? (eff_i * 1.5f) : 256.0f;
			else
				rng = (eff_i * 1.6f > 224.0f) ? (eff_i * 1.6f) : 224.0f;
			if (rng > 4096.0f)
				rng = 4096.0f;

			/* Calibrated so light=300 at d=128u gives ~0.6 display-ready irradiance for GGX highlights */
			flux = eff_i * ((delay == 2 || delay == 5) ? 42.0f : 36.0f);
			if (!wn_stricmp (classname, "junior"))
				flux *= 0.45f; /* junior lights are subtle directional fills for models/rooms */

			l->rad[0] = color[0] * flux;
			l->rad[1] = color[1] * flux;
			l->rad[2] = color[2] * flux;
			l->range = rng;
			l->style = (style >= 0 && style < 256) ? style : 0;
			l->delay = delay;
			count++;
		}
	}

	free (targets);
	return count;
}

int WN_SelectSurfaceLights (const float center[3], const float normal[3],
	const float *verts, int numverts, int vert_stride_floats,
	const wn_light_t *lights, int num_lights,
	wn_ray_vis_fn ray_vis, wn_sky_vis_fn sky_vis, void *ctx,
	int max_pick, short *out_indices)
{
	int		i, j, k, v, n_picked = 0;
	int		best_idx[16];
	float	best_e[16];

	if (!out_indices || max_pick <= 0)
		return 0;
	if (max_pick > 16)
		max_pick = 16;
	for (i = 0; i < max_pick; i++)
	{
		out_indices[i] = -1;
		best_idx[i] = -1;
		best_e[i] = 0.0f;
	}
	if (!lights || num_lights <= 0)
		return 0;

	for (i = 0; i < num_lights; i++)
	{
		const wn_light_t	*l = &lights[i];
		float				luma, energy = 0.0f;

		luma = 0.2126f * l->rad[0] + 0.7152f * l->rad[1] + 0.0722f * l->rad[2];
		if (luma <= 1e-6f)
			continue;

		if (l->kind == WN_LIGHT_DIR)
		{
			float to_sun[3], cos_n;

			to_sun[0] = -l->dir[0];
			to_sun[1] = -l->dir[1];
			to_sun[2] = -l->dir[2];
			cos_n = wn_dot3 (to_sun, normal);
			if (cos_n <= 0.02f)
				continue;
			if (sky_vis)
			{
				int seen = 0;
				float pt[3];

				for (v = -1; v < numverts && !seen; v++)
				{
					const float *src = (v < 0 || !verts) ? center : (verts + v * vert_stride_floats);
					for (k = 0; k < 3; k++)
						pt[k] = src[k] + normal[k] * 1.0f;
					if (sky_vis (ctx, pt, to_sun))
						seen = 1;
				}
				if (!seen)
					continue;
			}
			energy = luma * (cos_n > 0.2f ? cos_n : 0.2f);
		}
		else
		{
			float	to_l[3], dist2, dist, cos_n, rfrac;
			int		any_front = 0;

			if (verts && numverts > 0)
			{
				for (v = 0; v < numverts; v++)
				{
					const float *vp = verts + v * vert_stride_floats;
					float dv[3];
					dv[0] = l->pos[0] - vp[0];
					dv[1] = l->pos[1] - vp[1];
					dv[2] = l->pos[2] - vp[2];
					if (wn_dot3 (dv, normal) > 0.0f)
					{
						any_front = 1;
						break;
					}
				}
			}
			else
			{
				float dv[3];
				dv[0] = l->pos[0] - center[0];
				dv[1] = l->pos[1] - center[1];
				dv[2] = l->pos[2] - center[2];
				any_front = (wn_dot3 (dv, normal) > 0.0f);
			}
			if (!any_front)
				continue;

			to_l[0] = l->pos[0] - center[0];
			to_l[1] = l->pos[1] - center[1];
			to_l[2] = l->pos[2] - center[2];
			dist2 = wn_dot3 (to_l, to_l);
			dist = (float)sqrt ((double)dist2);
			if (l->range > 0.0f && dist > l->range + 96.0f)
				continue;

			cos_n = (dist > 1e-4f) ? (wn_dot3 (to_l, normal) / dist) : 1.0f;
			energy = luma / (dist2 + 1024.0f) * (cos_n > 0.2f ? cos_n : 0.2f);
			if (l->range > 0.0f)
			{
				rfrac = dist2 / (l->range * l->range);
				energy *= (rfrac < 1.0f) ? (1.0f - rfrac * rfrac) : 0.01f;
			}
			if (l->kind == WN_LIGHT_SPOT && dist > 1e-4f)
			{
				float cone = -wn_dot3 (l->dir, to_l) / dist * l->spot_scale + l->spot_offset;
				if (cone < 0.0f) cone = 0.0f;
				else if (cone > 1.0f) cone = 1.0f;
				if (cone <= 0.001f)
					continue;
				energy *= (cone * cone > 0.02f) ? (cone * cone) : 0.02f;
			}

			/* Quick threshold reject before expensive BSP ray check */
			if (n_picked == max_pick && energy <= best_e[max_pick - 1])
				continue;

			if (ray_vis)
			{
				int seen = 0;
				float pt[3];

				for (v = -1; v < numverts && !seen; v++)
				{
					const float *src = (v < 0 || !verts) ? center : (verts + v * vert_stride_floats);
					for (k = 0; k < 3; k++)
						pt[k] = src[k] + normal[k] * 0.5f;
					if (ray_vis (ctx, pt, l->pos, 24.0f))
						seen = 1;
				}
				if (!seen)
					continue;
			}
		}

		/* Insert into sorted top-max_pick list (descending energy, ascending index tie-break) */
		for (j = 0; j < max_pick; j++)
		{
			if (best_idx[j] < 0 || energy > best_e[j] || (energy == best_e[j] && i < best_idx[j]))
			{
				for (k = max_pick - 1; k > j; k--)
				{
					best_idx[k] = best_idx[k - 1];
					best_e[k] = best_e[k - 1];
				}
				best_idx[j] = i;
				best_e[j] = energy;
				if (n_picked < max_pick)
					n_picked++;
				break;
			}
		}
	}

	for (i = 0; i < n_picked; i++)
		out_indices[i] = (short)best_idx[i];
	return n_picked;
}

int WN_BuildFrameLightPalette (const short *const *surf_light_ptrs, const unsigned int *surf_weights,
	int num_visible_surfs, int lights_per_surf, int total_map_lights,
	int *out_palette, int max_palette, signed char *out_map_to_slot)
{
	unsigned long long	scores[WN_MAX_MAP_LIGHTS];
	int					used[WN_MAX_MAP_LIGHTS];
	int					n_used = 0, s, k, i, n_out = 0;

	if (!out_palette || !out_map_to_slot || max_palette <= 0 || total_map_lights <= 0)
		return 0;
	if (total_map_lights > WN_MAX_MAP_LIGHTS)
		total_map_lights = WN_MAX_MAP_LIGHTS;

	memset (out_map_to_slot, -1, (size_t)total_map_lights);
	if (!surf_light_ptrs || num_visible_surfs <= 0 || lights_per_surf <= 0)
		return 0;

	memset (scores, 0, (size_t)total_map_lights * sizeof (scores[0]));

	for (s = 0; s < num_visible_surfs; s++)
	{
		const short *sl = surf_light_ptrs[s];
		unsigned long long w = (surf_weights && surf_weights[s] > 0) ? (unsigned long long)surf_weights[s] : 1ull;
		if (!sl)
			continue;
		for (k = 0; k < lights_per_surf; k++)
		{
			int lid = (int)sl[k];
			if (lid < 0 || lid >= total_map_lights)
				continue;
			if (scores[lid] == 0)
				used[n_used++] = lid;
			scores[lid] += w * (unsigned long long)(lights_per_surf - k);
		}
	}

	if (n_used <= max_palette)
	{
		for (i = 0; i < n_used; i++)
		{
			int lid = used[i];
			out_palette[i] = lid;
			out_map_to_slot[lid] = (signed char)i;
		}
		return n_used;
	}

	/* Partial selection sort for top max_palette most-used lights */
	for (n_out = 0; n_out < max_palette; n_out++)
	{
		int best = n_out;
		int tmp;

		for (i = n_out + 1; i < n_used; i++)
		{
			int bi = used[best], ci = used[i];
			if (scores[ci] > scores[bi] || (scores[ci] == scores[bi] && ci < bi))
				best = i;
		}
		tmp = used[n_out];
		used[n_out] = used[best];
		used[best] = tmp;
		out_palette[n_out] = used[n_out];
		out_map_to_slot[used[n_out]] = (signed char)n_out;
	}
	return n_out;
}
