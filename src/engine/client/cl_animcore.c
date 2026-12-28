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
 * cl_animcore.c: the animation tracker's core. See cl_animcore.h.
 *
 * The clock is the display time T in ms: servertime of the newest frame minus the part of the 100 ms interval that is still to run. The
 * lerp from the previous frame to the newest runs from servertime - 100 (u = 0) to servertime (u = 1): u = (T - step_time) / 100.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../qcommon/q_platform.h"
#include "cl_animcore.h"

#define CLA_MAX_EVENT_STEPS	1024		// event times stepped through per event and evaluation

cla_stats_t		cla_stats;
cla_qstats_t	cla_qstats;

static const char *cla_names[] = { "none", "reset", "hold", "continue", "joined", "free", "transition" };

const char *CLA_ClassName (int cls)
{
	return (cls >= 0 && cls <= CLA_TRANSITION) ? cla_names[cls] : "?";
}

void CLA_Clear (cla_t *a)
{
	memset (a, 0, sizeof(*a));
}

int CLA_StateOf (const ranim_def_t *def, int frame)
{
	int		i;

	if (!def)
		return -1;
	for (i = 0; i < def->num_states; i++)
		if (frame >= def->states[i].first && frame < def->states[i].first + def->states[i].count)
			return i;
	return -1;
}

static int InMask (const unsigned *mask, int state)
{
	return state >= 0 && (mask[state >> 5] & (1u << (state & 31))) != 0;
}

int CLA_StepMsec (int since, int frame_msec)
{
	if (since > CLA_STEP_MAX)
		since = CLA_STEP_MAX;
	return since < frame_msec ? frame_msec : since;
}

float CLA_StepFrac (int ago, float lerpfrac, int frame_msec, int step_msec)
{
	float	f;

	if (ago < 0)
		return 1.0f;
	f = (float)ago / (float)step_msec + lerpfrac * ((float)frame_msec / (float)step_msec);
	return f > 1.0f ? 1.0f : f;
}

static float Curve (int curve, float x)
{
	if (x < 0)
		x = 0;
	if (x > 1)
		x = 1;
	return curve == RANIM_SMOOTH ? x * x * (3 - 2 * x) : x;
}

// an integer hash (murmur3 finalizer over the three numbers): the seeded variation of the shot layers. No Q_rand (): its call order is part of the picture.
unsigned CLA_Hash3 (unsigned a, unsigned b, unsigned c)
{
	unsigned	h = a * 0x9E3779B1u;

	h ^= b + 0x85EBCA6Bu + (h << 6) + (h >> 2);
	h ^= c + 0xC2B2AE35u + (h << 6) + (h >> 2);
	h ^= h >> 16;
	h *= 0x85EBCA6Bu;
	h ^= h >> 13;
	h *= 0xC2B2AE35u;
	h ^= h >> 16;
	return h;
}

// the fade a transition from state `from` to state `to` uses: the most specific blend line (a named state beats *, `from` counts more than `to`; of equals the
// later line), else 0.1 s linear (what the game always did). -1 is a frame in no declared state: it only matches *.
void CLA_BlendFor (const ranim_def_t *def, int from, int to, float *seconds, int *curve)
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
		if (rank >= best)
		{
			best = rank;
			*seconds = b->seconds;
			*curve = b->curve;
		}
	}
}

// the fade-in of stack sample k at the clock T (0..1); the bottom sample has none (1)
static float FadeIn (const cla_t *a, int k, float T)
{
	float	x;

	if (k == 0)
		return 1.0f;
	if (!(a->st[k].dur > 0))
		return 1.0f;
	x = (T - a->st[k].t0) * (1.0f / (a->st[k].dur * 1000.0f));
	return Curve (a->st[k].curve, x);
}

// the weights of the stack at T: w_k = fade_k * prod (1 - fade_j, j newer than k); they sum to 1
static void StackWeights (const cla_t *a, float T, float *w)
{
	float	prod = 1.0f;
	int		k;

	for (k = a->nst - 1; k >= 0; k--)
	{
		float	f = FadeIn (a, k, T);

		w[k] = f * prod;
		prod *= 1.0f - f;
	}
}

// -1..1
static float Rand11 (unsigned h)
{
	return (float)(h & 0xFFFFFF) * (2.0f / 16777215.0f) - 1.0f;
}

