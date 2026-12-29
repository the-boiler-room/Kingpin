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
 * cl_movecore.c: the movement keys turned into the move of a command. See cl_movecore.h.
 *
 * The move fields are shorts and every statement stores into them, so each key's part is cut to a whole number before the
 * next is added, and the running factor applies to that whole number. Adding the parts up first and cutting once gives
 * different commands (for example 165 instead of 166 for a key held a third of the time while running); keep the order.
 */
#include <math.h>
#include <string.h>
#include "../game/q_shared.h"
#include "cl_movecore.h"

void CL_MoveFromInput (const movein_t *in, usercmd_t *cmd)
{
	cmd->forwardmove = 0;
	cmd->sidemove = 0;
	cmd->upmove = 0;

	if (in->strafe)
	{
		cmd->sidemove += in->sidespeed * in->right;
		cmd->sidemove -= in->sidespeed * in->left;
	}

	cmd->sidemove += in->sidespeed * in->moveright;
	cmd->sidemove -= in->sidespeed * in->moveleft;

	cmd->upmove += in->upspeed * in->up;
	cmd->upmove -= in->upspeed * in->down;

	if (!in->klook)
	{
		cmd->forwardmove += in->forwardspeed * in->forward;
		cmd->forwardmove -= in->forwardspeed * in->back;
	}

	if (in->run)
	{
		cmd->forwardmove *= 2.5;
		cmd->sidemove *= 2.5;
		cmd->upmove *= 2;
	}
}

int CL_PhysStepMsec (float cl_maxfps_val)
{
	int	step;

	if (cl_maxfps_val <= 0.0f || cl_maxfps_val >= 84.0f)
		return CL_PHYS_STEP_MSEC;

	step = (int)ceil (1000.0 / (double)cl_maxfps_val);
	if (step < CL_PHYS_STEP_MSEC)
		step = CL_PHYS_STEP_MSEC;
	else if (step > 100)
		step = 100;
	return step;
}

void CL_PhysSched_Reset (cl_phys_sched_t *s)
{
	if (!s)
		return;
	memset (s, 0, sizeof(*s));
}

double CL_PhysSched_BankedMs (const cl_phys_sched_t *s)
{
	if (!s)
		return 0.0;
	return s->in_idle ? s->idle_ms : s->accum_ms;
}

