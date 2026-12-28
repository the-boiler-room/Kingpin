/*
 * anim_test.c: offline test of the animation layer (design doc section 13): the sidecar parser (gl_rmanim.c) and the tracker core
 * (cl_animcore.c). No game, no window, no GL: gl_rmanim.c is linked with a stub for the import table, the tracker takes synthetic frame
 * streams.
 *
 * Build and run:  build-opt.cmd animtest        (opt.mak target; writes build-opt\animtest\anim_test.exe)
 *                 build-opt\animtest\anim_test.exe
 *
 * What it checks (a failure prints the case and the numbers; the exit code is the number of failures):
 *   parser   the Tommy gun sidecar of 13.6.1, errors (one line each), range lines ignored, files that declare nothing, `use`, hashes, blend lookup
 *   tracker  classification of recorded and synthetic streams: Tommy gun fire (first frame 5), lost packets (a shot, the release), RF2_8, deathmatch
 *            draw steps, pause frames, loop wrap, backwards ranges, joined states, resets
 *   request  samples sum to 1, positions inside the model, no NaN, the rigid offset equals an independently coded analytic curve, same input twice
 *            gives the same bytes, a random stream with a lost packet at every position
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include "gl_local.h"
#include "gl_rmodel.h"
#include "../../src/engine/client/cl_animcore.h"

refimport_t	ri;

static int	g_fail, g_checks;

#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf ("FAIL line %d: %s: ", __LINE__, #cond); printf (__VA_ARGS__); printf ("\n"); } } while (0)

static const char tommy_text[] =
	"# Tommy gun, Weapon_Generic (ent, 3, 29, 40, 46)\n"
	"state draw    0  4\n"
	"state fire    4  2  free 0.1\n"
	"state reload  6  24\n"
	"state idle    30 11 loop\n"
	"state putaway 41 6\n"
	"blend idle fire 0.05\n"
	"blend fire idle 0.25 smooth\n"
	"layer settle rigid offset -1 0 0                    hold fire in 0.08 out 0.30 smooth\n"
	"layer judder rigid offset -0.12 0 0.03 angles -0.35 0 0   shot frame 4 5 in 0.015 out 0.085 jitter 0.35 while fire\n";

static ranim_def_t *Parse (const char *text, int nframes, char *msg, int msgsize)
{
	return RM_AnimParse (text, nframes, NULL, NULL, NULL, msg, msgsize);
}

static int use_calls;
static int UseCb (void *ctx, const char *path, char *buf, int size)
{
	use_calls++;
	if (!strcmp (path, "tomgun.frames"))
	{
		int		n = (int)strlen (tommy_text);

		if (n > size)
			return -1;
		memcpy (buf, tommy_text, n);
		return n;
	}
	return -1;
}

//=============================================================================
// parser

static void TestParser (void)
{
	char		msg[200];
	ranim_def_t	*d, *d2;
	float		sec;
	int			curve, i;

	d = Parse (tommy_text, 47, msg, sizeof(msg));
	CHECK (d != NULL, "tommy sidecar: %s", msg);
	if (!d)
		return;
	CHECK (d->num_states == 5 && d->num_blends == 2 && d->num_layers == 2, "counts %d %d %d", d->num_states, d->num_blends, d->num_layers);
	CHECK (!strcmp (d->states[1].name, "fire") && d->states[1].first == 4 && d->states[1].count == 2 && (d->states[1].flags & RANIM_FREE) && fabs (d->states[1].period - 0.1) < 1e-6, "fire state");
	CHECK ((d->states[3].flags & RANIM_LOOP) && d->states[3].first == 30 && d->states[3].count == 11, "idle state");
	CHECK (d->layers[0].control == RANIM_HOLD && (d->layers[0].statemask[0] & 2) && fabs (d->layers[0].offset[0] + 1) < 1e-6 && d->layers[0].curve == RANIM_SMOOTH, "settle layer");
	CHECK (d->layers[1].control == RANIM_SHOT && d->layers[1].trigger == RANIM_ON_FRAME && d->layers[1].num_frames == 2 && d->layers[1].frames[0] == 4 && d->layers[1].frames[1] == 5
		&& fabs (d->layers[1].jitter - 0.35) < 1e-6 && d->layers[1].max_instances == 4 && (d->layers[1].statemask[0] == 2), "judder layer");
	RM_AnimBlend (d, 3, 1, &sec, &curve);
	CHECK (fabs (sec - 0.05) < 1e-6 && curve == RANIM_LINEAR, "blend idle->fire %g", sec);
	RM_AnimBlend (d, 1, 3, &sec, &curve);
	CHECK (fabs (sec - 0.25) < 1e-6 && curve == RANIM_SMOOTH, "blend fire->idle %g", sec);
	RM_AnimBlend (d, 0, 2, &sec, &curve);
	CHECK (fabs (sec - 0.1) < 1e-6 && curve == RANIM_LINEAR, "default blend %g", sec);

	// a part of the set uses the table through `use`: same hash; its own range lines are ignored
	d2 = RM_AnimParse ("use tomgun.frames\nrange 0 4 draw 0 0.3\nrange 4 2 fire 0 0.1\n", 47, NULL, UseCb, NULL, msg, sizeof(msg));
	CHECK (d2 != NULL && use_calls == 1, "use: %s", msg);
	CHECK (d2 && d2->hash == d->hash && d2->num_states == 5, "hash through use %08x %08x", d2 ? d2->hash : 0, d->hash);
	free (d2);
	// the same text with a comment and ';' separators
	d2 = Parse ("state draw 0 4;state fire 4 2 free 0.1 # c\nstate reload 6 24;state idle 30 11 loop;state putaway 41 6\nblend idle fire 0.05;blend fire idle 0.25 smooth\n"
		"layer settle rigid offset -1 0 0 hold fire in 0.08 out 0.30 smooth\n"
		"layer judder rigid offset -0.12 0 0.03 angles -0.35 0 0 shot frame 4 5 in 0.015 out 0.085 jitter 0.35 while fire\n", 47, msg, sizeof(msg));
	CHECK (d2 && d2->hash == d->hash, "hash of the same table in other layout");
	free (d2);
	// another table: another hash
	d2 = Parse ("state draw 0 4\n", 47, msg, sizeof(msg));
	CHECK (d2 && d2->hash != d->hash, "hash differs");
	free (d2);
	free (d);

	// declares nothing: only range lines, comments, nothing
	CHECK (Parse ("range 0 4 draw 0 0.3\n# nothing\n", 47, msg, sizeof(msg)) == NULL && !msg[0], "range-only file declares nothing: '%s'", msg);
	CHECK (Parse ("", 47, msg, sizeof(msg)) == NULL && !msg[0], "empty file");

	// errors: NULL and one line
	{
		static const struct { const char *text; const char *want; } bad[] = {
			{ "state a 0 4\nstate a 4 2\n", "twice" },
			{ "state a 0 4\nstate b 3 2\n", "overlaps" },
			{ "state a 0 60\n", "do not fit" },
			{ "state a -1 4\n", "do not fit" },
			{ "state a 0 4 spin\n", "unexpected" },
			{ "state a 0 4 free 0\n", "free needs" },
			{ "frobnicate\n", "unknown keyword" },
			{ "blend a b 0.1\n", "unknown state" },
			{ "state a 0 4\nblend a * 11\n", "not a time" },
			{ "state a 0 4\nlayer l rigid offset 1 0 0 hold nope\n", "unknown state" },
			{ "state a 0 4\nlayer l rigid offset 1 0 0 hold a in\n", "in needs" },
			{ "state a 0 4\nlayer l rigid offset 100 0 0 hold a\n", "not a valid offset" },
			{ "state a 0 4\nlayer l add clip hold a\n", "not supported" },
			{ "state a 0 4\nlayer l rigid offset 1 0 0 shot muzzleflash\n", "not supported" },
			{ "state a 0 4\nlayer l rigid offset 1 0 0 shot frame 99\n", "outside the model" },
			{ "state a 0 4\nlayer l rigid offset 1 0 0 shot enter zz\n", "known state" },
			{ "state a 0 4\nlayer l rigid shot frame 1 in 0 out 0\n", "above 0" },
			{ "states auto\n", "frame names" },
			{ "states auto sideways\n", "expected" },
			{ "use nothere.frames\n", "use is not available" },
			{ "blendmode sideways\n", "blendmode" },
		};

		for (i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); i++)
		{
			d = Parse (bad[i].text, 47, msg, sizeof(msg));
			CHECK (d == NULL && strstr (msg, bad[i].want), "bad file %d: expected '%s', got '%s'", i, bad[i].want, msg);
			if (d)
				free (d);
		}
	}
	// limits
	{
		char	big[16384];
		int		n = 0;

		for (i = 0; i < RANIM_MAX_STATES; i++)
			n += sprintf (big + n, "state s%d %d 1\n", i, i);
		CHECK (Parse (big, 200, msg, sizeof(msg)) != NULL, "%d states are fine: %s", RANIM_MAX_STATES, msg);
		n += sprintf (big + n, "state s%d %d 1\n", i, i);
		CHECK (Parse (big, 200, msg, sizeof(msg)) == NULL && strstr (msg, "more than 128 states"), "129 states: %s", msg);
		n = sprintf (big, "state a 0 4\n");
		for (i = 0; i < 17; i++)
			n += sprintf (big + n, "layer l%d rigid offset 1 0 0 hold a\n", i);
		CHECK (Parse (big, 100, msg, sizeof(msg)) == NULL && strstr (msg, "more than 16 layers"), "17 layers: %s", msg);
	}
}

//=============================================================================
// tracker

static cla_t	A;
static int		g_sf;

// one server frame: serverframe sf (time sf * 100), the frame, flags
static void Obs (const ranim_def_t *d, int sf, int frame, int snap, int reset)
{
	cla_obs_t	o;

	memset (&o, 0, sizeof(o));
	o.serverframe = sf;
	o.servertime = sf * 100;
	o.frame_msec = 100;
	o.frame = frame;
	o.snap = snap;
	o.identity = 1;
	o.force_reset = reset;
	g_sf = sf;
	CLA_Observe (&A, d, &o);
}

static float Weights (const ranim_req_t *r)
{
	float	s = 0;
	int		i;

	for (i = 0; i < r->num_samples; i++)
		s += r->samples[i].weight;
	return s;
}

// an independent calculation of the Tommy gun's rigid offset x at the display time T for the fire stream of TestTommy: `settle` (hold fire in 0.08 out 0.30,
// smooth) and `judder` (shot, in 0.015 out 0.085, jitter 0.35, linear) at the given start times with their seeds
static float SmoothStep (float x) { x = x < 0 ? 0 : (x > 1 ? 1 : x); return x * x * (3 - 2 * x); }

static void TestTommy (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse (tommy_text, 47, msg, sizeof(msg));
	ranim_req_t	r;
	static const int stream[] = { 33, 34, 35, 5, 4, 5, 4, 30, 31, 32 };		// the Tommy gun's frames, first fire frame 5 (13.1)
	static const int want_cls[] = { CLA_RESET, CLA_CONTINUE, CLA_CONTINUE, CLA_TRANSITION, CLA_FREE, CLA_FREE, CLA_FREE, CLA_TRANSITION, CLA_CONTINUE, CLA_CONTINUE };
	int			i, n = sizeof(stream) / sizeof(stream[0]);
	int			t_fire = 103;												// server frame of the first fire frame

	CHECK (d != NULL, "%s", msg);
	if (!d)
		return;
	CLA_Clear (&A);
	for (i = 0; i < n; i++)
	{
		Obs (d, 100 + i, stream[i], 0, 0);
		CHECK (A.cls == want_cls[i], "frame %d (sf %d): class %s, wanted %s", stream[i], 100 + i, CLA_ClassName (A.cls), CLA_ClassName (want_cls[i]));
		if (i >= 3 && i <= 6)
			CHECK (A.fired == 2, "sf %d: fired mask %u (judder is layer 1)", 100 + i, A.fired);
		else
			CHECK (A.fired == 0, "sf %d: fired mask %u", 100 + i, A.fired);
		// analytic rigid x at five instants of this server frame, while the stream has been observed up to here
		{
			static const float us[5] = { 0, 0.25, 0.5, 0.75, 1 };
			int		k;

			for (k = 0; k < 5; k++)
			{
				float	T = (100 + i - 1) * 100.0f + us[k] * 100.0f, want = 0, w, sec;
				int		j, tstart = (t_fire - 1) * 100;				// settle: target 1 at the display time of server frame t_fire, back to 0 at the one of the release (sf 107)
				int		trel = (100 + 7 - 1) * 100;

				CLA_Evaluate (&A, T, &r);
				CHECK (fabs (Weights (&r) - 1) < 1e-5 && r.num_samples >= 1 && r.num_samples <= 3, "weights %g samples %d", Weights (&r), r.num_samples);
				if (T >= tstart)
				{
					// hold weight (only the stages that have happened by this observation: the release is known from sf 107 on)
					if (100 + i >= 107 && T >= trel)
					{
						float	w1 = SmoothStep ((trel - tstart) * 0.001f / 0.08f);		// weight when released (the stream is at 1 by then)
						float	s = SmoothStep ((T - trel) * 0.001f / 0.30f);

						w = w1 + (0 - w1) * s;
					}
					else
						w = SmoothStep ((T - tstart) * 0.001f / 0.08f);
					want += w * -1.0f;
				}
				// the judder instances: sf 103..106 (frames 5, 4, 5, 4), each in 0.015 out 0.085, scale from the hash of (0, 1, sf)
				for (j = 0; j < 4; j++)
				{
					int		sfj = t_fire + j;

					if (100 + i < sfj)
						continue;
					sec = (T - (sfj - 1) * 100.0f) * 0.001f;
					if (sec < 0)
						continue;
					w = sec < 0.015f ? sec / 0.015f : (sec < 0.1f ? 1 - (sec - 0.015f) / 0.085f : 0);
					if (w > 0)
					{
						unsigned	h = CLA_Hash3 (0, 1, sfj);
						float		r1 = (float)(CLA_Hash3 (h, 1, 0) & 0xFFFFFF) * (2.0f / 16777215.0f) - 1.0f;

						want += w * (1 + 0.35f * r1) * -0.12f;
					}
				}
				CHECK (fabs (r.offset[0] - want) < 2e-4, "sf %d u %.2f: offset x %g, analytic %g", 100 + i, us[k], r.offset[0], want);
			}
		}
	}
	// the fire state is free: the live position runs 4 -> 5 inside each server frame, at the right instants
	Obs (d, 200, 33, 0, 1);
	Obs (d, 201, 5, 0, 0);
	CLA_Evaluate (&A, 201 * 100 - 100 + 25, &r);			// halfway through the declared 0.05 s fade (blend idle fire 0.05): frozen idle sample 0.5, live fire sample 0.5
	CHECK (r.num_samples == 2 && fabs (r.samples[0].weight - 0.5) < 1e-5 && fabs (r.samples[0].pos - 33) < 1e-5, "transition samples %d %g", r.num_samples, r.samples[0].pos);
	CHECK (fabs (r.samples[1].pos - 4.25) < 1e-4 && r.samples[1].first == 4 && r.samples[1].count == 2, "live free sample %g", r.samples[1].pos);
	CLA_Evaluate (&A, 201 * 100 - 100 + 50, &r);			// the fade is over: the idle pose has no weight any more
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 4.5) < 1e-4, "fade over: %d samples, pos %g", r.num_samples, r.samples[0].pos);
	Obs (d, 202, 4, 0, 0);
	CLA_Evaluate (&A, 202 * 100 - 100 + 100, &r);	// end of the interval: one sample, 4 + 1.0 wraps to the start of the next cycle
	CHECK (r.num_samples == 1, "end of interval samples %d", r.num_samples);
	free (d);
}

static void TestLostPackets (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse (tommy_text, 47, msg, sizeof(msg));

	CHECK (d != NULL, "%s", msg);
	if (!d)
		return;
	// a shot lost in the middle of the fire: 5, 4, [5 lost], 4: one catch-up kick
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 101, 5, 0, 0);
	CHECK (A.fired == 2 && !A.caught_up, "first shot");
	Obs (d, 102, 4, 0, 0);
	Obs (d, 104, 4, 0, 0);
	CHECK (A.gap == 2 && A.cls == CLA_FREE && A.fired == 2 && A.caught_up, "catch-up: gap %d class %s fired %u caught %d", A.gap, CLA_ClassName (A.cls), A.fired, A.caught_up);
	// the same gap while idling: no kick (frame not in the layer's list)
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 102, 35, 0, 0);
	CHECK (A.fired == 0 && !A.caught_up, "idle gap");
	// the release lost: 5, 4, 5, [30 lost], 31: fire -> idle seen one frame late, no kick, hold target off
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 101, 5, 0, 0);
	Obs (d, 102, 4, 0, 0);
	Obs (d, 103, 5, 0, 0);
	Obs (d, 105, 31, 0, 0);
	CHECK (A.cls == CLA_TRANSITION && A.fired == 0 && A.hold[0].target == 0, "release lost: %s", CLA_ClassName (A.cls));
	// an empty gun that sits on frame 5: the state holds (free), no change, no kick, the hold layer stays on
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 101, 5, 0, 0);
	Obs (d, 102, 5, 0, 0);
	Obs (d, 103, 5, 0, 0);
	CHECK (A.cls == CLA_FREE && A.fired == 0 && A.hold[0].target == 1, "empty gun: %s fired %u", CLA_ClassName (A.cls), A.fired);
	free (d);
}

static void TestClasses (void)
{
	char		msg[200];
	ranim_def_t	*d;
	ranim_req_t	r;

	d = Parse (tommy_text, 47, msg, sizeof(msg));
	if (!d)
	{
		CHECK (0, "%s", msg);
		return;
	}
	// deathmatch draw: two frames per server frame; frame 0 resets
	CLA_Clear (&A);
	Obs (d, 10, 0, 0, 1);
	CHECK (A.cls == CLA_RESET && A.frame == 0, "frame 0 resets");
	Obs (d, 11, 2, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && A.step == 2, "draw double step %s %d", CLA_ClassName (A.cls), A.step);
	CLA_Evaluate (&A, 11 * 100 - 100 + 50, &r);
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 1.0) < 1e-5, "draw halfway pos %g", r.samples[0].pos);
	Obs (d, 12, 3, 0, 0);
	// a pause frame: held
	CLA_Clear (&A);
	Obs (d, 10, 35, 0, 0);
	Obs (d, 11, 35, 0, 0);
	CHECK (A.cls == CLA_HOLD, "pause frame %s", CLA_ClassName (A.cls));
	CLA_Evaluate (&A, 1050, &r);
	CHECK (r.num_samples == 1 && r.samples[0].pos == 35, "hold pos");
	// the idle loop wraps 40 -> 30: a neighbour step through the loop point, the position runs on to 41 and wraps
	CLA_Clear (&A);
	Obs (d, 10, 39, 0, 0);
	Obs (d, 11, 40, 0, 0);
	Obs (d, 12, 30, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && A.step == 1, "loop wrap %s step %d", CLA_ClassName (A.cls), A.step);
	CLA_Evaluate (&A, 12 * 100 - 100 + 50, &r);
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 40.5) < 1e-4 && (r.samples[0].flags & RANIM_LOOP) && r.samples[0].count == 11, "loop pos %g", r.samples[0].pos);
	CLA_Evaluate (&A, 12 * 100, &r);
	CHECK (fabs (r.samples[0].pos - 30) < 1e-4, "loop end pos %g", r.samples[0].pos);
	// a backwards loop step 30 -> 40
	CLA_Clear (&A);
	Obs (d, 10, 31, 0, 0);
	Obs (d, 11, 30, 0, 0);
	Obs (d, 12, 40, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && A.step == -1, "backwards wrap %s step %d", CLA_ClassName (A.cls), A.step);
	CLA_Evaluate (&A, 12 * 100 - 100 + 50, &r);
	CHECK (fabs (r.samples[0].pos - 40.5) < 1e-4, "backwards wrap pos %g (30 - 0.5 wraps to 40.5)", r.samples[0].pos);
	// backwards inside a plain state (a reversed range)
	CLA_Clear (&A);
	Obs (d, 10, 20, 0, 0);
	Obs (d, 11, 19, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && A.step == -1, "backwards %s", CLA_ClassName (A.cls));
	CLA_Evaluate (&A, 11 * 100 - 100 + 25, &r);
	CHECK (fabs (r.samples[0].pos - 19.75) < 1e-4, "backwards pos %g", r.samples[0].pos);
	// joined states: reload end 29 -> idle 30
	CLA_Clear (&A);
	Obs (d, 10, 28, 0, 0);
	Obs (d, 11, 29, 0, 0);
	Obs (d, 12, 30, 0, 0);
	CHECK (A.cls == CLA_JOINED, "joined %s", CLA_ClassName (A.cls));
	CLA_Evaluate (&A, 12 * 100 - 100 + 50, &r);
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 29.5) < 1e-4, "joined pos %g", r.samples[0].pos);
	// a jump inside a state is a transition (reload interrupted, fire -> reload start 5 -> 6 is joined? no: free state, so a transition)
	CLA_Clear (&A);
	Obs (d, 10, 5, 0, 0);
	Obs (d, 11, 6, 0, 0);
	CHECK (A.cls == CLA_TRANSITION, "free -> neighbour is a transition: %s", CLA_ClassName (A.cls));
	// RF2_8: no lerp this step, one sample at the frame
	CLA_Clear (&A);
	Obs (d, 10, 10, 0, 0);
	Obs (d, 11, 12, 1, 0);
	CLA_Evaluate (&A, 11 * 100 - 100 + 30, &r);
	CHECK (A.snap && A.cls == CLA_CONTINUE && r.num_samples == 1 && r.samples[0].pos == 12, "snap pos %g", r.samples[0].pos);
	Obs (d, 12, 30, 1, 0);
	CLA_Evaluate (&A, 12 * 100 - 100 + 30, &r);
	CHECK (A.cls == CLA_TRANSITION && r.num_samples == 1 && r.samples[0].pos == 30, "snap transition: one sample (%d)", r.num_samples);
	// a new model resets, time going backwards resets
	CLA_Clear (&A);
	Obs (d, 10, 35, 0, 0);
	A.identity = 99;
	Obs (d, 11, 36, 0, 0);
	CHECK (A.cls == CLA_RESET, "identity change resets");
	Obs (d, 5, 36, 0, 0);
	CHECK (A.cls == CLA_RESET, "time backwards resets");
	// a frame in no state: neighbours continue, otherwise a transition
	free (d);
	d = Parse ("state a 10 5\n", 47, msg, sizeof(msg));
	CLA_Clear (&A);
	Obs (d, 10, 30, 0, 0);
	Obs (d, 11, 31, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && A.state == -1, "anonymous continue %s", CLA_ClassName (A.cls));
	Obs (d, 12, 20, 0, 0);
	CHECK (A.cls == CLA_TRANSITION, "anonymous jump %s", CLA_ClassName (A.cls));
	free (d);
}

// requests from generated streams: invariants, determinism, a lost packet at every position
static unsigned g_seed = 12345;
static unsigned Rnd (void) { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }

static void TestStreams (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse (tommy_text, 47, msg, sizeof(msg));
	int			drop, trials = 0;

	if (!d)
	{
		CHECK (0, "%s", msg);
		return;
	}
	for (drop = -1; drop < 60; drop++)
	{
		int		pass;
		static unsigned char	first[400 * sizeof(ranim_req_t)];
		int		nbytes = 0;

		for (pass = 0; pass < 2; pass++)
		{
			int		frame = 33, sf = 100, i, nb = 0;

			g_seed = 777;
			CLA_Clear (&A);
			for (i = 0; i < 60; i++)
			{
				int		k;

				// a plausible Tommy gun session: idle, fire, release, reload
				if (i < 8)
					frame = 30 + (i + 3) % 11;
				else if (i < 24)
					frame = (i & 1) ? 4 : 5;
				else if (i < 26)
					frame = i == 24 ? 30 : 31;
				else if (i < 50)
					frame = 6 + (i - 26);
				else
					frame = 30 + (i - 50) % 11;
				sf++;
				if (i == drop)
					continue;			// a lost packet: nothing observed, the serverframe jumps
				Obs (d, sf, frame, (Rnd () & 63) == 0, 0);
				for (k = 0; k < 6; k++)
				{
					ranim_req_t		r;
					float			T = (sf - 1) * 100.0f + k * 20.0f;
					int				j;

					CLA_Evaluate (&A, T, &r);
					trials++;
					CHECK (fabs (Weights (&r) - 1) < 1e-5, "stream: weights %g", Weights (&r));
					CHECK (r.num_samples >= 1 && r.num_samples <= 3, "stream: samples %d", r.num_samples);
					for (j = 0; j < r.num_samples; j++)
					{
						CHECK (r.samples[j].pos == r.samples[j].pos && r.samples[j].pos >= 0 && r.samples[j].pos <= 47, "stream: pos %g", r.samples[j].pos);
						CHECK (r.samples[j].weight >= 0 && r.samples[j].weight <= 1, "stream: weight %g", r.samples[j].weight);
					}
					CHECK (fabs (r.offset[0]) < 2.0 && fabs (r.angles[0]) < 1.0 && r.offset[0] == r.offset[0] && r.angles[0] == r.angles[0], "stream: offset %g angle %g", r.offset[0], r.angles[0]);
					if (pass == 0 && (nb + 1) * (int)sizeof(r) <= (int)sizeof(first))
						memcpy (first + nb++ * sizeof(r), &r, sizeof(r));
					else if (pass == 1 && (nb + 1) * (int)sizeof(r) <= (int)sizeof(first))
						CHECK (!memcmp (first + nb++ * sizeof(r), &r, sizeof(r)), "stream: two runs differ at %d", i);
				}
			}
			nbytes = nb;
		}
		(void)nbytes;
	}
	printf ("  %d requests from 61 streams (a lost packet at every position, and none)\n", trials);
	free (d);
}

// what a request means to a vertex model: up to three frames and their weights (the streams the shader blends)
static void TestFrames (void)
{
	rmodel_t		rm;
	ranim_req_t		rq;
	int				f[3], n, drops;
	float			w[3];

	memset (&rm, 0, sizeof(rm));
	rm.num_frames = 47;
	memset (&rq, 0, sizeof(rq));

	// one sample between two neighbours: the legacy (frame, oldframe, backlerp) of a lerp from 4 to 5 at u = 0.3
	rq.num_samples = 1;
	rq.samples[0].pos = 4.3f; rq.samples[0].first = 4; rq.samples[0].count = 2; rq.samples[0].weight = 1;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 2 && f[0] == 5 && f[1] == 4 && fabs (w[1] - 0.7) < 1e-5 && fabs (w[0] + w[1] - 1) < 1e-6, "continue: %d frames %d %d, old weight %g", n, f[0], f[1], w[1]);
	// a whole frame: one frame, no lerp
	rq.samples[0].pos = 33.0f;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 1 && f[0] == 33 && w[0] == 1, "whole frame: %d %d %g", n, f[0], w[0]);
	// a loop: the successor of the last frame is the first
	rq.samples[0].pos = 40.25f; rq.samples[0].first = 30; rq.samples[0].count = 11; rq.samples[0].flags = RANIM_LOOP;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 2 && f[0] == 30 && f[1] == 40 && fabs (w[1] - 0.75) < 1e-5, "loop wrap: %d %d %g", f[0], f[1], w[1]);
	// no loop flag: the next frame number
	rq.samples[0].flags = 0;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 2 && f[0] == 41 && f[1] == 40, "no loop: %d %d", f[0], f[1]);
	// a transition: two whole frames, the older one second
	rq.num_samples = 2;
	rq.samples[0].pos = 33.0f; rq.samples[0].weight = 0.4f; rq.samples[0].flags = RANIM_LOOP;
	rq.samples[1].pos = 5.0f; rq.samples[1].first = 4; rq.samples[1].count = 2; rq.samples[1].flags = 0; rq.samples[1].weight = 0.6f;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 2 && f[0] == 5 && f[1] == 33 && fabs (w[1] - 0.4) < 1e-5, "transition: %d %d %g", f[0], f[1], w[1]);
	// a transition out of a free state: the frozen sample is fractional: three frames, exact (the third stream)
	rq.samples[0].pos = 4.37f; rq.samples[0].first = 4; rq.samples[0].count = 2; rq.samples[0].flags = 0; rq.samples[0].weight = 0.5f;
	rq.samples[1].pos = 30.0f; rq.samples[1].first = 30; rq.samples[1].count = 11; rq.samples[1].flags = RANIM_LOOP; rq.samples[1].weight = 0.5f;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 3 && f[0] == 30 && fabs (w[0] - 0.5) < 1e-5 && f[1] == 4 && fabs (w[1] - 0.5 * 0.63) < 1e-5 && f[2] == 5 && fabs (w[2] - 0.5 * 0.37) < 1e-5,
		"free -> idle: %d frames %d %d %d weights %g %g %g", n, f[0], f[1], f[2], w[0], w[1], w[2]);
	CHECK (fabs (w[0] + w[1] + w[2] - 1) < 1e-6, "weights sum %g", w[0] + w[1] + w[2]);
	// the same with only two streams (no third attribute): the lightest frame goes, the rest is renormalised
	drops = RM_AnimFrameDrops ();
	n = RM_AnimFrames (&rm, &rq, 2, f, w);
	CHECK (n == 2 && f[0] == 30 && f[1] == 4 && fabs (w[0] + w[1] - 1) < 1e-6 && RM_AnimFrameDrops () == drops + 1, "two streams: %d frames %d %d, drops %d", n, f[0], f[1], RM_AnimFrameDrops () - drops);
	// more frames than streams: three samples, five distinct frames: the two lightest go
	rq.num_samples = 3;
	rq.samples[0].pos = 4.5f; rq.samples[0].weight = 0.4f; rq.samples[0].flags = 0;
	rq.samples[1].pos = 33.0f; rq.samples[1].weight = 0.3f; rq.samples[1].flags = RANIM_LOOP;
	rq.samples[2].pos = 36.5f; rq.samples[2].first = 30; rq.samples[2].count = 11; rq.samples[2].flags = RANIM_LOOP; rq.samples[2].weight = 0.3f;
	drops = RM_AnimFrameDrops ();
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 3 && f[0] == 33 && fabs (w[0] - 0.3 / 0.7) < 1e-4 && RM_AnimFrameDrops () == drops + 2, "five frames: %d frames %d %d %d, %d dropped", n, f[0], f[1], f[2], RM_AnimFrameDrops () - drops);
	// the cull union touches every frame of every sample, nothing dropped
	{
		int		t[8], k = RM_AnimTouched (&rm, &rq, t, 8);

		CHECK (k == 5, "touched frames %d (4 5 33 36 37)", k);
	}
	// frames outside the model are clamped
	rq.num_samples = 1;
	rq.samples[0].pos = 99.0f; rq.samples[0].weight = 1; rq.samples[0].flags = 0;
	n = RM_AnimFrames (&rm, &rq, 3, f, w);
	CHECK (n == 1 && f[0] == 46, "clamp: %d", f[0]);
}

//=============================================================================
// fades: the sample stack (13.3.1)

static float Smooth (float x) { x = x < 0 ? 0 : (x > 1 ? 1 : x); return x * x * (3 - 2 * x); }

static const char fade_text[] =
	"state a 0 10 loop\n"
	"state b 10 10\n"
	"state c 20 10\n"
	"blend a b 0.25 smooth\n"
	"blend b c 0.1\n"
	"blend * a 0.3\n"
	"blend c b 0\n";

static void TestFades (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse (fade_text, 40, msg, sizeof(msg));
	ranim_req_t	r;
	int			x, k;
	float		sec;
	int			curve;

	CHECK (d != NULL, "%s", msg);
	if (!d)
		return;
	CHECK (d->max_samples == 3, "vertex default max_samples %d", d->max_samples);
	CLA_BlendFor (d, 0, 1, &sec, &curve);
	CHECK (sec == 0.25f && curve == RANIM_SMOOTH, "a->b %g", sec);
	CLA_BlendFor (d, 2, 0, &sec, &curve);
	CHECK (sec == 0.3f && curve == RANIM_LINEAR, "c->a (blend * a) %g", sec);
	CLA_BlendFor (d, 1, 2, &sec, &curve);
	CHECK (sec == 0.1f, "b->c %g", sec);
	CLA_BlendFor (d, 2, 1, &sec, &curve);
	CHECK (sec == 0.0f, "c->b is instant %g", sec);
	CLA_BlendFor (d, -1, 0, &sec, &curve);
	CHECK (sec == 0.3f, "anonymous -> a: only the * line applies %g", sec);
	CLA_BlendFor (d, 1, 1, &sec, &curve);
	CHECK (sec == 0.1f, "b->b has no line: the default %g", sec);

	// a -> b (0.25 s smooth) at server frame 102, then b -> c (0.1 s) at 104
	CLA_Clear (&A);
	Obs (d, 100, 3, 0, 0);
	Obs (d, 101, 4, 0, 0);
	Obs (d, 102, 12, 0, 0);
	CHECK (A.cls == CLA_TRANSITION && A.nst == 2, "a->b: class %s stack %d", CLA_ClassName (A.cls), A.nst);
	for (x = 0; x <= 250; x += 25)
	{
		float	T = 10100.0f + x, wl = Smooth (x / 250.0f);

		CLA_Evaluate (&A, T, &r);
		if (x == 0)
			CHECK (r.num_samples == 1 && r.samples[0].pos == 4, "start of the fade: only the frozen pose (%d samples)", r.num_samples);
		else if (x == 250)
			CHECK (r.num_samples == 1 && r.samples[0].pos == 12, "end of the fade: only the live pose (%d samples)", r.num_samples);
		else
			CHECK (r.num_samples == 2 && fabs (r.samples[0].pos - 4) < 1e-5 && fabs (r.samples[1].pos - 12) < 1e-5 && fabs (r.samples[1].weight - wl) < 1e-5
				&& fabs (r.samples[0].weight - (1 - wl)) < 1e-5, "x=%d: %d samples, weights %g %g, wanted %g", x, r.num_samples, r.samples[0].weight, r.samples[1].weight, wl);
	}
	Obs (d, 103, 13, 0, 0);
	Obs (d, 104, 25, 0, 0);
	CHECK (A.cls == CLA_TRANSITION && A.nst == 3, "b->c: stack %d", A.nst);
	for (x = 0; x <= 100; x += 20)
	{
		float	T = 10300.0f + x, ab = Smooth ((T - 10100.0f) / 250.0f), ac = x / 100.0f;
		float	want[3];

		want[2] = ac;
		want[1] = ab * (1 - ac);
		want[0] = (1 - ab) * (1 - ac);
		CLA_Evaluate (&A, T, &r);
		for (k = 0; k < r.num_samples; k++)
		{
			// the live sample (the last of three) is c at 25, the b frozen at 13, the a frozen at 4: match by position
			int		idx = fabs (r.samples[k].pos - 4) < 1e-4 ? 0 : (fabs (r.samples[k].pos - 13) < 1e-4 ? 1 : 2);

			CHECK (fabs (r.samples[k].weight - want[idx]) < 1e-5, "chain x=%d sample pos %g: weight %g, wanted %g", x, r.samples[k].pos, r.samples[k].weight, want[idx]);
		}
		CHECK (fabs (Weights (&r) - 1) < 1e-5, "chain weights sum %g", Weights (&r));
	}
	// the next transition (c -> a, 0.3 s): c has finished its fade (0.1 s) by then, so everything under it is gone without a drop
	{
		int		drops = cla_stats.drops;

		Obs (d, 105, 3, 0, 0);
		CHECK (A.nst == 2 && cla_stats.drops == drops, "c->a: stack %d (c has finished fading in by then: the older ones are gone), drops %d", A.nst, cla_stats.drops - drops);
	}
	// an instant blend (c -> b is 0 s): the stack is the new live sample alone
	CLA_Clear (&A);
	Obs (d, 100, 25, 0, 0);
	Obs (d, 101, 12, 0, 0);
	CHECK (A.nst == 1, "instant blend: stack %d", A.nst);
	CLA_Evaluate (&A, 10050.0f, &r);
	CHECK (r.num_samples == 1 && r.samples[0].pos == 12, "instant blend pose");

	// transitions that come faster than their fades: the lightest goes, the weights still sum to 1, the stack never exceeds the model's limit
	{
		char		text[] = "state a 0 4\nstate b 4 4\nstate c 8 4\nstate d 12 4\nstate e 16 4\nblend * * 1.0\n";
		ranim_def_t	*d2 = Parse (text, 20, msg, sizeof(msg));
		int			cap, i, drops0;

		for (cap = 2; cap <= 4; cap++)
		{
			d2->max_samples = cap;
			CLA_Clear (&A);
			drops0 = cla_stats.drops;
			Obs (d2, 100, 0, 0, 0);
			for (i = 1; i < 8; i++)
			{
				Obs (d2, 100 + i, ((i * 5) % 5 + (i % 5) * 4) % 20, 0, 0);
				for (x = 0; x <= 100; x += 25)
				{
					CLA_Evaluate (&A, (100 + i - 1) * 100.0f + x, &r);
					CHECK (fabs (Weights (&r) - 1) < 1e-5 && r.num_samples >= 1 && r.num_samples <= cap && A.nst <= cap, "cap %d, step %d: weights %g, %d samples, stack %d", cap, i, Weights (&r), r.num_samples, A.nst);
					for (k = 0; k < r.num_samples; k++)
						CHECK (r.samples[k].weight > 0 && r.samples[k].weight <= 1 && r.samples[k].pos >= 0 && r.samples[k].pos < 20, "weight %g pos %g", r.samples[k].weight, r.samples[k].pos);
				}
			}
			printf ("  cap %d: 7 chained transitions with 1 s fades, %d samples dropped\n", cap, cla_stats.drops - drops0);
		}
		free (d2);
	}

	// RF2_8: the server says no lerp: the pose is the new frame at once, whatever the blend says
	CLA_Clear (&A);
	Obs (d, 100, 3, 0, 0);
	Obs (d, 101, 12, 1, 0);
	CHECK (A.cls == CLA_TRANSITION && A.nst == 1, "snap transition: stack %d", A.nst);
	CLA_Evaluate (&A, 10050.0f, &r);
	CHECK (r.num_samples == 1 && r.samples[0].pos == 12, "snap pose");
	// a fade survives a hold and a continue inside the new state
	CLA_Clear (&A);
	Obs (d, 100, 3, 0, 0);
	Obs (d, 101, 4, 0, 0);
	Obs (d, 102, 12, 0, 0);
	Obs (d, 103, 12, 0, 0);
	Obs (d, 104, 13, 0, 0);
	CLA_Evaluate (&A, 10300.0f, &r);
	CHECK (r.num_samples == 2 && fabs (r.samples[1].weight - Smooth (200.0f / 250.0f)) < 1e-5 && fabs (r.samples[1].pos - 12.0) < 1e-4,
		"a fade goes on through a hold: %d samples, w %g pos %g", r.num_samples, r.samples[1].weight, r.samples[1].pos);
	CLA_Evaluate (&A, 10400.0f, &r);
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 13.0) < 1e-4, "fade over, the live sample moved on: %d samples", r.num_samples);
	free (d);
}

//=============================================================================
// states auto

static void SetName (char *names, int f, const char *n)
{
	memset (names + f * 16, 0, 16);
	strncpy (names + f * 16, n, 15);
}

static void TestAuto (void)
{
	char		msg[200], names[40 * 16];
	ranim_def_t	*d;
	int			i;

	memset (names, 0, sizeof(names));
	for (i = 0; i < 5; i++)
	{
		char	n[16];

		sprintf (n, "stand%02d", i);
		SetName (names, i, n);
	}
	for (i = 5; i < 8; i++)
	{
		char	n[16];

		sprintf (n, "run_%03d", i - 5);
		SetName (names, i, n);
	}
	SetName (names, 8, "stand00");
	SetName (names, 9, "stand01");
	// frames 10, 11: no name
	SetName (names, 12, "pain_head_1");
	SetName (names, 13, "pain_head_2");
	SetName (names, 14, "pain_head_3");

	d = RM_AnimParse ("states auto\nblend stand run 0.2 smooth\nblend * pain_head 0.05\n", 15, names, NULL, NULL, msg, sizeof(msg));
	CHECK (d != NULL, "states auto: %s", msg);
	if (d)
	{
		CHECK (d->num_states == 4 && !strcmp (d->states[0].name, "stand") && d->states[0].first == 0 && d->states[0].count == 5, "stand %d", d->num_states);
		CHECK (!strcmp (d->states[1].name, "run") && d->states[1].first == 5 && d->states[1].count == 3 && !(d->states[1].flags & RANIM_LOOP), "run");
		CHECK (!strcmp (d->states[2].name, "stand~2") && d->states[2].first == 8 && d->states[2].count == 2, "second stand run: %s", d->states[2].name);
		CHECK (!strcmp (d->states[3].name, "pain_head") && d->states[3].first == 12 && d->states[3].count == 3, "pain_head: %s", d->states[3].name);
		CHECK (d->num_blends == 2 && d->blends[0].from == 0 && d->blends[0].to == 1 && d->blends[0].curve == RANIM_SMOOTH, "blends after auto");
		CHECK (CLA_StateOf (d, 10) == -1 && CLA_StateOf (d, 11) == -1 && CLA_StateOf (d, 13) == 3, "state of frames");
		free (d);
	}
	// auto loop
	d = RM_AnimParse ("states auto loop\n", 15, names, NULL, NULL, msg, sizeof(msg));
	CHECK (d && d->num_states == 4 && (d->states[0].flags & RANIM_LOOP) && (d->states[3].flags & RANIM_LOOP), "states auto loop");
	free (d);
	// explicit states written first take precedence; the run is cut around them
	d = RM_AnimParse ("state fixed 2 2\nstates auto\nblend stand fixed 0.3\n", 15, names, NULL, NULL, msg, sizeof(msg));
	CHECK (d != NULL, "explicit + auto: %s", msg);
	if (d)
	{
		CHECK (d->num_states == 6 && !strcmp (d->states[0].name, "fixed") && !strcmp (d->states[1].name, "stand") && d->states[1].count == 2
			&& !strcmp (d->states[2].name, "stand~2") && d->states[2].first == 4 && d->states[2].count == 1, "cut around fixed: %d states, %s %d+%d", d->num_states, d->states[2].name, d->states[2].first, d->states[2].count);
		free (d);
	}
	// the same text twice: the same hash; another frame list: another hash
	{
		ranim_def_t	*d1 = RM_AnimParse ("states auto\n", 15, names, NULL, NULL, msg, sizeof(msg));
		ranim_def_t	*d2 = RM_AnimParse ("states auto\n", 15, names, NULL, NULL, msg, sizeof(msg));

		SetName (names, 7, "walk00");
		d = RM_AnimParse ("states auto\n", 15, names, NULL, NULL, msg, sizeof(msg));
		CHECK (d1 && d2 && d && d1->hash == d2->hash && d->hash != d1->hash, "auto hash");
		free (d1);
		free (d2);
		free (d);
	}
	// no names: an error
	d = RM_AnimParse ("states auto\n", 15, NULL, NULL, NULL, msg, sizeof(msg));
	CHECK (d == NULL && strstr (msg, "frame names"), "no names: %s", msg);
	// every name distinct: too many states
	{
		char	many[200 * 16];

		memset (many, 0, sizeof(many));
		for (i = 0; i < 150; i++)
		{
			char	n[16];

			n[0] = (char)('a' + i / 26);
			n[1] = (char)('a' + i % 26);
			n[2] = 0;
			SetName (many, i, n);
		}
		d = RM_AnimParse ("states auto\n", 150, many, NULL, NULL, msg, sizeof(msg));
		CHECK (d == NULL && strstr (msg, "more than 128"), "150 runs: %s", msg);
	}
}

//=============================================================================
// a transition out of a free state with a fractional frozen pose, through the three-stream resolution

static void TestChains (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse ("state fire 4 2 free 0.07\nstate idle 30 11 loop\nblend fire idle 0.25 smooth\n", 47, msg, sizeof(msg));
	rmodel_t	rm;
	ranim_req_t	r;
	int			x;

	CHECK (d != NULL, "%s", msg);
	if (!d)
		return;
	memset (&rm, 0, sizeof(rm));
	rm.num_frames = 47;
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 101, 5, 0, 0);
	Obs (d, 102, 4, 0, 0);
	Obs (d, 103, 5, 0, 0);
	Obs (d, 104, 30, 0, 0);
	CHECK (A.cls == CLA_TRANSITION && A.nst == 2, "release: %s stack %d", CLA_ClassName (A.cls), A.nst);
	{
		// the free clock entered at the display time of server frame 101 (10000 ms); the release freezes it at 10300 ms: 0.3 s / 0.07 s
		double	cyc = 0.3 / 0.07, frac = cyc - floor (cyc);
		float	pos = (float)(4 + frac);

		for (x = 10; x < 250; x += 30)
		{
			float	T = 10300.0f + x, wl = Smooth (x / 250.0f);
			int		f[3], n, k;
			float	w[3], sumfire = 0;

			CLA_Evaluate (&A, T, &r);
			CHECK (r.num_samples == 2 && fabs (r.samples[0].pos - pos) < 2e-4 && fabs (r.samples[0].weight - (1 - wl)) < 1e-5 && r.samples[1].pos == 30 && fabs (r.samples[1].weight - wl) < 1e-5,
				"x=%d: %d samples, frozen %g (%g) weight %g live %g", x, r.num_samples, r.samples[0].pos, pos, r.samples[0].weight, r.samples[1].weight);
			n = RM_AnimFrames (&rm, &r, 3, f, w);
			CHECK (n == 3, "x=%d: %d frames", x, n);
			for (k = 0; k < n; k++)
				if (f[k] == 4)
					sumfire += w[k];
				else if (f[k] == 5)
					sumfire += w[k];
			CHECK (fabs (sumfire - (1 - wl)) < 1e-5, "the fire frames carry %g, wanted %g", sumfire, 1 - wl);
			for (k = 0; k < n; k++)
				if (f[k] == 5)
					CHECK (fabs (w[k] - (1 - wl) * frac) < 2e-4, "frame 5 weight %g, wanted %g", w[k], (1 - wl) * frac);
		}
	}
	free (d);
}

//=============================================================================
// the sidecar's skin line was removed (format version 1): it is an error that names the replacement key, whatever else the file holds

static void TestSkin (void)
{
	char	msg[160];
	static const char *const cases[] = {
		"skin own\n", "SKIN OWN # the embedded image\n", "skin own models/weapons/v_tomgun/arms.png\n", "state a 0 4; skin own\n",
		"skin original\n", "state a 0 4\nskin original\n", "skin\n",
	};
	int		i;

	for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++)
	{
		ranim_def_t	*d = Parse (cases[i], 10, msg, sizeof(msg));

		CHECK (d == NULL && strstr (msg, "'skin' line was removed") && strstr (msg, "skin = embedded") && strstr (msg, "X.mdx.props"), "skin case %d is an error that names skin = ...: '%s'", i, msg);
		free (d);
	}
	// the other lines of a skeletal sidecar still parse
	{
		ranim_def_t	*d = Parse ("range 0 4 a 0 1\nstate a 0 4\n", 10, msg, sizeof(msg));

		CHECK (d && d->num_states == 1, "range next to a state: %s", msg);
		free (d);
	}
}

static void TestHash (void)
{
	int		i, bins[8] = {0};
	double	sum = 0;

	for (i = 0; i < 20000; i++)
	{
		unsigned	h = CLA_Hash3 (0, 1, i);
		float		r = (float)(CLA_Hash3 (h, 1, 0) & 0xFFFFFF) * (2.0f / 16777215.0f) - 1.0f;

		CHECK (r >= -1 && r <= 1, "range %g", r);
		sum += r;
		bins[(int)((r + 1) * 3.999)]++;
	}
	CHECK (fabs (sum / 20000) < 0.02, "mean %g", sum / 20000);
	for (i = 0; i < 8; i++)
		CHECK (bins[i] > 2000 && bins[i] < 3000, "bin %d: %d", i, bins[i]);
	CHECK (CLA_Hash3 (0, 1, 103) == CLA_Hash3 (0, 1, 103) && CLA_Hash3 (0, 1, 103) != CLA_Hash3 (0, 1, 104), "hash determinism");
}

//=============================================================================
// animation events (design log 21.5)

static int StubFileGamedir (char *name)
{
	return (!strcmp (name, "sound/a/b.wav") || !strcmp (name, "sound/a/c.ogg") || !strcmp (name, "sound/a/m.wav")) ? 0 : -1;
}

static void BadEv (const char *text, const char *frag)
{
	char		msg[300];
	ranim_def_t	*d = Parse (text, 47, msg, sizeof(msg));

	CHECK (!d && strstr (msg, frag), "expected an error with '%s' for: %s; got '%s'", frag, text, msg);
	free (d);
}

// the events the last observation fired: "ev:delay ..." (delays to 0.1 ms)
static const char *Fired (void)
{
	static char	b[512];
	int			k, n = 0;

	b[0] = 0;
	for (k = 0; k < A.nfire; k++)
		n += _snprintf (b + n, sizeof(b) - n, "%s%d:%.1f", k ? " " : "", A.fire[k].ev, A.fire[k].delay);
	return b;
}

// the eject event (design log 23.2)
static int EjFileGamedir (char *name)
{
	return (!strcmp (name, "models/w/g.eject") || !strcmp (name, "sound/a/b.wav") || !strcmp (name, "sound/a/m.wav")) ? 0 : -1;
}

static int EjUse (void *ctx, const char *path, char *buf, int size)
{
	const char	*t = "event frame 4.17 eject\nevent frame 5.17 eject\n";
	int			n = (int)strlen (t);

	(void)ctx;
	if (strcmp (path, "g.frames") && strcmp (path, "models/w/g.frames") && strcmp (path, "h.txt"))
		return -1;
	memcpy (buf, t, n);
	for (n = 0; buf[n]; n++)
		;
	return (int)strlen (t);
}

static void TestEject (void)
{
	char		msg[300];
	ranim_def_t	*d;
	int			i;
	char		*t;

	ri.FS_FileGamedir = EjFileGamedir;
	d = Parse ("state fire 4 2 loop free 0.2\nrange 4 2 fire 0 0.1\nevent frame 4.17 eject\nevent frame 5.17 EJECT\nevent frame 3 sound a/b.wav\n", 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 3 && d->events[0].kind == RANIM_EV_EJECT && d->events[0].pos == 4.17f && d->events[1].kind == RANIM_EV_EJECT && d->events[2].kind == RANIM_EV_SOUND, "eject events parse: %s", msg);
	CHECK (d && !d->eject[0], "RM_AnimParse leaves the name to RM_AnimResolveEject");
	if (d)
	{
		CHECK (RM_AnimResolveEject (d, "models/w/g.frames", msg, sizeof(msg)) && !strcmp (d->eject, "models/w/g.eject"), "resolved: %s %s", msg, d->eject);
		CHECK (!RM_AnimResolveEject (d, "models/w/h.frames", msg, sizeof(msg)) && strstr (msg, "models/w/h.eject does not exist") && strstr (msg, "line 3"), "X.eject missing: %s", msg);
		CHECK (!RM_AnimResolveEject (d, "models/w/g.txt", msg, sizeof(msg)) && strstr (msg, "not an X.frames file"), "not a frames file: %s", msg);
		free (d);
	}
	// an eject event alone declares (the pose stays 1999's), and takes no sound or volume
	d = Parse ("event frame 4 eject\n", 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 1 && !RANIM_POSES (d), "eject alone: %s", msg);
	free (d);
	BadEv ("event frame 4 eject sound a/b.wav\n", "event eject: unexpected 'sound'");
	BadEv ("event frame 4 eject volume -3\n", "an eject event takes no sound and no volume");
	BadEv ("event frame 47 eject\n", "outside the model's 47 frames");
	BadEv ("event frame 4 ejects\n", "expected 'sound NAME'");
	BadEv ("event frame 4 eject\nmute sound a/m.wav\n", "needs at least one 'event'");		// an eject event is not a sound event: a mute still needs one
	d = Parse ("event frame 4 eject\nevent frame 3 sound a/b.wav\nmute sound a/m.wav\n", 47, msg, sizeof(msg));
	CHECK (d && d->num_mutes == 1, "a mute with a sound event and an eject event: %s", msg);
	free (d);
	// the hands: a `use`d file's eject events take that file's X.eject
	d = Parse ("use g.frames\n", 47, msg, sizeof(msg));
	CHECK (!d, "no use callback");
	d = RM_AnimParse ("use g.frames\n", 47, NULL, EjUse, NULL, msg, sizeof(msg));
	CHECK (d && d->num_events == 2 && !strcmp (d->events[0].file, "g.frames"), "use: eject events remember their file: %s", msg);
	if (d)
	{
		CHECK (RM_AnimResolveEject (d, "models/w/lhand.frames", msg, sizeof(msg)) && !strcmp (d->eject, "models/w/g.eject"), "the hands take the gun's X.eject: %s %s", msg, d->eject);
		free (d);
	}
	d = RM_AnimParse ("use h.txt\n", 47, NULL, EjUse, NULL, msg, sizeof(msg));
	CHECK (d && !RM_AnimResolveEject (d, "models/w/lhand.frames", msg, sizeof(msg)) && strstr (msg, "not an X.frames file"), "a used file that is not X.frames: %s", msg);
	free (d);
	d = RM_AnimParse ("use g.frames\nevent frame 3 eject\n", 47, NULL, EjUse, NULL, msg, sizeof(msg));
	CHECK (d && !RM_AnimResolveEject (d, "models/w/g.frames", msg, sizeof(msg)) == 0, "the same file twice is one X.eject: %s", msg);
	free (d);
	d = RM_AnimParse ("use g.frames\nevent frame 3 eject\n", 47, NULL, EjUse, NULL, msg, sizeof(msg));
	CHECK (d && !RM_AnimResolveEject (d, "models/w/lhand.frames", msg, sizeof(msg)) && strstr (msg, "must come from one file"), "two files: %s", msg);
	free (d);
	// 64 events at most, eject events included
	t = (char *)malloc (4096);
	t[0] = 0;
	for (i = 0; i < 65; i++)
		strcat (t, "event frame 1 eject\n");
	BadEv (t, "more than 64 events");
	free (t);
	ri.FS_FileGamedir = NULL;
}

static void TestEvents (void)
{
	char		msg[300], text[4096];
	ranim_def_t	*d, *plain;
	int			i, late;

	ri.FS_FileGamedir = StubFileGamedir;
	// parser
	d = Parse ("event frame 12 sound a/b.wav\nevent frame 20.5 sound a/c.wav volume -6.0206\nmute sound a/m.wav\n", 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 2 && d->num_mutes == 1 && d->events[0].pos == 12 && d->events[0].volume == 1 && fabs (d->events[1].volume - 0.5) < 1e-4
		&& !strcmp (d->events[1].sound, "a/c.wav") && !strcmp (d->mutes[0].sound, "a/m.wav") && !RANIM_POSES (d), "events: %s", msg);
	plain = Parse ("blendmode linear\n", 47, msg, sizeof(msg));
	if (d && plain)
	{
		ranim_def_t	*e = Parse ("blendmode linear\nevent frame 3 sound a/b.wav\n", 47, msg, sizeof(msg));

		CHECK (e && e->hash == plain->hash && RANIM_POSES (e), "events are not in the hash (parts keep sharing a table)");
		free (e);
	}
	free (d);
	free (plain);
	BadEv ("event frame 47 sound a/b.wav\n", "outside the model's 47 frames");
	BadEv ("event frame -1 sound a/b.wav\n", "outside the model's");
	BadEv ("event frame x sound a/b.wav\n", "is not a position");
	BadEv ("event frame 3 a/b.wav\n", "expected 'sound NAME'");
	BadEv ("event frame 3 sound ../b.wav\n", "is not a sound name");
	BadEv ("event frame 3 sound a/b.mp3\n", "is not a sound name");
	BadEv ("event frame 3 sound a/none.wav\n", "sound/a/none.wav does not exist");
	BadEv ("event frame 3 sound a/b.wav volume 7\n", "volume DB");
	BadEv ("event frame 3 sound a/b.wav loud\n", "volume DB");
	BadEv ("event frame 3 sound a/b.wav volume -3 again\n", "unexpected 'again'");
	BadEv ("event 3 sound a/b.wav\n", "expected 'event frame POS");
	BadEv ("event clip reload x sound a/b.wav\n", "is not a time");
	BadEv ("mute sound a/m.wav\n", "needs at least one 'event'");
	BadEv ("event frame 3 sound a/b.wav\nmute a/m.wav\n", "expected 'mute sound NAME'");
	BadEv ("event frame 3 sound a/b.wav\nmute sound a/none.wav\n", "does not exist");
	text[0] = 0;
	for (i = 0; i < 65; i++)
		strcat (text, "event frame 1 sound a/b.wav\n");
	BadEv (text, "more than 64 events");
	strcpy (text, "event frame 1 sound a/b.wav\n");
	for (i = 0; i < 9; i++)
		strcat (text, "mute sound a/m.wav\n");
	BadEv (text, "more than 8 mute lines");
	// event clip: resolved through the range lines of a skeletal replacement (a fake one: two clips, three ranges)
	{
		rm_skel_t	s;
		rm_clip_t	clips[2];
		rm_range_t	ranges[3] = { { 0, 4, 0, 0.0f, 0.3f }, { 6, 24, 1, 0.0f, 2.3f }, { 30, 11, 1, 2.4f, 3.4f } };

		memset (&s, 0, sizeof(s));
		memset (clips, 0, sizeof(clips));
		strcpy (clips[0].name, "draw");
		strcpy (clips[1].name, "Reload");
		s.num_clips = 2;
		s.clips = clips;
		s.num_ranges = 3;
		s.ranges = ranges;
		d = Parse ("event clip reload 0.85 sound a/b.wav\nevent clip draw 0.3 sound a/b.wav\nevent clip reload 2.9 sound a/b.wav\n", 47, msg, sizeof(msg));
		CHECK (d && RM_AnimResolveEvents (d, &s, msg, sizeof(msg)) && fabs (d->events[0].pos - (6 + 0.85f / 2.3f * 23)) < 1e-4 && d->events[1].pos == 3
			&& fabs (d->events[2].pos - 35) < 1e-4, "clip events: %s %g %g %g", msg, d ? d->events[0].pos : -1, d ? d->events[1].pos : -1, d ? d->events[2].pos : -1);
		free (d);
		d = Parse ("event clip idle 0.5 sound a/b.wav\n", 47, msg, sizeof(msg));
		CHECK (d && !RM_AnimResolveEvents (d, &s, msg, sizeof(msg)) && strstr (msg, "unknown clip 'idle'"), "unknown clip: %s", msg);
		free (d);
		d = Parse ("event clip reload 2.35 sound a/b.wav\n", 47, msg, sizeof(msg));
		CHECK (d && !RM_AnimResolveEvents (d, &s, msg, sizeof(msg)) && strstr (msg, "no range line maps that time"), "unmapped time: %s", msg);
		free (d);
		d = Parse ("event clip reload 1 sound a/b.wav\n", 47, msg, sizeof(msg));
		CHECK (d && !RM_AnimResolveEvents (d, NULL, msg, sizeof(msg)) && strstr (msg, "has no clips"), "no clips: %s", msg);
		free (d);
	}

	// the tracker: the Tommy gun table with events at 12 (reload), 20.5 (reload), 30 (idle, the loop point), 4.5 (fire, free 0.1 s), 0 (draw), 6.5 and 7 (reload's start)
	_snprintf (text, sizeof(text), "%sevent frame 12 sound a/b.wav\nevent frame 20.5 sound a/b.wav\nevent frame 30 sound a/b.wav\nevent frame 4.5 sound a/b.wav\n"
		"event frame 0 sound a/b.wav\nevent frame 6.5 sound a/b.wav\nevent frame 7 sound a/b.wav\n", tommy_text);
	d = Parse (text, 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 7, "%s", msg);
	if (!d)
		return;
	CLA_Clear (&A);
	Obs (d, 100, 0, 0, 0);
	CHECK (!strcmp (Fired (), "4:0.0"), "reset to 0: %s", Fired ());		// a reset: (F - 1, F], delay 0
	Obs (d, 101, 1, 0, 0);
	CHECK (!strcmp (Fired (), ""), "draw 0 -> 1: %s", Fired ());
	Obs (d, 102, 33, 0, 0);
	Obs (d, 103, 7, 0, 0);
	CHECK (!strcmp (Fired (), "5:50.0 6:100.0"), "transition into reload at 7: %s", Fired ());
	for (i = 8; i <= 12; i++)
		Obs (d, 96 + i, i, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && !strcmp (Fired (), "0:100.0"), "continue 11 -> 12: %s", Fired ());
	Obs (d, 109, 12, 0, 0);
	CHECK (A.cls == CLA_HOLD && !strcmp (Fired (), ""), "hold: %s", Fired ());
	Obs (d, 110, 11, 0, 0);
	CHECK (!strcmp (Fired (), ""), "backwards: %s", Fired ());
	Obs (d, 111, 12, 0, 0);
	CHECK (!strcmp (Fired (), "0:100.0"), "forwards again: %s", Fired ());
	for (i = 13; i <= 20; i++)
		Obs (d, 99 + i, i, 0, 0);
	Obs (d, 120, 21, 0, 0);
	CHECK (!strcmp (Fired (), "1:50.0"), "20 -> 21 fires 20.5 at 50 ms: %s", Fired ());
	Obs (d, 121, 22, 1, 0);
	CHECK (!strcmp (Fired (), ""), "snap, nothing in (21, 22]: %s", Fired ());
	for (i = 23; i <= 29; i++)
		Obs (d, 99 + i, i, 0, 0);
	Obs (d, 129, 30, 0, 0);
	CHECK (A.cls == CLA_JOINED && !strcmp (Fired (), "2:100.0"), "joined reload -> idle at 30: %s %s", CLA_ClassName (A.cls), Fired ());
	for (i = 31; i <= 40; i++)
		Obs (d, 99 + i, i, 0, 0);
	Obs (d, 140, 30, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && !strcmp (Fired (), "2:100.0"), "loop wrap 40 -> 30: %s", Fired ());
	Obs (d, 141, 31, 0, 0);
	Obs (d, 142, 39, 0, 0);
	Obs (d, 143, 30, 0, 0);
	CHECK (!strcmp (Fired (), "2:100.0"), "wrap by two, 39 -> (41): %s %s", CLA_ClassName (A.cls), Fired ());
	// inside the loop, the events of other states never fire through the wrap (20.5 + 11 = 31.5 is not an idle event; found in game, i4-skel)
	Obs (d, 144, 31, 0, 0);
	Obs (d, 145, 32, 0, 0);
	CHECK (A.cls == CLA_CONTINUE && !strcmp (Fired (), ""), "idle 31 -> 32: %s", Fired ());
	// a snapped continuing step fires at once
	Obs (d, 146, 39, 0, 0);
	Obs (d, 147, 30, 1, 0);
	CHECK (A.cls == CLA_CONTINUE && A.snap && !strcmp (Fired (), "2:0.0"), "snapped wrap: %s %s", CLA_ClassName (A.cls), Fired ());
	// lost packets inside the reload: 11 -> [12 lost] -> 13 (gap 2): 12 is at frac 0.5, delay 0.5 * 200 - 100 = 0
	CLA_Clear (&A);
	Obs (d, 200, 33, 0, 0);
	Obs (d, 201, 7, 0, 0);
	for (i = 8; i <= 11; i++)
		Obs (d, 194 + i, i, 0, 0);
	Obs (d, 207, 13, 0, 0);
	CHECK (A.gap == 2 && !strcmp (Fired (), "0:0.0"), "gap 2: %s", Fired ());
	// gap 3 with a step of 2 (11, [lost], [lost], 13): 12 at frac 0.5 -> 0.5 * 300 - 200 = -50: plays at once; 11.5 -> -125: dropped; 12.9 -> 0.95 * 300 - 200 = 85 ms
	{
		ranim_def_t	*d2;

		_snprintf (text, sizeof(text), "%sevent frame 11.5 sound a/b.wav\nevent frame 12 sound a/b.wav\nevent frame 12.9 sound a/b.wav\n", tommy_text);
		d2 = Parse (text, 47, msg, sizeof(msg));
		CLA_Clear (&A);
		Obs (d2, 200, 33, 0, 0);
		Obs (d2, 201, 11, 0, 0);
		late = cla_stats.events_late;
		Obs (d2, 204, 13, 0, 0);
		CHECK (A.gap == 3 && !strcmp (Fired (), "1:0.0 2:85.0") && cla_stats.events_late == late + 1, "gap 3: %s (late %d)", Fired (), cla_stats.events_late - late);
		free (d2);
	}
	// the free fire state (4-5, period 0.1 s): the event at 4.5 is at 0.05 s of each cycle; entering the state fires the first 100 ms of its clock
	CLA_Clear (&A);
	Obs (d, 300, 33, 0, 0);
	Obs (d, 301, 5, 0, 0);
	CHECK (A.cls == CLA_TRANSITION && !strcmp (Fired (), "3:50.0"), "enter fire: %s %s", CLA_ClassName (A.cls), Fired ());
	Obs (d, 302, 4, 0, 0);
	CHECK (A.cls == CLA_FREE && !strcmp (Fired (), "3:50.0"), "free: %s", Fired ());
	Obs (d, 305, 5, 0, 0);
	CHECK (A.cls == CLA_FREE && !strcmp (Fired (), "3:50.0"), "free after a gap: only the next 100 ms (%s)", Fired ());
	// a weapon switch: a new identity resets (the draw's event at 0)
	{
		cla_obs_t	o;

		memset (&o, 0, sizeof(o));
		o.serverframe = 306;
		o.servertime = 30600;
		o.frame = 0;
		o.identity = 2;
		CLA_Observe (&A, d, &o);
		CHECK (A.cls == CLA_RESET && !strcmp (Fired (), "4:0.0"), "weapon switch: %s %s", CLA_ClassName (A.cls), Fired ());
	}
	free (d);
	// a free loop state with a period shorter than the window fires every pass
	d = Parse ("state spin 0 4 loop free 0.04\nevent frame 0 sound a/b.wav\nevent frame 3.5 sound a/b.wav\n", 10, msg, sizeof(msg));
	CHECK (d != NULL, "%s", msg);
	if (d)
	{
		CLA_Clear (&A);
		Obs (d, 400, 0, 0, 0);
		// clock [0, 100): event 0 at 0, 40, 80; event 3.5 at 3.5 / 4 * 0.04 = 35, 75 ms
		CHECK (!strcmp (Fired (), "0:0.0 0:40.0 0:80.0 1:35.0 1:75.0"), "fast free loop: %s", Fired ());
		Obs (d, 401, 1, 0, 0);
		CHECK (!strcmp (Fired (), "0:20.0 0:60.0 1:15.0 1:55.0 1:95.0"), "next window: %s", Fired ());
		free (d);
	}
	ri.FS_FileGamedir = NULL;
}

//=============================================================================
// design 24.2: prediction and the event queue

static cla_evq_t	Q;
static struct { short ev; float T; int tag, cancelled, pred; } g_started[1024];
static int			g_nstarted, g_tag, g_ncancel_ev;

// one observation through the queue, as cl_anim.c does it; horizon = disp + ahead
static void QObs (const ranim_def_t *d, int sf, int frame, int snap, int reset, float ahead)
{
	int			cancel[CLA_MAX_QUEUE + 8], nc, nobs, ns, k, j;
	cla_due_t	start[CLA_MAX_FIRE + CLA_MAX_QUEUE];

	Obs (d, sf, frame, snap, reset);
	CLA_QueueObserve (&Q, &A, d, (float)A.step_time + ahead, cancel, &nc, start, &nobs, &ns, CLA_MAX_FIRE + CLA_MAX_QUEUE);
	for (k = 0; k < nc; k++)
		for (j = 0; j < g_nstarted; j++)
			if (g_started[j].tag == cancel[k])
			{
				g_started[j].cancelled = 1;
				g_ncancel_ev++;
			}
	for (k = 0; k < ns && g_nstarted < 1024; k++)
	{
		g_started[g_nstarted].ev = start[k].ev;
		g_started[g_nstarted].T = start[k].T;
		g_started[g_nstarted].tag = ++g_tag;
		g_started[g_nstarted].cancelled = 0;
		g_started[g_nstarted].pred = k >= nobs;
		CLA_QueuePut (&Q, start[k].ev, start[k].T, g_tag, k < nobs);
		g_nstarted++;
	}
	CLA_QueuePrune (&Q, (float)A.step_time - 2000);
}

static void QReset (void)
{
	CLA_Clear (&A);
	CLA_QueueClear (&Q);
	g_nstarted = g_tag = g_ncancel_ev = 0;
}

// the events a plain run (no queue) fires for the same stream: "ev@T" list
static int g_ref_n;
static struct { short ev; float T; } g_ref[1024];

static void RefObs (const ranim_def_t *d, int sf, int frame, int snap, int reset)
{
	int		k;

	Obs (d, sf, frame, snap, reset);
	for (k = 0; k < A.nfire && g_ref_n < 1024; k++)
	{
		g_ref[g_ref_n].ev = A.fire[k].ev;
		g_ref[g_ref_n].T = (float)A.step_time + A.fire[k].when;
		g_ref_n++;
	}
}

static int CountStarted (int ev, float T, int alive_only)
{
	int		j, c = 0;

	for (j = 0; j < g_nstarted; j++)
		if (g_started[j].ev == ev && fabs (g_started[j].T - T) < 0.01f && (!alive_only || !g_started[j].cancelled))
			c++;
	return c;
}

typedef struct { int sf, frame, snap, reset; } qstep_t;

// runs a stream twice: plain (the events 21.5 fires) and through the queue with a horizon; every fired event must be started exactly once and
// never cancelled, every other started event must have been cancelled (it was predicted and did not happen)
static void QCompare (const ranim_def_t *d, const qstep_t *s, int n, float ahead, const char *what, int expect_pred_min)
{
	int		i, j, bad = 0, extra = 0, pred = 0;
	float	tend;

	g_ref_n = 0;
	CLA_Clear (&A);
	for (i = 0; i < n; i++)
		RefObs (d, s[i].sf, s[i].frame, s[i].snap, s[i].reset);
	QReset ();
	for (i = 0; i < n; i++)
		QObs (d, s[i].sf, s[i].frame, s[i].snap, s[i].reset, ahead);
	tend = (float)A.step_time + 100;		// the stream's end: what is predicted beyond it is neither fired nor cancelled
	for (j = 0; j < g_ref_n; j++)
		if (CountStarted (g_ref[j].ev, g_ref[j].T, 1) != 1)
		{
			bad++;
			printf ("  %s: fired %d@%.3f started %d time(s) alive\n", what, g_ref[j].ev, g_ref[j].T, CountStarted (g_ref[j].ev, g_ref[j].T, 1));
		}
	for (j = 0; j < g_nstarted; j++)
	{
		int		k, fired = 0;

		for (k = 0; k < g_ref_n; k++)
			if (g_ref[k].ev == g_started[j].ev && fabs (g_ref[k].T - g_started[j].T) < 0.01f)
				fired = 1;
		if (!fired && !g_started[j].cancelled && g_started[j].T <= tend)
		{
			extra++;
			printf ("  %s: started %d@%.3f (%s) neither fired nor cancelled\n", what, g_started[j].ev, g_started[j].T, g_started[j].pred ? "predicted" : "observed");
		}
		pred += g_started[j].pred && fired;
	}
	CHECK (!bad && !extra && pred >= expect_pred_min, "%s: %d fired events not started once, %d started and not cancelled, %d predicted ones fired (expected >= %d)",
		what, bad, extra, pred, expect_pred_min);
}

static void TestQueue (void)
{
	char		msg[300], text[4096];
	ranim_def_t	*d;
	qstep_t		s[200];
	int			n, i, f, sf;
	cla_due_t	p[64];
	int			np;

	ri.FS_FileGamedir = StubFileGamedir;
	_snprintf (text, sizeof(text), "%sevent frame 12 sound a/b.wav\nevent frame 20.5 sound a/b.wav\nevent frame 30 sound a/b.wav\nevent frame 4.5 sound a/b.wav\n"
		"event frame 0 sound a/b.wav\nevent frame 6.5 sound a/b.wav\nevent frame 7 sound a/b.wav\nevent frame 35.25 sound a/b.wav\nevent frame 29.5 sound a/b.wav\n", tommy_text);
	d = Parse (text, 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 9, "%s", msg);
	if (!d)
		return;

	// prediction alone: after 10 -> 11 inside reload, (disp, disp + 1000]: 12 at +100, 20.5 at +1050 (outside), nothing of other states
	CLA_Clear (&A);
	Obs (d, 100, 33, 0, 0);
	Obs (d, 101, 7, 0, 0);
	for (i = 8; i <= 11; i++)
		Obs (d, 93 + i, i, 0, 0);
	np = CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 1000, p, 64);
	CHECK (np == 1 && p[0].ev == 0 && fabs (p[0].T - (A.step_time + 200)) < 1e-3, "reload prediction: %d %d %.3f (disp %d)", np, np ? p[0].ev : -1, np ? p[0].T : 0, A.step_time);
	np = CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 1100, p, 64);
	CHECK (np == 2 && p[1].ev == 1 && fabs (p[1].T - (A.step_time + 1050)) < 1e-3, "reload prediction to 20.5: %d", np);
	// a transition, a hold, a snapped step, a backwards step: nothing
	Obs (d, 105, 11, 0, 0);
	CHECK (CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 5000, p, 64) == 0, "hold predicts nothing");
	Obs (d, 106, 41, 0, 0);
	CHECK (CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 5000, p, 64) == 0, "transition predicts nothing");
	Obs (d, 107, 42, 1, 0);
	CHECK (CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 5000, p, 64) == 0, "snap predicts nothing");
	Obs (d, 108, 41, 0, 0);
	CHECK (CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 5000, p, 64) == 0, "backwards predicts nothing");
	// the idle loop: after 39 -> 40, the loop point (30, unwrapped 41) at +100, 35.25 at +100 + 525
	CLA_Clear (&A);
	Obs (d, 200, 38, 0, 0);
	Obs (d, 201, 39, 0, 0);
	Obs (d, 202, 40, 0, 0);
	np = CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 1200, p, 64);
	CHECK (np == 2 && p[0].ev == 2 && fabs (p[0].T - (A.step_time + 200)) < 1e-3 && p[1].ev == 7 && fabs (p[1].T - (A.step_time + 725)) < 1e-3,
		"idle loop prediction: %d: %d@%.3f %d@%.3f (disp %d)", np, p[0].ev, p[0].T, p[1].ev, p[1].T, A.step_time);

	// whole streams: what the queue starts equals what 21.5 fires (each once), with the horizon of a 120 ms mix-ahead and 100 fps (+ 150 ms)
	// draw, idle, reload, joined into idle, a few idle loops, fire (free), back to idle
	n = 0; sf = 1000;
	s[n].sf = sf++; s[n].frame = 0; s[n].snap = 0; s[n].reset = 1; n++;
	for (f = 1; f <= 3; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	for (f = 30; f <= 40; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	for (f = 6; f <= 29; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	for (i = 0; i < 25; i++) { s[n].sf = sf++; s[n].frame = 30 + i % 11; s[n].snap = 0; s[n].reset = 0; n++; }
	for (i = 0; i < 6; i++) { s[n].sf = sf++; s[n].frame = 4 + i % 2; s[n].snap = 0; s[n].reset = 0; n++; }
	for (f = 30; f <= 36; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	for (i = 0; i < 8; i++) { s[n].sf = sf++; s[n].frame = 4 + i % 2; s[n].snap = 0; s[n].reset = 0; n++; }
	QCompare (d, s, n, 250, "full stream, 250 ms", 8);
	QCompare (d, s, n, 100, "full stream, 100 ms (no lead: nothing ahead of the step)", 0);
	QCompare (d, s, n, 900, "full stream, 900 ms", 8);
	CHECK (cla_qstats.full == 0, "queue never full (%d)", cla_qstats.full);
	// the reload's own events (12, 20.5) are predicted once the reload runs; 29.5 lies after the state's last frame (the joined step into idle
	// fires it): not predicted
	QReset ();
	for (i = 0; i < n; i++)
		QObs (d, s[i].sf, s[i].frame, s[i].snap, s[i].reset, 250);
	{
		int		j, ok = 1;

		for (j = 0; j < g_nstarted; j++)
			if (((g_started[j].ev == 0 || g_started[j].ev == 1) && !g_started[j].pred) || (g_started[j].ev == 8 && g_started[j].pred))
				ok = 0;
		CHECK (ok, "the reload events (12, 20.5) are started from the prediction, 29.5 when observed");
	}

	// a cancelled reload: 6..10, then putaway (41): 12 was predicted (and started) with a 250 ms horizon at 10; it is cancelled at 41
	n = 0; sf = 2000;
	s[n].sf = sf++; s[n].frame = 33; s[n].snap = 0; s[n].reset = 1; n++;
	for (f = 6; f <= 10; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	s[n].sf = sf++; s[n].frame = 41; s[n].snap = 0; s[n].reset = 0; n++;
	QCompare (d, s, n, 350, "cancelled reload", 0);
	CHECK (CountStarted (0, 100.0f * (1995 + 12), 0) == 1 && CountStarted (0, 100.0f * (1995 + 12), 1) == 0,
		"the predicted 12 of the cancelled reload was started and cancelled (%d started)", g_nstarted);
	// a hold inside the reload (11, 11): the predicted 12 is cancelled, then started again (on its new time) when the reload goes on
	n = 0; sf = 3000;
	s[n].sf = sf++; s[n].frame = 33; s[n].snap = 0; s[n].reset = 1; n++;
	for (f = 6; f <= 11; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	s[n].sf = sf++; s[n].frame = 11; s[n].snap = 0; s[n].reset = 0; n++;
	for (f = 12; f <= 14; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	QCompare (d, s, n, 250, "hold in the reload", 0);
	CHECK (g_ncancel_ev >= 1, "the hold cancelled the predicted 12 (%d)", g_ncancel_ev);
	// lost packets: 9, [10 lost], 11, 12: the events of the lost step were predicted; the gap observation confirms them (no second start)
	n = 0; sf = 4000;
	s[n].sf = sf++; s[n].frame = 33; s[n].snap = 0; s[n].reset = 1; n++;
	for (f = 6; f <= 10; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	sf++;
	for (f = 12; f <= 14; f++) { s[n].sf = sf++; s[n].frame = f; s[n].snap = 0; s[n].reset = 0; n++; }
	QCompare (d, s, n, 350, "lost packet in the reload", 1);
	// the free fire state, left after three cycles: the predicted 4.5 beyond the state is cancelled
	n = 0; sf = 5000;
	s[n].sf = sf++; s[n].frame = 33; s[n].snap = 0; s[n].reset = 1; n++;
	for (i = 0; i < 4; i++) { s[n].sf = sf++; s[n].frame = 4 + i % 2; s[n].snap = 0; s[n].reset = 0; n++; }
	s[n].sf = sf++; s[n].frame = 30; s[n].snap = 0; s[n].reset = 0; n++;
	QCompare (d, s, n, 250, "free fire state left", 2);
	// a weapon switch (another declaration): everything unconfirmed of the old one is cancelled
	{
		ranim_def_t	*d2 = Parse ("state idle 0 10 loop\nevent frame 5 sound a/b.wav\n", 47, msg, sizeof(msg));
		int			cancel[CLA_MAX_QUEUE + 8], nc, nobs, ns;
		cla_due_t	start[CLA_MAX_FIRE + CLA_MAX_QUEUE];
		cla_obs_t	o;

		QReset ();
		QObs (d, 6000, 33, 0, 1, 250);
		for (f = 6; f <= 11; f++)
			QObs (d, 6001 + f, f, 0, 0, 250);
		CHECK (Q.n > 0 && Q.e[0].ev >= 0, "queue holds the reload");
		memset (&o, 0, sizeof(o));
		o.serverframe = 6020;
		o.servertime = 602000;
		o.frame = 0;
		o.identity = 2;
		o.force_reset = 1;
		CLA_Observe (&A, d2, &o);
		CLA_QueueObserve (&Q, &A, d2, (float)A.step_time + 250, cancel, &nc, start, &nobs, &ns, CLA_MAX_FIRE + CLA_MAX_QUEUE);
		{
			int		unconf = 0, j;

			for (j = 0; j < g_nstarted; j++)
				if (g_started[j].pred && g_started[j].T > 601900)
					unconf++;
		}
		CHECK (Q.n == 0 && Q.def == d2 && nc >= 1, "weapon switch: queue emptied (%d left), %d cancelled", Q.n, nc);
		free (d2);
	}
	free (d);
	ri.FS_FileGamedir = NULL;
}

// design 24.5 (merge of design 23 into 24.2): eject events fire from the observation only; the prediction and the queue carry sound events alone
static void TestQueueEject (void)
{
	char		msg[300], text[4096];
	ranim_def_t	*d;
	cla_due_t	p[64];
	int			np, i, j, sf, nej = 0, nshot = 0, early = 0, kindbad = 0, predej = 0, startej = 0;

	ri.FS_FileGamedir = StubFileGamedir;
	// the installed Tommy's states (fire: two frames, a loop on its own 0.2 s clock, so one shot per 100 ms server frame)
	_snprintf (text, sizeof(text), "state draw 0 4\nstate fire 4 2 loop free 0.2\nstate reload 6 24\nstate idle 30 11 loop\nstate putaway 41 6\n"
		"event frame 4.17 eject\nevent frame 5.17 eject\nevent frame 4.5 sound a/b.wav\nevent frame 12 sound a/b.wav\n");
	d = Parse (text, 47, msg, sizeof(msg));
	CHECK (d && d->num_events == 4 && d->events[0].kind == RANIM_EV_EJECT && d->events[2].kind == RANIM_EV_SOUND, "eject + sound declaration: %s", msg);
	if (!d)
		return;
	// idle, then the free fire state for 12 server frames (12 shots), then idle: plain observations and the queue side by side
	QReset ();
	sf = 7000;
	QObs (d, sf++, 33, 0, 1, 250);
	for (i = 0; i < 3; i++)
		QObs (d, sf++, 34 + i, 0, 0, 250);
	for (i = 0; i < 12; i++)
	{
		QObs (d, sf++, 4 + i % 2, 0, 0, 250);
		nshot++;
		for (j = 0; j < A.nfire; j++)
			if (d->events[A.fire[j].ev].kind == RANIM_EV_EJECT)
			{
				nej++;
				if (A.fire[j].delay < 0 || A.fire[j].delay >= 100)
					early++;		// T = step_time + delay must lie on the frame being shown, [disp, disp + 100)
			}
		np = CLA_Predict (&A, d, (float)A.step_time, (float)A.step_time + 1000, p, 64);
		for (j = 0; j < np; j++)
			if (d->events[p[j].ev].kind != RANIM_EV_SOUND)
				predej++;
	}
	for (i = 0; i < 4; i++)
		QObs (d, sf++, 30 + i, 0, 0, 250);
	for (j = 0; j < g_nstarted; j++)
		if (d->events[g_started[j].ev].kind != RANIM_EV_SOUND)
			startej++;
	for (j = 0; j < Q.n; j++)
		if (d->events[Q.e[j].ev].kind != RANIM_EV_SOUND)
			kindbad++;
	CHECK (nej == nshot, "one eject event per shot from the observation: %d ejects for %d shots", nej, nshot);
	CHECK (!early, "every eject's T lies on the observed frame's display interval (%d outside)", early);
	CHECK (!predej, "the prediction gives no eject event (%d)", predej);
	CHECK (!startej && !kindbad, "the queue starts and holds no eject event (%d started, %d queued)", startej, kindbad);
	CHECK (g_nstarted > 0, "the sound events still go through the queue (%d started)", g_nstarted);
	free (d);
	ri.FS_FileGamedir = NULL;
}

static void TestHoldBlend40Hz (void)
{
	char		msg[200];
	ranim_def_t	*d = Parse (tommy_text, 47, msg, sizeof(msg));
	cla_obs_t	o;
	ranim_req_t	r;

	CHECK (d != NULL, "40Hz parse: %s", msg);
	if (!d)
		return;
	CHECK (CLA_StepMsec (100, 25) == 100 && CLA_StepMsec (25, 25) == 25 && CLA_StepMsec (10, 25) == 25 && CLA_StepMsec (500, 25) == 100,
		"CLA_StepMsec bounds at 40 Hz");
	CHECK (fabs (CLA_StepFrac (0, 0.0f, 25, 100) - 0.0f) < 1e-5 && fabs (CLA_StepFrac (25, 0.5f, 25, 100) - 0.375f) < 1e-5
		&& fabs (CLA_StepFrac (75, 1.0f, 25, 100) - 1.0f) < 1e-5 && fabs (CLA_StepFrac (-5, 0.0f, 25, 100) - 1.0f) < 1e-5,
		"CLA_StepFrac at 40 Hz");

	/* 40 Hz snapshots (25 ms apart), 10 Hz animation changes (every 4th snapshot -> 100 ms hold blend) */
	CLA_Clear (&A);
	memset (&o, 0, sizeof(o));
	o.frame_msec = 25;
	o.identity = 1;
	/* t=1000: frame 30 (reset) */
	o.serverframe = 1; o.servertime = 1000; o.frame = 30; CLA_Observe (&A, d, &o);
	/* t=1025..1075: hold frame 30 */
	o.serverframe = 2; o.servertime = 1025; o.frame = 30; CLA_Observe (&A, d, &o);
	o.serverframe = 3; o.servertime = 1050; o.frame = 30; CLA_Observe (&A, d, &o);
	o.serverframe = 4; o.servertime = 1075; o.frame = 30; CLA_Observe (&A, d, &o);
	/* t=1100: frame 31 arrives (100 ms since change_time=1000 -> step_msec=100, step_time=1075) */
	o.serverframe = 5; o.servertime = 1100; o.frame = 31; CLA_Observe (&A, d, &o);
	CHECK (A.cls == CLA_CONTINUE && A.step_msec == 100 && A.step_time == 1075, "40Hz change blends over 100 ms");
	/* t=1125: hold frame 31 while step still runs (disp=1100 < 1075+100=1175) -> keeps blending smoothly */
	o.serverframe = 6; o.servertime = 1125; o.frame = 31; CLA_Observe (&A, d, &o);
	CHECK (A.cls == CLA_CONTINUE && A.step_msec == 100, "40Hz mid-blend hold keeps step running");
	CLA_Evaluate (&A, 1125.0f, &r);
	CHECK (r.num_samples == 1 && fabs (r.samples[0].pos - 30.5f) < 1e-4, "40Hz halfway pos %g (expected 30.5)", r.samples[0].pos);

	/* 40 Hz packet loss: dropped hold packets must NOT distort event delay or prediction rate */
	{
		char		evtext[4096];
		ranim_def_t	*de;
		cla_due_t	pred[8];
		int			np, late;

		_snprintf (evtext, sizeof(evtext), "%sevent frame 30.25 sound a/s1.wav\nevent frame 31.25 sound a/s2.wav\n", tommy_text);
		de = Parse (evtext, 47, msg, sizeof(msg));
		CHECK (de != NULL, "40Hz event def parse: %s", msg);
		if (de)
		{
			/* 1) Single hold packet dropped (sf=4 at t=1075 lost, sf=5 at t=1100 arrives with f=31, gap=2) */
			CLA_Clear (&A);
			memset (&o, 0, sizeof(o));
			o.frame_msec = 25; o.identity = 1;
			o.serverframe = 1; o.servertime = 1000; o.frame = 30; CLA_Observe (&A, de, &o);
			o.serverframe = 2; o.servertime = 1025; o.frame = 30; CLA_Observe (&A, de, &o);
			o.serverframe = 3; o.servertime = 1050; o.frame = 30; CLA_Observe (&A, de, &o);
			late = cla_stats.events_late;
			o.serverframe = 5; o.servertime = 1100; o.frame = 31; CLA_Observe (&A, de, &o);
			CHECK (A.gap == 2 && A.step_msec == 100 && A.step_span == 100, "40Hz 1-drop span=%d", A.step_span);
			CHECK (A.nfire == 1 && fabs (A.fire[0].delay - 25.0f) < 0.01f && cla_stats.events_late == late,
				"40Hz 1-drop event delay=%g (expected 25)", A.nfire ? A.fire[0].delay : -999.0f);
			np = CLA_Predict (&A, de, 1175.0f, 1275.0f, pred, 8);
			CHECK (np == 1 && fabs (pred[0].T - 1200.0f) < 0.01f,
				"40Hz 1-drop prediction T=%g (expected 1200)", np ? pred[0].T : -1.0f);

			/* 2) Two hold packets dropped (sf=3,4 lost, sf=5 arrives with gap=3) -> still fires at +25 ms, zero late drops */
			CLA_Clear (&A);
			o.serverframe = 1; o.servertime = 1000; o.frame = 30; CLA_Observe (&A, de, &o);
			o.serverframe = 2; o.servertime = 1025; o.frame = 30; CLA_Observe (&A, de, &o);
			late = cla_stats.events_late;
			o.serverframe = 5; o.servertime = 1100; o.frame = 31; CLA_Observe (&A, de, &o);
			CHECK (A.gap == 3 && A.step_span == 100 && A.nfire == 1 && fabs (A.fire[0].delay - 25.0f) < 0.01f && cla_stats.events_late == late,
				"40Hz 2-drop event delay=%g late=%d", A.nfire ? A.fire[0].delay : -999.0f, cla_stats.events_late - late);

			/* 3) Whole 10 Hz animation step dropped (sf=4..8 lost, sf=9 arrives with f=32, step=2) */
			CLA_Clear (&A);
			o.serverframe = 1; o.servertime = 1000; o.frame = 29; CLA_Observe (&A, de, &o);
			o.serverframe = 5; o.servertime = 1100; o.frame = 30; CLA_Observe (&A, de, &o); /* step_time=1075, step_msec=100 */
			o.serverframe = 6; o.servertime = 1125; o.frame = 30; CLA_Observe (&A, de, &o); /* StepRuns */
			o.serverframe = 7; o.servertime = 1150; o.frame = 30; CLA_Observe (&A, de, &o); /* StepRuns */
			late = cla_stats.events_late;
			o.serverframe = 13; o.servertime = 1300; o.frame = 32; CLA_Observe (&A, de, &o); /* disp=1275, span=200 */
			CHECK (A.step == 2 && A.step_msec == 100 && A.step_span == 200 && A.nfire == 2 && cla_stats.events_late == late,
				"40Hz full-step-drop span=%d nfire=%d", A.step_span, A.nfire);
			CHECK (A.nfire == 2 && fabs (A.fire[0].when - (-75.0f)) < 0.01f && fabs (A.fire[1].delay - 25.0f) < 0.01f,
				"40Hz full-step-drop times (%g, %g)", A.nfire > 0 ? A.fire[0].when : -999.0f, A.nfire > 1 ? A.fire[1].delay : -999.0f);
			free (de);
		}
	}
	free (d);
}

int main (void)
{
	printf ("parser\n");
	TestParser ();
	printf ("tracker: Tommy gun\n");
	TestTommy ();
	printf ("tracker: lost packets\n");
	TestLostPackets ();
	printf ("tracker: classes\n");
	TestClasses ();
	printf ("tracker: streams\n");
	TestStreams ();
	printf ("request frames\n");
	TestFrames ();
	printf ("fades (A2)\n");
	TestFades ();
	printf ("states auto\n");
	TestAuto ();
	printf ("blend lookup, free -> idle chains\n");
	TestChains ();
	printf ("skin line\n");
	TestSkin ();
	TestHash ();
	printf ("animation events (sound sets, design log 21.5)\n");
	TestEvents ();
	TestEject ();
	printf ("event prediction and queue (design 24.2)\n");
	TestQueue ();
	TestQueueEject ();
	printf ("40 Hz hold-time animation blending\n");
	TestHoldBlend40Hz ();
	printf ("%d checks, %d failures\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
