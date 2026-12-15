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
snd_codec.h: the sound file readers, shared by the engine (snd_mem.c, snd_music.c)
and the validator (kpvalidate, in kp-tools). No engine dependencies: plain C and malloc, so both programs judge a file with the
same code. A function that can fail returns NULL on success and otherwise a reason (a static string or buffer; one sentence, no file name).
*/
#ifndef SND_CODEC_H
#define SND_CODEC_H

// called when the resampler cannot go on: out of memory, or a channel count outside 1..SND_MAX_CHANNELS (the engine stops with Com_Error); when NULL, the message goes to stderr and abort()
extern void (*snd_fatal) (const char *msg);

#define SND_MIN_RATE	1000
#define SND_MAX_RATE	192000
#define SND_MAX_CHANNELS	2					// mono or stereo
#define SND_MAX_FRAMES	(64 * 1024 * 1024)	// 64 M sample frames (25 minutes at 44.1 kHz): larger is refused, not truncated
#define SND_RETAIL_MAX_RATE	44100			// a mono 8 / 16 bit PCM WAV up to this rate takes the 1999 path (every stock sound does: 8 to 44.1 kHz)

typedef struct
{
	int		format;		// 1 PCM, 3 IEEE float (also from WAVE_FORMAT_EXTENSIBLE)
	int		channels;	// 1 or 2
	int		rate;
	int		bits;		// per sample: 8, 16, 24, 32
	int		frames;		// sample frames played (the data chunk, or the loop end of a cue + LIST "mark" pair as the 1999 loader reads it)
	int		loopstart;	// -1: no cue point
	int		dataofs;	// the first sample byte
	int		retail;		// 1: the 1999 path (mono 8 or 16 bit PCM, plain format tag 1, at most SND_RETAIL_MAX_RATE): the engine keeps its loader and resampler
} snd_wavinfo_t;

// RIFF / WAVE: checks the whole structure. Accepts PCM 8 / 16 / 24 / 32 bit and IEEE float 32 bit, mono or stereo, 1..192 kHz.
const char *SND_WavInfo (const unsigned char *data, int len, snd_wavinfo_t *info);

// the samples of a checked WAV as interleaved floats in -1..1 (malloc'ed, info->frames * info->channels)
float *SND_WavFloats (const unsigned char *data, const snd_wavinfo_t *info);

// Ogg Vorbis, decoded whole (sound effects). *pcm is malloc'ed interleaved floats.
const char *SND_OggDecode (const unsigned char *data, int len, float **pcm, int *frames, int *channels, int *rate);

// Ogg Vorbis, streamed (music). The memory must stay valid until SND_OggClose.
typedef struct snd_ogg_s snd_ogg_t;
const char *SND_OggOpen (const unsigned char *data, int len, snd_ogg_t **ogg, int *channels, int *rate, int *frames);
int			SND_OggRead (snd_ogg_t *ogg, float *out, int maxframes);	// interleaved; 0 at the end; -1 on a decode error
int			SND_OggRewind (snd_ogg_t *ogg);							// 0 on failure
int			SND_OggTell (snd_ogg_t *ogg);							// frames delivered since the start (or the last rewind)
void		SND_OggClose (snd_ogg_t *ogg);

// MP3, decoded whole (sound effects). *pcm is malloc'ed interleaved floats.
const char *SND_Mp3Decode (const unsigned char *data, int len, float **pcm, int *frames, int *channels, int *rate);

// MP3, streamed (music). The memory must stay valid until SND_Mp3Close.
typedef struct snd_mp3_s snd_mp3_t;
const char *SND_Mp3Open (const unsigned char *data, int len, snd_mp3_t **mp3, int *channels, int *rate, int *frames);
int			SND_Mp3Read (snd_mp3_t *mp3, float *out, int maxframes);	// interleaved; 0 at the end; -1 on a decode error
int			SND_Mp3Rewind (snd_mp3_t *mp3);							// 0 on failure
int			SND_Mp3Tell (snd_mp3_t *mp3);							// frames delivered since the start (or the last rewind)
void		SND_Mp3Close (snd_mp3_t *mp3);

// band-limited resampling (windowed sinc, see snd_codec.c)
typedef struct
{
	int		channels;
	int		inrate, outrate;
	int		half;		// kernel half-width in input samples
	double	step;		// input samples per output sample
	double	pos;		// the next output's position, in input samples (absolute)
	int		base;		// absolute index of hist[0]
	float	*hist;		// interleaved input frames
	int		hlen, hcap;
	float	*table;		// the kernel, SND_RS_RES points per input sample, |t| = 0 .. half
	int		passthrough;
} snd_resampler_t;

void	SND_RsInit (snd_resampler_t *r, int channels, int inrate, int outrate);
void	SND_RsFree (snd_resampler_t *r);
void	SND_RsPush (snd_resampler_t *r, const float *in, int frames);	// appends input
void	SND_RsFlush (snd_resampler_t *r);								// appends the zeros that let the last outputs be made (end of a sound)
int		SND_RsPull (snd_resampler_t *r, float *out, int maxframes);		// produces what the input so far allows
int		SND_RsAvail (snd_resampler_t *r);								// how many outputs SND_RsPull could make now

// a whole sound: *out malloc'ed, returns its frames (floor(frames * outrate / inrate), at least 1 for a non-empty input); 0 and NULL when that is more than SND_MAX_FRAMES
int		SND_Resample (const float *in, int frames, int channels, int inrate, int outrate, float **out);

#endif
