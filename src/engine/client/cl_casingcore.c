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
 * cl_casingcore.c: the view-weapon casing ejector, the engine-independent part. See cl_casingcore.h.
 *
 * Syntax of X.eject: `key = value[, value]` per line, `#` starts a comment, keys are words separated by single spaces (case and
 * extra spaces ignored). There are no blocks. At most 256 lines and 64 KB, an optional UTF-8 byte order mark. Every error is
 * reported once with its line, and a file with an error is rejected whole (the caller says so and the weapon ejects nothing). Nothing is clamped at
 * load; the only clamp is the 3 sd of a draw, which is the feature.
 */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../qcommon/q_platform.h"
#include "cl_casingcore.h"

#define CAS_PI		3.14159265358979323846

static const char *const cas_surf_names[CAS_NSURF] = { "default", "concrete", "wood", "metal", "tile", "gravel", "fabric", "snow", "water" };

#define SK(n)	(CASK_SOUND0 << (n))

static const struct { unsigned bit; const char *name; } cas_keys[] =
{
	{ CASK_MODEL, "model" }, { CASK_PORT, "port" }, { CASK_SPEED, "speed" }, { CASK_YAW, "yaw" }, { CASK_PITCH, "pitch" },
	{ CASK_SPINPITCH, "spin pitch" }, { CASK_SPINYAW, "spin yaw" }, { CASK_SPINROLL, "spin roll" }, { CASK_INHERIT, "inherit" },
	{ CASK_GRAVITY, "gravity scale" }, { CASK_RESTITUTION, "restitution" }, { CASK_FRICTION, "friction" }, { CASK_SCATTER, "scatter" },
	{ CASK_RADIUS, "radius" }, { CASK_LIFE, "life" }, { CASK_FADE, "fade" }, { CASK_MAX, "max" },
	{ CASK_SOUND0, "sound" }, { SK(CAS_SURF_CONCRETE), "sound concrete" }, { SK(CAS_SURF_WOOD), "sound wood" }, { SK(CAS_SURF_METAL), "sound metal" },
	{ SK(CAS_SURF_TILE), "sound tile" }, { SK(CAS_SURF_GRAVEL), "sound gravel" }, { SK(CAS_SURF_FABRIC), "sound fabric" },
	{ SK(CAS_SURF_SNOW), "sound snow" }, { SK(CAS_SURF_WATER), "sound water" },
	{ CASK_SOUNDSPEED, "sound speed" }, { CASK_SOUNDVOLUME, "sound volume" }, { CASK_SOUNDBOUNCES, "sound bounces" }, { CASK_HIDEMODEL, "hide model" }
};
#define CAS_NUMKEYS	((int)(sizeof(cas_keys) / sizeof(cas_keys[0])))

const char *CAS_KeyName (unsigned cask)
{
	int		i;

	for (i = 0; i < CAS_NUMKEYS; i++)
		if (cas_keys[i].bit == cask)
			return cas_keys[i].name;
	return "?";
}

void CAS_Finding (cas_def_t *def, const char *label, int line, int warn, cas_report_t report, void *ctx, const char *fmt, ...)
{
	char	text[240];
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (text, sizeof(text) - 1, fmt, ap);
	va_end (ap);
	text[sizeof(text) - 1] = 0;
	if (warn)
		def->warnings++;
	else
		def->errors++;
	if (def->nmsg < CAS_MAX_MSGS)
	{
		def->msg[def->nmsg].line = line;
		def->msg[def->nmsg].warn = warn;
		strcpy (def->msg[def->nmsg].text, text);
		def->nmsg++;
	}
	if (report)
		report (ctx, warn, label, line, text);
}

static int EndsWithI (const char *s, const char *e)
{
	size_t	a = strlen (s), b = strlen (e);

	return a >= b && !_stricmp (s + a - b, e);
}

// game-relative, no "..", no drive, no leading slash, under 64 characters, printable
static int PathOk (const char *s)
{
	const char	*p;

	if (!s[0] || strlen (s) >= CAS_MAX_PATH || strstr (s, "..") || s[0] == '/' || s[0] == '\\' || strchr (s, ':'))
		return 0;
	for (p = s; *p; p++)
		if ((unsigned char)*p < 32 || (unsigned char)*p > 126 || *p == '"' || *p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '|' || *p == '#' || *p == '\\')
			return 0;
	return 1;
}

int CAS_CheckModelName (const char *s)
{
	return PathOk (s) && (EndsWithI (s, ".mdx") || EndsWithI (s, ".md2") || EndsWithI (s, ".glb") || EndsWithI (s, ".gltf") || EndsWithI (s, ".md3"));
}

int CAS_CheckAnyModelName (const char *s)
{
	return PathOk (s) && (EndsWithI (s, ".mdx") || EndsWithI (s, ".md2") || EndsWithI (s, ".sp2") || EndsWithI (s, ".glb") || EndsWithI (s, ".gltf") || EndsWithI (s, ".md3"));
}

