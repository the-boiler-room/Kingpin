/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// snd_dma.c -- main control for any streaming sound output device

#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <inttypes.h>

#include "client.h"
#include "snd_loc.h"
#include "snd_codec.h"
#include "../qcommon/kp_svopts.h"

void S_Play(void);
void S_SoundList(void);
void S_Update_();
void S_StopAllSounds(void);


// =======================================================================
// Internal sound data & structures
// =======================================================================

// only begin attenuating sound volumes when outside the FULLVOLUME range
#define		SOUND_FULLVOLUME	80

#define		SOUND_LOOPATTENUATE	0.003

int			s_registration_sequence;

channel_t   channels[MAX_CHANNELS];

qboolean	snd_initialized = false;
int			sound_started=0;
static qboolean	s_commands_added;	// S_Init added its commands; they stay when the device fails to start

dma_t		dma;

vec3_t		listener_origin;
vec3_t		listener_forward;
vec3_t		listener_right;
vec3_t		listener_up;

qboolean	s_registering;

int			soundtime;		// sample PAIRS
int   		paintedtime; 	// sample PAIRS

// during registration it is possible to have more sounds
// than could actually be referenced during gameplay,
// because we don't want to free anything until we are
// sure we won't need it.
sfx_t		known_sfx[MAX_SFX];		// MAX_SFX: snd_loc.h (raised for the layer files of sound sets)
int			num_sfx;

#define		MAX_PLAYSOUNDS	128
playsound_t	s_playsounds[MAX_PLAYSOUNDS];
playsound_t	s_freeplays;
playsound_t	s_pendingplays;

int			s_beginofs;

cvar_t		*s_volume;
cvar_t		*s_testsound;
cvar_t		*s_loadas8bit;
cvar_t		*s_khz;
cvar_t		*s_show;
cvar_t		*s_mixahead;
cvar_t		*s_primary;
cvar_t		*s_reverb;
cvar_t		*s_reverb_delay;
cvar_t		*s_reverb_count;
cvar_t		*s_reverb_volscale;
cvar_t		*s_reverb_test;
cvar_t		*s_reverb;			// 0: no reverb, 1: the echoes of s_reverb_test (Kingpin 1.21), 2 and up (the default): the room reverb (snd_reverb.c)
cvar_t		*s_async;		// sounds load on a thread (snd_async.c), as the community patch
cvar_t		*s_spatial_eq;	// KPX: distance air-absorption + wall/underwater occlusion LPF
cvar_t		*s_doppler;		// KPX: velocity-based Doppler pitch shift
cvar_t		*s_jump_timing;	// KPX: trim leading jump silence + immediate local jump audio


int		s_rawend;
portable_samplepair_t	s_rawsamples[MAX_RAW_SAMPLES];


/*
===============================================================================

s_capture: the mixer's output into a WAV file

While `s_capture FILE` is set, every sample pair the mixer paints is appended to FILE (in the game directory) as 16-bit stereo PCM
at the mixer rate, clamped exactly as S_TransferPaintBuffer clamps it for the device, and FILE.log gets one line per sound that
starts (painted time, volume, attenuation, entity, channel, name). The mixer's clock then comes from the client's frame time
(cls.frametime, which `fixedtime` makes exact) instead of the device's play position, so a timedemo with fixedtime paints the
same samples at the same times on every run and on every build: two captures are compared byte for byte. The device still
plays what is painted (out of step with real time, which is expected). Setting the cvar to "" closes the file. The header
is rewritten after every block, so a capture whose game is killed is still a valid WAV file.
===============================================================================
*/
cvar_t		*s_capture;
cvar_t		*s_models;		// custom model sounds (S_RegisterSexedSound)
static FILE	*s_capfile;
static FILE	*s_caplog;
static unsigned	s_capbytes;
static double	s_capclock;		// the virtual device position (sample pairs) while capturing
qboolean	s_capturing;

static void S_CapPut32 (byte *p, unsigned v)
{
	p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = v >> 24;
}

static void S_CaptureHeader (void)
{
	byte	h[44];

	memcpy (h, "RIFF", 4);
	S_CapPut32 (h + 4, 36 + s_capbytes);
	memcpy (h + 8, "WAVEfmt ", 8);
	S_CapPut32 (h + 16, 16);
	h[20] = 1; h[21] = 0;		// PCM
	h[22] = 2; h[23] = 0;		// stereo
	S_CapPut32 (h + 24, dma.speed);
	S_CapPut32 (h + 28, dma.speed * 4);
	h[32] = 4; h[33] = 0;
	h[34] = 16; h[35] = 0;
	memcpy (h + 36, "data", 4);
	S_CapPut32 (h + 40, s_capbytes);
	fseek (s_capfile, 0, SEEK_SET);
	fwrite (h, 1, 44, s_capfile);
	fseek (s_capfile, 0, SEEK_END);
}

static void S_CaptureClose (void)
{
	if (s_capfile)
	{
		S_CaptureHeader ();
		fclose (s_capfile);
		Com_Printf ("s_capture: closed, %u sample pairs\n", s_capbytes / 4);
	}
	if (s_caplog)
		fclose (s_caplog);
	s_capfile = NULL;
	s_caplog = NULL;
	s_capturing = false;
}

// once a frame: opens or closes the capture when the cvar changed, and advances the virtual clock
static void S_CaptureFrame (void)
{
	char	path[MAX_OSPATH];

	if (s_capture->modified)
	{
		s_capture->modified = false;
		S_CaptureClose ();
		if (s_capture->string[0])
		{
			Com_sprintf (path, sizeof(path), "%s/%s", FS_Gamedir (), s_capture->string);
			s_capfile = FS_fopen (path, "wb");
			if (!s_capfile)
			{
				Com_Printf ("s_capture: cannot write %s\n", path);
				return;
			}
			Com_sprintf (path, sizeof(path), "%s/%s.log", FS_Gamedir (), s_capture->string);
			s_caplog = FS_fopen (path, "w");
			s_capbytes = 0;
			S_CaptureHeader ();
			s_capclock = soundtime;
			s_capturing = true;
			Com_Printf ("s_capture: writing %s/%s (%i Hz, the mixer clock follows the frame time)\n", FS_Gamedir (), s_capture->string, dma.speed);
		}
	}
	if (s_capturing)
		s_capclock += cls.frametime * dma.speed;
}

// S_PaintChannels: the block about to be transferred
void S_CaptureWrite (portable_samplepair_t *pb, int count)
{
	short	out[2 * 512];
	int		i, n, k, val;

	if (!s_capfile)
		return;
	if (!s_capbytes)
		Com_Printf ("s_capture: the first sample is painted time %i\n", paintedtime);	// log times -> sample numbers of the file
	while (count > 0)
	{
		n = count > 512 ? 512 : count;
		for (i = 0; i < n; i++)
			for (k = 0; k < 2; k++)
			{
				val = (k ? pb[i].right : pb[i].left) >> 8;
				if (val > 0x7fff)
					val = 0x7fff;
				else if (val < (short)0x8000)
					val = (short)0x8000;
				out[i * 2 + k] = val;
			}
		fwrite (out, 4, n, s_capfile);
		s_capbytes += n * 4;
		pb += n;
		count -= n;
	}
	S_CaptureHeader ();
	if (s_caplog)
		fflush (s_caplog);	// the harness kills the game at the end of a timedemo
}

static void S_CaptureLog (playsound_t *ps)
{
	if (s_caplog)
		fprintf (s_caplog, "%i vol %g attn %g ent %i chan %i %s\n", paintedtime, ps->volume, ps->attenuation, ps->entnum, ps->entchannel,
			ps->sfx ? ps->sfx->name : "?");
}

// a set voice's start (the stock line's fields, then the set's: snd_setplay.c)
void S_CaptureLogLine (const char *line)
{
	if (s_caplog)
		fprintf (s_caplog, "%s\n", line);
}


// ====================================================================
// User-setable variables
// ====================================================================


void S_SoundInfo_f(void)
{
	if (!sound_started)
	{
		Com_Printf ("sound system not started\n");
		return;
	}
	
    Com_Printf("%5d stereo\n", dma.channels - 1);
    Com_Printf("%5d samples\n", dma.samples);
    Com_Printf("%5d samplepos\n", dma.samplepos);
    Com_Printf("%5d samplebits\n", dma.samplebits);
    Com_Printf("%5d submission_chunk\n", dma.submission_chunk);
    Com_Printf("%5d speed\n", dma.speed);
    Com_Printf("0x%" PRIxPTR " dma buffer\n", (uintptr_t)dma.buffer);
}



// the resampler (snd_codec.c) stops the game this way when it runs out of memory
static void S_CodecFatal (const char *msg)
{
	if (S_AsyncIsLoader ())
		S_AsyncFatal (msg);		// the main thread stops the game
	Com_Error (ERR_FATAL, "%s", msg);
}

/*
================
S_DeviceSpeed

The device rate for s_khz. 1999 set 44100 for s_khz 44 and then overwrote it with 11025 (an "if" where an "else if"
belonged); 48 is new. Kingpin's reverb (CL_UpdateReverb) stays a 22 kHz-only effect, as in 1999.
================
*/
int S_DeviceSpeed (void)
{
	if (s_khz->value == 48)
		return 48000;
	if (s_khz->value == 44)
		return 44100;
	if (s_khz->value == 22)
		return 22050;
	return 11025;
}

/*
================
S_RemoveCommands

Removes the commands S_Init adds
================
*/
static void S_RemoveCommands (void)
{
	if (!s_commands_added)
		return;
	s_commands_added = false;

	Cmd_RemoveCommand("play");
	Cmd_RemoveCommand("stopsound");
	Cmd_RemoveCommand("soundlist");
	Cmd_RemoveCommand("soundinfo");
	Cmd_RemoveCommand("s_setlist");
	Cmd_RemoveCommand("s_setplay");
}

