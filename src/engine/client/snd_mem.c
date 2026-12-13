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
				sample = (int)( (unsigned char)(data[srcsample]) - 128) << 8;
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


byte	*data_p;
byte 	*iff_end;
byte 	*last_chunk;
byte 	*iff_data;
int 	iff_chunk_len;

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

static qboolean S_ExtAudioEnabled (void)
{
	static cvar_t	*cv_ext_audio;

	if (!cv_ext_audio)
		cv_ext_audio = Cvar_Get ("s_ext_audio", "1", CVAR_ARCHIVE);
	return cv_ext_audio && cv_ext_audio->value != 0;
}

// the decoded samples -> the cache (resampled to dma.speed, 16 bit, mono or stereo)
static sfxcache_t *S_CacheFloats (sfx_t *s, const char *file, float *pcm, int frames, int channels, int rate, int loopstart)
{
	float		*rs = NULL;
	int			n, i, v;
	sfxcache_t	*sc;
	short		*out;

	if (rate != dma.speed)
	{
		n = SND_Resample (pcm, frames, channels, rate, dma.speed, &rs);
		if (!rs)
			return NULL;
		if (loopstart >= 0)
		{
			loopstart = (int)((double)loopstart * dma.speed / rate);
			if (loopstart >= n)
				loopstart = n - 1;
		}
		pcm = rs;
		frames = n;
	}
	sc = s->cache = Z_Malloc (frames * channels * 2 + sizeof(sfxcache_t));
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
		Com_DPrintf ("%s: stereo; positional playback mixes it down to mono\n", file);
	return sc;
}

// the loop point an Ogg replacement takes from its original WAV (converted by time), -1 when the original has none
static int S_OriginalLoop (char *wavname, int rate)
{
	byte			*data;
	int				len, loop = -1;
	snd_wavinfo_t	w;

	len = FS_LoadFile (wavname, (void **)&data);
	if (!data)
		return -1;
	if (!SND_WavInfo (data, len, &w) && w.loopstart >= 0)
		loop = (int)((double)w.loopstart * rate / w.rate);
	FS_FreeFile (data);
	return loop;
}

