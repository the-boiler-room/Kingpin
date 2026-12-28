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
// snd_mix.c -- portable code to mix sounds for snd_dma.c

#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "snd_loc.h"

#define	PAINTBUFFER_SIZE	2048
portable_samplepair_t paintbuffer[PAINTBUFFER_SIZE];
int		snd_scaletable[32][256];
int 	*snd_p, snd_linear_count, snd_vol;
short	*snd_out;

#define	S_VOLUME_MAX	4		// the most s_volume counts for in the mixer (the menu stops at 1)

// value held in 0..max, NaN as 0
static float S_Bounded (float value, float max)
{
	if (!(value > 0))
		return 0;
	return value > max ? max : value;
}

// a sample times a volume (256 per unit), in 64 bits
static int S_ScaleSample (int data, int vol)
{
	return (int)(((long long)data * vol) >> 8);
}

static void S_WriteLinearBlastStereo16 (void)
{
	int		i;
	int		val;

	for (i=0 ; i<snd_linear_count ; i+=2)
	{
		val = snd_p[i]>>8;
		if (val > 0x7fff)
			snd_out[i] = 0x7fff;
		else if (val < (short)0x8000)
			snd_out[i] = (short)0x8000;
		else
			snd_out[i] = val;

		val = snd_p[i+1]>>8;
		if (val > 0x7fff)
			snd_out[i+1] = 0x7fff;
		else if (val < (short)0x8000)
			snd_out[i+1] = (short)0x8000;
		else
			snd_out[i+1] = val;
	}
}

// pbuf: the DMA buffer, 16-bit stereo (one 32-bit pair per sample frame)
void S_TransferStereo16 (uint32_t *pbuf, int endtime)
{
	int		lpos;
	int		lpaintedtime;
	
	snd_p = (int *) paintbuffer;
	lpaintedtime = paintedtime;

	while (lpaintedtime < endtime)
	{
	// handle recirculating buffer issues
		lpos = lpaintedtime & ((dma.samples>>1)-1);

		snd_out = (short *) pbuf + (lpos<<1);

		snd_linear_count = (dma.samples>>1) - lpos;
		if (lpaintedtime + snd_linear_count > endtime)
			snd_linear_count = endtime - lpaintedtime;

		snd_linear_count <<= 1;

	// write a linear blast of samples
		S_WriteLinearBlastStereo16 ();

		snd_p += snd_linear_count;
		lpaintedtime += (snd_linear_count>>1);
	}
}

/*
===================
S_TransferPaintBuffer

===================
*/
void S_TransferPaintBuffer(int endtime)
{
	int 	out_idx;
	int 	count;
	int 	out_mask;
	int 	*p;
	int 	step;
	int		val;
	uint32_t	*pbuf;

	pbuf = (uint32_t *)dma.buffer;
	if (!pbuf)
		return;

	if (dma.samplebits == 16 && dma.channels == 2)
	{	// optimized case
		S_TransferStereo16 (pbuf, endtime);
	}
	else
	{	// general case
		p = (int *) paintbuffer;
		count = (endtime - paintedtime) * dma.channels;
		out_mask = dma.samples - 1; 
		out_idx = paintedtime * dma.channels & out_mask;
		step = 3 - dma.channels;

		if (dma.samplebits == 16)
		{
			short *out = (short *) pbuf;
			while (count--)
			{
				val = *p >> 8;
				p+= step;
				if (val > 0x7fff)
					val = 0x7fff;
				else if (val < (short)0x8000)
					val = (short)0x8000;
				out[out_idx] = val;
				out_idx = (out_idx + 1) & out_mask;
			}
		}
		else if (dma.samplebits == 8)
		{
			unsigned char *out = (unsigned char *) pbuf;
			while (count--)
			{
				val = *p >> 8;
				p+= step;
				if (val > 0x7fff)
					val = 0x7fff;
				else if (val < (short)0x8000)
					val = (short)0x8000;
				out[out_idx] = (val>>8) + 128;
				out_idx = (out_idx + 1) & out_mask;
			}
		}
	}
}


