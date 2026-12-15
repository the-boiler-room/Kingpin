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
// snd_reverb.c -- the room reverb of s_reverb 2 and up (as in the community patch, whose reverb is a DirectSound effect).
// The listener's surroundings set its strength and length: S_ReverbListener measures the room around the view origin,
// S_ReverbProcess runs the mixed sound through the reverb just before it goes to the sound device.

#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "snd_loc.h"

#define RV_COMBS		4			// feedback delay lines per ear
#define RV_ALLPASSES	2			// all-pass delay lines per ear, after the combs
#define RV_MAXLEN		4096		// samples of the longest delay line (enough up to 90 kHz)

#define RV_DAMP			0.7f		// low-pass in the comb feedback: the reverb tail loses its high frequencies quickly
#define RV_ALLPASS_GAIN	0.5f

#define RV_MIX_MIN		-96.0f		// dB: no reverb
#define RV_TIME_MIN		0.001f		// ms
#define RV_UNDERWATER	0.1f		// smoothing of the mix under water (1: none)
#define RV_SILENT		1.0e-15f	// a fed-back value below this is set to 0, before it decays into slow denormals

#define RV_PROBE_DIST	1200		// how far the room is measured, in each of the six directions
#define RV_MOVE_XY		32			// the listener has to move this far in the plane, or RV_MOVE_Z up or down, for a new measurement
#define RV_MOVE_Z		48
#define RV_JUMP			256			// a move this long is a jump (teleport): the measurement is not smoothed with the old one

// delay times in ms: the two ears differ so the reverb is not the same sound twice
static const float	rv_comb_ms[2][RV_COMBS] = {{29.7f, 37.1f, 41.1f, 43.7f}, {30.9f, 36.1f, 42.3f, 44.9f}};
static const float	rv_allpass_ms[2][RV_ALLPASSES] = {{5.0f, 1.7f}, {5.3f, 2.0f}};

typedef struct
{
	float	buf[RV_MAXLEN];
	int		len;
	int		pos;
	float	store;				// the low-pass state (a comb)
	float	gain;				// the feedback (a comb)
} rv_line_t;

static rv_line_t	rv_comb[2][RV_COMBS];
static rv_line_t	rv_allpass[2][RV_ALLPASSES];
static int			rv_speed;					// dma.speed the lines are sized for (0: not yet)
static float		rv_norm;					// output scale of the combs
static float		rv_wet, rv_wet_target;		// level of the reverb in the output (a factor)
static float		rv_time_ms;
static float		rv_under;					// the one-pole smoothing of the mix: the previous output

static qboolean		rv_dirty = true;			// the reverb starts from silence at the next measurement
static int			rv_last_frame;				// cl.frame.serverframe when the listener was last looked at
static vec3_t		rv_last_org;
static qboolean		rv_last_underwater;
static float		rv_mix_db, rv_time_set;		// the smoothed measurement (0: none yet)
static qboolean		rv_underwater;

static void S_ReverbClear (void)
{
	int		e, i;

	for (e = 0 ; e < 2 ; e++)
	{
		for (i = 0 ; i < RV_COMBS ; i++)
		{
			memset (rv_comb[e][i].buf, 0, sizeof(rv_comb[e][i].buf));
			rv_comb[e][i].pos = 0;
			rv_comb[e][i].store = 0;
		}
		for (i = 0 ; i < RV_ALLPASSES ; i++)
		{
			memset (rv_allpass[e][i].buf, 0, sizeof(rv_allpass[e][i].buf));
			rv_allpass[e][i].pos = 0;
		}
	}
	rv_under = 0;
}

// the feedback of each comb for a reverb time (ms): the level falls by 60 dB in that time
static void S_ReverbSetTime (float time_ms)
{
	float	sum, g;
	int		e, i;

	rv_time_ms = time_ms;
	sum = 0;
	for (e = 0 ; e < 2 ; e++)
		for (i = 0 ; i < RV_COMBS ; i++)
		{
			g = (float)pow (10.0, -3.0 * (rv_comb[e][i].len / (double)dma.speed) / (time_ms * 0.001));
			rv_comb[e][i].gain = g;
			sum += 1.0f / (1.0f - g * g);
		}
	rv_norm = 1.0f / (float)sqrt (sum * 0.5f);		// the combs of one ear: the output as strong as the input
}

