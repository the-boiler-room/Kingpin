/*
 * pmove_ladder_test.c: Offline unit tests for Easy Ladders (sv_easy_ladders)
 * and classic ladder parity, linking directly against src/engine/qcommon/pmove.c
 * and src/engine/game/q_shared.c.
 */
#include "qcommon.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;
static int g_easy_ladders = 1;

#define CHECK(cond, fmt, ...) do { \
	if (!(cond)) { \
		fprintf (stderr, "FAIL [%s:%d]: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
		g_fails++; \
	} \
} while (0)

/* Minimal engine stubs required by pmove.c + q_shared.c */
float Cvar_VariableValue (char *var_name)
{
	if (var_name && Q_stricmp (var_name, "sv_easy_ladders") == 0)
		return g_easy_ladders ? 1.0f : 0.0f;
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

/* Mock world geometry:
 * - Vertical ladder plane at x = g_ladder_x (solid + CONTENTS_LADDER for x >= g_ladder_x),
 *   outward normal (-1, 0, 0).
 * - Optional floor plane at z = 0 (solid for z <= 0), outward normal (0, 0, 1).
 */
static int			g_has_floor = 1;
static int			g_has_ladder = 1;
static float		g_ladder_x = 32.0f;
static csurface_t	g_null_surf = { "", 0, 0 };
static csurface_t	g_floor_surf = { "concrete", 0, 0 };
static csurface_t	g_ladder_surf = { "ladder", 0, 0 };

static trace_t mock_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t	tr;
	float	best_frac = 1.0f;
	int		hit_kind = 0; /* 1 = ladder, 2 = floor */

	memset (&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &g_null_surf;
	VectorCopy (end, tr.endpos);

	if (g_has_ladder)
	{
		float	lim_x = g_ladder_x - maxs[0];
		float	dx = end[0] - start[0];

		if (start[0] > lim_x + 0.05f && end[0] > lim_x + 0.05f)
		{
			tr.allsolid = true;
			tr.startsolid = true;
			tr.fraction = 0.0f;
			VectorCopy (start, tr.endpos);
			tr.contents = CONTENTS_SOLID | CONTENTS_LADDER;
			tr.surface = &g_ladder_surf;
			tr.plane.normal[0] = -1.0f;
			tr.ent = (struct edict_s *)1;
			return tr;
		}
		if (dx > 0.0f && end[0] > lim_x - 0.001f)
		{
			float	f = (lim_x - start[0]) / dx;
			if (f < 0.0f)
				f = 0.0f;
			if (f < best_frac)
			{
				best_frac = f;
				hit_kind = 1;
			}
		}
	}

	if (g_has_floor)
	{
		float	lim_z = 0.0f - mins[2];
		float	dz = end[2] - start[2];

		if (start[2] < lim_z - 0.05f && end[2] < lim_z - 0.05f)
		{
			tr.allsolid = true;
			tr.startsolid = true;
			tr.fraction = 0.0f;
			VectorCopy (start, tr.endpos);
			tr.contents = CONTENTS_SOLID;
			tr.surface = &g_floor_surf;
			tr.plane.normal[2] = 1.0f;
			tr.ent = (struct edict_s *)1;
			return tr;
		}
		if (dz < 0.0f && end[2] < lim_z + 0.001f)
		{
			float	f = (lim_z - start[2]) / dz;
			if (f < 0.0f)
				f = 0.0f;
			if (f < best_frac)
			{
				best_frac = f;
				hit_kind = 2;
			}
		}
	}

	if (hit_kind != 0)
	{
		int i;
		tr.fraction = best_frac;
		for (i = 0; i < 3; i++)
			tr.endpos[i] = start[i] + best_frac * (end[i] - start[i]);
		if (hit_kind == 1)
		{
			tr.contents = CONTENTS_SOLID | CONTENTS_LADDER;
			tr.surface = &g_ladder_surf;
			tr.plane.normal[0] = -1.0f;
			tr.plane.dist = -g_ladder_x;
		}
		else
		{
			tr.contents = CONTENTS_SOLID;
			tr.surface = &g_floor_surf;
			tr.plane.normal[2] = 1.0f;
			tr.plane.dist = 0.0f;
		}
		tr.ent = (struct edict_s *)1;
	}

	return tr;
}

static int mock_pointcontents (vec3_t point)
{
	if (g_has_ladder && point[0] >= g_ladder_x)
		return CONTENTS_SOLID | CONTENTS_LADDER;
	if (g_has_floor && point[2] <= 0.0f)
		return CONTENTS_SOLID;
	return 0;
}

static void init_pmove (pmove_t *pm, float x, float y, float z, float vx, float vy, float vz)
{
	memset (pm, 0, sizeof(*pm));
	pm->s.pm_type = PM_NORMAL;
	pm->s.gravity = 800;
	pm->s.origin[0] = (short)(x * 8.0f);
	pm->s.origin[1] = (short)(y * 8.0f);
	pm->s.origin[2] = (short)(z * 8.0f);
	pm->s.velocity[0] = (short)(vx * 8.0f);
	pm->s.velocity[1] = (short)(vy * 8.0f);
	pm->s.velocity[2] = (short)(vz * 8.0f);
	pm->trace = mock_trace;
	pm->pointcontents = mock_pointcontents;
}

static void step_pmove (pmove_t *pm, float yaw, float pitch, short fmove, short smove, short upmove, int msec)
{
	memset (&pm->cmd, 0, sizeof(pm->cmd));
	pm->cmd.msec = (byte)msec;
	pm->cmd.angles[PITCH] = (short)ANGLE2SHORT (pitch);
	pm->cmd.angles[YAW] = (short)ANGLE2SHORT (yaw);
	pm->cmd.angles[ROLL] = 0;
	pm->cmd.forwardmove = fmove;
	pm->cmd.sidemove = smove;
	pm->cmd.upmove = upmove;
	Pmove (pm);
}

static float pm_org (const pmove_t *pm, int axis) { return pm->s.origin[axis] * 0.125f; }
static float pm_vel (const pmove_t *pm, int axis) { return pm->s.velocity[axis] * 0.125f; }

static void test_angled_w_approach_and_climb (void)
{
	pmove_t	pm;
	int		i;
	float	max_tan = 0.0f;

	g_easy_ladders = 1;
	g_has_ladder = 1;

	/* 1a. Grounded 35-degree angled W approach (looking slightly up at -10 deg) */
	g_has_floor = 1;
	init_pmove (&pm, 16.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 25; i++)
	{
		float vy;
		step_pmove (&pm, 35.0f, -10.0f, 400, 0, 0, 16);
		vy = fabsf (pm_vel (&pm, 1));
		if (vy > max_tan)
			max_tan = vy;
	}
	CHECK (pm_org (&pm, 2) > 70.0f, "ground 35-deg W climbs cleanly (z=%.1f)", pm_org (&pm, 2));
	CHECK (pm_vel (&pm, 2) >= 180.0f, "ground 35-deg W reaches full climb speed (vz=%.1f)", pm_vel (&pm, 2));
	CHECK (max_tan <= 30.0f, "ground 35-deg W keeps tight rung grip (max |vy|=%.1f <= 30)", max_tan);

	/* 1b. Grounded steep upward look (-80 deg pitch, 25 deg yaw, W + slight A): flatforward fix ensures latch */
	g_has_floor = 1;
	init_pmove (&pm, 16.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 20; i++)
		step_pmove (&pm, 25.0f, -80.0f, 400, 0, 0, 16);
	CHECK (pm_org (&pm, 2) > 60.0f && pm_vel (&pm, 2) >= 180.0f,
		"steep -80 deg upward look on ground latches cleanly (z=%.1f, vz=%.1f)",
		pm_org (&pm, 2), pm_vel (&pm, 2));

	/* 1c. Mid-climb airborne 35-degree angled W (pitch -20 deg): tight rung grip, no slip-off */
	g_has_floor = 0;
	max_tan = 0.0f;
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 180.0f);
	for (i = 0; i < 25; i++)
	{
		float vy;
		step_pmove (&pm, 35.0f, -20.0f, 400, 0, 0, 16);
		vy = fabsf (pm_vel (&pm, 1));
		if (vy > max_tan)
			max_tan = vy;
	}
	CHECK (pm_org (&pm, 2) > 195.0f && pm_vel (&pm, 2) >= 185.0f,
		"mid-climb 35-deg W maintains steady climb (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));
	CHECK (max_tan <= 30.0f, "mid-climb 35-deg W tangential drift <= 30 u/s (max |vy|=%.1f)", max_tan);
	CHECK (fabsf (pm_org (&pm, 1)) <= 14.0f, "mid-climb 35-deg W lateral drift stays tiny (|dy|=%.1f)", fabsf (pm_org (&pm, 1)));
}

static void test_deliberate_strafe_on_ladder (void)
{
	pmove_t	pm;
	int		i;
	float	vy_stat, vy_climb;

	g_easy_ladders = 1;
	g_has_ladder = 1;
	g_has_floor = 0;

	/* 2a. Stationary deliberate D strafe on ladder -> controlled ~64 u/s */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 30; i++)
		step_pmove (&pm, 0.0f, 0.0f, 0, 400, 0, 16);
	vy_stat = fabsf (pm_vel (&pm, 1));
	CHECK (vy_stat >= 55.0f && vy_stat <= 70.0f,
		"stationary D strafe runs at controlled ~64 u/s (|vy|=%.1f)", vy_stat);
	CHECK (fabsf (pm_org (&pm, 2) - 128.0f) < 1.0f,
		"stationary D strafe stays on ladder without dropping (z=%.1f)", pm_org (&pm, 2));

	/* 2b. Climbing + deliberate A strafe -> climbs AND strafes smoothly at ~64 u/s */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 150.0f);
	for (i = 0; i < 30; i++)
		step_pmove (&pm, 0.0f, -20.0f, 400, -400, 0, 16);
	vy_climb = fabsf (pm_vel (&pm, 1));
	CHECK (pm_vel (&pm, 2) >= 180.0f, "climbing + A strafe keeps climbing (vz=%.1f)", pm_vel (&pm, 2));
	CHECK (vy_climb >= 55.0f && vy_climb <= 70.0f,
		"climbing + A strafe controlled ~64 u/s (|vy|=%.1f)", vy_climb);
}

