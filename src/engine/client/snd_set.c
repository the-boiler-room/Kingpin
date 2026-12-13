/*
Copyright (C) 2026 The kp-engine contributors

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
 * snd_set.c: layered sound sets, the engine-independent part. See snd_set.h.
 *
 * Syntax: `key = value[, value]` per line, `#` starts a comment, keys are words separated by single spaces (case and extra
 * spaces ignored), `layer NAME:` starts a block. Keys outside a block are the set keys (`use`, `variation`) and the defaults of every layer;
 * a file without blocks is one layer. At most 256 lines and 64 KB, an optional UTF-8 byte order mark. Error policy (18.2): every error is
 * reported once with its line, and a file with an error is rejected whole (the caller says so and plays the original).
 */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snd_set.h"

#ifndef _WIN32
#define _stricmp	strcasecmp
#define _snprintf	snprintf
#define _vsnprintf	vsnprintf
#endif

static const struct { unsigned bit; const char *name; } ss_keys[] =
{
	{ SSK_USE, "use" }, { SSK_VARIATION, "variation" }, { SSK_FILES, "files" }, { SSK_PICK, "pick" }, { SSK_VOLUME, "volume" },
	{ SSK_PITCH, "pitch" }, { SSK_LISTENER, "listener" }, { SSK_CHANNEL, "channel" }, { SSK_VOICES, "voices" },
	{ SSK_CUTFADE, "cut fade" }, { SSK_DELAY, "delay" }, { SSK_FADEIN, "fade in" }, { SSK_FADEOUT, "fade out" },
	{ SSK_ENVIRONMENT, "environment" }, { SSK_LAYERBLOCK, "layer" }
};
#define SS_NUMKEYS	((int)(sizeof(ss_keys) / sizeof(ss_keys[0])))

const char *SS_KeyName (unsigned ssk)
{
	int		i;

	for (i = 0; i < SS_NUMKEYS; i++)
		if (ss_keys[i].bit == ssk)
			return ss_keys[i].name;
	return "?";
}

void SS_Finding (ss_set_t *set, const char *label, int line, int warn, ss_report_t report, void *ctx, const char *fmt, ...)
{
	char	text[200];
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (text, sizeof(text) - 1, fmt, ap);
	va_end (ap);
	text[sizeof(text) - 1] = 0;
	if (warn)
		set->warnings++;
	else
		set->errors++;
	if (set->nmsg < SS_MAX_MSGS)
	{
		set->msg[set->nmsg].line = line;
		set->msg[set->nmsg].warn = warn;
		strcpy (set->msg[set->nmsg].text, text);
		set->nmsg++;
	}
	if (report)
		report (ctx, warn, label, line, text);
}

static int EndsWithI (const char *s, const char *e)
{
	size_t	a = strlen (s), b = strlen (e);

	return a >= b && !_stricmp (s + a - b, e);
}

// game-relative, no "..", no drive, no leading slash, under 64 characters, printable; and a sound file name
int SS_CheckPath (const char *s)
{
	const char	*p;

	if (!s[0] || strlen (s) >= SS_MAX_PATH || strstr (s, "..") || s[0] == '/' || s[0] == '\\' || strchr (s, ':'))
		return 0;
	for (p = s; *p; p++)
		if ((unsigned char)*p < 32 || (unsigned char)*p > 126 || *p == '"' || *p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '|' || *p == '#')
			return 0;
	return EndsWithI (s, ".wav") || EndsWithI (s, ".ogg");
}

//=============================================================================
// values

// "a, b" -> up to max items (trimmed, in place); -1: an empty item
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

static int Word (const char *v, const char *const *names, int n)
{
	int		i;

	for (i = 0; i < n; i++)
		if (!_stricmp (v, names[i]))
			return i;
	return -1;
}