/*
================
S_Init
================
*/
// Shutdown sound engine
void S_Init (void)
{
	cvar_t	*cv;

	snd_fatal = S_CodecFatal;
	Com_Printf("\n------- sound initialization -------\n");

	cv = Cvar_Get ("s_initsound", "1", 0);
	if (!cv->value)
		Com_Printf ("not initializing.\n");
	else
	{
		s_volume = Cvar_Get ("s_volume", "0.7", CVAR_ARCHIVE);
		if (cl_physical_memory->value < 128.0f)
		{
			// Kingpin: low memory machines default to 8 bit, 11 kHz sound
			s_loadas8bit = Cvar_Get ("s_loadas8bit", "1", 0);
			s_khz = Cvar_Get ("s_khz", "11", 0);
			Cvar_ForceSet ("s_loadas8bit", "1");
			Cvar_ForceSet ("s_khz", "11");
		}
		else
		{
			s_loadas8bit = Cvar_Get ("s_loadas8bit", "0", 0);
			s_khz = Cvar_Get ("s_khz", "22", 0);
		}
		s_mixahead = Cvar_Get ("s_mixahead", "0.06", CVAR_ARCHIVE);
		s_show = Cvar_Get ("s_show", "0", 0);
		s_testsound = Cvar_Get ("s_testsound", "0", 0);
		s_primary = Cvar_Get ("s_primary", "0", 0);	// win32 specific
		Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
		S_MemInit ();
		s_reverb_delay = Cvar_Get ("s_reverb_delay", "1500", 0);
		s_reverb_count = Cvar_Get ("s_reverb_count", "4", 0);
		s_reverb_volscale = Cvar_Get ("s_reverb_volscale", "0.4", 0);
		s_reverb_test = Cvar_Get ("s_reverb_test", "0", 0);
		s_reverb = Cvar_Get ("s_reverb", "2", CVAR_ARCHIVE);
		s_capture = Cvar_Get ("s_capture", "", 0);
		s_async = Cvar_Get ("s_async", "1", 0);	// as the community patch (not saved): 0 = the loader thread is not used
		s_models = Cvar_Get ("s_models", "1", CVAR_ARCHIVE);	// as the community patch's "custom model sounds"
		s_spatial_eq = Cvar_Get ("s_spatial_eq", "1", CVAR_ARCHIVE);
		s_doppler = Cvar_Get ("s_doppler", "1", CVAR_ARCHIVE);
		s_jump_timing = Cvar_Get ("s_jump_timing", "1", CVAR_ARCHIVE);
		s_capture->modified = true;		// a +set s_capture on the command line starts with the first frame
		S_SetInit ();					// sound sets (s_sets, the set voice pool)

		Cmd_AddCommand("play", S_Play);
		Cmd_AddCommand("stopsound", S_StopAllSounds);
		Cmd_AddCommand("soundlist", S_SoundList);
		Cmd_AddCommand("soundinfo", S_SoundInfo_f);
		s_commands_added = true;

		if (!SNDDMA_Init())
			return;

		S_InitScaletable ();

		sound_started = 1;
		num_sfx = 0;

		soundtime = 0;
		paintedtime = 0;

		Com_DPrintf ("sound sampling rate: %i\n", dma.speed);
		// the device in one structured event (the init steps are debug)
		KPLOG (LA_SOUND, LL_DEBUG, "sound.init", "rate=%d bits=%d channels=%d", dma.speed, dma.samplebits, dma.channels);

		S_StopAllSounds ();
		S_AsyncInit ();
	}

	Com_Printf("------------------------------------\n");
}


// =======================================================================
// Shutdown sound engine
// =======================================================================

void S_Shutdown(void)
{
	int		i;
	sfx_t	*sfx;

	S_RemoveCommands ();

	if (!sound_started)
		return;

	S_AsyncFlush ();			// the loader thread uses no sound after this
	S_AsyncShutdown ();
	S_CaptureClose ();
	SNDDMA_Shutdown();

	sound_started = 0;

	// free all sounds
	S_SetRegistration ();		// the sets first (they point at sounds)
	for (i=0, sfx=known_sfx ; i < num_sfx ; i++,sfx++)
	{
		if (!sfx->name[0])
			continue;
		if (sfx->cache)
			Z_Free (sfx->cache);
		memset (sfx, 0, sizeof(*sfx));
	}

	num_sfx = 0;
}


// =======================================================================
// Load a sound
// =======================================================================

// the slot a new sound name takes: an empty one, or the next past num_sfx; -1 when the table is full
static int S_FreeSlot (void)
{
	int		i;

	for (i=0 ; i < num_sfx ; i++)
		if (!known_sfx[i].name[0])
			return i;
	return num_sfx < MAX_SFX ? num_sfx : -1;
}

// frees every sound the current registration has not registered (while a map registers its sounds: the earlier map's)
// and detaches every set, which is read again as its sound loads
static void S_DropUnregistered (void)
{
	int		i;
	sfx_t	*sfx;

	S_AsyncFlush ();
	S_SetRegistration ();	// every set is read again (the load loop of S_EndRegistration attaches them)
	for (i=0, sfx=known_sfx ; i < num_sfx ; i++,sfx++)
	{
		if (!sfx->name[0] || sfx->registration_sequence == s_registration_sequence)
			continue;
		if (sfx->cache)	// it is possible to have a leftover
			Z_Free (sfx->cache);	// from a server that didn't finish loading
		memset (sfx, 0, sizeof(*sfx));
	}
}

/*
==================
S_FindName

==================
*/
sfx_t *S_FindName (char *name, qboolean create)
{
	int		i;
	sfx_t	*sfx;

	if (!name)
		Com_Error (ERR_FATAL, "S_FindName: NULL\n");
	// a name from a server, a demo or a file: an empty or over-long one is no sound
	if (!name[0])
	{
		Com_Printf ("WARNING: empty sound name ignored\n");
		return NULL;
	}
	if (strlen(name) >= MAX_QPATH)
	{
		Com_Printf ("WARNING: sound name too long, ignored: %s\n", name);
		return NULL;
	}

	// see if already loaded
	for (i=0 ; i < num_sfx ; i++)
		if (!strcmp(known_sfx[i].name, name))
		{
			return &known_sfx[i];
		}

	if (!create)
		return NULL;

	// a full table while a map registers its sounds first drops the earlier map's sounds, as the end of the registration
	// does; a name that still does not fit is not loaded
	i = S_FreeSlot ();
	if (i < 0 && s_registering)
	{
		S_DropUnregistered ();
		i = S_FreeSlot ();
	}
	if (i < 0)
	{
		Com_Printf ("WARNING: the sound table is full (%i sounds), %s is not loaded\n", MAX_SFX, name);
		return NULL;
	}
	if (i == num_sfx)
		num_sfx++;

	sfx = &known_sfx[i];
	memset (sfx, 0, sizeof(*sfx));
	strcpy (sfx->name, name);
	sfx->registration_sequence = s_registration_sequence;

	return sfx;
}

/*
S_FindName for a set's layer and `use` names, NULL without a message when the table is full (the set parser reports
the set as rejected). The name is checked by the set parser (under MAX_QPATH, not empty).
*/
sfx_t *S_FindNameTry (char *name)
{
	sfx_t	*sfx = S_FindName (name, false);

	if (sfx || S_FreeSlot () < 0)
		return sfx;
	return S_FindName (name, true);
}


/*
=====================
S_BeginRegistration

=====================
*/
static void S_ModelSoundsClear (void);

void S_BeginRegistration (void)
{
	S_AsyncFlush ();			// the sounds of the last map are freed
	S_ModelSoundsClear ();		// a map (or game directory) change may bring other files
	S_FXResetAll ();			// clear listener velocity & acoustics across map changes
	s_registration_sequence++;
	s_registering = true;
}

/*
==================
S_RegisterSound

==================
*/
sfx_t *S_RegisterSound (char *name)
{
	sfx_t	*sfx;

	if (!sound_started)
		return NULL;

	sfx = S_FindName (name, true);
	if (!sfx)
		return NULL;
	sfx->registration_sequence = s_registration_sequence;

	// the sound is loaded when it is first played (S_StartSound), or by S_EndRegistration

	return sfx;
}


/*
=====================
S_EndRegistration

=====================
*/
void S_EndRegistration (void)
{
	int		i;
	sfx_t	*sfx;
	int		size;

	S_DropUnregistered ();	// free any sounds not from this registration sequence

	// make sure the others are paged in
	for (i=0, sfx=known_sfx ; i < num_sfx ; i++,sfx++)
	{
		if (sfx->cache)
		{
			size = sfx->cache->length*sfx->cache->width;
			Com_PageInMemory ((byte *)sfx->cache, size);
		}
	}

	// load everything in
	for (i=0, sfx=known_sfx ; i < num_sfx ; i++,sfx++)
	{
		if (!sfx->name[0])
			continue;
		S_LoadSound (sfx);
	}

	s_registering = false;
}

/*
=====================
S_FreeSounds

Frees the data and the sets of every sound; the names stay, and each sound loads again when it next plays
=====================
*/
void S_FreeSounds (void)
{
	int		i;
	sfx_t	*sfx;

	if (!sound_started)
		return;

	S_AsyncFlush ();
	S_SetRegistration ();
	for (i=0, sfx=known_sfx ; i < num_sfx ; i++,sfx++)
	{
		if (sfx->cache)
		{
			Z_Free (sfx->cache);
			sfx->cache = NULL;
		}
		sfx->kp_refused = false;
		sfx->kp_jump_onset_pos = 0;
		sfx->kp_jump_onset_done = false;
	}
}


