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
 * cl_animcore.h: the animation tracker's core.
 *
 * No engine dependency (only ranim.h): it takes the frame numbers the server sent, one observation per server frame, and the display clock,
 * and gives the request the renderer poses from. cl_anim.c connects it to the client (the view weapon).
 */
#ifndef CL_ANIMCORE_H
#define CL_ANIMCORE_H

#include "../../ref_gl/ranim.h"

#define CLA_MAX_FIRE	32		// events one observation can fire
#define CLA_MAXSTEP		2		// frames a step may advance and still be "the same animation continuing" (deathmatch draw / putaway: two per server frame)
#define CLA_STEP_MAX	100		// ms: the longest a step is blended over (a game's animation frame at 10 a second)

typedef enum
{
	CLA_NONE = 0,
	CLA_RESET,					// first sight, a new model, frame 0, time going backwards: one sample at the frame, nothing else
	CLA_HOLD,					// same state, same frame (a pause frame)
	CLA_CONTINUE,				// same state, the frame stepped by 1..CLA_MAXSTEP (or back), a loop wrap included
	CLA_JOINED,					// the frame stepped by one into the neighbouring state: no fade, the sample runs on
	CLA_FREE,					// the frame is in the same free-running state: the state clock runs on
	CLA_TRANSITION				// anything else
} cla_class_t;

// what the server said about the entity this frame
typedef struct
{
	int		serverframe;		// the server frame number (gaps = lost packets)
	int		servertime;			// ms; the display of this frame starts at servertime - frame_msec
	int		frame_msec;			// ms between two snapshots (100 at 10 a second; 0 defaults to 100)
	int		frame;				// the gun / entity frame
	int		snap;				// rdflags RDF_NOLERP: the server says: no lerp this step
	int		identity;			// a number that changes when the model or weapon changes (a change resets)
	int		force_reset;		// the frame-0 rule: just changed weapons
} cla_obs_t;

typedef struct
{
	int					init;
	const ranim_def_t	*def;
	int					identity;
	int					serverframe, servertime;
	int					frame, state;		// the last observed frame and its state (-1: no declared state)
	int					pframe, pstate;		// the one before
	int					cls;				// cla_class_t of the last observation
	int					gap;				// serverframe step of the last observation
	int					snap;
	int					step;				// signed frame step of a CONTINUE / JOINED (loops: shortest way round)
	int					step_time;			// ms: where the lerp of the last step starts (its servertime - frame_msec)
	int					step_msec;			// ms the last step is blended over (CLA_StepMsec)
	int					step_span;			// ms elapsed across the last step (handles both 10 Hz gaps and 40 Hz holds)
	int					change_time;		// the servertime of the last change of frame (or of the reset)
	int					t_enter;			// ms: where the current state was entered (the free clock's zero)
	// the sample stack: [nst - 1] is the live sample (its position is computed from the state and the clock), the ones below are frozen positions fading
	// out under the newer ones. The weight of sample k is fade_k * prod (1 - fade_j, j newer than k); the bottom one has no fade-in of its own.
	int					nst;
	struct
	{
		float		pos;				// frozen samples: the position (the live sample's is computed)
		short		first, count;
		int			flags;
		int			t0;					// ms: where the fade-in starts
		float		dur;				// seconds the fade-in lasts (0: at once)
		int			curve;
	}					st[RANIM_MAX_SAMPLES + 1];
	// layers
	struct { float w0; int target; int t_change; }	hold[RANIM_MAX_LAYERS];
	struct { int n; int t0[RANIM_MAX_INST]; unsigned seed[RANIM_MAX_INST]; }	shot[RANIM_MAX_LAYERS];
	unsigned			fired;				// layers (bit per layer) that started an instance at the last observation
	int					caught_up;			// 1: one of them was a lost-shot catch-up
	// the animation events this observation fires, each with its delay after the display time of the new frame (servertime - 100)
	int					nfire;
	struct { short ev; float delay, when; }	fire[CLA_MAX_FIRE];	// when: the delay before the clamp at 0 (the event's own time)
} cla_t;