// one or two numbers in [lo, hi], the second not below the first; one number means both
static const char *Range (char *v, double lo, double hi, float *out, int need_two, const char *what)
{
	static char	why[160];
	char		*it[4];
	double		a, b;
	int			n = Items (v, it, 2);

	if (n < 1 || n > 2 || (need_two && n != 2))
	{
		_snprintf (why, sizeof(why), need_two ? "expected two numbers, %s" : "expected one or two numbers, %s", what);
		return why;
	}
	if (!Number (it[0], &a) || (n == 2 && !Number (it[1], &b)))
	{
		_snprintf (why, sizeof(why), "not a number: expected %s", what);
		return why;
	}
	if (n == 1)
		b = a;
	if (a < lo || a > hi || b < lo || b > hi)
	{
		_snprintf (why, sizeof(why), "out of range: expected %s", what);
		return why;
	}
	if (b < a || (need_two && b <= a))
	{
		_snprintf (why, sizeof(why), need_two ? "the second number must be larger than the first (%s)" : "the second number must not be smaller than the first (%s)", what);
		return why;
	}
	out[0] = (float)a;
	out[1] = (float)b;
	return NULL;
}

static void LayerDefaults (ss_layer_t *L)
{
	memset (L, 0, sizeof(*L));
	L->pick = SS_TOGETHER;
	L->listener = SS_ANY;
	L->channel = SS_ORIGINAL;
	L->voices = 2;
	L->cut_fade_ms = 5;
	L->env = SS_ENV_ANY;
}

static const char *const ss_variation[] = { "shuffle", "random", "sequence" };
static const char *const ss_pick[] = { "together", "own" };
static const char *const ss_listener[] = { "any", "own", "other" };
static const char *const ss_channel[] = { "original", "free" };
static const char *const ss_env[] = { "any", "indoor", "outdoor" };

// a layer key's value into L; NULL or the reason it is refused
static const char *LayerValue (ss_layer_t *L, unsigned key, char *v)
{
	static char	why[200];
	char		*it[SS_MAX_FILES + 2];
	double		d;
	int			n, i;

	switch (key)
	{
	case SSK_FILES:
		n = Items (v, it, SS_MAX_FILES);
		if (n < 1)
			return "expected 1 to 16 sound names separated by commas (an empty name)";
		if (n > SS_MAX_FILES)
			return "more than 16 files";
		for (i = 0; i < n; i++)
		{
			if (!SS_CheckPath (it[i]))
			{
				_snprintf (why, sizeof(why), "'%s' is not a sound name: a .wav or .ogg name below sound/, relative, no '..', drive, '*' or '#', printable, under %i characters",
					it[i], SS_MAX_PATH);
				return why;
			}
			strcpy (L->files[i], it[i]);
		}
		L->nfiles = n;
		return NULL;
	case SSK_PICK:
		i = Word (v, ss_pick, 2);
		if (i < 0)
			return "expected together or own";
		L->pick = i;
		return NULL;
	case SSK_VOLUME:
		return Range (v, -60, 6, L->vol, 0, "decibels from -60 to 6");
	case SSK_PITCH:
		return Range (v, -1200, 1200, L->cents, 0, "cents from -1200 to 1200");
	case SSK_LISTENER:
		i = Word (v, ss_listener, 3);
		if (i < 0)
			return "expected any, own or other";
		L->listener = i;
		return NULL;
	case SSK_CHANNEL:
		i = Word (v, ss_channel, 2);
		if (i < 0)
			return "expected original or free";
		L->channel = i;
		return NULL;
	case SSK_VOICES:
		if (!Number (v, &d) || d != floor (d) || d < 1 || d > SS_MAX_VOICES)
			return "expected a whole number from 1 to 8";
		L->voices = (int)d;
		return NULL;
	case SSK_CUTFADE:
		if (!Number (v, &d) || d < 0 || d > 500)
			return "expected milliseconds from 0 to 500";
		L->cut_fade_ms = (float)d;
		return NULL;
	case SSK_DELAY:
		if (!Number (v, &d) || d < 0 || d > 2000)
			return "expected milliseconds from 0 to 2000";
		L->delay_ms = (float)d;
		return NULL;
	case SSK_FADEIN:
	case SSK_FADEOUT:
	{
		const char	*w = Range (v, 0, 10000, key == SSK_FADEIN ? L->fade_in : L->fade_out, 1, "two distances D0, D1 from 0 to 10000 units, D0 < D1");

		if (!w)
		{
			if (key == SSK_FADEIN)
				L->has_fade_in = 1;
			else
				L->has_fade_out = 1;
		}
		return w;
	}
	case SSK_ENVIRONMENT:
		i = Word (v, ss_env, 3);
		if (i < 0)
			return "expected any, indoor or outdoor";
		L->env = i;
		return NULL;
	}
	return "unknown key";
}

