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

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "snd_fxcore.h"
#include "../qcommon/kp_svopts.h"

/* KPX s_jump_timing: immediate client-predicted jump sound + FIFO server-echo deduplication */
static sndfx_jump_dedup_t	cl_jump_dedup;
static int					cl_jump_pred_seq = -1;
static int					cl_jump_last_play_ms = 0;
static int					cl_jump_pred_held = 0;
static struct sfx_s			*cl_jump_sfx[3];
static int					cl_jump_sfx_count = 0;
static qboolean				cl_jump_sfx_scanned = false;

void CL_JumpPredictReset (void)
{
	SNDFX_JumpDedupReset (&cl_jump_dedup);
	cl_jump_pred_seq = -1;
	cl_jump_last_play_ms = 0;
	cl_jump_pred_held = 0;
	cl_jump_sfx[0] = cl_jump_sfx[1] = cl_jump_sfx[2] = NULL;
	cl_jump_sfx_count = 0;
	cl_jump_sfx_scanned = false;
}

int CL_PredJumpHeld (void)
{
	return cl_jump_pred_held;
}

static void CL_JumpPredictScanPrecache (void)
{
	int	i, max_s, cs_s;

	if (cl_jump_sfx_scanned || !cl.refresh_prepped || !cl.configstrings || !cl.sound_precache)
		return;
	cl_jump_sfx_scanned = true;
	cl_jump_sfx_count = 0;
	max_s = CL_MAX_SOUNDS ();
	cs_s = CL_CS_SOUNDS ();
	for (i = 1; i < max_s && cl_jump_sfx_count < 3; i++)
	{
		const char *nm = cl.configstrings[cs_s + i];
		if (!nm || !nm[0] || !cl.sound_precache[i])
			continue;
		if (!Q_strcasecmp ((char *)nm, "*jump1.wav")
			|| !Q_strcasecmp ((char *)nm, "*jump2.wav")
			|| !Q_strcasecmp ((char *)nm, "*jump3.wav"))
		{
			cl_jump_sfx[cl_jump_sfx_count++] = cl.sound_precache[i];
		}
	}
}

static void CL_JumpPredictPlayLocal (void)
{
	int	idx;

	if (cl.attractloop || cls.state != ca_active || !S_JumpTimingEnabled ())
		return;
	if (!cl_jump_sfx_scanned)
		CL_JumpPredictScanPrecache ();
	if (cl_jump_sfx_count <= 0)
		return;
	if (cl_jump_last_play_ms > 0 && cls.realtime >= cl_jump_last_play_ms
		&& cls.realtime - cl_jump_last_play_ms < 80)
		return;

	idx = (cl_jump_sfx_count > 1) ? (rand () % cl_jump_sfx_count) : 0;
	if (!cl_jump_sfx[idx])
		return;

	S_StartSound (NULL, cl.playernum + 1, CHAN_VOICE, cl_jump_sfx[idx], 1.0f, ATTN_NORM, 0.0f);
	SNDFX_JumpDedupRecord (&cl_jump_dedup, cls.realtime);
	cl_jump_last_play_ms = cls.realtime;
}

qboolean CL_JumpSfx_ConsumeServerEcho (const char *soundname)
{
	if (!soundname || !SNDFX_IsPlayerJumpSound (soundname))
		return false;
	return SNDFX_JumpDedupConsume (&cl_jump_dedup, cls.realtime, SNDFX_JUMP_DEDUP_WINDOW_MS) ? true : false;
}


/*
===================
CL_UpdateKickAirlockFromFrame

Tracks authoritative Crash kick air-control lock ("\x7Fp ckicklock <0|1>") across server frames:
clears on death / non-PM_NORMAL or once PMF_ON_GROUND is restored after leaving ground.
===================
*/
static void CL_UpdateKickAirlockFromFrame (void)
{
	if (!cl.kpx_kick_airlock)
		return;
	if (cl.frame.playerstate.pmove.pm_type != PM_NORMAL)
	{
		cl.kpx_kick_airlock = false;
		cl.kpx_kick_airlock_airborne = false;
	}
	else if (!(cl.frame.playerstate.pmove.pm_flags & PMF_ON_GROUND))
	{
		cl.kpx_kick_airlock_airborne = true;
	}
	else if (cl.kpx_kick_airlock_airborne)
	{
		cl.kpx_kick_airlock = false;
		cl.kpx_kick_airlock_airborne = false;
	}
}

