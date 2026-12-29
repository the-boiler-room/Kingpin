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
#include "cl_movecore.h"
#include "cl_sys.h"
#include "snd_fxcore.h"
#include "../qcommon/kp_svopts.h"

/* Ablation 6b: committed fixed-step origin sequence tags & prediction statics reset on map change */
double				cl_predicted_step_exact_ms = 0.0;
double				cl_predicted_step_now_ms = 0.0;
static unsigned int	cl_pred_org_seq[CMD_BACKUP];
static byte			cl_pred_org_valid[CMD_BACKUP];
static short		cl_pred_org_step[CMD_BACKUP];
static byte			cl_pred_org_duck[CMD_BACKUP];
static cl_pred_crouch_t cl_pred_crouch_state;
static int			cl_pred_crouch_last_frame = -1;
static int			cl_pred_step_seq;
static int			cl_pred_pending_step_seq;
static int			cl_pred_vis_step_seq;
static qboolean		cl_pred_vis_step_valid;
static int			cl_softcoll_cache_time = -1;
static int			cl_softcoll_cache_frame = -1;
static int			cl_softcoll_cache_bits = 0;

void CL_PredictReset (void)
{
	cl_predicted_step_exact_ms = 0.0;
	cl_predicted_step_now_ms = 0.0;
	memset (cl_pred_org_seq, 0, sizeof(cl_pred_org_seq));
	memset (cl_pred_org_valid, 0, sizeof(cl_pred_org_valid));
	memset (cl_pred_org_step, 0, sizeof(cl_pred_org_step));
	memset (cl_pred_org_duck, 0, sizeof(cl_pred_org_duck));
	CL_PredCrouch_Reset (&cl_pred_crouch_state);
	cl_pred_crouch_last_frame = -1;
	cl_pred_step_seq = 0;
	cl_pred_pending_step_seq = 0;
	cl_pred_vis_step_seq = 0;
	cl_pred_vis_step_valid = false;
	cl_softcoll_cache_time = -1;
	cl_softcoll_cache_frame = -1;
	cl_softcoll_cache_bits = 0;
	CL_PredMovers_ClearServer ();
}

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
		CL_PredCrouch_Reset (&cl_pred_crouch_state);
	}
	else
	{
		if (cl_showmiss->value && (delta[0] || delta[1] || delta[2]) )
			Com_Printf ("prediction miss on %i: %i %i %i\n", cl.frame.serverframe,
			delta[0], delta[1], delta[2]);

		if (len)
			CL_NetStats_PredictionMiss (len);		// net.window (cl_netstats.c)
		if (!cl_pred_org_valid[frame] || cl_pred_org_seq[frame] != ack_cmd)
		{
			cl_pred_org_step[frame] = 0;
		}
		else if (delta[2] != 0)
		{
			int prev_slot = (int)((ack_cmd - 1) & (CMD_BACKUP - 1));
			if (cl_pred_org_valid[prev_slot] && cl_pred_org_seq[prev_slot] == (unsigned int)(ack_cmd - 1)
				&& (cl.frame.playerstate.pmove.pm_flags & PMF_ON_GROUND))
			{
				int adj_dz = cl.frame.kpx_pm_origin[2] - cl.predicted_origins32[prev_slot][2];
				cl_pred_org_step[frame] = (adj_dz > 63 && adj_dz < 160) ? (short)adj_dz : 0;
			}
			else
			{
				cl_pred_org_step[frame] = 0;
			}
		}
		VectorCopy (cl.frame.kpx_pm_origin, cl.predicted_origins32[frame]);
		cl_pred_org_duck[frame] = (cl.frame.playerstate.pmove.pm_flags & PMF_DUCKED) ? 1 : 0;
		cl_pred_org_seq[frame] = ack_cmd;
		cl_pred_org_valid[frame] = 1;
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

/* Wave 2 B6 + KPXNET_MOVERS: moving & rotating SOLID_BSP door/lift/train velocity cache for CL_PredictMovement */
#define CL_MAX_PRED_MOVERS	64

typedef struct
{
	int		entnum;
	vec3_t	snap_origin;
	vec3_t	snap_angles;
	vec3_t	vel;
	vec3_t	avel;
	byte	has_remain;
	float	remain_s;
} cl_pred_mover_t;

static cl_pred_mover_t		cl_pred_movers_list[CL_MAX_PRED_MOVERS];
static int					cl_pred_mover_count = 0;
static float				cl_pred_mover_elapsed = 0.0f;
static qboolean				cl_pred_mover_active = false;

static cl_sv_mover_entry_t	cl_sv_movers[KPX_MAX_SVC_MOVERS];
static int					cl_sv_movers_count = 0;
static int					cl_sv_movers_frame = -1;
static qboolean				cl_sv_movers_valid = false;

static cl_pred_mover_t		cl_pred_ridden_mover;
static float				cl_pred_ridden_elapsed_s = 0.0f;
static float				cl_pred_ridden_blend = 0.0f;
static int					cl_pred_ridden_last_frame = -1;

void CL_PredMovers_ClearServer (void)
{
	cl_sv_movers_count = 0;
	cl_sv_movers_frame = -1;
	cl_sv_movers_valid = false;
	memset (&cl_pred_ridden_mover, 0, sizeof(cl_pred_ridden_mover));
	cl_pred_ridden_elapsed_s = 0.0f;
	cl_pred_ridden_blend = 0.0f;
	cl_pred_ridden_last_frame = -1;
}

void CL_PredMovers_SetServerBatch (int serverframe, int count, const cl_sv_mover_entry_t *entries)
{
	if (count < 0)
		count = 0;
	if (count > KPX_MAX_SVC_MOVERS)
		count = KPX_MAX_SVC_MOVERS;
	if (count > 0 && entries)
		memcpy (cl_sv_movers, entries, (size_t)count * sizeof(cl_sv_mover_entry_t));
	cl_sv_movers_count = count;
	cl_sv_movers_frame = serverframe;
	cl_sv_movers_valid = true;
}

static const cl_sv_mover_entry_t *CL_FindServerMover (int entnum)
{
	int i;

	if (!cl_sv_movers_valid || cl_sv_movers_count <= 0)
		return NULL;
	for (i = 0; i < cl_sv_movers_count; i++)
	{
		if (cl_sv_movers[i].entnum == entnum)
			return &cl_sv_movers[i];
	}
	return NULL;
}

static float CL_AngleDeltaDeg (float from, float to)
{
	float d = fmodf (to - from, 360.0f);
	if (d > 180.0f)
		d -= 360.0f;
	else if (d < -180.0f)
		d += 360.0f;
	return d;
}

static const cl_pred_mover_t *CL_PredMoverFind (int entnum)
{
	int i;

	if (!cl_pred_mover_active || cl_pred_mover_count <= 0)
		return NULL;
	for (i = 0; i < cl_pred_mover_count; i++)
	{
		if (cl_pred_movers_list[i].entnum == entnum)
			return &cl_pred_movers_list[i];
	}
	return NULL;
}

static float CL_PredMoverAdvanceStep (const cl_pred_mover_t *m, float prev_elapsed_s, float next_elapsed_s,
									  vec3_t out_cur_mover_org)
{
	float	t0 = CL_MoverClampElapsed (prev_elapsed_s, 0.35f, m->has_remain, m->remain_s);
	float	t1 = CL_MoverClampElapsed (next_elapsed_s, 0.35f, m->has_remain, m->remain_s);

	if (out_cur_mover_org)
		VectorMA (m->snap_origin, t0, m->vel, out_cur_mover_org);
	return (t1 > t0) ? (t1 - t0) : 0.0f;
}

static void CL_CollectPredMovers (void)
{
	int			i;
	qboolean	use_sv_batch;
	qboolean	sv_batch_exact;

	cl_pred_mover_count = 0;
	cl_pred_mover_elapsed = 0.0f;
	cl_pred_mover_active = false;

	if (!cl_pred_movers || !cl_pred_movers->value || !CL_KPXClientOptsAllowed () || cl_max_entities <= 0)
		return;

	use_sv_batch = (cl_sv_movers_valid && (cls.kpxnet_mask & KPXNET_MOVERS) && !cl.attractloop
		&& cl_sv_movers_frame == cl.frame.serverframe) ? true : false;
	sv_batch_exact = (use_sv_batch && cl_sv_movers_count < KPX_MAX_SVC_MOVERS) ? true : false;

	for (i = 0; i < cl.frame.num_entities && cl_pred_mover_count < CL_MAX_PRED_MOVERS; i++)
	{
		int num = (cl.frame.parse_entities + i) & cl_parse_entities_mask;
		const entity_state_t *ent = &cl_parse_entities[num];
		const cl_sv_mover_entry_t *sv_m = NULL;
		vec3_t vel, avel;
		qboolean has_lin = false, has_ang = false;
		byte has_remain = 0;
		float remain_s = 0.0f;

		if (ent->solid != 31 || ent->number <= 0 || ent->number >= cl_max_entities)
			continue;

		VectorClear (vel);
		VectorClear (avel);

		if (use_sv_batch)
			sv_m = CL_FindServerMover (ent->number);

		if (sv_m)
		{
			if (sv_m->mflags & KPX_MOVER_STOPPED)
				continue; /* Authoritative stop from server: never fall back to stale snapshot delta */

			if (sv_m->mflags & KPX_MOVER_LINEAR)
			{
				VectorCopy (sv_m->vel, vel);
				if (VectorLength (vel) > 0.5f && VectorLength (vel) <= 2000.0f)
					has_lin = true;
				else
					VectorClear (vel);
			}
			if (sv_m->mflags & KPX_MOVER_ANGULAR)
			{
				VectorCopy (sv_m->avel, avel);
				if (VectorLength (avel) > 1.0f && VectorLength (avel) <= 720.0f)
					has_ang = true;
				else
					VectorClear (avel);
			}
			if (sv_m->mflags & KPX_MOVER_HAS_REMAIN)
			{
				has_remain = 1;
				remain_s = (float)sv_m->remain_ms * 0.001f;
			}
		}
		else if (!sv_batch_exact && cl_ent_hist)
		{
			const cent_hist_ring_t *ring = &cl_ent_hist[ent->number];
			const cent_hist_t *cur, *prev;
			float dt_s, lin_spd, ang_spd;
			int k;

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
		}

		if (!has_lin && !has_ang)
			continue;

		{
			cl_pred_mover_t *dst = &cl_pred_movers_list[cl_pred_mover_count++];
			dst->entnum = ent->number;
			VectorCopy (ent->origin, dst->snap_origin);
			VectorCopy (ent->angles, dst->snap_angles);
			VectorCopy (vel, dst->vel);
			VectorCopy (avel, dst->avel);
			dst->has_remain = has_remain;
			dst->remain_s = remain_s;
		}
	}

	if (cl_pred_mover_count > 0)
		cl_pred_mover_active = true;
}

qboolean CL_PredMovers_ApplyVisualPose (int entnum, const vec3_t snap_org, const vec3_t snap_ang,
										vec3_t io_org, vec3_t io_ang)
{
	vec3_t	pred_org;
	float	w;
	int		k;

	if (entnum <= 0 || entnum != cl_pred_ridden_mover.entnum || cl_pred_ridden_blend <= 0.001f)
		return false;
	if (!cl_pred_movers || !cl_pred_movers->value || !CL_KPXClientOptsAllowed ()
		|| !cl_predict || !cl_predict->value || cl.attractloop)
		return false;

	VectorMA (snap_org, cl_pred_ridden_elapsed_s, cl_pred_ridden_mover.vel, pred_org);

	w = cl_pred_ridden_blend;
	if (w > 1.0f)
		w = 1.0f;
	for (k = 0; k < 3; k++)
	{
		/* Avoid >180 deg LerpAngle wrap reversal on fast spinning platforms by integrating
		 * the unwrapped angular lead from snap_ang along the true rotation direction. */
		float ang_lead = CL_AngleDeltaDeg (io_ang[k], snap_ang[k])
			+ cl_pred_ridden_elapsed_s * cl_pred_ridden_mover.avel[k];
		io_org[k] = io_org[k] + w * (pred_org[k] - io_org[k]);
		io_ang[k] = anglemod (io_ang[k] + w * ang_lead);
	}
	return true;
}

static void CL_PredMoverStepApply (int cur_org[3], const pmove_t *pm, int ground_mover_entnum,
								   float prev_elapsed, float next_elapsed)
{
	int		k;
	vec3_t	p_mins = { -16.0f, -16.0f, -24.0f };
	vec3_t	p_maxs = {  16.0f,  16.0f,  48.0f };
	qboolean normal_move = CL_PredCrouch_IsNormalMoveType ((int)pm->s.pm_type) ? true : false;
	vec3_t	ground_carry;
	qboolean did_ground_carry = false;
	const cl_pred_mover_t *gm = NULL;

	VectorClear (ground_carry);
	if (pm->s.pm_flags & PMF_DUCKED)
		p_maxs[2] = 24.0f;

	if (ground_mover_entnum > 0 && next_elapsed > prev_elapsed
		&& (gm = CL_PredMoverFind (ground_mover_entnum)) != NULL)
	{
		vec3_t m_cur_org, p_org;
		float step_dt = CL_PredMoverAdvanceStep (gm, prev_elapsed, next_elapsed, m_cur_org);
		if (step_dt > 0.0f)
		{
			p_org[0] = cur_org[0] * 0.125f;
			p_org[1] = cur_org[1] * 0.125f;
			p_org[2] = cur_org[2] * 0.125f;
			CL_MoverCarryStep (p_org, m_cur_org, gm->vel, gm->avel, step_dt, ground_carry);
			for (k = 0; k < 3; k++)
			{
				float q = ground_carry[k] * 8.0f;
				cur_org[k] += (int)(q >= 0.0f ? (q + 0.5f) : (q - 0.5f));
			}
			did_ground_carry = true;
		}
	}

	/* Advance collision movers to next_elapsed before clearing 1/8u rounding contact and sideways sweep */
	cl_pred_mover_elapsed = next_elapsed;

	if (!normal_move || next_elapsed <= prev_elapsed)
		return;

	/* Ground-mover 1/8u clearance: if nearest-eighth rounding on any ground mover (rising,
	 * descending, sloped, or rotating) left cur_org flush/inside the deck (d1 <= 0 -> startsolid),
	 * nudge +1 eighth (+0.125u, well under PM_CatagorizePosition's 0.25u snap) so PmoveEx stays clear. */
	if (did_ground_carry && gm)
	{
		vec3_t p_org = { cur_org[0] * 0.125f, cur_org[1] * 0.125f, cur_org[2] * 0.125f };
		trace_t ptr = CL_PMTrace (p_org, p_mins, p_maxs, p_org);
		if (ptr.startsolid && ptr.ent && (uintptr_t)ptr.ent != 1
			&& ((const entity_state_t *)ptr.ent)->number == ground_mover_entnum)
		{
			vec3_t cand = { p_org[0], p_org[1], (cur_org[2] + 1) * 0.125f };
			trace_t ctr = CL_PMTrace (cand, p_mins, p_maxs, cand);
			if (!ctr.startsolid && !ctr.allsolid)
				cur_org[2] += 1;
		}
	}

	/* Safe sideways depenetration for non-ground SOLID_BSP movers sweeping into the player.
	 * Strictly excludes ground_mover_entnum (prevents rising-lift double-push) and validates
	 * the exact 1/8u-snapped candidate before committing cur_org. */
	{
		vec3_t p_org = { cur_org[0] * 0.125f, cur_org[1] * 0.125f, cur_org[2] * 0.125f };
		trace_t ptr = CL_PMTrace (p_org, p_mins, p_maxs, p_org);
		if (ptr.startsolid && ptr.ent && (uintptr_t)ptr.ent != 1)
		{
			const entity_state_t *pent = (const entity_state_t *)ptr.ent;
			const cl_pred_mover_t *pmov = (pent->solid == 31 && pent->number != ground_mover_entnum)
				? CL_PredMoverFind (pent->number) : NULL;
			if (pmov)
			{
				vec3_t m_cur_org, push_delta;
				float step_dt = CL_PredMoverAdvanceStep (pmov, prev_elapsed, next_elapsed, m_cur_org);
				if (step_dt > 0.0f)
				{
					int cand_org[3];
					vec3_t cand;
					trace_t ctr;

					CL_MoverCarryStep (p_org, m_cur_org, pmov->vel, pmov->avel, step_dt, push_delta);
					for (k = 0; k < 3; k++)
					{
						float q = push_delta[k] * 8.0f;
						cand_org[k] = cur_org[k] + (int)(q >= 0.0f ? (q + 0.5f) : (q - 0.5f));
					}
					cand[0] = cand_org[0] * 0.125f;
					cand[1] = cand_org[1] * 0.125f;
					cand[2] = cand_org[2] * 0.125f;
					ctr = CL_PMTrace (cand, p_mins, p_maxs, cand);
					if (ctr.startsolid)
					{
						for (k = 0; k < 3; k++)
						{
							if (push_delta[k] > 0.01f)
								cand_org[k] += 1;
							else if (push_delta[k] < -0.01f)
								cand_org[k] -= 1;
						}
						cand[0] = cand_org[0] * 0.125f;
						cand[1] = cand_org[1] * 0.125f;
						cand[2] = cand_org[2] * 0.125f;
						ctr = CL_PMTrace (cand, p_mins, p_maxs, cand);
					}
					if (!ctr.startsolid && !ctr.allsolid)
						VectorCopy (cand_org, cur_org);
				}
			}
		}
	}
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
	int		bits;

	// one resolution per client frame: the movement traces call this many times
	if (cl_softcoll_cache_time == cls.realtime && cl_softcoll_cache_frame == cl.frame.serverframe)
		return cl_softcoll_cache_bits;
	cl_softcoll_cache_time = cls.realtime;
	cl_softcoll_cache_frame = cl.frame.serverframe;
	cl_softcoll_cache_bits = 0;
	if (!cl_entities || cl.playernum < 0 || cl.playernum + 1 >= cl_max_entities || !KP_OptEnabled ("bm_team_softcoll"))
		return 0;
	bits = cl_entities[cl.playernum + 1].current.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
	if (bits != RF2_TEAM1 && bits != RF2_TEAM2)
		return 0;
	return cl_softcoll_cache_bits = bits;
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
			vec3_t clip_org, clip_ang;
			const cl_pred_mover_t *pmover;
			VectorCopy (ent->origin, clip_org);
			VectorCopy (angles, clip_ang);
			if (ent->solid == 31 && cl_pred_mover_active && cl_pred_mover_elapsed > 0.0f
				&& (pmover = CL_PredMoverFind (ent->number)) != NULL)
			{
				float dt_m = CL_MoverClampElapsed (cl_pred_mover_elapsed, 0.35f, pmover->has_remain, pmover->remain_s);
				if (dt_m > 0.0f)
				{
					VectorMA (clip_org, dt_m, pmover->vel, clip_org);
					VectorMA (clip_ang, dt_m, pmover->avel, clip_ang);
				}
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

	/* CC-04: Skip entity trace loop ONLY when static world already hit an opaque non-sky surface.
	 * Preserve entity occlusion (SOLID_BSP doors, shutters, lifts, actors) whenever the ray hits
	 * SURF_SKY or reaches open air (t.fraction == 1.0f). */
	if (pm_trace_clip_ents && !t.allsolid && !t.startsolid
		&& !(t.fraction < 1.0f && !(t.surface && (t.surface->flags & SURF_SKY))))
	{
		int				i, num, x, zd, zu, headnode, k;
		entity_state_t	*ent;
		cmodel_t		*cmodel;
		vec3_t			bmins, bmaxs, rmin, rmax;
		float			*angles;
		trace_t			trace;

		for (k = 0; k < 3; k++)
		{
			float lo = start[k] < end[k] ? start[k] : end[k];
			float hi = start[k] > end[k] ? start[k] : end[k];
			rmin[k] = lo + mins[k];
			rmax[k] = hi + maxs[k];
		}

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
				if (!cl.model_clip || ent->modelindex <= 0 || ent->modelindex >= CL_MAX_MODELS ())
					continue;
				cmodel = cl.model_clip[ent->modelindex];
				if (!cmodel)
					continue;
				if (ent->angles[0] == 0.0f && ent->angles[1] == 0.0f && ent->angles[2] == 0.0f)
				{
					if (rmax[0] < ent->origin[0] + cmodel->mins[0] || rmin[0] > ent->origin[0] + cmodel->maxs[0]
						|| rmax[1] < ent->origin[1] + cmodel->mins[1] || rmin[1] > ent->origin[1] + cmodel->maxs[1]
						|| rmax[2] < ent->origin[2] + cmodel->mins[2] || rmin[2] > ent->origin[2] + cmodel->maxs[2])
						continue;
				}
				else
				{
					float mx = fabsf (cmodel->mins[0]) > fabsf (cmodel->maxs[0]) ? fabsf (cmodel->mins[0]) : fabsf (cmodel->maxs[0]);
					float my = fabsf (cmodel->mins[1]) > fabsf (cmodel->maxs[1]) ? fabsf (cmodel->mins[1]) : fabsf (cmodel->maxs[1]);
					float mz = fabsf (cmodel->mins[2]) > fabsf (cmodel->maxs[2]) ? fabsf (cmodel->mins[2]) : fabsf (cmodel->maxs[2]);
					float rad = sqrtf (mx * mx + my * my + mz * mz);
					if (rmax[0] < ent->origin[0] - rad || rmin[0] > ent->origin[0] + rad
						|| rmax[1] < ent->origin[1] - rad || rmin[1] > ent->origin[1] + rad
						|| rmax[2] < ent->origin[2] - rad || rmin[2] > ent->origin[2] + rad)
						continue;
				}
				headnode = cmodel->headnode;
				angles = ent->angles;
			}
			else
			{
				x  = 8 * (ent->solid & 31);
				zd = 8 * ((ent->solid >> 5) & 31);
				zu = 8 * ((ent->solid >> 10) & 63) - 32;
				if (rmax[0] < ent->origin[0] - (float)x || rmin[0] > ent->origin[0] + (float)x
					|| rmax[1] < ent->origin[1] - (float)x || rmin[1] > ent->origin[1] + (float)x
					|| rmax[2] < ent->origin[2] - (float)zd || rmin[2] > ent->origin[2] + (float)zu)
					continue;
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
				if (t.allsolid || t.startsolid || (t.fraction < 1.0f && !(t.surface && (t.surface->flags & SURF_SKY))))
					break;
			}
			else if (trace.startsolid)
			{
				t.startsolid = true;
				break;
			}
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
			vec3_t clip_org, clip_ang;
			const cl_pred_mover_t *pmover;
			VectorCopy (ent->origin, clip_org);
			VectorCopy (ent->angles, clip_ang);
			if (cl_pred_mover_active && cl_pred_mover_elapsed > 0.0f
				&& (pmover = CL_PredMoverFind (ent->number)) != NULL)
			{
				float dt_m = CL_MoverClampElapsed (cl_pred_mover_elapsed, 0.35f, pmover->has_remain, pmover->remain_s);
				if (dt_m > 0.0f)
				{
					VectorMA (clip_org, dt_m, pmover->vel, clip_org);
					VectorMA (clip_ang, dt_m, pmover->avel, clip_ang);
				}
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
		double half_ms = (sys_frame_exact_ms > 0.0 && sys_frame_exact_ms < 250.0)
			? (sys_frame_exact_ms * 0.5)
			: ((double)cls.frametime * 500.0);
		cl.predicted_step = step * 0.125f;
		cl.predicted_step_time = cls.realtime - cls.frametime * 500;
		cl_predicted_step_exact_ms = Sys_MicroSeconds () * 0.001 - half_ms;
		return true;
	}
	return false;
}

/* Accumulate a stair-step offset at the exact visual-timeline crossing under cl_phys_smooth.
 * Preserves any un-decayed remainder from a prior step so rapid consecutive stairs never snap. */
static void CL_StepSmoothAccum (float step_units, double now_ms)
{
	float rem = 0.0f;

	if (cl_predicted_step_exact_ms > 0.0 && cl.predicted_step > 0.0f)
	{
		double delta_ms = now_ms - cl_predicted_step_exact_ms;
		if (delta_ms >= 0.0 && delta_ms < 100.0)
			rem = (float)(cl.predicted_step * (100.0 - delta_ms) * 0.01);
	}
	rem += step_units;
	if (rem > 64.0f)
		rem = 64.0f;
	cl.predicted_step = rem;
	cl_predicted_step_exact_ms = now_ms;
	cl.predicted_step_time = cls.realtime;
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
	qboolean	phys_smooth = false;

	int			cur_org[3];
	int			cur_vel[3];
	qboolean	pred_airlock;
	qboolean	pred_airborne;
	double		pred_now_ms = Sys_MicroSeconds () * 0.001;

	cl_predicted_step_now_ms = pred_now_ms;

	if (cls.state != ca_active)
		return;

	CL_UpdateKickAirlockFromFrame ();

	if (cl_paused->value)
		return;

	if (!cl_predict->value || (cl.frame.playerstate.pmove.pm_flags & PMF_NO_PREDICTION))
	{	// just set angles
		CL_PredCrouch_Reset (&cl_pred_crouch_state);
		cl_pred_ridden_mover.entnum = 0;
		cl_pred_ridden_blend = 0.0f;
		for (i=0 ; i<3 ; i++)
		{
			cl.predicted_angles[i] = cl.viewangles[i] + SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[i]);
		}
		return;
	}

	if (!cl.cmds_sent_on_map)
	{
		cl_pred_ridden_mover.entnum = 0;
		cl_pred_ridden_blend = 0.0f;
		cl.predicted_origin[0] = cl.frame.kpx_pm_origin[0] * 0.125f;
		cl.predicted_origin[1] = cl.frame.kpx_pm_origin[1] * 0.125f;
		cl.predicted_origin[2] = cl.frame.kpx_pm_origin[2] * 0.125f;
		for (i=0 ; i<3 ; i++)
			cl.predicted_angles[i] = cl.viewangles[i] + SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[i]);
		if (cl_pred_crouch && cl_pred_crouch->value != 0.0f && CL_KPXClientOptsAllowed ()
			&& !cl.attractloop && !(cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM)
			&& !cl.frame.playerstate.stats[STAT_SWITCH_CAMERA]
			&& CL_PredCrouch_IsNormalMoveType ((int)cl.frame.playerstate.pmove.pm_type))
		{
			CL_PredCrouch_Step (&cl_pred_crouch_state,
				(cl.frame.playerstate.pmove.pm_flags & PMF_DUCKED) ? 1 : 0, 0.0f, 1);
		}
		else
		{
			CL_PredCrouch_Reset (&cl_pred_crouch_state);
		}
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
		float			mover_elapsed_s = 0.0f;
		int				ground_mover_entnum = 0;
		cl_pred_mover_t	final_ridden_mover;
		qboolean		have_final_ridden = false;

		memset (&final_ridden_mover, 0, sizeof(final_ridden_mover));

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

		/* Stamp the authoritative start origin for sequence `ack` before replaying unacked commands */
		{
			int ack_slot = ack & (CMD_BACKUP - 1);
			if (!cl_pred_org_valid[ack_slot] || cl_pred_org_seq[ack_slot] != (unsigned int)ack)
				cl_pred_org_step[ack_slot] = 0;
			VectorCopy (cur_org, cl.predicted_origins32[ack_slot]);
			cl_pred_org_duck[ack_slot] = (pm.s.pm_flags & PMF_DUCKED) ? 1 : 0;
			cl_pred_org_seq[ack_slot] = (unsigned int)ack;
			cl_pred_org_valid[ack_slot] = 1;
		}

		// run frames
		while (++ack < current)
		{
			int			k;
			int			pre_z;
			int			step_dz;
			qboolean	is_new_cmd = (ack > cl_jump_pred_seq) ? true : false;
			pmtype_t	pre_type = pm.s.pm_type;
			int			pre_jump_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;

			frame = ack & (CMD_BACKUP-1);
			cmd = &cl.cmds[frame];

			if (cl_pred_mover_active)
			{
				float prev_elapsed = mover_elapsed_s;
				float next_elapsed = mover_elapsed_s + (float)cmd->msec * 0.001f;
				if (next_elapsed > 0.35f)
					next_elapsed = 0.35f;
				mover_elapsed_s = next_elapsed;
				CL_PredMoverStepApply (cur_org, &pm, ground_mover_entnum, prev_elapsed, next_elapsed);
			}

			pre_z = cur_org[2];
			pm.cmd = *cmd;
			CL_ApplyKickAirlockPreStep (&pm, &pred_airlock, &pred_airborne);
			PmoveEx (&pm, cur_org, cur_vel);
			CL_UpdateKickAirlockPostStep (&pm, &pred_airlock, &pred_airborne);
			frame_ran = 1;

			step_dz = cur_org[2] - pre_z;
			cl_pred_org_step[frame] = (step_dz > 63 && step_dz < 160 && (pm.s.pm_flags & PMF_ON_GROUND)) ? (short)step_dz : 0;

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

			// save for debug checking and smooth committed-step visual interpolation
			VectorCopy (cur_org, cl.predicted_origins32[frame]);
			cl_pred_org_duck[frame] = (pm.s.pm_flags & PMF_DUCKED) ? 1 : 0;
			cl_pred_org_seq[frame] = (unsigned int)ack;
			cl_pred_org_valid[frame] = 1;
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
		// was pending. Under phys_smooth, stair smoothing is synchronized strictly to the visual timeline below instead.
		cl_jump_pred_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;
		phys_smooth = (CL_PhysSmoothActive () && !CL_PmVehicle (pm.s.pm_type) && pm.s.pm_type != PM_FREEZE) ? true : false;

		if (!phys_smooth)
		{
			cl_pred_vis_step_valid = false;
			if (!cl_async_on || (cl_pred_step_seq != current - 1 && cl_pred_pending_step_seq != current - 1))
			{
				int		prev_seq = (cl_async_on && cl_pred_step_seq > current - CMD_BACKUP && cl_pred_step_seq < current - 1) ? cl_pred_step_seq : (ack - 2);
				int		oldframe = prev_seq & (CMD_BACKUP-1);

				oldz = cl.predicted_origins32[oldframe][2];
				CL_StepSmooth (cur_org[2] - oldz, &pm);
			}
		}
		cl_pred_step_seq = current - 1;

		// cl_async (legacy path when cl_phys_smooth 0 or non-cl_fps_physics): run a speculative partial-msec PmoveEx.
		// When cl_phys_smooth 1 is active under cl_fps_physics, skip speculative double-PM_SnapPosition and
		// smoothly interpolate visual camera origin between exact committed 12 ms physics states below (Ablation 6b).
		if (!phys_smooth && cl_pending_msec >= 1 && !CL_PmVehicle (pm.s.pm_type))
		{
			usercmd_t	pending;

			CL_PendingCmd (&pending, cl_pending_msec);
			if (cl_pred_mover_active)
			{
				float prev_elapsed = mover_elapsed_s;
				float next_elapsed = mover_elapsed_s + (float)pending.msec * 0.001f;
				if (next_elapsed > 0.35f)
					next_elapsed = 0.35f;
				mover_elapsed_s = next_elapsed;
				CL_PredMoverStepApply (cur_org, &pm, ground_mover_entnum, prev_elapsed, next_elapsed);
			}
			oldz = cur_org[2];
			pm.cmd = pending;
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

			if (cl_pred_pending_step_seq != current && CL_StepSmooth (cur_org[2] - oldz, &pm))
				cl_pred_pending_step_seq = current;
		}

		if (cl_pred_mover_active && ground_mover_entnum > 0 && (pm.s.pm_flags & PMF_ON_GROUND)
			&& !cl.attractloop && cl_pred_movers && cl_pred_movers->value && CL_KPXClientOptsAllowed ())
		{
			const cl_pred_mover_t *rm = CL_PredMoverFind (ground_mover_entnum);
			if (rm)
			{
				final_ridden_mover = *rm;
				have_final_ridden = true;
			}
		}

		/* Sync actively ridden mover visual alignment to exact visual timeline (matching 0.35s physics cap
		 * and smoothly decaying blend on jump/step-off/stop so lifts never pop backward in 1 frame). */
		{
			float vis_lag_s = 0.0f;
			if (phys_smooth)
			{
				double step_ms = (double)CL_PhysSched_VisualStepMsec ();
				double banked_ms = CL_PhysSched_VisualBankedMs ();
				if (step_ms > banked_ms)
					vis_lag_s = (float)((step_ms - banked_ms) * 0.001);
			}

			if (have_final_ridden)
			{
				float vis_elapsed_s = mover_elapsed_s - vis_lag_s;
				if (vis_elapsed_s < 0.0f)
					vis_elapsed_s = 0.0f;
				vis_elapsed_s = CL_MoverClampElapsed (vis_elapsed_s, 0.35f,
					final_ridden_mover.has_remain, final_ridden_mover.remain_s);
				if (cl_pred_ridden_mover.entnum != final_ridden_mover.entnum)
					cl_pred_ridden_blend = 0.0f;
				cl_pred_ridden_mover = final_ridden_mover;
				cl_pred_ridden_elapsed_s = vis_elapsed_s;
				if (cl_pred_ridden_last_frame != cls.framecount)
				{
					float rdt = cls.frametime;
					if (phys_smooth && sys_frame_exact_ms > 0.0 && sys_frame_exact_ms < 250.0)
						rdt = (float)(sys_frame_exact_ms * 0.001);
					if (rdt < 0.0005f) rdt = 0.0005f;
					else if (rdt > 0.1f) rdt = 0.1f;
					cl_pred_ridden_blend += (1.0f - cl_pred_ridden_blend) * (1.0f - expf (-rdt / 0.04f));
					if (cl_pred_ridden_blend > 0.995f)
						cl_pred_ridden_blend = 1.0f;
					cl_pred_ridden_last_frame = cls.framecount;
				}
			}
			else if (cl_pred_ridden_mover.entnum > 0 && cl_pred_ridden_blend > 0.005f
				&& !cl.attractloop && cl_pred_movers && cl_pred_movers->value && CL_KPXClientOptsAllowed ())
			{
				const cl_pred_mover_t *still_m = CL_PredMoverFind (cl_pred_ridden_mover.entnum);
				if (still_m)
				{
					float vis_elapsed_s = mover_elapsed_s - vis_lag_s;
					if (vis_elapsed_s < 0.0f)
						vis_elapsed_s = 0.0f;
					cl_pred_ridden_mover = *still_m;
					cl_pred_ridden_elapsed_s = CL_MoverClampElapsed (vis_elapsed_s, 0.35f,
						still_m->has_remain, still_m->remain_s);
				}
				else
				{
					/* Lift stopped: pin pred_org == snap_org under player's feet while interp ring catches up */
					VectorClear (cl_pred_ridden_mover.vel);
					VectorClear (cl_pred_ridden_mover.avel);
					cl_pred_ridden_elapsed_s = 0.0f;
				}
				if (cl_pred_ridden_last_frame != cls.framecount)
				{
					float rdt = cls.frametime;
					if (phys_smooth && sys_frame_exact_ms > 0.0 && sys_frame_exact_ms < 250.0)
						rdt = (float)(sys_frame_exact_ms * 0.001);
					if (rdt < 0.0005f) rdt = 0.0005f;
					else if (rdt > 0.1f) rdt = 0.1f;
					cl_pred_ridden_blend *= expf (-rdt / 0.05f);
					if (cl_pred_ridden_blend <= 0.005f)
					{
						cl_pred_ridden_mover.entnum = 0;
						cl_pred_ridden_elapsed_s = 0.0f;
						cl_pred_ridden_blend = 0.0f;
					}
					cl_pred_ridden_last_frame = cls.framecount;
				}
			}
			else
			{
				cl_pred_ridden_mover.entnum = 0;
				cl_pred_ridden_elapsed_s = 0.0f;
				cl_pred_ridden_blend = 0.0f;
			}
		}
	}
	cl_pred_mover_active = false;
	cl_pred_mover_elapsed = 0.0f;
	cl_pred_mover_count = 0;
	pm_snap_nearest = false;


	// copy results out for rendering
	cl.predicted_origin[0] = cur_org[0]*0.125f;
	cl.predicted_origin[1] = cur_org[1]*0.125f;
	cl.predicted_origin[2] = cur_org[2]*0.125f;

	{
		int			pred_crouch_ducked = (pm.s.pm_flags & PMF_DUCKED) ? 1 : 0;
		qboolean	pred_crouch_snap = false;

	if (phys_smooth)
	{
		/* Ablation 6b (E-05): Smooth visual interpolation along the exact committed physics timeline.
		 * Visual time trails real time by 1 fixed step (12 ms): lag = step_ms - banked_ms.
		 * Walking back across exact committed cmd.msec spans eliminates:
		 *  - 1/8-unit PM_SnapPosition sawtooth beat judder at 60/90/120/144/240 Hz
		 *  - 25% per-step semi-implicit Euler gravity split error
		 *  - backward camera pop on CL_PhysSched_FlushShot negative borrow (banked_ms < 0)
		 * while leaving discrete 12 ms pmove & server usercmd_t 100% bit-identical!
		 * On ground stair-step spans (cl_pred_org_step > 0), visual Z pins to o_end[2] and stair
		 * smoothing triggers strictly when vis_seq crosses the step so Z never plunges downward or
		 * fights a 12 ms linear ramp against the 100 ms stair smoother. */
		double		step_ms = (double)CL_PhysSched_VisualStepMsec ();
		double		banked_ms = CL_PhysSched_VisualBankedMs ();
		double		rem_lag = step_ms - banked_ms;
		int			seq = current - 1;
		int			vis_seq = current - 1;
		int			steps_back = 0;
		qboolean	snapped_tp = false;
		qboolean	have_fallback_org = false;
		vec3_t		fallback_org;

		while (rem_lag > 0.0 && steps_back < 16 && seq >= (int)cl.first_cmd_seq)
		{
			int		s_end = seq & (CMD_BACKUP - 1);
			int		s_start = (seq - 1) & (CMD_BACKUP - 1);
			int		cmd_ms = cl.cmds[s_end].msec;
			int		span_step;
			vec3_t	o_start, o_end, diff;

			if (cmd_ms < 1)
				break;
			if (!cl_pred_org_valid[s_end] || cl_pred_org_seq[s_end] != (unsigned int)seq
				|| !cl_pred_org_valid[s_start] || cl_pred_org_seq[s_start] != (unsigned int)(seq - 1))
			{
				if (have_fallback_org)
					VectorCopy (fallback_org, cl.predicted_origin);
				break;
			}

			o_end[0]   = cl.predicted_origins32[s_end][0] * 0.125f;
			o_end[1]   = cl.predicted_origins32[s_end][1] * 0.125f;
			o_end[2]   = cl.predicted_origins32[s_end][2] * 0.125f;
			o_start[0] = cl.predicted_origins32[s_start][0] * 0.125f;
			o_start[1] = cl.predicted_origins32[s_start][1] * 0.125f;
			o_start[2] = cl.predicted_origins32[s_start][2] * 0.125f;

			VectorSubtract (o_end, o_start, diff);
			if (DotProduct (diff, diff) > 64.0f * 64.0f)
			{
				VectorCopy (o_end, cl.predicted_origin);
				vis_seq = seq;
				snapped_tp = true;
				break;
			}

			span_step = cl_pred_org_step[s_end];

			if (rem_lag <= (double)cmd_ms)
			{
				float alpha = (float)(1.0 - rem_lag / (double)cmd_ms);
				if (alpha < 0.0f)
					alpha = 0.0f;
				else if (alpha > 1.0f)
					alpha = 1.0f;
				cl.predicted_origin[0] = o_start[0] + (o_end[0] - o_start[0]) * alpha;
				cl.predicted_origin[1] = o_start[1] + (o_end[1] - o_start[1]) * alpha;
				if (span_step > 0)
				{
					/* Offset o_start[2] by the exact stair step absorbed into CL_StepSmoothAccum
					 * so the 100 ms smoother owns the stair rise while any concurrent vertical mover
					 * delta still interpolates smoothly across alpha. */
					float step_start_z = o_start[2] + span_step * 0.125f;
					cl.predicted_origin[2] = step_start_z + (o_end[2] - step_start_z) * alpha;
				}
				else
				{
					cl.predicted_origin[2] = o_start[2] + (o_end[2] - o_start[2]) * alpha;
				}
				vis_seq = seq;
				break;
			}

			VectorCopy (o_start, fallback_org);
			have_fallback_org = true;
			vis_seq = seq - 1;
			rem_lag -= (double)cmd_ms;
			seq--;
			steps_back++;
		}

		if (snapped_tp)
		{
			cl.predicted_step = 0.0f;
			cl_predicted_step_exact_ms = 0.0;
			cl_pred_vis_step_seq = vis_seq;
			cl_pred_vis_step_valid = true;
			pred_crouch_snap = true;
		}
		else if (!cl_pred_vis_step_valid || vis_seq < cl_pred_vis_step_seq
			|| vis_seq - cl_pred_vis_step_seq > CMD_BACKUP / 2)
		{
			cl_pred_vis_step_seq = vis_seq;
			cl_pred_vis_step_valid = true;
		}
		else if (vis_seq > cl_pred_vis_step_seq)
		{
			int total_step = 0;
			int s;
			for (s = cl_pred_vis_step_seq + 1; s <= vis_seq; s++)
			{
				int slot = s & (CMD_BACKUP - 1);
				if (cl_pred_org_valid[slot] && cl_pred_org_seq[slot] == (unsigned int)s)
					total_step += cl_pred_org_step[slot];
			}
			cl_pred_vis_step_seq = vis_seq;
			if (total_step > 0)
				CL_StepSmoothAccum (total_step * 0.125f, pred_now_ms);
		}

		{
			int vslot = vis_seq & (CMD_BACKUP - 1);
			if (cl_pred_org_valid[vslot] && cl_pred_org_seq[vslot] == (unsigned int)vis_seq)
				pred_crouch_ducked = (int)cl_pred_org_duck[vslot];
		}
	}
	else if (cl_move_frac && !CL_PmVehicle (pm.s.pm_type) && pm.s.pm_type != PM_FREEZE)
	{
		// Legacy path: commands cover whole milliseconds; cover sub-ms remainder by velocity
		for (i=0 ; i<3 ; i++)
			cl.predicted_origin[i] += cur_vel[i] * 0.125f * (cl_move_frac * 0.001f);
	}

	/* KPX cl_pred_crouch: advance predicted eye-height smoother once per render frame */
	if (cl_pred_crouch && cl_pred_crouch->value != 0.0f && CL_KPXClientOptsAllowed ()
		&& !cl.attractloop && !(cl.frame.playerstate.pmove.pm_flags & (PMF_NO_PREDICTION | PMF_CHASECAM))
		&& !cl.frame.playerstate.stats[STAT_SWITCH_CAMERA]
		&& CL_PredCrouch_IsNormalMoveType ((int)cl.frame.playerstate.pmove.pm_type))
	{
		if (cl_pred_crouch_last_frame != cls.framecount || pred_crouch_snap)
		{
			float crouch_dt = cls.frametime;
			if (phys_smooth && sys_frame_exact_ms > 0.0 && sys_frame_exact_ms < 250.0)
				crouch_dt = (float)(sys_frame_exact_ms * 0.001);
			CL_PredCrouch_Step (&cl_pred_crouch_state, pred_crouch_ducked, crouch_dt, pred_crouch_snap ? 1 : 0);
			cl_pred_crouch_last_frame = cls.framecount;
		}
	}
	else
	{
		CL_PredCrouch_Reset (&cl_pred_crouch_state);
	}
	}

	if ((phys_smooth || (!frame_ran && cl_phys_smooth && cl_phys_smooth->value && cl_async_on))
		&& !cl.attractloop && !CL_PmVehicle (pm.s.pm_type))
	{
		/* Ablation 6b (E-05): Update rendered viewangles from live post-sleep cl.viewangles on every
		 * render frame — eliminating frame_ran == 0 stale-angle freezes and zero-latency aim lag. */
		if (pm.s.pm_flags & PMF_TIME_TELEPORT)
		{
			float yaw = fmodf (cl.viewangles[YAW] + SHORT2ANGLE(pm.s.delta_angles[YAW]), 360.0f);
			if (!(yaw == yaw)) yaw = 0.0f;
			else if (yaw < 0.0f) yaw += 360.0f;
			cl.predicted_angles[YAW] = yaw;
			cl.predicted_angles[PITCH] = 0.0f;
			cl.predicted_angles[ROLL] = 0.0f;
		}
		else
		{
			for (i = 0; i < 3; i++)
			{
				float a = fmodf (cl.viewangles[i] + SHORT2ANGLE(pm.s.delta_angles[i]), 360.0f);
				if (!(a == a))
					a = 0.0f;
				else if (a < 0.0f)
					a += 360.0f;
				if (i == PITCH && a >= 180.0f)
					a -= 360.0f;
				cl.predicted_angles[i] = a;
			}
			cl.predicted_angles[PITCH] = PM_ClampPitch (cl.predicted_angles[PITCH]);
		}
	}
	else if (frame_ran)
		VectorCopy (pm.viewangles, cl.predicted_angles);
	else
	{
		// Legacy fallback (cl_phys_smooth 0 / vehicles / demos)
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

float CL_PredCrouchOffsetZ (const player_state_t *ps, const player_state_t *ops, float lerp, qboolean teleported)
{
	if (!ps || !ops || !cl_pred_crouch || cl_pred_crouch->value == 0.0f
		|| !CL_KPXClientOptsAllowed () || !cl_predict || !cl_predict->value
		|| cl.attractloop || !cl_pred_crouch_state.initialized)
		return 0.0f;
	if ((ps->pmove.pm_flags & (PMF_NO_PREDICTION | PMF_CHASECAM)) || ps->stats[STAT_SWITCH_CAMERA])
		return 0.0f;
	return CL_PredCrouch_ComputeOffsetZ (&cl_pred_crouch_state,
		(int)ps->pmove.pm_type, (int)ps->pmove.pm_flags,
		(int)ops->pmove.pm_type, (int)ops->pmove.pm_flags,
		lerp, teleported ? 1 : 0);
}
