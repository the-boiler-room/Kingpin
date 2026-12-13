/*
Copyright (C) 2026 The kp-refgl contributors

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
 * gl_rmanim.c: the renderer's half of the animation layer.
 *
 *   - the parser of the sidecar's state / blend / layer lines (RM_AnimParse): a model opts into the layer by declaring them in X.frames;
 *   - RM_AnimAttach: reads the sidecar of a model at load time into rm->anim (what refexport_t.ModelAnimDef hands the client);
 *   - the per-frame request table (refexport_t.SetEntityAnims) and the pose of a request (stage A1, below).
 *
 * The skeletal loader (gl_rmgltf.c) reads the "range" lines of the same file and ignores the lines this file reads; this parser ignores
 * "range" lines. A file with none of the new lines declares nothing: the model takes today's path.
 */
#include "gl_local.h"
#include "gl_rmodel.h"

#define ANIM_MAX_TEXT		65536
#define ANIM_MAX_TOKENS		64
#define ANIM_MAX_USE_DEPTH	4
#define ANIM_MIN_PERIOD		0.001f		// a free state's period, seconds: event times are stepped by it

typedef struct
{
	ranim_state_t	states[RANIM_MAX_STATES];	int ns;
	ranim_blend_t	blends[RANIM_MAX_BLENDS];	int nb;
	ranim_layer_t	layers[RANIM_MAX_LAYERS];	int nl;
	ranim_event_t	events[RANIM_MAX_EVENTS];	int ne;		// animation events
	ranim_mute_t	mutes[RANIM_MAX_MUTES];		int nm;
	int				mute_line;
	int				nsound;						// sound events (a mute needs one; eject events do not count)
	char			file[RANIM_MAX_SOUND];		// the file being parsed, as a `use` line named it ("" for the declaration's own X.frames): where an eject event was written
	int				blendmode;
	int				declared;					// some new line was seen
	int				num_frames;
	const char		*frame_names;				// num_frames entries of 16 bytes (the model's frame names), or NULL: `states auto` needs them
	rm_anim_use_t	use;
	void			*ctx;
	char			*msg;
	int				msgsize;
} anim_parse_t;

static int Anim_Fail (anim_parse_t *P, const char *label, int lineno, const char *fmt, ...)
{
	char	buf[160];
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (buf, sizeof(buf), fmt, ap);
	va_end (ap);
	buf[sizeof(buf) - 1] = 0;
	if (P->msgsize > 0)
		_snprintf (P->msg, P->msgsize, "%s line %i: %s", label, lineno, buf);
	if (P->msgsize > 0)
		P->msg[P->msgsize - 1] = 0;
	return 0;
}

static int Anim_Number (const char *s, double *v)
{
	char	*end;

	*v = strtod (s, &end);
	return end != s && !*end && *v == *v;
}

static int Anim_Int (const char *s, long *v)
{
	char	*end;

	*v = strtol (s, &end, 10);
	return end != s && !*end;
}

static int Anim_FindState (const anim_parse_t *P, const char *name)
{
	int		i;

	for (i = 0; i < P->ns; i++)
		if (!_stricmp (P->states[i].name, name))
			return i;
	return -1;
}

// the declared state that holds frame f, or -1
static int Anim_FindStateAt (const anim_parse_t *P, int f)
{
	int		i;

	for (i = 0; i < P->ns; i++)
		if (f >= P->states[i].first && f < P->states[i].first + P->states[i].count)
			return i;
	return -1;
}

// "a,b,c" -> mask bits; 0 on an unknown name (the failing name goes to *bad)
static int Anim_StateList (const anim_parse_t *P, const char *list, unsigned *mask, char *bad, int badsize)
{
	char	buf[256], *p, *q;

	_snprintf (buf, sizeof(buf), "%s", list);
	buf[sizeof(buf) - 1] = 0;
	memset (mask, 0, sizeof(unsigned) * (RANIM_MAX_STATES / 32));
	for (p = buf; *p; p = q)
	{
		int		s;

		q = strchr (p, ',');
		if (q)
			*q++ = 0;
		else
			q = p + strlen (p);
		s = Anim_FindState (P, p);
		if (s < 0)
		{
			_snprintf (bad, badsize, "%s", p);
			bad[badsize - 1] = 0;
			return 0;
		}
		mask[s >> 5] |= 1u << (s & 31);
	}
	return 1;
}

static int Anim_Curve (const char *s)
{
	if (!_stricmp (s, "linear"))
		return RANIM_LINEAR;
	if (!_stricmp (s, "smooth"))
		return RANIM_SMOOTH;
	return -1;
}

// time in seconds 0..limit
static int Anim_Seconds (const char *s, float limit, float *out)
{
	double	v;

	if (!Anim_Number (s, &v) || v < 0 || v > limit)
		return 0;
	*out = (float)v;
	return 1;
}

static int Anim_ParseText (anim_parse_t *P, const char *text, const char *label, int depth);

//=============================================================================
// animation events

// a sound name below sound/: relative, no "..", drive, '*' or '#', printable, a .wav or .ogg name, under 64 characters
static int Anim_SoundName (const char *s)
{
	const char	*p;
	int			n = (int)strlen (s);

	if (!n || n >= RANIM_MAX_SOUND || strstr (s, "..") || s[0] == '/' || s[0] == '\\' || strchr (s, ':'))
		return 0;
	for (p = s; *p; p++)
		if ((unsigned char)*p < 32 || (unsigned char)*p > 126 || *p == '"' || *p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '|' || *p == '#')
			return 0;
	return n > 4 && (!_stricmp (s + n - 4, ".wav") || !_stricmp (s + n - 4, ".ogg"));
}

// the sound exists (sound/NAME, or the NAME.ogg beside a .wav name); without a file system (an offline test) it is not checked
static int Anim_SoundExists (const char *s)
{
	char	p[RANIM_MAX_SOUND + 16];
	int		n;

	if (!ri.FS_FileGamedir)
		return 1;
	_snprintf (p, sizeof(p), "sound/%s", s);
	p[sizeof(p) - 1] = 0;
	if (ri.FS_FileGamedir (p) >= 0)
		return 1;
	n = (int)strlen (p);
	if (n > 4 && !_stricmp (p + n - 4, ".wav"))
	{
		strcpy (p + n - 4, ".ogg");
		return ri.FS_FileGamedir (p) >= 0;
	}
	return 0;
}