static int SoundNameOk (const char *s)
{
	return PathOk (s) && (EndsWithI (s, ".wav") || EndsWithI (s, ".ogg"));
}

//=============================================================================
// values

// "a, b" -> up to max items (trimmed, in place); -1: an empty item; max + 1: more than max
static int Items (char *v, char **out, int max)
{
	int		n = 0;
	char	*p = v, *q, *e;

	while (1)
	{
		q = strchr (p, ',');
		if (q)
			*q = 0;
		while (*p == ' ')
			p++;
		e = p + strlen (p);
		while (e > p && e[-1] == ' ')
			*--e = 0;
		if (!*p)
			return -1;
		if (n >= max)
			return max + 1;
		out[n++] = p;
		if (!q)
			break;
		p = q + 1;
	}
	return n;
}

static int Number (const char *s, double *v)
{
	char	*end;

	*v = strtod (s, &end);
	return end != s && !*end && *v == *v && *v > -1e9 && *v < 1e9;
}

static char	why[260];

// one number in [lo, hi]
static const char *One (char *v, double lo, double hi, int whole, float *out, const char *what)
{
	char	*it[2];
	double	a;
	int		n = Items (v, it, 1);

	if (n != 1)
	{
		_snprintf (why, sizeof(why), "expected one value: %s", what);
		return why;
	}
	if (!Number (it[0], &a))
	{
		_snprintf (why, sizeof(why), "not a number: expected %s", what);
		return why;
	}
	if (a < lo || a > hi || (whole && a != floor (a)))
	{
		_snprintf (why, sizeof(why), "out of range: expected %s", what);
		return why;
	}
	*out = (float)a;
	return NULL;
}

// MEAN, SD or MEAN (SD 0): MEAN in [mlo, mhi], SD in [0, sdhi]
static const char *Dist (char *v, double mlo, double mhi, double sdhi, cas_dist_t *out, const char *what)
{
	char	*it[3];
	double	m, s = 0;
	int		n = Items (v, it, 2);

	if (n < 1 || n > 2)
	{
		_snprintf (why, sizeof(why), "expected MEAN, SD or MEAN: %s", what);
		return why;
	}
	if (!Number (it[0], &m) || (n == 2 && !Number (it[1], &s)))
	{
		_snprintf (why, sizeof(why), "not a number: expected MEAN, SD: %s", what);
		return why;
	}
	if (m < mlo || m > mhi || s < 0 || s > sdhi)
	{
		_snprintf (why, sizeof(why), "out of range: expected %s", what);
		return why;
	}
	out->mean = (float)m;
	out->sd = (float)s;
	return NULL;
}

void CAS_Defaults (cas_def_t *d)
{
	int		i;

	memset (d, 0, sizeof(*d));
	d->speed.mean = 160;	d->speed.sd = 25;
	d->yaw.mean = -130;		d->yaw.sd = 12;
	d->pitch.mean = 14;		d->pitch.sd = 8;
	d->spin[0].mean = 7200;	d->spin[0].sd = 1500;
	d->spin[1].mean = 0;	d->spin[1].sd = 400;
	d->spin[2].mean = 900;	d->spin[2].sd = 600;
	d->inherit = 1;
	d->gravity_scale = 0.4f;
	d->restitution = 0.45f;
	d->friction = 0.35f;
	d->scatter = 0.25f;
	d->radius = 0.4f;
	d->life = 8;
	d->fade = 1;
	d->max = 32;
	d->sound_min = 25;
	d->sound_full = 200;
	d->sound_volume = 0;
	d->sound_bounces = 4;
	for (i = 0; i < 32; i++)
		d->line[i] = 0;
}

static int BitNumber (unsigned bit)
{
	int		n = 0;

	while (bit > 1)
	{
		bit >>= 1;
		n++;
	}
	return n;
}

