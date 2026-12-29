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

	/* Wave 2 E-NEW-1 (KPX-BG50-UNDERRUN-0429): 60 ms frame emits 5 x 12ms fixed steps with zero underrun */
	{
		cl_phys_sched_t	s;
		cl_phys_plan_t	plan;

		CL_PhysSched_Reset (&s);
		CL_PhysSched_Advance (&s, 60.0, 90.0f, 60.0, 0, 0, &plan);
		CHECK (plan.num_steps == 5 && plan.step_msec == 12,
			   "60ms background frame emits 5 x 12ms fixed steps (steps=%d msec=%d)", plan.num_steps, plan.step_msec);
		CHECK (fabs (CL_PhysSched_BankedMs (&s)) < 1.0e-4, "60ms background frame leaves 0.0ms banked drift");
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

static void test_instant_shot_fast_path (void)
{
	static const double fps_list[] = { 125.0, 144.0, 240.0, 360.0, 500.0, 1000.0, 2000.0 };
	int fi;

	for (fi = 0; fi < (int)(sizeof(fps_list) / sizeof(fps_list[0])); fi++)
	{
		double			fps = fps_list[fi];
		double			dt = 1000.0 / fps;
		int				nframes = (int)(10.0 * fps + 0.5);
		cl_phys_sched_t	s;
		int				f, total_msec = 0, shots_fired = 0, early_flushes = 0, bad_pend = 0;
		double			total_real = 0.0, max_shot_delay_ms = 0.0;
		int				shot_period = (int)(fps / 4.0); /* ~4 shots/sec, hitting non-boundary frames */

		if (shot_period < 3)
			shot_period = 3;

		CL_PhysSched_Reset (&s);
		for (f = 0; f < nframes; f++)
		{
			cl_phys_plan_t	plan;
			int				fire_edge = ((f % shot_period) == 1) ? 1 : 0;
			int				sent_this_frame = 0;

			CL_PhysSched_Advance (&s, dt, 90.0f, 60.0, 0, 0, &plan);
			total_real += dt;
			if (plan.num_steps > 0)
			{
				total_msec += plan.num_steps * plan.step_msec;
				sent_this_frame = 1;
			}
			else if (fire_edge && plan.idle_pad_msec == 0)
			{
				int flush_ms = CL_PhysSched_FlushShot (&s, &plan);
				CHECK (flush_ms >= 1, "%.0f FPS: FlushShot returned >= 1 ms (got %d)", fps, flush_ms);
				total_msec += flush_ms;
				sent_this_frame = 1;
				early_flushes++;
			}

			if (fire_edge)
			{
				shots_fired++;
				CHECK (sent_this_frame == 1, "%.0f FPS: fire edge sent immediately on click frame", fps);
				if (dt > max_shot_delay_ms)
					max_shot_delay_ms = dt;
			}
			if (plan.pending_msec < 0 || plan.pending_msec >= 12 || plan.move_frac < 0.0f || plan.move_frac >= 1.0f)
				bad_pend++;
		}

		CHECK (shots_fired >= 30, "%.0f FPS: exercised >=30 fire edges (got %d)", fps, shots_fired);
		CHECK (early_flushes > 0, "%.0f FPS: exercised instant-shot early flush path (got %d)", fps, early_flushes);
		CHECK (bad_pend == 0, "%.0f FPS: pending_msec/move_frac remained valid after FlushShot", fps);
		CHECK (fabs ((double)total_msec + CL_PhysSched_BankedMs (&s) - total_real) < 1.0e-4,
			   "%.0f FPS: zero double-charging / zero speedhack drift over 10s (sent=%d banked=%.4f real=%.4f)",
			   fps, total_msec, CL_PhysSched_BankedMs (&s), total_real);
		if (fps >= 500.0)
			CHECK (max_shot_delay_ms <= 2.0 + 1.0e-6, "%.0f FPS: worst-case frame-to-send <= 2.0ms (got %.3f)", fps, max_shot_delay_ms);
	}

	/* Debt cap: synthetic sub-ms spam cannot borrow unbounded time */
	{
		cl_phys_sched_t	s;
		cl_phys_plan_t	plan;
		int				i, refused = 0;

		CL_PhysSched_Reset (&s);
		memset (&plan, 0, sizeof(plan));
		plan.step_msec = CL_PHYS_STEP_MSEC;
		for (i = 0; i < 32; i++)
		{
			if (CL_PhysSched_FlushShot (&s, &plan) == 0)
				refused++;
		}
		CHECK (refused > 0, "FlushShot caps unbounded borrow debt on synthetic 0ms spam");
		CHECK (CL_PhysSched_BankedMs (&s) >= -(double)CL_PHYS_STEP_MSEC, "borrow debt stays bounded >= -step_msec");
	}
}

/* Mock water/ledge helpers for testing all 5 PMR_* flags */
static float	g_water_z = -9999.0f;
static float	g_ledge_lo_z = -9999.0f;
static float	g_ledge_hi_z = -9999.0f;
static float	g_ledge_x = 9999.0f;

static int mock_pmr_pointcontents (vec3_t point)
{
	if (point[0] >= g_ledge_x && point[2] >= g_ledge_lo_z && point[2] <= g_ledge_hi_z)
		return CONTENTS_SOLID;
	if (point[2] <= g_water_z)
		return CONTENTS_WATER;
	return 0;
}

static trace_t mock_open_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t tr;
	(void)start; (void)mins; (void)maxs;
	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &g_null_surf;
	VectorCopy (end, tr.endpos);
	return tr;
}

