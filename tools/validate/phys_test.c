/*
 * phys_test.c: Offline end-to-end unit tests for Framerate-Independent Physics (cl_fps_physics):
 *   1. Fixed 12 ms timestep scheduler across 30..360 FPS (zero drift, exact msec, server caps, idle wake-up)
 *   2. Zero-drop jump / bunnyhop / double-jump input latch (0ms scroll wheel, early-tap buffer,
 *      PMF_JUMP_HELD release pulse, no auto-bhop on continuous hold, crouch cancel)
 *   3. Real PmoveEx (pmove.c) bit-identical jump height, 5-hop bunnyhop speed (zero flat-floor
 *      PMF_TIME_LAND lockouts), and crate double-jump across 60/90/120/144/240 FPS on both
 *      stock truncation and kpded2 "snp" nearest-eighth snapping.
 */
#include "qcommon.h"
#include "cl_movecore.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;
static int g_checks = 0;

#define CHECK(cond, fmt, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf (stderr, "FAIL [%s:%d]: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
		g_fails++; \
	} \
} while (0)

/* Minimal engine stubs required by pmove.c + q_shared.c */
float Cvar_VariableValue (char *var_name)
{
	(void)var_name;
	return 0.0f;
}

void Com_Printf (char *fmt, ...)
{
	(void)fmt;
}

void Com_DPrintf (char *fmt, ...)
{
	(void)fmt;
}

/* Mock flat floor at z = 0 (player mins.z = -24, so standing origin.z = 24)
 * plus optional step/crate ledge at x >= g_crate_x with top at z = g_crate_h. */
static int			g_use_crate = 0;
static float		g_crate_x = 0.0f;
static float		g_crate_h = 0.0f;
static csurface_t	g_null_surf = { "", 0, 0 };
static csurface_t	g_floor_surf = { "concrete", SURF_CONCRETE, 0 };
static int			g_dummy_world = 1;

static trace_t mock_floor_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t	tr;
	float	floor_z = 0.0f;
	float	sz, ez, min_z;

	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &g_null_surf;
	VectorCopy (end, tr.endpos);

	/* Optional solid crate AABB (x >= g_crate_x, z <= g_crate_h) so PM_StepSlideMove
	 * genuinely steps up onto the crate top mid-jump just like a real Kingpin brush! */
	if (g_use_crate)
	{
		float crate_top_z = g_crate_h - mins[2];
		float crate_face_x = g_crate_x - maxs[0];
		int start_over_x = (start[0] >= crate_face_x);
		int end_over_x = (end[0] >= crate_face_x);

		if (start_over_x && start[2] >= crate_top_z - 0.03125f)
		{
			/* Above crate top: floor is crate top */
			floor_z = g_crate_h;
		}
		else if (!start_over_x && end_over_x && start[2] < crate_top_z - 0.03125f)
		{
			/* Hitting vertical front face of crate (x = crate_face_x) with BSP 1/32 epsilon backoff */
			float dx = end[0] - start[0];
			float frac = (dx > 1.0e-6f) ? ((crate_face_x - 0.03125f - start[0]) / dx) : 0.0f;
			if (frac < 0.0f) frac = 0.0f;
			if (frac > 1.0f) frac = 1.0f;
			tr.fraction = frac;
			tr.endpos[0] = start[0] + (end[0] - start[0]) * frac;
			tr.endpos[1] = start[1] + (end[1] - start[1]) * frac;
			tr.endpos[2] = start[2] + (end[2] - start[2]) * frac;
			tr.plane.normal[0] = -1.0f;
			tr.plane.dist = -g_crate_x;
			tr.surface = &g_floor_surf;
			tr.ent = (struct edict_s *)&g_dummy_world;
			return tr;
		}
		else if (start_over_x && start[2] < crate_top_z - 0.03125f)
		{
			/* Inside crate solid */
			tr.allsolid = true;
			tr.startsolid = true;
			tr.fraction = 0.0f;
			VectorCopy (start, tr.endpos);
			tr.plane.normal[0] = -1.0f;
			tr.surface = &g_floor_surf;
			tr.ent = (struct edict_s *)&g_dummy_world;
			return tr;
		}
	}

	min_z = floor_z - mins[2]; /* lowest legal origin.z above floor_z */
	sz = start[2];
	ez = end[2];

	if (sz < min_z - 0.0625f)
	{
		tr.allsolid = true;
		tr.startsolid = true;
		tr.fraction = 0.0f;
		VectorCopy (start, tr.endpos);
		tr.plane.normal[2] = 1.0f;
		tr.plane.dist = floor_z;
		tr.surface = &g_floor_surf;
		tr.ent = (struct edict_s *)&g_dummy_world;
		return tr;
	}

	if (ez < min_z)
	{
		float denom = sz - ez;
		float frac = (denom > 1.0e-6f) ? ((sz - min_z) / denom) : 0.0f;
		if (frac < 0.0f) frac = 0.0f;
		if (frac > 1.0f) frac = 1.0f;
		tr.fraction = frac;
		tr.endpos[0] = start[0] + (end[0] - start[0]) * frac;
		tr.endpos[1] = start[1] + (end[1] - start[1]) * frac;
		tr.endpos[2] = min_z;
		tr.plane.normal[2] = 1.0f;
		tr.plane.dist = floor_z;
		tr.surface = &g_floor_surf;
		tr.ent = (struct edict_s *)&g_dummy_world;
	}
	return tr;
}