// a key's value into def; NULL or the reason it is refused
static const char *Value (cas_def_t *d, unsigned key, char *v)
{
	char	*it[4];
	double	a;
	int		n, i, s;

	switch (key)
	{
	case CASK_MODEL:
		if (strchr (v, ','))
			return "expected one model name (a comma)";
		if (!CAS_CheckModelName (v))
		{
			_snprintf (why, sizeof(why), "'%s' is not a model name: an .mdx, .md2, .glb, .gltf or .md3 name, relative, no '..', drive, '*' or '#', printable, under %i characters", v, CAS_MAX_PATH);
			why[sizeof(why) - 1] = 0;		// (_snprintf leaves a cut-off text without its end)
			return why;
		}
		strcpy (d->model, v);
		return NULL;
	case CASK_HIDEMODEL:
		if (strchr (v, ','))
			return "expected one model name (a comma)";
		if (!CAS_CheckAnyModelName (v))
		{
			_snprintf (why, sizeof(why), "'%s' is not a model name: a model file name, relative, no '..', drive, '*' or '#', printable, under %i characters", v, CAS_MAX_PATH);
			why[sizeof(why) - 1] = 0;		// (_snprintf leaves a cut-off text without its end)
			return why;
		}
		strcpy (d->hide_model, v);
		return NULL;
	case CASK_PORT:
		n = Items (v, it, 3);
		if (n != 3)
			return "expected three numbers X, Y, Z (the port in the weapon's model space, -64 to 64 units)";
		for (i = 0; i < 3; i++)
		{
			if (!Number (it[i], &a))
				return "not a number: expected three numbers X, Y, Z (-64 to 64 units)";
			if (a < -64 || a > 64)
				return "out of range: expected three numbers X, Y, Z (-64 to 64 units)";
			d->port[i] = (float)a;
		}
		return NULL;
	case CASK_SPEED:
	{
		cas_dist_t	t;
		const char	*w = Dist (v, 0, 2000, 2000, &t, "launch speed MEAN, SD in units/s, 0 to 2000");

		if (w)
			return w;
		if (t.mean - 3 * t.sd < 0)
		{
			_snprintf (why, sizeof(why), "MEAN - 3 SD is %g: the draw would reach below 0 (the launch speed is 0 to 2000)", t.mean - 3 * t.sd);
			return why;
		}
		if (t.mean + 3 * t.sd > 2000)
		{
			_snprintf (why, sizeof(why), "MEAN + 3 SD is %g: the draw would reach above 2000 (the launch speed is 0 to 2000)", t.mean + 3 * t.sd);
			return why;
		}
		d->speed = t;
		return NULL;
	}
	case CASK_YAW:		return Dist (v, -180, 180, 60, &d->yaw, "launch yaw MEAN -180 to 180, SD 0 to 60 degrees");
	case CASK_PITCH:	return Dist (v, -90, 90, 30, &d->pitch, "launch pitch MEAN -90 to 90, SD 0 to 30 degrees");
	case CASK_SPINPITCH: return Dist (v, -20000, 20000, 20000, &d->spin[0], "spin MEAN -20000 to 20000, SD 0 to 20000 degrees/s");
	case CASK_SPINYAW:	return Dist (v, -20000, 20000, 20000, &d->spin[1], "spin MEAN -20000 to 20000, SD 0 to 20000 degrees/s");
	case CASK_SPINROLL:	return Dist (v, -20000, 20000, 20000, &d->spin[2], "spin MEAN -20000 to 20000, SD 0 to 20000 degrees/s");
	case CASK_INHERIT:	return One (v, 0, 1, 0, &d->inherit, "0 to 1");
	case CASK_GRAVITY:	return One (v, 0, 4, 0, &d->gravity_scale, "0 to 4");
	case CASK_RESTITUTION: return One (v, 0, 0.95, 0, &d->restitution, "0 to 0.95");
	case CASK_FRICTION:	return One (v, 0, 1, 0, &d->friction, "0 to 1");
	case CASK_SCATTER:	return One (v, 0, 1, 0, &d->scatter, "0 to 1");
	case CASK_RADIUS:	return One (v, 0.1, 4, 0, &d->radius, "0.1 to 4 units");
	case CASK_LIFE:		return One (v, 0.5, 60, 0, &d->life, "0.5 to 60 seconds");
	case CASK_FADE:		return One (v, 0, 60, 0, &d->fade, "0 to the life, at most 60 seconds");
	case CASK_MAX:
	{
		float	f;
		const char	*w = One (v, 1, 64, 1, &f, "a whole number from 1 to 64");

		if (!w)
			d->max = (int)f;
		return w;
	}
	case CASK_SOUNDSPEED:
		n = Items (v, it, 2);
		if (n != 2)
			return "expected two numbers MIN, FULL (incoming normal speeds in units/s, 0 to 2000)";
		{
			double	b;

			if (!Number (it[0], &a) || !Number (it[1], &b))
				return "not a number: expected two numbers MIN, FULL (0 to 2000)";
			if (a < 0 || a > 2000 || b < 0 || b > 2000)
				return "out of range: expected two numbers MIN, FULL (0 to 2000)";
			if (a >= b)
				return "MIN must be below FULL";
			d->sound_min = (float)a;
			d->sound_full = (float)b;
		}
		return NULL;
	case CASK_SOUNDVOLUME: return One (v, -60, 6, 0, &d->sound_volume, "decibels from -60 to 6");
	case CASK_SOUNDBOUNCES:
	{
		float	f;
		const char	*w = One (v, 1, 16, 1, &f, "a whole number from 1 to 16");

		if (!w)
			d->sound_bounces = (int)f;
		return w;
	}
	}
	// the sound keys
	for (s = 0; s < CAS_NSURF; s++)
		if (key == SK(s))
		{
			if (strchr (v, ','))
				return "expected one sound name (a comma)";
			if (!SoundNameOk (v))
			{
				_snprintf (why, sizeof(why), "'%s' is not a sound name: a .wav or .ogg name below sound/, relative, no '..', drive, '*' or '#', printable, under %i characters", v, CAS_MAX_PATH);
				why[sizeof(why) - 1] = 0;		// (_snprintf leaves a cut-off text without its end)
				return why;
			}
			strcpy (d->sound[s], v);
			return NULL;
		}
	return "unknown key";
}