/*
The X.ogg (or X.mp3 when s_ext_audio is enabled) beside a requested X.wav.
Higher-priority game directory wins; at equal rank .ogg wins over .mp3.
NULL: none, or refused (one console line; the caller loads the original).
*/
static sfxcache_t *S_LoadReplacement (sfx_t *s, char *wavname)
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
			Com_DPrintf ("S_LoadSound: %s ignored, %s comes from a higher-priority game directory\n", cands[c], wavname);
			continue;
		}
		len = FS_LoadFile ((char *)cands[c], (void **)&data);
		if (!data)
			continue;
		why = is_mp3[c]
			? SND_Mp3Decode (data, len, &pcm, &frames, &channels, &rate)
			: SND_OggDecode (data, len, &pcm, &frames, &channels, &rate);
		FS_FreeFile (data);
		if (why)
		{
			Com_Printf ("%s: rejected: %s; %s is used\n", cands[c], why, orank >= 0 ? wavname : "no sound");
			continue;
		}
		loop = S_OriginalLoop (wavname, rate);
		sc = S_CacheFloats (s, cands[c], pcm, frames, channels, rate, loop < frames ? loop : -1);
		free (pcm);
		if (sc)
		{
			Com_DPrintf ("S_LoadSound: %s replaces %s\n", cands[c], wavname);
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
static sfxcache_t *S_LoadSound_ (sfx_t *s);
sfxcache_t *S_LoadSound (sfx_t *s)
{
	extern int cl_lag_on;
	extern double CL_LagMs (void);
	extern void CL_LagEvent (const char *kind, const char *name, double ms);
	sfxcache_t	*r;
	double		t0;

	if (!cl_lag_on || s->cache || s->name[0] == '*')
		r = S_LoadSound_ (s);
	else
	{
		t0 = CL_LagMs ();
		r = S_LoadSound_ (s);
		CL_LagEvent ("sound", s->name, CL_LagMs () - t0);
	}
	if (r && !s->kp_setdone)
		S_SetAttach (s);		// sound/X.wav.props, once per registration
	return r;
}

static sfxcache_t *S_LoadSound_ (sfx_t *s)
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
	else
		Com_sprintf (namebuffer, sizeof(namebuffer), "sound/%s", name);

//	Com_Printf ("loading %s\n",namebuffer);

	// X.ogg / X.mp3 beside X.wav
	sc = S_LoadReplacement (s, namebuffer);
	if (sc)
		return sc;

	size = FS_LoadFile (namebuffer, (void **)&data);

	// stock target_speaker appends ".wav" whenever noise doesn't contain ".wav" (e.g. "foo.mp3" -> "foo.mp3.wav")
	if (!data && S_ExtAudioEnabled () && (S_EndsWith (namebuffer, ".mp3.wav") || S_EndsWith (namebuffer, ".ogg.wav")))
	{
		namebuffer[strlen (namebuffer) - 4] = 0;
		size = FS_LoadFile (namebuffer, (void **)&data);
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
			sc = S_CacheFloats (s, namebuffer, pcm, w.frames, w.channels, w.rate, -1);
			free (pcm);
		}
		else
			Com_Printf ("%s: rejected: %s\n", namebuffer, why);
		FS_FreeFile (data);
		s->kp_refused = !sc;
		return sc;
	}
	if (S_EndsWith (namebuffer, ".mp3"))
	{
		if (!S_ExtAudioEnabled ())
		{
			FS_FreeFile (data);
			return NULL;
		}
		sc = NULL;
		why = SND_Mp3Decode (data, size, &pcm, &w.frames, &w.channels, &w.rate);
		if (!why)
		{
			sc = S_CacheFloats (s, namebuffer, pcm, w.frames, w.channels, w.rate, -1);
			free (pcm);
		}
		else
			Com_Printf ("%s: rejected: %s\n", namebuffer, why);
		FS_FreeFile (data);
		s->kp_refused = !sc;
		return sc;
	}
	why = SND_WavInfo (data, size, &w);
	if (why)
	{
		Com_Printf ("%s: rejected: %s\n", namebuffer, why);
		FS_FreeFile (data);
		s->kp_refused = true;
		return NULL;
	}
	if (!w.retail)
	{
		sc = NULL;
		pcm = SND_WavFloats (data, &w);
		if (pcm)
		{
			sc = S_CacheFloats (s, namebuffer, pcm, w.frames, w.channels, w.rate, w.loopstart);
			free (pcm);
		}
		FS_FreeFile (data);
		return sc;
	}

	// the 1999 path, unchanged, for the files it plays (mono 8 / 16 bit PCM)
	info = GetWavinfo (s->name, data, size);
	if (info.channels != 1)
	{
		Com_Printf ("%s is a stereo sample\n",s->name);
		FS_FreeFile (data);
		return NULL;
	}

	stepscale = (float)info.rate / dma.speed;
	len = info.samples / stepscale;

	len = len * info.width * info.channels;

	sc = s->cache = Z_Malloc (len + sizeof(sfxcache_t));
	if (!sc)
	{
		FS_FreeFile (data);
		return NULL;
	}

	sc->length = info.samples;
	sc->loopstart = info.loopstart;
	sc->speed = info.rate;
	sc->width = info.width;
	sc->stereo = info.channels;

	ResampleSfx (s, sc->speed, sc->width, data + info.dataofs);

	FS_FreeFile (data);

	return sc;
}

