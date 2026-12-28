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
snd_codec.c: WAV, Ogg Vorbis and MP3 readers and the band-limited resampler. Shared by the engine and kpvalidate.

Decoder (Ogg Vorbis): stb_vorbis v1.25 (Sean Barrett et al.), vendored unmodified as stb_vorbis.c.
  source  : https://github.com/nothings/stb, commit 6b5799bae8a1fe3792691ef4b72ae26434c3e799 (stb_vorbis.c at that commit; the same
            commit as stb_image_write.h in src/ref_gl)
  SHA-256 : 97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764
  licence : MIT / public domain (dual), see the end of stb_vorbis.c

Decoder (MP3): dr_mp3 v0.7.5 (David Reid, based on minimp3), vendored unmodified as dr_mp3.h.
  source  : https://github.com/mackron/dr_libs (dr_mp3.h)
  SHA-256 : bd539c0cafee96a73b6075607aa3caae375ca1eda7eeb8479b87b33b16212570
  licence : MIT-0 / public domain (dual), see the end of dr_mp3.h
Memory decoding only (no stdio, no push-data API): the engine hands over the buffer FS_LoadFile returned, so files inside .pak work.
*/

#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "../qcommon/q_platform.h"
#include "snd_codec.h"

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_MAX_CHANNELS	8		// so a 3..8 channel file opens and is refused by name, not by a decoder error
// stb_vorbis is third-party code: silence its warnings here only
#ifdef _MSC_VER
#pragma warning (push, 0)
#endif
#include "stb_vorbis.c"
#ifdef _MSC_VER
#pragma warning (pop)
#endif

#define DR_MP3_NO_STDIO
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_IMPLEMENTATION
#define DRMP3_API static
// dr_mp3 is third-party code: silence its warnings here only
#ifdef _MSC_VER
#pragma warning (push, 0)
#endif
#include "dr_mp3.h"
#ifdef _MSC_VER
#pragma warning (pop)
#endif

static _Thread_local char	snd_reason[256];

void (*snd_fatal) (const char *msg);

// stops the program (snd_fatal, else abort)
static _Noreturn void RsFatal (const char *msg)
{
	if (snd_fatal)
		snd_fatal (msg);
	fprintf (stderr, "%s\n", msg);
	abort ();
}

// the resampler's buffers: a new one is zeroed, an old one grows; out of memory stops the program
static float *RsAlloc (float *old, size_t count, const char *who)
{
	float	*p = old ? (float *)realloc (old, sizeof(float) * count) : (float *)calloc (count, sizeof(float));
	char	msg[128];

	if (p)
		return p;
	snprintf (msg, sizeof(msg), "%s: out of memory (%zu bytes)", who, sizeof(float) * count);
	RsFatal (msg);
}

static const char *Reason (const char *fmt, ...)
{
	va_list	ap;

	va_start (ap, fmt);
	_vsnprintf (snd_reason, sizeof(snd_reason), fmt, ap);
	va_end (ap);
	snd_reason[sizeof(snd_reason) - 1] = 0;
	return snd_reason;
}