static void CL_ApplyKickAirlockPreStep (pmove_t *pm, qboolean *airlock, qboolean *airborne)
{
	if (!*airlock)
		return;
	if (pm->s.pm_type != PM_NORMAL)
	{
		*airlock = false;
		*airborne = false;
		return;
	}
	if (pm->s.pm_flags & PMF_ON_GROUND)
	{
		if (*airborne)
		{
			*airlock = false;
			*airborne = false;
		}
		return;
	}
	*airborne = true;
	pm->cmd.forwardmove = 0;
	pm->cmd.sidemove = 0;
	pm->cmd.upmove = 0;
}

static void CL_UpdateKickAirlockPostStep (const pmove_t *pm, qboolean *airlock, qboolean *airborne)
{
	if (!*airlock)
		return;
	if (pm->s.pm_type != PM_NORMAL)
	{
		*airlock = false;
		*airborne = false;
	}
	else if (!(pm->s.pm_flags & PMF_ON_GROUND))
	{
		*airborne = true;
	}
	else if (*airborne)
	{
		*airlock = false;
		*airborne = false;
	}
}

/*
===================
CL_CheckPredictionError
===================
*/
void CL_CheckPredictionError (void)
{
	int			frame;
	int			delta[3];
	int			i;
	int			len;
	unsigned int ack_cmd;
	frame_t		*oldframe;

	CL_UpdateKickAirlockFromFrame ();

	if (!cl_predict->value || (cl.frame.playerstate.pmove.pm_flags & PMF_NO_PREDICTION))
		return;

	// calculate the last usercmd_t we sent that the server has processed
	ack_cmd = CL_AckedCmdSeq (cls.netchan.incoming_acknowledged);
	if (!cl.has_acked_cmd_seq)
	{
		VectorClear (cl.prediction_error);
		return;
	}
	frame = (int)(ack_cmd & (CMD_BACKUP - 1));

	// compare what the server returned with what we had predicted it to be
	VectorSubtract (cl.frame.kpx_pm_origin, cl.predicted_origins32[frame], delta);

	// save the prediction error for interpolation
	len = abs(delta[0]) + abs(delta[1]) + abs(delta[2]);
	if (len > 640)	// 80 world units
	{	// a teleport or something
		VectorClear (cl.prediction_error);
	}
	else
	{
		if (cl_showmiss->value && (delta[0] || delta[1] || delta[2]) )
			Com_Printf ("prediction miss on %i: %i %i %i\n", cl.frame.serverframe,
			delta[0], delta[1], delta[2]);

		if (len)
			CL_NetStats_PredictionMiss (len);		// net.window (cl_netstats.c)
		VectorCopy (cl.frame.kpx_pm_origin, cl.predicted_origins32[frame]);
		for (i=0 ; i<3 ; i++)
		{
			int v = cl.frame.kpx_pm_origin[i];
			cl.predicted_origins[frame][i] = (short)((v < -32768) ? -32768 : (v > 32767 ? 32767 : v));
		}

		// Wave 2 B6: accumulate into exponential prediction-error smoother, magnitude-clamped <= 24u
		if (len)
		{
			float	err_len;
			for (i=0 ; i<3 ; i++)
				cl.prediction_error[i] += delta[i]*0.125f;
			err_len = VectorLength (cl.prediction_error);
			if (err_len > 24.0f)
			{
				float scale = 24.0f / err_len;
				VectorScale (cl.prediction_error, scale, cl.prediction_error);
			}
		}
	}

	oldframe = &cl.frames[(cl.frame.serverframe - 1) & CL_UpdateMask ()];
	if (oldframe->serverframe == cl.frame.serverframe - 1 && (oldframe->playerstate.pmove.pm_flags & PMF_NO_PREDICTION))
		VectorClear (cl.prediction_error);
}

/* Wave 2 B6: zero-wire P32 moving & rotating SOLID_BSP door/lift velocity cache for CL_PredictMovement */
#define CL_MAX_PRED_MOVERS	64

typedef struct
{
	int		entnum;
	vec3_t	vel;
	vec3_t	avel;
} cl_pred_mover_t;

static cl_pred_mover_t	cl_pred_movers_list[CL_MAX_PRED_MOVERS];
static int				cl_pred_mover_count = 0;
static float			cl_pred_mover_elapsed = 0.0f;
static qboolean			cl_pred_mover_active = false;

static float CL_AngleDeltaDeg (float from, float to)
{
	float d = fmodf (to - from, 360.0f);
	if (d > 180.0f)
		d -= 360.0f;
	else if (d < -180.0f)
		d += 360.0f;
	return d;
}

