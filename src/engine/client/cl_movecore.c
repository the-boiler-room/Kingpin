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