/*
===============================================================================

CHANNEL MIXING

===============================================================================
*/

void S_PaintChannelFrom8 (channel_t *ch, sfxcache_t *sc, int endtime, int offset);
void S_PaintChannelFrom16 (channel_t *ch, sfxcache_t *sc, int endtime, int offset);
void S_PaintChannelFromStereo16 (channel_t *ch, sfxcache_t *sc, int count, int offset);


// the echoes of s_reverb_test are for the listener's own mono 16-bit sounds
static qboolean S_EchoChannel (const channel_t *ch)
{
	const sfxcache_t	*sc = ch->sfx ? ch->sfx->cache : NULL;

	return s_reverb_test->value && s_khz->value == 22 && cl.playernum >= 0 && ch->entnum == cl.playernum+1 && sc && !sc->stereo && sc->width == 2;
}

void S_PaintChannels(int endtime)
{
	int 	i;
	int 	end;
	channel_t *ch;
	sfxcache_t	*sc;
	int		ltime, count;
	playsound_t	*ps;
	extern cvar_t *timescale;

	snd_vol = S_Bounded (s_volume->value, S_VOLUME_MAX)*256;
	if (SV_DemoStopped ())
		snd_vol = 0;		// a demo that is stopped is silent, a fast one quieter
	else if (SV_DemoSpeed () > 1)
		snd_vol = (int)(snd_vol / SV_DemoSpeed () * 1.41f);
	else if (cl.attractloop && timescale && timescale->value > 1.0f)
		snd_vol = (int)(snd_vol / timescale->value);

//Com_Printf ("%i to %i\n", paintedtime, endtime);
	while (paintedtime < endtime)
	{
	// if paintbuffer is smaller than DMA buffer
		end = endtime;
		if (endtime - paintedtime > PAINTBUFFER_SIZE)
			end = paintedtime + PAINTBUFFER_SIZE;

		// start any playsounds
		while (1)
		{
			ps = s_pendingplays.next;
			if (ps == &s_pendingplays)
				break;	// no more pending sounds
			if (ps->begin <= paintedtime)
			{
				S_IssuePlaysound (ps);
				continue;
			}

			if (ps->begin < end)
				end = ps->begin;		// stop here
			break;
		}
		end = S_SetBlockStart (end);	// set starts due now; a later one that cuts a stock channel ends the block there

	// clear the paint buffer
		if (s_rawend < paintedtime)
		{
//			Com_Printf ("clear\n");
			memset(paintbuffer, 0, (end - paintedtime) * sizeof(portable_samplepair_t));
		}
		else
		{	// copy from the streaming sound source
			int		s;
			int		stop;

			stop = (end < s_rawend) ? end : s_rawend;

			for (i=paintedtime ; i<stop ; i++)
			{
				s = i&(MAX_RAW_SAMPLES-1);
				paintbuffer[i-paintedtime] = s_rawsamples[s];
			}
//		if (i != end)
//			Com_Printf ("partial stream\n");
//		else
//			Com_Printf ("full stream\n");
			for ( ; i<end ; i++)
			{
				paintbuffer[i-paintedtime].left =
				paintbuffer[i-paintedtime].right = 0;
			}
		}


	// paint in the channels.
		ch = channels;
		for (i=0; i<MAX_CHANNELS ; i++, ch++)
		{
			ltime = paintedtime;
		
			while (ltime < end)
			{
				qboolean	use_doppler;
				uint64_t	step = SNDFX_FRAC_ONE;

				if (!ch->sfx || (!ch->leftvol && !ch->rightvol) )
					break;

				sc = S_LoadSound (ch->sfx);
				if (!sc || sc->length <= 0)
					break;

				use_doppler = (!S_EchoChannel (ch)) && S_FXUseDoppler (ch);
				if (use_doppler)
				{
					if (!ch->fx_fpos_valid)
					{
						int p = ch->pos;
						if (p < 0)
							p = 0;
						else if (p > sc->length)
							p = sc->length;
						ch->fx_fpos = ((uint64_t)(unsigned int)p) << SNDFX_FRAC_BITS;
						ch->fx_fpos_valid = 1;
					}
					step = SNDFX_PitchToStep (ch->fx_pitch);
					ch->end = ltime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, step);
				}
				else if (ch->fx_fpos_valid)
				{
					int p = (int)((ch->fx_fpos + (SNDFX_FRAC_ONE >> 1)) >> SNDFX_FRAC_BITS);
					if (p < 0)
						p = 0;
					else if (p > sc->length)
						p = sc->length;
					ch->pos = p;
					ch->end = ltime + (sc->length - ch->pos);
					ch->fx_fpos_valid = 0;
				}

				// max painting is to the end of the buffer
				count = end - ltime;

				// might be stopped by running out of data
				if (S_EchoChannel (ch))
				{
					if ((int)s_reverb_delay->value * (int)s_reverb_count->value - ltime + ch->end < count)
						count = (int)s_reverb_delay->value * (int)s_reverb_count->value - ltime + ch->end;
				}
				else if (ch->end - ltime < count)
					count = ch->end - ltime;

				if (count > 0 && ch->sfx)
				{	
					if (sc->stereo)
						S_PaintChannelFromStereo16 (ch, sc, count, ltime - paintedtime);
					else if (sc->width == 1)
						S_PaintChannelFrom8(ch, sc, count, ltime - paintedtime);
					else
						S_PaintChannelFrom16(ch, sc, count, ltime - paintedtime);
	
					ltime += count;
				}

			// if at end of loop, restart
				if (ltime >= ch->end)
				{
					if (ch->autosound)
					{	// autolooping sounds always go back to start
						if (use_doppler)
						{
							ch->fx_fpos = SNDFX_WrapLoopPos (ch->fx_fpos, sc->length, 0, 1);
							ch->pos = (int)(ch->fx_fpos >> SNDFX_FRAC_BITS);
							ch->end = ltime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, step);
						}
						else
						{
							ch->pos = 0;
							ch->end = ltime + sc->length;
						}
					}
					else if (sc->loopstart >= 0 && sc->loopstart < sc->length)
					{
						if (use_doppler)
						{
							ch->fx_fpos = SNDFX_WrapLoopPos (ch->fx_fpos, sc->length, sc->loopstart, 0);
							ch->pos = (int)(ch->fx_fpos >> SNDFX_FRAC_BITS);
							ch->end = ltime + SNDFX_RemainingOutputSamples (ch->fx_fpos, sc->length, step);
						}
						else
						{
							ch->pos = sc->loopstart;
							ch->end = ltime + sc->length - ch->pos;
						}
					}
					else				
					{	// channel just stopped
						if (S_EchoChannel (ch))
						{
							if (ltime >= (int)s_reverb_delay->value * (int)s_reverb_count->value + ch->end)
							{
								if (ch->sfx->kp_scale != 0.0f && ch->sfx->kp_scale != 1.0)
								{
									Z_Free (ch->sfx->cache);
									Z_Free (ch->sfx);
								}
								ch->sfx = NULL;
								SNDFX_LPFReset (&ch->fx_lpf);
								ch->fx_fpos = 0;
								ch->fx_fpos_valid = 0;
								ch->fx_inited = 0;
							}
						}
						else
						{
							if (ch->sfx->kp_scale != 0.0f && ch->sfx->kp_scale != 1.0)
							{
								Z_Free (ch->sfx->cache);
								Z_Free (ch->sfx);
							}
							ch->sfx = NULL;
							SNDFX_LPFReset (&ch->fx_lpf);
							ch->fx_fpos = 0;
							ch->fx_fpos_valid = 0;
							ch->fx_inited = 0;
						}
					}
				}
			}
															  
		}

		S_SetPaint (end);		// the set voices (their own pool, after the stock channels)

	// transfer out according to DMA format: keep pDSBuf->Lock strictly scoped to pure in-memory copy
		if (s_capturing)
			S_CaptureWrite (paintbuffer, end - paintedtime);
		if (s_testsound->value)
		{
			int tc = end - paintedtime;
			for (i = 0; i < tc; i++)
				paintbuffer[i].left = paintbuffer[i].right = (int)(sin((paintedtime + i) * 0.1) * 20000 * 256);
		}
		S_ReverbProcess (paintbuffer, end - paintedtime);

		SNDDMA_BeginPainting ();
		if (dma.buffer)
			S_TransferPaintBuffer (end);
		paintedtime = end;
		SNDDMA_Submit ();
		if (!sound_started)
			break;
	}
}