static qboolean CL_PredMoverVel (int entnum, vec3_t out_vel, vec3_t out_avel)
{
	int i;

	if (!cl_pred_mover_active || cl_pred_mover_count <= 0)
		return false;
	for (i = 0; i < cl_pred_mover_count; i++)
	{
		if (cl_pred_movers_list[i].entnum == entnum)
		{
			if (out_vel)
				VectorCopy (cl_pred_movers_list[i].vel, out_vel);
			if (out_avel)
				VectorCopy (cl_pred_movers_list[i].avel, out_avel);
			return true;
		}
	}
	return false;
}

static void CL_CollectPredMovers (void)
{
	int i;

	cl_pred_mover_count = 0;
	cl_pred_mover_elapsed = 0.0f;
	cl_pred_mover_active = false;

	if (!cl_pred_movers || !cl_pred_movers->value || !CL_KPXClientOptsAllowed () || !cl_ent_hist || cl_max_entities <= 0)
		return;

	for (i = 0; i < cl.frame.num_entities && cl_pred_mover_count < CL_MAX_PRED_MOVERS; i++)
	{
		int num = (cl.frame.parse_entities + i) & cl_parse_entities_mask;
		const entity_state_t *ent = &cl_parse_entities[num];
		const cent_hist_ring_t *ring;
		const cent_hist_t *cur, *prev;
		float dt_s, lin_spd, ang_spd;
		vec3_t vel, avel;
		qboolean has_lin, has_ang;
		int k;

		if (ent->solid != 31 || ent->number <= 0 || ent->number >= cl_max_entities)
			continue;
		ring = &cl_ent_hist[ent->number];
		if (ring->count < 2)
			continue;
		cur = &ring->slots[ring->head];
		prev = &ring->slots[(ring->head - 1) & (CENT_HIST_SIZE - 1)];
		if (cur->serverframe != cl.frame.serverframe || cur->reset_gen != prev->reset_gen)
			continue;
		dt_s = (float)(cur->servertime - prev->servertime) * 0.001f;
		if (dt_s < 0.010f || dt_s > 0.500f)
			continue;

		VectorSubtract (cur->origin, prev->origin, vel);
		VectorScale (vel, 1.0f / dt_s, vel);
		lin_spd = VectorLength (vel);
		has_lin = (lin_spd > 0.5f && lin_spd <= 1200.0f) ? true : false;
		if (!has_lin)
			VectorClear (vel);

		for (k = 0; k < 3; k++)
			avel[k] = CL_AngleDeltaDeg (prev->angles[k], cur->angles[k]) / dt_s;
		ang_spd = VectorLength (avel);
		has_ang = (ang_spd > 1.0f && ang_spd <= 360.0f) ? true : false;
		if (!has_ang)
			VectorClear (avel);

		if (!has_lin && !has_ang)
			continue;

		cl_pred_movers_list[cl_pred_mover_count].entnum = ent->number;
		VectorCopy (vel, cl_pred_movers_list[cl_pred_mover_count].vel);
		VectorCopy (avel, cl_pred_movers_list[cl_pred_mover_count].avel);
		cl_pred_mover_count++;
	}

	if (cl_pred_mover_count > 0)
		cl_pred_mover_active = true;
}


/*
====================
CL_SoftCollTeam

KPX bm_team_softcoll: the local player's team bit (RF2_TEAM1 / RF2_TEAM2, set by a KPX game DLL on teamplay players), or 0 when the
option is off (on a non-KPX server it resolves to the stock 0, kp_svopts.c) or the player has no team. Teammates are then not solid to
the prediction, as the server's Pmove lets them pass; the gentle separation push is the server's, applied to the velocity it sends
(predicting it here too would push twice and show as prediction misses).
====================
*/
static int CL_SoftCollTeam (void)
{
	static int	cache_time = -1, cache_frame = -1, cache_bits;
	int		bits;

	// one resolution per client frame: the movement traces call this many times
	if (cache_time == cls.realtime && cache_frame == cl.frame.serverframe)
		return cache_bits;
	cache_time = cls.realtime;
	cache_frame = cl.frame.serverframe;
	cache_bits = 0;
	if (!cl_entities || cl.playernum < 0 || cl.playernum + 1 >= cl_max_entities || !KP_OptEnabled ("bm_team_softcoll"))
		return 0;
	bits = cl_entities[cl.playernum + 1].current.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
	if (bits != RF2_TEAM1 && bits != RF2_TEAM2)
		return 0;
	return cache_bits = bits;
}