//=============================================================================
// the parser

int CAS_Parse (const char *text, int len, const char *label, cas_def_t *def, cas_report_t report, void *ctx)
{
	const char	*p = text, *end = text + len;
	int			lineno = 0, k;
	unsigned	seen = 0;		// keys with a line of their own, right or wrong: a wrong 'model' is not also reported as missing

	CAS_Defaults (def);
	if (len > CAS_MAX_TEXT)
	{
		CAS_Finding (def, label, 0, 0, report, ctx, "larger than 64 KB (%i bytes)", len);
		return def->errors;
	}
	if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3;
	while (p < end)
	{
		char		line[512], *q, *e, *key, *val, *eq, norm[64];
		int			n = 0, j;
		unsigned	bit;
		const char	*w;

		while (p < end && *p != '\n')
		{
			if (n < (int)sizeof(line) - 1)
				line[n++] = *p;
			p++;
		}
		if (p < end)
			p++;
		line[n] = 0;
		lineno++;
		if (lineno > CAS_MAX_LINES)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "more than %i lines", CAS_MAX_LINES);
			break;
		}
		if ((int)strlen (line) != n)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "a zero byte: not a text file");
			break;
		}
		q = strchr (line, '#');
		if (q)
			*q = 0;
		for (q = line; *q; q++)
			if (*q == '\t' || *q == '\r')
				*q = ' ';
		key = line;
		while (*key == ' ')
			key++;
		e = key + strlen (key);
		while (e > key && e[-1] == ' ')
			*--e = 0;
		if (!*key)
			continue;
		eq = strchr (key, '=');
		if (!eq)
		{
			if (e[-1] == ':')
				CAS_Finding (def, label, lineno, 0, report, ctx, "a block line: an .eject file has no blocks, only 'key = value' lines");
			else
				CAS_Finding (def, label, lineno, 0, report, ctx, "expected 'key = value'");
			continue;
		}
		*eq = 0;
		val = eq + 1;
		e = eq;
		while (e > key && e[-1] == ' ')
			*--e = 0;
		while (*val == ' ')
			val++;
		for (j = 0, q = key; *q && j < (int)sizeof(norm) - 1; q++)
		{
			if (*q == ' ' && (j == 0 || norm[j - 1] == ' '))
				continue;
			norm[j++] = (char)tolower ((unsigned char)*q);
		}
		norm[j] = 0;
		for (k = 0; k < CAS_NUMKEYS; k++)
			if (!strcmp (norm, cas_keys[k].name))
				break;
		if (k == CAS_NUMKEYS)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "unknown key '%s'", norm);
			continue;
		}
		bit = cas_keys[k].bit;
		if (!(def->keys & bit))
			seen |= bit;
		if (!*val)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "'%s': no value", norm);
			continue;
		}
		if (def->keys & bit)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "'%s' is written twice", norm);
			continue;
		}
		w = Value (def, bit, val);
		if (w)
		{
			CAS_Finding (def, label, lineno, 0, report, ctx, "'%s': %s", norm, w);
			continue;
		}
		def->keys |= bit;
		def->line[BitNumber (bit)] = lineno;
	}

	// rules over the whole file
	if (!(def->keys & CASK_MODEL) && !(seen & CASK_MODEL))
		CAS_Finding (def, label, 0, 0, report, ctx, "'model' is missing (the casing's model)");
	if (!(def->keys & CASK_PORT) && !(seen & CASK_PORT))
		CAS_Finding (def, label, 0, 0, report, ctx, "'port' is missing (the ejection port in the weapon's model space)");
	if (def->fade > def->life)
	{
		int		ln = (def->keys & CASK_FADE) ? def->line[BitNumber (CASK_FADE)] : (def->keys & CASK_LIFE) ? def->line[BitNumber (CASK_LIFE)] : 0;

		CAS_Finding (def, label, ln, 0, report, ctx, "'fade' (%g%s) is above 'life' (%g%s)", def->fade, (def->keys & CASK_FADE) ? "" : ", the default", def->life,
			(def->keys & CASK_LIFE) ? "" : ", the default");
	}
	return def->errors;
}