static int Anim_CheckSound (anim_parse_t *P, const char *what, const char *s, const char *label, int lineno)
{
	if (!Anim_SoundName (s))
		return Anim_Fail (P, label, lineno, "%s: '%s' is not a sound name (a .wav or .ogg name below sound/, relative, no '..', drive, '*' or '#', under %i characters)",
			what, s, RANIM_MAX_SOUND);
	if (!Anim_SoundExists (s))
		return Anim_Fail (P, label, lineno, "%s: sound/%s does not exist", what, s);
	return 1;
}

// event frame POS sound NAME [volume DB]  |  event clip CLIP SECONDS sound NAME [volume DB]  |  event frame POS eject  |  event clip CLIP SECONDS eject
static int Anim_ParseEvent (anim_parse_t *P, char **tok, int ntok, const char *label, int lineno)
{
	ranim_event_t	*e;
	int				k;
	double			v;

	if (P->ne >= RANIM_MAX_EVENTS)
		return Anim_Fail (P, label, lineno, "more than %i events", RANIM_MAX_EVENTS);
	e = &P->events[P->ne];
	memset (e, 0, sizeof(*e));
	e->volume = 1.0f;
	e->line = lineno;
	if (ntok >= 3 && !_stricmp (tok[1], "frame"))
	{
		if (!Anim_Number (tok[2], &v))
			return Anim_Fail (P, label, lineno, "event frame: '%s' is not a position (a frame number, decimals allowed)", tok[2]);
		if (v < 0 || v >= P->num_frames)
			return Anim_Fail (P, label, lineno, "event frame: position %s is outside the model's %i frames (0 to below %i)", tok[2], P->num_frames, P->num_frames);
		e->pos = (float)v;
		k = 3;
	}
	else if (ntok >= 4 && !_stricmp (tok[1], "clip"))
	{
		if (strlen (tok[2]) >= sizeof(e->clip))
			return Anim_Fail (P, label, lineno, "event clip: the clip name is too long");
		if (!Anim_Number (tok[3], &v) || v < 0 || v > 3600)
			return Anim_Fail (P, label, lineno, "event clip: '%s' is not a time in seconds (0 or more)", tok[3]);
		strcpy (e->clip, tok[2]);
		e->seconds = (float)v;
		e->pos = -1;			// resolved at load through the range lines (RM_AnimResolveEvents)
		k = 4;
	}
	else
		return Anim_Fail (P, label, lineno, "expected 'event frame POS sound NAME [volume DB]' or 'event clip CLIP SECONDS sound NAME [volume DB]' (or 'eject' in place of the sound)");
	if (k < ntok && !_stricmp (tok[k], "eject"))
	{
		// a casing leaves the ejection port; the numbers are in X.eject beside the file this line is written in (checked by RM_AnimResolveEject)
		if (k + 1 < ntok)
			return Anim_Fail (P, label, lineno, "event eject: unexpected '%s' (an eject event takes no sound and no volume)", tok[k + 1]);
		e->kind = RANIM_EV_EJECT;
		_snprintf (e->file, sizeof(e->file), "%s", P->file);
		e->volume = 0;
		P->ne++;
		return 1;
	}
	if (k + 1 >= ntok || _stricmp (tok[k], "sound"))
		return Anim_Fail (P, label, lineno, "event: expected 'sound NAME' after the position (or 'eject')");
	if (!Anim_CheckSound (P, "event", tok[k + 1], label, lineno))
		return 0;
	strcpy (e->sound, tok[k + 1]);
	k += 2;
	if (k < ntok)
	{
		if (_stricmp (tok[k], "volume") || k + 1 >= ntok || !Anim_Number (tok[k + 1], &v) || v < -60 || v > 6)
			return Anim_Fail (P, label, lineno, "event: expected 'volume DB' (-60 to 6) after the sound, not '%s'", tok[k]);
		e->volume = v == 0 ? 1.0f : (float)pow (10.0, v / 20.0);
		k += 2;
	}
	if (k < ntok)
		return Anim_Fail (P, label, lineno, "event: unexpected '%s'", tok[k]);
	P->nsound++;
	P->ne++;
	return 1;
}

// the eject events refer to the X.eject beside the X.frames they are written in (a `use`d file's own: the hands that `use tomgun.frames`
// take tomgun.eject). frames_path: the game-relative name of the declaration's own X.frames. Fills def->eject; fails when the file is not named X.frames or X.eject
// does not exist (checked through ri.FS_FileGamedir; without a file system, as in the offline test, only the name is derived), or when the events come from two files.
int RM_AnimResolveEject (ranim_def_t *def, const char *frames_path, char *msg, int msgsize)
{
	char	dir[MAX_QPATH], want[MAX_QPATH + 16];
	int		i, n;
	char	*slash;

	def->eject[0] = 0;
	strncpy (dir, frames_path, sizeof(dir) - 1);
	dir[sizeof(dir) - 1] = 0;
	slash = strrchr (dir, '/');
	if (slash)
		slash[1] = 0;
	else
		dir[0] = 0;
	for (i = 0; i < def->num_events; i++)
	{
		const ranim_event_t	*e = &def->events[i];
		char				full[MAX_QPATH * 2];

		if (e->kind != RANIM_EV_EJECT)
			continue;
		if (!e->file[0])
			_snprintf (full, sizeof(full), "%s", frames_path);
		else if (strchr (e->file, '/') || strchr (e->file, '\\'))
			_snprintf (full, sizeof(full), "%s", e->file);
		else
			_snprintf (full, sizeof(full), "%s%s", dir, e->file);
		full[sizeof(full) - 1] = 0;
		n = (int)strlen (full);
		if (n <= 7 || _stricmp (full + n - 7, ".frames") || n - 7 + 6 >= (int)sizeof(want))
		{
			_snprintf (msg, msgsize, "sidecar line %i: event eject: the line is written in '%s', which is not an X.frames file (the casing numbers are in the X.eject beside it)", e->line, full);
			return 0;
		}
		memcpy (want, full, n - 7);
		strcpy (want + n - 7, ".eject");
		if (def->eject[0] && _stricmp (def->eject, want))
		{
			_snprintf (msg, msgsize, "sidecar line %i: event eject: the eject events of one declaration must come from one file (%s and %s)", e->line, def->eject, want);
			return 0;
		}
		if (!def->eject[0] && ri.FS_FileGamedir && ri.FS_FileGamedir (want) < 0)
		{
			_snprintf (msg, msgsize, "sidecar line %i: event eject: %s does not exist (an eject event needs the X.eject beside the X.frames it is written in)", e->line, want);
			return 0;
		}
		strcpy (def->eject, want);
	}
	return 1;
}

