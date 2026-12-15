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
 * kpperf.c: the perf area's window events (new in this engine, not in the original game).
 *
 * Every perf_window seconds (default 10) one wide event, perf.window, says how the frames of that window went: their count
 * and rate, the average and the 50th/95th/99th percentile and worst frame time, the frames over perf_hitch_ms, and where
 * the time of an average frame went (server, game, client, renderer), and the 50th/95th/99th percentile of the time from
 * one buffer swap to the next (with vsync the swap waits for the display, so that is close to the display's cadence;
 * without it, it is when the frames were handed over), and the window message pumps: the most time one frame spent in
 * them and their total, and the most messages (all, and raw input) one frame had. It is written when a window is over; a map load
 * starts a fresh one (its frames would be one long hitch). Collected only while something wants perf at info (the log
 * ring does by default: a crash report then has the recent windows); the cost is a few counter reads per frame.
 */
#include "qcommon.h"

#define PERF_MAX_SAMPLES	8192		// frame times kept per window for the percentiles (beyond that only sum and max)

int		perf_on;					// set each frame: perf windows are being collected
double	perf_real_ms, perf_clock_ms, perf_cmd_real_ms, perf_cmd_ms;	// the clocks' check (cl_main.c), see Perf_Report
double	perf_pump_us, perf_pump2_us;	// running totals: the time in the main loop's message pump and in the pumps inside a frame
unsigned	perf_msgs, perf_msgs_raw, perf_msgs_move, perf_msgs_key;	// running totals: window messages dispatched, and by kind
double	perf_game_s, perf_ref_s;	// this frame's game (ge->RunFrame) and renderer (SCR_UpdateScreen) seconds (sv_main.c, cl_main.c)

static cvar_t	*perf_window, *perf_hitch_ms;
static double	win_start, last_frame;
static double	sum_s, max_s, sv_s, game_s, cl_s, ref_s;
static int		frames, hitches, nsamples;
static float	samples[PERF_MAX_SAMPLES];
static float	present_samples[PERF_MAX_SAMPLES];	// ms between buffer swaps
static int		npresent;
static double	last_present;						// ms; 0 = none yet in this window
static double	pump_last_us, pump_sum_us, pump_max_us;	// the message pumps: the running total at the last frame's end, the window's sum and its worst frame
static unsigned	msgs_last, raw_last;				// the message totals at the last frame's end
static unsigned	msgs_max, raw_max;					// the most messages (all, raw input) in one frame of the window

void Perf_Init (void)
{
	perf_window = Cvar_Get ("perf_window", "10", 0);
	perf_hitch_ms = Cvar_Get ("perf_hitch_ms", "50", 0);
}

// a fresh window (after a map load, or when collecting starts)
void Perf_Reset (void)
{
	win_start = last_frame = KPLog_Time ();
	sum_s = max_s = sv_s = game_s = cl_s = ref_s = 0;
	frames = hitches = nsamples = 0;
	npresent = 0;
	last_present = 0;
	pump_last_us = perf_pump_us + perf_pump2_us;
	pump_sum_us = pump_max_us = 0;
	msgs_last = perf_msgs;
	raw_last = perf_msgs_raw;
	msgs_max = raw_max = 0;
	perf_real_ms = perf_clock_ms = perf_cmd_real_ms = perf_cmd_ms = 0;
}