void S_InitScaletable (void)
{
	int		i, j;
	int		scale;

	s_volume->modified = false;
	for (i=0 ; i<32 ; i++)
	{
		scale = i * 8 * 256 * S_Bounded (s_volume->value, S_VOLUME_MAX);
		for (j=0 ; j<256 ; j++)
			snd_scaletable[i][j] = ((signed char)j) * scale;
	}
}


void S_PaintChannelFrom8 (channel_t *ch, sfxcache_t *sc, int count, int offset)
{
	int 	data;
	int		*lscale, *rscale;
	unsigned char *sfx;
	int		i;
	portable_samplepair_t	*samp;
	qboolean	use_eq = S_FXUseSpatialEQ (ch);
	qboolean	use_doppler = S_FXUseDoppler (ch);

	if (ch->leftvol > 255)
		ch->leftvol = 255;
	if (ch->rightvol > 255)
		ch->rightvol = 255;

	if (use_eq || use_doppler)
	{
		uint64_t step = use_doppler ? SNDFX_PitchToStep (ch->fx_pitch) : SNDFX_FRAC_ONE;
		SNDFX_MixChannel8 ((const signed char *)sc->data, sc->length, sc->loopstart, ch->autosound,
			&ch->pos, &ch->fx_fpos, use_doppler ? 1 : 0, step,
			&ch->fx_lpf, use_eq ? 1 : 0,
			ch->leftvol, ch->rightvol, snd_vol,
			(int *)&paintbuffer[offset], count);
		return;
	}
		
	// the row is leftvol >> 3, as in Kingpin 1.21 (Quake II 3.19 had >> 11: row 0 for every volume, 8-bit
	// sounds silent). snd_setplay.c's set paint function copies this line.
	lscale = snd_scaletable[ ch->leftvol >> 3];
	rscale = snd_scaletable[ ch->rightvol >> 3];
	sfx = (unsigned char *)sc->data + ch->pos;

	samp = &paintbuffer[offset];

	for (i=0 ; i<count ; i++, samp++)
	{
		data = sfx[i];
		samp->left += lscale[data];
		samp->right += rscale[data];
	}
	
	ch->pos += count;
}