void CL_PhysSched_Advance (cl_phys_sched_t *s, double frame_exact_ms, float cl_maxfps_val,
						   double idle_interval_ms, int is_idle, int want_ack,
						   cl_phys_plan_t *out_plan)
{
	int		step_ms;
	double	rem;

	if (!out_plan)
		return;
	memset (out_plan, 0, sizeof(*out_plan));

	step_ms = CL_PhysStepMsec (cl_maxfps_val);
	out_plan->step_msec = step_ms;

	if (!s)
		return;

	if (!(frame_exact_ms == frame_exact_ms) || frame_exact_ms < 0.0)
		frame_exact_ms = 0.0;
	else if (frame_exact_ms > CL_PHYS_MAX_ACCUM_MS)
		frame_exact_ms = CL_PHYS_MAX_ACCUM_MS;

	if (idle_interval_ms < (double)step_ms)
		idle_interval_ms = (double)step_ms;

	if (is_idle)
	{
		if (!s->in_idle)
		{
			s->idle_ms = s->accum_ms;
			s->accum_ms = 0.0;
			s->in_idle = 1;
		}
		s->idle_ms += frame_exact_ms;
		if (s->idle_ms > CL_PHYS_MAX_ACCUM_MS)
			s->idle_ms = CL_PHYS_MAX_ACCUM_MS;

		if (want_ack || s->idle_ms >= idle_interval_ms)
		{
			int send_ms = (int)floor (s->idle_ms);
			if (send_ms >= 1)
			{
				if (send_ms > 200)
					send_ms = 200;
				out_plan->idle_pad_msec = send_ms;
				s->idle_ms -= (double)send_ms;
				if (s->idle_ms < 0.0)
					s->idle_ms = 0.0;
			}
		}
		out_plan->is_idle_frame = 1;
		return;
	}

	if (s->in_idle)
	{
		double total = s->idle_ms + frame_exact_ms;
		s->in_idle = 0;
		s->idle_ms = 0.0;
		if (total > CL_PHYS_MAX_ACCUM_MS)
			total = CL_PHYS_MAX_ACCUM_MS;

		if (total >= (double)step_ms)
		{
			double pad = total - (double)step_ms;
			int pad_ms = (int)floor (pad);
			if (pad_ms >= 1)
			{
				if (pad_ms > 200)
					pad_ms = 200;
				out_plan->idle_pad_msec = pad_ms;
				s->accum_ms = total - (double)pad_ms;
			}
			else
			{
				s->accum_ms = total;
			}
		}
		else
		{
			s->accum_ms = total;
		}
	}
	else
	{
		s->accum_ms += frame_exact_ms;
		if (s->accum_ms > CL_PHYS_MAX_ACCUM_MS)
			s->accum_ms = CL_PHYS_MAX_ACCUM_MS;
	}

	while (s->accum_ms >= (double)step_ms && out_plan->num_steps < CL_PHYS_MAX_STEPS_PER_FRAME)
	{
		s->accum_ms -= (double)step_ms;
		out_plan->num_steps++;
	}

	rem = s->accum_ms;
	if (rem < 0.0)
		rem = 0.0;
	else if (rem > 200.0)
		rem = 200.0;
	{
		int		pms = (int)floor (rem);
		float	mfr = (float)(rem - (double)pms);

		if (mfr >= 1.0f)
		{
			if (pms + 1 < step_ms)
			{
				pms++;
				mfr = 0.0f;
			}
			else
			{
				mfr = 0.9999f;
			}
		}
		else if (mfr < 0.0f)
		{
			mfr = 0.0f;
		}
		out_plan->pending_msec = pms;
		out_plan->move_frac = mfr;
	}
}

int CL_PhysSched_FlushShot (cl_phys_sched_t *s, cl_phys_plan_t *plan)
{
	int		step_ms;
	int		flush_ms;
	double	rem;

	if (!s)
		return 0;

	step_ms = (plan && plan->step_msec > 0) ? plan->step_msec : CL_PHYS_STEP_MSEC;

	if (s->in_idle)
	{
		s->accum_ms += s->idle_ms;
		s->idle_ms = 0.0;
		s->in_idle = 0;
	}

	/* Guard against synthetic sub-millisecond fire spam accumulating unbounded borrow debt */
	if (s->accum_ms <= -(double)step_ms)
		return 0;

	flush_ms = (int)floor (s->accum_ms);
	if (flush_ms < 1)
		flush_ms = 1;
	if (flush_ms > 200)
		flush_ms = 200;

	s->accum_ms -= (double)flush_ms;

	if (plan)
	{
		rem = s->accum_ms;
		if (rem < 0.0)
			rem = 0.0;
		else if (rem > 200.0)
			rem = 200.0;
		{
			int		pms = (int)floor (rem);
			float	mfr = (float)(rem - (double)pms);

			if (mfr >= 1.0f)
			{
				if (pms + 1 < step_ms)
				{
					pms++;
					mfr = 0.0f;
				}
				else
				{
					mfr = 0.9999f;
				}
			}
			else if (mfr < 0.0f)
			{
				mfr = 0.0f;
			}
			plan->pending_msec = pms;
			plan->move_frac = mfr;
		}
	}

	return flush_ms;
}

void CL_InterpAuto_ResetState (cl_interp_auto_t *st, float frame_msec)
{
	if (!st)
		return;
	memset (st, 0, sizeof(*st));
	if (frame_msec < 10.0f)
		frame_msec = 100.0f;
	st->last_serverframe = -1;
	st->target_delay_ms = frame_msec;
	st->current_delay_ms = frame_msec;
}