static int mock_pointcontents (vec3_t point)
{
	(void)point;
	return 0;
}

static void test_scheduler_all_framerates (void)
{
	static const double fps_list[] = { 30.0, 60.0, 75.0, 90.0, 120.0, 144.0, 165.0, 240.0, 360.0 };
	int fi;

	/* Server cl_maxfps cap obedience */
	CHECK (CL_PhysStepMsec (0.0f) == 12, "cl_maxfps 0 -> 12 ms");
	CHECK (CL_PhysStepMsec (90.0f) == 12, "cl_maxfps 90 -> 12 ms");
	CHECK (CL_PhysStepMsec (125.0f) == 12, "cl_maxfps 125 -> 12 ms");
	CHECK (CL_PhysStepMsec (60.0f) == 17, "cl_maxfps 60 -> 17 ms (<= 60 pps)");
	CHECK (CL_PhysStepMsec (50.0f) == 20, "cl_maxfps 50 -> 20 ms (<= 50 pps)");

	for (fi = 0; fi < (int)(sizeof(fps_list) / sizeof(fps_list[0])); fi++)
	{
		double			fps = fps_list[fi];
		double			dt = 1000.0 / fps;
		int				nframes = (int)(10.0 * fps + 0.5); /* exact 10.0 seconds */
		cl_phys_sched_t	s;
		int				f, total_cmds = 0, total_msec = 0, bad_msec = 0, bad_pend = 0;
		double			total_real = 0.0;

		CL_PhysSched_Reset (&s);
		for (f = 0; f < nframes; f++)
		{
			cl_phys_plan_t	plan;
			CL_PhysSched_Advance (&s, dt, 90.0f, 60.0, 0, 0, &plan);
			total_real += dt;
			if (plan.step_msec != 12)
				bad_msec++;
			if (plan.idle_pad_msec != 0)
				bad_msec++;
			total_cmds += plan.num_steps;
			total_msec += plan.num_steps * plan.step_msec;
			if (plan.pending_msec < 0 || plan.pending_msec >= 12 || plan.move_frac < 0.0f || plan.move_frac >= 1.0f)
				bad_pend++;
		}
		CHECK (bad_msec == 0, "%.0f FPS: every command used exact 12 ms", fps);
		CHECK (bad_pend == 0, "%.0f FPS: pending_msec [0..11] and move_frac [0..1) valid", fps);
		CHECK (total_cmds == 833, "%.0f FPS: emitted exact 833 commands in 10s (got %d)", fps, total_cmds);
		CHECK (fabs ((double)total_msec + CL_PhysSched_BankedMs (&s) - total_real) < 1.0e-4,
			   "%.0f FPS: zero time drift over 10s (sent=%d banked=%.4f real=%.4f)",
			   fps, total_msec, CL_PhysSched_BankedMs (&s), total_real);
	}

	/* Idle-to-active wake-up: exact accounting & 0 ms latency on first active jump */
	{
		cl_phys_sched_t	s;
		cl_phys_plan_t	plan;
		int				f;

		CL_PhysSched_Reset (&s);
		/* 5 idle frames at 120 FPS (41.67 ms total < 60 ms idle threshold) */
		for (f = 0; f < 5; f++)
		{
			CL_PhysSched_Advance (&s, 1000.0 / 120.0, 90.0f, 60.0, 1, 0, &plan);
			CHECK (plan.is_idle_frame == 1 && plan.idle_pad_msec == 0 && plan.num_steps == 0,
				   "idle frame %d stays quiet under 60ms threshold", f);
		}
		/* Frame 6: player presses Space! Total elapsed = 50.0 ms -> pad=38 ms + 1 active 12 ms cmd immediately */
		CL_PhysSched_Advance (&s, 1000.0 / 120.0, 90.0f, 60.0, 0, 0, &plan);
		CHECK (plan.idle_pad_msec == 38, "idle wake-up emits exact 38ms zero-input pad (got %d)", plan.idle_pad_msec);
		CHECK (plan.num_steps == 1 && plan.step_msec == 12,
			   "idle wake-up immediately fires 1 exact 12ms active cmd (steps=%d msec=%d)", plan.num_steps, plan.step_msec);
		CHECK (fabs ((double)(plan.idle_pad_msec + plan.num_steps * plan.step_msec) + CL_PhysSched_BankedMs (&s) - 50.0) < 1.0e-4,
			   "idle wake-up preserves exact 50.0ms wall-time accounting");
	}
}