/*
====================
CL_ClipMoveToEntities

Clips the trace against the solid entities, under the contents mask given and leaving out the entity numbered ignore.
====================
*/
void CL_ClipMoveToEntities ( vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, trace_t *tr, int mask, int ignore )
{
	int			i, x, zd, zu;
	trace_t		trace;
	int			headnode;
	float		*angles;
	entity_state_t	*ent;
	int			num;
	cmodel_t		*cmodel;
	vec3_t		bmins, bmaxs;
	int			soft_team = CL_SoftCollTeam ();
	int			max_clients = CL_MAX_CLIENTS ();

	for (i=0 ; i<cl.frame.num_entities ; i++)
	{
		num = (cl.frame.parse_entities + i)&cl_parse_entities_mask;
		ent = &cl_parse_entities[num];

		if (!ent->solid)
			continue;

		if (ent->number == ignore)
			continue;

		if (ent->solid == 31)
		{	// special value for bmodel
			if (cl_model_clip_gen != CM_MapGeneration ())
				continue;
			cmodel = cl.model_clip[ent->modelindex];
			if (!cmodel)
				continue;
			headnode = cmodel->headnode;
			angles = ent->angles;
		}
		else
		{	// encoded bbox
			x = 8*(ent->solid & 31);
			zd = 8*((ent->solid>>5) & 31);
			zu = 8*((ent->solid>>10) & 63) - 32;

			// KPX bm_team_softcoll: pass through teammates side-by-side while keeping heads solid from above
			if (soft_team && ent->number >= 1 && ent->number <= max_clients
				&& (ent->renderfx2 & (RF2_TEAM1 | RF2_TEAM2)) == soft_team
				&& start[2] + mins[2] < ent->origin[2] + zu - 8.0f
				&& ent->origin[2] - zd < start[2] + maxs[2] - 8.0f)
				continue;

			bmins[0] = bmins[1] = -x;
			bmaxs[0] = bmaxs[1] = x;
			bmins[2] = -zd;
			bmaxs[2] = zu;

			headnode = CM_HeadnodeForBox (bmins, bmaxs);
			angles = vec3_origin;	// boxes don't rotate
		}

		if (tr->allsolid)
			return;

		{
			vec3_t clip_org, clip_ang, mvel, mavel;
			VectorCopy (ent->origin, clip_org);
			VectorCopy (angles, clip_ang);
			if (ent->solid == 31 && cl_pred_mover_active && cl_pred_mover_elapsed > 0.0f
				&& CL_PredMoverVel (ent->number, mvel, mavel))
			{
				VectorMA (clip_org, cl_pred_mover_elapsed, mvel, clip_org);
				VectorMA (clip_ang, cl_pred_mover_elapsed, mavel, clip_ang);
			}
			trace = CM_TransformedBoxTrace (start, end,
				mins, maxs, headnode, mask,
				clip_org, clip_ang);
		}

		if (trace.allsolid || trace.startsolid ||
		trace.fraction < tr->fraction)
		{
			trace.ent = (struct edict_s *)ent;
		 	if (tr->startsolid)
			{
				*tr = trace;
				tr->startsolid = true;
			}
			else
				*tr = trace;
		}
		else if (trace.startsolid)
			tr->startsolid = true;
	}
}


/*
================
CL_PMTrace
================
*/
trace_t		CL_PMTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t	t;

	// check against world
	t = CM_BoxTrace (start, end, mins, maxs, 0, MASK_PLAYERSOLID | (pm_trace_mask_extra * 0x38));
	if (t.fraction < 1.0)
		t.ent = (struct edict_s *)1;

	// check all other solid models
	if (pm_trace_clip_ents)
		CL_ClipMoveToEntities (start, mins, maxs, end, &t, MASK_PLAYERSOLID, cl.playernum+1);

	return t;
}