static float FreePos (const ranim_state_t *st, float seconds)
{
	float	cyc, phase, span;

	if (st->count <= 1)
		return (float)st->first;
	cyc = seconds / st->period;
	if (!(cyc > 0))
		cyc = 0;
	phase = cyc - (float)floor ((double)cyc);
	span = (float)((st->flags & RANIM_LOOP) ? st->count : st->count - 1);
	return st->first + phase * span;
}

static float WrapPos (float pos, const ranim_state_t *st)
{
	while (pos >= st->first + st->count)
		pos -= st->count;
	while (pos < st->first)
		pos += st->count;
	return pos;
}

// where the live sample is displayed at T
static float LivePos (const cla_t *a, float T)
{
	const ranim_state_t	*st = a->state >= 0 ? &a->def->states[a->state] : NULL;

	if (st && (st->flags & RANIM_FREE))
		return FreePos (st, (T - a->t_enter) * 0.001f);
	if ((a->cls == CLA_CONTINUE || a->cls == CLA_JOINED) && !a->snap)
	{
		float	L = a->step_msec > 0 ? (float)a->step_msec : 100.0f;
		float	u = (T - a->step_time) * (1.0f / L), pos;

		if (u < 0)
			u = 0;
		if (u > 1)
			u = 1;
		pos = a->pframe + a->step * u;
		if (a->cls == CLA_CONTINUE && st && (st->flags & RANIM_LOOP))
			pos = WrapPos (pos, st);
		return pos;
	}
	return (float)a->frame;
}

float CLA_HoldWeight (const cla_t *a, int layer, float T)
{
	const ranim_layer_t	*L = &a->def->layers[layer];
	float				dur = a->hold[layer].target ? L->in : L->out, s;

	s = dur > 0 ? (T - a->hold[layer].t_change) * 0.001f / dur : 1.0f;
	return a->hold[layer].w0 + (a->hold[layer].target - a->hold[layer].w0) * Curve (L->curve, s);
}

float CLA_ShotWeight (const ranim_layer_t *L, float s)
{
	if (s < 0)
		return 0;
	if (s < L->in)
		return Curve (L->curve, s / L->in);
	if (s < L->in + L->out)
		return 1.0f - Curve (L->curve, (s - L->in) / L->out);
	return 0;
}

static void StartInstance (cla_t *a, int layer, int t0, unsigned seed)
{
	int		max = a->def->layers[layer].max_instances, n = a->shot[layer].n, i, oldest = 0;

	if (max > RANIM_MAX_INST)
		max = RANIM_MAX_INST;
	if (max < 1)
		max = 1;
	if (n >= max)
	{
		for (i = 1; i < n; i++)
			if (a->shot[layer].t0[i] < a->shot[layer].t0[oldest])
				oldest = i;
		a->shot[layer].t0[oldest] = t0;
		a->shot[layer].seed[oldest] = seed;
		return;
	}
	a->shot[layer].t0[n] = t0;
	a->shot[layer].seed[n] = seed;
	a->shot[layer].n = n + 1;
}

static void DropExpired (cla_t *a, int layer, int now)
{
	const ranim_layer_t	*L = &a->def->layers[layer];
	int					i = 0, life = (int)((L->in + L->out) * 1000.0f) + 1;

	while (i < a->shot[layer].n)
	{
		if (now - a->shot[layer].t0[i] > life + 100)		// 100 ms of slack: an instance may still be displayed up to a frame later than its server time
		{
			int		last = --a->shot[layer].n;

			a->shot[layer].t0[i] = a->shot[layer].t0[last];
			a->shot[layer].seed[i] = a->shot[layer].seed[last];
			continue;
		}
		i++;
	}
}

static int FrameListed (const ranim_layer_t *L, int frame)
{
	int		i;

	for (i = 0; i < L->num_frames; i++)
		if (L->frames[i] == frame)
			return 1;
	return 0;
}