// `event clip` -> a position on the frame line, through the skeletal replacement's range lines (the clip time of frame f is linear in the range)
int RM_AnimResolveEvents (ranim_def_t *def, const rm_skel_t *s, char *msg, int msgsize)
{
	int		i, c, r;

	for (i = 0; i < def->num_events; i++)
	{
		ranim_event_t	*e = (ranim_event_t *)&def->events[i];

		if (!e->clip[0])
			continue;
		if (!s)
		{
			_snprintf (msg, msgsize, "sidecar line %i: event clip '%s': this model has no clips (an original MD2 / MDX, or a replacement that is not skeletal): use 'event frame'",
				e->line, e->clip);
			return 0;
		}
		for (c = 0; c < s->num_clips; c++)
			if (!_stricmp (s->clips[c].name, e->clip))
				break;
		if (c == s->num_clips)
		{
			_snprintf (msg, msgsize, "sidecar line %i: event clip: unknown clip '%s'", e->line, e->clip);
			return 0;
		}
		for (r = 0; r < s->num_ranges; r++)
		{
			const rm_range_t	*R = &s->ranges[r];
			float				lo = R->t0 < R->t1 ? R->t0 : R->t1, hi = R->t0 < R->t1 ? R->t1 : R->t0;

			if (R->clip != c || e->seconds < lo - 1e-4f || e->seconds > hi + 1e-4f)
				continue;
			e->pos = (R->count <= 1 || R->t1 == R->t0) ? (float)R->first : R->first + (e->seconds - R->t0) / (R->t1 - R->t0) * (R->count - 1);
			break;
		}
		if (r == s->num_ranges)
		{
			_snprintf (msg, msgsize, "sidecar line %i: event clip '%s' %g s: no range line maps that time", e->line, e->clip, e->seconds);
			return 0;
		}
	}
	return 1;
}

// layer NAME rigid [offset X Y Z] [angles P Y R] hold STATES [in S] [out S] [linear|smooth]
//                                                 shot TRIGGER [in S] [out S] [jitter J] [max N] [while STATES] [linear|smooth]
static int Anim_ParseLayer (anim_parse_t *P, char **tok, int ntok, const char *label, int lineno)
{
	ranim_layer_t	*L;
	int				i, k;
	char			bad[64];
	int				got_while = 0;

	if (ntok < 4)
		return Anim_Fail (P, label, lineno, "layer: expected 'layer NAME rigid ... hold|shot ...'");
	if (P->nl >= RANIM_MAX_LAYERS)
		return Anim_Fail (P, label, lineno, "more than %i layers", RANIM_MAX_LAYERS);
	if (strlen (tok[1]) >= sizeof(L->name))
		return Anim_Fail (P, label, lineno, "layer name too long");
	for (i = 0; i < P->nl; i++)
		if (!_stricmp (P->layers[i].name, tok[1]))
			return Anim_Fail (P, label, lineno, "layer '%s' is declared twice", tok[1]);
	if (!_stricmp (tok[2], "add"))
		return Anim_Fail (P, label, lineno, "additive clip layers are not supported");
	if (_stricmp (tok[2], "rigid"))
		return Anim_Fail (P, label, lineno, "layer '%s': expected 'rigid', not '%s'", tok[1], tok[2]);

	L = &P->layers[P->nl];
	memset (L, 0, sizeof(*L));
	strcpy (L->name, tok[1]);
	L->payload = RANIM_RIGID;
	L->max_instances = 4;
	k = 3;
	while (k < ntok && (!_stricmp (tok[k], "offset") || !_stricmp (tok[k], "angles")))
	{
		float	*dst = !_stricmp (tok[k], "offset") ? L->offset : L->angles;
		float	limit = dst == L->offset ? 64.0f : 45.0f;
		int		c;

		if (k + 3 >= ntok)
			return Anim_Fail (P, label, lineno, "layer '%s': %s needs three numbers", tok[1], tok[k]);
		for (c = 0; c < 3; c++)
		{
			double	v;

			if (!Anim_Number (tok[k + 1 + c], &v) || fabs (v) > limit)
				return Anim_Fail (P, label, lineno, "layer '%s': '%s' is not a valid %s (at most %g)", tok[1], tok[k + 1 + c], tok[k], limit);
			dst[c] = (float)v;
		}
		k += 4;
	}
	if (k >= ntok)
		return Anim_Fail (P, label, lineno, "layer '%s': expected 'hold' or 'shot'", tok[1]);

	if (!_stricmp (tok[k], "hold"))
	{
		L->control = RANIM_HOLD;
		L->in = L->out = 0.1f;
		if (k + 1 >= ntok)
			return Anim_Fail (P, label, lineno, "layer '%s': hold needs a state list", tok[1]);
		if (!Anim_StateList (P, tok[k + 1], L->statemask, bad, sizeof(bad)))
			return Anim_Fail (P, label, lineno, "layer '%s': unknown state '%s'", tok[1], bad);
		k += 2;
	}
	else if (!_stricmp (tok[k], "shot"))
	{
		L->control = RANIM_SHOT;
		L->in = 0.02f;
		L->out = 0.1f;
		memset (L->statemask, 0xFF, sizeof(L->statemask));
		if (k + 1 >= ntok)
			return Anim_Fail (P, label, lineno, "layer '%s': shot needs a trigger", tok[1]);
		if (!_stricmp (tok[k + 1], "enter"))
		{
			int		s;

			if (k + 2 >= ntok || (s = Anim_FindState (P, tok[k + 2])) < 0)
				return Anim_Fail (P, label, lineno, "layer '%s': enter needs a known state", tok[1]);
			L->trigger = RANIM_ON_ENTER;
			L->enter_state = s;
			k += 3;
		}
		else if (!_stricmp (tok[k + 1], "frame"))
		{
			L->trigger = RANIM_ON_FRAME;
			k += 2;
			while (k < ntok)
			{
				long	v;

				if (!Anim_Int (tok[k], &v))
					break;
				if (v < 0 || v >= P->num_frames)
					return Anim_Fail (P, label, lineno, "layer '%s': frame %ld is outside the model's %i frames", tok[1], v, P->num_frames);
				if (L->num_frames >= 8)
					return Anim_Fail (P, label, lineno, "layer '%s': at most 8 frame numbers", tok[1]);
				L->frames[L->num_frames++] = (short)v;
				k++;
			}
			if (!L->num_frames)
				return Anim_Fail (P, label, lineno, "layer '%s': frame needs at least one number", tok[1]);
		}
		else if (!_stricmp (tok[k + 1], "muzzleflash"))
			return Anim_Fail (P, label, lineno, "layer '%s': the muzzleflash trigger is not supported", tok[1]);
		else
			return Anim_Fail (P, label, lineno, "layer '%s': unknown trigger '%s'", tok[1], tok[k + 1]);
	}
	else
		return Anim_Fail (P, label, lineno, "layer '%s': expected 'hold' or 'shot', not '%s'", tok[1], tok[k]);

	// options (both controls)
	while (k < ntok)
	{
		int		cv = Anim_Curve (tok[k]);

		if (cv >= 0)
		{
			L->curve = cv;
			k++;
		}
		else if (!_stricmp (tok[k], "in") || !_stricmp (tok[k], "out"))
		{
			float	*dst = !_stricmp (tok[k], "in") ? &L->in : &L->out;

			if (k + 1 >= ntok || !Anim_Seconds (tok[k + 1], 10, dst))
				return Anim_Fail (P, label, lineno, "layer '%s': %s needs seconds between 0 and 10", tok[1], tok[k]);
			k += 2;
		}
		else if (!_stricmp (tok[k], "jitter") && L->control == RANIM_SHOT)
		{
			if (k + 1 >= ntok || !Anim_Seconds (tok[k + 1], 1, &L->jitter))
				return Anim_Fail (P, label, lineno, "layer '%s': jitter needs a number between 0 and 1", tok[1]);
			k += 2;
		}
		else if (!_stricmp (tok[k], "max") && L->control == RANIM_SHOT)
		{
			long	v;

			if (k + 1 >= ntok || !Anim_Int (tok[k + 1], &v) || v < 1 || v > RANIM_MAX_INST)
				return Anim_Fail (P, label, lineno, "layer '%s': max needs a number between 1 and %i", tok[1], RANIM_MAX_INST);
			L->max_instances = (int)v;
			k += 2;
		}
		else if (!_stricmp (tok[k], "while") && L->control == RANIM_SHOT)
		{
			if (k + 1 >= ntok || !Anim_StateList (P, tok[k + 1], L->statemask, bad, sizeof(bad)))
				return Anim_Fail (P, label, lineno, "layer '%s': while needs known states%s%s", tok[1], k + 1 < ntok ? ", not " : "", k + 1 < ntok ? bad : "");
			got_while = 1;
			k += 2;
		}
		else
			return Anim_Fail (P, label, lineno, "layer '%s': unexpected '%s'", tok[1], tok[k]);
	}
	(void)got_while;
	if (L->control == RANIM_SHOT && L->in + L->out <= 0)
		return Anim_Fail (P, label, lineno, "layer '%s': in + out must be above 0", tok[1]);
	P->nl++;
	return 1;
}