// the delay lines for the device rate
static void S_ReverbSize (void)
{
	int		e, i, len;

	rv_speed = dma.speed;
	for (e = 0 ; e < 2 ; e++)
	{
		for (i = 0 ; i < RV_COMBS ; i++)
		{
			len = (int)(rv_comb_ms[e][i] * 0.001f * rv_speed);
			rv_comb[e][i].len = len < 1 ? 1 : len > RV_MAXLEN ? RV_MAXLEN : len;
		}
		for (i = 0 ; i < RV_ALLPASSES ; i++)
		{
			len = (int)(rv_allpass_ms[e][i] * 0.001f * rv_speed);
			rv_allpass[e][i].len = len < 1 ? 1 : len > RV_MAXLEN ? RV_MAXLEN : len;
		}
	}
	S_ReverbClear ();
	S_ReverbSetTime (rv_time_ms > RV_TIME_MIN ? rv_time_ms : 1000);
}

// the reverb's strength (dB, from -96 up to 0) and length (ms)
static void S_ReverbSet (float mix_db, float time_ms)
{
	rv_wet_target = mix_db <= RV_MIX_MIN ? 0 : (float)pow (10.0, mix_db / 20.0);
	if (time_ms < RV_TIME_MIN)
		time_ms = RV_TIME_MIN;
	if (rv_speed && time_ms != rv_time_ms)
		S_ReverbSetTime (time_ms);
	else
		rv_time_ms = time_ms;
}

// the fraction of the distance, along a line of RV_PROBE_DIST from the listener, to the first wall (1: none); the surface is for the floor's material
static float S_ReverbWall (vec3_t org, int axis, int sign, int *surfflags)
{
	vec3_t	end;
	trace_t	tr;

	VectorCopy (org, end);
	end[axis] += sign * RV_PROBE_DIST;

	tr = CM_BoxTrace (org, end, vec3_origin, vec3_origin, 0, MASK_SOLID | MASK_WATER);
	if (tr.surface && (tr.surface->flags & SURF_ALPHA))
		tr = CM_BoxTrace (org, end, vec3_origin, vec3_origin, 0, CONTENTS_SOLID);	// a fence is no wall

	*surfflags = tr.surface ? tr.surface->flags : 0;
	if (*surfflags & SURF_SKY)
		return 1.0f;		// the sky is no wall
	return tr.fraction;
}

/*
==================
S_ReverbListener

Once a client frame. on: the room reverb is wanted (s_reverb 2 and up, in a game). The listener's surroundings
are measured, at most once a server frame, when it has moved far enough or its head has gone under or out of the
water: the distance to the nearest wall in each of the six directions gives how closed the room is, a closed room
has a stronger and longer reverb. Sky, or open air above or below, counts as open. Each measurement is averaged
with the one before it, unless the listener jumped, and a listener inside a solid brush gets no reverb.
==================
*/
void S_ReverbListener (qboolean on, vec3_t org, qboolean underwater)
{
	float	frac[6];
	int		floorflags;
	float	delta[3], avg, horiz, mix_db, time_ms, jump2;
	int		i;

	if (!on)
	{
		rv_dirty = true;
		return;
	}

	if (!rv_dirty && cl.frame.serverframe == rv_last_frame)
		return;
	rv_last_frame = cl.frame.serverframe;

	rv_underwater = underwater != 0;
	VectorSubtract (org, rv_last_org, delta);
	if (!rv_dirty && rv_underwater == rv_last_underwater
		&& delta[0] * delta[0] + delta[1] * delta[1] < RV_MOVE_XY * RV_MOVE_XY && fabs (delta[2]) < RV_MOVE_Z)
		return;

	VectorCopy (org, rv_last_org);
	rv_last_underwater = rv_underwater;
	if (rv_dirty)
	{	// a reverb that was off: start from silence
		S_ReverbClear ();
		rv_mix_db = rv_time_set = 0;
		rv_dirty = false;
	}

	if (CM_PointContents (org, 0) == CONTENTS_SOLID)
	{
		S_ReverbSet (RV_MIX_MIN, RV_TIME_MIN);
		rv_mix_db = rv_time_set = 0;
		return;
	}

	jump2 = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
	if (rv_time_set != 0 && jump2 > RV_JUMP * RV_JUMP)
		rv_mix_db = rv_time_set = 0;

	for (i = 0 ; i < 6 ; i++)
		frac[i] = S_ReverbWall (org, i >> 1, (i & 1) ? -1 : 1, &floorflags);		// the last one is the floor

	// open air above or below the listener opens both: a room with no ceiling or no floor is not closed
	if (frac[4] == 1.0f || frac[5] == 1.0f)
		frac[4] = frac[5] = 1.0f;

	horiz = frac[0] + frac[1] + frac[2] + frac[3];
	avg = (horiz + frac[4] + frac[5]) / 6.0f;

	mix_db = -15.0f - avg * 33.0f;
	if (frac[5] < 1.0f && (floorflags & (SURF_FABRIC | SURF_GRAVEL)))
		mix_db -= 3.0f;			// a soft floor takes some of it
	if (rv_mix_db != 0)
		mix_db = (rv_mix_db * 2.0f + mix_db) / 3.0f;
	rv_mix_db = mix_db;

	// the length follows the walls around the listener when there is no ceiling, otherwise all six
	time_ms = (frac[4] == 1.0f ? horiz * 0.25f : avg) * 2800.0f + 200.0f;
	if (rv_time_set != 0)
		time_ms = (rv_time_set * 2.0f + time_ms) / 3.0f;
	rv_time_set = time_ms;

	S_ReverbSet (mix_db, time_ms);
}