// a transition: the old live sample freezes where it is displayed, a new live sample starts with the fade the table declares. Samples hidden by a newer one that has
// finished its fade are dropped; when the stack is still over the model's limit the lightest goes, the rest keeps its weights and the weights sum to 1 again
// (a pop no larger than the dropped weight, counted: this is the snap when transitions chain faster than their fades).
static void PushTransition (cla_t *a, const ranim_def_t *def, int from, int to, int disp, int snap, float pos, short first, short count, int flags)
{
	float	w[RANIM_MAX_SAMPLES + 1], seconds;
	int		curve, k, cap = def->max_samples;

	if (cap < 2)
		cap = 2;
	if (cap > RANIM_MAX_SAMPLES)
		cap = RANIM_MAX_SAMPLES;
	if (snap)
	{
		// RF2_8: the server says no lerp for this step: the pose is the new frame at once
		a->nst = 1;
		return;
	}
	CLA_BlendFor (def, from, to, &seconds, &curve);
	cla_stats.fades++;
	// freeze the old live sample
	a->st[a->nst - 1].pos = pos;
	a->st[a->nst - 1].first = first;
	a->st[a->nst - 1].count = count;
	a->st[a->nst - 1].flags = flags;
	// samples under one that has finished fading in are invisible for good
	for (k = a->nst - 1; k > 0; k--)
		if (FadeIn (a, k, (float)disp) >= 1.0f)
		{
			memmove (&a->st[0], &a->st[k], (a->nst - k) * sizeof(a->st[0]));
			a->nst -= k;
			break;
		}
	// the new live sample
	a->st[a->nst].t0 = disp;
	a->st[a->nst].dur = seconds;
	a->st[a->nst].curve = curve;
	a->st[a->nst].pos = 0;
	a->nst++;
	if (!(seconds > 0))
	{
		a->st[0] = a->st[a->nst - 1];
		a->nst = 1;
	}
	while (a->nst > cap)
	{
		int		lo = 0;

		StackWeights (a, (float)disp, w);
		for (k = 1; k < a->nst - 1; k++)
			if (w[k] < w[lo])
				lo = k;
		memmove (&a->st[lo], &a->st[lo + 1], (a->nst - lo - 1) * sizeof(a->st[0]));
		a->nst--;
		cla_stats.drops++;
	}
}

/*
=============================================================================
Animation events: which events this observation fires, and when, as a pure function of the step just classified. Delays are
milliseconds after the display time of the new frame (servertime - 100, where its lerp starts), so the sound meets the pose:
- continue / joined forwards from A to B: the events in (A, B] (a loop wrap: both pieces), delay = (P - A) / (B - A) * k * 100 - (k - 1) * 100 for a
  step over k server frames (lost packets): an event more than 100 ms in the past is dropped, one less than that plays at once;
- hold, a step backwards: none;
- transition or reset to F: the events in (F - 1, F] inside F's state, delay (P - (F - 1)) * 100 (a reset: 0; its pose is F at once);
- a `free` state: the events of the next 100 ms of the state's own clock;
- RF2_8 (snap): delay 0.
=============================================================================
*/
static void CLA_Fire (cla_t *a, int ev, float delay)
{
	if (a->nfire >= CLA_MAX_FIRE)
	{
		cla_stats.events_full++;
		return;
	}
	a->fire[a->nfire].ev = (short)ev;
	a->fire[a->nfire].delay = delay < 0 ? 0 : delay;
	a->fire[a->nfire].when = delay;
	a->nfire++;
	cla_stats.events++;
}