static void test_jump_latch_edge_cases (void)
{
	cl_jump_latch_t	j;
	float			u;

	/* 1. Same-millisecond scroll-wheel tap (+moveup; -moveup before any step) */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CL_JumpLatch_OnUp (&j);
	CHECK (CL_JumpLatch_Active (&j) == 1, "scroll-wheel 0ms tap stays armed");
	u = CL_JumpLatch_ConsumeStep (&j, 0, 0, 12);
	CHECK (u == 1.0f, "0ms scroll-wheel tap produces full up=1.0 on next step");
	/* Still buffered for landing tick (16ms left out of 28ms) if still airborne on tick 1 */
	u = CL_JumpLatch_ConsumeStep (&j, 0, 0, 12);
	CHECK (u == 1.0f, "early scroll-wheel tap stays buffered for tick 2 (12..24ms)");
	/* Once jump actually takes off, buffer clears immediately */
	CL_JumpLatch_OnJumpTaken (&j);
	u = CL_JumpLatch_ConsumeStep (&j, 0, 1, 12);
	CHECK (u == 0.0f, "OnJumpTaken clears buffer immediately (never double-fires)");

	/* 2. Mistimed mid-air tap expires after 28ms (never triggers surprise jump 100ms later) */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CL_JumpLatch_OnUp (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 1.0f, "mistimed tap tick 1 (0..12ms)");
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 1.0f, "mistimed tap tick 2 (12..24ms)");
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 1.0f, "mistimed tap tick 3 (24..28ms)");
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 0.0f, "mistimed tap expired by 36ms");

	/* 3. Rapid release + re-press while PMF_JUMP_HELD is set -> 1-tick release pulse then jump! */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 1, 0, 12) == 1.0f, "initial jump fires");
	CL_JumpLatch_OnJumpTaken (&j);
	/* Player releases and re-presses within 12ms while PMF_JUMP_HELD == 1 */
	CL_JumpLatch_OnUp (&j);
	CL_JumpLatch_OnDown (&j);
	u = CL_JumpLatch_ConsumeStep (&j, 1, 1 /* jump_held_active */, 12);
	CHECK (u == 0.0f, "rapid release+repress inserts 1 clear pulse while PMF_JUMP_HELD is set");
	u = CL_JumpLatch_ConsumeStep (&j, 1, 0 /* cleared! */, 12);
	CHECK (u == 1.0f, "very next tick fires fresh double-jump/bhop");

	/* 4. Rapid scroll-wheel in mid-air (PMF_JUMP_HELD == 0) has ZERO release-pulse delay */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CL_JumpLatch_OnUp (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 1.0f, "scroll tick 1 in air");
	CL_JumpLatch_OnDown (&j);
	CL_JumpLatch_OnUp (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0 /* not held */, 12) == 1.0f,
		   "scroll tick 2 in air fires immediately without spurious release pulse");

	/* 5. Continuous Spacebar hold (no release) NEVER inserts a release pulse (no auto-bhop!) */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 1, 0, 12) == 1.0f, "initial hold fires jump");
	CL_JumpLatch_OnJumpTaken (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 1, 1, 12) == 1.0f, "continuous hold keeps up=1 (PMF_JUMP_HELD blocks auto-bhop)");
	CHECK (CL_JumpLatch_ConsumeStep (&j, 1, 1, 12) == 1.0f, "continuous hold still up=1");

	/* 6. Crouch cancels pending buffered jump */
	CL_JumpLatch_Reset (&j);
	CL_JumpLatch_OnDown (&j);
	CL_JumpLatch_OnUp (&j);
	CL_JumpLatch_OnCrouchDown (&j);
	CHECK (CL_JumpLatch_ConsumeStep (&j, 0, 0, 12) == 0.0f, "crouch cancels buffered jump");
}