static unsigned Le16 (const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned Le32 (const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }

/*
===============================================================================

WAV

The chunk walk is the 1999 loader's (GetWavinfo in snd_mem.c): chunks after "RIFF" <len> "WAVE", each <id> <len> <data> padded to an
even length; the loop point is the cue chunk's first sample offset, and a LIST chunk after the cue chunk whose "mark" label carries a
length ends the sound at loop start + length. Unlike the 1999 loader every length is checked against the file, and every field the
mixer depends on is checked against the others; a file that fails is refused whole.
===============================================================================
*/

static const char *FormatName (unsigned tag)
{
	switch (tag)
	{
	case 0x0002: return "Microsoft ADPCM";
	case 0x0006: return "A-law";
	case 0x0007: return "mu-law";
	case 0x0011: return "IMA ADPCM";
	case 0x0031: return "GSM 6.10";
	case 0x0050: return "MPEG";
	case 0x0055: return "MP3";
	case 0x0161: case 0x0162: return "WMA";
	case 0x1610: return "AAC";
	case 0x674f: case 0x6750: case 0x6751: return "Vorbis in WAV";
	case 0xf1ac: return "FLAC";
	}
	return "an unknown codec";
}

// the loop of a cue point (cuelen bytes) and of the LIST "mark" after it, as the 1999 loader reads them: w->loopstart,
// and w->frames cut to the loop's end. A loop left with no samples (a mark of length 0) is dropped: the sound plays once
static const char *WavLoop (const unsigned char *cue, int cuelen, const unsigned char *mark, snd_wavinfo_t *w)
{
	int		looplen;

	if (cuelen < 28)
		return Reason ("the cue chunk is %i bytes, a cue point needs 28", cuelen);
	w->loopstart = (int)Le32 (cue + 24);
	if (w->loopstart < 0 || w->loopstart >= w->frames)
		return Reason ("loop start %i (cue point) is not inside the %i sample frames", w->loopstart, w->frames);
	if (mark)
	{
		looplen = (int)Le32 (mark + 24);
		if (looplen < 0 || (double)w->loopstart + looplen > w->frames)
			return Reason ("loop end %i (cue point + LIST mark length) is past the end (%i sample frames)", w->loopstart + looplen, w->frames);
		if (looplen == 0)
		{
			w->loopstart = -1;
			return NULL;
		}
		if (w->loopstart + looplen > 0)
			w->frames = w->loopstart + looplen;
	}
	if (w->loopstart >= w->frames)
		w->loopstart = -1;
	return NULL;
}

const char *SND_WavInfo (const unsigned char *d, int len, snd_wavinfo_t *w)
{
	static const unsigned char	guid_tail[14] = { 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 };
	const unsigned char	*fmt = NULL, *cue = NULL, *mark = NULL;
	const char	*why;
	int		fmtlen = 0, cuelen = 0, datapos = -1, datalen = 0, p, clen, align, tag;
	int		frames;

	memset (w, 0, sizeof(*w));
	w->loopstart = -1;
	if (len < 12 || memcmp (d, "RIFF", 4) || memcmp (d + 8, "WAVE", 4))
		return "not a WAV file (no RIFF / WAVE header)";
	for (p = 12; p + 8 <= len; p += 8 + ((clen + 1) & ~1))
	{
		clen = (int)Le32 (d + p + 4);
		if (clen < 0)
			return Reason ("chunk '%.4s' at byte %i has an impossible length (%u)", d + p, p, Le32 (d + p + 4));
		if (!memcmp (d + p, "fmt ", 4) && !fmt)
		{
			fmt = d + p + 8;
			fmtlen = clen;
			if (clen > len - p - 8)
				return Reason ("truncated: the fmt chunk says %i bytes, only %i follow", clen, len - p - 8);
		}
		else if (!memcmp (d + p, "data", 4) && datapos < 0)
		{
			datapos = p + 8;
			datalen = clen;
		}
		else if (!memcmp (d + p, "cue ", 4) && !cue)
		{
			cue = d + p + 8;
			cuelen = clen;
			if (clen > len - p - 8)
				return Reason ("truncated: the cue chunk says %i bytes, only %i follow", clen, len - p - 8);
		}
		else if (!memcmp (d + p, "LIST", 4) && cue && !mark && p + 32 <= len && !memcmp (d + p + 28, "mark", 4))
			mark = d + p;		// the 1999 loader's reading: the first LIST after the cue chunk, a label "mark" at +28, its length at +24
		if (clen > len - p - 8)
			break;
	}
	if (!fmt)
		return "no fmt chunk";
	if (fmtlen < 16)
		return Reason ("the fmt chunk is %i bytes, at least 16 are needed", fmtlen);
	tag = Le16 (fmt);
	w->channels = Le16 (fmt + 2);
	w->rate = (int)Le32 (fmt + 4);
	align = Le16 (fmt + 12);
	w->bits = Le16 (fmt + 14);
	if (tag == 0xfffe)
	{
		// WAVE_FORMAT_EXTENSIBLE: cbSize 22, valid bits, channel mask, sub-format GUID (PCM or float)
		if (fmtlen < 40 || Le16 (fmt + 16) < 22)
			return "WAVE_FORMAT_EXTENSIBLE with a short fmt chunk";
		if (memcmp (fmt + 26, guid_tail, 14) || (Le16 (fmt + 24) != 1 && Le16 (fmt + 24) != 3))
			return Reason ("unsupported codec: WAVE_FORMAT_EXTENSIBLE with sub-format %s; use PCM, IEEE float or Ogg Vorbis", FormatName (Le16 (fmt + 24)));
		if (Le16 (fmt + 18) != (unsigned)w->bits)
			return Reason ("%u valid bits in %i-bit samples are not supported (write %u-bit samples)", Le16 (fmt + 18), w->bits, Le16 (fmt + 18));
		tag = Le16 (fmt + 24);
	}
	else if (tag != 1 && tag != 3)
		return Reason ("unsupported codec: format tag 0x%04x (%s); use PCM, IEEE float or Ogg Vorbis", tag, FormatName (tag));
	w->format = tag;
	if (w->channels < 1 || w->channels > SND_MAX_CHANNELS)
		return Reason ("%i channels: only mono and stereo are supported", w->channels);
	if (tag == 1 && w->bits != 8 && w->bits != 16 && w->bits != 24 && w->bits != 32)
		return Reason ("unsupported sample size: %i-bit PCM (8, 16, 24 or 32 bit)", w->bits);
	if (tag == 3 && w->bits != 32)
		return Reason ("unsupported sample size: %i-bit float (32 bit)", w->bits);
	if (align != w->channels * w->bits / 8)
		return Reason ("inconsistent fmt chunk: block align %i, %i channels of %i bits need %i", align, w->channels, w->bits, w->channels * w->bits / 8);
	if (w->rate < SND_MIN_RATE || w->rate > SND_MAX_RATE)
		return Reason ("sample rate %i Hz is outside %i..%i", w->rate, SND_MIN_RATE, SND_MAX_RATE);
	if (datapos < 0)
		return "no data chunk";
	if (datalen > len - datapos)
		return Reason ("truncated: the data chunk says %i bytes, only %i follow", datalen, len - datapos);
	if (datalen % align)
		return Reason ("the data chunk (%i bytes) is not a whole number of %i-byte sample frames", datalen, align);
	frames = datalen / align;
	if (!frames)
		return "no samples";
	if (frames > SND_MAX_FRAMES)
		return Reason ("%i sample frames: more than %i", frames, SND_MAX_FRAMES);
	w->frames = frames;
	if (cue && (why = WavLoop (cue, cuelen, mark, w)) != NULL)
		return why;
	w->dataofs = datapos;
	w->retail = (Le16 (fmt) == 1 && w->channels == 1 && (w->bits == 8 || w->bits == 16) && w->rate <= SND_RETAIL_MAX_RATE);
	if (w->retail && (int)Le32 (d + 4) < 0)
		return Reason ("the RIFF size (%u) is 0x80000000 or more: a mono 8 or 16 bit file with it cannot be read", Le32 (d + 4));
	return NULL;
}

float *SND_WavFloats (const unsigned char *d, const snd_wavinfo_t *w)
{
	int				n = w->frames * w->channels, i;
	float			*out = (float *)malloc (sizeof(float) * (n ? n : 1));
	const unsigned char	*s = d + w->dataofs;

	if (!out)
		return NULL;
	for (i = 0; i < n; i++)
	{
		switch (w->format == 3 ? 0 : w->bits)
		{
		case 0:		{ float f; memcpy (&f, s + i * 4, 4); out[i] = f; break; }
		case 8:		out[i] = (s[i] - 128) / 128.0f; break;
		case 16:	out[i] = (short)Le16 (s + i * 2) / 32768.0f; break;
		case 24:
			{
				int	v = s[i * 3] | s[i * 3 + 1] << 8 | s[i * 3 + 2] << 16;

				if (v & 0x800000)
					v -= 0x1000000;
				out[i] = v / 8388608.0f;
				break;
			}
		default:	out[i] = (float)((double)(int)Le32 (s + i * 4) / 2147483648.0); break;
		}
	}
	return out;
}

/*
===============================================================================

Ogg Vorbis
===============================================================================
*/

struct snd_ogg_s
{
	stb_vorbis	*v;
	int			channels;
	int			told;
};

static const char *VorbisError (int e)
{
	switch (e)
	{
	case VORBIS_outofmem: return "out of memory";
	case VORBIS_feature_not_supported: return "uses floor type 0, which the decoder does not support";
	case VORBIS_unexpected_eof: return "truncated (unexpected end of the file)";
	case VORBIS_invalid_setup: return "invalid Vorbis setup header";
	case VORBIS_invalid_stream: return "invalid Vorbis stream";
	case VORBIS_missing_capture_pattern: return "corrupt Ogg page (no capture pattern)";
	case VORBIS_invalid_stream_structure_version: return "corrupt Ogg page (stream structure version)";
	case VORBIS_continued_packet_flag_invalid: return "corrupt Ogg page (continued-packet flag)";
	case VORBIS_incorrect_stream_serial_number: return "more than one logical stream (chained or multiplexed Ogg)";
	case VORBIS_invalid_first_page: return "invalid first page";
	case VORBIS_bad_packet_type: return "bad packet type (not Vorbis headers)";
	case VORBIS_cant_find_last_page: return "no last page (truncated?)";
	case VORBIS_ogg_skeleton_not_supported: return "Ogg Skeleton streams are not supported";
	case VORBIS_invalid_granule_pos: return "invalid granule position";
	}
	return "decoder error";
}

// what the first packet of an Ogg file says it is, before the Vorbis decoder sees it
static const char *OggKind (const unsigned char *d, int len)
{
	int		segs, off;

	if (len < 4 || memcmp (d, "OggS", 4))
		return "not an Ogg file";
	if (len < 27)
		return "truncated (unexpected end of the file)";
	segs = d[26];
	off = 27 + segs;
	if (off + 8 > len)
		return "truncated (unexpected end of the file)";
	if (!memcmp (d + off, "\x01vorbis", 7))
		return NULL;
	if (!memcmp (d + off, "OpusHead", 8))
		return "unsupported codec: Ogg Opus (Ogg Vorbis only)";
	if (!memcmp (d + off, "\x7f" "FLAC", 5))
		return "unsupported codec: Ogg FLAC (Ogg Vorbis only)";
	if (!memcmp (d + off, "Speex", 5))
		return "unsupported codec: Ogg Speex (Ogg Vorbis only)";
	if (!memcmp (d + off, "fishead", 7))
		return "Ogg Skeleton streams are not supported";
	return "unsupported codec: the Ogg stream is not Vorbis";
}

/*
The whole page structure, before decoding: every page complete, its CRC right, one logical stream (one serial number, beginning-of-stream
on the first page only), end-of-stream on the last page, nothing after it. stb_vorbis would play a cut or damaged file up to the damage and
stop; this refuses it at load, as the rules ask.
*/
static const char *OggPages (const unsigned char *d, int len)
{
	int			p = 0, page = 0, segs, size, i, eos = 0;
	unsigned	serial = 0, crc, want;
	unsigned	crc_table[256];

	for (i = 0; i < 256; i++)
	{
		unsigned	r = (unsigned)i << 24;
		int			k;

		for (k = 0; k < 8; k++)
			r = r & 0x80000000u ? (r << 1) ^ 0x04c11db7u : r << 1;
		crc_table[i] = r;
	}
	while (p < len)
	{
		if (eos)
			return Reason ("%i bytes after the end-of-stream page (chained streams are not supported)", len - p);
		if (len - p < 27 || memcmp (d + p, "OggS", 4))
			return len - p < 27 ? Reason ("truncated: page %i is incomplete", page) : Reason ("corrupt: page %i has no capture pattern", page);
		segs = d[p + 26];
		if (p + 27 + segs > len)
			return Reason ("truncated: page %i is incomplete", page);
		for (size = 27 + segs, i = 0; i < segs; i++)
			size += d[p + 27 + i];
		if (p + size > len)
			return Reason ("truncated: page %i is incomplete (%i of %i bytes)", page, len - p, size);
		if (page == 0)
			serial = Le32 (d + p + 14);
		else if (Le32 (d + p + 14) != serial)
			return "more than one logical stream (chained or multiplexed Ogg is not supported)";
		if (((d[p + 5] & 2) != 0) != (page == 0))
			return Reason ("page %i: wrong beginning-of-stream flag (chained or multiplexed Ogg is not supported)", page);
		want = Le32 (d + p + 22);
		for (crc = 0, i = 0; i < size; i++)
			crc = (crc << 8) ^ crc_table[((crc >> 24) ^ (i >= 22 && i < 26 ? 0 : d[p + i])) & 255];
		if (crc != want)
			return Reason ("corrupt: page %i fails its checksum (byte %i of the file)", page, p);
		eos = d[p + 5] & 4;
		p += size;
		page++;
	}
	if (!eos)
		return Reason ("truncated: no end-of-stream page (%i pages)", page);
	return NULL;
}

const char *SND_OggOpen (const unsigned char *d, int len, snd_ogg_t **ogg, int *channels, int *rate, int *frames)
{
	const char			*k;
	int					err = 0;
	stb_vorbis			*v;
	stb_vorbis_info		info;
	unsigned			n;

	*ogg = NULL;
	if ((k = OggKind (d, len)) != NULL || (k = OggPages (d, len)) != NULL)
		return k;
	v = stb_vorbis_open_memory (d, len, &err, NULL);
	if (!v)
		return Reason ("not a valid Ogg Vorbis file: %s", VorbisError (err));
	info = stb_vorbis_get_info (v);
	if (info.channels < 1 || info.channels > SND_MAX_CHANNELS)
	{
		stb_vorbis_close (v);
		return Reason ("%i channels: only mono and stereo are supported", info.channels);
	}
	if ((int)info.sample_rate < SND_MIN_RATE || info.sample_rate > SND_MAX_RATE)
	{
		stb_vorbis_close (v);
		return Reason ("sample rate %u Hz is outside %i..%i", info.sample_rate, SND_MIN_RATE, SND_MAX_RATE);
	}
	n = stb_vorbis_stream_length_in_samples (v);
	if (!n)
	{
		err = stb_vorbis_get_error (v);
		stb_vorbis_close (v);
		return err ? Reason ("not a valid Ogg Vorbis file: %s", VorbisError (err)) : "no samples";
	}
	if (n > SND_MAX_FRAMES)
	{
		stb_vorbis_close (v);
		return Reason ("%u sample frames: more than %i", n, SND_MAX_FRAMES);
	}
	*ogg = (snd_ogg_t *)calloc (1, sizeof(snd_ogg_t));
	if (!*ogg)
	{
		stb_vorbis_close (v);
		return "out of memory";
	}
	(*ogg)->v = v;
	(*ogg)->channels = info.channels;
	*channels = info.channels;
	*rate = info.sample_rate;
	*frames = (int)n;
	return NULL;
}

int SND_OggRead (snd_ogg_t *o, float *out, int maxframes)
{
	int		n, e;

	n = stb_vorbis_get_samples_float_interleaved (o->v, o->channels, out, maxframes * o->channels);
	if (n <= 0)
	{
		e = stb_vorbis_get_error (o->v);
		if (e && e != VORBIS_need_more_data)
			return -1;
	}
	o->told += n;
	return n;
}

int SND_OggRewind (snd_ogg_t *o)
{
	o->told = 0;
	return stb_vorbis_seek_start (o->v);
}

int SND_OggTell (snd_ogg_t *o)
{
	return o->told;
}

void SND_OggClose (snd_ogg_t *o)
{
	if (!o)
		return;
	stb_vorbis_close (o->v);
	free (o);
}

const char *SND_OggDecode (const unsigned char *d, int len, float **pcm, int *frames, int *channels, int *rate)
{
	snd_ogg_t	*o;
	const char	*r;
	int			got, n;

	*pcm = NULL;
	if ((r = SND_OggOpen (d, len, &o, channels, rate, frames)) != NULL)
		return r;
	*pcm = (float *)malloc (sizeof(float) * (size_t)*frames * *channels);
	if (!*pcm)
	{
		SND_OggClose (o);
		return "out of memory";
	}
	for (got = 0; got < *frames; got += n)
	{
		n = SND_OggRead (o, *pcm + (size_t)got * *channels, *frames - got);
		if (n <= 0)
			break;
	}
	SND_OggClose (o);
	if (got < *frames)
	{
		free (*pcm);
		*pcm = NULL;
		return Reason ("decoding stopped at sample frame %i of %i (corrupt or truncated)", got, *frames);
	}
	return NULL;
}

/*
===============================================================================

MP3 (dr_mp3)

ID3v2 headers, Xing/Info/VBRI VBR tags (with LAME encoder delay/padding) and trailing ID3v1/APEv2/Lyrics3 tags are handled inside
drmp3_init_memory. Rewind uses drmp3_seek_to_pcm_frame(0) so looping tracks stay gapless through the resampler.
===============================================================================
*/

struct snd_mp3_s
{
	drmp3	mp3;
	int		channels;
	int		told;
};

const char *SND_Mp3Open (const unsigned char *d, int len, snd_mp3_t **mp3, int *channels, int *rate, int *frames)
{
	snd_mp3_t		*m;
	drmp3_uint64	n;

	*mp3 = NULL;
	if (!d || len <= 0)
		return "not an MP3 file (empty)";
	if (len >= 12 && !memcmp (d, "RIFF", 4) && !memcmp (d + 8, "WAVE", 4))
		return "not an MP3 file (WAV container)";
	if (len >= 4 && !memcmp (d, "OggS", 4))
		return "not an MP3 file (Ogg container)";
	if (len >= 4 && !memcmp (d, "fLaC", 4))
		return "not an MP3 file (FLAC container)";

	m = (snd_mp3_t *)calloc (1, sizeof(snd_mp3_t));
	if (!m)
		return "out of memory";
	if (!drmp3_init_memory (&m->mp3, d, (size_t)len, NULL))
	{
		free (m);
		return "not a valid MP3 file";
	}
	if (m->mp3.channels < 1 || m->mp3.channels > 2)
	{
		int	ch = (int)m->mp3.channels;

		drmp3_uninit (&m->mp3);
		free (m);
		return Reason ("%i channels: only mono and stereo are supported", ch);
	}
	if ((int)m->mp3.sampleRate < SND_MIN_RATE || m->mp3.sampleRate > SND_MAX_RATE)
	{
		unsigned	sr = (unsigned)m->mp3.sampleRate;

		drmp3_uninit (&m->mp3);
		free (m);
		return Reason ("sample rate %u Hz is outside %i..%i", sr, SND_MIN_RATE, SND_MAX_RATE);
	}
	n = drmp3_get_pcm_frame_count (&m->mp3);
	if (n == 0)
	{
		drmp3_uninit (&m->mp3);
		free (m);
		return "no samples";
	}
	if (n > (drmp3_uint64)SND_MAX_FRAMES)
	{
		drmp3_uninit (&m->mp3);
		free (m);
		return Reason ("%u sample frames: more than %i", (unsigned)n, SND_MAX_FRAMES);
	}
	m->channels = (int)m->mp3.channels;
	m->told = 0;
	*mp3 = m;
	*channels = m->channels;
	*rate = (int)m->mp3.sampleRate;
	*frames = (int)n;
	return NULL;
}

int SND_Mp3Read (snd_mp3_t *m, float *out, int maxframes)
{
	drmp3_uint64	n;

	if (!m || maxframes <= 0)
		return 0;
	n = drmp3_read_pcm_frames_f32 (&m->mp3, (drmp3_uint64)maxframes, out);
	m->told += (int)n;
	return (int)n;
}

int SND_Mp3Rewind (snd_mp3_t *m)
{
	if (!m)
		return 0;
	m->told = 0;
	return drmp3_seek_to_pcm_frame (&m->mp3, 0) ? 1 : 0;
}

int SND_Mp3Tell (snd_mp3_t *m)
{
	return m ? m->told : 0;
}

void SND_Mp3Close (snd_mp3_t *m)
{
	if (!m)
		return;
	drmp3_uninit (&m->mp3);
	free (m);
}

const char *SND_Mp3Decode (const unsigned char *d, int len, float **pcm, int *frames, int *channels, int *rate)
{
	snd_mp3_t	*m;
	const char	*r;
	float		*buf, *nbuf;
	int			est = 0, cap, got = 0, want, n;

	*pcm = NULL;
	if ((r = SND_Mp3Open (d, len, &m, channels, rate, &est)) != NULL)
		return r;
	cap = est > 0 ? est : 4096;
	buf = (float *)malloc (sizeof(float) * (size_t)cap * *channels);
	if (!buf)
	{
		SND_Mp3Close (m);
		return "out of memory";
	}
	for (;;)
	{
		if (got >= cap)
		{
			int		next_cap;

			if (cap >= SND_MAX_FRAMES)
			{
				float	probe[2];

				if (SND_Mp3Read (m, probe, 1) > 0)
				{
					SND_Mp3Close (m);
					free (buf);
					return Reason ("more than %i sample frames", SND_MAX_FRAMES);
				}
				break;
			}
			next_cap = cap < SND_MAX_FRAMES / 2 ? cap * 2 : SND_MAX_FRAMES;
			if (next_cap <= cap)
				next_cap = SND_MAX_FRAMES;
			nbuf = (float *)realloc (buf, sizeof(float) * (size_t)next_cap * *channels);
			if (!nbuf)
			{
				SND_Mp3Close (m);
				free (buf);
				return "out of memory";
			}
			buf = nbuf;
			cap = next_cap;
		}
		want = cap - got;
		if (want > 4096)
			want = 4096;
		n = SND_Mp3Read (m, buf + (size_t)got * *channels, want);
		if (n <= 0)
			break;
		got += n;
	}
	SND_Mp3Close (m);
	if (got <= 0)
	{
		free (buf);
		return "no samples (decoding produced 0 sample frames)";
	}
	*pcm = buf;
	*frames = got;
	return NULL;
}

/*
===============================================================================

Resampling

A windowed sinc: y(t) = sum x[i] * 2fc * sinc(2fc (t - i)) * blackman((t - i) / L), with fc = 0.45 of the lower of the two rates
(as a fraction of the input rate) and L = 16 zero crossings of the narrower sinc, so about 32 input samples per output when the rates
are close and more when decimating. The kernel is tabulated at SND_RS_RES points per input sample and interpolated linearly. Equal rates
are copied. Input before the first sample and after the last is silence. Floats throughout; the same input gives the same output on
every run.
===============================================================================
*/

#define SND_RS_RES		256
#define SND_RS_ZEROS	16
#define SND_RS_PI		3.14159265358979323846

void SND_RsInit (snd_resampler_t *r, int channels, int inrate, int outrate)
{
	double	s, fc, t, x, win, v;
	int		i, n;

	if (channels < 1 || channels > SND_MAX_CHANNELS)
		RsFatal ("SND_RsInit: the resampler takes mono or stereo");
	memset (r, 0, sizeof(*r));
	r->channels = channels;
	r->inrate = inrate;
	r->outrate = outrate;
	r->step = (double)inrate / outrate;
	if (inrate == outrate)
	{
		r->passthrough = 1;
		return;
	}
	s = outrate < inrate ? (double)outrate / inrate : 1.0;
	fc = 0.45 * s;
	r->half = (int)ceil (SND_RS_ZEROS / s);
	n = r->half * SND_RS_RES + 2;
	r->table = RsAlloc (NULL, n, "SND_RsInit");
	for (i = 0; i < n; i++)
	{
		t = (double)i / SND_RS_RES;
		if (t >= r->half)
		{
			r->table[i] = 0;
			continue;
		}
		x = 2 * fc * t;
		v = x == 0 ? 1.0 : sin (SND_RS_PI * x) / (SND_RS_PI * x);
		win = 0.42 + 0.5 * cos (SND_RS_PI * t / r->half) + 0.08 * cos (2 * SND_RS_PI * t / r->half);
		r->table[i] = (float)(2 * fc * v * win);
	}
	// silence before the first sample
	r->hcap = 4096;
	r->hist = RsAlloc (NULL, (size_t)r->hcap * channels, "SND_RsInit");
	r->hlen = r->half;
	r->base = -r->half;
	r->pos = 0;
}

void SND_RsFree (snd_resampler_t *r)
{
	free (r->table);
	free (r->hist);
	memset (r, 0, sizeof(*r));
}

void SND_RsPush (snd_resampler_t *r, const float *in, int frames)
{
	int		need, drop;

	if (frames <= 0)
		return;
	if (r->passthrough)
	{
		need = r->hlen + frames;
		if (need > r->hcap)
		{
			r->hcap = need * 2;
			r->hist = RsAlloc (r->hist, (size_t)r->hcap * r->channels, "SND_RsPush");
		}
		memcpy (r->hist + (size_t)r->hlen * r->channels, in, sizeof(float) * (size_t)frames * r->channels);
		r->hlen += frames;
		return;
	}
	// drop what no future output reaches (outputs need floor(pos) - half + 1 and later)
	drop = (int)floor (r->pos) - r->half + 1 - r->base;
	if (drop > 0)
	{
		if (drop > r->hlen)
			drop = r->hlen;
		memmove (r->hist, r->hist + (size_t)drop * r->channels, sizeof(float) * (size_t)(r->hlen - drop) * r->channels);
		r->hlen -= drop;
		r->base += drop;
	}
	need = r->hlen + frames;
	if (need > r->hcap)
	{
		r->hcap = need * 2;
		r->hist = RsAlloc (r->hist, (size_t)r->hcap * r->channels, "SND_RsPush");
	}
	memcpy (r->hist + (size_t)r->hlen * r->channels, in, sizeof(float) * (size_t)frames * r->channels);
	r->hlen += frames;
}

void SND_RsFlush (snd_resampler_t *r)
{
	float	*z;

	if (r->passthrough)
		return;
	z = RsAlloc (NULL, (size_t)(r->half + 1) * r->channels, "SND_RsFlush");
	SND_RsPush (r, z, r->half + 1);
	free (z);
}

int SND_RsAvail (snd_resampler_t *r)
{
	double	last;

	if (r->passthrough)
		return r->hlen;
	// output j needs input up to floor(pos_j) + half, which must be < base + hlen
	last = (double)(r->base + r->hlen - r->half);		// pos must be < last
	if (r->pos >= last)
		return 0;
	return (int)ceil ((last - r->pos) / r->step);
}

int SND_RsPull (snd_resampler_t *r, float *out, int maxframes)
{
	int		n, j, i, c, i0, ch = r->channels;
	double	t, fpos;
	float	acc[SND_MAX_CHANNELS];

	if (r->passthrough)
	{
		n = r->hlen < maxframes ? r->hlen : maxframes;
		memcpy (out, r->hist, sizeof(float) * (size_t)n * ch);
		memmove (r->hist, r->hist + (size_t)n * ch, sizeof(float) * (size_t)(r->hlen - n) * ch);
		r->hlen -= n;
		return n;
	}
	n = SND_RsAvail (r);
	if (n > maxframes)
		n = maxframes;
	for (j = 0; j < n; j++, r->pos += r->step)
	{
		i0 = (int)floor (r->pos);
		for (c = 0; c < ch; c++)
			acc[c] = 0;
		for (i = i0 - r->half + 1; i <= i0 + r->half; i++)
		{
			const float	*x = r->hist + (size_t)(i - r->base) * ch;
			float		k;
			int			ti;

			t = fabs (r->pos - i) * SND_RS_RES;
			ti = (int)t;
			fpos = t - ti;
			k = (float)(r->table[ti] + (r->table[ti + 1] - r->table[ti]) * fpos);
			for (c = 0; c < ch; c++)
				acc[c] += x[c] * k;
		}
		for (c = 0; c < ch; c++)
			out[(size_t)j * ch + c] = acc[c];
	}
	return n;
}

int SND_Resample (const float *in, int frames, int channels, int inrate, int outrate, float **out)
{
	snd_resampler_t	r;
	double			len;
	int				n;

	*out = NULL;
	len = (double)frames * outrate / inrate;
	if (len > SND_MAX_FRAMES)
		return 0;
	n = (int)len;
	if (n < 1)
		n = 1;
	*out = (float *)calloc ((size_t)n * channels, sizeof(float));
	if (!*out)
		return 0;
	SND_RsInit (&r, channels, inrate, outrate);
	SND_RsPush (&r, in, frames);
	SND_RsFlush (&r);
	SND_RsPull (&r, *out, n);			// a short tail stays silent
	SND_RsFree (&r);
	return n;
}