static void CLA_Events (cla_t *a, const ranim_def_t *def, int disp, int frame_msec)
{
	const ranim_state_t	*st = a->state >= 0 ? &def->states[a->state] : NULL;
	int					i, w, f = a->frame;
	float				L = a->step_msec > 0 ? (float)a->step_msec : 100.0f;

	a->nfire = 0;
	if (!def->num_events)
		return;
	if (st && (st->flags & RANIM_FREE) && st->period > 0 && st->count > 1)
	{
		int		loop = (st->flags & RANIM_LOOP) != 0;
		float	span = (float)(loop ? st->count : st->count - 1);
		float	s0 = (disp - a->t_enter) * 0.001f, s1 = s0 + (float)frame_msec / 1000.0f;

		for (i = 0; i < def->num_events; i++)
		{
			float	P = def->events[i].pos, tc, t;
			int		steps = 0;

			if (P < st->first || P > st->first + span || (loop && P >= st->first + span))
				continue;
			tc = (P - st->first) / span * st->period;
			t = tc + (float)ceil ((s0 - tc) / st->period - 1e-6) * st->period;
			for (; t < s1 - 1e-6f && steps < CLA_MAX_EVENT_STEPS; t += st->period, steps++)
				if (t >= s0 - 1e-6f)
					CLA_Fire (a, i, a->snap ? 0 : (t - s0) * 1000.0f);
		}
		return;
	}
	if (a->cls == CLA_RESET || a->cls == CLA_TRANSITION)
	{
		for (i = 0; i < def->num_events; i++)
		{
			float	P = def->events[i].pos;

			if (P > f - 1 && P <= f && (!st || P >= st->first))
				CLA_Fire (a, i, (a->cls == CLA_RESET || a->snap) ? 0 : (P - (f - 1)) * L);
		}
		return;
	}
	if ((a->cls == CLA_CONTINUE || a->cls == CLA_JOINED) && a->step > 0)
	{
		float	A = (float)a->pframe, B = A + a->step;
		float	span = a->step_span > 0 ? (float)a->step_span : L;
		int		wraps = (a->cls == CLA_CONTINUE && st && (st->flags & RANIM_LOOP)) ? 2 : 1;

		for (i = 0; i < def->num_events; i++)
			for (w = 0; w < wraps; w++)
			{
				float	P = def->events[i].pos + (w ? st->count : 0), delay;

				if (wraps == 2 && (def->events[i].pos < st->first || def->events[i].pos >= st->first + st->count))
					break;		// a loop state fires only its own events (on either side of the loop point)
				if (!(P > A && P <= B))
					continue;
				delay = (P - A) / (B - A) * span - (span - L);
				if (delay < -L)
				{
					cla_stats.events_late++;
					continue;
				}
				CLA_Fire (a, i, a->snap ? 0 : delay);
			}
	}
}

// a hold while the step before it still blends (the game changes frames less often than the server sends snapshots): the step and
// its prediction go on, and nothing fires or starts on the hold
static int StepRuns (const cla_t *a, const cla_obs_t *o, int disp)
{
	return o->frame == a->frame && (a->cls == CLA_CONTINUE || a->cls == CLA_JOINED) && !o->snap && disp < a->step_time + a->step_msec;
}