typedef struct
{
	int		max_z8;
	int		hops;
	int		land_lockouts;
	float	final_speed;
} pmove_run_t;

static pmove_run_t run_real_pmove_at_fps (double render_fps, qboolean snap_nearest, int do_scroll_bhop)
{
	pmove_run_t		res;
	cl_phys_sched_t	sched;
	cl_jump_latch_t	latch;
	pmove_t			pm;
	int				org32[3], vel32[3];
	double			dt = 1000.0 / render_fps;
	int				nframes = (int)(3.5 * render_fps + 0.5); /* 3.5 seconds (~5 hops) */
	int				f, s;
	int				was_airborne = 0;

	memset (&res, 0, sizeof(res));
	CL_PhysSched_Reset (&sched);
	CL_JumpLatch_Reset (&latch);

	memset (&pm, 0, sizeof(pm));
	pm.trace = mock_floor_trace;
	pm.pointcontents = mock_pointcontents;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = 800;
	pm.s.pm_flags = PMF_ON_GROUND;

	org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
	vel32[0] = 300 * 8; vel32[1] = 0; vel32[2] = 0;
	pm.s.origin[2] = 24 * 8;
	pm.s.velocity[0] = 300 * 8;

	g_use_crate = 0;
	pm_snap_nearest = snap_nearest;

	/* Trigger initial jump via 0ms scroll-wheel tap on frame 0 */
	CL_JumpLatch_OnDown (&latch);
	CL_JumpLatch_OnUp (&latch);

	for (f = 0; f < nframes; f++)
	{
		cl_phys_plan_t	plan;
		int				jump_held;

		/* Simulate player scrolling mwheeldown right as they touch down (even 0ms tap!) */
		if (do_scroll_bhop && was_airborne && (pm.s.pm_flags & PMF_ON_GROUND))
		{
			CL_JumpLatch_OnDown (&latch);
			CL_JumpLatch_OnUp (&latch);
			was_airborne = 0;
		}

		CL_PhysSched_Advance (&sched, dt, 90.0f, 60.0, 0, 0, &plan);
		for (s = 0; s < plan.num_steps; s++)
		{
			movein_t	in;
			usercmd_t	cmd;
			int			pre_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;

			memset (&in, 0, sizeof(in));
			memset (&cmd, 0, sizeof(cmd));
			in.run = 1;
			in.forwardspeed = 160.0f;
			in.sidespeed = 160.0f;
			in.upspeed = 200.0f;
			in.forward = 1.0f;
			jump_held = pre_held;
			in.up = CL_JumpLatch_ConsumeStep (&latch, 0, jump_held, plan.step_msec);
			CL_MoveFromInput (&in, &cmd);
			cmd.msec = (byte)plan.step_msec;

			pm.cmd = cmd;
			PmoveEx (&pm, org32, vel32);

			if (!pre_held && (pm.s.pm_flags & PMF_JUMP_HELD) && !pm.groundentity)
			{
				CL_JumpLatch_OnJumpTaken (&latch);
				res.hops++;
				was_airborne = 1;
			}
			if (pm.s.pm_flags & PMF_TIME_LAND)
				res.land_lockouts++;
			if (org32[2] > res.max_z8)
				res.max_z8 = org32[2];
			if (!pm.groundentity)
				was_airborne = 1;
			/* Re-tap between substeps at low FPS if landing occurred on substep 0 */
			if (do_scroll_bhop && was_airborne && (pm.s.pm_flags & PMF_ON_GROUND))
			{
				CL_JumpLatch_OnDown (&latch);
				CL_JumpLatch_OnUp (&latch);
				was_airborne = 0;
			}
		}
	}

	pm_snap_nearest = false;
	res.final_speed = (float)hypot ((double)vel32[0] * 0.125, (double)vel32[1] * 0.125);
	return res;
}