static void test_backpedal_detach_and_wobble_retention (void)
{
	pmove_t	pm;
	int		i;

	g_easy_ladders = 1;
	g_has_ladder = 1;
	g_has_floor = 0;

	/* 3. S backpedal away from ladder -> immediate clean detach */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	step_pmove (&pm, 0.0f, 0.0f, -400, 0, 0, 16);
	CHECK (pm_vel (&pm, 0) < -40.0f, "S backpedal gets immediate first-tick detach impulse (vx=%.1f)", pm_vel (&pm, 0));
	for (i = 1; i < 15; i++)
		step_pmove (&pm, 0.0f, 0.0f, -400, 0, 0, 16);
	CHECK (pm_org (&pm, 0) < 10.0f, "S backpedal detaches and moves away (x=%.1f)", pm_org (&pm, 0));
	CHECK (pm_vel (&pm, 0) < -70.0f, "S backpedal achieves clean push-off away speed (vx=%.1f)", pm_vel (&pm, 0));
	CHECK (pm_vel (&pm, 2) < -50.0f && pm_org (&pm, 2) < 120.0f,
		"S backpedal restores gravity on detach (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));

	/* 4. Small aim wobble (yaw=10 deg, pressing A -> away ~= +52 u/s, below 80 u/s threshold) stays latched */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 25; i++)
		step_pmove (&pm, 10.0f, 0.0f, 0, -300, 0, 16);
	CHECK (fabsf (pm_org (&pm, 0) - 16.0f) < 0.5f,
		"small aim wobble (away~52 u/s) produces zero outward drift (x=%.2f)", pm_org (&pm, 0));
	CHECK (fabsf (pm_org (&pm, 2) - 128.0f) < 0.5f,
		"small aim wobble stays firmly latched with no drop (z=%.2f)", pm_org (&pm, 2));
	CHECK (fabsf (pm_vel (&pm, 1)) >= 55.0f && fabsf (pm_vel (&pm, 1)) <= 70.0f,
		"aim-angled A strafe still moves smoothly sideways (|vy|=%.1f)", fabsf (pm_vel (&pm, 1)));
}