void CLA_Observe (cla_t *a, const ranim_def_t *def, const cla_obs_t *o)
{
	int		fm = o->frame_msec > 0 ? o->frame_msec : 100;
	int		disp = o->servertime - fm;		// where the lerp towards this frame starts
	int		f = o->frame, p, sp, sf, i, gap;
	int		reset;
	int		d = 0;
	float	frozen_pos;
	short	frozen_first, frozen_count;
	int		frozen_flags;

	cla_stats.observed++;
	reset = !a->init || a->def != def || a->identity != o->identity || o->force_reset || o->serverframe <= a->serverframe
		|| o->servertime <= a->servertime;
	if (!reset)
	{
		a->fired = 0;
		a->caught_up = 0;
	}

	if (reset)
	{
		cla_t	fresh;

		cla_stats.resets++;
		CLA_Clear (&fresh);
		*a = fresh;
		a->init = 1;
		a->def = def;
		a->identity = o->identity;
		a->serverframe = o->serverframe;
		a->servertime = o->servertime;
		a->frame = a->pframe = f;
		a->state = a->pstate = CLA_StateOf (def, f);
		a->cls = CLA_RESET;
		a->nst = 1;
		a->gap = 0;
		a->snap = o->snap;
		a->step_time = disp;
		a->step_msec = fm;
		a->step_span = fm;
		a->change_time = o->servertime;
		a->t_enter = disp;
		for (i = 0; i < def->num_layers; i++)
			if (def->layers[i].control == RANIM_HOLD)
			{
				a->hold[i].w0 = 0;
				a->hold[i].target = InMask (def->layers[i].statemask, a->state);
				a->hold[i].t_change = disp;
			}
		cla_stats.by_class[CLA_RESET]++;
		CLA_Events (a, def, disp, fm);
		return;
	}

	p = a->frame;
	gap = o->serverframe - a->serverframe;
	if (gap >= 2)
		cla_stats.gaps++;
	if (StepRuns (a, o, disp))
	{
		a->serverframe = o->serverframe;
		a->servertime = o->servertime;
		a->nfire = 0;
		cla_stats.by_class[CLA_HOLD]++;
		return;
	}
	sp = a->state;
	sf = CLA_StateOf (def, f);
	a->gap = gap;

	// where the old live sample is displayed when the new lerp starts: what a transition fades away from
	frozen_pos = LivePos (a, (float)disp);
	if (sp >= 0)
	{
		frozen_first = def->states[sp].first;
		frozen_count = def->states[sp].count;
		frozen_flags = def->states[sp].flags & RANIM_LOOP;
	}
	else
	{
		frozen_first = (short)p;
		frozen_count = 1;
		frozen_flags = 0;
	}

	{
		const ranim_state_t	*st = sf >= 0 ? &def->states[sf] : NULL;
		int					free_new = st && (st->flags & RANIM_FREE);
		int					free_old = sp >= 0 && (def->states[sp].flags & RANIM_FREE);

		if (sp == sf && free_new)
			a->cls = CLA_FREE;
		else if (sp == sf)
		{
			d = f - p;
			if (st && (st->flags & RANIM_LOOP) && st->count > 1)
			{
				int		half = st->count / 2;

				d = (f - p) % st->count;
				while (d > half)
					d -= st->count;
				while (d <= -half && st->count > 1)
					d += st->count;
			}
			if (d == 0)
				a->cls = CLA_HOLD;
			else if (d >= -CLA_MAXSTEP && d <= CLA_MAXSTEP)
				a->cls = CLA_CONTINUE;
			else
				a->cls = CLA_TRANSITION;
		}
		else if (!free_new && !free_old && (f - p == 1 || p - f == 1))
		{
			d = f - p;
			a->cls = CLA_JOINED;
		}
		else
			a->cls = CLA_TRANSITION;
	}
	{
		int		prev_step_end = a->step_time + (a->step_msec > 0 ? a->step_msec : fm);
		int		prev_change = a->change_time;

		a->step = (a->cls == CLA_CONTINUE || a->cls == CLA_JOINED) ? d : 0;
		a->snap = o->snap;
		a->pframe = p;
		a->pstate = sp;
		a->frame = f;
		a->state = sf;
		a->serverframe = o->serverframe;
		a->servertime = o->servertime;
		a->step_time = disp;
		if (f != p)
		{
			int		end_time, span_end, span_chg, span;

			a->step_msec = CLA_StepMsec (o->servertime - prev_change, fm);
			a->change_time = o->servertime;
			end_time = disp + a->step_msec;
			span_end = end_time - prev_step_end;
			span_chg = o->servertime - prev_change;
			span = span_end < span_chg ? span_end : span_chg;
			if (span < a->step_msec)
				span = a->step_msec;
			a->step_span = span;
		}
		else
			a->step_span = a->step_msec > 0 ? a->step_msec : fm;
	}
	if (sf != sp)
		a->t_enter = disp;
	cla_stats.by_class[a->cls]++;

	// the sample stack
	if (a->cls == CLA_TRANSITION)
		PushTransition (a, def, sp, sf, disp, o->snap, frozen_pos, frozen_first, frozen_count, frozen_flags);

	// layers
	for (i = 0; i < def->num_layers; i++)
	{
		const ranim_layer_t	*L = &def->layers[i];

		if (L->control == RANIM_HOLD)
		{
			int		target = InMask (L->statemask, sf);

			if (target != a->hold[i].target)
			{
				a->hold[i].w0 = CLA_HoldWeight (a, i, (float)disp);		// the weight at the moment of the change, from the old target
				a->hold[i].target = target;
				a->hold[i].t_change = disp;
			}
		}
		else
		{
			int		fire = 0, allowed = (sf < 0) ? 0 : InMask (L->statemask, sf);

			DropExpired (a, i, disp);
			if (L->trigger == RANIM_ON_ENTER)
				fire = sf != sp && sf == L->enter_state && allowed;
			else if (L->trigger == RANIM_ON_FRAME)
			{
				int		listed = FrameListed (L, f);

				if (listed && allowed && (f != p || sf != sp))
					fire = 1;
				else if (listed && allowed && a->gap >= 2 && f == p && sp == sf)
				{
					// a lost packet may have hidden one change (4, [5 lost], 4 looks like a hold): one catch-up shot
					fire = 1;
					a->caught_up = 1;
					cla_stats.catchups++;
				}
			}
			if (fire)
			{
				StartInstance (a, i, disp, CLA_Hash3 (0, (unsigned)i, (unsigned)o->serverframe));
				a->fired |= 1u << i;
				cla_stats.triggers++;
			}
		}
	}
	CLA_Events (a, def, disp, fm);
}