static void LayerCopyKey (ss_layer_t *dst, const ss_layer_t *src, unsigned key)
{
	switch (key)
	{
	case SSK_FILES:			dst->nfiles = src->nfiles; memcpy (dst->files, src->files, sizeof(dst->files)); break;
	case SSK_PICK:			dst->pick = src->pick; break;
	case SSK_VOLUME:		dst->vol[0] = src->vol[0]; dst->vol[1] = src->vol[1]; break;
	case SSK_PITCH:			dst->cents[0] = src->cents[0]; dst->cents[1] = src->cents[1]; break;
	case SSK_LISTENER:		dst->listener = src->listener; break;
	case SSK_CHANNEL:		dst->channel = src->channel; break;
	case SSK_VOICES:		dst->voices = src->voices; break;
	case SSK_CUTFADE:		dst->cut_fade_ms = src->cut_fade_ms; break;
	case SSK_DELAY:			dst->delay_ms = src->delay_ms; break;
	case SSK_FADEIN:		dst->has_fade_in = src->has_fade_in; dst->fade_in[0] = src->fade_in[0]; dst->fade_in[1] = src->fade_in[1]; break;
	case SSK_FADEOUT:		dst->has_fade_out = src->has_fade_out; dst->fade_out[0] = src->fade_out[0]; dst->fade_out[1] = src->fade_out[1]; break;
	case SSK_ENVIRONMENT:	dst->env = src->env; break;
	}
}

#define LAYER_KEYS	(SSK_FILES | SSK_PICK | SSK_VOLUME | SSK_PITCH | SSK_LISTENER | SSK_CHANNEL | SSK_VOICES | SSK_CUTFADE | SSK_DELAY | SSK_FADEIN | SSK_FADEOUT | SSK_ENVIRONMENT)

//=============================================================================
// the parser