static void test_ground_pass_by_does_not_glue (void)
{
	pmove_t	pm;
	int		i;

	g_easy_ladders = 1;
	g_has_ladder = 1;
	g_has_floor = 1;

	/* 5a. Walking parallel past ladder on ground (yaw=85 deg, grazing ladder face) does NOT glue */
	init_pmove (&pm, 16.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 20; i++)
		step_pmove (&pm, 85.0f, -10.0f, 400, 0, 0, 16);
	CHECK (pm_vel (&pm, 1) > 200.0f, "walking parallel past ladder keeps full run speed (vy=%.1f)", pm_vel (&pm, 1));
	CHECK (fabsf (pm_org (&pm, 2) - 24.0f) < 0.5f, "walking parallel past ladder stays grounded (z=%.1f)", pm_org (&pm, 2));

	/* 5b. Strafing parallel past ladder on ground (facing ladder at yaw=0, holding D) does NOT glue */
	init_pmove (&pm, 16.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 20; i++)
		step_pmove (&pm, 0.0f, 0.0f, 0, 400, 0, 16);
	CHECK (fabsf (pm_vel (&pm, 1)) > 200.0f, "strafing past ladder on ground does not glue (|vy|=%.1f)", fabsf (pm_vel (&pm, 1)));
	CHECK (fabsf (pm_org (&pm, 2) - 24.0f) < 0.5f, "strafing past ladder stays grounded (z=%.1f)", pm_org (&pm, 2));

	/* 5c. Walking away from ladder on ground does NOT glue */
	init_pmove (&pm, 16.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 15; i++)
		step_pmove (&pm, 0.0f, 0.0f, -400, 0, 0, 16);
	CHECK (pm_org (&pm, 0) < 10.0f && pm_vel (&pm, 0) < -150.0f,
		"walking away from ladder on ground is immediate (x=%.1f, vx=%.1f)", pm_org (&pm, 0), pm_vel (&pm, 0));
}