/*
================
CL_FlareTrace

Single-pass visual occlusion trace for lightflares and sun flares.
Clips against opaque world/window geometry and solid entities (including bmodel doors),
while skipping invisible playerclip/ladder volumes and see-through alpha brushes/entities
per-brush inside CM_BoxTraceEx so flush clip/alpha brushes can never step the ray through walls.
================
*/
trace_t		CL_FlareTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	const int	mask = MASK_SOLID | CONTENTS_MONSTER;
	const int	reject = CONTENTS_ALPHA | CONTENTS_LADDER | CONTENTS_PLAYERCLIP;
	trace_t		t;

	t = CM_BoxTraceEx (start, end, mins, maxs, 0, mask, reject);
	if (t.fraction < 1.0f)
		t.ent = (struct edict_s *)1;

	if (pm_trace_clip_ents && !t.allsolid)
	{
		int				i, num, x, zd, zu, headnode;
		entity_state_t	*ent;
		cmodel_t		*cmodel;
		vec3_t			bmins, bmaxs;
		float			*angles;
		trace_t			trace;

		for (i = 0; i < cl.frame.num_entities; i++)
		{
			num = (cl.frame.parse_entities + i) & cl_parse_entities_mask;
			ent = &cl_parse_entities[num];

			if (!ent->solid || ent->number == cl.playernum + 1)
				continue;
			if (ent->renderfx2 & RF2_SURF_ALPHA)
				continue;

			if (ent->solid == 31)
			{
				if (cl_model_clip_gen != CM_MapGeneration ())
					continue;
				cmodel = cl.model_clip[ent->modelindex];
				if (!cmodel)
					continue;
				headnode = cmodel->headnode;
				angles = ent->angles;
			}
			else
			{
				x  = 8 * (ent->solid & 31);
				zd = 8 * ((ent->solid >> 5) & 31);
				zu = 8 * ((ent->solid >> 10) & 63) - 32;
				bmins[0] = bmins[1] = (float)-x;
				bmaxs[0] = bmaxs[1] = (float)x;
				bmins[2] = (float)-zd;
				bmaxs[2] = (float)zu;
				headnode = CM_HeadnodeForBox (bmins, bmaxs);
				angles = vec3_origin;
			}

			if (t.allsolid)
				break;

			trace = CM_TransformedBoxTraceEx (start, end, mins, maxs, headnode, mask, reject, ent->origin, angles);
			if (trace.allsolid || trace.startsolid || trace.fraction < t.fraction)
			{
				trace.ent = (struct edict_s *)ent;
				if (t.startsolid)
				{
					t = trace;
					t.startsolid = true;
				}
				else
					t = trace;
			}
			else if (trace.startsolid)
				t.startsolid = true;
		}
	}

	return t;
}

#define FLAME_ALPHA_STEP		4	// units the world trace moves on to leave a see-through brush

// the world trace of the flame: it goes on past each see-through brush it hits
static trace_t	CL_FlameWorldTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int mask)
{
	vec3_t	dir, from;
	float	len, travelled;
	trace_t	t;

	t = CM_BoxTrace (start, end, mins, maxs, 0, mask);
	VectorSubtract (end, start, dir);
	len = VectorNormalize (dir);
	if (len <= 0)
		return t;

	// each time a see-through brush is hit, trace on from just past it
	travelled = 0;
	while (t.fraction < 1 && (t.contents & CONTENTS_ALPHA))
	{
		travelled += t.fraction * (len - travelled) + FLAME_ALPHA_STEP;
		if (travelled >= len)
		{
			t.fraction = 1;
			VectorCopy (end, t.endpos);
			t.startsolid = t.allsolid = false;
			t.contents = 0;
			return t;
		}
		VectorMA (start, travelled, dir, from);
		t = CM_BoxTrace (from, end, mins, maxs, 0, mask);
	}

	// the fraction is of the whole trace
	t.fraction = (travelled + t.fraction * (len - travelled)) / len;
	return t;
}

/*
================
CL_TraceThroughAlpha

A trace for the weapon effects that stop at what is solid to the eye (the flame, the railgun's hit point): the world and
the solid entities, under the contents mask given, leaving out the entity numbered ignore (the shooter). As in Kingpin
1.21, it passes through the world's see-through brushes (fences, grates) and, as in the community patch, through the
entities that are drawn with alpha surfaces (up to TRACE_SKIP_MAX of them).
================
*/
#define TRACE_SKIP_MAX	8

trace_t		CL_TraceThroughAlpha (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int mask, int ignore)
{
	entity_state_t	*skipped[TRACE_SKIP_MAX];
	int				skipped_solid[TRACE_SKIP_MAX];
	entity_state_t	*ent;
	trace_t			world, t;
	int				i, num;

	world = CL_FlameWorldTrace (start, mins, maxs, end, mask);
	t = world;
	CL_ClipMoveToEntities (start, mins, maxs, end, &t, mask, ignore);

	num = 0;
	while (t.ent)
	{
		ent = (entity_state_t *)t.ent;
		if (ent->renderfx2 & RF2_SURF_ALPHA)
			t.contents |= CONTENTS_ALPHA;
		if (!(t.contents & CONTENTS_ALPHA) || num == TRACE_SKIP_MAX)
			break;

		// leave this entity out and trace again
		skipped[num] = ent;
		skipped_solid[num] = ent->solid;
		ent->solid = 0;
		num++;
		t = world;
		CL_ClipMoveToEntities (start, mins, maxs, end, &t, mask, ignore);
	}

	for (i = 0 ; i < num ; i++)
		skipped[i]->solid = skipped_solid[i];

	return t;
}