void CLA_Evaluate (const cla_t *a, float T, ranim_req_t *req)
{
	const ranim_def_t	*def = a->def;
	float				acc_o[3] = {0, 0, 0}, acc_a[3] = {0, 0, 0};
	int					i, k;
	ranim_sample_t		*s;

	memset (req, 0, sizeof(*req));
	if (!a->init || !def)
		return;
	req->blendmode = def->blendmode;
	cla_stats.requests++;

	// the samples: the stack, oldest first, each with its weight (a transition without a declared fade is today's 0.1 s linear lerp from the frozen pose)
	{
		float	w[RANIM_MAX_SAMPLES + 1];
		int		n = a->nst > 0 ? a->nst : 1;

		if (a->nst > 0)
			StackWeights (a, T, w);
		else
			w[0] = 1.0f;
		for (k = 0; k < n && req->num_samples < RANIM_MAX_SAMPLES; k++)
		{
			if (!(w[k] > 0))
				continue;
			s = &req->samples[req->num_samples++];
			if (k == n - 1)
			{
				const ranim_state_t	*st = a->state >= 0 ? &def->states[a->state] : NULL;

				s->pos = LivePos (a, T);
				s->first = st ? st->first : (short)a->frame;
				s->count = st ? st->count : 1;
				s->flags = st ? (st->flags & RANIM_LOOP) : 0;
			}
			else
			{
				s->pos = a->st[k].pos;
				s->first = a->st[k].first;
				s->count = a->st[k].count;
				s->flags = a->st[k].flags;
			}
			s->weight = w[k];
		}
	}

	// rigid layers
	for (i = 0; i < def->num_layers; i++)
	{
		const ranim_layer_t	*L = &def->layers[i];

		if (L->payload != RANIM_RIGID)
			continue;
		if (L->control == RANIM_HOLD)
		{
			float	w = CLA_HoldWeight (a, i, T);

			if (w != 0)
				for (k = 0; k < 3; k++)
				{
					acc_o[k] += w * L->offset[k];
					acc_a[k] += w * L->angles[k];
				}
		}
		else
		{
			int		n;

			for (n = 0; n < a->shot[i].n; n++)
			{
				float	w = CLA_ShotWeight (L, (T - a->shot[i].t0[n]) * 0.001f), scale, r[3];
				unsigned h = a->shot[i].seed[n];
				int		main = 0;

				if (w <= 0)
					continue;
				r[0] = Rand11 (CLA_Hash3 (h, 1, 0));
				r[1] = Rand11 (CLA_Hash3 (h, 2, 0));
				r[2] = Rand11 (CLA_Hash3 (h, 3, 0));
				scale = 1.0f + L->jitter * r[0];
				for (k = 0; k < 3; k++)
					acc_o[k] += w * scale * L->offset[k];
				for (k = 1; k < 3; k++)
					if (fabs (L->angles[k]) > fabs (L->angles[main]))
						main = k;
				for (k = 0; k < 3; k++)
				{
					float	ang = L->angles[k];

					if (k == main)
						ang *= scale;
					else
						ang += L->jitter * r[k == 0 ? 0 : (k == 1 ? 1 : 2)] * (float)fabs (L->angles[main]) * (L->angles[main] != 0 ? 1 : 0);
					acc_a[k] += w * ang;
				}
			}
		}
	}
	for (k = 0; k < 3; k++)
	{
		req->offset[k] = acc_o[k];
		req->angles[k] = acc_a[k];
		if (acc_o[k] != 0 || acc_a[k] != 0)
			req->has_rigid = 1;
	}
}

void CLA_Describe (const cla_t *a, char *buf, int size)
{
	char	fired[128] = "";
	int		i;

	if (a->def)
		for (i = 0; i < a->def->num_layers; i++)
			if (a->fired & (1u << i))
			{
				if (fired[0])
					strncat (fired, ",", sizeof(fired) - strlen (fired) - 1);
				strncat (fired, a->def->layers[i].name, sizeof(fired) - strlen (fired) - 1);
			}
	_snprintf (buf, size, "class=%s state=%s frame=%i prev=%i gap=%i snap=%i stack=%i%s%s%s", CLA_ClassName (a->cls),
		a->def && a->state >= 0 ? a->def->states[a->state].name : "-", a->frame, a->pframe, a->gap, a->snap, a->nst,
		fired[0] ? " fired=" : "", fired, a->caught_up ? " (catch-up)" : "");
	if (size > 0)
		buf[size - 1] = 0;
}