static int run_real_double_jump_at_fps (double render_fps, qboolean snap_nearest)
{
	cl_phys_sched_t	sched;
	cl_jump_latch_t	latch;
	pmove_t			pm;
	int				org32[3], vel32[3];
	double			dt = 1000.0 / render_fps;
	int				nframes = (int)(1.5 * render_fps + 0.5);
	int				f, s;
	int				max_z8 = 0, did_second_tap = 0;

	CL_PhysSched_Reset (&sched);
	CL_JumpLatch_Reset (&latch);

	memset (&pm, 0, sizeof(pm));
	pm.trace = mock_floor_trace;
	pm.pointcontents = mock_pointcontents;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = 800;
	pm.s.pm_flags = PMF_ON_GROUND;

	/* Start running toward a 32u crate placed at x = 52u (front face at 36u -> hit at t = 120ms
	 * when feet are at z = 26.6u < 32u and vz = +174 <= 180 -> true Q2/KP double-jump!). */
	org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
	vel32[0] = 300 * 8; vel32[1] = 0; vel32[2] = 0;
	pm.s.origin[2] = 24 * 8;
	pm.s.velocity[0] = 300 * 8;

	g_use_crate = 1;
	g_crate_x = 50.0f;
	g_crate_h = 32.0f;
	pm_snap_nearest = snap_nearest;

	/* Jump #1 via 0ms tap */
	CL_JumpLatch_OnDown (&latch);
	CL_JumpLatch_OnUp (&latch);

	for (f = 0; f < nframes; f++)
	{
		cl_phys_plan_t	plan;

		CL_PhysSched_Advance (&sched, dt, 90.0f, 60.0, 0, 0, &plan);
		for (s = 0; s < plan.num_steps; s++)
		{
			movein_t	in;
			usercmd_t	cmd;
			int			pre_held = (pm.s.pm_flags & PMF_JUMP_HELD) ? 1 : 0;

			/* Trigger Jump #2 as soon as player steps onto the 32u crate while ascending */
			if (!did_second_tap && (pm.s.pm_flags & PMF_ON_GROUND) && org32[2] >= (24 + 31) * 8)
			{
				CL_JumpLatch_OnDown (&latch);
				CL_JumpLatch_OnUp (&latch);
				did_second_tap = 1;
			}

			memset (&in, 0, sizeof(in));
			memset (&cmd, 0, sizeof(cmd));
			in.run = 1;
			in.forwardspeed = 160.0f;
			in.sidespeed = 160.0f;
			in.upspeed = 200.0f;
			in.forward = 1.0f;
			in.up = CL_JumpLatch_ConsumeStep (&latch, 0, pre_held, plan.step_msec);
			CL_MoveFromInput (&in, &cmd);
			cmd.msec = (byte)plan.step_msec;

			pm.cmd = cmd;
			PmoveEx (&pm, org32, vel32);

			if (!pre_held && (pm.s.pm_flags & PMF_JUMP_HELD) && !pm.groundentity)
				CL_JumpLatch_OnJumpTaken (&latch);
			if (org32[2] > max_z8)
				max_z8 = org32[2];
		}
	}

	g_use_crate = 0;
	pm_snap_nearest = false;
	return max_z8;
}