//=============================================================================

static void S_FreeScaledSfx (sfx_t *sfx)
{
	if (sfx && sfx->kp_scale != 0.0f && sfx->kp_scale != 1.0f)
	{
		if (sfx->cache)
			Z_Free (sfx->cache);
		Z_Free (sfx);
	}
}

static void S_ClearChannel (channel_t *ch)
{
	S_FreeScaledSfx (ch->sfx);
	memset (ch, 0, sizeof(*ch));
}

/*
=================
S_PickChannel
=================
*/
channel_t *S_PickChannel(int entnum, int entchannel)
{
    int			ch_idx;
    int			first_to_die;
    int			life_left;
	channel_t	*ch;

	if (entchannel<0)
		Com_Error (ERR_DROP, "S_PickChannel: entchannel<0");

// Check for replacement sound, or find the best one to replace
    first_to_die = -1;
    life_left = 0x7fffffff;
    for (ch_idx=0 ; ch_idx < MAX_CHANNELS ; ch_idx++)
    {
		if (entchannel != 0		// channel 0 never overrides
		&& channels[ch_idx].entnum == entnum
		&& channels[ch_idx].entchannel == entchannel)
		{	// always override sound from same entity
			first_to_die = ch_idx;
			break;
		}

		// don't let monster sounds override player sounds
		if (cl.playernum >= 0 && channels[ch_idx].entnum == cl.playernum+1 && entnum != cl.playernum+1 && channels[ch_idx].sfx)
			continue;

		if (channels[ch_idx].end - paintedtime < life_left)
		{
			life_left = channels[ch_idx].end - paintedtime;
			first_to_die = ch_idx;
		}
   }

	if (first_to_die == -1)
		return NULL;

	ch = &channels[first_to_die];
	// Kingpin: a channel whose sfx carries a pitch/scale float (sfx_t + 0x48, not 0 or 1) owns a
	// private copy of the sound; free it with the channel
	S_ClearChannel (ch);

    return ch;
}       

/*
=================
S_SpatializeOrigin

Used for spatializing channels and autosounds
=================
*/
void S_SpatializeOrigin (vec3_t origin, float master_vol, float dist_mult, int *left_vol, int *right_vol)
{
    vec_t		dot;
    vec_t		dist;
    vec_t		lscale, rscale, scale;
    vec3_t		source_vec;

	if (cls.state != ca_active)
	{
		*left_vol = *right_vol = 255;
		return;
	}

// calculate stereo seperation and distance attenuation
	VectorSubtract(origin, listener_origin, source_vec);

	dist = VectorNormalize(source_vec);
	dist -= SOUND_FULLVOLUME;
	if (dist < 0)
		dist = 0;			// close enough to be at full volume
	dist *= dist_mult;		// different attenuation levels
	
	dot = DotProduct(listener_right, source_vec);

	if (dma.channels == 1 || !dist_mult)
	{ // no attenuation = no spatialization
		rscale = 1.0;
		lscale = 1.0;
	}
	else
	{
		rscale = 0.5 * (1.0 + dot);
		lscale = 0.5*(1.0 - dot);
	}

	// add in distance effect
	scale = (1.0 - dist) * rscale;
	*right_vol = (int) (master_vol * scale);
	if (*right_vol < 0)
		*right_vol = 0;

	scale = (1.0 - dist) * lscale;
	*left_vol = (int) (master_vol * scale);
	if (*left_vol < 0)
		*left_vol = 0;
}

/*
=================
S_Spatialize
=================
*/
void S_Spatialize(channel_t *ch)
{
	vec3_t		origin;

	// anything coming from the view entity will always be full volume
	if (cl.playernum >= 0 && ch->entnum == cl.playernum+1)
	{
		ch->leftvol = ch->master_vol;
		ch->rightvol = ch->master_vol;
		return;
	}

	if (ch->fixed_origin)
	{
		VectorCopy (ch->origin, origin);
	}
	else
		CL_GetEntitySoundOrigin (ch->entnum, origin);

	S_SpatializeOrigin (origin, ch->master_vol, ch->dist_mult, &ch->leftvol, &ch->rightvol);
}

/*
===============================================================================

KPX optional Spatial Audio EQ (s_spatial_eq) and Doppler pitch shift (s_doppler)

===============================================================================
*/
static vec3_t	s_fx_last_lis_org;
static vec3_t	s_fx_lis_vel;
static int		s_fx_last_sframe;
static qboolean	s_fx_lis_valid;
static int		s_fx_lis_underwater;
static int		s_fx_last_update_ms;
static float	s_fx_frame_dt = 0.016f;
static qboolean	s_fx_eq_enabled = false;
static qboolean	s_fx_dop_enabled = false;

static qboolean S_FXIsViewEntity (int entnum)
{
	int chase_ent;

	if (cl.playernum >= 0 && entnum == cl.playernum + 1)
		return true;
	if (cl.frame.valid)
	{
		const pmove_state_t *pm = &cl.frame.playerstate.pmove;
		chase_ent = SNDFX_ChaseTargetEnt (
			pm->pm_type == PM_FREEZE ? 1 : 0,
			(pm->pm_flags & PMF_NO_PREDICTION) ? 1 : 0,
			pm->pm_time, CL_MAX_CLIENTS ());
		if (chase_ent > 0 && entnum == chase_ent)
			return true;
	}
	return false;
}

static qboolean S_FXChannelDopplerEligible (const channel_t *ch)
{
	int loopstart = (ch && ch->sfx && ch->sfx->cache) ? ch->sfx->cache->loopstart : -1;
	return SNDFX_IsDopplerEligibleChannel ((ch && ch->autosound) ? 1 : 0, loopstart) ? true : false;
}

#define SNDFX_MAX_BMODELS	128

typedef struct
{
	int		entnum;
	int		headnode;
	vec3_t	origin;
	vec3_t	angles;
	vec3_t	absmin;
	vec3_t	absmax;
} sndfx_bmodel_t;

static sndfx_bmodel_t	s_fx_bmodels[SNDFX_MAX_BMODELS];
static int				s_fx_num_bmodels = 0;
static unsigned			s_fx_bmodels_gen = 0;
static int				s_fx_frame_traces = 0;
#define SNDFX_FRAME_TRACE_BUDGET	8
#define SNDFX_QUIET_EQ_VOL			16
#define SNDFX_SINGLE_RAY_VOL		48
#define SNDFX_SINGLE_RAY_DIST		768.0f

void S_FXResetAll (void)
{
	VectorClear (s_fx_last_lis_org);
	VectorClear (s_fx_lis_vel);
	s_fx_last_sframe = 0;
	s_fx_lis_valid = false;
	s_fx_lis_underwater = 0;
	s_fx_last_update_ms = 0;
	s_fx_frame_dt = 0.016f;
	s_fx_eq_enabled = false;
	s_fx_dop_enabled = false;
	s_fx_num_bmodels = 0;
	s_fx_bmodels_gen = 0;
}

static void S_FXCollectBmodels (void)
{
	int			i;
	unsigned	map_gen;

	s_fx_num_bmodels = 0;
	if (cls.state != ca_active || !cl.frame.valid || !cl.model_clip || !cl_parse_entities)
		return;
	map_gen = CM_MapGeneration ();
	if (cl_model_clip_gen != map_gen)
		return;
	s_fx_bmodels_gen = map_gen;

	for (i = 0; i < cl.frame.num_entities && s_fx_num_bmodels < SNDFX_MAX_BMODELS; i++)
	{
		int				num = (cl.frame.parse_entities + i) & cl_parse_entities_mask;
		entity_state_t	*ent = &cl_parse_entities[num];
		cmodel_t		*cmodel;
		sndfx_bmodel_t	*bm;

		if (ent->solid != 31)
			continue;
		if (ent->renderfx2 & RF2_SURF_ALPHA)
			continue;
		if (ent->modelindex <= 0 || ent->modelindex >= CL_MAX_MODELS ())
			continue;
		cmodel = cl.model_clip[ent->modelindex];
		if (!cmodel)
			continue;

		bm = &s_fx_bmodels[s_fx_num_bmodels++];
		bm->entnum = ent->number;
		bm->headnode = cmodel->headnode;
		VectorCopy (ent->origin, bm->origin);
		VectorCopy (ent->angles, bm->angles);
		if (ent->angles[0] == 0.0f && ent->angles[1] == 0.0f && ent->angles[2] == 0.0f)
		{
			VectorAdd (ent->origin, cmodel->mins, bm->absmin);
			VectorAdd (ent->origin, cmodel->maxs, bm->absmax);
		}
		else
		{
			float mx = fabsf (cmodel->mins[0]) > fabsf (cmodel->maxs[0]) ? fabsf (cmodel->mins[0]) : fabsf (cmodel->maxs[0]);
			float my = fabsf (cmodel->mins[1]) > fabsf (cmodel->maxs[1]) ? fabsf (cmodel->mins[1]) : fabsf (cmodel->maxs[1]);
			float mz = fabsf (cmodel->mins[2]) > fabsf (cmodel->maxs[2]) ? fabsf (cmodel->mins[2]) : fabsf (cmodel->maxs[2]);
			float rad = sqrtf (mx * mx + my * my + mz * mz);
			bm->absmin[0] = ent->origin[0] - rad;
			bm->absmin[1] = ent->origin[1] - rad;
			bm->absmin[2] = ent->origin[2] - rad;
			bm->absmax[0] = ent->origin[0] + rad;
			bm->absmax[1] = ent->origin[1] + rad;
			bm->absmax[2] = ent->origin[2] + rad;
		}
	}
}