int		CL_PMpointcontents (vec3_t point)
{
	int			i;
	entity_state_t	*ent;
	int			num;
	cmodel_t		*cmodel;
	int			contents;

	contents = CM_PointContents (point, 0);

	for (i=0 ; i<cl.frame.num_entities ; i++)
	{
		num = (cl.frame.parse_entities + i)&cl_parse_entities_mask;
		ent = &cl_parse_entities[num];

		if (ent->solid != 31) // special value for bmodel
			continue;

		if (cl_model_clip_gen != CM_MapGeneration ())
			continue;

		cmodel = cl.model_clip[ent->modelindex];
		if (!cmodel)
			continue;

		{
			vec3_t clip_org, clip_ang, mvel, mavel;
			VectorCopy (ent->origin, clip_org);
			VectorCopy (ent->angles, clip_ang);
			if (cl_pred_mover_active && cl_pred_mover_elapsed > 0.0f
				&& CL_PredMoverVel (ent->number, mvel, mavel))
			{
				VectorMA (clip_org, cl_pred_mover_elapsed, mvel, clip_org);
				VectorMA (clip_ang, cl_pred_mover_elapsed, mavel, clip_ang);
			}
			contents |= CM_TransformedPointContents (point, cmodel->headnode, clip_org, clip_ang);
		}
	}

	return contents;
}


/*
=================
CL_PredictMovement

Sets cl.predicted_origin and cl.predicted_angles
=================
*/

/*
=================
CL_StepSmooth

A rise of step (in 1/8 units) on the ground by one command is a stair step: the view is lowered by it and brought up over
the next frames. Returns whether it was one.
=================
*/
// the vehicles' movement carries state from one Pmove to the next, so they are predicted from the commands sent only
static qboolean CL_PmVehicle (int pm_type)
{
	return pm_type >= PM_HOVERCAR && pm_type <= PM_CAR;
}

static qboolean CL_StepSmooth (int step, const pmove_t *pm)
{
	if (step > 63 && step < 160 && (pm->s.pm_flags & PMF_ON_GROUND) )
	{
		cl.predicted_step = step * 0.125;
		cl.predicted_step_time = cls.realtime - cls.frametime * 500;
		return true;
	}
	return false;
}

void CL_PredictMovement (void)
{
	int			ack, current;
	int			frame;
	usercmd_t	*cmd;
	pmove_t		pm;
	int			i;
	int			oldz;
	int			frame_ran = 0;		// a command was predicted (see the end)
	static int	step_seq, pending_step_seq;	// the commands whose stair step has been taken (sent, pending)

	int			cur_org[3];
	int			cur_vel[3];
	qboolean	pred_airlock;
	qboolean	pred_airborne;

	if (cls.state != ca_active)
		return;

	CL_UpdateKickAirlockFromFrame ();

	if (cl_paused->value)
		return;

	if (!cl_predict->value || (cl.frame.playerstate.pmove.pm_flags & PMF_NO_PREDICTION))
	{	// just set angles
		for (i=0 ; i<3 ; i++)
		{
			cl.predicted_angles[i] = cl.viewangles[i] + SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[i]);
		}
		return;
	}

	if (!cl.cmds_sent_on_map)
	{
		cl.predicted_origin[0] = cl.frame.kpx_pm_origin[0] * 0.125f;
		cl.predicted_origin[1] = cl.frame.kpx_pm_origin[1] * 0.125f;
		cl.predicted_origin[2] = cl.frame.kpx_pm_origin[2] * 0.125f;
		for (i=0 ; i<3 ; i++)
			cl.predicted_angles[i] = cl.viewangles[i] + SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[i]);
		return;
	}

	ack = (int)CL_AckedCmdSeq (cls.netchan.incoming_acknowledged);
	current = (int)cl.cmd_seq;

	// if we are too far out of date, just freeze
	if ((int)(current - ack) >= CMD_BACKUP || (int)(current - ack) < 0)
	{
		if (cl_showmiss->value)
			Com_Printf ("exceeded CMD_BACKUP\n");
		return;	
	}

	// copy current state to pmove
	memset (&pm, 0, sizeof(pm));
	pm.trace = CL_PMTrace;
	pm.pointcontents = CL_PMpointcontents;

	pm.s = cl.frame.playerstate.pmove;
	VectorCopy (cl.frame.kpx_pm_origin, cur_org);
	VectorCopy (cl.frame.kpx_pm_velocity, cur_vel);