/*
=============================================================================
prediction and the event queue.

CLA_Predict continues the frame line of the last observation: after a forward step (continue / joined, not snapped) inside a declared state it
runs on at step / gap frames per 100 ms, B (= pframe + step, unwrapped) being reached at disp + 100, so T (P) = disp + 100 + (P - B) * 100 / r,
the line CLA_Events uses for the step itself (lost packets included). A non-loop state ends the line at its last frame; a loop state wraps it and
gives its own events only. A free state's clock (t_enter, period) runs on whatever the class. Nothing else is predicted.
Only sound events are predicted and queued: an eject event is a picture, on the same clock as the pose it belongs to,
so it is taken from the observation alone (CL_AnimFireEvents) and never enters the queue.
=============================================================================
*/
static int Due (cla_due_t *out, int n, int max, int ev, float T)
{
	if (n >= max)
		return n;
	out[n].ev = (short)ev;
	out[n].T = T;
	return n + 1;
}

int CLA_Predict (const cla_t *a, const ranim_def_t *def, float t0, float t1, cla_due_t *out, int max)
{
	const ranim_state_t	*st;
	float				disp;
	int					i, n = 0;

	if (!a->init || a->def != def || !def->num_events || a->snap || a->state < 0 || !(t1 > t0))
		return 0;
	st = &def->states[a->state];
	disp = (float)a->step_time;
	if ((st->flags & RANIM_FREE) && st->period > 0 && st->count > 1)
	{
		int		loop = (st->flags & RANIM_LOOP) != 0;
		float	span = (float)(loop ? st->count : st->count - 1);
		float	lo = (t0 - a->t_enter) * 0.001f, hi = (t1 - a->t_enter) * 0.001f;

		for (i = 0; i < def->num_events; i++)
		{
			float	P = def->events[i].pos, tc, t;
			double	k;
			int		steps = 0;

			if (def->events[i].kind != RANIM_EV_SOUND)
				continue;
			if (P < st->first || P > st->first + span || (loop && P >= st->first + span))
				continue;
			tc = (P - st->first) / span * st->period;
			k = floor ((lo - tc) / st->period) + 1;
			if (k < 0)
				k = 0;
			for (t = tc + (float)k * st->period; t <= hi + 1e-6f && steps < CLA_MAX_EVENT_STEPS; t += st->period, steps++)
				if (t > lo + 1e-6f)
					n = Due (out, n, max, i, a->t_enter + t * 1000.0f);
		}
		return n;
	}
	if ((a->cls == CLA_CONTINUE || a->cls == CLA_JOINED) && a->step > 0)
	{
		float	L = a->step_msec > 0 ? (float)a->step_msec : 100.0f;
		float	span = a->step_span > 0 ? (float)a->step_span : L;
		float	r = (float)a->step * L / span;
		float	B = (float)(a->pframe + a->step);
		float	p0 = B + r * (t0 - disp - L) * (1.0f / L), p1 = B + r * (t1 - disp - L) * (1.0f / L);
		int		loop = (st->flags & RANIM_LOOP) && st->count > 1;
		float	last = (float)(st->first + st->count - 1);

		for (i = 0; i < def->num_events; i++)
		{
			float	P = def->events[i].pos;

			if (def->events[i].kind != RANIM_EV_SOUND)
				continue;
			if (P < st->first || (loop ? P >= st->first + st->count : P > last))
				continue;
			if (loop)
			{
				int		m = (int)floor ((p0 - P) / st->count) + 1;
				int		steps;

				for (steps = 0; steps < CLA_MAX_EVENT_STEPS; steps++)
				{
					float	U = P + (float)(m + steps) * st->count;

					if (U > p1 + 1e-5f)
						break;
					if (U > p0 + 1e-5f)
						n = Due (out, n, max, i, disp + L + (U - B) * L / r);
				}
			}
			else if (P > p0 + 1e-5f && P <= p1 + 1e-5f)
				n = Due (out, n, max, i, disp + L + (P - B) * L / r);
		}
	}
	return n;
}

void CLA_QueueClear (cla_evq_t *q)
{
	memset (q, 0, sizeof(*q));
}