int SS_Parse (const char *text, int len, const char *label, const char *self, ss_set_t *set, ss_report_t report, void *ctx)
{
	const char	*p = text, *end = text + len;
	int			lineno = 0, block = -1, nblocks = 0, i, k;
	ss_layer_t	defaults;
	unsigned	def_keys = 0, block_keys = 0;
	ss_layer_t	*blocks;

	memset (set, 0, sizeof(*set));
	set->variation = SS_SHUFFLE;
	LayerDefaults (&defaults);
	blocks = set->layers;
	if (len > SS_MAX_TEXT)
	{
		SS_Finding (set, label, 0, 0, report, ctx, "larger than 64 KB (%i bytes)", len);
		return set->errors;
	}
	if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3;
	while (p < end)
	{
		char		line[512], *q, *e, *key, *val, *eq, norm[64];
		int			n = 0, j;
		unsigned	bit = 0;
		const char	*why = NULL;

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
		if (lineno > SS_MAX_LINES)
		{
			SS_Finding (set, label, lineno, 0, report, ctx, "more than %i lines", SS_MAX_LINES);
			break;
		}
		if (memchr (line, 0, n) != NULL && (int)strlen (line) != n)
		{
			SS_Finding (set, label, lineno, 0, report, ctx, "a zero byte: not a text file");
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
			// layer NAME:
			if (!_strnicmp (key, "layer", 5) && key[5] == ' ' && e[-1] == ':')
			{
				char	*nm = key + 6;

				e[-1] = 0;
				while (*nm == ' ')
					nm++;
				e = nm + strlen (nm);
				while (e > nm && e[-1] == ' ')
					*--e = 0;
				if (!*nm || strlen (nm) >= 32 || strchr (nm, ' ') || strchr (nm, ',') || strchr (nm, '='))
					why = "expected 'layer NAME:' (a name of up to 31 characters, no spaces)";
				else if (nblocks >= SS_MAX_LAYERS)
					why = "more than 8 layers";
				else
				{
					for (j = 0; j < nblocks; j++)
						if (!_stricmp (blocks[j].name, nm))
							break;
					if (j < nblocks)
						why = "a layer of this name is declared twice";
					else
					{
						block = nblocks++;
						memset (&blocks[block], 0, sizeof(blocks[block]));
						strcpy (blocks[block].name, nm);
						blocks[block].line = lineno;
						set->keys |= SSK_LAYERBLOCK;
						continue;
					}
				}
			}
			else
				why = "expected 'key = value' or 'layer NAME:'";
			SS_Finding (set, label, lineno, 0, report, ctx, "%s", why);
			if (!_strnicmp (key, "layer", 5))
				block = -2;		// the lines of a refused block: not applied to the one before (one error, not one per line)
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
		for (k = 0; k < SS_NUMKEYS - 1; k++)
			if (!strcmp (norm, ss_keys[k].name))
				break;
		if (k == SS_NUMKEYS - 1)
		{
			SS_Finding (set, label, lineno, 0, report, ctx, "unknown key '%s'", norm);
			continue;
		}
		bit = ss_keys[k].bit;
		if (!*val)
		{
			SS_Finding (set, label, lineno, 0, report, ctx, "'%s': no value", norm);
			continue;
		}
		if (bit == SSK_USE || bit == SSK_VARIATION)
		{
			if (block != -1)
			{
				SS_Finding (set, label, lineno, 0, report, ctx, "'%s' is a key of the whole set: write it above the first 'layer' block", norm);
				continue;
			}
			if (set->keys & bit)
			{
				SS_Finding (set, label, lineno, 0, report, ctx, "'%s' is written twice", norm);
				continue;
			}
			if (bit == SSK_USE)
			{
				if (!SS_CheckPath (val))
				{
					SS_Finding (set, label, lineno, 0, report, ctx, "'use': '%s' is not a sound name: a .wav or .ogg name below sound/, relative, no '..', drive, '*' or '#', printable, under %i characters",
						val, SS_MAX_PATH);
					continue;
				}
				strcpy (set->use, val);
				set->use_line = lineno;
			}
			else
			{
				int		w = Word (val, ss_variation, 3);

				if (w < 0)
				{
					SS_Finding (set, label, lineno, 0, report, ctx, "'variation': expected shuffle, random or sequence");
					continue;
				}
				set->variation = w;
			}
			set->keys |= bit;
			continue;
		}
		// a layer key: the block's, or a default of every layer
		if (block == -2)
			continue;
		if (block == -1 && nblocks)
		{
			SS_Finding (set, label, lineno, 0, report, ctx, "'%s' outside a block after the first 'layer' block: defaults go above the first block", norm);
			continue;
		}
		{
			ss_layer_t	*L = block >= 0 ? &blocks[block] : &defaults;
			unsigned	*have = block >= 0 ? &blocks[block].keys : &def_keys;

			if (*have & bit)
			{
				SS_Finding (set, label, lineno, 0, report, ctx, "'%s' is written twice%s", norm, block >= 0 ? " in this block" : "");
				continue;
			}
			why = LayerValue (L, bit, val);
			if (why)
			{
				SS_Finding (set, label, lineno, 0, report, ctx, "'%s': %s", norm, why);
				continue;
			}
			*have |= bit;
			set->keys |= bit;
			if (block >= 0)
				block_keys |= bit;
		}
	}
	(void)block_keys;

	// the layers: the defaults, overlaid by each block's own keys
	if (!nblocks)
	{
		blocks[0] = defaults;
		blocks[0].keys = def_keys;
		blocks[0].name[0] = 0;
		blocks[0].line = 0;
		set->nlayers = (def_keys || !set->use[0]) ? 1 : 0;
	}
	else
	{
		for (i = 0; i < nblocks; i++)
		{
			ss_layer_t	own = blocks[i];

			blocks[i] = defaults;
			strcpy (blocks[i].name, own.name);
			blocks[i].line = own.line;
			for (k = 0; k < SS_NUMKEYS - 1; k++)
				if (own.keys & ss_keys[k].bit)
					LayerCopyKey (&blocks[i], &own, ss_keys[k].bit);
			blocks[i].keys = own.keys | def_keys;
		}
		set->nlayers = nblocks;
	}
	if (set->errors)
		return set->errors;

	// rules over the whole file
	if (set->use[0])
	{
		if (set->keys & ~SSK_USE)
			SS_Finding (set, label, set->use_line, 0, report, ctx, "'use' must be the only key in the file (the set of %s is used whole)", set->use);
		else if (self && !_stricmp (self, set->use))
			SS_Finding (set, label, set->use_line, 0, report, ctx, "'use' names this sound itself");
		set->nlayers = 0;
		return set->errors;
	}
	for (i = 0; i < set->nlayers; i++)
	{
		ss_layer_t	*L = &set->layers[i];
		int			ln = L->line;

		if (!L->nfiles)
			SS_Finding (set, label, ln, 0, report, ctx, "%s%s%shas no 'files'", L->name[0] ? "layer '" : "", L->name, L->name[0] ? "' " : "the set ");
		if (L->has_fade_in && L->has_fade_out && !(L->fade_in[0] < L->fade_out[1]))
			SS_Finding (set, label, ln, 0, report, ctx, "%s%s%s'fade in' (silent up to %g) and 'fade out' (silent from %g) leave it silent at every distance",
				L->name[0] ? "layer '" : "", L->name, L->name[0] ? "': " : "", L->fade_in[0], L->fade_out[1]);
	}
	{
		int		first = -1;

		for (i = 0; i < set->nlayers; i++)
		{
			ss_layer_t	*L = &set->layers[i];

			if (L->pick != SS_TOGETHER || !L->nfiles)
				continue;
			if (first < 0)
				first = i;
			else if (L->nfiles != set->layers[first].nfiles)
				SS_Finding (set, label, L->line, 0, report, ctx, "'pick = together' layers must have the same number of files: '%s' has %i, '%s' has %i (or write 'pick = own')",
					set->layers[first].name, set->layers[first].nfiles, L->name, L->nfiles);
		}
	}
	if (set->errors)
		return set->errors;
	{
		int		own = 0, other = 0;

		for (i = 0; i < set->nlayers; i++)
		{
			own |= SS_LayerCanPlay (&set->layers[i], 1);
			other |= SS_LayerCanPlay (&set->layers[i], 0);
		}
		if (!own)
			SS_Finding (set, label, 0, 1, report, ctx, "no layer plays for the listener's own sound (every layer is 'listener = other' or has a 'fade in'): it is silent when it is your own");
		if (!other)
			SS_Finding (set, label, 0, 1, report, ctx, "no layer plays for another entity's sound (every layer is 'listener = own'): it is silent when someone else makes it");
	}
	return set->errors;
}

int SS_CheckFiles (ss_set_t *set, const char *label, ss_fileinfo_t info, void *ictx, int strict, ss_report_t report, void *ctx)
{
	int		before = set->errors, i, j, k;

	for (i = 0; i < set->nlayers; i++)
	{
		ss_layer_t	*L = &set->layers[i];

		for (j = 0; j < L->nfiles; j++)
		{
			ss_file_t	f;

			for (k = 0; k < j; k++)
				if (!_stricmp (L->files[k], L->files[j]))
					break;
			if (k < j)
				continue;		// the same file twice in a layer is allowed (a weight); judged once
			memset (&f, 0, sizeof(f));
			f.loopstart = -1;
			info (ictx, L->files[j], &f);
			if (!f.found)
				SS_Finding (set, label, L->line, 0, report, ctx, "'files': sound/%s does not exist", L->files[j]);
			else if (f.refused)
				SS_Finding (set, label, L->line, 0, report, ctx, "'files': sound/%s is refused by the sound loader: %s", L->files[j], f.refused);
			else
			{
				if (f.loopstart >= 0)
					SS_Finding (set, label, L->line, 0, report, ctx, "'files': sound/%s has a loop point (a cue chunk): a layer file must end", L->files[j]);
				if (f.rate > 0 && (double)f.frames > (double)SS_MAX_SECONDS * f.rate)
					SS_Finding (set, label, L->line, 0, report, ctx, "'files': sound/%s is %.1f s long, a layer file may be at most %i s", L->files[j], (double)f.frames / f.rate, SS_MAX_SECONDS);
				if (f.channels == 2 && L->listener == SS_OTHER)
					SS_Finding (set, label, L->line, !strict, report, ctx, "'files': sound/%s is stereo in a 'listener = other' layer: it is mixed down to mono there (use a mono file)", L->files[j]);
			}
		}
	}
	return set->errors - before;
}

//=============================================================================
// the picker

unsigned SS_Seed (const char *name)
{
	unsigned	h = 2166136261u;

	for (; *name; name++)
		h = (h ^ (unsigned char)tolower ((unsigned char)*name)) * 16777619u;
	return h ? h : 0x9E3779B9u;
}

unsigned SS_Rand (ss_rng_t *r)
{
	unsigned	x = r->s;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	r->s = x;
	return x;
}

int SS_RandInt (ss_rng_t *r, int n)
{
	if (n <= 1)
		return 0;
	return (int)(((unsigned long long)SS_Rand (r) * (unsigned)n) >> 32);
}

float SS_Rand01 (ss_rng_t *r)
{
	return (float)(SS_Rand (r) >> 8) * (1.0f / 16777216.0f);
}

void SS_PickerInit (ss_picker_t *p, int n, int mode)
{
	memset (p, 0, sizeof(*p));
	p->n = n < 1 ? 1 : n > SS_MAX_FILES ? SS_MAX_FILES : n;
	p->mode = mode;
	p->pos = p->n;			// a new round at the first pick
	p->last = -1;
}

int SS_Pick (ss_picker_t *p, ss_rng_t *r)
{
	int		i, j, t;

	if (p->n <= 1)
		return 0;
	if (p->mode == SS_RANDOM)
		return p->last = SS_RandInt (r, p->n);
	if (p->mode == SS_SEQUENCE)
	{
		if (p->pos >= p->n)
			p->pos = 0;
		return p->last = p->pos++;
	}
	// shuffle: every file once per round, in a random order; never the same file twice in a row across rounds
	if (p->pos >= p->n)
	{
		for (i = 0; i < p->n; i++)
			p->order[i] = (unsigned char)i;
		for (i = p->n - 1; i > 0; i--)
		{
			j = SS_RandInt (r, i + 1);
			t = p->order[i];
			p->order[i] = p->order[j];
			p->order[j] = (unsigned char)t;
		}
		if (p->order[0] == p->last)
		{
			j = 1 + SS_RandInt (r, p->n - 1);
			t = p->order[0];
			p->order[0] = p->order[j];
			p->order[j] = (unsigned char)t;
		}
		p->pos = 0;
	}
	return p->last = p->order[p->pos++];
}

//=============================================================================
// gain

float SS_DbToGain (float db)
{
	if (db == 0)
		return 1.0f;
	return (float)pow (10.0, db / 20.0);
}

float SS_CentsToRatio (float cents)
{
	if (cents == 0)
		return 1.0f;
	return (float)pow (2.0, cents / 1200.0);
}

int SS_GainQ16 (float gain)
{
	if (gain == 1.0f)
		return 65536;
	if (!(gain > 0))
		return 0;
	return (int)floor (gain * 65536.0 + 0.5);
}

// equal power: sin / cos of a quarter circle, so two layers crossfaded over the same distances keep their summed power (chosen to suit unrelated
// recordings better than linear, which dips by 3 dB in the middle)
float SS_Fade (int has_in, const float *in, int has_out, const float *out, float dist)
{
	float	g = 1.0f, x;

	if (has_in)
	{
		if (dist <= in[0])
			return 0;
		if (dist < in[1])
		{
			x = (dist - in[0]) / (in[1] - in[0]);
			g *= (float)sin (x * 1.5707963267948966);
		}
	}
	if (has_out)
	{
		if (dist >= out[1])
			return 0;
		if (dist > out[0])
		{
			x = (dist - out[0]) / (out[1] - out[0]);
			g *= (float)cos (x * 1.5707963267948966);
		}
	}
	return g;
}

float SS_FadeGain (const ss_layer_t *L, float dist)
{
	return SS_Fade (L->has_fade_in, L->fade_in, L->has_fade_out, L->fade_out, dist);
}

int SS_LayerCanPlay (const ss_layer_t *L, int own)
{
	if (!L->nfiles)
		return 0;
	if (own)
		return L->listener != SS_OTHER && !L->has_fade_in;		// an own sound is at distance 0, where a 'fade in' is silent
	if (L->listener == SS_OWN)
		return 0;
	return !(L->has_fade_in && L->has_fade_out && !(L->fade_in[0] < L->fade_out[1]));
}