typedef struct
{
	int		observed, by_class[7];
	int		gaps, triggers, catchups, requests, resets;
	int		fades, drops;		// transitions that started a fade; samples dropped for lack of room (a transition came faster than the fades could finish)
	int		events, events_late, events_full;	// events fired; dropped as more than 100 ms past (lost packets); dropped for lack of room in one observation
} cla_stats_t;

extern cla_stats_t	cla_stats;

void		CLA_Clear (cla_t *a);
void		CLA_Observe (cla_t *a, const ranim_def_t *def, const cla_obs_t *o);
void		CLA_Evaluate (const cla_t *a, float T, ranim_req_t *req);		// T: the display clock in ms (servertime - (1 - lerpfrac) * 100)
int			CLA_StateOf (const ranim_def_t *def, int frame);
void		CLA_BlendFor (const ranim_def_t *def, int from, int to, float *seconds, int *curve);	// the fade of a transition from state `from` to `to`
const char	*CLA_ClassName (int cls);
// one line: "class=transition state=fire frame=5 prev=33 gap=1 snap=0 fired=judder" (what cl_animdebug prints)
void		CLA_Describe (const cla_t *a, char *buf, int size);
// the weight of a hold layer / one instance of a shot layer (exposed for the tests)
float		CLA_HoldWeight (const cla_t *a, int layer, float T);
float		CLA_ShotWeight (const ranim_layer_t *L, float seconds);
unsigned	CLA_Hash3 (unsigned a, unsigned b, unsigned c);
// the time a step is blended over: `since` (ms since the change of frame before it), at least one snapshot interval, at most CLA_STEP_MAX
int			CLA_StepMsec (int since, int frame_msec);
// how far a step made `ago` ms before the newest snapshot has blended, 0..1, at the display clock lerpfrac (of that snapshot's interval):
// it runs from servertime - frame_msec to servertime - frame_msec + step_msec. A step from the future (a clock set back) has ended.
float		CLA_StepFrac (int ago, float lerpfrac, int frame_msec, int step_msec);

/*
view-weapon events on time. CLA_Predict: the events the tracker expects in (t0, t1] (client ms) if the game goes on as the last
observation says (a forward step inside a declared state, or a free state's clock); none after a transition, reset, hold, backwards or snapped
step. The queue holds every started event with its client time T; at each observation it is reconciled with what is known then.
*/
#define CLA_MAX_QUEUE	64

typedef struct { short ev; float T; } cla_due_t;

typedef struct
{
	int					n;
	const ranim_def_t	*def;				// the declaration the queued events belong to (another one cancels them all)
	struct { short ev; char confirmed; float T; int tag; }	e[CLA_MAX_QUEUE];
} cla_evq_t;

typedef struct
{
	int		predicted, observed, cancelled, confirmed, full;
} cla_qstats_t;

extern cla_qstats_t	cla_qstats;

int			CLA_Predict (const cla_t *a, const ranim_def_t *def, float t0, float t1, cla_due_t *out, int max);
void		CLA_QueueClear (cla_evq_t *q);
// after CLA_Observe: tags of queued, unconfirmed events that are neither fired nor predicted (removed from the queue: the caller cancels their
// sounds) and the events to start now, observed ones first (*nobs of them, a late batch), then predicted ones up to the horizon
void		CLA_QueueObserve (cla_evq_t *q, const cla_t *a, const ranim_def_t *def, float horizon, int *cancel, int *ncancel,
				cla_due_t *start, int *nobs, int *nstart, int maxstart);
// between observations: predicted events that came inside the horizon and are not queued yet
int			CLA_QueueExtend (cla_evq_t *q, const cla_t *a, const ranim_def_t *def, float horizon, cla_due_t *start, int maxstart);
void		CLA_QueuePut (cla_evq_t *q, int ev, float T, int tag, int confirmed);
void		CLA_QueuePrune (cla_evq_t *q, float before);

#endif