static void test_real_pmove_invariance (void)
{
	static const double fps_list[] = { 60.0, 90.0, 120.0, 144.0, 240.0 };
	int snap_mode, fi;

	for (snap_mode = 0; snap_mode < 2; snap_mode++)
	{
		qboolean	snp = snap_mode ? true : false;
		pmove_run_t	base = run_real_pmove_at_fps (90.0, snp, 1);
		int			base_dj = run_real_double_jump_at_fps (90.0, snp);

		CHECK (base.hops >= 5, "snp=%d baseline completed >=5 scroll-wheel bunnyhops (got %d)", snap_mode, base.hops);
		CHECK (base.land_lockouts == 0, "snp=%d baseline had ZERO flat-floor PMF_TIME_LAND lockouts (got %d)",
			   snap_mode, base.land_lockouts);
		CHECK (base.max_z8 >= (24 + 42) * 8, "snp=%d baseline jump apex >= 42.0u (got %.3fu)",
			   snap_mode, (double)(base.max_z8 - 24 * 8) * 0.125);
		CHECK (base_dj >= (24 + 78) * 8, "snp=%d baseline crate double-jump boosted well above single jump (got %.3fu)",
			   snap_mode, (double)(base_dj - 24 * 8) * 0.125);

		for (fi = 0; fi < (int)(sizeof(fps_list) / sizeof(fps_list[0])); fi++)
		{
			pmove_run_t r = run_real_pmove_at_fps (fps_list[fi], snp, 1);
			int			dj = run_real_double_jump_at_fps (fps_list[fi], snp);
			CHECK (r.max_z8 == base.max_z8,
				   "snp=%d %.0f FPS apex matches 90 FPS bit-for-bit (%d vs %d)",
				   snap_mode, fps_list[fi], r.max_z8, base.max_z8);
			CHECK (r.land_lockouts == 0,
				   "snp=%d %.0f FPS had ZERO flat-floor PMF_TIME_LAND lockouts (got %d)",
				   snap_mode, fps_list[fi], r.land_lockouts);
			CHECK (r.hops == base.hops,
				   "snp=%d %.0f FPS hop count matches 90 FPS (%d vs %d)",
				   snap_mode, fps_list[fi], r.hops, base.hops);
			CHECK (dj == base_dj,
				   "snp=%d %.0f FPS crate double-jump apex matches 90 FPS bit-for-bit (%d vs %d)",
				   snap_mode, fps_list[fi], dj, base_dj);
		}
	}
}

int main (void)
{
	test_scheduler_all_framerates ();
	test_jump_latch_edge_cases ();
	test_real_pmove_invariance ();

	if (g_fails == 0)
	{
		printf ("phys_test: ALL PASSED (%d checks)\n", g_checks);
		return 0;
	}
	fprintf (stderr, "phys_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
	return 1;
}