static void test_pmove_rules_parity (void)
{
	pmove_t	pm;
	int		org32[3], vel32[3];

	/* Default must be stock 1.21 (0) */
	CHECK (PM_GetRulesMask () == PM_RULES_STOCK_121, "pm_rules_mask defaults to PM_RULES_STOCK_121 (0)");

	/* 1. PMR_WATERLEVEL_FIX (0x01): sample1 = 0.6 vs 0.5 & waterjump probes +10/+22 vs +4/+16 */
	{
		/* Standing: origin.z = 24, mins.z = -24, viewheight = 36 -> sample2 = 60.
		 * Water at z = 33 (33u above feet): 0.5*60 = 30 <= 33 (stock -> wl=2), 0.6*60 = 36 > 33 (fix -> wl=1). */
		g_water_z = 33.0f;
		g_ledge_x = 9999.0f;

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_floor_trace;
		pm.pointcontents = mock_pmr_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;

		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK (pm.waterlevel == 2, "PMR_WATERLEVEL_FIX=0: 55%% water depth gives waterlevel 2 (got %d)", pm.waterlevel);

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_floor_trace;
		pm.pointcontents = mock_pmr_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;

		PM_SetRulesMask (PMR_WATERLEVEL_FIX);
		PmoveEx (&pm, org32, vel32);
		CHECK (pm.waterlevel == 1, "PMR_WATERLEVEL_FIX=1: 55%% water depth gives waterlevel 1 (got %d)", pm.waterlevel);

		/* Waterjump probes: player origin.z = 24, water_z = 40 (wl == 2 under both 0.5 and 0.6).
		 * Solid ledge at x >= 20 covering z in [32, 36] (origin+8 .. origin+12):
		 *   - Fix probes z = 24 + 10 = 34 (SOLID) and z = 34 + 22 = 56 (EMPTY) -> WATERJUMP!
		 *   - Stock probes z = 24 + 4 = 28 (WATER, not SOLID) -> NO WATERJUMP! */
		g_water_z = 40.0f;
		g_ledge_x = 20.0f;
		g_ledge_lo_z = 32.0f;
		g_ledge_hi_z = 36.0f;

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pmr_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK ((pm.s.pm_flags & PMF_TIME_WATERJUMP) == 0, "PMR_WATERLEVEL_FIX=0: +4 probe misses ledge at +10");

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pmr_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PMR_WATERLEVEL_FIX);
		PmoveEx (&pm, org32, vel32);
		CHECK ((pm.s.pm_flags & PMF_TIME_WATERJUMP) != 0, "PMR_WATERLEVEL_FIX=1: +10/+22 probe triggers waterjump");

		g_water_z = -9999.0f;
		g_ledge_x = 9999.0f;
	}

	/* 2. PMR_DEADHEIGHT_FIX (0x02): maxs[2]=-4, viewheight=-8 vs stock PMF_DUCKED (24, 18) */
	{
		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_floor_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_DEAD;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK ((pm.s.pm_flags & PMF_DUCKED) != 0 && pm.maxs[2] == 24.0f && pm.viewheight == 18.0f,
			   "PMR_DEADHEIGHT_FIX=0: stock dead sets PMF_DUCKED, maxs[2]=24, viewheight=18");

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_floor_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_DEAD;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 24 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PMR_DEADHEIGHT_FIX);
		PmoveEx (&pm, org32, vel32);
		CHECK ((pm.s.pm_flags & PMF_DUCKED) == 0 && pm.maxs[2] == -4.0f && pm.viewheight == -8.0f,
			   "PMR_DEADHEIGHT_FIX=1: dead sets maxs[2]=-4, viewheight=-8 without PMF_DUCKED");
	}

	/* 3. PMR_SNAP_ORDER_FIX (0x04): {0,-1,1} vs stock {1,0,-1} */
	{
		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 0;
		pm.snapinitial = true;
		pm.cmd.msec = 1;
		org32[0] = 100; org32[1] = 200; org32[2] = 300;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK (org32[0] == 101 && org32[1] == 201 && org32[2] == 301,
			   "PMR_SNAP_ORDER_FIX=0: stock {1,0,-1} picks +1,+1,+1 (got %d,%d,%d)", org32[0], org32[1], org32[2]);

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 0;
		pm.snapinitial = true;
		pm.cmd.msec = 1;
		org32[0] = 100; org32[1] = 200; org32[2] = 300;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PMR_SNAP_ORDER_FIX);
		PmoveEx (&pm, org32, vel32);
		CHECK (org32[0] == 100 && org32[1] == 200 && org32[2] == 300,
			   "PMR_SNAP_ORDER_FIX=1: fix {0,-1,1} keeps exact 0,0,0 (got %d,%d,%d)", org32[0], org32[1], org32[2]);
	}

	/* 4. PMR_FLYVIEW_36 (0x08): spectator/fly viewheight 36 vs stock 40 */
	{
		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_SPECTATOR;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 0;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK (pm.viewheight == 40.0f, "PMR_FLYVIEW_36=0: spectator viewheight == 40 (got %.1f)", pm.viewheight);

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_SPECTATOR;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 0;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PMR_FLYVIEW_36);
		PmoveEx (&pm, org32, vel32);
		CHECK (pm.viewheight == 36.0f, "PMR_FLYVIEW_36=1: spectator viewheight == 36 (got %.1f)", pm.viewheight);
	}

	/* 5. PMR_ROUND_VELOCITY (0x10): nearest 1/8 rounding vs truncation toward zero */
	{
		/* Airborne fall for 12 ms with gravity 800: dvz = -9.6 u/s = -76.8 eighths.
		 * Starting vz = 0 -> stock truncates -76.8 to -76; round rounds to -77.
		 * Starting vz = +100 eighths (12.5 u/s) -> 12.5 - 9.6 = +2.9 u/s = +23.2?
		 * Use gravity = 800, msec = 11 -> dvz = -8.8 u/s = -70.4 eighths; start vz = +200 -> 200 - 70.4 = +129.6 eighths!
		 * Stock truncates +129.6 to +129; PMR_ROUND_VELOCITY rounds to +130! */
		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 11;
		org32[0] = 0; org32[1] = 0; org32[2] = 1000 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 200;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK (vel32[2] == 129, "PMR_ROUND_VELOCITY=0: +129.6 truncates to 129 (got %d)", vel32[2]);

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 11;
		org32[0] = 0; org32[1] = 0; org32[2] = 1000 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 200;
		PM_SetRulesMask (PMR_ROUND_VELOCITY);
		PmoveEx (&pm, org32, vel32);
		CHECK (vel32[2] == 130, "PMR_ROUND_VELOCITY=1: +129.6 rounds to 130 (got %d)", vel32[2]);

		/* Negative velocity: start vz = 0, msec = 12, gravity = 800 -> -76.8 eighths */
		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 1000 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PM_RULES_STOCK_121);
		PmoveEx (&pm, org32, vel32);
		CHECK (vel32[2] == -76, "PMR_ROUND_VELOCITY=0: -76.8 truncates to -76 (got %d)", vel32[2]);

		memset (&pm, 0, sizeof(pm));
		pm.trace = mock_open_trace;
		pm.pointcontents = mock_pointcontents;
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = 800;
		pm.cmd.msec = 12;
		org32[0] = 0; org32[1] = 0; org32[2] = 1000 * 8;
		vel32[0] = 0; vel32[1] = 0; vel32[2] = 0;
		PM_SetRulesMask (PMR_ROUND_VELOCITY);
		PmoveEx (&pm, org32, vel32);
		CHECK (vel32[2] == -77, "PMR_ROUND_VELOCITY=1: -76.8 rounds to -77 (got %d)", vel32[2]);
	}

	PM_SetRulesMask (PM_RULES_STOCK_121);
}