/*
the pitch-scaled copy of a stereo sound (the 1999 copy below is mono only). Band-limited,
as the stereo sound itself was made.
*/
static sfx_t *S_ScaleSfxStereo (sfx_t *sfx, float scale)
{
	sfx_t		*copy;
	sfxcache_t	*sc = sfx->cache, *nsc;
	float		*pcm, *rs = NULL;
	short		*in = (short *)sc->data, *out;
	int			i, n, v;

	pcm = malloc (sizeof(float) * sc->length * 2);
	for (i = 0; i < sc->length * 2; i++)
		pcm[i] = in[i] / 32768.0f;
	n = SND_Resample (pcm, sc->length, 2, (int)(sc->speed * scale + 0.5f), dma.speed, &rs);
	free (pcm);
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

Kingpin: a private, pitch-scaled copy of a loaded sound
==============
*/
sfx_t *S_ScaleSfx (sfx_t *sfx, float scale)
{
	sfx_t		*copy;
	sfxcache_t	*nsc;
	int			len;

	if (sfx->cache->stereo)
		return S_ScaleSfxStereo (sfx, scale);

	copy = Z_Malloc (sizeof(sfx_t));
	len = sfx->cache->length / scale * sfx->cache->width;
	nsc = Z_Malloc (len + sizeof(sfxcache_t) + 1);
	copy->cache = nsc;
	nsc->length = sfx->cache->length;
	nsc->loopstart = sfx->cache->loopstart;
	ResampleSfx (copy, sfx->cache->speed * scale, sfx->cache->width, sfx->cache->data);
	nsc->stereo = sfx->cache->stereo;
	strcpy (copy->name, sfx->name);
	copy->registration_sequence = sfx->registration_sequence;
	copy->kp_scale = scale;
	return copy;
}


short GetLittleShort(void)
{
	short val = 0;
	val = *data_p;
	val = val + (*(data_p+1)<<8);
	data_p += 2;
	return val;
}

int GetLittleLong(void)
{
	int val = 0;
	val = *data_p;
	val = val + (*(data_p+1)<<8);
	val = val + (*(data_p+2)<<16);
	val = val + (*(data_p+3)<<24);
	data_p += 4;
	return val;
}

void FindNextChunk(char *name)
{
	while (1)
	{
		data_p=last_chunk;

		if (data_p >= iff_end)
		{	// didn't find the chunk
			data_p = NULL;
			return;
		}
		
		data_p += 4;
		iff_chunk_len = GetLittleLong();
		if (iff_chunk_len < 0)
		{
			data_p = NULL;
			return;
		}
//		if (iff_chunk_len > 1024*1024)
//			Sys_Error ("FindNextChunk: %i length is past the 1 meg sanity limit", iff_chunk_len);
		data_p -= 8;
		last_chunk = data_p + 8 + ( (iff_chunk_len + 1) & ~1 );
		if (!strncmp(data_p, name, 4))
			return;
	}
}

void FindChunk(char *name)
{
	last_chunk = iff_data;
	FindNextChunk (name);
}


/*
============
GetWavinfo
============
*/
wavinfo_t GetWavinfo (char *name, byte *wav, int wavlength)
{
	wavinfo_t	info;
	int     i;
	int     format;
	int		samples;

	memset (&info, 0, sizeof(info));

	if (!wav)
		return info;
		
	iff_data = wav;
	iff_end = wav + wavlength;

// find "RIFF" chunk
	FindChunk("RIFF");
	if (!(data_p && !strncmp(data_p+8, "WAVE", 4)))
	{
		Com_Printf("Missing RIFF/WAVE chunks\n");
		return info;
	}

// get "fmt " chunk
	iff_data = data_p + 12;
// DumpChunks ();

	FindChunk("fmt ");
	if (!data_p)
	{
		Com_Printf("Missing fmt chunk\n");
		return info;
	}
	data_p += 8;
	format = GetLittleShort();
	if (format != 1)
	{
		Com_Printf("Microsoft PCM format only\n");
		return info;
	}

	info.channels = GetLittleShort();
	info.rate = GetLittleLong();
	data_p += 4+2;
	info.width = GetLittleShort() / 8;

// get cue chunk
	FindChunk("cue ");
	if (data_p)
	{
		data_p += 32;
		info.loopstart = GetLittleLong();
//		Com_Printf("loopstart=%d\n", sfx->loopstart);

	// if the next chunk is a LIST chunk, look for a cue length marker
		FindNextChunk ("LIST");
		if (data_p)
		{
			if (!strncmp (data_p + 28, "mark", 4))
			{	// this is not a proper parse, but it works with cooledit...
				data_p += 24;
				i = GetLittleLong ();	// samples in loop
				info.samples = info.loopstart + i;
//				Com_Printf("looped length: %i\n", i);
			}
		}
	}
	else
		info.loopstart = -1;

// find data chunk
	FindChunk("data");
	if (!data_p)
	{
		Com_Printf("Missing data chunk\n");
		return info;
	}

	data_p += 4;
	samples = GetLittleLong () / info.width;

	if (info.samples)
	{
		if (samples < info.samples)
			Com_Error (ERR_DROP, "Sound %s has a bad loop length", name);
	}
	else
		info.samples = samples;

	info.dataofs = data_p - wav;
	
	return info;
}