static int QFind (const cla_evq_t *q, int ev, float T)
{
	int		i;

	for (i = 0; i < q->n; i++)
		if (q->e[i].ev == ev && fabs (q->e[i].T - T) <= 0.5f)
			return i;
	return -1;
}

static int InDue (const cla_due_t *d, int n, int ev, float T)
{
	int		i;

	for (i = 0; i < n; i++)
		if (d[i].ev == ev && fabs (d[i].T - T) <= 0.5f)
			return 1;
	return 0;
}

static void QRemove (cla_evq_t *q, int i)
{
	q->e[i] = q->e[q->n - 1];
	q->n--;
}

void CLA_QueueObserve (cla_evq_t *q, const cla_t *a, const ranim_def_t *def, float horizon, int *cancel, int *ncancel,
	cla_due_t *start, int *nobs, int *nstart, int maxstart)
{
	cla_due_t	pred[CLA_MAX_QUEUE];
	char		keep[CLA_MAX_QUEUE];
	int			np, i, k, n = 0;
	float		disp = (float)a->step_time;

	*ncancel = 0;
	if (q->def != def)
	{
		// another declaration (a weapon switch, a new model): nothing queued for the old one will happen
		for (i = 0; i < q->n; i++)
			if (!q->e[i].confirmed)
			{
				cancel[(*ncancel)++] = q->e[i].tag;
				cla_qstats.cancelled++;
			}
		q->n = 0;
		q->def = def;
	}
	memset (keep, 0, sizeof(keep));
	for (k = 0; k < a->nfire; k++)
	{
		float	T = disp + a->fire[k].when;

		if (def && def->events[a->fire[k].ev].kind != RANIM_EV_SOUND)
			continue;		// an eject event: the caller plays it from the observation
		i = QFind (q, a->fire[k].ev, T);
		if (i >= 0)
		{
			if (!q->e[i].confirmed)
				cla_qstats.confirmed++;
			q->e[i].confirmed = 1;
			keep[i] = 1;
		}
		else if (!InDue (start, n, a->fire[k].ev, T) && n < maxstart)
		{
			start[n].ev = a->fire[k].ev;
			start[n].T = T;
			n++;
			cla_qstats.observed++;
		}
	}
	*nobs = n;
	np = def ? CLA_Predict (a, def, disp, horizon, pred, CLA_MAX_QUEUE) : 0;
	for (k = 0; k < np; k++)
	{
		i = QFind (q, pred[k].ev, pred[k].T);
		if (i >= 0)
			keep[i] = 1;
		else if (!InDue (start, n, pred[k].ev, pred[k].T) && n < maxstart)
		{
			start[n++] = pred[k];
			cla_qstats.predicted++;
		}
	}
	*nstart = n;
	// what is queued and neither fired nor predicted will not happen
	for (i = q->n - 1; i >= 0; i--)
		if (!q->e[i].confirmed && !keep[i])
		{
			cancel[(*ncancel)++] = q->e[i].tag;
			cla_qstats.cancelled++;
			QRemove (q, i);
		}
}

int CLA_QueueExtend (cla_evq_t *q, const cla_t *a, const ranim_def_t *def, float horizon, cla_due_t *start, int maxstart)
{
	cla_due_t	pred[CLA_MAX_QUEUE];
	int			np, k, n = 0;

	if (q->def != def || !def)
		return 0;
	np = CLA_Predict (a, def, (float)a->step_time, horizon, pred, CLA_MAX_QUEUE);
	for (k = 0; k < np; k++)
		if (QFind (q, pred[k].ev, pred[k].T) < 0 && !InDue (start, n, pred[k].ev, pred[k].T) && n < maxstart)
		{
			start[n++] = pred[k];
			cla_qstats.predicted++;
		}
	return n;
}

void CLA_QueuePut (cla_evq_t *q, int ev, float T, int tag, int confirmed)
{
	if (q->n >= CLA_MAX_QUEUE)
	{
		cla_qstats.full++;
		return;
	}
	q->e[q->n].ev = (short)ev;
	q->e[q->n].T = T;
	q->e[q->n].tag = tag;
	q->e[q->n].confirmed = (char)confirmed;
	q->n++;
}

void CLA_QueuePrune (cla_evq_t *q, float before)
{
	int		i;

	for (i = q->n - 1; i >= 0; i--)
		if (q->e[i].T < before)
			QRemove (q, i);
}