int CAS_CheckFiles (cas_def_t *def, const char *label, cas_exists_t exists, void *ectx, cas_report_t report, void *ctx)
{
	int		before = def->errors, s, t;

	if ((def->keys & CASK_MODEL) && !exists (ectx, 0, def->model))
		CAS_Finding (def, label, def->line[BitNumber (CASK_MODEL)], 0, report, ctx, "'model': %s does not exist", def->model);
	for (s = 0; s < CAS_NSURF; s++)
	{
		if (!def->sound[s][0])
			continue;
		for (t = 0; t < s; t++)
			if (!_stricmp (def->sound[t], def->sound[s]))
				break;
		if (t < s)
			continue;		// the same sound twice: judged once
		if (!exists (ectx, 1, def->sound[s]))
			CAS_Finding (def, label, def->line[BitNumber (SK(s))], 0, report, ctx, "'%s': sound/%s does not exist", s ? CAS_KeyName (SK(s)) : "sound", def->sound[s]);
	}
	return def->errors - before;
}

//=============================================================================
// the generator

unsigned CAS_Seed (const char *name)
{
	unsigned	h = 2166136261u;

	for (; *name; name++)
		h = (h ^ (unsigned char)tolower ((unsigned char)*name)) * 16777619u;
	return h ? h : 0x9E3779B9u;
}

unsigned CAS_Rand (cas_rng_t *r)
{
	unsigned	x = r->s;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	r->s = x;
	return x;
}

float CAS_Rand01 (cas_rng_t *r)
{
	return (float)(CAS_Rand (r) >> 8) * (1.0f / 16777216.0f);
}

double CAS_Normal (cas_rng_t *r)
{
	unsigned	w1 = CAS_Rand (r), w2 = CAS_Rand (r);
	double		u1 = ((double)(w1 >> 8) + 1.0) / 16777216.0, u2 = (double)(w2 >> 8) / 16777216.0;
	double		z = sqrt (-2.0 * log (u1)) * cos (2.0 * CAS_PI * u2);

	return z > 3.0 ? 3.0 : z < -3.0 ? -3.0 : z;
}

void CAS_Draw (cas_rng_t *r, const cas_def_t *d, cas_draw_t *out)
{
	out->speed = (float)(d->speed.mean + d->speed.sd * CAS_Normal (r));
	out->yaw = (float)(d->yaw.mean + d->yaw.sd * CAS_Normal (r));
	out->pitch = (float)(d->pitch.mean + d->pitch.sd * CAS_Normal (r));
	out->spin[0] = (float)(d->spin[0].mean + d->spin[0].sd * CAS_Normal (r));
	out->spin[1] = (float)(d->spin[1].mean + d->spin[1].sd * CAS_Normal (r));
	out->spin[2] = (float)(d->spin[2].mean + d->spin[2].sd * CAS_Normal (r));
	out->seed = CAS_Rand (r);
	if (!out->seed)
		out->seed = 0x9E3779B9u;
}

//=============================================================================
// the view mapping

void CAS_EntityMatrix (const float *angles, float *r9)
{
	double	yaw = angles[1] * (CAS_PI / 180.0), pitch = angles[0] * (CAS_PI / 180.0), roll = -angles[2] * (CAS_PI / 180.0);
	double	cy = cos (yaw), sy = sin (yaw), cp = cos (pitch), sp = sin (pitch), cr = cos (roll), sr = sin (roll);

	// R = Rz (yaw) * Ry (pitch) * Rx (-roll), the matrix R_RotateForEntity and the rigid layers end up with (gl_rmdraw.c RM_RigidApply)
	r9[0] = (float)(cy * cp);	r9[1] = (float)(cy * sp * sr - sy * cr);	r9[2] = (float)(cy * sp * cr + sy * sr);
	r9[3] = (float)(sy * cp);	r9[4] = (float)(sy * sp * sr + cy * cr);	r9[5] = (float)(sy * sp * cr - cy * sr);
	r9[6] = (float)(-sp);		r9[7] = (float)(cp * sr);					r9[8] = (float)(cp * cr);
}

static void Mul (const float *r, const float *p, float *o)
{
	o[0] = r[0] * p[0] + r[1] * p[1] + r[2] * p[2];
	o[1] = r[3] * p[0] + r[4] * p[1] + r[5] * p[2];
	o[2] = r[6] * p[0] + r[7] * p[1] + r[8] * p[2];
}