// states auto [loop]: one state per run of consecutive frames whose names agree once the trailing digits are taken off (stand01, stand02 ... -> "stand";
// "amb_stand_000" -> "amb_stand"). Frames already in a declared state are left alone (the run is cut there), so explicit `state` lines written before
// this line take precedence. A name that is taken gets "~2", "~3" ... (the same animation name used in two places). `loop` marks all of them looping:
// harmless for the ones that never wrap (a death), and the wrap of the ones that do is then a neighbour step, as the game's own looped animations are.
static int Anim_AutoStates (anim_parse_t *P, int loop, const char *label, int lineno)
{
	int		f, nf = P->num_frames, made = 0;

	if (!P->frame_names)
		return Anim_Fail (P, label, lineno, "'states auto' needs frame names, and this model has none (an original MD2 / MDX has them, a replacement does not)");
	for (f = 0; f < nf; )
	{
		char	key[32], name[32];
		int		len, end, k, n;

		memcpy (key, P->frame_names + f * 16, 16);
		key[16] = 0;
		len = (int)strlen (key);
		while (len > 0 && key[len - 1] >= '0' && key[len - 1] <= '9')
			len--;
		key[len] = 0;
		if (!len || Anim_FindStateAt (P, f) >= 0)
		{
			f++;
			continue;
		}
		end = f + 1;
		while (end < nf && Anim_FindStateAt (P, end) < 0)
		{
			char	k2[17];
			int		l2;

			memcpy (k2, P->frame_names + end * 16, 16);
			k2[16] = 0;
			l2 = (int)strlen (k2);
			while (l2 > 0 && k2[l2 - 1] >= '0' && k2[l2 - 1] <= '9')
				l2--;
			k2[l2] = 0;
			if (strcmp (k2, key))
				break;
			end++;
		}
		// a state name: the key without trailing underscores / spaces, only plain characters
		strcpy (name, key);
		for (n = (int)strlen (name); n > 0 && (name[n - 1] == '_' || name[n - 1] == ' '); n--)
			name[n - 1] = 0;
		if (!name[0])
			strcpy (name, "state");
		for (k = 0; name[k]; k++)
			if (name[k] == ',' || name[k] == ' ' || name[k] == '\t' || name[k] == '#' || name[k] == ';' || name[k] == '*' || (unsigned char)name[k] < 32)
				name[k] = '_';
		if (Anim_FindState (P, name) >= 0)
		{
			char	base[32];
			int		i;

			strcpy (base, name);
			base[26] = 0;
			for (i = 2; i < 1000; i++)
			{
				_snprintf (name, sizeof(name), "%s~%d", base, i);
				name[sizeof(name) - 1] = 0;
				if (Anim_FindState (P, name) < 0)
					break;
			}
		}
		if (P->ns >= RANIM_MAX_STATES)
			return Anim_Fail (P, label, lineno, "'states auto' makes more than %i states (the frame names have more distinct runs than that)", RANIM_MAX_STATES);
		{
			ranim_state_t	*s = &P->states[P->ns++];

			memset (s, 0, sizeof(*s));
			strcpy (s->name, name);
			s->first = (short)f;
			s->count = (short)(end - f);
			if (loop)
				s->flags |= RANIM_LOOP;
		}
		made++;
		f = end;
	}
	if (!made)
		return Anim_Fail (P, label, lineno, "'states auto' found no frame names to group");
	return 1;
}

