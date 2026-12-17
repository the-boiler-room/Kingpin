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
 * snd_setplay.c: layered sound sets in the engine.
 *
 * - S_SetAttach (from S_LoadSound): finds sound/X.wav.props beside a sound once per registration, parses it (snd_set.c), registers and loads
 *   the layer files, and hangs the set on the sfx_t. A rejected file prints its errors and one summary line; the original then plays.
 * - S_SetTrigger (from S_StartSound, for a sound with a set): one trigger becomes one start per active layer, all on the same begin sample
 *   (plus each layer's delay), queued in the set's own pending list.
 * - The set voice pool: MAX_SETVOICES channels of their own, painted by their own function after the 32 stock channels. Stock channels and
 *   set voices never steal from each other. The one coupling (as 1999): a start on (entity, channel) with channel not 0 releases whatever
 *   holds that slot, in either pool.
 * A sound without a set never reaches this file except through two calls that find nothing to do (an empty pool).
 */
#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "snd_loc.h"
#include "snd_set.h"

#define MAX_SETVOICES		32
#define MAX_SETPLAYS		128

// the keys this build honours (a set that writes another key is rejected with one line naming it)
#define SS_BUILT_KEYS		(SSK_USE | SSK_VARIATION | SSK_FILES | SSK_VOLUME | SSK_LAYERBLOCK | SSK_PICK | SSK_LISTENER | SSK_CHANNEL | SSK_VOICES | SSK_CUTFADE | SSK_DELAY | SSK_PITCH | SSK_FADEIN | SSK_FADEOUT | SSK_ENVIRONMENT)

typedef struct sndset_s
{
	ss_set_t		def;
	sfx_t			*owner;					// the sound whose .props this is (a `use` sound shares the owner's set)
	ss_rng_t		rng;
	ss_picker_t		together, own[SS_MAX_LAYERS];
	int				has_together;
	sfx_t			*sfx[SS_MAX_LAYERS][SS_MAX_FILES];
	int				uses_env;				// a layer has `environment` (the listener's classification runs only while such a set is loaded)
	unsigned		triggers;
	int				users;					// sounds that play it through `use`
} sndset_t;

typedef struct setplay_s
{
	struct setplay_s	*prev, *next;
	sfx_t			*sfx;
	sndset_t		*set;
	int				layer, file;
	unsigned		trigger;
	int				volume;
	float			attenuation;
	int				entnum, entchannel;
	qboolean		fixed_origin;
	vec3_t			origin;
	unsigned		begin;
	int				own;
	int				env;					// SS_ENV_ANY (the set does not ask), SS_INDOOR, SS_OUTDOOR: what the trigger was classified as
	float			gain;					// the layer's volume (linear)
	float			pitch;					// the playback rate (1 = as recorded; the set's cents times Kingpin's pitch request)
	int				evtag;					// the view-weapon event it belongs to (0: none), for S_CancelEvent
} setplay_t;

typedef struct
{
	channel_t		ch;						// the stock fields: sfx, leftvol / rightvol (S_Spatialize), end, pos, entnum, entchannel, origin, dist_mult, master_vol
	sndset_t		*set;					// compared only (a voice never dereferences its set: sets are freed at registration)
	int				layer, file;
	unsigned		trigger;
	unsigned		serial;					// start order (the oldest voice)
	int				chanmode;				// SS_ORIGINAL | SS_FREE
	int				own;
	int				gq;						// gain, Q16 (65536 = unity: the 1999 arithmetic)
	int				cutfade;				// samples a release lasts (0: the 1999 hard cut)
	int				rel_len, rel_left;		// a release in progress: a linear ramp from the gain to 0 over rel_len samples, rel_left to go
	// pitch at mix time and distance fades
	int				pitched;				// 1: the position runs in 32.32 fixed point at `step` per output sample, read with a 4-point interpolation
	unsigned long long	fpos, step;
	float			pitch;
	float			gain;					// the layer's volume (linear); gq = Q16 (gain * fade (distance))
	int				gq_target, gramp;		// a changed fade gain is reached linearly over gramp samples (no zipper noise)
	int				has_fin, has_fout;
	float			fin[2], fout[2];
	float			dist;					// at the start (the capture log)
} setvoice_t;

#define SET_GAIN_RAMP	256		// samples over which a changed distance gain is reached (11.6 ms at 22050 Hz)

cvar_t			*s_sets;
static int sound_started_ (void) { return sound_started; }
cvar_t			*s_setenv;		// development: -1 = classify, 0 = force indoor, 1 = force outdoor

/*
=============================================================================
Environment: indoor or outdoor, from the upward trace Kingpin's echo uses (CL_UpdateReverb, which is left as it is): 2048 units up;
no hit, a sky surface, or a ceiling within 64 units is outdoor, anything else indoor. The listener keeps the 1999 hysteresis (re-traced when the
view moved more than 8 units; indoor after 10 indoor traces in a row, outdoor when the count falls back to 0, two per outdoor trace). Another
entity's sound: one trace from its origin at the trigger, against the world only (its own box would stop a trace that the 1999 view trace never
meets). Runs only while a loaded set has an `environment` key.
=============================================================================
*/
static int		s_env_sets;				// loaded sets that use `environment`
static int		s_env_indoor, s_env_count;
static vec3_t	s_env_last;
static int		s_env_valid;

static int S_SetEnvTrace (vec3_t org, int world_only)
{
	vec3_t	end;
	trace_t	tr;

	VectorCopy (org, end);
	end[2] += 2048;
	tr = world_only ? CM_BoxTrace (org, end, vec3_origin, vec3_origin, 0, MASK_SOLID) : CL_PMTrace (org, vec3_origin, vec3_origin, end);
	if (tr.fraction >= 1 || tr.endpos[2] - org[2] <= 64 || (tr.surface && (tr.surface->flags & SURF_SKY)))
		return SS_OUTDOOR;
	return SS_INDOOR;
}

// once a frame (S_SetUpdate): the listener's classification with the 1999 hysteresis
static void S_SetEnvListener (void)
{
	vec3_t	d;

	if (!s_env_sets || cls.state != ca_active)
		return;
	VectorSubtract (listener_origin, s_env_last, d);
	if (s_env_valid && VectorLength (d) <= 8)
		return;
	s_env_valid = 1;
	VectorCopy (listener_origin, s_env_last);
	if (S_SetEnvTrace (listener_origin, 0) == SS_OUTDOOR)
	{
		s_env_count -= 2;
		if (s_env_count <= 0)
		{
			s_env_indoor = 0;
			s_env_count = 0;
		}
	}
	else if (!s_env_indoor && ++s_env_count >= 10)
		s_env_indoor = 1;
}

// the environment of a trigger: the listener's for an own sound, else one trace from the sound's origin
static int		s_setplay_env = -1;		// s_setplay ... indoor | outdoor: this trigger's environment

static int S_SetEnvOf (vec3_t origin, int entnum, int own)
{
	vec3_t	org;

	if (s_setplay_env >= 0)
		return s_setplay_env;
	if (s_setenv && s_setenv->value >= 0)
		return s_setenv->value >= 1 ? SS_OUTDOOR : SS_INDOOR;
	if (own)
		return s_env_indoor ? SS_INDOOR : SS_OUTDOOR;
	if (origin)
		VectorCopy (origin, org);
	else
		CL_GetEntitySoundOrigin (entnum, org);
	return S_SetEnvTrace (org, 1);
}

static setvoice_t	s_setvoices[MAX_SETVOICES];
static setplay_t	s_setplays[MAX_SETPLAYS];
static setplay_t	s_setfree, s_setpending;
static unsigned		s_setserial, s_settrigger;
static int			s_setdropped;

//=============================================================================
// attach: the set of a sound, once per registration

static void S_SetReport (void *ctx, int warn, const char *file, int line, const char *text)
{
	if (line > 0)
		Com_Printf ("%s line %i: %s%s\n", file, line, warn ? "warning: " : "", text);
	else
		Com_Printf ("%s: %s%s\n", file, warn ? "warning: " : "", text);
}

// the rank of the file a sound name plays from (its .ogg replacement beside a .wav name counts too), -1 if neither exists
static int S_SoundRank (const char *name)
{
	char	path[MAX_QPATH + 8];
	int		r, ro = -1, len;

	Com_sprintf (path, sizeof(path), "sound/%s", name);
	r = FS_FileGamedir (path);
	len = strlen (path);
	if (len > 4 && !Q_strcasecmp (path + len - 4, ".wav"))
	{
		strcpy (path + len - 4, ".ogg");
		ro = FS_FileGamedir (path);
	}
	return r > ro ? r : ro;
}

typedef struct { const char *label; } attachctx_t;

// ss_fileinfo_t for the engine: the layer file registered and loaded as the game would load it
static int S_SetFileInfo (void *ctx, const char *name, ss_file_t *out)
{
	sfx_t		*s;
	sfxcache_t	*sc;

	out->found = S_SoundRank (name) >= 0;
	if (!out->found)
		return 0;
	s = S_FindNameTry ((char *)name);
	if (!s)
	{
		out->refused = "the sound table is full";
		return 0;
	}
	s->registration_sequence = s_registration_sequence;
	sc = S_LoadSound (s);
	if (!sc)
	{
		out->refused = "it does not load (the console line above says why)";
		return 0;
	}
	out->frames = sc->length;
	out->rate = dma.speed;
	out->channels = sc->stereo ? 2 : 1;
	out->loopstart = sc->loopstart;
	return 1;
}

void S_SetDetach (sfx_t *s)
{
	sndset_t	*set = s->kp_set;

	s->kp_set = NULL;
	s->kp_setdone = false;
	s->kp_loopwarned = false;
	if (set && set->owner == s)
	{
		s_env_sets -= set->uses_env;
		Z_Free (set);
	}
}

void S_SetAttach (sfx_t *s)
{
	char		path[MAX_QPATH + 16];
	int			prank, orank, len, i, j;
	byte		*data;
	sndset_t	*set;
	ss_set_t	*def;

	s->kp_setdone = true;
	if (!s_sets || !s_sets->value || s->kp_scale != 0.0f || !s->name[0] || s->name[0] == '*' || s->name[0] == '#')
		return;
	Com_sprintf (path, sizeof(path), "sound/%s.props", s->name);
	prank = FS_FileGamedir (path);
	if (prank < 0)
		return;
	orank = S_SoundRank (s->name);
	if (orank >= 0 && prank < orank)
	{
		Com_Printf ("%s ignored: sound/%s comes from a higher-priority game directory\n", path, s->name);
		return;
	}
	len = FS_LoadFile (path, (void **)&data);
	if (!data)
		return;

	set = Z_Malloc (sizeof(*set));
	def = &set->def;
	SS_Parse ((const char *)data, len, path, s->name, def, S_SetReport, NULL);
	FS_FreeFile (data);
	set->owner = s;

	if (!def->errors && def->use[0])
	{
		sfx_t	*t = S_FindNameTry (def->use);

		if (!t)
			SS_Finding (def, path, def->use_line, 0, S_SetReport, NULL, "'use': the sound table is full (%i sounds): the set is rejected", MAX_SFX);
		else
		{
			t->registration_sequence = s_registration_sequence;
			if (!S_LoadSound (t))
				SS_Finding (def, path, def->use_line, 0, S_SetReport, NULL, "'use': sound/%s does not exist or does not load", def->use);
			else if (!t->kp_set)
				SS_Finding (def, path, def->use_line, 0, S_SetReport, NULL, "'use': sound/%s has no set (no sound/%s.props, or it was rejected)", def->use, def->use);
			else if (t->kp_set->owner != t)
				SS_Finding (def, path, def->use_line, 0, S_SetReport, NULL, "'use': sound/%s is itself a 'use' of another sound (no chains: name the sound that holds the set)", def->use);
			else
			{
				Z_Free (set);
				s->kp_set = t->kp_set;
				s->kp_set->users++;
				Com_DPrintf ("%s: plays the set of sound/%s\n", path, def->use);
				return;
			}
		}
	}
	if (!def->errors && !def->use[0])
	{
		unsigned	extra = def->keys & ~SS_BUILT_KEYS;

		if (extra)
		{
			for (i = 0; i < 15; i++)
				if (extra & (1u << i))
					break;
			SS_Finding (def, path, 0, 0, S_SetReport, NULL, "'%s' is not supported by this build yet: the set is rejected", SS_KeyName (1u << i));
		}
		else
			SS_CheckFiles (def, path, S_SetFileInfo, NULL, 0, S_SetReport, NULL);
	}
	if (def->errors)
	{
		Com_Printf ("%s rejected: %i error(s), none of the file is applied\n", path, def->errors);
		Z_Free (set);
		return;
	}

	// the resolved set
	for (i = 0; i < def->nlayers; i++)
		for (j = 0; j < def->layers[i].nfiles; j++)
		{
			set->sfx[i][j] = S_FindName (def->layers[i].files[j], false);
			if (def->layers[i].pick == SS_TOGETHER)
				set->has_together = 1;
		}
	set->rng.s = SS_Seed (s->name);
	for (i = 0; i < def->nlayers; i++)
	{
		if (def->layers[i].pick == SS_TOGETHER)
			SS_PickerInit (&set->together, def->layers[i].nfiles, def->variation);
		else
			SS_PickerInit (&set->own[i], def->layers[i].nfiles, def->variation);
	}
	for (i = 0; i < def->nlayers; i++)
		if (def->layers[i].env != SS_ENV_ANY)
			set->uses_env = 1;
	s_env_sets += set->uses_env;
	s->kp_set = set;
	Com_DPrintf ("%s: a set of %i layer(s)\n", path, def->nlayers);
}

// S_EndRegistration: sets are read again at every registration (a fixed seed per registration; s_sets takes effect)
void S_SetRegistration (void)
{
	int		i;

	S_SetStopAll ();
	for (i = 0; i < num_sfx; i++)
		if (known_sfx[i].kp_set && known_sfx[i].kp_set->owner != &known_sfx[i])
			S_SetDetach (&known_sfx[i]);		// users first: the owner frees the set
	for (i = 0; i < num_sfx; i++)
		S_SetDetach (&known_sfx[i]);
}

// S_AddLoopSounds: an entity loop sound plays its plain file; one line per sound says so
void S_SetLoopNote (sfx_t *sfx)
{
	if (sfx->kp_loopwarned)
		return;
	sfx->kp_loopwarned = true;
	Com_Printf ("sound/%s: its set does not apply to an entity loop sound (the original file loops)\n", sfx->name);
}

//=============================================================================
// the pending list and the voice pool

void S_SetStopAll (void)
{
	int		i;

	for (i = 0; i < MAX_SETVOICES; i++)
	{
		sfx_t	*sfx = s_setvoices[i].ch.sfx;

		if (sfx && sfx->kp_scale != 0.0f && sfx->kp_scale != 1.0)
		{
			Z_Free (sfx->cache);
			Z_Free (sfx);
		}
	}
	memset (s_setvoices, 0, sizeof(s_setvoices));
	for (i = 0; i < MAX_SETPLAYS; i++)
	{
		sfx_t	*sfx = s_setplays[i].sfx;

		if (sfx && s_setplays[i].next && sfx->kp_scale != 0.0f && sfx->kp_scale != 1.0)
		{
			Z_Free (sfx->cache);
			Z_Free (sfx);
		}
	}
	memset (s_setplays, 0, sizeof(s_setplays));
	s_setfree.next = s_setfree.prev = &s_setfree;
	s_setpending.next = s_setpending.prev = &s_setpending;
	for (i = 0; i < MAX_SETPLAYS; i++)
	{
		s_setplays[i].prev = &s_setfree;
		s_setplays[i].next = s_setfree.next;
		s_setplays[i].prev->next = &s_setplays[i];
		s_setplays[i].next->prev = &s_setplays[i];
	}
}

static void S_SetFreePlay (setplay_t *sp)
{
	sp->prev->next = sp->next;
	sp->next->prev = sp->prev;
	sp->sfx = NULL;
	sp->next = s_setfree.next;
	s_setfree.next->prev = sp;
	sp->prev = &s_setfree;
	s_setfree.next = sp;
}

static void S_SetStopVoice (setvoice_t *v)
{
	sfx_t	*sfx = v->ch.sfx;

	if (sfx && sfx->kp_scale != 0.0f && sfx->kp_scale != 1.0)
	{
		Z_Free (sfx->cache);
		Z_Free (sfx);
	}
	memset (v, 0, sizeof(*v));
}

// a voice is released (cut by a start on its slot, by its layer's voice limit, or stolen): it ends over its layer's `cut fade`, a linear ramp
// from its gain to 0; `cut fade = 0` is the 1999 hard cut. A releasing voice holds no slot and does not count against `voices`.
static void S_SetReleaseVoice (setvoice_t *v)
{
	if (v->rel_len)
		return;			// already releasing
	if (!v->cutfade)
	{
		S_SetStopVoice (v);
		return;
	}
	v->rel_len = v->rel_left = v->cutfade;
}

// a start on (entnum, entchannel), channel not 0, in either pool: the set voices that hold that slot are released (not those of the same trigger)
static void S_SetReleaseSlot (int entnum, int entchannel, unsigned trigger)
{
	int		i;

	if (!entchannel)
		return;
	for (i = 0; i < MAX_SETVOICES; i++)
	{
		setvoice_t	*v = &s_setvoices[i];

		if (v->ch.sfx && !v->rel_len && v->chanmode == SS_ORIGINAL && v->ch.entnum == entnum && v->ch.entchannel == entchannel && (!trigger || v->trigger != trigger))
			S_SetReleaseVoice (v);
	}
}

// S_IssuePlaysound (a stock sound starts on a slot)
void S_SetStockStart (int entnum, int entchannel)
{
	S_SetReleaseSlot (entnum, entchannel, 0);
}

// a stock channel holds (entnum, entchannel)
static channel_t *S_SetStockAt (int entnum, int entchannel)
{
	int		i;

	if (!entchannel)
		return NULL;
	for (i = 0; i < MAX_CHANNELS; i++)
		if (channels[i].sfx && channels[i].entnum == entnum && channels[i].entchannel == entchannel)
			return &channels[i];
	return NULL;
}

// a set voice starts on a slot: the stock channel there ends, as S_PickChannel's override does (its private pitch copy freed with it)
static void S_SetCutStock (int entnum, int entchannel)
{
	channel_t	*ch;

	while ((ch = S_SetStockAt (entnum, entchannel)) != NULL)
	{
		if (ch->sfx->kp_scale != 0.0f && ch->sfx->kp_scale != 1.0)
		{
			Z_Free (ch->sfx->cache);
			Z_Free (ch->sfx);
		}
		memset (ch, 0, sizeof(*ch));
	}
}

// the listener's distance to a voice's origin (0 for the listener's own sounds, as S_Spatialize treats them)
static float S_SetDist (setvoice_t *v)
{
	vec3_t	org, d;

	if (v->own || v->ch.entnum == cl.playernum + 1)
		return 0;
	if (v->ch.fixed_origin)
		VectorCopy (v->ch.origin, org);
	else
		CL_GetEntitySoundOrigin (v->ch.entnum, org);
	VectorSubtract (org, listener_origin, d);
	return VectorLength (d);
}

// a free voice, else the one with the lowest current volume; never the listener's own for another entity's sound
static setvoice_t *S_SetAllocVoice (int entnum)
{
	int			i, best = -1;
	float		lo = 1e30f;

	for (i = 0; i < MAX_SETVOICES; i++)
		if (!s_setvoices[i].ch.sfx)
			return &s_setvoices[i];
	for (i = 0; i < MAX_SETVOICES; i++)
	{
		setvoice_t	*v = &s_setvoices[i];
		float		vol;

		if (v->own && entnum != cl.playernum + 1)
			continue;
		vol = (float)(v->ch.leftvol + v->ch.rightvol) * v->gq * (v->rel_len ? (float)v->rel_left / v->rel_len : 1.0f);
		if (vol < lo)
		{
			lo = vol;
			best = i;
		}
	}
	if (best < 0)
		return NULL;
	S_SetStopVoice (&s_setvoices[best]);
	return &s_setvoices[best];
}

static void S_SetIssue (setplay_t *sp, int t)
{
	setvoice_t	*v;
	sfxcache_t	*sc;
	const ss_layer_t	*L = &sp->set->def.layers[sp->layer];

	if (sp->entchannel && L->channel == SS_ORIGINAL)
	{
		S_SetReleaseSlot (sp->entnum, sp->entchannel, sp->trigger);
		S_SetCutStock (sp->entnum, sp->entchannel);
	}
	if (L->channel == SS_FREE)
	{
		// `voices`: one more voice of this layer on this entity releases the oldest
		int		i, n, oldest;

		do
		{
			n = 0;
			oldest = -1;
			for (i = 0; i < MAX_SETVOICES; i++)
			{
				setvoice_t	*o = &s_setvoices[i];

				if (o->ch.sfx && !o->rel_len && o->set == sp->set && o->layer == sp->layer && o->ch.entnum == sp->entnum)
				{
					n++;
					if (oldest < 0 || o->serial < s_setvoices[oldest].serial)
						oldest = i;
				}
			}
			if (n >= L->voices)
				S_SetReleaseVoice (&s_setvoices[oldest]);
		} while (n > L->voices);
	}
	v = S_SetAllocVoice (sp->entnum);
	if (!v)
	{
		if (sp->sfx->kp_scale != 0.0f && sp->sfx->kp_scale != 1.0)
		{
			Z_Free (sp->sfx->cache);
			Z_Free (sp->sfx);
		}
		S_SetFreePlay (sp);
		return;
	}
	memset (v, 0, sizeof(*v));
	if (sp->attenuation == ATTN_STATIC)
		v->ch.dist_mult = sp->attenuation * 0.001;
	else
		v->ch.dist_mult = sp->attenuation * 0.0005;
	v->ch.master_vol = sp->volume;
	v->ch.entnum = sp->entnum;
	v->ch.entchannel = sp->entchannel;
	v->ch.sfx = sp->sfx;
	VectorCopy (sp->origin, v->ch.origin);
	v->ch.fixed_origin = sp->fixed_origin;
	v->set = sp->set;
	v->layer = sp->layer;
	v->file = sp->file;
	v->trigger = sp->trigger;
	v->serial = ++s_setserial;
	v->chanmode = L->channel;
	v->own = sp->own;
	v->gain = sp->gain;
	v->cutfade = (int)(L->cut_fade_ms * dma.speed * 0.001f + 0.5f);
	v->has_fin = L->has_fade_in;
	v->has_fout = L->has_fade_out;
	v->fin[0] = L->fade_in[0];
	v->fin[1] = L->fade_in[1];
	v->fout[0] = L->fade_out[0];
	v->fout[1] = L->fade_out[1];
	v->dist = S_SetDist (v);
	v->gq = v->gq_target = SS_GainQ16 (v->gain * SS_Fade (v->has_fin, v->fin, v->has_fout, v->fout, v->dist));
	v->pitch = sp->pitch;
	v->pitched = sp->pitch != 1.0f;
	if (v->pitched)
		v->step = (unsigned long long)((double)sp->pitch * 4294967296.0 + 0.5);

	S_Spatialize (&v->ch);
	S_FXInitChannel (&v->ch, NULL);

	if (s_capturing)
	{
		char	line[400];

		Com_sprintf (line, sizeof(line), "%i vol %g attn %g ent %i chan %i %s set %s layer %s file %i gain %.4f pitch %.4f dist %.1f env %s echo %i", t,
			(float)sp->volume, sp->attenuation, sp->entnum, sp->entchannel, sp->sfx->name, sp->set->owner->name,
			L->name[0] ? L->name : "-", sp->file, v->gq / 65536.0f, v->pitch, v->dist, sp->env == SS_INDOOR ? "indoor" : sp->env == SS_OUTDOOR ? "outdoor" : "any", s_reverb_test && s_reverb_test->value != 0);
		S_CaptureLogLine (line);
	}

	v->ch.pos = 0;
	sc = S_LoadSound (v->ch.sfx);
	if (sc && S_FXUseDoppler (&v->ch))
	{
		float eff_pitch = v->pitch * v->ch.fx_pitch;
		v->pitched = 1;
		v->fpos = 0;
		v->step = SNDFX_PitchToStep (eff_pitch);
		v->ch.end = t + SNDFX_RemainingOutputSamples (v->fpos, sc->length, v->step);
	}
	else if (v->pitched && sc)
		v->ch.end = t + (int)((((unsigned long long)sc->length << 32) + v->step - 1) / v->step);	// output samples until the position passes the end
	else
		v->ch.end = t + (sc ? sc->length : 0);
	S_SetFreePlay (sp);
}

//=============================================================================
// a trigger

// S_StartSound's start clock: the drift of s_beginofs, once per call (a set must not move the clock of the sounds after it differently)
static int S_SetDrift (void)
{
	int		start;

	start = (double)cl.frame.servertime * dma.speed * 0.001 + s_beginofs;
	if (start < paintedtime)
	{
		start = paintedtime;
		s_beginofs = start - ((double)cl.frame.servertime * dma.speed * 0.001);
	}
	else if (start > paintedtime + 0.3 * dma.speed)
	{
		start = paintedtime + 0.1 * dma.speed;
		s_beginofs = start - ((double)cl.frame.servertime * dma.speed * 0.001);
	}
	else
	{
		s_beginofs-=10;
	}
	return start;
}

static void S_SetExpand (vec3_t origin, int entnum, int entchannel, sfx_t *sfx, int vol, float attenuation, float scale, unsigned begin);
static int	s_set_evtag;		// the event tag S_SetExpand gives its starts

void S_SetTrigger (vec3_t origin, int entnum, int entchannel, sfx_t *sfx, float fvol, float attenuation, float timeofs)
{
	int			vol, start;
	unsigned	begin;
	float		scale = 1.0f;

	vol = fvol*255;
	if (timeofs < 0)
		scale = -timeofs;		// Kingpin's pitch request (a negative timeofs) multiplies the set's pitch (at mix time, no private copy)
	if (timeofs < 0)
		timeofs = 0;
	start = S_SetDrift ();
	if (!timeofs)
		begin = paintedtime;
	else
		begin = start + timeofs * dma.speed;
	S_SetExpand (origin, entnum, entchannel, sfx, vol, attenuation, scale, begin);
}

/*
animation events of the view weapon, on time. The client maps each event's client time T to a sample through the event clock
(S_EventClockSample: the pair soundtime / cl.time after every S_Update, kept as an anchor while it agrees within 10 ms) and starts it with
S_StartEventAt; one that will not happen is taken back with S_CancelEvent while its first sample is not painted. S_EventDrift runs S_StartSound's
drift of the start clock once per observation that fires events, so the server's own sounds start where they did.
Played as S_StartSound (NULL, cl.playernum + 1, CHAN_AUTO, sfx, fvol, ATTN_NORM, ...) would, a set included, never muted.
*/
static int		s_evc_valid, s_evc_st, s_evc_pt, s_evc_cl;
static double	s_eva_off;				// the anchor: sample - cl.time * rate / 1000
static int		s_eva_valid, s_eva_count;
static int		s_evtag;

void S_EventClockSample (void)
{
	double		off;

	if (!sound_started || !dma.speed)
		return;
	s_evc_st = soundtime;
	s_evc_pt = paintedtime;
	s_evc_cl = cl.time;
	s_evc_valid = 1;
	if (s_capturing && CL_AnimEventsActive ())
	{
		char	line[120];

		Com_sprintf (line, sizeof(line), "%i frame cl %i soundtime %i paintedtime %i", paintedtime, cl.time, soundtime, paintedtime);
		S_CaptureLogLine (line);
	}
	off = (double)soundtime - (double)cl.time * dma.speed * 0.001;
	if (!s_eva_valid || fabs (off - s_eva_off) > 0.010 * dma.speed)
	{
		if (s_capturing && CL_AnimEventsActive ())
		{
			char	line[200];

			Com_sprintf (line, sizeof(line), "%i evanchor cl %i st %i offset %.1f (was %.1f, %i)", paintedtime, cl.time, soundtime, off, s_eva_valid ? s_eva_off : 0.0, s_eva_valid);
			S_CaptureLogLine (line);
		}
		s_eva_off = off;
		s_eva_valid = 1;
		s_eva_count++;
	}
}

// the mixer's lead (paintedtime - soundtime of the last S_Update) in ms, and whether there is a clock at all
qboolean S_EventLead (float *lead_ms)
{
	if (!s_evc_valid || !s_eva_valid || !dma.speed)
		return false;
	*lead_ms = (float)(s_evc_pt - s_evc_st) * 1000.0f / dma.speed;
	return true;
}

// the sample on which client time T is heard
double S_EventSample (double T)
{
	return s_eva_off + T * dma.speed * 0.001;
}

int S_EventPainted (void)
{
	return paintedtime;
}

void S_EventDrift (void)
{
	if (sound_started)
		S_SetDrift ();
}

// starts an event's sound on `begin`; returns its tag (0: not started)
int S_StartEventAt (sfx_t *sfx, float fvol, int begin, double T, int obs, const char *kind, int shift)
{
	sfxcache_t	*sc;
	playsound_t	*ps, *sort;
	int			tag;

	if (!sound_started || !sfx)
		return 0;
	sc = S_LoadSound (sfx);
	if (!sc)
		return 0;
	if (++s_evtag <= 0)
		s_evtag = 1;
	tag = s_evtag;
	if (s_capturing)
	{
		char	line[300];

		Com_sprintf (line, sizeof(line), "%i event %s T %.3f cl %i soundtime %i paintedtime %i sf %i %s shift %i tag %i", begin, sfx->name, T, cl.time, soundtime,
			paintedtime, obs, kind, shift, tag);
		S_CaptureLogLine (line);
	}
	if (sfx->kp_set)
	{
		s_set_evtag = tag;
		S_SetExpand (NULL, cl.playernum + 1, 0, sfx, (int)(fvol*255), ATTN_NORM, 1.0f, (unsigned)begin);
		s_set_evtag = 0;
		return tag;
	}
	ps = S_AllocPlaysound ();
	if (!ps)
		return 0;
	ps->kp_scale = 1.0f;
	ps->fixed_origin = false;
	ps->entnum = cl.playernum + 1;
	ps->entchannel = 0;
	ps->attenuation = ATTN_NORM;
	ps->volume = (int)(fvol*255);
	ps->sfx = sfx;
	ps->begin = (unsigned)begin;
	ps->evtag = tag;
	for (sort = s_pendingplays.next; sort != &s_pendingplays && sort->begin < ps->begin; sort = sort->next)
		;
	ps->next = sort;
	ps->prev = sort->prev;
	ps->next->prev = ps;
	ps->prev->next = ps;
	return tag;
}

// takes back the starts of an event whose first sample is not painted yet; returns how many starts were removed (0: it has started)
int S_CancelEvent (int tag)
{
	playsound_t	*ps, *next;
	setplay_t	*sp, *snext;
	int			n = 0;

	if (!tag)
		return 0;
	for (ps = s_pendingplays.next; ps != &s_pendingplays; ps = next)
	{
		next = ps->next;
		if (ps->evtag == tag)
		{
			ps->prev->next = ps->next;
			ps->next->prev = ps->prev;
			S_FreePlaysound (ps);
			n++;
		}
	}
	for (sp = s_setpending.next; sp != &s_setpending; sp = snext)
	{
		snext = sp->next;
		if (sp->evtag == tag)
		{
			S_SetFreePlay (sp);
			n++;
		}
	}
	if (s_capturing)
	{
		char	line[120];

		Com_sprintf (line, sizeof(line), "%i evcancel tag %i removed %i", paintedtime, tag, n);
		S_CaptureLogLine (line);
	}
	return n;
}

/*
the impact sound of a casing (cl_casings.c). Played as S_StartSound (origin, 0, CHAN_AUTO, sfx, fvol, ATTN_NORM, 0) would, a set included, but
S_StartSound moves the start clock by 10 samples on every call (S_SetDrift), which would shift the sounds with a time offset that come after it; a casing's
impact has no offset and leaves the clock alone, so every other sound of the game is where it was without casings.
*/
void S_StartWorldSound (vec3_t origin, sfx_t *sfx, float fvol)
{
	sfxcache_t	*sc;
	playsound_t	*ps, *sort;

	if (!sound_started || !sfx)
		return;
	sc = S_LoadSound (sfx);
	if (!sc)
		return;
	if (sfx->kp_set)
	{
		S_SetExpand (origin, 0, 0, sfx, (int)(fvol*255), ATTN_NORM, 1.0f, paintedtime);
		return;
	}
	ps = S_AllocPlaysound ();
	if (!ps)
		return;
	ps->kp_scale = 1.0f;
	ps->fixed_origin = true;
	VectorCopy (origin, ps->origin);
	ps->entnum = 0;
	ps->entchannel = 0;
	ps->attenuation = ATTN_NORM;
	ps->volume = (int)(fvol*255);
	ps->sfx = sfx;
	ps->begin = paintedtime;
	for (sort = s_pendingplays.next; sort != &s_pendingplays && sort->begin < ps->begin; sort = sort->next)
		;
	ps->next = sort;
	ps->prev = sort->prev;
	ps->next->prev = ps;
	ps->prev->next = ps;
}

// one trigger of a set: one start per active layer on `begin` (plus each layer's delay)
static void S_SetExpand (vec3_t origin, int entnum, int entchannel, sfx_t *sfx, int vol, float attenuation, float scale, unsigned begin)
{
	sndset_t	*set = sfx->kp_set;
	ss_set_t	*def = &set->def;
	int			i, tog = 0, own = entnum == cl.playernum + 1, env = SS_ENV_ANY;
	float		u_tog = 0;
	int			tog_range = 0;

	set->triggers++;
	s_settrigger++;
	if (set->uses_env)
		env = S_SetEnvOf (origin, entnum, own);
	for (i = 0; i < def->nlayers; i++)
		if (def->layers[i].pick == SS_TOGETHER && def->layers[i].cents[1] != def->layers[i].cents[0])
			tog_range = 1;
	// the draws of a trigger, always in this order: the together pick, the together pitch (when a together layer has a range), then per layer its
	// own pick, its volume (a range) and its own pitch (a range)
	if (set->has_together)
		tog = SS_Pick (&set->together, &set->rng);
	if (tog_range)
		u_tog = SS_Rand01 (&set->rng);
	for (i = 0; i < def->nlayers; i++)
	{
		const ss_layer_t	*L = &def->layers[i];
		int					file = L->pick == SS_TOGETHER ? tog : SS_Pick (&set->own[i], &set->rng);
		float				db = L->vol[0], cents = L->cents[0];
		setplay_t			*sp, *sort;
		sfx_t				*play;
		sfxcache_t			*sc;

		if (L->vol[1] != L->vol[0])
			db = L->vol[0] + (L->vol[1] - L->vol[0]) * SS_Rand01 (&set->rng);
		if (L->pick == SS_TOGETHER)
			cents = L->cents[0] + (L->cents[1] - L->cents[0]) * u_tog;
		else if (L->cents[1] != L->cents[0])
			cents = L->cents[0] + (L->cents[1] - L->cents[0]) * SS_Rand01 (&set->rng);
		if ((L->listener == SS_OWN && !own) || (L->listener == SS_OTHER && own))
			continue;
		if (L->env != SS_ENV_ANY && L->env != env)
			continue;			// the layer is for the other environment
		play = set->sfx[i][file];
		if (!play)
			continue;
		sc = S_LoadSound (play);
		if (!sc)
			continue;
		sp = s_setfree.next;
		if (sp == &s_setfree)
		{
			if (!s_setdropped++)
				Com_DPrintf ("sound sets: more than %i layer starts pending, a start is dropped\n", MAX_SETPLAYS);
			continue;
		}
		sp->prev->next = sp->next;
		sp->next->prev = sp->prev;
		sp->sfx = play;
		sp->set = set;
		sp->layer = i;
		sp->file = file;
		sp->trigger = s_settrigger;
		sp->volume = vol;
		sp->attenuation = attenuation;
		sp->entnum = entnum;
		sp->entchannel = entchannel;
		sp->own = own;
		sp->gain = SS_DbToGain (db);
		sp->pitch = SS_CentsToRatio (cents) * (scale > 0 ? scale : 1.0f);
		sp->env = env;
		if (origin)
		{
			VectorCopy (origin, sp->origin);
			sp->fixed_origin = true;
		}
		else
			sp->fixed_origin = false;
		sp->begin = begin + (unsigned)(L->delay_ms * dma.speed * 0.001f + 0.5f);
		sp->evtag = s_set_evtag;
		for (sort = s_setpending.next; sort != &s_setpending && sort->begin < sp->begin; sort = sort->next)	// as S_StartSound: a start goes before the pending ones of the same sample
			;
		sp->next = sort;
		sp->prev = sort->prev;
		sp->next->prev = sp;
		sp->prev->next = sp;
	}
}

//=============================================================================
// mixing

// S_PaintChannels, after the stock playsounds of the block were issued: set starts due now are issued (so that a stock channel they cut ends
// before it is painted), and the block ends before a later set start that would cut a stock channel. Returns the block's end.
int S_SetBlockStart (int end)
{
	setplay_t	*sp;

	while ((sp = s_setpending.next) != &s_setpending && (int)sp->begin <= paintedtime)
		S_SetIssue (sp, paintedtime);
	for (sp = s_setpending.next; sp != &s_setpending && (int)sp->begin < end; sp = sp->next)
		if (sp->entchannel && sp->set->def.layers[sp->layer].channel == SS_ORIGINAL && S_SetStockAt (sp->entnum, sp->entchannel))
		{
			end = sp->begin;
			break;
		}
	return end;
}

// sample i of channel c (of `stride` interleaved) of a sound, as a 16-bit value (8-bit samples are stored signed, see ResampleSfx)
static int S_SetSampleAt (const sfxcache_t *sc, int stride, int c, long long i)
{
	if (sc->width == 1)
		return ((const signed char *)sc->data)[i * stride + c] * 256;
	return ((const short *)sc->data)[i * stride + c];
}

// one interpolated sample of channel c (of `stride` interleaved) at position i + t (0 <= t < 1): Catmull-Rom over 4 samples, 0 outside the file
static float S_SetInterp (const sfxcache_t *sc, int stride, int c, long long i, float t)
{
	int		len = sc->length;
	float	xm1 = (i - 1 >= 0 && i - 1 < len) ? S_SetSampleAt (sc, stride, c, i - 1) : 0;
	float	x0 = (i >= 0 && i < len) ? S_SetSampleAt (sc, stride, c, i) : 0;
	float	x1 = (i + 1 < len) ? S_SetSampleAt (sc, stride, c, i + 1) : 0;
	float	x2 = (i + 2 < len) ? S_SetSampleAt (sc, stride, c, i + 2) : 0;

	return x0 + 0.5f * t * (x1 - xm1 + t * (2.0f * xm1 - 5.0f * x0 + 4.0f * x1 - x2 + t * (3.0f * (x0 - x1) + x2 - xm1)));
}

static int S_SetRound (float f)
{
	return (int)floor (f + 0.5f);
}

/*
The general paint of a set voice: mix-time pitch (32.32 fixed-point position, 4-point interpolation), a gain that moves to a new distance fade over
SET_GAIN_RAMP samples, and a release ramp (gq * rel_left / rel_len). The arithmetic per sample is the 1999 one, ((data * vol) * gain) >> 24.
*/
static void S_SetPaintGeneral (setvoice_t *v, sfxcache_t *sc, int count, int offset)
{
	channel_t	*ch = &v->ch;
	portable_samplepair_t	*samp = &paintbuffer[offset];
	int			i, lv, rv, own, l, r, use_eq;
	long long	g;

	lv = ch->leftvol*snd_vol;
	rv = ch->rightvol*snd_vol;
	own = ch->entnum == cl.playernum+1 || (!ch->autosound && ch->dist_mult == 0);
	use_eq = (!own) && S_FXUseSpatialEQ (ch);
	for (i = 0; i < count; i++, samp++)
	{
		if (v->gramp)
		{
			v->gq += (v->gq_target - v->gq) / v->gramp;
			v->gramp--;
		}
		g = v->gq;
		if (v->rel_len)
		{
			if (v->rel_left <= 0)
				break;
			g = g * v->rel_left / v->rel_len;
			v->rel_left--;
		}
		if (v->pitched)
		{
			long long	k = (long long)(v->fpos >> 32);
			float		t = (float)(v->fpos & 0xFFFFFFFFu) * (1.0f / 4294967296.0f);

			if (sc->stereo)
			{
				l = S_SetRound (S_SetInterp (sc, 2, 0, k, t));
				r = S_SetRound (S_SetInterp (sc, 2, 1, k, t));
				if (!own)
					l = r = (l + r) >> 1;
			}
			else
				l = r = S_SetRound (S_SetInterp (sc, 1, 0, k, t));
			v->fpos += v->step;
		}
		else
		{
			int		k = ch->pos + i;

			if (sc->stereo)
			{
				l = S_SetSampleAt (sc, 2, 0, k);
				r = S_SetSampleAt (sc, 2, 1, k);
				if (!own)
					l = r = (l + r) >> 1;
			}
			else
				l = r = S_SetSampleAt (sc, 1, 0, k);
		}
		if (use_eq)
			l = r = S_SetRound (SNDFX_LPFProcessSample (&ch->fx_lpf, (float)l));
		samp->left += (int)(((long long)l * lv * g) >> 24);
		samp->right += (int)(((long long)r * rv * g) >> 24);
	}
	if (v->pitched)
		ch->pos = (int)(v->fpos >> 32);
	else
		ch->pos += i;
}

// one voice over count samples from paintbuffer[offset]: the 1999 integer arithmetic of S_PaintChannelFrom8 / From16 / FromStereo16 (never
// Kingpin's echo taps), times the gain in Q16: at 65536 the result is the 1999 one exactly, ((data * vol) >> 8)
static void S_SetPaintVoice (setvoice_t *v, sfxcache_t *sc, int count, int offset)
{
	channel_t	*ch = &v->ch;
	portable_samplepair_t	*samp = &paintbuffer[offset];
	long long	g = v->gq;
	int			i, lv, rv, data;

	if (v->rel_len || v->pitched || v->gramp || S_FXUseSpatialEQ (ch))
	{
		S_SetPaintGeneral (v, sc, count, offset);
		return;
	}

	if (sc->stereo)
	{
		short	*sfx = (short *)sc->data + ch->pos * 2;

		lv = ch->leftvol*snd_vol;
		rv = ch->rightvol*snd_vol;
		if (ch->entnum == cl.playernum+1 || (!ch->autosound && ch->dist_mult == 0))
			for (i = 0; i < count; i++, samp++, sfx += 2)
			{
				samp->left += (int)(((long long)(sfx[0] * lv) * g) >> 24);
				samp->right += (int)(((long long)(sfx[1] * rv) * g) >> 24);
			}
		else
			for (i = 0; i < count; i++, samp++, sfx += 2)
			{
				data = (sfx[0] + sfx[1]) >> 1;
				samp->left += (int)(((long long)(data * lv) * g) >> 24);
				samp->right += (int)(((long long)(data * rv) * g) >> 24);
			}
	}
	else if (sc->width == 1)
	{
		// S_PaintChannelFrom8 (snd_mix.c): the scale table row is leftvol >> 3, as in the original game
		signed char	*sfx = (signed char *)sc->data + ch->pos;
		int			*lscale, *rscale;

		if (ch->leftvol > 255)
			ch->leftvol = 255;
		if (ch->rightvol > 255)
			ch->rightvol = 255;
		lscale = snd_scaletable[ch->leftvol >> 3];
		rscale = snd_scaletable[ch->rightvol >> 3];
		for (i = 0; i < count; i++, samp++)
		{
			data = (unsigned char)sfx[i];
			samp->left += (int)(((long long)lscale[data] * g) >> 16);
			samp->right += (int)(((long long)rscale[data] * g) >> 16);
		}
	}
	else
	{
		short	*sfx = (short *)sc->data + ch->pos;

		lv = ch->leftvol*snd_vol;
		rv = ch->rightvol*snd_vol;
		for (i = 0; i < count; i++, samp++)
		{
			data = sfx[i];
			samp->left += (int)(((long long)(data * lv) * g) >> 24);
			samp->right += (int)(((long long)(data * rv) * g) >> 24);
		}
	}
	ch->pos += count;
}

static void S_SetPaintRange (int t0, int t1)
{
	int		i;

	for (i = 0; i < MAX_SETVOICES; i++)
	{
		setvoice_t	*v = &s_setvoices[i];
		channel_t	*ch = &v->ch;
		int			ltime = t0, count;
		sfxcache_t	*sc;

		while (ltime < t1)
		{
			if (!ch->sfx || (!ch->leftvol && !ch->rightvol))
				break;
			sc = S_LoadSound (ch->sfx);
			if (!sc || sc->length <= 0)
				break;
			if (S_FXUseDoppler (ch))
			{
				float eff_pitch = v->pitch * ch->fx_pitch;
				if (!v->pitched)
				{
					int p = ch->pos < 0 ? 0 : (ch->pos > sc->length ? sc->length : ch->pos);
					v->fpos = ((unsigned long long)(unsigned int)p) << 32;
					v->pitched = 1;
				}
				v->step = SNDFX_PitchToStep (eff_pitch);
				ch->end = ltime + SNDFX_RemainingOutputSamples (v->fpos, sc->length, v->step);
			}
			else if (v->pitched && v->pitch == 1.0f)
			{
				int p = (int)((v->fpos + 0x80000000ULL) >> 32);
				if (p < 0)
					p = 0;
				else if (p > sc->length)
					p = sc->length;
				ch->pos = p;
				ch->end = ltime + (sc->length - ch->pos);
				v->pitched = 0;
			}
			else if (v->pitched && v->pitch != 1.0f)
			{
				unsigned long long base_step = SNDFX_PitchToStep (v->pitch);
				if (v->step != base_step)
				{
					v->step = base_step;
					ch->end = ltime + SNDFX_RemainingOutputSamples (v->fpos, sc->length, v->step);
				}
			}
			count = t1 - ltime;
			if (ch->end - ltime < count)
				count = ch->end - ltime;
			if (v->rel_len && v->rel_left < count)
				count = v->rel_left;
			if (count > 0)
			{
				S_SetPaintVoice (v, sc, count, ltime - paintedtime);
				ltime += count;
			}
			if (ltime >= ch->end || (v->rel_len && v->rel_left <= 0))
			{
				S_SetStopVoice (v);
				break;
			}
		}
	}
}

// S_PaintChannels, after the stock channels of the block [paintedtime, end): the set voices, each start at its own sample
void S_SetPaint (int end)
{
	int			ltime = paintedtime, next;
	setplay_t	*sp;

	while (ltime < end)
	{
		while ((sp = s_setpending.next) != &s_setpending && (int)sp->begin <= ltime)
			S_SetIssue (sp, ltime);
		next = end;
		if (sp != &s_setpending && (int)sp->begin < end)
			next = sp->begin;
		S_SetPaintRange (ltime, next);
		ltime = next;
	}
}

// S_Update, after the stock channels: respatialize; a voice that went silent ends (as a stock channel does)
void S_SetUpdate (void)
{
	int		i;

	S_SetEnvListener ();

	for (i = 0; i < MAX_SETVOICES; i++)
	{
		setvoice_t	*v = &s_setvoices[i];

		if (!v->ch.sfx)
			continue;
		S_Spatialize (&v->ch);
		if (!v->ch.leftvol && !v->ch.rightvol)
		{
			S_SetStopVoice (v);
			continue;
		}
		S_FXUpdateChannel (&v->ch, NULL, MAX_CHANNELS + i);
		if (v->has_fin || v->has_fout)
		{
			int		target = SS_GainQ16 (v->gain * SS_Fade (v->has_fin, v->fin, v->has_fout, v->fout, S_SetDist (v)));

			if (target != v->gq_target)
			{
				v->gq_target = target;
				v->gramp = SET_GAIN_RAMP;
			}
		}
	}
}

/*
=============================================================================
Wrap-up
=============================================================================
*/

// the sound names the client starts on its own (cl_fx.c: muzzle flashes, CL_ParseMuzzleFlash3; cl_tent.c registers the temp-entity table at map load
// already): the ones that have a set are registered with the map, so a set never decodes its files at the first shot. A stock install has no .props:
// nothing is registered and nothing changes.
static const char *const s_client_sounds[] =
{
	"weapons/melee/swing.wav", "weapons/pistol/silencer.wav", "weapons/blastf1a.wav", "weapons/hyprbf1a.wav", "weapons/shotgun/shotgf1b.wav",
	"weapons/shotgun/shotgr1b.wav", "weapons/shotgun/sshotf1b.wav", "weapons/hmg/hmg.wav", "weapons/railgf1a.wav", "weapons/rocket_launcher/rl_fire.wav",
	"weapons/grenade_launcher/gl_fire.wav", "misc/tele1.wav", "misc/bigtele.wav", "weapons/bullethit_tin.wav", "weapons/bullethit_tin2.wav",
	"weapons/bullethit_tin3.wav", "weapons/pistol/pistola1.wav", "weapons/pistol/pistola2.wav", "weapons/pistol/pistola3.wav",
	"weapons/pistol/pistola4.wav", "weapons/pistol/pistolf1.wav", "weapons/pistol/pistolf2.wav", "weapons/pistol/pistolf3.wav",
	"weapons/pistol/pistolf4.wav", "weapons/machinegun/machgf1b.wav", "weapons/machinegun/machgf2b.wav", "weapons/machinegun/machgf3b.wav",
	"weapons/machinegun/machgf4b.wav", "weapons/machinegun/machgf5b.wav"
};

void S_SetRegisterClientSounds (void)
{
	char	path[MAX_QPATH + 16];
	int		i;

	if (!sound_started_ () || !s_sets || !s_sets->value)
		return;
	for (i = 0; i < (int)(sizeof(s_client_sounds) / sizeof(s_client_sounds[0])); i++)
	{
		Com_sprintf (path, sizeof(path), "sound/%s.props", s_client_sounds[i]);
		if (FS_FileGamedir (path) >= 0)
			S_RegisterSound ((char *)s_client_sounds[i]);
	}
}

// s_setlist: the loaded sets, their layers and the memory of their files
static void S_SetList_f (void)
{
	int				i, l, f, n = 0, total = 0;

	for (i = 0; i < num_sfx; i++)
	{
		sfx_t		*s = &known_sfx[i];
		sndset_t	*set = s->kp_set;
		int			bytes = 0, files = 0;

		if (!set)
			continue;
		if (set->owner != s)
		{
			Com_Printf ("%-44s use = %s\n", s->name, set->owner->name);
			continue;
		}
		for (l = 0; l < set->def.nlayers; l++)
			for (f = 0; f < set->def.layers[l].nfiles; f++)
			{
				sfx_t	*x = set->sfx[l][f];
				int		k;

				for (k = 0; k < f; k++)
					if (set->sfx[l][k] == x)
						break;
				if (k < f || !x || !x->cache)
					continue;
				files++;
				bytes += x->cache->length * x->cache->width * (x->cache->stereo + 1);
			}
		bytes += sizeof(sndset_t);
		Com_Printf ("%-44s %i layer(s), %i file(s), %i KB, %u trigger(s)%s\n", s->name, set->def.nlayers, files, (bytes + 1023) / 1024, set->triggers,
			set->users ? va (", %i use", set->users) : "");
		for (l = 0; l < set->def.nlayers; l++)
		{
			const ss_layer_t	*L = &set->def.layers[l];

			Com_Printf ("    %-12s %2i file(s) %s %s %s%s\n", L->name[0] ? L->name : "-", L->nfiles,
				L->listener == SS_OWN ? "own" : L->listener == SS_OTHER ? "other" : "any", L->channel == SS_FREE ? "free" : "original",
				L->env == SS_INDOOR ? "indoor" : L->env == SS_OUTDOOR ? "outdoor" : "", L->pick == SS_OWNPICK ? " pick own" : "");
		}
		n++;
		total += bytes;
	}
	Com_Printf ("%i set(s), %i KB (the layer files decoded at %i Hz and the set records; a file two sets share is counted twice)\n", n, (total + 1023) / 1024,
		dma.speed);
}

// s_setplay NAME [own|other] [DISTANCE] [indoor|outdoor]: audition a set (the original when it has none) without a firefight; `other` places it
// DISTANCE units in front of the listener (default 200), with ATTN_NORM
static void S_SetPlay_f (void)
{
	char	name[MAX_QPATH];
	int		i, own = 1, env = -1;
	float	dist = 200;
	vec3_t	org;
	sfx_t	*sfx;

	if (Cmd_Argc () < 2)
	{
		Com_Printf ("usage: s_setplay NAME [own|other] [DISTANCE] [indoor|outdoor]   (NAME below sound/, e.g. weapons/machinegun/machgf1b.wav)\n");
		return;
	}
	if (!FS_NameInGame (Cmd_Argv (1)))
		return;
	Com_sprintf (name, sizeof(name), "%s", Cmd_Argv (1));
	for (i = 2; i < Cmd_Argc (); i++)
	{
		char	*a = Cmd_Argv (i);

		if (!Q_strcasecmp (a, "own"))
			own = 1;
		else if (!Q_strcasecmp (a, "other"))
			own = 0;
		else if (!Q_strcasecmp (a, "indoor"))
			env = SS_INDOOR;
		else if (!Q_strcasecmp (a, "outdoor"))
			env = SS_OUTDOOR;
		else if (atof (a) > 0 || !strcmp (a, "0"))
			dist = (float)atof (a);
		else
		{
			Com_Printf ("s_setplay: '%s' is not own, other, a distance, indoor or outdoor\n", a);
			return;
		}
	}
	sfx = S_RegisterSound (name);
	if (!sfx || !S_LoadSound (sfx))
	{
		Com_Printf ("s_setplay: sound/%s does not load\n", name);
		return;
	}
	Com_Printf ("s_setplay: %s, %s%s%s\n", name, sfx->kp_set ? "its set" : "no set: the original", own ? ", own" : va (", other at %g units", dist),
		env == SS_INDOOR ? ", indoor" : env == SS_OUTDOOR ? ", outdoor" : "");
	s_setplay_env = env;
	if (own)
		S_StartSound (NULL, cl.playernum + 1, 0, sfx, 1, ATTN_NORM, 0);
	else
	{
		VectorMA (listener_origin, dist, listener_forward, org);
		S_StartSound (org, 0, 0, sfx, 1, ATTN_NORM, 0);
	}
	s_setplay_env = -1;
}

void S_SetInit (void)
{
	s_sets = Cvar_Get ("s_sets", "1", CVAR_ARCHIVE);
	s_setenv = Cvar_Get ("s_setenv", "-1", 0);
	Cmd_AddCommand ("s_setlist", S_SetList_f);
	Cmd_AddCommand ("s_setplay", S_SetPlay_f);
	S_SetStopAll ();
}
