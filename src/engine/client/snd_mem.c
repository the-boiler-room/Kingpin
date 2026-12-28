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
// snd_mem.c: sound caching

#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <stdarg.h>
#include "client.h"
#include "snd_loc.h"
#include "snd_codec.h"

int			cache_full_cycle;

byte *S_Alloc (int size);

/*
================
ResampleSfx
================
*/
void ResampleSfx (sfx_t *sfx, int inrate, int inwidth, byte *data)
{
	int		outcount;
	int		srcsample;
	float	stepscale;
	int		i;
	int		sample, samplefrac, fracstep;
	sfxcache_t	*sc;
	
	sc = sfx->cache;
	if (!sc)
		return;

	stepscale = (float)inrate / dma.speed;	// this is usually 0.5, 1, or 2

	outcount = sc->length / stepscale;
	sc->length = outcount;
	if (sc->loopstart != -1)
		sc->loopstart = sc->loopstart / stepscale;
	if (sc->loopstart >= sc->length)
		sc->loopstart = -1;		// a loop with no samples left (a mark of length 0, or rounding): the sound plays once

	sc->speed = dma.speed;
	if (s_loadas8bit->value)
		sc->width = 1;
	else
		sc->width = inwidth;
	sc->stereo = 0;

// resample / decimate to the current source rate

	if (stepscale == 1 && inwidth == 1 && sc->width == 1)
	{
// fast special case
		for (i=0 ; i<outcount ; i++)
			((signed char *)sc->data)[i]
			= (int)( (unsigned char)(data[i]) - 128);
	}
	else
	{
// general case
		samplefrac = 0;
		fracstep = stepscale*256;
		for (i=0 ; i<outcount ; i++)
		{
			srcsample = samplefrac >> 8;
			samplefrac += fracstep;
			if (inwidth == 2)
				sample = LittleShort ( ((short *)data)[srcsample] );
			else
				sample = (int)( (unsigned char)(data[srcsample]) - 128) * 256;
			if (sc->width == 2)
				((short *)sc->data)[i] = sample;
			else
				((signed char *)sc->data)[i] = sample >> 8;
		}
	}
}



/*
===============================================================================

WAV loading

===============================================================================
*/


// the chunk walk's place in the file (one per GetWavinfo: the sound loader thread walks files beside the main thread)
typedef struct
{
	byte	*data_p;
	byte 	*iff_end;
	byte 	*last_chunk;
	byte 	*iff_data;
	int 	iff_chunk_len;
} wavwalk_t;

//=============================================================================

/*
===============================================================================

modern sound files

A requested sound/X.wav is played from sound/X.ogg when that exists in the same or a higher-priority game directory (the image rule,
17.3), else from X.wav. Every WAV is checked whole first (SND_WavInfo); a file the 1999 loader plays as it is (mono, 8 or 16 bit PCM)
then takes the 1999 path unchanged (GetWavinfo + ResampleSfx), so every stock sound is mixed bit for bit as before. Anything else
(stereo, 24 / 32 bit, float, WAVE_FORMAT_EXTENSIBLE, Ogg Vorbis) is decoded to floats, resampled to the mixer rate with the band-limited
resampler and kept as 16-bit (stereo stays stereo: the mixer plays it as stereo for the listener's own and unattenuated sounds and mixes
it down to mono for positional ones). A file that fails its check is refused with one console line; a refused replacement falls back to
the original.
===============================================================================
*/

static qboolean S_EndsWith (const char *s, const char *e)
{
	int		a = strlen (s), b = strlen (e);

	return a >= b && !Q_strcasecmp ((char *)s + a - b, (char *)e);
}

static cvar_t	*cv_ext_audio;

void S_MemInit (void)
{
	if (!cv_ext_audio)
		cv_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
}

static qboolean S_ExtAudioEnabled (void)
{
	if (!cv_ext_audio)
	{
		if (S_AsyncIsLoader ())
			return true;
		cv_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
	}
	return cv_ext_audio && cv_ext_audio->value != 0;
}