static int Anim_ParseText (anim_parse_t *P, const char *text, const char *label, int depth)
{
	const char	*p = text;
	int			lineno = 0;

	if (!depth && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3;		// a UTF-8 byte order mark (an editor's) is not part of the first line
	while (*p)
	{
		char	line[512], *tok[ANIM_MAX_TOKENS];
		int		n = 0, ntok = 0, comment = 0;
		char	*q;

		while (*p && *p != '\n' && (*p != ';' || comment))		// ';' ends an item, except inside a '#' comment (which runs to the end of the line)
		{
			if (*p == '#')
				comment = 1;
			if (n < (int)sizeof(line) - 1)
				line[n++] = *p;
			p++;
		}
		if (*p)
			p++;
		line[n] = 0;
		lineno++;
		q = strchr (line, '#');
		if (q)
			*q = 0;
		for (q = line; *q; )
		{
			while (*q == ' ' || *q == '\t' || *q == '\r')
				*q++ = 0;
			if (!*q)
				break;
			if (ntok >= ANIM_MAX_TOKENS)
				return Anim_Fail (P, label, lineno, "too many items");
			tok[ntok++] = q;
			while (*q && *q != ' ' && *q != '\t' && *q != '\r')
				q++;
		}
		if (!ntok)
			continue;

		if (!_stricmp (tok[0], "skin"))
			return Anim_Fail (P, label, lineno, "the 'skin' line was removed (format version 1): write 'skin = embedded' (or 'skin = PATH', 'skin = engine') in the model's X.mdx.props");
		if (!_stricmp (tok[0], "range"))
			continue;												// the skeletal loader's line
		if (!_stricmp (tok[0], "use"))
		{
			char	*buf;
			int		len;
			int		ok;

			P->declared = 1;
			if (ntok != 2)
				return Anim_Fail (P, label, lineno, "expected 'use PATH'");
			if (!P->use)
				return Anim_Fail (P, label, lineno, "use is not available here");
			if (depth >= ANIM_MAX_USE_DEPTH)
				return Anim_Fail (P, label, lineno, "use nested more than %i deep", ANIM_MAX_USE_DEPTH);
			buf = (char *)malloc (ANIM_MAX_TEXT + 1);
			if (!buf)
				return Anim_Fail (P, label, lineno, "out of memory");
			len = P->use (P->ctx, tok[1], buf, ANIM_MAX_TEXT);
			if (len < 0)
			{
				free (buf);
				return Anim_Fail (P, label, lineno, "cannot read '%s'", tok[1]);
			}
			buf[len] = 0;
			{
				char	saved[RANIM_MAX_SOUND];

				strcpy (saved, P->file);
				_snprintf (P->file, sizeof(P->file), "%s", tok[1]);
				ok = Anim_ParseText (P, buf, tok[1], depth + 1);
				strcpy (P->file, saved);
			}
			free (buf);
			if (!ok)
				return 0;
			continue;
		}
		if (!_stricmp (tok[0], "states"))
		{
			P->declared = 1;
			if (ntok < 2 || ntok > 3 || _stricmp (tok[1], "auto") || (ntok == 3 && _stricmp (tok[2], "loop")))
				return Anim_Fail (P, label, lineno, "expected 'states auto [loop]'");
			if (!Anim_AutoStates (P, ntok == 3, label, lineno))
				return 0;
			continue;
		}
		if (!_stricmp (tok[0], "state"))
		{
			ranim_state_t	*s;
			long			first, count;
			int				i, k;

			P->declared = 1;
			if (ntok < 4)
				return Anim_Fail (P, label, lineno, "expected 'state NAME FIRST COUNT [loop] [free SECONDS]'");
			if (P->ns >= RANIM_MAX_STATES)
				return Anim_Fail (P, label, lineno, "more than %i states", RANIM_MAX_STATES);
			if (strlen (tok[1]) >= sizeof(s->name) || strchr (tok[1], ',') || !strcmp (tok[1], "*"))
				return Anim_Fail (P, label, lineno, "'%s' is not a valid state name", tok[1]);
			if (Anim_FindState (P, tok[1]) >= 0)
				return Anim_Fail (P, label, lineno, "state '%s' is declared twice", tok[1]);
			if (!Anim_Int (tok[2], &first) || !Anim_Int (tok[3], &count))
				return Anim_Fail (P, label, lineno, "state '%s': FIRST and COUNT must be numbers", tok[1]);
			if (first < 0 || count < 1 || first + count > P->num_frames)
				return Anim_Fail (P, label, lineno, "state '%s': frames %ld + %ld do not fit the model's %i frames", tok[1], first, count, P->num_frames);
			for (i = 0; i < P->ns; i++)
				if (first < P->states[i].first + P->states[i].count && P->states[i].first < first + count)
					return Anim_Fail (P, label, lineno, "state '%s' overlaps state '%s'", tok[1], P->states[i].name);
			s = &P->states[P->ns];
			memset (s, 0, sizeof(*s));
			strcpy (s->name, tok[1]);
			s->first = (short)first;
			s->count = (short)count;
			for (k = 4; k < ntok; k++)
			{
				if (!_stricmp (tok[k], "loop"))
					s->flags |= RANIM_LOOP;
				else if (!_stricmp (tok[k], "free"))
				{
					if (k + 1 >= ntok || !Anim_Seconds (tok[k + 1], 60, &s->period) || s->period <= 0)
						return Anim_Fail (P, label, lineno, "state '%s': free needs seconds above 0", tok[1]);
					if (s->period < ANIM_MIN_PERIOD)
						return Anim_Fail (P, label, lineno, "state '%s': free period %s is below the minimum of %g seconds", tok[1], tok[k + 1], (double)ANIM_MIN_PERIOD);
					s->flags |= RANIM_FREE;
					k++;
				}
				else
					return Anim_Fail (P, label, lineno, "state '%s': unexpected '%s'", tok[1], tok[k]);
			}
			P->ns++;
			continue;
		}
		if (!_stricmp (tok[0], "blend"))
		{
			ranim_blend_t	*b;
			int				e;

			P->declared = 1;
			if (ntok < 4 || ntok > 5)
				return Anim_Fail (P, label, lineno, "expected 'blend FROM TO SECONDS [linear|smooth]'");
			if (P->nb >= RANIM_MAX_BLENDS)
				return Anim_Fail (P, label, lineno, "more than %i blend lines", RANIM_MAX_BLENDS);
			b = &P->blends[P->nb];
			memset (b, 0, sizeof(*b));
			for (e = 0; e < 2; e++)
			{
				const char	*nm = tok[1 + e];
				int			s = !strcmp (nm, "*") ? RANIM_ANY : Anim_FindState (P, nm);

				if (s == -1 && strcmp (nm, "*"))
					return Anim_Fail (P, label, lineno, "blend: unknown state '%s'", nm);
				if (e == 0)
					b->from = (short)s;
				else
					b->to = (short)s;
			}
			if (!Anim_Seconds (tok[3], 10, &b->seconds))
				return Anim_Fail (P, label, lineno, "blend: '%s' is not a time between 0 and 10 seconds", tok[3]);
			if (ntok == 5)
			{
				b->curve = Anim_Curve (tok[4]);
				if (b->curve < 0)
					return Anim_Fail (P, label, lineno, "blend: expected linear or smooth, not '%s'", tok[4]);
			}
			P->nb++;
			continue;
		}
		if (!_stricmp (tok[0], "blendmode"))
		{
			P->declared = 1;
			if (ntok != 2 || (_stricmp (tok[1], "local") && _stricmp (tok[1], "linear")))
				return Anim_Fail (P, label, lineno, "expected 'blendmode local|linear'");
			P->blendmode = !_stricmp (tok[1], "linear") ? RANIM_BLEND_LINEAR : RANIM_BLEND_LOCAL;
			continue;
		}
		if (!_stricmp (tok[0], "layer"))
		{
			P->declared = 1;
			if (!Anim_ParseLayer (P, tok, ntok, label, lineno))
				return 0;
			continue;
		}
		if (!_stricmp (tok[0], "event"))
		{
			P->declared = 1;
			if (!Anim_ParseEvent (P, tok, ntok, label, lineno))
				return 0;
			continue;
		}
		if (!_stricmp (tok[0], "mute"))
		{
			P->declared = 1;
			if (ntok != 3 || _stricmp (tok[1], "sound"))
				return Anim_Fail (P, label, lineno, "expected 'mute sound NAME'");
			if (P->nm >= RANIM_MAX_MUTES)
				return Anim_Fail (P, label, lineno, "more than %i mute lines", RANIM_MAX_MUTES);
			if (!Anim_CheckSound (P, "mute sound", tok[2], label, lineno))
				return 0;
			strcpy (P->mutes[P->nm++].sound, tok[2]);
			if (!P->mute_line)
				P->mute_line = lineno;
			continue;
		}
		return Anim_Fail (P, label, lineno, "unknown keyword '%s'", tok[0]);
	}
	return 1;
}

static unsigned Anim_HashBytes (unsigned h, const void *data, int n)
{
	const unsigned char	*p = (const unsigned char *)data;

	while (n-- > 0)
		h = (h ^ *p++) * 16777619u;
	return h;
}

ranim_def_t *RM_AnimParse (const char *text, int num_frames, const char *frame_names, rm_anim_use_t use, void *ctx, char *msg, int msgsize)
{
	anim_parse_t	*P;
	ranim_def_t		*def;
	char			*mem;
	size_t			sz;
	unsigned		h;

	if (msgsize > 0)
		msg[0] = 0;
	P = (anim_parse_t *)calloc (1, sizeof(*P));
	if (!P)
	{
		_snprintf (msg, msgsize, "out of memory");
		return NULL;
	}
	P->num_frames = num_frames;
	P->frame_names = frame_names;
	P->use = use;
	P->ctx = ctx;
	P->msg = msg;
	P->msgsize = msgsize;
	if (!Anim_ParseText (P, text, "sidecar", 0) || !P->declared)
	{
		free (P);
		return NULL;
	}
	if (P->nm && !P->nsound)
	{
		// a mute without events would make the sound go missing (the events are what replaces it)
		Anim_Fail (P, "sidecar", P->mute_line, "'mute sound' needs at least one 'event' in the same declaration (the events replace the muted sound)");
		free (P);
		return NULL;
	}
	sz = sizeof(ranim_def_t) + P->ns * sizeof(ranim_state_t) + P->nb * sizeof(ranim_blend_t) + P->nl * sizeof(ranim_layer_t)
		+ P->ne * sizeof(ranim_event_t) + P->nm * sizeof(ranim_mute_t);
	mem = (char *)calloc (1, sz);
	if (!mem)
	{
		_snprintf (msg, msgsize, "out of memory");
		free (P);
		return NULL;
	}
	def = (ranim_def_t *)mem;
	mem += sizeof(ranim_def_t);
	def->num_states = P->ns;
	def->states = (const ranim_state_t *)mem;
	memcpy (mem, P->states, P->ns * sizeof(ranim_state_t));
	mem += P->ns * sizeof(ranim_state_t);
	def->num_blends = P->nb;
	def->blends = (const ranim_blend_t *)mem;
	memcpy (mem, P->blends, P->nb * sizeof(ranim_blend_t));
	mem += P->nb * sizeof(ranim_blend_t);
	def->num_layers = P->nl;
	def->layers = (const ranim_layer_t *)mem;
	memcpy (mem, P->layers, P->nl * sizeof(ranim_layer_t));
	mem += P->nl * sizeof(ranim_layer_t);
	def->num_events = P->ne;
	def->events = (const ranim_event_t *)mem;
	memcpy (mem, P->events, P->ne * sizeof(ranim_event_t));
	mem += P->ne * sizeof(ranim_event_t);
	def->num_mutes = P->nm;
	def->mutes = (const ranim_mute_t *)mem;
	memcpy (mem, P->mutes, P->nm * sizeof(ranim_mute_t));
	def->blendmode = P->blendmode;
	def->max_samples = 3;				// vertex models (RM_AnimAttach: skeletal ones 4)
	h = RANIM_HASH_INIT;
	h = Anim_HashBytes (h, P->states, P->ns * sizeof(ranim_state_t));
	h = Anim_HashBytes (h, P->blends, P->nb * sizeof(ranim_blend_t));
	h = Anim_HashBytes (h, P->layers, P->nl * sizeof(ranim_layer_t));
	h = Anim_HashBytes (h, &P->blendmode, sizeof(P->blendmode));
	def->hash = h ? h : 1;
	free (P);
	return def;
}

void RM_AnimBlend (const ranim_def_t *def, int from, int to, float *seconds, int *curve)
{
	int		i, best = -1;

	*seconds = 0.1f;
	*curve = RANIM_LINEAR;
	for (i = 0; i < def->num_blends; i++)
	{
		const ranim_blend_t	*b = &def->blends[i];
		int					rank;

		if ((b->from != RANIM_ANY && b->from != from) || (b->to != RANIM_ANY && b->to != to))
			continue;
		rank = (b->from != RANIM_ANY ? 2 : 0) + (b->to != RANIM_ANY ? 1 : 0);
		if (rank >= best)					// the most specific wins; of equals, the later line
		{
			best = rank;
			*seconds = b->seconds;
			*curve = b->curve;
		}
	}
}

//=============================================================================
// loading

typedef struct
{
	char	dir[MAX_QPATH];
} anim_usectx_t;

static int Anim_LoadUse (void *ctx, const char *path, char *buf, int bufsize)
{
	const anim_usectx_t	*c = (const anim_usectx_t *)ctx;
	char				full[MAX_QPATH * 2];
	void				*data = NULL;
	int					n;

	if (strchr (path, '/') || strchr (path, '\\'))
		_snprintf (full, sizeof(full), "%s", path);
	else
		_snprintf (full, sizeof(full), "%s%s", c->dir, path);
	full[sizeof(full) - 1] = 0;
	if (!ri.FS_LoadFile || strstr (full, ".."))
		return -1;
	n = ri.FS_LoadFile (full, &data);
	if (n < 0 || !data)
		return -1;
	if (n > bufsize)
	{
		ri.FS_FreeFile (data);
		return -1;
	}
	memcpy (buf, data, n);
	ri.FS_FreeFile (data);
	return n;
}

// skeletal replacements: a loop state must lie in one range, with a clip that runs on through the loop point
static int Anim_CheckSkeletal (const rmodel_t *rm, const ranim_def_t *def, char *msg, int msgsize)
{
	const rm_skel_t	*s = rm->skel;
	int				i, f;

	for (i = 0; i < def->num_states; i++)
	{
		const ranim_state_t	*st = &def->states[i];
		const rm_range_t	*r;
		float				step, tend;

		if (!(st->flags & RANIM_LOOP))
			continue;
		r = s->frame_range[st->first] >= 0 ? &s->ranges[s->frame_range[st->first]] : NULL;
		for (f = st->first; f < st->first + st->count; f++)
			if (s->frame_range[f] != s->frame_range[st->first])
				r = NULL;
		if (!r)
		{
			_snprintf (msg, msgsize, "loop state '%s' must lie in one range of the skeletal mapping", st->name);
			return 0;
		}
		step = r->count > 1 ? (r->t1 - r->t0) / (r->count - 1) : 0.1f;
		tend = s->frame_t[st->first] + step * st->count;
		if (tend > s->clips[r->clip].duration + 1e-3f)
		{
			_snprintf (msg, msgsize, "loop state '%s' needs the clip '%s' to run to %.3f s (the loop point), it is %.3f s long",
				st->name, s->clips[r->clip].name, tend, s->clips[r->clip].duration);
			return 0;
		}
	}
	return 1;
}

// the samples a pose of this model can blend (a capability of the data): a vertex model has 3 frame streams
// (BLEND3), a skeletal one blends any number of clip samples and takes RANIM_MAX_SAMPLES (4)
int RM_AnimMaxSamples (const rmodel_t *rm)
{
	return rm->skel ? RANIM_MAX_SAMPLES : 3;
}

int RM_AnimAttach (rmodel_t *rm, const char *name, char *msg, int msgsize)
{
	char			side[MAX_QPATH + 8];
	anim_usectx_t	ctx;
	void			*buf = NULL;
	char			*text;
	int				n, nl = (int)strlen (name);
	ranim_def_t		*def;
	char			*slash;

	rm->anim = NULL;
	if (msgsize > 0)
		msg[0] = 0;
	if (!ri.FS_LoadFile || nl <= 4 || nl + 8 >= (int)sizeof(side))
		return 0;
	memcpy (side, name, nl - 4);
	strcpy (side + nl - 4, ".frames");
	n = ri.FS_LoadFile (side, &buf);
	if (n <= 0 || !buf)
	{
		if (buf)
			ri.FS_FreeFile (buf);
		return 0;
	}
	if (n > ANIM_MAX_TEXT)
	{
		ri.FS_FreeFile (buf);
		_snprintf (msg, msgsize, "%s is larger than %i bytes", side, ANIM_MAX_TEXT);
		return -1;
	}
	text = (char *)malloc (n + 1);
	if (!text)
	{
		ri.FS_FreeFile (buf);
		return 0;
	}
	memcpy (text, buf, n);
	text[n] = 0;
	ri.FS_FreeFile (buf);
	strcpy (ctx.dir, side);
	slash = strrchr (ctx.dir, '/');
	if (slash)
		slash[1] = 0;
	else
		ctx.dir[0] = 0;
	{
		// the frame names of the original (a replacement's frames carry none): `states auto` groups them
		char	*names = (char *)calloc (rm->num_frames > 0 ? rm->num_frames : 1, 16);
		int		f, any = 0;

		if (names)
		{
			for (f = 0; f < rm->num_frames; f++)
			{
				memcpy (names + f * 16, rm->frames[f].name, 16);
				if (rm->frames[f].name[0])
					any = 1;
			}
		}
		def = RM_AnimParse (text, rm->num_frames, (names && any) ? names : NULL, Anim_LoadUse, &ctx, msg, msgsize);
		free (names);
	}
	free (text);
	if (!def)
		return msg[0] ? -1 : 0;
	def->max_samples = RM_AnimMaxSamples (rm);
	if ((rm->skel && !Anim_CheckSkeletal (rm, def, msg, msgsize)) || !RM_AnimResolveEvents (def, rm->skel, msg, msgsize) || !RM_AnimResolveEject (def, side, msg, msgsize))
	{
		free (def);
		return -1;
	}
	rm->anim = def;
	return 1;
}

void RM_AnimFree (rmodel_t *rm)
{
	if (rm && rm->anim)
	{
		free ((void *)rm->anim);
		rm->anim = NULL;
	}
}


//=============================================================================
// the pose of a request (stage A1): vertex models resolve it to the (frame, oldframe, backlerp) of today's two-stream shader; skeletal
// models sample the clip at the continuous time of every sample (RM_SkelPoseReq, gl_rmskel.c).

typedef struct
{
	int		f;
	float	w;
} anim_frame_t;

static int Anim_Succ (const ranim_sample_t *s, int f0)
{
	if (s->flags & RANIM_LOOP)
	{
		int		i = f0 - s->first;

		if (i >= 0 && i < s->count)
			return s->first + (i + 1) % s->count;
	}
	return f0 + 1;
}

static void Anim_Add (anim_frame_t *e, int *ne, int f, float w, int nf)
{
	int		i;

	if (f < 0)
		f = 0;
	if (f >= nf)
		f = nf - 1;
	for (i = 0; i < *ne; i++)
		if (e[i].f == f)
		{
			e[i].w += w;
			return;
		}
	e[*ne].f = f;
	e[*ne].w = w;
	(*ne)++;
}

static void Anim_Collect (const ranim_req_t *rq, int nf, anim_frame_t *e, int *ne)
{
	int		i;

	*ne = 0;
	for (i = 0; i < rq->num_samples && i < RANIM_MAX_SAMPLES; i++)
	{
		const ranim_sample_t	*s = &rq->samples[i];
		float					pos = s->pos, fr;
		int						f0;

		if (!(s->weight > 1e-6f))
			continue;
		if (!(pos >= 0))
			pos = 0;
		f0 = (int)floor ((double)pos);
		fr = pos - f0;
		if (fr < 1e-6f)
			Anim_Add (e, ne, f0, s->weight, nf);
		else
		{
			Anim_Add (e, ne, f0, s->weight * (1 - fr), nf);
			Anim_Add (e, ne, Anim_Succ (s, f0), s->weight * fr, nf);
		}
	}
}

static int	rm_anim_framedrops;

// frames dropped because a request touched more of them than the model's streams carry (the snap of 13.6.2), since start-up
int RM_AnimFrameDrops (void)
{
	return rm_anim_framedrops;
}

// What a request means to a vertex model (MD2, MDX, morph glTF): at most maxf (1..3) distinct frames and their weights (sum 1), the streams the shader
// blends: one frame and no lerp, two frames (the two-stream program of the legacy lerp), or three (BLEND3, a frozen pose fading into a moving one).
// Order: n = 2: frames[0] is the later-listed ("frame": the newer of a lerp), frames[1] the earlier one ("oldframe"); n = 3: frames[0] is the heaviest,
// then the other two in listing order. A request that touches more than maxf frames loses the lightest, the rest is renormalised: a pop no larger
// than that weight (counted, RM_AnimFrameDrops). Returns n, 0 when nothing is usable (the entity's own frames then).
int RM_AnimFrames (const rmodel_t *rm, const ranim_req_t *rq, int maxf, int *frames, float *weights)
{
	anim_frame_t	e[2 * RANIM_MAX_SAMPLES + 2];
	int				ne, i, nf = rm->num_frames;
	float			sum;

	Anim_Collect (rq, nf, e, &ne);
	if (ne == 0)
		return 0;
	while (ne > maxf)
	{
		int		lo = 0;

		for (i = 1; i < ne; i++)
			if (e[i].w < e[lo].w)
				lo = i;
		memmove (&e[lo], &e[lo + 1], (ne - lo - 1) * sizeof(e[0]));
		ne--;
		rm_anim_framedrops++;
	}
	if (ne == 1)
	{
		frames[0] = e[0].f;
		weights[0] = 1;
		return 1;
	}
	if (ne == 2)
	{
		sum = e[0].w + e[1].w;
		frames[0] = e[1].f;
		weights[0] = e[1].w / sum;
		frames[1] = e[0].f;
		weights[1] = e[0].w / sum;
		return 2;
	}
	{
		int		h = 0, k = 1;

		sum = e[0].w + e[1].w + e[2].w;
		for (i = 1; i < 3; i++)
			if (e[i].w > e[h].w)
				h = i;
		frames[0] = e[h].f;
		weights[0] = e[h].w / sum;
		for (i = 0; i < 3; i++)
			if (i != h)
			{
				frames[k] = e[i].f;
				weights[k] = e[i].w / sum;
				k++;
			}
	}
	return 3;
}

// every distinct frame the samples of a request touch (the cull box is the union of their boxes, 13.5); returns the count
int RM_AnimTouched (const rmodel_t *rm, const ranim_req_t *rq, int *frames, int max)
{
	anim_frame_t	e[2 * RANIM_MAX_SAMPLES + 2];
	int				ne, i;

	Anim_Collect (rq, rm->num_frames, e, &ne);
	for (i = 0; i < ne && i < max; i++)
		frames[i] = e[i].f;
	return ne < max ? ne : max;
}

//=============================================================================
// the refexport slots

const ranim_def_t *R_ModelAnimDef (struct model_s *model)
{
	if (!model || model->type != mod_alias || !model->rm)
		return NULL;
	return model->rm->anim;
}

static ranim_req_t	r_anim_reqs[RANIM_MAX_REQS];
static int			r_anim_numreqs;

void R_SetEntityAnims (const ranim_req_t *reqs, int count)
{
	if (count < 0)
		count = 0;
	if (count > RANIM_MAX_REQS)
		count = RANIM_MAX_REQS;
	if (count)
		memcpy (r_anim_reqs, reqs, count * sizeof(ranim_req_t));
	r_anim_numreqs = count;
}

// development: r_animdebug 1 logs every draw of an entity with a request (its pose, rigid offset and model matrix) and the muzzle flash's place
static cvar_t	*r_animdebug;

int RM_AnimDebug (void)
{
	if (!r_animdebug)
		r_animdebug = ri.Cvar_Get ("r_animdebug", "0", 0);
	return (int)r_animdebug->value;
}

// the request an entity refers to, or NULL
const ranim_req_t *RM_AnimRequest (const entity_t *e)
{
	if (!(ri.caps & REFEX_HOST_ENTITY_ANIM) || !e->anim || e->anim > r_anim_numreqs)	// ref-ex: only a host that declares it
		return NULL;
	return &r_anim_reqs[e->anim - 1];
}