static int S_FXTraceBlocked (const float start[3], const float end[3], void *ctx)
{
	vec3_t	s, e, d;
	float	seg_len;
	trace_t	tr;
	int		ignore_ent = ctx ? *(const int *)ctx : 0;

	s[0] = start[0]; s[1] = start[1]; s[2] = start[2];
	e[0] = end[0];   e[1] = end[1];   e[2] = end[2];

	tr = CM_BoxTrace (s, e, vec3_origin, vec3_origin, 0, MASK_SOLID);
	if (tr.fraction < 1.0f && tr.surface && (tr.surface->flags & SURF_ALPHA))
		tr = CM_BoxTrace (s, e, vec3_origin, vec3_origin, 0, CONTENTS_SOLID);	// wire fences do not block sound

	if (tr.allsolid || tr.startsolid)
		return 1;

	VectorSubtract (e, s, d);
	seg_len = VectorLength (d);
	if (tr.fraction < 1.0f)
	{
		/* Ignore grazing hits right at the sound origin (e.g. bullet impacts placed on a wall face) */
		if ((1.0f - tr.fraction) * seg_len > 4.0f)
			return 1;
	}

	/* Ablation 6c: Include SOLID_BSP brush-model doors, shutters, and movable walls
	 * using the frame-cached bmodel AABB list so closed doors genuinely muffle audio. */
	if (s_fx_num_bmodels > 0 && s_fx_bmodels_gen == CM_MapGeneration ())
	{
		float	rmin[3], rmax[3];
		int		i;

		for (i = 0; i < 3; i++)
		{
			rmin[i] = s[i] < e[i] ? s[i] : e[i];
			rmax[i] = s[i] > e[i] ? s[i] : e[i];
		}

		for (i = 0; i < s_fx_num_bmodels; i++)
		{
			const sndfx_bmodel_t *bm = &s_fx_bmodels[i];
			trace_t btr;

			if (ignore_ent > 0 && bm->entnum == ignore_ent)
				continue;
			if (rmax[0] < bm->absmin[0] || rmin[0] > bm->absmax[0]
				|| rmax[1] < bm->absmin[1] || rmin[1] > bm->absmax[1]
				|| rmax[2] < bm->absmin[2] || rmin[2] > bm->absmax[2])
				continue;

			btr = CM_TransformedBoxTrace (s, e, vec3_origin, vec3_origin, bm->headnode, MASK_SOLID, bm->origin, bm->angles);
			if (btr.fraction < 1.0f && btr.surface && (btr.surface->flags & SURF_ALPHA))
				continue;
			if (btr.allsolid || btr.startsolid)
				return 1;
			if (btr.fraction < 1.0f && (1.0f - btr.fraction) * seg_len > 4.0f)
				return 1;
		}
	}

	return 0;
}

static void S_FXUpdateListener (void)
{
	qboolean	eq_on = (s_spatial_eq && s_spatial_eq->value != 0 && KP_OptEnabled ("s_spatial_eq")) ? true : false;
	qboolean	dop_on = (s_doppler && s_doppler->value != 0 && KP_OptEnabled ("s_doppler")) ? true : false;
	vec3_t		delta, raw_vel;
	float		dt, alpha;

	s_fx_eq_enabled = eq_on;
	s_fx_dop_enabled = dop_on;
	s_fx_frame_traces = 0;

	if ((!eq_on && !dop_on) || cls.state != ca_active)
	{
		s_fx_lis_valid = false;
		VectorClear (s_fx_lis_vel);
		s_fx_lis_underwater = 0;
		s_fx_num_bmodels = 0;
		return;
	}

	if (eq_on)
		S_FXCollectBmodels ();
	else
		s_fx_num_bmodels = 0;

	if (s_fx_last_update_ms > 0 && cls.realtime >= s_fx_last_update_ms)
		dt = (float)(cls.realtime - s_fx_last_update_ms) * 0.001f;
	else
		dt = cls.frametime;
	if (dt < 0.001f)
		dt = 0.001f;
	else if (dt > 0.1f)
		dt = 0.1f;
	s_fx_frame_dt = dt;
	s_fx_last_update_ms = cls.realtime;

	if (eq_on)
	{
		s_fx_lis_underwater = ((CM_PointContents (listener_origin, 0) & MASK_WATER) != 0)
			|| ((cl.frame.playerstate.rdflags & RDF_UNDERWATER) != 0);
	}
	else
	{
		s_fx_lis_underwater = 0;
	}

	if (!dop_on)
	{
		s_fx_lis_valid = false;
		VectorClear (s_fx_lis_vel);
		return;
	}

	if (!s_fx_lis_valid || cl.frame.serverframe < s_fx_last_sframe)
	{
		VectorCopy (listener_origin, s_fx_last_lis_org);
		VectorClear (s_fx_lis_vel);
		s_fx_last_sframe = cl.frame.serverframe;
		s_fx_lis_valid = true;
		return;
	}

	VectorSubtract (listener_origin, s_fx_last_lis_org, delta);
	VectorCopy (listener_origin, s_fx_last_lis_org);
	s_fx_last_sframe = cl.frame.serverframe;

	/* Zero velocity on teleport / respawn jumps > 256u (matching snd_reverb.c RV_JUMP) */
	if (DotProduct (delta, delta) > SNDFX_TELEPORT_DIST * SNDFX_TELEPORT_DIST)
	{
		VectorClear (s_fx_lis_vel);
		return;
	}

	/* Listener velocity: fixed-point pmove velocity * 0.125f = world units/sec */
	raw_vel[0] = (float)cl.frame.kpx_pm_velocity[0] * 0.125f;
	raw_vel[1] = (float)cl.frame.kpx_pm_velocity[1] * 0.125f;
	raw_vel[2] = (float)cl.frame.kpx_pm_velocity[2] * 0.125f;
	if (raw_vel[0] == 0.0f && raw_vel[1] == 0.0f && raw_vel[2] == 0.0f)
	{
		raw_vel[0] = (float)cl.frame.playerstate.pmove.velocity[0] * 0.125f;
		raw_vel[1] = (float)cl.frame.playerstate.pmove.velocity[1] * 0.125f;
		raw_vel[2] = (float)cl.frame.playerstate.pmove.velocity[2] * 0.125f;
	}
	SNDFX_ClampVelocity (raw_vel, SNDFX_DOPPLER_MAX_SPEED);

	alpha = 1.0f - expf (-dt / 0.05f);
	s_fx_lis_vel[0] += (raw_vel[0] - s_fx_lis_vel[0]) * alpha;
	s_fx_lis_vel[1] += (raw_vel[1] - s_fx_lis_vel[1]) * alpha;
	s_fx_lis_vel[2] += (raw_vel[2] - s_fx_lis_vel[2]) * alpha;
}

