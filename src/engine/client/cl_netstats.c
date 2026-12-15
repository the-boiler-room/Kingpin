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
 * cl_netstats.c: the connection's quality as wide events.
 *
 * Every perf_window seconds of a running game (default 10) one event, net.window, says how the connection went from this
 * client's side: packets sent and received, the gaps between our commands, how much of the time cl_async held us at the
 * idle rate, the ack delay (a server frame received to the first command that acknowledges it: what the server adds to the
 * ping it computes for us, cl->ping, which the game DLL sees as client->ping and a mod's anti-lag may rewind by), the
 * netgraph's round trip, dropped incoming packets, prediction misses, and the fire presses with the time to the packet
 * that carried them. Each press is also a debug event, net.shot.
 *
 * The events are in the perf area, so like perf.window they go to the log file and the ring but not to the console at the
 * default con_loglevel. Collected while something wants perf at info; the cost is a few counters per packet.
 */
#include "client.h"

#define NS_MAX	4096		// samples kept per window and kind (beyond that only the sums and maxima)

typedef struct
{
	float	v[NS_MAX];
	int		n, count;
	double	sum, sumsq, max;
} series_t;

static int		ns_on;
static int		on_since;		// cls.realtime when collecting began: older commands (the connection) give no round trip
static double	win_start, last_sent;
static int		sent, recvd, drops_in, misses, miss_max, idle_ms;
static series_t	gaps, acks, rtts, shots;

// the newest valid server frame not yet acknowledged by a command
static int		ack_frame = -1;
static double	ack_frame_t;

// a fire press not yet carried by a command
static int		shot_pending;
static double	shot_t;
static float	last_ack_ms, last_rtt_ms;

int		cl_netstats_early;		// cl_main.c: this command goes out ahead of its schedule (cl_async's instant shot)

static void S_Add (series_t *s, double v)
{
	if (s->n < NS_MAX)
		s->v[s->n++] = (float)v;
	s->count++;
	s->sum += v;
	s->sumsq += v * v;
	if (v > s->max)
		s->max = v;
}

static int CompareFloats (const void *a, const void *b)
{
	float	x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

static float S_P50 (series_t *s)
{
	if (!s->n)
		return 0;
	qsort (s->v, s->n, sizeof(s->v[0]), CompareFloats);
	return s->v[(s->n - 1) / 2];
}

static float S_Avg (series_t *s)
{
	return s->count ? (float)(s->sum / s->count) : 0;
}

static float S_Dev (series_t *s)
{
	double	m, var;

	if (!s->count)
		return 0;
	m = s->sum / s->count;
	var = s->sumsq / s->count - m * m;
	return var > 0 ? (float)sqrt (var) : 0;
}

// a fresh window (a map load, a new connection, or when collecting starts)
void CL_NetStats_Reset (void)
{
	win_start = KPLog_Time ();
	last_sent = 0;
	sent = recvd = drops_in = misses = miss_max = idle_ms = 0;
	memset (&gaps, 0, sizeof(gaps));
	memset (&acks, 0, sizeof(acks));
	memset (&rtts, 0, sizeof(rtts));
	memset (&shots, 0, sizeof(shots));
	ack_frame = -1;
	shot_pending = 0;
}

static void CL_NetStats_Report (double now)
{
	char	mapname[MAX_QPATH], *m = cl.configstrings ? cl.configstrings[CL_CS_MODELS()+1] : "";		// "maps/kpdm1.bsp"
	double	secs = now - win_start;
	float	gap_p50 = S_P50 (&gaps), ack_p50 = S_P50 (&acks), shot_p50 = S_P50 (&shots);

	if (secs <= 0 || (!sent && !recvd))
		return;
	if (!strncmp (m, "maps/", 5))
		m += 5;
	strncpy (mapname, m, sizeof(mapname) - 1);
	mapname[sizeof(mapname) - 1] = 0;
	if (strlen (mapname) > 4 && !Q_stricmp (mapname + strlen (mapname) - 4, ".bsp"))
		mapname[strlen (mapname) - 4] = 0;
	KPLOG (LA_PERF, LL_INFO, "net.window", "seconds=%.1f sent_pps=%.1f recv_pps=%.1f cmd_gap_p50_ms=%.1f cmd_gap_max_ms=%.1f"
		" idle_share=%.2f ack_delay_avg_ms=%.1f ack_delay_p50_ms=%.1f ack_delay_max_ms=%.1f rtt_avg_ms=%.1f rtt_jitter_ms=%.1f"
		" rtt_max_ms=%.0f drops_in=%d pred_misses=%d pred_miss_max=%.1f shots=%d shot_send_p50_ms=%.1f shot_send_max_ms=%.1f"
		" async=%d maxfps=%d server=%s map=%s",
		secs, sent / secs, recvd / secs, gap_p50, gaps.max, idle_ms / (secs * 1000.0), S_Avg (&acks), ack_p50, acks.max,
		S_Avg (&rtts), S_Dev (&rtts), rtts.max, drops_in, misses, miss_max * 0.125f, shots.count, shot_p50, shots.max,
		(int)Cvar_VariableValue ("cl_async"), (int)Cvar_VariableValue ("cl_maxfps"),
		KPLog_Q (NET_AdrToString (cls.netchan.remote_address)), KPLog_Q (mapname[0] ? mapname : "-"));
}

// each client frame: collect while the game runs; report a window that is over
void CL_NetStats_Frame (void)
{
	int		was = ns_on;
	double	now;
	float	window = Cvar_VariableValue ("perf_window");

	ns_on = window > 0 && cls.state == ca_active && !cl.attractloop && KPLOG_ON (LA_PERF, LL_INFO);
	if (!ns_on)
		return;
	now = KPLog_Time ();
	if (!was)
	{
		on_since = cls.realtime;
		CL_NetStats_Reset ();
		return;
	}
	if (now - win_start >= window)
	{
		CL_NetStats_Report (now);
		CL_NetStats_Reset ();
	}
}

// a packet from the server was accepted (cl_main.c, after Netchan_Process)
void CL_NetStats_Received (void)
{
	int		i;

	if (!ns_on)
		return;
	recvd++;
	drops_in += cls.netchan.dropped;
	// the netgraph's round trip: the command this packet acknowledges, sent how long ago
	i = cls.netchan.incoming_acknowledged & (CMD_BACKUP-1);
	if (cl.cmd_time[i] >= on_since && cls.realtime >= cl.cmd_time[i])
	{
		last_rtt_ms = (float)(cls.realtime - cl.cmd_time[i]);
		S_Add (&rtts, last_rtt_ms);
	}
}

// a valid frame was parsed (cl_ents.c): the server times its ping from sending it to our first command that names it
void CL_NetStats_ServerFrame (int serverframe)
{
	if (!ns_on)
		return;
	ack_frame = serverframe;
	ack_frame_t = KPLog_Time ();
}

// a command went out (cl_input.c, after Netchan_Transmit); lastframe is the frame it acknowledges (-1: none)
void CL_NetStats_Sent (int lastframe, int buttons)
{
	double	now;

	if (!ns_on)
		return;
	now = KPLog_Time ();
	sent++;
	if (last_sent > 0)
		S_Add (&gaps, (now - last_sent) * 1000.0);
	last_sent = now;
	if (ack_frame >= 0 && lastframe == ack_frame)
	{
		last_ack_ms = (float)((now - ack_frame_t) * 1000.0);
		S_Add (&acks, last_ack_ms);
		ack_frame = -1;
	}
	if (shot_pending && (buttons & BUTTON_ATTACK))
	{
		double	ms = (now - shot_t) * 1000.0;

		S_Add (&shots, ms);
		KPLOG (LA_PERF, LL_DEBUG, "net.shot", "frame=%d send_ms=%.1f early=%d ack_delay_ms=%.1f rtt_ms=%.0f",
			cl.frame.serverframe, ms, cl_netstats_early, last_ack_ms, last_rtt_ms);
		shot_pending = 0;
	}
}

// the fire button went down: from the key event (keys.c), or from +attack itself when no key event came first (a
// stuffed or typed +attack)
void CL_NetStats_FirePressed (qboolean from_key)
{
	if (!ns_on)
		return;
	if (!from_key && shot_pending)
		return;		// the key event already timed this press
	shot_pending = 1;
	shot_t = KPLog_Time ();
}

// the server's position for us differed from the predicted one (cl_pred.c); len in 1/8 units, as the check computes it
void CL_NetStats_PredictionMiss (int len)
{
	if (!ns_on)
		return;
	misses++;
	if (len > miss_max)
		miss_max = len;
}

// cl_async held this frame at the idle rate (cl_main.c)
void CL_NetStats_Idle (int ms)
{
	if (ns_on)
		idle_ms += ms;
}