static void test_interp_auto_and_pred_decay (void)
{
	cl_interp_auto_t	st;
	int					i;
	double				t = 1000.0;

	/* Wave 2 B1: Clean LAN at 40 Hz (25 ms): jitter < 2 ms, loss == 0 -> exact 0.0 ms extra bias (zero LAN penalty) */
	CL_InterpAuto_ResetState (&st, 25.0f);
	for (i = 1; i <= 20; i++)
	{
		CL_InterpAuto_OnSnapshot (&st, i, t, 25.0f, 0);
		t += 25.0 + ((i & 1) ? 0.4 : -0.4);
	}
	CHECK (fabsf (st.target_delay_ms - 25.0f) < 0.01f, "clean LAN target delay == frame_msec + 0.0 (got %.2f)", st.target_delay_ms);
	CL_InterpAuto_StepDelayDt (&st, 25.0f, 0.016f, 1);
	CHECK (fabsf (CL_InterpAuto_ExtraDelayMs (&st, 25.0f, 1)) < 0.01f, "clean LAN yields 0.0 ms extra bias");
	CHECK (CL_InterpAuto_ExtraDelayMs (&st, 25.0f, 0) == 0.0f, "disabled cl_interp_auto yields 0.0 ms bias");

	/* Wave 2 B1: Jittery/lossy connection at 40 Hz (25 ms): wall-clock bias reaches up to +75 ms (target <= 100 ms) */
	for (i = 21; i <= 70; i++)
	{
		t += 25.0 + ((i & 1) ? 22.0 : -22.0);
		CL_InterpAuto_OnSnapshot (&st, i, t, 25.0f, (i % 4 == 0) ? 1 : 0);
	}
	CHECK (st.target_delay_ms > 55.0f && st.target_delay_ms <= 100.0f,
		   "40Hz jittery/lossy target exceeds old 2*fm=50ms crush and caps at fm+75=100ms (got %.2f)", st.target_delay_ms);
	{
		cl_interp_auto_t s60 = st, s240 = st;
		for (i = 0; i < 6; i++)
			CL_InterpAuto_StepDelayDt (&s60, 25.0f, 1.0f / 60.0f, 1); /* 100 ms -> +4.0 ms at 40 ms/s */
		for (i = 0; i < 24; i++)
			CL_InterpAuto_StepDelayDt (&s240, 25.0f, 1.0f / 240.0f, 1); /* 100 ms -> +4.0 ms at 40 ms/s */
		CHECK (fabsf ((s60.current_delay_ms - st.current_delay_ms) - 4.0f) < 0.02f,
			   "40 ms/s slew moves +4.0 ms over 100 ms at 60Hz (got %.3f)", s60.current_delay_ms - st.current_delay_ms);
		CHECK (fabsf (s60.current_delay_ms - s240.current_delay_ms) < 0.02f,
			   "dt-based slew is framerate-independent across 60Hz vs 240Hz (%.3f vs %.3f)",
			   s60.current_delay_ms, s240.current_delay_ms);
	}

	/* Exponential prediction error decay: framerate-independent across 50 vs 200 FPS,
	 * tau = 80 ms for <= 12u errors, accelerated tau = 40 ms for > 12u errors, 0.05u floor */
	{
		vec3_t	e50 = { 8.0f, -4.0f, 2.0f };	/* |e| = 9.165 <= 12.0 -> tau = 80 ms */
		vec3_t	e200 = { 8.0f, -4.0f, 2.0f };
		vec3_t	e_big = { 20.0f, 0.0f, 0.0f };	/* |e| = 20.0 > 12.0 -> accelerated tau = 40 ms */
		vec3_t	e_small = { 0.06f, -0.06f, 0.0f };
		float	expected_x = 8.0f * expf (-1.0f); /* after 1 tau = 80 ms */
		float	expected_big = 20.0f * expf (-0.010f / 0.040f);

		for (i = 0; i < 4; i++)
			CL_DecayPredictionError (e50, 0.020f); /* 4 * 20 ms = 80 ms */
		for (i = 0; i < 16; i++)
			CL_DecayPredictionError (e200, 0.005f); /* 16 * 5 ms = 80 ms */

		CHECK (fabsf (e50[0] - expected_x) < 0.01f && fabsf (e200[0] - expected_x) < 0.01f,
			   "exponential decay matches 8*e^-1 at 80ms (50Hz=%.4f 200Hz=%.4f exp=%.4f)", e50[0], e200[0], expected_x);
		CHECK (fabsf (e50[0] - e200[0]) < 1.0e-4f && fabsf (e50[1] - e200[1]) < 1.0e-4f,
			   "exponential decay is framerate-independent across 50Hz vs 200Hz");

		CL_DecayPredictionError (e_big, 0.010f);
		CHECK (fabsf (e_big[0] - expected_big) < 0.01f,
			   "large error (>12u) decays at accelerated tau=40ms (got %.4f exp %.4f)", e_big[0], expected_big);

		CL_DecayPredictionError (e_small, 0.020f);
		CHECK (e_small[0] == 0.0f && e_small[1] == 0.0f, "values below 0.05u snap cleanly to 0.0");
	}
}