static void S_FXUpdateChannelInternal (channel_t *ch, const vec3_t origin_override, int slot_index, qboolean snap)
{
	qboolean	eq_on = s_fx_eq_enabled;
	qboolean	dop_base = s_fx_dop_enabled;
	qboolean	dop_on = (dop_base && S_FXChannelDopplerEligible (ch)) ? true : false;
	vec3_t		org, d;
	float		dist;
	int			vol;

	if (!ch || !ch->sfx)
		return;

	vol = ch->leftvol + ch->rightvol;

	/* Strictly bypass non-positional (ATTN_NONE), UI/non-active, local player, and chased-player channels */
	if (cls.state != ca_active || S_FXIsViewEntity (ch->entnum)
		|| (!ch->autosound && ch->dist_mult == 0.0f))
	{
		if (ch->fx_lpf.active)
			SNDFX_LPFReset (&ch->fx_lpf);
		ch->fx_inited = 0;
		ch->fx_pitch = 1.0f;
		ch->fx_pitch_inited = 0;
		return;
	}

	if (!eq_on && !dop_on)
	{
		if (ch->fx_lpf.active)
			SNDFX_LPFReset (&ch->fx_lpf);
		ch->fx_inited = 0;
		ch->fx_pitch = 1.0f;
		ch->fx_pitch_inited = 0;
		return;
	}

	/* Ablation 6c: Keep 64-channel voice pool without burning occlusion rays or
	 * per-sample TPT-SVF on whisper-quiet distant combat channels (< -24 dB). */
	if (vol > 0 && vol < SNDFX_QUIET_EQ_VOL && !s_fx_lis_underwater && !dop_on)
	{
		ch->fx_inited = 2;
		ch->fx_pitch = 1.0f;
		ch->fx_pitch_inited = 0;
		return;
	}

	if (origin_override)
		VectorCopy (origin_override, org);
	else if (ch->fixed_origin)
		VectorCopy (ch->origin, org);
	else if (ch->entnum >= 0 && ch->entnum < CL_MAX_EDICTS () && cl_entities)
		CL_GetEntitySoundOrigin (ch->entnum, org);
	else
		VectorCopy (ch->origin, org);

	VectorSubtract (org, listener_origin, d);
	dist = VectorLength (d);

	if (eq_on)
	{
		float	cutoff_hz, gain;
		int		want_trace = snap || !ch->fx_inited
			|| cls.realtime >= ch->fx_next_trace_ms
			|| cls.realtime < ch->fx_next_trace_ms - 500;
		int		do_trace = 0;
		int		rate = dma.speed > 0 ? dma.speed : 22050;

		if (want_trace)
		{
			if (snap || !ch->fx_inited)
				do_trace = 1;
			else if (s_fx_frame_traces < SNDFX_FRAME_TRACE_BUDGET)
				do_trace = 1;
		}

		if (do_trace)
		{
			int ignore_ent = ch->fixed_origin ? 0 : ch->entnum;
			int single_ray = (s_fx_frame_traces >= SNDFX_FRAME_TRACE_BUDGET)
				|| (vol > 0 && vol < SNDFX_SINGLE_RAY_VOL)
				|| (dist > SNDFX_SINGLE_RAY_DIST);

			s_fx_frame_traces++;
			if (single_ray)
			{
				/* Fast 1-ray occlusion probe for distant/quiet or over-budget combat channels */
				ch->fx_occlusion = S_FXTraceBlocked (listener_origin, org, &ignore_ent) ? 1.0f : 0.0f;
			}
			else if (!origin_override && !ch->fixed_origin && ch->entnum >= 1 && ch->entnum <= CL_MAX_CLIENTS ())
			{
				/* Kingpin players have standing viewheight=40 (origin.z is knee/pelvis height).
				 * Probe chest/muzzle height (+28u, ceiling-clamped) so peeking over waist-high
				 * crates, stairs, railings, or windowsills never triggers false wall muffling. */
				vec3_t	top, upper_org;
				trace_t	tr;
				VectorCopy (org, top);
				top[2] += 28.0f;
				tr = CM_BoxTrace (org, top, vec3_origin, vec3_origin, 0, CONTENTS_SOLID);
				VectorCopy (tr.endpos, upper_org);
				if (tr.fraction < 1.0f && upper_org[2] > org[2] + 2.0f)
					upper_org[2] -= 2.0f;
				ch->fx_occlusion = SNDFX_ComputeEntityOcclusion (listener_origin, org, upper_org, S_FXTraceBlocked, &ignore_ent);
			}
			else
			{
				ch->fx_occlusion = SNDFX_ComputeOcclusion (listener_origin, org, S_FXTraceBlocked, &ignore_ent);
			}
			ch->fx_src_water = (CM_PointContents (org, 0) & MASK_WATER) != 0;
			/* Ablation 6c: Stagger across 16 x 6 ms buckets; refresh distant/quiet sounds less frequently */
			{
				int interval = (vol > 0 && vol < SNDFX_SINGLE_RAY_VOL) ? (SNDFX_TRACE_INTERVAL_MS * 2) : (SNDFX_TRACE_INTERVAL_MS + 32);
				ch->fx_next_trace_ms = cls.realtime + interval + ((slot_index & 15) * 6);
			}
		}

		/* Fast-path open-air bypass: unobstructed close/medium channels in air skip TPT-SVF completely */
		if (ch->fx_occlusion <= 0.001f && !s_fx_lis_underwater && !ch->fx_src_water && dist < 384.0f
			&& (!ch->fx_lpf.active || ch->fx_inited == 2 || snap || !ch->fx_inited))
		{
			if (ch->fx_lpf.active)
				SNDFX_LPFReset (&ch->fx_lpf);
			ch->fx_inited = 2;
		}
		else
		{
			SNDFX_ComputeSpatialEQ (dist, ch->fx_occlusion,
				s_fx_lis_underwater, ch->fx_src_water, rate, &cutoff_hz, &gain);
			SNDFX_LPFSetTarget (&ch->fx_lpf, rate, cutoff_hz, gain, (snap || !ch->fx_inited) ? 1 : 0);
			/* fx_inited: 1 = active LPF/ramping, 2 = settled open-air bypass (skips TPT-SVF in mixer) */
			ch->fx_inited = SNDFX_LPFIsOpenBypass (&ch->fx_lpf) ? 2 : 1;
		}
	}
	else if (ch->fx_lpf.active || ch->fx_inited)
	{
		SNDFX_LPFReset (&ch->fx_lpf);
		ch->fx_inited = 0;
	}

	if (dop_on)
	{
		vec3_t	raw_vel;
		float	target_pitch;

		VectorClear (raw_vel);
		if (!ch->fixed_origin && ch->entnum > 0 && ch->entnum < CL_MAX_EDICTS () && cl_entities)
		{
			const centity_t *ce = &cl_entities[ch->entnum];
			if (ce->serverframe == cl.frame.serverframe)
			{
				if (!ch->fx_vel_valid || cl.frame.serverframe < ch->fx_last_sframe
					|| ce->current.event == EV_PLAYER_TELEPORT
					|| ce->current.event == EV_OTHER_TELEPORT)
				{
					VectorClear (ch->fx_vel);
					ch->fx_vel_valid = 1;
					ch->fx_last_sframe = cl.frame.serverframe;
				}
				else
				{
					int df = cl.frame.serverframe - ch->fx_last_sframe;
					float snap_dt;
					if (df < 1)
						df = 1;
					else if (df > 4)
						df = 4;
					snap_dt = (float)df * ((cls.frame_msec > 0) ? ((float)cls.frame_msec * 0.001f) : 0.1f);
					if (!SNDFX_SafeDeltaVelocity (ce->prev.origin, ce->current.origin, snap_dt, raw_vel))
					{
						/* Entity teleported (> 256u jump) */
						VectorClear (ch->fx_vel);
					}
					else
					{
						float alpha = 1.0f - expf (-s_fx_frame_dt / 0.06f);
						ch->fx_vel[0] += (raw_vel[0] - ch->fx_vel[0]) * alpha;
						ch->fx_vel[1] += (raw_vel[1] - ch->fx_vel[1]) * alpha;
						ch->fx_vel[2] += (raw_vel[2] - ch->fx_vel[2]) * alpha;
					}
					ch->fx_last_sframe = cl.frame.serverframe;
				}
			}
			else
			{
				/* Decay velocity smoothly across transient PVS dropouts instead of hard zeroing */
				VectorScale (ch->fx_vel, 0.7f, ch->fx_vel);
			}
		}
		else
		{
			VectorClear (ch->fx_vel);
		}

		target_pitch = SNDFX_ComputeDopplerPitch (listener_origin, s_fx_lis_vel, org, ch->fx_vel);
		if (snap || !ch->fx_pitch_inited)
		{
			ch->fx_pitch = target_pitch;
			ch->fx_pitch_inited = 1;
		}
		else
		{
			ch->fx_pitch = SNDFX_SmoothPitch (ch->fx_pitch, target_pitch, s_fx_frame_dt);
		}
	}
	else
	{
		ch->fx_pitch = 1.0f;
		ch->fx_pitch_inited = 0;
	}
}

void S_FXInitChannel (channel_t *ch, const vec3_t origin_override)
{
	int slot_index;

	/* Ablation 6c: Derive actual channel slot index instead of hardcoded 0 so raycast refreshes stagger cleanly */
	if (ch >= channels && ch < channels + MAX_CHANNELS)
		slot_index = (int)(ch - channels);
	else
	{
		static int s_fx_ext_slot = 0;
		slot_index = MAX_CHANNELS + (s_fx_ext_slot++ & 15);
	}
	S_FXUpdateChannelInternal (ch, origin_override, slot_index, true);
}

void S_FXUpdateChannel (channel_t *ch, const vec3_t origin_override, int slot_index)
{
	S_FXUpdateChannelInternal (ch, origin_override, slot_index, false);
}

qboolean S_FXUseSpatialEQ (const channel_t *ch)
{
	if (!s_fx_eq_enabled || !s_spatial_eq || !s_spatial_eq->value)
		return false;
	if (!ch || !ch->sfx || !ch->fx_lpf.active)
		return false;
	if (ch->fx_inited == 2)
		return false;
	if (cls.state != ca_active)
		return false;
	if (S_FXIsViewEntity (ch->entnum))
		return false;
	if (!ch->autosound && ch->dist_mult == 0.0f)
		return false;
	return true;
}

qboolean S_FXUseDoppler (const channel_t *ch)
{
	if (!s_fx_dop_enabled || !s_doppler || !s_doppler->value)
		return false;
	if (!ch || !ch->sfx || !ch->fx_pitch_inited)
		return false;
	if (cls.state != ca_active)
		return false;
	if (S_FXIsViewEntity (ch->entnum))
		return false;
	if (!ch->autosound && ch->dist_mult == 0.0f)
		return false;
	if (!S_FXChannelDopplerEligible (ch))
		return false;
	return SNDFX_PitchIsActive (ch->fx_pitch) ? true : false;
}


/*
=================
S_AllocPlaysound
=================
*/
playsound_t *S_AllocPlaysound (void)
{
	playsound_t	*ps;

	ps = s_freeplays.next;
	if (ps == &s_freeplays)
		return NULL;		// no free playsounds

	// unlink from freelist
	ps->prev->next = ps->next;
	ps->next->prev = ps->prev;
	ps->evtag = 0;			// not an event unless S_StartEventAt says so
	ps->start_ofs_sec = 0.0f;
	
	return ps;
}


/*
=================
S_FreePlaysound
=================
*/
void S_FreePlaysound (playsound_t *ps)
{
	// unlink from channel
	ps->prev->next = ps->next;
	ps->next->prev = ps->prev;

	// add to free list
	ps->next = s_freeplays.next;
	s_freeplays.next->prev = ps;
	ps->prev = &s_freeplays;
	s_freeplays.next = ps;
}