/*
The loads below run on the main thread (ld NULL: the console, the zone and FS_LoadFile as ever) or on the sound loader
thread (ld: nothing of the engine's but malloc and FS_LoadFileThread; its console lines are kept in ld for the main thread).
*/

static void S_LdPrint (snd_load_t *ld, qboolean debug, const char *fmt, ...)
{
	va_list	ap;
	char	text[512];
	int		n;

	va_start (ap, fmt);
	vsnprintf (text, sizeof(text), fmt, ap);
	va_end (ap);
	if (!ld)
	{
		if (debug)
			Com_DPrintf ("%s", text);
		else
			Com_Printf ("%s", text);
		return;
	}
	n = (int)strlen (text);
	if (ld->loglen + 2 + n > (int)sizeof(ld->log))
		return;			// a full log keeps what it has
	ld->log[ld->loglen++] = debug ? 'D' : 'P';
	memcpy (ld->log + ld->loglen, text, n + 1);
	ld->loglen += n + 1;
}

static int S_LdLoadFile (snd_load_t *ld, char *name, void **data)
{
	return ld ? FS_LoadFileThread (name, data) : FS_LoadFile (name, data);
}

static void S_LdFreeFile (snd_load_t *ld, void *data)
{
	if (ld)
		free (data);
	else
		FS_FreeFile (data);
}