void CL_InterpAuto_OnSnapshot (cl_interp_auto_t *st, int serverframe, double now_ms, float frame_msec, int netchan_dropped)
{
	float	extra;

	if (!st)
		return;
	if (frame_msec < 10.0f)
		frame_msec = 100.0f;

	if (st->has_snap && serverframe > st->last_serverframe)
	{
		int	df = serverframe - st->last_serverframe;
		int	gap = df - 1;

		if (netchan_dropped > gap && netchan_dropped < 32)
			gap = netchan_dropped;

		if (df == 1 && gap <= 0)
		{
			double	dt = now_ms - st->last_snap_ms;
			float	j = (float)fabs (dt - (double)frame_msec);

			if (j > 250.0f)
				j = 250.0f;
			st->snap_jitter_ms += 0.15f * (j - st->snap_jitter_ms);
			st->snap_loss_pct *= 0.90f;
			if (st->snap_loss_pct < 0.0005f)
				st->snap_loss_pct = 0.0f;
		}
		else if (gap > 0 && gap < 32)
		{
			float	sample_loss = (float)gap / (float)(gap + 1);
			st->snap_loss_pct += 0.15f * (sample_loss - st->snap_loss_pct);
		}
	}
	else
	{
		st->snap_jitter_ms = 0.0f;
		st->snap_loss_pct = 0.0f;
		st->current_delay_ms = frame_msec;
	}

	st->last_snap_ms = now_ms;
	st->last_serverframe = serverframe;
	st->has_snap = 1;

	if (st->snap_jitter_ms < 2.0f && st->snap_loss_pct == 0.0f)
	{
		extra = 0.0f;
	}
	else
	{
		float	loss_bonus = st->snap_loss_pct * frame_msec;
		extra = 2.5f * st->snap_jitter_ms + loss_bonus;
	}
	if (extra < 0.0f)
		extra = 0.0f;
	if (extra > CL_INTERP_AUTO_MAX_BIAS_MS)
		extra = CL_INTERP_AUTO_MAX_BIAS_MS;
	st->target_delay_ms = frame_msec + extra;
}

void CL_InterpAuto_StepDelayDt (cl_interp_auto_t *st, float frame_msec, float dt_sec, int enabled)
{
	float	diff, max_delay, max_step;

	if (!st)
		return;
	if (frame_msec < 10.0f)
		frame_msec = 100.0f;
	max_delay = frame_msec + CL_INTERP_AUTO_MAX_BIAS_MS;

	if (!enabled)
	{
		st->current_delay_ms = frame_msec;
		return;
	}

	if (st->target_delay_ms < frame_msec)
		st->target_delay_ms = frame_msec;
	else if (st->target_delay_ms > max_delay)
		st->target_delay_ms = max_delay;

	if (st->current_delay_ms < frame_msec)
		st->current_delay_ms = frame_msec;
	else if (st->current_delay_ms > max_delay)
		st->current_delay_ms = max_delay;

	if (!(dt_sec == dt_sec) || dt_sec < 0.0f)
		dt_sec = 0.0f;
	else if (dt_sec > 0.25f)
		dt_sec = 0.25f;
	max_step = dt_sec * CL_INTERP_AUTO_SLEW_MS_PER_SEC;

	diff = st->target_delay_ms - st->current_delay_ms;
	if (diff > max_step)
		diff = max_step;
	else if (diff < -max_step)
		diff = -max_step;
	st->current_delay_ms += diff;
}

void CL_InterpAuto_StepDelay (cl_interp_auto_t *st, float frame_msec, int enabled)
{
	CL_InterpAuto_StepDelayDt (st, frame_msec, 0.0125f, enabled);
}

float CL_InterpAuto_ExtraDelayMs (const cl_interp_auto_t *st, float frame_msec, int enabled)
{
	float	extra;

	if (!st || !enabled)
		return 0.0f;
	if (frame_msec < 10.0f)
		frame_msec = 100.0f;
	extra = st->current_delay_ms - frame_msec;
	if (extra < 0.0f)
		extra = 0.0f;
	else if (extra > CL_INTERP_AUTO_MAX_BIAS_MS)
		extra = CL_INTERP_AUTO_MAX_BIAS_MS;
	return extra;
}