/*
===============
S_IssuePlaysound

Take the next playsound and begin it on the channel
This is never called directly by S_Play*, but only
by the update loop.
===============
*/
void S_IssuePlaysound (playsound_t *ps)
{
	channel_t	*ch;
	sfxcache_t	*sc;

	if (s_show->value)
		Com_Printf ("Issue %i\n", ps->begin);
	// pick a channel to play on
	ch = ps->sfx->name[0] ? S_PickChannel(ps->entnum, ps->entchannel) : NULL;
	if (!ch)
	{
		S_FreeScaledSfx (ps->sfx);
		ps->sfx = NULL;
		S_FreePlaysound (ps);
		return;
	}
	S_SetStockStart (ps->entnum, ps->entchannel);	// a set voice on this slot ends (an empty pool without sets)

	// spatialize
	if (ps->attenuation == ATTN_STATIC)
		ch->dist_mult = ps->attenuation * 0.001;
	else
		ch->dist_mult = ps->attenuation * 0.0005;
	ch->master_vol = ps->volume;
	ch->entnum = ps->entnum;
	ch->entchannel = ps->entchannel;
	ch->sfx = ps->sfx;
	ps->sfx = NULL;
	VectorCopy (ps->origin, ch->origin);
	ch->fixed_origin = ps->fixed_origin;

	S_Spatialize(ch);

	if (s_capturing)
		S_CaptureLog (ps);

	ch->pos = 0;
	sc = S_LoadSound (ch->sfx);
	if (!sc || sc->length <= 0)
	{
		S_FreeScaledSfx (ch->sfx);
		ch->sfx = NULL;
		S_FreePlaysound (ps);
		return;
	}
	if (ps->start_ofs_sec > 0.0f && dma.speed > 0)
	{
		int start_pos = (int)(ps->start_ofs_sec * (float)dma.speed + 0.5f);
		if (start_pos >= sc->length)
		{
			S_FreeScaledSfx (ch->sfx);
			ch->sfx = NULL;
			S_FreePlaysound (ps);
			return;
		}
		ch->pos = start_pos;
		ch->end = paintedtime + (sc->length - start_pos);
	}
	else if (s_jump_timing && s_jump_timing->value && KP_OptEnabled ("s_jump_timing")
		&& SNDFX_IsPlayerJumpSound (ch->sfx->name))
	{
		int start_pos;

		if (!ch->sfx->kp_jump_onset_done)
		{
			int rate = (sc->speed > 0) ? sc->speed : dma.speed;
			ch->sfx->kp_jump_onset_pos = SNDFX_FindJumpOnsetSample (sc->data, sc->length, sc->width, sc->stereo, rate);
			ch->sfx->kp_jump_onset_done = true;
		}
		start_pos = ch->sfx->kp_jump_onset_pos;
		if (start_pos > 0 && start_pos < sc->length)
		{
			ch->pos = start_pos;
			ch->end = paintedtime + (sc->length - start_pos);
		}
		else
		{
			ch->end = paintedtime + sc->length;
		}
	}
	else
	{
		ch->end = paintedtime + sc->length;
	}

	S_FXInitChannel (ch, NULL);
	if (S_FXUseDoppler (ch))
	{
		ch->fx_fpos = ((uint64_t)(unsigned int)ch->pos) << SNDFX_FRAC_BITS;
		ch->fx_fpos_valid = 1;
		ch->end = paintedtime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, SNDFX_PitchToStep (ch->fx_pitch));
	}

	// free the playsound
	S_FreePlaysound (ps);
}

/*
s_models (custom model sounds, as the community patch): whether sound/actors/player/<model>/<sound> exists, cached per
path so the file system is asked once per model and sound (the cache is cleared at each map's registration). A full
cache asks the file system every time (no wrong answer).
*/
#define MODELSND_HASH	512

typedef struct
{
	char	path[MAX_QPATH];		// "" = free
	int		exists;
} modelsnd_t;

static modelsnd_t	modelsnd[MODELSND_HASH];

static void S_ModelSoundsClear (void)
{
	memset (modelsnd, 0, sizeof(modelsnd));
}

static qboolean S_ModelSoundExists (char *path)
{
	unsigned	h = 0;
	int			i, slot;
	char		*c;

	for (c = path; *c; c++)
		h = h * 31 + (unsigned char)*c;
	for (i = 0; i < MODELSND_HASH; i++)
	{
		slot = (h + i) & (MODELSND_HASH - 1);
		if (!modelsnd[slot].path[0])
		{
			CL_CopyString (modelsnd[slot].path, path, sizeof(modelsnd[slot].path));
			modelsnd[slot].exists = FS_LoadFile (va ("sound/%s", path), NULL) != -1;
			return modelsnd[slot].exists;
		}
		if (!strcmp (modelsnd[slot].path, path))
			return modelsnd[slot].exists;
	}
	return FS_LoadFile (va ("sound/%s", path), NULL) != -1;
}

// Start a sound effect
struct sfx_s *S_RegisterSexedSound (entity_state_t *ent, char *base)
{
	int				n;
	char			*p;
	char			model[MAX_QPATH];
	char			sexedFilename[MAX_QPATH];

	// determine what model the client is using
	model[0] = 0;
	if (cl.configstrings && ent && ent->number >= 1 && ent->number <= CL_MAX_CLIENTS())
	{
		n = CL_CS_PLAYERSKINS() + ent->number - 1;
		if (n >= 0 && n < CL_MAX_CONFIGSTRINGS() && cl.configstrings[n][0])
		{
			p = strchr(cl.configstrings[n], '\\');
			if (p)
			{
				p += 1;
				strncpy(model, p, sizeof(model) - 1);
				model[sizeof(model) - 1] = 0;
				p = strchr(model, '/');
				if (p)
					*p = 0;
			}
		}
	}

	// s_models: the model's own sound when it has one
	if (s_models && s_models->value && model[0] && !strchr (model, '.') && !strchr (model, ':'))
	{
		Com_sprintf (sexedFilename, sizeof(sexedFilename), "actors/player/%s/%s", model, base+1);
		if (S_ModelSoundExists (sexedFilename))
			return S_FindName (sexedFilename, true);
	}

	// if we can't figure it out, they're male
	if (strstr (model, "female"))

	// see if we already know of the model specific sound
	Com_sprintf (sexedFilename, sizeof(sexedFilename), "actors/player/%s/%s", "female", base+1);
	else
		Com_sprintf (sexedFilename, sizeof(sexedFilename), "actors/player/%s/%s", "male", base+1);

	return S_FindName (sexedFilename, true);
}


// =======================================================================
// Start a sound effect
// =======================================================================

/*
====================
S_StartSound

Validates the parms and ques the sound up
if pos is NULL, the sound will be dynamically sourced from the entity
Entchannel 0 will never override a playing sound
====================
*/
static void S_StartSoundInternal (vec3_t origin, int entnum, int entchannel, sfx_t *sfx, float fvol, float attenuation, float timeofs, float start_ofs_sec)
{
	sfxcache_t	*sc;
	int			vol;
	playsound_t	*ps, *sort;
	int			start;

	if (!sound_started || SV_DemoRewinding ())
		return;			// (a demo that is wound back plays no sound)

	if (!sfx)
		return;

	if (sfx->name[0] == '*')
	{
		sfx = S_RegisterSexedSound((cl_entities && entnum >= 0 && entnum < CL_MAX_EDICTS()) ? &cl_entities[entnum].current : NULL, sfx->name);
		if (!sfx)
			return;
	}

	// while the view weapon's model declares animation events, a sound it lists with `mute sound` is not played
	// for the listener's own entity (the events replace it). No declaration: nothing is muted.
	if (cl.playernum >= 0 && entnum == cl.playernum+1 && CL_AnimMuted (sfx->name))
		return;

	// make sure the sound is loaded; s_async: S_Update starts it when the loader thread has it
	// (offset starts load synchronously so start_ofs_sec is never lost across async queue handoff)
	if (start_ofs_sec <= 0.0f && !sfx->cache && S_AsyncQueue (origin, entnum, entchannel, sfx, fvol, attenuation, timeofs))
		return;
	sc = S_LoadSound (sfx);
	if (!sc)
		return;		// couldn't load the sound's data

	// a sound with a set plays its layers (snd_setplay.c); every other sound takes the code below
	if (start_ofs_sec <= 0.0f && sfx->kp_set)
	{
		S_SetTrigger (origin, entnum, entchannel, sfx, fvol, attenuation, timeofs);
		return;
	}

	vol = fvol*255;

	// make the playsound_t
	ps = S_AllocPlaysound ();
	if (!ps)
		return;

	// Kingpin: pitch scale (a negative timeofs asks for -timeofs)
	if (timeofs < 0)
		ps->kp_scale = -timeofs;
	else
		ps->kp_scale = 1.0f;

	if (ps->kp_scale != 0 && ps->kp_scale != 1.0f)
		sfx = S_ScaleSfx (sfx, ps->kp_scale);

	if (timeofs < 0)
		timeofs = 0;

	// a brush model's sound follows the entity (CL_GetEntitySoundOrigin) rather than the sent origin
	if (origin && !(entnum >= 1 && entnum < CL_MAX_EDICTS()
		&& cl_entities[entnum].serverframe == cl.frame.serverframe
		&& cl_entities[entnum].current.solid == 31))
	{
		VectorCopy (origin, ps->origin);
		ps->fixed_origin = true;
	}
	else
		ps->fixed_origin = false;

	ps->entnum = entnum;
	ps->entchannel = entchannel;
	ps->attenuation = attenuation;
	ps->volume = vol;
	ps->sfx = sfx;
	ps->start_ofs_sec = (start_ofs_sec > 0.0f) ? start_ofs_sec : 0.0f;

	// drift s_beginofs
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

	if (!timeofs)
		ps->begin = paintedtime;
	else
		ps->begin = start + timeofs * dma.speed;

	// sort into the pending sound list
	for (sort = s_pendingplays.next ; 
		sort != &s_pendingplays && sort->begin < ps->begin ;
		sort = sort->next)
			;

	ps->next = sort;
	ps->prev = sort->prev;

	ps->next->prev = ps;
	ps->prev->next = ps;
}