static int CompareFloats (const void *a, const void *b)
{
	float	x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

static float PercentileOf (const float *v, int n, int p)
{
	return n ? v[(n - 1) * p / 100] : 0;
}

static float Percentile (int p)
{
	return PercentileOf (samples, nsamples, p);
}

// the screen's buffer swap is over (the client, once per frame drawn): the time since the one before goes into the window
void Perf_Present (double ms)
{
	if (!perf_on)
		return;
	if (last_present && npresent < PERF_MAX_SAMPLES)
		present_samples[npresent++] = (float)(ms - last_present);
	last_present = ms;
}

static void Perf_Report (double now)
{
	cvar_t	*mapname = Cvar_Get ("mapname", "", 0);
	double	secs = now - win_start;
	// the client's clock and the time its commands cover, against the performance counter: 1 = they keep real time
	// (0 = less than a second of running game in the window). Both are whole milliseconds a frame, so a fault in how
	// those are counted shows here as a rate
	double	clock_rate = perf_real_ms >= 1000 ? perf_clock_ms / perf_real_ms : 0;
	double	cmd_rate = perf_cmd_real_ms >= 1000 ? perf_cmd_ms / perf_cmd_real_ms : 0;

	if (!frames || secs <= 0)
		return;
	qsort (samples, nsamples, sizeof(samples[0]), CompareFloats);
	qsort (present_samples, npresent, sizeof(present_samples[0]), CompareFloats);
	KPLOG (LA_PERF, LL_INFO, "perf.window", "seconds=%.1f frames=%d fps=%.1f frame_ms=%.2f p50_ms=%.2f p95_ms=%.2f p99_ms=%.2f max_ms=%.2f"
		" hitches=%d hitch_ms=%d sv_ms=%.2f game_ms=%.2f cl_ms=%.2f ref_ms=%.2f"
		" present_p50_ms=%.2f present_p95_ms=%.2f present_p99_ms=%.2f clock_rate=%.3f cmd_rate=%.3f"
		" pump_max_ms=%.2f pump_sum_ms=%.2f msgs_max=%u raw_msgs_max=%u map=%s",
		secs, frames, frames / secs, sum_s * 1000.0 / frames, Percentile (50), Percentile (95), Percentile (99), max_s * 1000.0,
		hitches, (int)perf_hitch_ms->value, (sv_s - game_s) * 1000.0 / frames, game_s * 1000.0 / frames, (cl_s - ref_s) * 1000.0 / frames,
		ref_s * 1000.0 / frames, PercentileOf (present_samples, npresent, 50), PercentileOf (present_samples, npresent, 95),
		PercentileOf (present_samples, npresent, 99), clock_rate, cmd_rate, pump_max_us * 0.001, pump_sum_us * 0.001, msgs_max, raw_max,
		KPLog_Q (mapname->string[0] ? mapname->string : "-"));
	if ((clock_rate && (clock_rate < 0.98 || clock_rate > 1.02)) || (cmd_rate && (cmd_rate < 0.98 || cmd_rate > 1.02)))
		KPLOG (LA_PERF, LL_WARN, "perf.rate", "clock_rate=%.3f cmd_rate=%.3f seconds=%.1f fps=%.1f", clock_rate, cmd_rate,
			perf_real_ms * 0.001, frames / secs);
}

// start of a host frame: the previous frame's time goes into the window; a window that is over is reported
void Perf_FrameStart (void)
{
	double	now, dt;
	int		was = perf_on;

	perf_on = perf_window && perf_window->value > 0 && KPLOG_ON (LA_PERF, LL_INFO);
	if (!perf_on)
		return;
	now = KPLog_Time ();
	if (!was)
	{
		Perf_Reset ();
		return;
	}
	dt = now - last_frame;
	last_frame = now;
	frames++;
	sum_s += dt;
	if (dt > max_s)
		max_s = dt;
	if (dt * 1000.0 >= perf_hitch_ms->value)
		hitches++;
	if (nsamples < PERF_MAX_SAMPLES)
		samples[nsamples++] = (float)(dt * 1000.0);
	if (now - win_start >= perf_window->value)
	{
		// the main loop's pump before this frame is this frame's (Perf_FrameParts), so those totals stay as they are
		double		pump = pump_last_us;
		unsigned	msgs = msgs_last, raw = raw_last;

		Perf_Report (now);
		Perf_Reset ();
		pump_last_us = pump;
		msgs_last = msgs;
		raw_last = raw;
	}
}

// the server's and the client's parts of this frame (Qcommon_Frame), with the game's and the renderer's shares
void Perf_FrameParts (double sv, double cl)
{
	if (!perf_on)
		return;
	sv_s += sv;
	cl_s += cl;
	game_s += perf_game_s;
	ref_s += perf_ref_s;
	perf_game_s = perf_ref_s = 0;
	{
		// the message pumps of this frame (the main loop's before it, and those inside it) and the messages they brought
		double		total = perf_pump_us + perf_pump2_us, pump = total - pump_last_us;
		unsigned	msgs = perf_msgs - msgs_last, raw = perf_msgs_raw - raw_last;

		pump_last_us = total;
		msgs_last = perf_msgs;
		raw_last = perf_msgs_raw;
		pump_sum_us += pump;
		if (pump > pump_max_us)
			pump_max_us = pump;
		if (msgs > msgs_max)
			msgs_max = msgs;
		if (raw > raw_max)
			raw_max = raw;
	}
}