void CL_DecayPredictionError (vec3_t err, float frametime)
{
	int		i;
	float	len, tau, scale;

	if (!err || frametime <= 0.0f)
		return;
	if (frametime > 0.25f)
		frametime = 0.25f;
	len = sqrtf (err[0] * err[0] + err[1] * err[1] + err[2] * err[2]);
	tau = (len > 12.0f) ? 0.040f : 0.080f;
	scale = expf (-frametime / tau);
	for (i = 0; i < 3; i++)
	{
		err[i] *= scale;
		if (fabsf (err[i]) < 0.05f)
			err[i] = 0.0f;
	}
}

void CL_JumpLatch_Reset (cl_jump_latch_t *j)
{
	if (!j)
		return;
	memset (j, 0, sizeof(*j));
}

void CL_JumpLatch_OnDown (cl_jump_latch_t *j)
{
	if (!j)
		return;
	j->buffer_ms = CL_JUMP_BUFFER_MS;
	if (j->saw_release)
		j->pending_repress = 1;
	j->saw_release = 0;
}

void CL_JumpLatch_OnUp (cl_jump_latch_t *j)
{
	if (!j)
		return;
	j->saw_release = 1;
}

void CL_JumpLatch_OnCrouchDown (cl_jump_latch_t *j)
{
	if (!j)
		return;
	j->buffer_ms = 0;
	j->pending_repress = 0;
}

void CL_JumpLatch_OnJumpTaken (cl_jump_latch_t *j)
{
	if (!j)
		return;
	j->buffer_ms = 0;
}

int CL_JumpLatch_Active (const cl_jump_latch_t *j)
{
	if (!j)
		return 0;
	return (j->buffer_ms > 0 || j->pending_repress) ? 1 : 0;
}

float CL_JumpLatch_ConsumeStep (cl_jump_latch_t *j, int key_is_down, int jump_held_active, int step_msec)
{
	if (!j)
		return key_is_down ? 1.0f : 0.0f;

	if (step_msec < 1)
		step_msec = 1;

	/* If player genuinely released and re-pressed jump while PMF_JUMP_HELD is still set,
	 * emit one 0-upmove step so PM_CheckJump clears PMF_JUMP_HELD, keeping buffer_ms intact
	 * for the immediate next fixed step. */
	if (j->pending_repress && jump_held_active)
	{
		j->pending_repress = 0;
		return 0.0f;
	}
	j->pending_repress = 0;

	if (j->buffer_ms > 0)
	{
		j->buffer_ms -= step_msec;
		if (j->buffer_ms < 0)
			j->buffer_ms = 0;
		return 1.0f;
	}

	if (key_is_down)
		return 1.0f;

	j->saw_release = 0;
	return 0.0f;
}

void CL_PredCrouch_Reset (cl_pred_crouch_t *st)
{
	if (!st)
		return;
	st->initialized = 0;
	st->pred_ducked = 0;
	st->smooth_vh = CL_PRED_CROUCH_STAND_VH;
}

int CL_PredCrouch_IsNormalMoveType (int pm_type)
{
	return (pm_type == PM_NORMAL || pm_type == PM_NORMAL_WITH_JETPACK) ? 1 : 0;
}

float CL_PredCrouch_BaseVH (int pm_flags)
{
	return (pm_flags & PMF_DUCKED) ? CL_PRED_CROUCH_DUCK_VH : CL_PRED_CROUCH_STAND_VH;
}

void CL_PredCrouch_Step (cl_pred_crouch_t *st, int pred_ducked, float dt_sec, int snap_immediate)
{
	float	target_vh;

	if (!st)
		return;

	pred_ducked = pred_ducked ? 1 : 0;
	target_vh = pred_ducked ? CL_PRED_CROUCH_DUCK_VH : CL_PRED_CROUCH_STAND_VH;
	st->pred_ducked = pred_ducked;

	if (!st->initialized || snap_immediate)
	{
		st->smooth_vh = target_vh;
		st->initialized = 1;
		return;
	}

	if (!(dt_sec == dt_sec) || dt_sec <= 0.0f)
		return;
	if (dt_sec > 0.1f)
		dt_sec = 0.1f;

	{
		float alpha = 1.0f - expf (-dt_sec / CL_PRED_CROUCH_SMOOTH_TAU);
		st->smooth_vh += (target_vh - st->smooth_vh) * alpha;
		if (fabsf (target_vh - st->smooth_vh) < 0.01f)
			st->smooth_vh = target_vh;
	}
}