void S_StartSound(vec3_t origin, int entnum, int entchannel, sfx_t *sfx, float fvol, float attenuation, float timeofs)
{
	S_StartSoundInternal (origin, entnum, entchannel, sfx, fvol, attenuation, timeofs, 0.0f);
}

void S_StartSoundOffset(vec3_t origin, int entnum, int entchannel, sfx_t *sfx, float fvol, float attenuation, float timeofs, float start_ofs_sec)
{
	S_StartSoundInternal (origin, entnum, entchannel, sfx, fvol, attenuation, timeofs, start_ofs_sec);
}

qboolean S_JumpTimingEnabled (void)
{
	return (sound_started && s_jump_timing && s_jump_timing->value && KP_OptEnabled ("s_jump_timing")) ? true : false;
}


/*
==================
S_StartLocalSound
==================
*/
void S_StartLocalSound (char *sound)
{
	sfx_t	*sfx;

	if (!sound_started)
		return;
		
	sfx = S_RegisterSound (sound);
	if (!sfx)
	{
		Com_Printf ("S_StartLocalSound: can't cache %s\n", sound);
		return;
	}
	S_StartSound (NULL, cl.playernum+1, 0, sfx, 1, (cl.playernum >= 0) ? 1 : ATTN_NONE, 0);
}


/*
==================
S_ClearLockedBuffer

Silences the raw samples and the dma buffer, which must already be locked
==================
*/
static void S_ClearLockedBuffer (void)
{
	int		clear;

	s_rawend = 0;

	if (dma.samplebits == 8)
		clear = 0x80;
	else
		clear = 0;

	if (dma.buffer)
		memset(dma.buffer, clear, dma.samples * dma.samplebits/8);
}

/*
==================
S_ClearBuffer
==================
*/
void S_ClearBuffer (void)
{
	if (!sound_started)
		return;

	SNDDMA_BeginPainting ();
	S_ClearLockedBuffer ();
	SNDDMA_Submit ();
}

/*
==================
S_StopVoices

Stops every playing sound, but leaves the dma buffer as it is
==================
*/
static void S_StopVoices (void)
{
	int			i;
	playsound_t	*ps;

	// E-08: free any private pitch-scaled (kp_scale) sfx copies queued in s_pendingplays or active on channels
	if (s_pendingplays.next)
	{
		for (ps = s_pendingplays.next; ps && ps != &s_pendingplays; ps = ps->next)
		{
			S_FreeScaledSfx (ps->sfx);
			ps->sfx = NULL;
		}
	}

	// clear all the playsounds
	memset(s_playsounds, 0, sizeof(s_playsounds));
	s_freeplays.next = s_freeplays.prev = &s_freeplays;
	s_pendingplays.next = s_pendingplays.prev = &s_pendingplays;

	for (i=0 ; i<MAX_PLAYSOUNDS ; i++)
	{
		s_playsounds[i].prev = &s_freeplays;
		s_playsounds[i].next = s_freeplays.next;
		s_playsounds[i].prev->next = &s_playsounds[i];
		s_playsounds[i].next->prev = &s_playsounds[i];
	}

	// clear all the channels (freeing any private kp_scale copies)
	for (i = 0; i < MAX_CHANNELS; i++)
		S_ClearChannel (&channels[i]);
	S_SetStopAll ();		// the set voices and their pending starts
	S_FXResetAll ();		// clear listener/Doppler trackers
}

/*
==================
S_StopAllSounds
==================
*/
void S_StopAllSounds(void)
{
	if (!sound_started)
		return;

	S_AsyncFlush ();
	S_StopVoices ();
	S_ClearBuffer ();
	S_ReverbStop ();
}

/*
==================
S_AddLoopSounds

Entities with a ->sound field will generated looped sounds
that are automatically started, stopped, and merged together
as the entities are sent to the client
==================
*/
void S_AddLoopSounds (void)
{
	int			i, j;
	static int	*sounds = NULL;
	static int	sounds_cap = 0;
	int			left, right, left_total, right_total;
	channel_t	*ch;
	sfx_t		*sfx;
	sfxcache_t	*sc;
	int			num;
	entity_state_t	*ent;
	vec3_t		org, best_org;
	int			best_ent, best_vol, k;
	qboolean	fx_active = s_fx_eq_enabled || s_fx_dop_enabled;

	if (cl_paused->value)
		return;

	if (cls.state != ca_active)
		return;

	if (!cl.sound_prepped)
		return;

	if (cl.frame.num_entities <= 0)
		return;

	if (cl.frame.num_entities > sounds_cap)
	{
		int *grown = (int *)realloc (sounds, (size_t)cl.frame.num_entities * sizeof(int));
		if (!grown)
			Com_Error (ERR_FATAL, "S_AddLoopSounds: out of memory (%i)", cl.frame.num_entities);
		sounds = grown;
		sounds_cap = cl.frame.num_entities;
	}

	for (i=0 ; i<cl.frame.num_entities ; i++)
	{
		num = (cl.frame.parse_entities + i)&cl_parse_entities_mask;
		ent = &cl_parse_entities[num];
		sounds[i] = ent->sound;
	}

	for (i=0 ; i<cl.frame.num_entities ; i++)
	{
		if (!sounds[i])
			continue;

		sfx = cl.sound_precache[sounds[i]];
		if (!sfx)
			continue;		// bad sound effect
		if (!sfx->cache)
		{
			if (S_AsyncQueueLoad (sfx))
				continue;	// load on worker thread instead of stalling the main thread
			S_LoadSound (sfx);	// synchronous fallback when s_async is off or capturing
		}
		sc = sfx->cache;
		if (!sc || sc->length <= 0)
			continue;		// (a sound of no samples, which resampling can leave, cannot loop)
		if (sfx->kp_set)
			S_SetLoopNote (sfx);	// an entity loop sound plays its plain file

		num = (cl.frame.parse_entities + i)&cl_parse_entities_mask;
		ent = &cl_parse_entities[num];

		// find the total contribution of all sounds of this type
		CL_GetEntitySoundOrigin (ent->number, org);
		S_SpatializeOrigin (org, 255.0, SOUND_LOOPATTENUATE,
			&left_total, &right_total);
		best_ent = ent->number;
		best_vol = left_total + right_total;
		VectorCopy (org, best_org);
		for (j=i+1 ; j<cl.frame.num_entities ; j++)
		{
			if (sounds[j] != sounds[i])
				continue;
			sounds[j] = 0;	// don't check this again later

			num = (cl.frame.parse_entities + j)&cl_parse_entities_mask;
			ent = &cl_parse_entities[num];

			CL_GetEntitySoundOrigin (ent->number, org);
			S_SpatializeOrigin (org, 255.0, SOUND_LOOPATTENUATE,
				&left, &right);
			if (left + right > best_vol)
			{
				best_vol = left + right;
				best_ent = ent->number;
				VectorCopy (org, best_org);
			}
			left_total += left;
			right_total += right;
		}

		if (left_total == 0 && right_total == 0)
			continue;		// not audible

		if (left_total > 255)
			left_total = 255;
		if (right_total > 255)
			right_total = 255;

		if (fx_active)
		{
			/* Reuse existing autosound slot for this sfx so LPF & Doppler phase stay continuous */
			ch = NULL;
			for (k = 0; k < MAX_CHANNELS; k++)
			{
				if (channels[k].sfx == sfx && channels[k].autosound)
				{
					ch = &channels[k];
					break;
				}
			}
			if (ch)
			{
				ch->leftvol = left_total;
				ch->rightvol = right_total;
				ch->dist_mult = SOUND_LOOPATTENUATE;
				ch->fixed_origin = false;
				ch->fx_auto_seen = 1;
				if (ch->entnum != best_ent)
				{
					ch->entnum = best_ent;
					ch->fx_vel_valid = 0;
					ch->fx_next_trace_ms = 0;
				}
				S_FXUpdateChannel (ch, best_org, k);
				if (ch->fx_fpos_valid && S_FXUseDoppler (ch))
					ch->end = paintedtime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, SNDFX_PitchToStep (ch->fx_pitch));
				continue;
			}
		}

		// allocate a channel
		ch = S_PickChannel(0, 0);
		if (!ch)
			return;

		ch->leftvol = left_total;
		ch->rightvol = right_total;
		ch->autosound = true;	// remove next frame
		ch->sfx = sfx;
		ch->pos = paintedtime % sc->length;
		ch->end = paintedtime + sc->length - ch->pos;
		if (fx_active)
		{
			ch->entnum = best_ent;
			ch->dist_mult = SOUND_LOOPATTENUATE;
			ch->fixed_origin = false;
			ch->fx_auto_seen = 1;
			S_FXInitChannel (ch, best_org);
			if (S_FXUseDoppler (ch))
			{
				ch->fx_fpos = ((uint64_t)(unsigned int)ch->pos) << SNDFX_FRAC_BITS;
				ch->fx_fpos_valid = 1;
				ch->end = paintedtime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, SNDFX_PitchToStep (ch->fx_pitch));
			}
		}
	}
}

//=============================================================================