// silences the reverb until the next measurement, which starts it from silence
void S_ReverbStop (void)
{
	rv_dirty = true;
}

static float S_ReverbSilent (float x)
{
	return fabsf (x) < RV_SILENT ? 0.0f : x;
}

// a delay line: the sample that was written len samples ago comes out
static float S_ReverbComb (rv_line_t *c, float in)
{
	float	out;

	out = c->buf[c->pos];
	c->store = S_ReverbSilent (out * (1.0f - RV_DAMP) + c->store * RV_DAMP);
	c->buf[c->pos] = in + c->store * c->gain;
	if (++c->pos >= c->len)
		c->pos = 0;
	return out;
}

static float S_ReverbAllpass (rv_line_t *a, float in)
{
	float	delayed, out;

	delayed = a->buf[a->pos];
	out = delayed - in;
	a->buf[a->pos] = S_ReverbSilent (in + delayed * RV_ALLPASS_GAIN);
	if (++a->pos >= a->len)
		a->pos = 0;
	return out;
}

/*
==================
S_ReverbProcess

The mixed sound (count sample pairs, the full 24-bit scale of the mixer) with the reverb added. Under water the
result is also smoothed, one value for the left and the right sample in turn, so it is dull.
==================
*/
void S_ReverbProcess (portable_samplepair_t *pb, int count)
{
	const float	scale = 1.0f / 8388608.0f;
	const float	smooth = rv_underwater ? RV_UNDERWATER : 1.0f;
	float		in, wet[2], out[2];
	int			i, e, k;

	if (!s_reverb || s_reverb->value < 2 || cls.state != ca_active || rv_dirty)
		return;

	if (rv_speed != dma.speed)
		S_ReverbSize ();

	for (i = 0 ; i < count ; i++)
	{
		in = (pb[i].left + pb[i].right) * (0.5f * scale);

		rv_wet += (rv_wet_target - rv_wet) * 0.002f;	// the level moves to a new measurement over some milliseconds
		for (e = 0 ; e < 2 ; e++)
		{
			wet[e] = 0;
			for (k = 0 ; k < RV_COMBS ; k++)
				wet[e] += S_ReverbComb (&rv_comb[e][k], in);
			wet[e] *= rv_norm;
			for (k = 0 ; k < RV_ALLPASSES ; k++)
				wet[e] = S_ReverbAllpass (&rv_allpass[e][k], wet[e]);
		}

		out[0] = pb[i].left * scale + wet[0] * rv_wet;
		out[1] = pb[i].right * scale + wet[1] * rv_wet;

		rv_under = S_ReverbSilent (rv_under * (1.0f - smooth) + out[0] * smooth);
		pb[i].left = (int)floorf (rv_under * 8388608.0f + 0.5f);
		rv_under = S_ReverbSilent (rv_under * (1.0f - smooth) + out[1] * smooth);
		pb[i].right = (int)floorf (rv_under * 8388608.0f + 0.5f);
	}
}