//	SCR_DebugGraph (current - ack - 1, 0);

	frame = 0;

	CL_SyncPmoveRules ();
	pm_snap_nearest = cls.snapfix;	// the server rounds this client's position the same way (kpded2's "snp")
	pred_airlock = cl.kpx_kick_airlock;
	pred_airborne = cl.kpx_kick_airlock_airborne;

	CL_CollectPredMovers ();
	{
		float	mover_elapsed_s = 0.0f;
		int		ground_mover_entnum = 0;

		if (cl_pred_mover_active && (pm.s.pm_flags & PMF_ON_GROUND))
		{
			vec3_t	p_start, p_end, p_mins = { -16, -16, -24 }, p_maxs = { 16, 16, 48 };
			trace_t	gtr;
			p_start[0] = cur_org[0] * 0.125f;
			p_start[1] = cur_org[1] * 0.125f;
			p_start[2] = cur_org[2] * 0.125f;
			VectorCopy (p_start, p_end);
			p_end[2] -= 2.0f;
			if (pm.s.pm_flags & PMF_DUCKED)
				p_maxs[2] = 24.0f;
			gtr = CL_PMTrace (p_start, p_mins, p_maxs, p_end);
			if (gtr.ent && (uintptr_t)gtr.ent != 1)
			{
				const entity_state_t *gent = (const entity_state_t *)gtr.ent;
				if (gent->solid == 31)
					ground_mover_entnum = gent->number;
			}
		}

		if (cl_jump_pred_seq > current || cl_jump_pred_seq < ack - CMD_BACKUP)
			cl_jump_pred_seq = ack;

		// run frames
		while (++ack < current)
		{
			int			k;
			qboolean	is_new_cmd = (ack > cl_jump_pred_seq) ? true : false;
			pmtype_t	pre_type = pm.s.pm_type;
			int			pre_jump_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;

			frame = ack & (CMD_BACKUP-1);
			cmd = &cl.cmds[frame];

			if (cl_pred_mover_active)
			{
				float next_elapsed = mover_elapsed_s + (float)cmd->msec * 0.001f;
				float eff_dt;
				vec3_t mvel;
				if (next_elapsed > 0.35f)
					next_elapsed = 0.35f;
				eff_dt = next_elapsed - mover_elapsed_s;
				if (ground_mover_entnum > 0 && eff_dt > 0.0f && CL_PredMoverVel (ground_mover_entnum, mvel, NULL))
				{
					for (k = 0; k < 3; k++)
						cur_org[k] += (int)floorf (mvel[k] * eff_dt * 8.0f + (mvel[k] >= 0.0f ? 0.5f : -0.5f));
				}
				mover_elapsed_s = next_elapsed;
				cl_pred_mover_elapsed = mover_elapsed_s;
			}

			pm.cmd = *cmd;
			CL_ApplyKickAirlockPreStep (&pm, &pred_airlock, &pred_airborne);
			PmoveEx (&pm, cur_org, cur_vel);
			CL_UpdateKickAirlockPostStep (&pm, &pred_airlock, &pred_airborne);
			frame_ran = 1;

			if (cl_pred_mover_active)
			{
				ground_mover_entnum = 0;
				if (pm.groundentity && (uintptr_t)pm.groundentity != 1)
				{
					const entity_state_t *gent = (const entity_state_t *)pm.groundentity;
					if (gent->solid == 31)
						ground_mover_entnum = gent->number;
				}
			}

			if (is_new_cmd)
			{
				cl_jump_pred_seq = ack;
				if (pre_type == PM_NORMAL && !pre_jump_held
					&& (pm.s.pm_flags & PMF_JUMP_HELD) && !pm.groundentity
					&& pm.cmd.upmove >= 10 && pm.waterlevel == 0)
				{
					CL_Input_OnPredictedJump ();
					CL_JumpPredictPlayLocal ();
				}
			}

			// save for debug checking
			VectorCopy (cur_org, cl.predicted_origins32[frame]);
			for (k=0 ; k<3 ; k++)
				cl.predicted_origins[frame][k] = (short)((cur_org[k] < -32768) ? -32768 : (cur_org[k] > 32767 ? 32767 : cur_org[k]));

			if (pm.s.pm_type == PM_HOVERCAR_GROUND || pm.s.pm_type == PM_BIKE)
			{
				cl.kp_vehicle_vec[0] = pm_vehicle_vec[0];
				cl.kp_vehicle_vec[1] = pm_vehicle_vec[1];
				cl.kp_vehicle_vec[2] = pm_vehicle_vec[2];
			}
		}

		// the stair step of the last command sent. With cl_async several frames are drawn per command: the step is taken once
		// per command (it restarted the smoothing on each of those frames), and not again if it was taken while the command
		// was pending
		cl_jump_pred_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;
		if (!cl_async_on || (step_seq != current - 1 && pending_step_seq != current - 1))
		{
			int		prev_seq = (cl_async_on && step_seq > current - CMD_BACKUP && step_seq < current - 1) ? step_seq : (ack - 2);
			int		oldframe = prev_seq & (CMD_BACKUP-1);

			oldz = cl.predicted_origins32[oldframe][2];
			CL_StepSmooth (cur_org[2] - oldz, &pm);
		}
		step_seq = current - 1;

		// cl_async: the time since the last command, as the command that would be sent now. Without it the view only moved when
		// a command went out (cl_maxfps, or about 20 a second while idle) however many frames were drawn. Vehicles keep the commands
		// sent: their movement carries state from one Pmove to the next.
		if (cl_pending_msec >= 1 && !CL_PmVehicle (pm.s.pm_type))
		{
			usercmd_t	pending;

			CL_PendingCmd (&pending, cl_pending_msec);
			if (cl_pred_mover_active)
			{
				float next_elapsed = mover_elapsed_s + (float)pending.msec * 0.001f;
				float eff_dt;
				vec3_t mvel;
				int k;
				if (next_elapsed > 0.35f)
					next_elapsed = 0.35f;
				eff_dt = next_elapsed - mover_elapsed_s;
				if (ground_mover_entnum > 0 && eff_dt > 0.0f && CL_PredMoverVel (ground_mover_entnum, mvel, NULL))
				{
					for (k = 0; k < 3; k++)
						cur_org[k] += (int)floorf (mvel[k] * eff_dt * 8.0f + (mvel[k] >= 0.0f ? 0.5f : -0.5f));
				}
				mover_elapsed_s = next_elapsed;
				cl_pred_mover_elapsed = mover_elapsed_s;
			}
			oldz = cur_org[2];
			pm.cmd = pending;
			CL_ApplyKickAirlockPreStep (&pm, &pred_airlock, &pred_airborne);
			PmoveEx (&pm, cur_org, cur_vel);
			CL_UpdateKickAirlockPostStep (&pm, &pred_airlock, &pred_airborne);
			frame_ran = 1;

			if (pending_step_seq != current && CL_StepSmooth (cur_org[2] - oldz, &pm))
				pending_step_seq = current;
		}
	}
	cl_pred_mover_active = false;
	cl_pred_mover_elapsed = 0.0f;
	cl_pred_mover_count = 0;
	pm_snap_nearest = false;


	// copy results out for rendering
	cl.predicted_origin[0] = cur_org[0]*0.125;
	cl.predicted_origin[1] = cur_org[1]*0.125;
	cl.predicted_origin[2] = cur_org[2]*0.125;

	// the commands cover whole milliseconds; the rest of the frame's exact time (under a millisecond either way, cl_main.c)
	// is covered by the velocity, so the view moves by the same distance in every frame of a steady run. The same movement
	// types as the pending command (spectators too), except frozen: Pmove does not move it, but keeps the server's velocity
	if (cl_move_frac && !CL_PmVehicle (pm.s.pm_type) && pm.s.pm_type != PM_FREEZE)
	{
		for (i=0 ; i<3 ; i++)
			cl.predicted_origin[i] += cur_vel[i] * 0.125 * (cl_move_frac * 0.001);
	}

	if (frame_ran)
		VectorCopy (pm.viewangles, cl.predicted_angles);
	else
	{
		// every command sent has been acknowledged, so no Pmove ran and pm.viewangles is the memset's
		// (0, 0, 0). Quake II sent a command every frame before this call, so one was always outstanding; with cl_async (N6) commands go
		// out at cl_maxfps and frames are drawn in between, and those frames looked north (yaw 0) until the next command: the view
		// alternated between two directions at a high frame rate. The angles are those of the last command sent, as PM_ClampAngles
		// makes them (the origin above is the server's, which has run that command).
		cmd = &cl.cmds[(current - 1) & (CMD_BACKUP-1)];
		if (pm.s.pm_flags & PMF_TIME_TELEPORT)
		{
			cl.predicted_angles[YAW] = SHORT2ANGLE(cmd->angles[YAW] + pm.s.delta_angles[YAW]);
			cl.predicted_angles[PITCH] = 0;
			cl.predicted_angles[ROLL] = 0;
		}
		else
		{
			for (i=0 ; i<3 ; i++)
				cl.predicted_angles[i] = SHORT2ANGLE((short)(cmd->angles[i] + pm.s.delta_angles[i]));
			if (cl.predicted_angles[PITCH] >= 180)
				cl.predicted_angles[PITCH] -= 360;
			else if (cl.predicted_angles[PITCH] < -180)
				cl.predicted_angles[PITCH] += 360;
			cl.predicted_angles[PITCH] = PM_ClampPitch (cl.predicted_angles[PITCH]);
		}
	}
}