/*
============
S_RawSamples

Cinematic streaming and voice over network
============
*/
void S_RawSamples (int samples, int rate, int width, int channels, byte *data)
{
	int		i;
	int		src, dst;
	float	scale;

	if (!sound_started)
		return;

	if (s_rawend < paintedtime)
		s_rawend = paintedtime;
	scale = (float)rate / dma.speed;

//Com_Printf ("%i < %i < %i\n", soundtime, paintedtime, s_rawend);
	if (channels == 2 && width == 2)
	{
		if (scale == 1.0)
		{	// optimized case
			for (i=0 ; i<samples ; i++)
			{
				dst = s_rawend&(MAX_RAW_SAMPLES-1);
				s_rawend++;
				s_rawsamples[dst].left =
				    ((short *)data)[i*2] * 256;
				s_rawsamples[dst].right =
				    ((short *)data)[i*2+1] * 256;
			}
		}
		else
		{
			for (i=0 ; ; i++)
			{
				src = i*scale;
				if (src >= samples)
					break;
				dst = s_rawend&(MAX_RAW_SAMPLES-1);
				s_rawend++;
				s_rawsamples[dst].left =
				    ((short *)data)[src*2] * 256;
				s_rawsamples[dst].right =
				    ((short *)data)[src*2+1] * 256;
			}
		}
	}
	else if (channels == 1 && width == 2)
	{
		for (i=0 ; ; i++)
		{
			src = i*scale;
			if (src >= samples)
				break;
			dst = s_rawend&(MAX_RAW_SAMPLES-1);
			s_rawend++;
			s_rawsamples[dst].left =
			    ((short *)data)[src] * 256;
			s_rawsamples[dst].right =
			    ((short *)data)[src] * 256;
		}
	}
	else if (channels == 2 && width == 1)
	{
		for (i=0 ; ; i++)
		{
			src = i*scale;
			if (src >= samples)
				break;
			dst = s_rawend&(MAX_RAW_SAMPLES-1);
			s_rawend++;
			s_rawsamples[dst].left =
			    ((char *)data)[src*2] * 65536;
			s_rawsamples[dst].right =
			    ((char *)data)[src*2+1] * 65536;
		}
	}
	else if (channels == 1 && width == 1)
	{
		for (i=0 ; ; i++)
		{
			src = i*scale;
			if (src >= samples)
				break;
			dst = s_rawend&(MAX_RAW_SAMPLES-1);
			s_rawend++;
			s_rawsamples[dst].left =
			    (((byte *)data)[src]-128) * 65536;
			s_rawsamples[dst].right = (((byte *)data)[src]-128) * 65536;
		}
	}
}

//=============================================================================

/*
============
S_Update

Called once each time through the main loop
============
*/
void S_Update(vec3_t origin, vec3_t forward, vec3_t right, vec3_t up)
{
	int			i;
	int			total;
	channel_t	*ch;

	if (!sound_started)
		return;

	S_AsyncUpdate ();
	S_CaptureFrame ();

	// if the laoding plaque is up, clear everything
	// out to make sure we aren't looping a dirty
	// dma buffer while loading
	if (cls.disable_screen)
	{
		S_ClearBuffer ();
		return;
	}

	// rebuild scale tables if volume is modified
	if (s_volume->modified)
		S_InitScaletable ();

	VectorCopy(origin, listener_origin);
	VectorCopy(forward, listener_forward);
	VectorCopy(right, listener_right);
	VectorCopy(up, listener_up);

	{
		qboolean keep_auto;

		S_FXUpdateListener ();
		keep_auto = s_fx_eq_enabled || s_fx_dop_enabled;

		// update spatialization for dynamic sounds	
		ch = channels;
		for (i=0 ; i<MAX_CHANNELS; i++, ch++)
		{
			if (!ch->sfx)
				continue;
			if (ch->autosound)
			{	// autosounds are regenerated fresh each frame (or persisted when Spatial EQ/Doppler is active)
				if (keep_auto)
					ch->fx_auto_seen = 0;
				else
					S_ClearChannel (ch);
				continue;
			}
			S_Spatialize(ch);         // respatialize channel
			if (!ch->leftvol && !ch->rightvol)
			{
				S_ClearChannel (ch);
				continue;
			}
			S_FXUpdateChannel (ch, NULL, i);
			if (ch->fx_fpos_valid && ch->sfx && ch->sfx->cache && S_FXUseDoppler (ch))
				ch->end = paintedtime + SNDFX_RemainingOutputSamples (ch->fx_fpos, ch->sfx->cache->length, SNDFX_PitchToStep (ch->fx_pitch));
		}

		S_SetUpdate ();		// the set voices

		// add loopsounds
		S_AddLoopSounds ();

		if (keep_auto)
		{
			ch = channels;
			for (i=0 ; i<MAX_CHANNELS; i++, ch++)
			{
				if (ch->sfx && ch->autosound && !ch->fx_auto_seen)
					S_ClearChannel (ch);
			}
		}
	}

	//
	// debugging output
	//
	if (s_show->value)
	{
		total = 0;
		ch = channels;
		for (i=0 ; i<MAX_CHANNELS; i++, ch++)
			if (ch->sfx && (ch->leftvol || ch->rightvol) )
			{
				Com_Printf ("%3i %3i %s\n", ch->leftvol, ch->rightvol, ch->sfx->name);
				total++;
			}
		
		Com_Printf ("----(%i)---- painted: %i\n", total, paintedtime);
	}

// mix some sound
	S_Update_();
	S_EventClockSample ();		// soundtime and cl.time of this frame, for the view weapon's events
}

void GetSoundtime(void)
{
	int		samplepos;
	static	int		buffers;
	static	int		oldsamplepos;
	int		fullsamples;
	
	if (s_capturing)
	{	// s_capture: the clock follows the frame time, not the device
		soundtime = (int)s_capclock;
		return;
	}

	fullsamples = dma.samples / dma.channels;

// it is possible to miscount buffers if it has wrapped twice between
// calls to S_Update.  Oh well.
	samplepos = SNDDMA_GetDMAPos();

	if (samplepos < oldsamplepos)
	{
		buffers++;					// buffer wrapped
		
		if (paintedtime > 0x40000000)
		{	// time to chop things off to avoid 32 bit limits
			buffers = 0;
			paintedtime = fullsamples;
			S_StopVoices ();
			S_ClearBuffer ();
		}
	}
	oldsamplepos = samplepos;

	soundtime = buffers*fullsamples + samplepos/dma.channels;
}


void S_Update_(void)
{
	int				endtime;
	int				samps;
	float			mixahead;

	if (!sound_started)
		return;

	/* Ablation 6c: Read DMA play cursor BEFORE locking pDSBuf.
	 * S_LoadSound (disk I/O), S_FXInitChannel (CM_BoxTrace raycasts), S_MusicFill,
	 * channel mixing, and S_ReverbProcess all execute completely outside pDSBuf->Lock;
	 * SNDDMA_BeginPainting()/Submit() is called inside S_PaintChannels ONLY around
	 * S_TransferPaintBuffer(), and skipped completely when endtime <= paintedtime. */
	GetSoundtime();

	// check to make sure that we haven't overshot
	if (paintedtime < soundtime)
	{
		Com_DPrintf ("S_Update_ : overflow\n");
		paintedtime = soundtime;
	}

	// mix ahead of current position (clamped to sane bounds)
	mixahead = s_mixahead ? s_mixahead->value : 0.06f;
	if (mixahead < 0.02f)
		mixahead = 0.02f;
	else if (mixahead > 0.50f)
		mixahead = 0.50f;
	endtime = soundtime + (int)(mixahead * (float)dma.speed);

	// mix to an even submission block size
	endtime = (endtime + dma.submission_chunk-1)
		& ~(dma.submission_chunk-1);
	samps = dma.samples >> (dma.channels-1);
	if (endtime - soundtime > samps)
		endtime = soundtime + samps;

	/* Ablation 6c: Skip Lock/Unlock and mixing completely when 0 samples need painting */
	if (endtime <= paintedtime)
		return;

	S_MusicFill (endtime);		// Ogg music into the raw-sample stream (snd_music.c)

	S_PaintChannels (endtime);
}

/*
===============================================================================

console functions

===============================================================================
*/

void S_Play(void)
{
	int 	i;
	char name[256];
	sfx_t	*sfx;
	
	i = 1;
	while (i<Cmd_Argc())
	{
		if (!FS_NameInGame (Cmd_Argv(i)))
			return;
		if (!strrchr(Cmd_Argv(i), '.'))
		{
			strcpy(name, Cmd_Argv(i));
			strcat(name, ".wav");
		}
		else
			strcpy(name, Cmd_Argv(i));
		sfx = S_RegisterSound(name);
		S_StartSound(NULL, cl.playernum+1, 0, sfx, 1.0, 1.0, 0);
		i++;
	}
}

void S_SoundList(void)
{
	int		i;
	sfx_t	*sfx;
	sfxcache_t	*sc;
	int		size, total;

	total = 0;
	for (sfx=known_sfx, i=0 ; i<num_sfx ; i++, sfx++)
	{
		if (!sfx->name[0])
			continue;
		sc = sfx->cache;
		if (sc)
		{
			size = sc->length*sc->width*(sc->stereo+1);
			total += size;
			if (sc->loopstart >= 0)
				Com_Printf ("L");
			else
				Com_Printf (" ");
			Com_Printf("(%2db) %6i : %s\n",sc->width*8,  size, sfx->name);
		}
		else
		{
			if (sfx->name[0] == '*')
				Com_Printf("  placeholder : %s\n", sfx->name);
			else
				Com_Printf("  not loaded  : %s\n", sfx->name);
		}
	}
	Com_Printf ("Total resident: %i\n", total);
}

/*
================
S_LogFields

the sound device as logfmt fields for the engine's startup event
================
*/
int S_LogFields (char *buf, int size)
{
	if (!sound_started)
		Com_sprintf (buf, size, "sound=off");
	else
		Com_sprintf (buf, size, "sound_rate=%d sound_bits=%d sound_channels=%d", dma.speed, dma.samplebits, dma.channels);
	return (int)strlen (buf);
}