float CL_PredCrouch_ComputeOffsetZ (const cl_pred_crouch_t *st, int ps_pm_type, int ps_pm_flags,
									int ops_pm_type, int ops_pm_flags, float lerp, int teleported)
{
	float	ps_base_vh;
	float	ops_base_vh;
	float	snap_lerped_vh;
	float	delta;

	if (!st || !st->initialized)
		return 0.0f;
	if (!CL_PredCrouch_IsNormalMoveType (ps_pm_type))
		return 0.0f;
	if (!(lerp == lerp))
		lerp = 1.0f;

	ps_base_vh = CL_PredCrouch_BaseVH (ps_pm_flags);
	if (!teleported && CL_PredCrouch_IsNormalMoveType (ops_pm_type))
		ops_base_vh = CL_PredCrouch_BaseVH (ops_pm_flags);
	else
		ops_base_vh = ps_base_vh;

	/* Uses the exact same unclamped lerp as CL_CalcViewValues so snapshot crouch transitions
	 * cancel out algebraically even under cl_clock_smooth extrapolation (lerp > 1.0). */
	snap_lerped_vh = ops_base_vh + lerp * (ps_base_vh - ops_base_vh);
	delta = st->smooth_vh - snap_lerped_vh;

	if (delta > 48.0f)
		delta = 48.0f;
	else if (delta < -48.0f)
		delta = -48.0f;
	return delta;
}

float CL_MoverClampElapsed (float elapsed_s, float max_extrap_s, int has_stop_remain, float stop_remain_s)
{
	if (!(elapsed_s == elapsed_s) || elapsed_s <= 0.0f)
		return 0.0f;
	if (max_extrap_s > 0.0f && elapsed_s > max_extrap_s)
		elapsed_s = max_extrap_s;
	if (has_stop_remain)
	{
		if (stop_remain_s <= 0.0f)
			return 0.0f;
		if (elapsed_s > stop_remain_s)
			elapsed_s = stop_remain_s;
	}
	return elapsed_s;
}

void CL_MoverCarryStep (const vec3_t player_org, const vec3_t mover_org,
						const vec3_t mover_vel, const vec3_t mover_avel,
						float dt_sec, vec3_t out_delta)
{
	vec3_t	move, amove, neg_amove, forward, right, up, rel, rot, move2;

	VectorClear (out_delta);
	if (!(dt_sec == dt_sec) || dt_sec <= 0.0f)
		return;

	if (mover_vel)
	{
		move[0] = mover_vel[0] * dt_sec;
		move[1] = mover_vel[1] * dt_sec;
		move[2] = mover_vel[2] * dt_sec;
	}
	else
		VectorClear (move);

	VectorCopy (move, out_delta);

	if (mover_avel && (mover_avel[0] != 0.0f || mover_avel[1] != 0.0f || mover_avel[2] != 0.0f))
	{
		/* Matches Kingpin g_phys.c:SV_Push exact sign convention:
		 * AngleVectors(-amove, fwd, right, up); org2 = (dot(rel,fwd), -dot(rel,right), dot(rel,up)) */
		amove[0] = mover_avel[0] * dt_sec;
		amove[1] = mover_avel[1] * dt_sec;
		amove[2] = mover_avel[2] * dt_sec;
		VectorSubtract (vec3_origin, amove, neg_amove);
		AngleVectors (neg_amove, forward, right, up);

		VectorSubtract (player_org, mover_org, rel);
		rot[0] = DotProduct (rel, forward);
		rot[1] = -DotProduct (rel, right);
		rot[2] = DotProduct (rel, up);
		VectorSubtract (rot, rel, move2);
		VectorAdd (out_delta, move2, out_delta);
	}
}