static void test_airborne_side_glance_and_no_back_grab (void)
{
	pmove_t	pm;
	int		i;

	g_easy_ladders = 1;
	g_has_ladder = 1;
	g_has_floor = 0;

	/* 6a. Airborne 45-degree side glance stays latched */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 15; i++)
		step_pmove (&pm, 45.0f, 0.0f, 0, 0, 0, 16);
	CHECK (fabsf (pm_org (&pm, 2) - 128.0f) < 1.0f && fabsf (pm_vel (&pm, 2)) < 5.0f,
		"airborne 45-deg side glance stays latched (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));

	/* 6b. Airborne 75-degree side glance stays latched via +/-45 deg 1.5u fallback probe */
	init_pmove (&pm, 15.25f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 15; i++)
		step_pmove (&pm, 75.0f, 0.0f, 0, 0, 0, 16);
	CHECK (fabsf (pm_org (&pm, 2) - 128.0f) < 1.0f && fabsf (pm_vel (&pm, 2)) < 5.0f,
		"airborne 75-deg side glance retained by +/-45 probe (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));

	/* 6c. Ladder behind player's back (yaw=180 deg and yaw=135 deg) MUST NEVER grab */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 15; i++)
		step_pmove (&pm, 180.0f, 0.0f, 0, 0, 0, 16);
	CHECK (pm_vel (&pm, 2) < -100.0f && pm_org (&pm, 2) < 115.0f,
		"ladder at 180 deg behind back never grabs (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));

	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 15; i++)
		step_pmove (&pm, 135.0f, 0.0f, 0, 0, 0, 16);
	CHECK (pm_vel (&pm, 2) < -100.0f && pm_org (&pm, 2) < 115.0f,
		"ladder at 135 deg behind back never grabs (z=%.1f, vz=%.1f)", pm_org (&pm, 2), pm_vel (&pm, 2));
}