void S_PaintChannelFrom16 (channel_t *ch, sfxcache_t *sc, int count, int offset)
{
	int data;
	int left, right;
	int leftvol, rightvol;
	signed short *sfx;
	portable_samplepair_t	*samp;
	int i, j, aoff;
	float scale;

	if (S_EchoChannel (ch))
	{
		scale = 1;
		for (i=0 ; i<(int)s_reverb_count->value ; i++)
		{
			aoff = (int)s_reverb_delay->value * i;
			if (ch->pos >= aoff && ch->pos < ch->end + aoff)
			{
				leftvol = (int)(ch->leftvol*snd_vol * scale);
				rightvol = (int)(ch->rightvol*snd_vol * scale);
				sfx = (signed short *)sc->data + ch->pos - aoff;
				samp = &paintbuffer[offset];

				for (j=0 ; j<count ; j++, samp++)
				{
					if (ch->pos + j >= (int)s_reverb_delay->value * i + sc->length)
						break;
					data = sfx[j];
					left = S_ScaleSample (data, leftvol);
					right = S_ScaleSample (data, rightvol);
					samp->left += left;
					samp->right += right;
				}
			}
			scale *= S_Bounded (s_reverb_volscale->value, 1);
		}
	}
	else
	{
		qboolean use_eq = S_FXUseSpatialEQ (ch);
		qboolean use_doppler = S_FXUseDoppler (ch);

		if (use_eq || use_doppler)
		{
			uint64_t step = use_doppler ? SNDFX_PitchToStep (ch->fx_pitch) : SNDFX_FRAC_ONE;
			SNDFX_MixChannel16 ((const short *)sc->data, sc->length, sc->loopstart, ch->autosound,
				&ch->pos, &ch->fx_fpos, use_doppler ? 1 : 0, step,
				&ch->fx_lpf, use_eq ? 1 : 0,
				ch->leftvol, ch->rightvol, snd_vol,
				(int *)&paintbuffer[offset], count);
			return;
		}

		leftvol = ch->leftvol*snd_vol;
		rightvol = ch->rightvol*snd_vol;
		sfx = (signed short *)sc->data + ch->pos;

		samp = &paintbuffer[offset];
		for (i=0 ; i<count ; i++, samp++)
		{
			data = *sfx++;
			left = S_ScaleSample (data, leftvol);
			right = S_ScaleSample (data, rightvol);
			samp->left += left;
			samp->right += right;
		}
	}
	ch->pos += count;
}