static void test_crouch_and_mover_prediction (void)
{
	cl_pred_crouch_t	st60, st240;
	int					i;

	/* 1. Reset / uninitialized returns 0.0f */
	CL_PredCrouch_Reset (&st60);
	CHECK (CL_PredCrouch_ComputeOffsetZ (&st60, PM_NORMAL, 0, PM_NORMAL, 0, 0.5f, 0) == 0.0f,
		   "uninitialized crouch predictor returns 0.0");

	/* 2. Standing steady -> 0.0f offset */
	CL_PredCrouch_Step (&st60, 0, 1.0f / 60.0f, 0);
	CHECK (st60.initialized == 1 && fabsf (st60.smooth_vh - 36.0f) < 1e-4f,
		   "first step initializes smoothly to standing 36.0");
	CHECK (fabsf (CL_PredCrouch_ComputeOffsetZ (&st60, PM_NORMAL, 0, PM_NORMAL, 0, 0.5f, 0)) < 1e-4f,
		   "standing steady produces zero delta");

	/* 3. Framerate-independent smooth crouch glide (60 Hz vs 240 Hz over 90 ms) */
	st240 = st60;
	for (i = 0; i < 6; i++)
		CL_PredCrouch_Step (&st60, 1, 0.015f, 0); /* 90 ms */
	for (i = 0; i < 24; i++)
		CL_PredCrouch_Step (&st240, 1, 0.00375f, 0); /* 90 ms */
	CHECK (st60.smooth_vh < 22.0f && st60.smooth_vh > 18.0f,
		   "crouch glides smoothly toward 18.0 over 90 ms (got %.3f)", st60.smooth_vh);
	CHECK (fabsf (st60.smooth_vh - st240.smooth_vh) < 0.25f,
		   "crouch smooth glide is framerate-independent across 60Hz vs 240Hz (%.3f vs %.3f)",
		   st60.smooth_vh, st240.smooth_vh);

	/* 4. Exact algebraic snapshot cancellation across lerp = 0..2.0 (including 40Hz extrapolation!) */
	{
		static const float lerps[] = { 0.0f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f };
		float bob = 2.75f;
		for (i = 0; i < 6; i++)
		{
			float L = lerps[i];
			float ops_vo = 36.0f + bob; /* server was standing */
			float ps_vo  = 18.0f + bob; /* server now crouched */
			float base_eye = ops_vo + L * (ps_vo - ops_vo);
			float delta = CL_PredCrouch_ComputeOffsetZ (&st60, PM_NORMAL, PMF_DUCKED, PM_NORMAL, 0, L, 0);
			float final_eye = base_eye + delta;
			CHECK (fabsf (final_eye - (st60.smooth_vh + bob)) < 1e-3f,
				   "crouch delta cancels snapshot lerp=%.2f cleanly (final=%.4f exp=%.4f)",
				   L, final_eye, st60.smooth_vh + bob);
		}
	}

	/* 5. Snap on teleport & zero output on non-normal move types (dead, spectator, bike) */
	CL_PredCrouch_Step (&st60, 0, 0.016f, 1);
	CHECK (fabsf (st60.smooth_vh - 36.0f) < 1e-4f, "snap_immediate snaps immediately to target viewheight");
	CHECK (CL_PredCrouch_ComputeOffsetZ (&st60, PM_DEAD, PMF_DUCKED, PM_NORMAL, 0, 0.5f, 0) == 0.0f,
		   "PM_DEAD suppresses crouch offset");
	CHECK (CL_PredCrouch_ComputeOffsetZ (&st60, PM_SPECTATOR, 0, PM_NORMAL, 0, 0.5f, 0) == 0.0f,
		   "PM_SPECTATOR suppresses crouch offset");
	CHECK (CL_PredCrouch_ComputeOffsetZ (&st60, PM_BIKE, 0, PM_NORMAL, 0, 0.5f, 0) == 0.0f,
		   "PM_BIKE suppresses crouch offset");
	/* Respawn from PM_DEAD (ops) to PM_NORMAL (ps) must not lerp ops dead height */
	CHECK (fabsf (CL_PredCrouch_ComputeOffsetZ (&st60, PM_NORMAL, 0, PM_DEAD, PMF_DUCKED, 0.25f, 0)) < 1e-4f,
		   "respawn ops=PM_DEAD -> ps=PM_NORMAL does not inject bogus dead-duck lerp");

	/* 6. Mover stop clamping */
	CHECK (fabsf (CL_MoverClampElapsed (0.20f, 0.35f, 0, 0.0f) - 0.20f) < 1e-5f, "unclamped elapsed passes through");
	CHECK (fabsf (CL_MoverClampElapsed (0.50f, 0.35f, 0, 0.0f) - 0.35f) < 1e-5f, "max_extrap_s caps elapsed");
	CHECK (fabsf (CL_MoverClampElapsed (0.20f, 0.35f, 1, 0.04f) - 0.04f) < 1e-5f, "remain_s clamps mover travel cleanly");
	CHECK (CL_MoverClampElapsed (0.20f, 0.35f, 1, 0.0f) == 0.0f, "zero remain_s stops mover immediately");

	/* 7. Linear + rotating ground mover carry matching SV_Push exact sign convention */
	{
		vec3_t p_org = { 200.0f, 0.0f, 24.0f };
		vec3_t m_org = { 100.0f, 0.0f, 0.0f };
		vec3_t vel   = { 0.0f, 0.0f, 160.0f };
		vec3_t avel  = { 0.0f, 90.0f, 0.0f }; /* +90 deg/s yaw CCW around +Z */
		vec3_t delta;
		float rad = (float)(22.5 * (3.14159265358979323846 / 180.0));
		float exp_dx = 100.0f * (cosf (rad) - 1.0f);
		float exp_dy = 100.0f * sinf (rad);
		float exp_dz = 160.0f * 0.25f;

		CL_MoverCarryStep (p_org, m_org, vel, avel, 0.25f, delta);
		CHECK (fabsf (delta[0] - exp_dx) < 0.05f && fabsf (delta[1] - exp_dy) < 0.05f && fabsf (delta[2] - exp_dz) < 0.05f,
			   "orbital+linear mover carry matches SV_Push CCW yaw rotation (got %.3f %.3f %.3f exp %.3f %.3f %.3f)",
			   delta[0], delta[1], delta[2], exp_dx, exp_dy, exp_dz);
	}
}

int main (void)
{
	test_scheduler_all_framerates ();
	test_jump_latch_edge_cases ();
	test_real_pmove_invariance ();
	test_instant_shot_fast_path ();
	test_pmove_rules_parity ();
	test_interp_auto_and_pred_decay ();
	test_crouch_and_mover_prediction ();

	if (g_fails == 0)
	{
		printf ("phys_test: ALL PASSED (%d checks)\n", g_checks);
		return 0;
	}
	fprintf (stderr, "phys_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
	return 1;
}