static void test_classic_mode_unchanged (void)
{
	pmove_t	pm;
	int		i;
	float	max_tan = 0.0f;

	g_easy_ladders = 0;
	g_has_ladder = 1;
	g_has_floor = 0;

	/* 7a. Classic mode 35-deg W climb stays strictly at vanilla +/-25 u/s clamp */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 150.0f);
	for (i = 0; i < 25; i++)
	{
		float vy;
		step_pmove (&pm, 35.0f, -20.0f, 400, 0, 0, 16);
		vy = fabsf (pm_vel (&pm, 1));
		if (vy > max_tan)
			max_tan = vy;
	}
	CHECK (pm_vel (&pm, 2) >= 180.0f && max_tan <= 26.0f,
		"classic mode 35-deg climb stays at vanilla +/-25 u/s (vz=%.1f, max |vy|=%.1f)",
		pm_vel (&pm, 2), max_tan);

	/* 7b. Classic mode deliberate D strafe stays clamped at vanilla <= 25 u/s (never 64) */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	for (i = 0; i < 25; i++)
		step_pmove (&pm, 0.0f, 0.0f, 0, 400, 0, 16);
	CHECK (fabsf (pm_vel (&pm, 1)) <= 26.0f,
		"classic mode D strafe stays <= 25 u/s (|vy|=%.1f)", fabsf (pm_vel (&pm, 1)));

	/* 7c. Classic mode S backpedal stays clamped at vanilla <= 25 u/s on ladder (and <= 30 u/s Q2 air cap after leaving) */
	init_pmove (&pm, 16.0f, 0.0f, 128.0f, 0.0f, 0.0f, 0.0f);
	step_pmove (&pm, 0.0f, 0.0f, -400, 0, 0, 16);
	CHECK (fabsf (pm_vel (&pm, 0)) <= 25.5f,
		"classic mode S backpedal first-tick stays <= 25 u/s on ladder (|vx|=%.1f)", fabsf (pm_vel (&pm, 0)));
	for (i = 1; i < 15; i++)
		step_pmove (&pm, 0.0f, 0.0f, -400, 0, 0, 16);
	CHECK (fabsf (pm_vel (&pm, 0)) <= 31.0f,
		"classic mode S backpedal stays at vanilla <= 30 u/s air cap (|vx|=%.1f)", fabsf (pm_vel (&pm, 0)));
}

static void test_symmetric_pitch_clamp (void)
{
	pmove_t	pm;

	/* Direct PM_ClampPitch checks (SilentDuck #491) */
	CHECK (PM_ClampPitch (0.0f) == 0.0f, "pitch 0 unchanged");
	CHECK (PM_ClampPitch (89.0f) == 89.0f && PM_ClampPitch (-89.0f) == -89.0f, "pitch +-89 unchanged");
	CHECK (PM_ClampPitch (120.0f) == 89.0f, "looking down > 89 clamped to 89 (got %.1f)", PM_ClampPitch (120.0f));
	CHECK (PM_ClampPitch (-120.0f) == -89.0f, "looking up < -89 clamped to -89 (got %.1f)", PM_ClampPitch (-120.0f));

	/* Through full Pmove: looking up past -89 degrees (e.g. -120) must clamp symmetrically to -89 */
	g_easy_ladders = 0;
	g_has_ladder = 0;
	g_has_floor = 1;
	init_pmove (&pm, 0.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	step_pmove (&pm, 0.0f, -120.0f, 0, 0, 0, 16);
	CHECK (fabsf (pm.viewangles[PITCH] - (-89.0f)) < 0.05f,
		"Pmove clamps upward pitch -120 to -89 (got %.2f)", pm.viewangles[PITCH]);

	init_pmove (&pm, 0.0f, 0.0f, 24.0f, 0.0f, 0.0f, 0.0f);
	step_pmove (&pm, 0.0f, 120.0f, 0, 0, 0, 16);
	CHECK (fabsf (pm.viewangles[PITCH] - 89.0f) < 0.05f,
		"Pmove clamps downward pitch +120 to +89 (got %.2f)", pm.viewangles[PITCH]);
}

int main (void)
{
	test_angled_w_approach_and_climb ();
	test_deliberate_strafe_on_ladder ();
	test_backpedal_detach_and_wobble_retention ();
	test_ground_pass_by_does_not_glue ();
	test_airborne_side_glance_and_no_back_grab ();
	test_classic_mode_unchanged ();
	test_symmetric_pitch_clamp ();

	if (g_fails == 0)
	{
		printf ("pmove_ladder_test: ALL PASSED\n");
		return 0;
	}
	fprintf (stderr, "pmove_ladder_test: %d FAILURE(S)\n", g_fails);
	return 1;
}