static float Dot (const float *a, const float *b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void CAS_LaunchDir (float speed, float yaw, float pitch, float *vmodel)
{
	double	y = yaw * (CAS_PI / 180.0), p = pitch * (CAS_PI / 180.0);

	vmodel[0] = (float)(speed * cos (p) * cos (y));
	vmodel[1] = (float)(speed * cos (p) * sin (y));
	vmodel[2] = (float)(speed * sin (p));
}

void CAS_ToWorld (const cas_view_t *v, const float *port, const float *vmodel, float inherit, float *pos, float *vel)
{
	float	rg[9], rr[9], p1[3], v1[3], W[3], d[3], e[3], g[3];
	int		i;

	CAS_EntityMatrix (v->gun_angles, rg);
	if (v->has_rigid)
	{
		CAS_EntityMatrix (v->rig_ang, rr);
		Mul (rr, port, p1);
		Mul (rr, vmodel, v1);
		for (i = 0; i < 3; i++)
			p1[i] += v->rig_off[i];
	}
	else
	{
		for (i = 0; i < 3; i++)
		{
			p1[i] = port[i];
			v1[i] = vmodel[i];
		}
	}
	Mul (rg, p1, d);
	for (i = 0; i < 3; i++)
		W[i] = v->gun_origin[i] + d[i];
	for (i = 0; i < 3; i++)
		d[i] = W[i] - v->vieworg[i];
	e[0] = Dot (d, v->fwd);
	e[1] = Dot (d, v->left);
	e[2] = Dot (d, v->up);
	if (v->lefthand)
		e[1] = -e[1];
	e[1] *= v->k;
	e[2] *= v->k;
	for (i = 0; i < 3; i++)
		pos[i] = v->vieworg[i] + v->fwd[i] * e[0] + v->left[i] * e[1] + v->up[i] * e[2];
	Mul (rg, v1, g);
	e[0] = Dot (g, v->fwd);
	e[1] = Dot (g, v->left);
	e[2] = Dot (g, v->up);
	if (v->lefthand)
		e[1] = -e[1];
	for (i = 0; i < 3; i++)
		vel[i] = v->fwd[i] * e[0] + v->left[i] * e[1] + v->up[i] * e[2] + inherit * v->player_vel[i];
}

//=============================================================================
// the integrator

void CAS_Init (cas_t *c, const cas_def_t *def, int t0_ms, const float *pos, const float *vel, const float *ang0, const cas_draw_t *draw, int lefthand)
{
	int		i;

	memset (c, 0, sizeof(*c));
	c->state = CAS_FLYING;
	c->t0 = t0_ms;
	c->end_ms = t0_ms + (int)floor (def->life * 1000.0 + 0.5);
	c->fade_ms = (int)floor (def->fade * 1000.0 + 0.5);
	for (i = 0; i < 3; i++)
	{
		c->pos[i] = c->oldpos[i] = pos[i];
		c->vel[i] = vel[i];
		c->ang[i] = c->oldang[i] = ang0[i];
		c->avel[i] = draw->spin[i];
	}
	if (lefthand)
	{
		c->avel[1] = -c->avel[1];		// the mirror: flat and about the long axis turn the other way (end over end does not)
		c->avel[2] = -c->avel[2];
	}
	c->rng.s = draw->seed ? draw->seed : 0x9E3779B9u;
}

static void Tangents (const float *n, float *t1, float *t2)
{
	float	a[3] = { 0, 0, 0 }, l;

	if (fabs (n[2]) < 0.9f)
		a[2] = 1;
	else
		a[0] = 1;
	t1[0] = n[1] * a[2] - n[2] * a[1];
	t1[1] = n[2] * a[0] - n[0] * a[2];
	t1[2] = n[0] * a[1] - n[1] * a[0];
	l = (float)sqrt (Dot (t1, t1));
	t1[0] /= l; t1[1] /= l; t1[2] /= l;
	t2[0] = n[1] * t1[2] - n[2] * t1[1];
	t2[1] = n[2] * t1[0] - n[0] * t1[2];
	t2[2] = n[0] * t1[1] - n[1] * t1[0];
}

// one impact: the bounce, the scatter, the spins, the rest; returns the incoming normal speed
static void Impact (cas_t *c, const cas_def_t *d, const cas_trace_t *tr, int t_ms, cas_impact_t *imp)
{
	const float	*n = tr->normal;
	float		s = -Dot (c->vel, n), vt[3], t1[3], t2[3], sd, z1, z2, vn;
	int			i;

	for (i = 0; i < 3; i++)
		vt[i] = c->vel[i] + n[i] * s;		// the part along the surface
	for (i = 0; i < 3; i++)
		vt[i] *= (1 - d->friction);
	z1 = (float)CAS_Normal (&c->rng);			// always drawn, so the stream does not depend on the constants
	z2 = (float)CAS_Normal (&c->rng);
	Tangents (n, t1, t2);
	sd = d->scatter * s;
	for (i = 0; i < 3; i++)
		vt[i] += t1[i] * (sd * z1) + t2[i] * (sd * z2);
	vn = d->restitution * s;
	for (i = 0; i < 3; i++)
		c->avel[i] *= d->restitution;
	c->impacts++;
	imp->t_ms = t_ms;
	for (i = 0; i < 3; i++)
	{
		imp->point[i] = tr->endpos[i];
		imp->normal[i] = n[i];
	}
	imp->speed = s;
	imp->surf = CAS_SurfaceClass (tr->surfflags);
	imp->audible = 0;
	if (s >= d->sound_min)
	{
		c->audible++;
		imp->audible = c->audible <= d->sound_bounces;
	}
	imp->rest = 0;
	c->on_brush = tr->brush;
	if (n[2] >= 0.7f && vn < 20.0f)
	{
		vn = 0;
		c->grounded = 1;
		c->gn[0] = n[0]; c->gn[1] = n[1]; c->gn[2] = n[2];
		if (sqrt (Dot (vt, vt)) < 10.0f)
		{
			// at rest: velocity and spin 0, lying flat
			c->vel[0] = c->vel[1] = c->vel[2] = 0;
			c->avel[0] = c->avel[1] = c->avel[2] = 0;
			c->ang[0] = c->oldang[0] = 0;
			c->state = CAS_REST;
			imp->rest = 1;
			if (tr->brush)
			{
				// the lift may leave: the fade starts at once
				int		e = t_ms + c->fade_ms;

				if (e < c->end_ms)
					c->end_ms = e;
			}
			return;
		}
	}
	for (i = 0; i < 3; i++)
		c->vel[i] = vt[i] + n[i] * vn;
}

static void Step (cas_t *c, const cas_def_t *d, float gravity, cas_trace_fn trace, void *tctx, cas_impact_t *out, int maxout, int *nout)
{
	const float	h = CAS_STEP_MS * 0.001f;
	float		end[3];
	cas_trace_t	tr;
	int			i;

	c->oldang[0] = c->ang[0]; c->oldang[1] = c->ang[1]; c->oldang[2] = c->ang[2];
	for (i = 0; i < 3; i++)
		c->oldpos[i] = c->pos[i];
	if (c->grounded)
	{
		// a ground check: is the surface still under it? (Quake II's box trace stops 1/32 unit short of a surface and misses one it starts within that
		// distance of, so a casing pushed into the floor by the gravity every step would sink through it)
		for (i = 0; i < 3; i++)
			end[i] = c->pos[i] - c->gn[i] * 0.125f;
		memset (&tr, 0, sizeof(tr));
		tr.fraction = 1;
		trace (tctx, c->pos, end, d->radius, &tr);
		if (tr.startsolid)
		{
			c->state = CAS_DEAD;
			return;
		}
		if (tr.fraction >= 1)
			c->grounded = 0;
		else
			c->on_brush = tr.brush;
	}
	c->vel[2] -= d->gravity_scale * gravity * h;
	if (c->grounded)
	{
		float	vn = Dot (c->vel, c->gn), sp;

		if (vn < 0)
			for (i = 0; i < 3; i++)
				c->vel[i] -= c->gn[i] * vn;
		// sliding on it: the friction every step it is in contact; a casing that slows below 10 units/s rests
		for (i = 0; i < 3; i++)
			c->vel[i] *= (1 - d->friction);
		sp = (float)sqrt (Dot (c->vel, c->vel));
		if (sp < 10.0f)
		{
			int		t_ms = c->t0 + (c->nstep + 1) * CAS_STEP_MS;

			c->vel[0] = c->vel[1] = c->vel[2] = 0;
			c->avel[0] = c->avel[1] = c->avel[2] = 0;
			c->ang[0] = c->oldang[0] = 0;
			c->state = CAS_REST;
			if (c->on_brush)
			{
				int		e = t_ms + c->fade_ms;

				if (e < c->end_ms)
					c->end_ms = e;
			}
			if (*nout < maxout)
			{
				cas_impact_t	*r = &out[(*nout)++];

				memset (r, 0, sizeof(*r));
				r->t_ms = t_ms;
				for (i = 0; i < 3; i++)
				{
					r->point[i] = c->pos[i];
					r->normal[i] = c->gn[i];
				}
				r->surf = CAS_SURF_DEFAULT;
				r->rest = 1;
			}
			return;
		}
		for (i = 0; i < 3; i++)
			c->avel[i] *= (1 - d->friction * 0.5f);		// a casing sliding on a surface loses its spin with its speed
	}
	for (i = 0; i < 3; i++)
		end[i] = c->pos[i] + c->vel[i] * h;
	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1;
	trace (tctx, c->pos, end, d->radius, &tr);
	if (tr.startsolid)
	{
		c->state = CAS_DEAD;
		return;
	}
	if (tr.fraction >= 1)
	{
		for (i = 0; i < 3; i++)
			c->pos[i] = end[i];
	}
	else
	{
		cas_impact_t	imp;
		float			rem = 1 - tr.fraction;
		int				t_ms = c->t0 + (int)floor ((c->nstep + tr.fraction) * CAS_STEP_MS);

		for (i = 0; i < 3; i++)
			c->pos[i] = tr.endpos[i];
		if (-Dot (c->vel, tr.normal) > 0)
		{
			Impact (c, d, &tr, t_ms, &imp);
			if (*nout < maxout)
				out[(*nout)++] = imp;
		}
		if (c->state == CAS_FLYING && rem > 0)
		{
			// the rest of the step is spent along the new velocity
			cas_trace_t		t2;

			for (i = 0; i < 3; i++)
				end[i] = c->pos[i] + c->vel[i] * h * rem;
			memset (&t2, 0, sizeof(t2));
			t2.fraction = 1;
			trace (tctx, c->pos, end, d->radius, &t2);
			if (!t2.startsolid)
			{
				if (t2.fraction >= 1)
				{
					for (i = 0; i < 3; i++)
						c->pos[i] = end[i];
				}
				else
					for (i = 0; i < 3; i++)
						c->pos[i] = t2.endpos[i];
			}
		}
	}
	if (c->state == CAS_FLYING)
		for (i = 0; i < 3; i++)
			c->ang[i] += c->avel[i] * h;
}

int CAS_Advance (cas_t *c, const cas_def_t *def, int now_ms, float world_gravity, cas_trace_fn trace, void *tctx, cas_impact_t *out, int maxout, int *nout)
{
	int		due, todo, done = 0, i;
	int		n0 = 0;

	if (!nout)
		nout = &n0;
	*nout = 0;
	if (c->state != CAS_FLYING)
		return 0;
	if (now_ms < c->t0)
		return 0;
	due = (now_ms - c->t0) / CAS_STEP_MS;
	if (due <= c->nstep)
		return 0;
	todo = due - c->nstep;
	if (todo > CAS_MAX_STEPS)
	{
		int		skip = todo - CAS_MAX_STEPS;

		c->nstep += skip;
		c->dropped += skip;
		for (i = 0; i < 3; i++)
		{
			c->oldpos[i] = c->pos[i];
			c->oldang[i] = c->ang[i];
		}
		todo = CAS_MAX_STEPS;
	}
	while (todo-- > 0 && c->state == CAS_FLYING)
	{
		Step (c, def, world_gravity, trace, tctx, out, maxout, nout);
		c->nstep++;
		done++;
	}
	return done;
}

void CAS_Sample (const cas_t *c, int now_ms, float *pos, float *ang, float *alpha)
{
	float	f = 0;
	int		i;

	if (c->state == CAS_FLYING)
	{
		f = (float)((now_ms - c->t0) - c->nstep * CAS_STEP_MS) / CAS_STEP_MS;
		f = f < 0 ? 0 : f > 1 ? 1 : f;
	}
	else if (c->state == CAS_REST)
		f = 1;
	for (i = 0; i < 3; i++)
	{
		pos[i] = c->oldpos[i] + (c->pos[i] - c->oldpos[i]) * f;
		ang[i] = c->oldang[i] + (c->ang[i] - c->oldang[i]) * f;
	}
	*alpha = 1;
	if (c->fade_ms > 0 && now_ms > c->end_ms - c->fade_ms)
	{
		float	a = (float)(c->end_ms - now_ms) / c->fade_ms;

		*alpha = a < 0 ? 0 : a > 1 ? 1 : a;
	}
}

int CAS_Done (const cas_t *c, int now_ms)
{
	return c->state == CAS_DEAD || now_ms >= c->end_ms;
}

//=============================================================================
// surfaces and sound

int CAS_SurfaceClass (int f)
{
	if (f & CASF_CONCRETE)
		return CAS_SURF_CONCRETE;
	if (f & CASF_FABRIC)
		return CAS_SURF_FABRIC;
	if (f & CASF_GRAVEL)
		return CAS_SURF_GRAVEL;
	if (f & (CASF_METAL | CASF_METAL_L))
		return CAS_SURF_METAL;
	if (f & CASF_SNOW)
		return CAS_SURF_SNOW;
	if (f & CASF_TILE)
		return CAS_SURF_TILE;
	if (f & CASF_WOOD)
		return CAS_SURF_WOOD;
	if (f & CASF_WATER)
		return CAS_SURF_WATER;
	return CAS_SURF_DEFAULT;
}

const char *CAS_SurfaceName (int surf)
{
	return surf >= 0 && surf < CAS_NSURF ? cas_surf_names[surf] : "?";
}

const char *CAS_SoundFor (const cas_def_t *def, int surf)
{
	if (surf > 0 && surf < CAS_NSURF && def->sound[surf][0])
		return def->sound[surf];
	return def->sound[0];
}

float CAS_ImpactGain (const cas_def_t *def, float speed)
{
	float	g;

	if (speed < def->sound_min)
		return 0;
	g = speed / def->sound_full;
	if (g > 1)
		g = 1;
	if (def->sound_volume != 0)
		g *= (float)pow (10.0, def->sound_volume / 20.0);
	return g;
}