// the cache of a sound (zeroed); NULL when the loader thread is out of memory
static sfxcache_t *S_LdAlloc (snd_load_t *ld, int size)
{
	if (!ld)
		return Z_Malloc (size);
	ld->cachesize = size;
	return calloc (1, size);
}
// the decoded samples -> the cache (resampled to dma.speed, 16 bit, mono or stereo)
static sfxcache_t *S_CacheFloats (snd_load_t *ld, sfx_t *s, const char *file, float *pcm, int frames, int channels, int rate, int loopstart)
{
	float		*rs = NULL;
	int			n, i, v;
	sfxcache_t	*sc;
	short		*out;

	if (rate != dma.speed)
	{
		n = SND_Resample (pcm, frames, channels, rate, dma.speed, &rs);
		if (!rs)
		{
			S_LdPrint (ld, false, "%s: rejected: too long to resample to %i Hz\n", file, dma.speed);
			return NULL;
		}
		if (loopstart >= 0)
		{
			loopstart = (int)((double)loopstart * dma.speed / rate);
			if (loopstart >= n)
				loopstart = n - 1;
		}
		pcm = rs;
		frames = n;
	}
	sc = s->cache = S_LdAlloc (ld, frames * channels * 2 + sizeof(sfxcache_t));
	if (!sc)
	{
		S_LdPrint (ld, false, "%s: rejected: out of memory\n", file);
		free (rs);
		return NULL;
	}
	sc->length = frames;
	sc->loopstart = loopstart;
	sc->speed = dma.speed;
	sc->width = 2;
	sc->stereo = channels - 1;
	out = (short *)sc->data;
	for (i = 0; i < frames * channels; i++)
	{
		v = (int)floor (pcm[i] * 32768.0f + 0.5f);
		out[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	}
	if (rs)
		free (rs);
	if (channels == 2)
		S_LdPrint (ld, true, "%s: stereo; positional playback mixes it down to mono\n", file);
	return sc;
}

// the loop point an Ogg replacement takes from its original WAV (converted by time), -1 when the original has none
static int S_OriginalLoop (snd_load_t *ld, char *wavname, int rate)
{
	byte			*data;
	int				len, loop = -1;
	snd_wavinfo_t	w;

	len = S_LdLoadFile (ld, wavname, (void **)&data);
	if (!data)
		return -1;
	if (!SND_WavInfo (data, len, &w) && w.loopstart >= 0)
		loop = (int)((double)w.loopstart * rate / w.rate);
	S_LdFreeFile (ld, data);
	return loop;
}

/*
The X.ogg (or X.mp3 when s_ext_audio is enabled) beside a requested X.wav.
Higher-priority game directory wins; at equal rank .ogg wins over .mp3.
NULL: none, or refused (one console line; the caller loads the original).
*/
static sfxcache_t *S_LoadReplacement (snd_load_t *ld, sfx_t *s, char *wavname)
{
	char		alt_ogg[MAX_QPATH], alt_mp3[MAX_QPATH];
	const char	*cands[2];
	int			ranks[2], is_mp3[2], ncands = 0, c;
	int			orank, ogg_rank, mp3_rank, len;
	byte		*data;
	float		*pcm;
	int			frames, channels, rate, loop;
	const char	*why;
	sfxcache_t	*sc;

	len = strlen (wavname);
	if (len + 1 > (int)sizeof(alt_ogg) || !S_EndsWith (wavname, ".wav"))
		return NULL;
	memcpy (alt_ogg, wavname, len - 4);
	strcpy (alt_ogg + len - 4, ".ogg");
	ogg_rank = FS_FileGamedir (alt_ogg);

	mp3_rank = -1;
	if (S_ExtAudioEnabled ())
	{
		memcpy (alt_mp3, wavname, len - 4);
		strcpy (alt_mp3 + len - 4, ".mp3");
		mp3_rank = FS_FileGamedir (alt_mp3);
	}
	if (ogg_rank < 0 && mp3_rank < 0)
		return NULL;

	if (ogg_rank >= 0 && (mp3_rank < 0 || ogg_rank >= mp3_rank))
	{
		cands[ncands] = alt_ogg; ranks[ncands] = ogg_rank; is_mp3[ncands] = 0; ncands++;
		if (mp3_rank >= 0)
		{
			cands[ncands] = alt_mp3; ranks[ncands] = mp3_rank; is_mp3[ncands] = 1; ncands++;
		}
	}
	else
	{
		cands[ncands] = alt_mp3; ranks[ncands] = mp3_rank; is_mp3[ncands] = 1; ncands++;
		if (ogg_rank >= 0)
		{
			cands[ncands] = alt_ogg; ranks[ncands] = ogg_rank; is_mp3[ncands] = 0; ncands++;
		}
	}

	orank = FS_FileGamedir (wavname);
	for (c = 0; c < ncands; c++)
	{
		if (orank >= 0 && ranks[c] < orank)
		{
			S_LdPrint (ld, true, "S_LoadSound: %s ignored, %s comes from a higher-priority game directory\n", cands[c], wavname);
			continue;
		}
		len = S_LdLoadFile (ld, (char *)cands[c], (void **)&data);
		if (!data)
			continue;
		why = is_mp3[c]
			? SND_Mp3Decode (data, len, &pcm, &frames, &channels, &rate)
			: SND_OggDecode (data, len, &pcm, &frames, &channels, &rate);
		S_LdFreeFile (ld, data);
		if (why)
		{
			S_LdPrint (ld, false, "%s: rejected: %s; %s is used\n", cands[c], why, orank >= 0 ? wavname : "no sound");
			continue;
		}
		loop = S_OriginalLoop (ld, wavname, rate);
		sc = S_CacheFloats (ld, s, cands[c], pcm, frames, channels, rate, loop < frames ? loop : -1);
		free (pcm);
		if (sc)
		{
			S_LdPrint (ld, true, "S_LoadSound: %s replaces %s\n", cands[c], wavname);
			return sc;
		}
	}
	return NULL;
}

//=============================================================================

/*
==============
S_LoadSound
==============
*/
static sfxcache_t *S_LoadSound_ (sfx_t *s, snd_load_t *ld);
sfxcache_t *S_LoadSound (sfx_t *s)
{
	sfxcache_t	*r;
	double		t0;

	if (!cl_lag_on || s->cache || s->name[0] == '*')
		r = S_LoadSound_ (s, NULL);
	else
	{
		t0 = CL_LagMs ();
		r = S_LoadSound_ (s, NULL);
		CL_LagEvent ("sound", s->name, CL_LagMs () - t0);
	}
	if (r && !s->kp_setdone)
		S_SetAttach (s);		// sound/X.wav.props, once per registration
	return r;
}

static sfxcache_t *S_LoadSound_ (sfx_t *s, snd_load_t *ld)
{
    char	namebuffer[MAX_QPATH];
	byte	*data;
	wavinfo_t	info;
	int		len;
	float	stepscale;
	sfxcache_t	*sc;
	int		size;
	char	*name;
	snd_wavinfo_t	w;
	const char		*why;
	float			*pcm;

	if (s->name[0] == '*')
		return NULL;

// see if still in memory
	sc = s->cache;
	if (sc)
		return sc;

	// refused once (the console said why), not tried again until the sound is registered anew
	if (s->kp_refused)
		return NULL;

//Com_Printf ("S_LoadSound: %x\n", (int)stackbuf);
// load it in
	name = s->name;

	if (name[0] == '#')
		strcpy(namebuffer, &name[1]);
	else if (snprintf (namebuffer, sizeof(namebuffer), "sound/%s", name) >= (int)sizeof(namebuffer))
		return NULL;

//	Com_Printf ("loading %s\n",namebuffer);

	// X.ogg / X.mp3 beside X.wav
	sc = S_LoadReplacement (ld, s, namebuffer);
	if (sc)
		return sc;

	size = S_LdLoadFile (ld, namebuffer, (void **)&data);

	// stock target_speaker appends ".wav" whenever noise doesn't contain ".wav" (e.g. "foo.mp3" -> "foo.mp3.wav")
	if (!data && S_ExtAudioEnabled () && (S_EndsWith (namebuffer, ".mp3.wav") || S_EndsWith (namebuffer, ".ogg.wav")))
	{
		namebuffer[strlen (namebuffer) - 4] = 0;
		size = S_LdLoadFile (ld, namebuffer, (void **)&data);
	}

	// extensionless sound configstrings (e.g. "killa/oldelev"): fall back to ".wav" (and its .ogg/.mp3 replacement)
	if (!data)
	{
		const char *slash = strrchr (namebuffer, '/');
		const char *base = slash ? (slash + 1) : namebuffer;
		if (base[0] && !strchr (base, '.') && strlen (namebuffer) + 4 < sizeof(namebuffer))
		{
			strcat (namebuffer, ".wav");
			sc = S_LoadReplacement (ld, s, namebuffer);
			if (sc)
				return sc;
			size = S_LdLoadFile (ld, namebuffer, (void **)&data);
		}
	}

	if (!data)
		return NULL;

	// a requested .ogg or .mp3, and the whole-file check of a WAV
	if (S_EndsWith (namebuffer, ".ogg"))
	{
		sc = NULL;
		why = SND_OggDecode (data, size, &pcm, &w.frames, &w.channels, &w.rate);
		if (!why)
		{
			sc = S_CacheFloats (ld, s, namebuffer, pcm, w.frames, w.channels, w.rate, -1);
			free (pcm);
		}
		else
			S_LdPrint (ld, false, "%s: rejected: %s\n", namebuffer, why);
		S_LdFreeFile (ld, data);
		if (!sc)
			s->kp_refused = true;
		return sc;
	}
	if (S_EndsWith (namebuffer, ".mp3"))
	{
		if (!S_ExtAudioEnabled ())
		{
			S_LdFreeFile (ld, data);
			return NULL;
		}
		sc = NULL;
		why = SND_Mp3Decode (data, size, &pcm, &w.frames, &w.channels, &w.rate);
		if (!why)
		{
			sc = S_CacheFloats (ld, s, namebuffer, pcm, w.frames, w.channels, w.rate, -1);
			free (pcm);
		}
		else
			S_LdPrint (ld, false, "%s: rejected: %s\n", namebuffer, why);
		S_LdFreeFile (ld, data);
		if (!sc)
			s->kp_refused = true;
		return sc;
	}
	why = SND_WavInfo (data, size, &w);
	if (why)
	{
		S_LdPrint (ld, false, "%s: rejected: %s\n", namebuffer, why);
		S_LdFreeFile (ld, data);
		s->kp_refused = true;
		return NULL;
	}
	if (!w.retail)
	{
		sc = NULL;
		pcm = SND_WavFloats (data, &w);
		if (pcm)
		{
			sc = S_CacheFloats (ld, s, namebuffer, pcm, w.frames, w.channels, w.rate, w.loopstart);
			free (pcm);
		}
		S_LdFreeFile (ld, data);
		if (!sc)
			s->kp_refused = true;
		return sc;
	}

	// the 1999 path, unchanged, for the files it plays (mono 8 / 16 bit PCM)
	info = GetWavinfo (ld, s->name, data, size);
	if (info.channels != 1)
	{
		S_LdPrint (ld, false, "%s is a stereo sample\n",s->name);
		S_LdFreeFile (ld, data);
		return NULL;
	}

	stepscale = (float)info.rate / dma.speed;
	len = info.samples / stepscale;

	len = len * info.width * info.channels;

	sc = s->cache = S_LdAlloc (ld, len + sizeof(sfxcache_t));
	if (!sc)
	{
		S_LdFreeFile (ld, data);
		return NULL;
	}

	sc->length = info.samples;
	sc->loopstart = info.loopstart;
	sc->speed = info.rate;
	sc->width = info.width;
	sc->stereo = info.channels;

	ResampleSfx (s, sc->speed, sc->width, data + info.dataofs);

	S_LdFreeFile (ld, data);

	return sc;
}

/*
The loader thread's S_LoadSound of the sound called name: the cache in malloc'ed memory (ld->cachesize bytes) or NULL, and
whether the file was refused. The sound itself belongs to the main thread, so the load works on a copy of its name.
*/
sfxcache_t *S_LoadSoundThread (snd_load_t *ld, const char *name, qboolean *refused)
{
	sfx_t	copy;

	memset (&copy, 0, sizeof(copy));
	strcpy (copy.name, name);
	ld->has_set_props = false;
	S_LoadSound_ (&copy, ld);
	*refused = copy.kp_refused;
	if (copy.cache && name && name[0] && name[0] != '*' && name[0] != '#')
	{
		char props_path[MAX_QPATH + 16];
		Com_sprintf (props_path, sizeof(props_path), "sound/%s.props", name);
		ld->has_set_props = (FS_FileGamedir (props_path) >= 0) ? true : false;
	}
	return copy.cache;
}

/*
The main thread's end of S_LoadSoundThread: the console lines the load made, and the cache moved into the zone (the sound
is loaded for good, with its set; a main thread load may have been first, then the thread's is dropped).
*/
void S_LoadSoundDone (sfx_t *s, sfxcache_t *loaded, qboolean refused, snd_load_t *ld)
{
	int		i;

	for (i = 0; i < ld->loglen; i += 2 + (int)strlen (ld->log + i + 1))
	{
		if (ld->log[i] == 'D')
			Com_DPrintf ("%s", ld->log + i + 1);
		else
			Com_Printf ("%s", ld->log + i + 1);
	}
	if (loaded && !s->cache)
	{
		s->cache = Z_Malloc (ld->cachesize);
		memcpy (s->cache, loaded, ld->cachesize);
	}
	free (loaded);
	if (refused && !s->cache)
		s->kp_refused = true;
	if (s->cache && !s->kp_setdone)
	{
		if (ld->has_set_props)
			S_SetAttach (s);		// sound/X.wav.props, once per registration
		else
			s->kp_setdone = true;	// probed absent on loader thread: zero main-thread FS I/O
	}
}

/*
the pitch-scaled copy of a stereo sound (the 1999 copy below is mono only). Band-limited,
as the stereo sound itself was made. NULL when the copy could not be made.
*/
static sfx_t *S_ScaleSfxStereo (sfx_t *sfx, float scale)
{
	sfx_t		*copy;
	sfxcache_t	*sc = sfx->cache, *nsc;
	float		*pcm, *rs = NULL;
	short		*in = (short *)sc->data, *out;
	int			i, n, v;

	pcm = malloc (sizeof(float) * sc->length * 2);
	if (!pcm)
		return NULL;
	for (i = 0; i < sc->length * 2; i++)
		pcm[i] = in[i] / 32768.0f;
	n = SND_Resample (pcm, sc->length, 2, (int)(sc->speed * scale + 0.5f), dma.speed, &rs);
	free (pcm);
	if (n < 1)
	{
		free (rs);
		return NULL;
	}
	copy = Z_Malloc (sizeof(sfx_t));
	nsc = Z_Malloc (n * 4 + sizeof(sfxcache_t));
	copy->cache = nsc;
	nsc->length = n;
	nsc->loopstart = sc->loopstart < 0 ? -1 : (int)(sc->loopstart / scale);
	if (nsc->loopstart >= n)
		nsc->loopstart = n - 1;
	nsc->speed = dma.speed;
	nsc->width = 2;
	nsc->stereo = 1;
	out = (short *)nsc->data;
	for (i = 0; i < n * 2; i++)
	{
		v = rs ? (int)floor (rs[i] * 32768.0f + 0.5f) : 0;
		out[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	}
	free (rs);
	strcpy (copy->name, sfx->name);
	copy->registration_sequence = sfx->registration_sequence;
	copy->kp_scale = scale;
	return copy;
}

/*
==============
S_ScaleSfx

Kingpin: a private, pitch-scaled copy of a loaded sound. A sound whose copy would be
longer than S_SCALE_MAX_FRAMES (the server sets the scale, down to 1/64), or that
cannot be copied, is returned as it is: it plays at its own pitch.
==============
*/
#define S_SCALE_MAX_FRAMES	(2 * 1024 * 1024)

sfx_t *S_ScaleSfx (sfx_t *sfx, float scale)
{
	sfx_t		*copy;
	sfxcache_t	*nsc;
	int			len, rate;
	float		stepscale;
	double		frames;

	frames = (double)sfx->cache->length * dma.speed / ((double)sfx->cache->speed * scale);
	if (sfx->cache->length > S_SCALE_MAX_FRAMES || !(frames <= S_SCALE_MAX_FRAMES))
	{
		Com_DPrintf ("S_ScaleSfx: %s is too long to be pitch scaled\n", sfx->name);
		return sfx;
	}

	if (sfx->cache->stereo)
	{
		copy = S_ScaleSfxStereo (sfx, scale);
		return copy ? copy : sfx;
	}

	// the copy's length as ResampleSfx works it out from the whole-number rate
	rate = sfx->cache->speed * scale;
	stepscale = (float)rate / dma.speed;
	len = sfx->cache->length / stepscale;
	len = len * sfx->cache->width;

	copy = Z_Malloc (sizeof(sfx_t));
	nsc = Z_Malloc (len + sizeof(sfxcache_t) + 1);
	copy->cache = nsc;
	nsc->length = sfx->cache->length;
	nsc->loopstart = sfx->cache->loopstart;
	if (sfx->cache->width == 1)
	{	// an 8-bit cache holds signed samples, ResampleSfx reads the unsigned ones of a wav file
		byte	*in = Z_Malloc (sfx->cache->length + 1);
		int		i;

		for (i = 0 ; i < sfx->cache->length ; i++)
			in[i] = sfx->cache->data[i] ^ 0x80;
		ResampleSfx (copy, rate, 1, in);
		Z_Free (in);
	}
	else
		ResampleSfx (copy, rate, sfx->cache->width, sfx->cache->data);
	nsc->stereo = sfx->cache->stereo;
	strcpy (copy->name, sfx->name);
	copy->registration_sequence = sfx->registration_sequence;
	copy->kp_scale = scale;
	return copy;
}


static short GetLittleShort (wavwalk_t *wp)
{
	short val = 0;
	val = *wp->data_p;
	val = val + (*(wp->data_p+1)<<8);
	wp->data_p += 2;
	return val;
}

static int GetLittleLong (wavwalk_t *wp)
{
	unsigned val = 0;
	val = *wp->data_p;
	val = val + (*(wp->data_p+1)<<8);
	val = val + (*(wp->data_p+2)<<16);
	val = val + ((unsigned)*(wp->data_p+3)<<24);
	wp->data_p += 4;
	return (int)val;
}

static void FindNextChunk (wavwalk_t *wp, char *name)
{
	while (1)
	{
		wp->data_p=wp->last_chunk;

		if (wp->data_p >= wp->iff_end)
		{	// didn't find the chunk
			wp->data_p = NULL;
			return;
		}
		
		wp->data_p += 4;
		wp->iff_chunk_len = GetLittleLong (wp);
		if (wp->iff_chunk_len < 0)
		{
			wp->data_p = NULL;
			return;
		}
//		if (wp->iff_chunk_len > 1024*1024)
//			Sys_Error ("FindNextChunk: %i length is past the 1 meg sanity limit", wp->iff_chunk_len);
		wp->data_p -= 8;
		wp->last_chunk = wp->data_p + 8 + ( (wp->iff_chunk_len + 1) & ~1 );
		if (!strncmp((char *)wp->data_p, name, 4))
			return;
	}
}

static void FindChunk (wavwalk_t *wp, char *name)
{
	wp->last_chunk = wp->iff_data;
	FindNextChunk (wp, name);
}


/*
============
GetWavinfo
============
*/
wavinfo_t GetWavinfo (snd_load_t *ld, char *name, byte *wav, int wavlength)
{
	wavwalk_t	walk, *wp = &walk;
	wavinfo_t	info;
	int     i;
	int     format;
	int		samples;

	memset (&info, 0, sizeof(info));

	if (!wav)
		return info;
		
	wp->iff_data = wav;
	wp->iff_end = wav + wavlength;

// find "RIFF" chunk
	FindChunk (wp, "RIFF");
	if (!(wp->data_p && !strncmp((char *)wp->data_p+8, "WAVE", 4)))
	{
		S_LdPrint (ld, false, "Missing RIFF/WAVE chunks\n");
		return info;
	}

// get "fmt " chunk
	wp->iff_data = wp->data_p + 12;
// DumpChunks ();

	FindChunk (wp, "fmt ");
	if (!wp->data_p)
	{
		S_LdPrint (ld, false, "Missing fmt chunk\n");
		return info;
	}
	wp->data_p += 8;
	format = GetLittleShort (wp);
	if (format != 1)
	{
		S_LdPrint (ld, false, "Microsoft PCM format only\n");
		return info;
	}

	info.channels = GetLittleShort (wp);
	info.rate = GetLittleLong (wp);
	wp->data_p += 4+2;
	info.width = GetLittleShort (wp) / 8;

// get cue chunk
	FindChunk (wp, "cue ");
	if (wp->data_p)
	{
		wp->data_p += 32;
		info.loopstart = GetLittleLong (wp);
//		Com_Printf("loopstart=%d\n", sfx->loopstart);

	// if the next chunk is a LIST chunk, look for a cue length marker
		FindNextChunk (wp, "LIST");
		if (wp->data_p)
		{
			if (!strncmp ((char *)wp->data_p + 28, "mark", 4))
			{	// this is not a proper parse, but it works with cooledit...
				wp->data_p += 24;
				i = GetLittleLong (wp);	// samples in loop
				info.samples = info.loopstart + i;
//				Com_Printf("looped length: %i\n", i);
			}
		}
	}
	else
		info.loopstart = -1;

// find data chunk
	FindChunk (wp, "data");
	if (!wp->data_p)
	{
		S_LdPrint (ld, false, "Missing data chunk\n");
		return info;
	}

	wp->data_p += 4;
	samples = GetLittleLong (wp) / info.width;

	if (info.samples)
	{
		if (samples < info.samples)
		{
			if (!ld)
				Com_Error (ERR_DROP, "Sound %s has a bad loop length", name);
			S_LdPrint (ld, false, "Sound %s has a bad loop length\n", name);
			memset (&info, 0, sizeof(info));
			return info;
		}
	}
	else
		info.samples = samples;

	info.dataofs = wp->data_p - wav;
	
	return info;
}