/*
a stereo 16-bit sound. The listener's own sounds (full volume, S_Spatialize) and unattenuated ones
(ATTN_NONE: dist_mult 0, not an entity loop sound) keep their two channels; a positional sound is mixed down to mono, (L + R) / 2, and
spatialized like any other.
*/
void S_PaintChannelFromStereo16 (channel_t *ch, sfxcache_t *sc, int count, int offset)
{
	int		leftvol, rightvol, i, data;
	short	*sfx;
	portable_samplepair_t	*samp;

	leftvol = ch->leftvol*snd_vol;
	rightvol = ch->rightvol*snd_vol;
	sfx = (short *)sc->data + ch->pos * 2;
	samp = &paintbuffer[offset];
	if ((cl.playernum >= 0 && ch->entnum == cl.playernum+1) || (!ch->autosound && ch->dist_mult == 0))
	{
		for (i=0 ; i<count ; i++, samp++, sfx += 2)
		{
			samp->left += S_ScaleSample (sfx[0], leftvol);
			samp->right += S_ScaleSample (sfx[1], rightvol);
		}
	}
	else
	{
		qboolean use_eq = S_FXUseSpatialEQ (ch);
		qboolean use_doppler = S_FXUseDoppler (ch);

		if (use_eq || use_doppler)
		{
			uint64_t step = use_doppler ? SNDFX_PitchToStep (ch->fx_pitch) : SNDFX_FRAC_ONE;
			SNDFX_MixChannelStereo16Mono ((const short *)sc->data, sc->length, sc->loopstart, ch->autosound,
				&ch->pos, &ch->fx_fpos, use_doppler ? 1 : 0, step,
				&ch->fx_lpf, use_eq ? 1 : 0,
				ch->leftvol, ch->rightvol, snd_vol,
				(int *)&paintbuffer[offset], count);
			return;
		}

		for (i=0 ; i<count ; i++, samp++, sfx += 2)
		{
			data = (sfx[0] + sfx[1]) >> 1;
			samp->left += S_ScaleSample (data, leftvol);
			samp->right += S_ScaleSample (data, rightvol);
		}
	}
	ch->pos += count;
}
