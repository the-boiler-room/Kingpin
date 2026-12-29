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
 * cl_movecore.h: the movement keys turned into the move of a command, without the input system. The command sent
 * (CL_BaseMove) and the command predicted before it is sent (CL_PendingCmd) both build their move here, so the two agree.
 */
#ifndef CL_MOVECORE_H
#define CL_MOVECORE_H

// usercmd_t comes from q_shared.h, which has no include guard: include it (or client.h) before this header

typedef struct
{
	// the part of the command's time each key was down, 0..1
	float	forward, back, moveleft, moveright, left, right, up, down;
	int		strafe;		// +strafe: left / right move sideways instead of turning
	int		klook;		// +klook: forward / back look instead of moving
	int		run;		// the speed key and cl_run together ask for running (0 or 1)
	float	forwardspeed, sidespeed, upspeed;	// cl_forwardspeed, cl_sidespeed, cl_upspeed
} movein_t;

// sets cmd's forwardmove, sidemove and upmove; nothing else in cmd is touched. Each key's part is added to the move in
// turn (a whole number after every step) and running scales the result, as the original game builds its commands
void CL_MoveFromInput (const movein_t *in, usercmd_t *cmd);

/*
 * KPX cl_fps_physics: framerate-independent fixed physics timestep scheduler and
 * zero-drop jump / bunnyhop / double-jump input latch.
 *
 * Canonical step is 12 ms (83.33 Hz): matches 1999 Kingpin's integer-ms cl_maxfps 90
 * sweet spot, has 0/8 flat-ground PMF_TIME_LAND lockouts and 8/8 crate double-jumps
 * on both stock and kpded2 "snp" servers, and stays below sv_maxpps 90 limits.
 */
#define CL_PHYS_STEP_MSEC           12
#define CL_PHYS_MAX_STEPS_PER_FRAME 5
#define CL_PHYS_MAX_ACCUM_MS        200.0
#define CL_JUMP_BUFFER_MS           28
#define CL_INTERP_AUTO_MAX_BIAS_MS  75.0f
#define CL_INTERP_AUTO_SLEW_MS_PER_SEC 40.0f

typedef struct
{
	double	accum_ms;		/* active fractional time accumulated toward next step_msec */
	double	idle_ms;		/* elapsed ms banked while stationary with zero input */
	int		in_idle;		/* 1 while previous frame was idle */
} cl_phys_sched_t;

typedef struct
{
	int		step_msec;		/* canonical fixed step for this frame (12 ms normally) */
	int		idle_pad_msec;	/* >0: emit one zero-input idle command of this msec first */
	int		num_steps;		/* 0..CL_PHYS_MAX_STEPS_PER_FRAME fixed-step commands to emit */
	int		pending_msec;	/* whole ms remainder for CL_PendingCmd (0..step_msec-1) */
	float	move_frac;		/* fractional ms remainder [0..1) for cl_move_frac */
	int		is_idle_frame;	/* 1 if frame remained idle */
} cl_phys_plan_t;

typedef struct
{
	int		buffer_ms;		/* remaining ms of fresh jump-press buffer */
	int		saw_release;	/* 1 if jump was released since previous press */
	int		pending_repress;/* 1 if a genuine release+repress needs PMF_JUMP_HELD cleared */
} cl_jump_latch_t;

int		CL_PhysStepMsec (float cl_maxfps_val);
void	CL_PhysSched_Reset (cl_phys_sched_t *s);
double	CL_PhysSched_BankedMs (const cl_phys_sched_t *s);
void	CL_PhysSched_Advance (cl_phys_sched_t *s, double frame_exact_ms, float cl_maxfps_val,
							  double idle_interval_ms, int is_idle, int want_ack,
							  cl_phys_plan_t *out_plan);
/* Instant-shot fast-path: flush banked time (or borrow 1 ms without double-charging) so
 * fire edges go out immediately even between 12 ms physics boundaries. Returns flushed msec (>0) or 0. */
int		CL_PhysSched_FlushShot (cl_phys_sched_t *s, cl_phys_plan_t *plan);

/* Step 5a 1.3: adaptive snapshot interpolation delay [1.0*frame_msec, 2.0*frame_msec] */
typedef struct
{
	double	last_snap_ms;
	int		last_serverframe;
	int		has_snap;
	float	snap_jitter_ms;
	float	snap_loss_pct;
	float	target_delay_ms;
	float	current_delay_ms;
} cl_interp_auto_t;

void	CL_InterpAuto_ResetState (cl_interp_auto_t *st, float frame_msec);
void	CL_InterpAuto_OnSnapshot (cl_interp_auto_t *st, int serverframe, double now_ms, float frame_msec, int netchan_dropped);
void	CL_InterpAuto_StepDelay (cl_interp_auto_t *st, float frame_msec, int enabled);
void	CL_InterpAuto_StepDelayDt (cl_interp_auto_t *st, float frame_msec, float dt_sec, int enabled);
float	CL_InterpAuto_ExtraDelayMs (const cl_interp_auto_t *st, float frame_msec, int enabled);

/* Step 5a 1.3: framerate-independent exponential decay for cl.prediction_error (~80 ms tau, 0.05u floor) */
void	CL_DecayPredictionError (vec3_t err, float frametime);

void	CL_JumpLatch_Reset (cl_jump_latch_t *j);
void	CL_JumpLatch_OnDown (cl_jump_latch_t *j);
void	CL_JumpLatch_OnUp (cl_jump_latch_t *j);
void	CL_JumpLatch_OnCrouchDown (cl_jump_latch_t *j);
void	CL_JumpLatch_OnJumpTaken (cl_jump_latch_t *j);
int		CL_JumpLatch_Active (const cl_jump_latch_t *j);
float	CL_JumpLatch_ConsumeStep (cl_jump_latch_t *j, int key_is_down, int jump_held_active, int step_msec);

/* KPX cl_pred_crouch: pure client-side crouch eye-height prediction (zero wire changes) */
#define CL_PRED_CROUCH_STAND_VH		36.0f
#define CL_PRED_CROUCH_DUCK_VH		18.0f
#define CL_PRED_CROUCH_SMOOTH_TAU	0.045f

typedef struct
{
	int		initialized;
	int		pred_ducked;
	float	smooth_vh;
} cl_pred_crouch_t;

void	CL_PredCrouch_Reset (cl_pred_crouch_t *st);
int		CL_PredCrouch_IsNormalMoveType (int pm_type);
float	CL_PredCrouch_BaseVH (int pm_flags);
void	CL_PredCrouch_Step (cl_pred_crouch_t *st, int pred_ducked, float dt_sec, int snap_immediate);
float	CL_PredCrouch_ComputeOffsetZ (const cl_pred_crouch_t *st, int ps_pm_type, int ps_pm_flags,
									  int ops_pm_type, int ops_pm_flags, float lerp, int teleported);

/* KPX cl_pred_movers: linear + orbital rotating-ground carry matching server SV_Push */
float	CL_MoverClampElapsed (float elapsed_s, float max_extrap_s, int has_stop_remain, float stop_remain_s);
void	CL_MoverCarryStep (const vec3_t player_org, const vec3_t mover_org,
						   const vec3_t mover_vel, const vec3_t mover_avel,
						   float dt_sec, vec3_t out_delta);

#endif
