/*
 * hudvote_test.c: Offline unit tests for:
 *   1. Smooth flashlight target matching & exponential smoothing (cl_hudcore.c)
 *   2. Hurt direction indicator world-yaw extraction & edge weights (cl_hudcore.c)
 *   3. Kill notification classification & 3-second top-pinning (cl_hudcore.c)
 *   4. On-demand voting math, map filtering, BSP entity parsing, and legacy parsing (cl_votecore.c)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#include "cl_hudcore.h"
#include "cl_votecore.h"
#include "kp_vidmode.h"
#include "kp_launcher_maps.h"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf (stderr, "FAIL (%s:%d): ", __FILE__, __LINE__); \
		fprintf (stderr, __VA_ARGS__); \
		fprintf (stderr, "\n"); \
	} \
} while (0)

static int NearF (float a, float b, float eps)
{
	return fabsf (a - b) <= eps;
}

static void Test_Flashlight (void)
{
	cl_fl_pose_t hist[2];
	float spot_hit[3] = { 200.0f, 0.0f, 32.0f };
	float spot_miss[3] = { 0.0f, 400.0f, 32.0f };
	float spot_behind[3] = { -200.0f, 0.0f, 32.0f };
	float live_hit[3] = { 205.0f, 3.0f, 32.0f };
	float smooth[3] = { 0.0f, 0.0f, 0.0f };
	float target[3] = { 100.0f, 0.0f, 0.0f };
	float far_target[3] = { 900.0f, 0.0f, 0.0f };
	float along = 0.0f;

	hist[0].time_ms = 1000;
	hist[0].origin[0] = 0.0f; hist[0].origin[1] = 0.0f; hist[0].origin[2] = 32.0f;
	hist[0].forward[0] = 1.0f; hist[0].forward[1] = 0.0f; hist[0].forward[2] = 0.0f;

	hist[1].time_ms = 1050;
	hist[1].origin[0] = 5.0f; hist[1].origin[1] = 0.0f; hist[1].origin[2] = 32.0f;
	hist[1].forward[0] = 1.0f; hist[1].forward[1] = 0.0f; hist[1].forward[2] = 0.0f;

	CHECK (NearF (CL_FL_RayPointDist (hist[0].origin, hist[0].forward, spot_hit, &along), 0.0f, 0.01f)
		&& NearF (along, 200.0f, 0.01f), "ray hit distance");
	CHECK (CL_FL_MatchLocalSpot (hist, 2, 1100, 400, live_hit, 1, spot_hit, 1e9f, 0) == 1,
		"local spot on ray matches");
	CHECK (CL_FL_MatchLocalSpot (hist, 2, 1100, 400, live_hit, 1, spot_miss, 1e9f, 0) == 0,
		"far off-ray spot does not match");
	CHECK (CL_FL_MatchLocalSpot (hist, 2, 1100, 400, live_hit, 0, spot_behind, 1e9f, 0) == 0,
		"behind-player spot does not match");

	/* Another player much closer to spot when local flashlight wasn't active -> don't hijack */
	{
		float ambig[3] = { 200.0f, 38.0f, 32.0f };
		CHECK (CL_FL_MatchLocalSpot (hist, 2, 1100, 400, NULL, 0, ambig, 5.0f, 0) == 0,
			"other player closer prevents hijack");
	}

	/* Exponential smoothing moves partway without overshooting, snaps beyond snap_dist */
	CL_FL_SmoothStep (smooth, target, 0.016f, 0.045f, 512.0f);
	CHECK (smooth[0] > 20.0f && smooth[0] < 45.0f, "smooth step moved reasonably: %f", smooth[0]);
	CL_FL_SmoothStep (smooth, far_target, 0.016f, 0.045f, 512.0f);
	CHECK (NearF (smooth[0], 900.0f, 0.01f), "smooth snaps on huge jump");

	/* Regression (F12 screenshot + downward surface-locked projector bug):
	 * Non-player entities in slots 2..256 (especially the EF_FLASHLIGHT beam entity itself in SP/MP)
	 * must NEVER be treated as another player owning a 3rd-person flashlight. */
	CHECK (CL_FL_IsOtherPlayerCandidate (150, 1, 1, 256, 1, 0, 0, 0x00200000u, 128u, 0) == 0,
		"SP EF_FLASHLIGHT entity in slot <= 256 rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (42, 1, 1, 256, 1, 255, 1, 0u, 0u, 1) == 0,
		"SP entity beyond sv_max_clients=1 rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (18, 1, 16, 256, 1, 255, 1, 0u, 0u, 1) == 0,
		"MP entity beyond sv_max_clients=16 rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (2, 1, 16, 256, 1, 0, 1, 0x00200000u, 128u, 1) == 0,
		"EF_FLASHLIGHT/RF_BEAM entity rejected even inside client range");
	CHECK (CL_FL_IsOtherPlayerCandidate (2, 1, 16, 256, 1, 12, 1, 0u, 0u, 0) == 0,
		"non-player modelindex/no-skin rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (2, 1, 16, 256, 1, 255, 0, 0u, 0u, 1) == 0,
		"non-solid spectator/corpse player rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (1, 1, 16, 256, 1, 255, 1, 0u, 0u, 1) == 0,
		"local player rejected as other player");
	CHECK (CL_FL_IsOtherPlayerCandidate (2, 1, 16, 256, 0, 255, 1, 0u, 0u, 1) == 0,
		"stale-frame remote player rejected");
	CHECK (CL_FL_IsOtherPlayerCandidate (2, 1, 16, 256, 1, 255, 1, 0u, 0u, 1) == 1,
		"live remote player accepted");

	/* Regression (F12 screenshot stall & SP pause timer expiration):
	 * Synchronous screenshot stalls, pauses, and single-frame hitches shift timers without
	 * masking steady-FPS network timeouts or turn-offs. */
	CHECK (CL_FL_ComputeStallShift (16, 0, 0, 0, 0) == 0,
		"normal 16ms frame does not shift timers");
	CHECK (CL_FL_ComputeStallShift (360, 350, 0, 0, 0) == 350,
		"F12 screenshot stall shifts timers by exact stall duration");
	CHECK (CL_FL_ComputeStallShift (0, 350, 0, 0, 0) == 0,
		"same-realtime second render does not prematurely consume pending stall");
	CHECK (CL_FL_ComputeStallShift (4000, 0, 0, 1, 0) == 4000,
		"unpause shifts timers across full pause duration");
	CHECK (CL_FL_ComputeStallShift (320, 0, 0, 0, 0) == 304,
		"unannounced >180ms single-frame hitch shifts timers");
	CHECK (CL_FL_ComputeStallShift (320, 0, 0, 0, 1) == 0,
		"hitch after missed snapshot does not mask real turn-off");

	/* Regression (40 Hz sv_fps 40 non-vrfl servers like Boiler Room Xmas Bagman & Crash):
	 * Raw snapshot counts previously dropped flashlights in 100 ms; culled sky/far/alpha beams
	 * must NEVER auto-lower while alive and not explicitly toggled off. */
	CHECK (CL_FL_ShouldDropLocal (4, 100, 0, 0) == 0,
		"40 Hz: 4 missed snapshots (100 ms) does not auto-lower local flashlight");
	CHECK (CL_FL_ShouldDropLocal (20, 500, 0, 0) == 0,
		"40 Hz: 500 ms brief PHS/occlusion miss does not auto-lower local flashlight");
	CHECK (CL_FL_ShouldDropLocal (44, 1100, 0, 0) == 0,
		"40 Hz: 1100 ms close-wall miss holds past 1.1 s grace");
	CHECK (CL_FL_ShouldDropLocal (72, 1800, 0, 0) == 1,
		"40 Hz: sustained 1800 ms close-solid-wall miss eventually lowers local flashlight");
	CHECK (CL_FL_ShouldDropLocal (400, 10000, 0, 1) == 0,
		"40 Hz: sky/far/alpha/PHS-culled aim NEVER auto-lowers while not toggled off");
	CHECK (CL_FL_ShouldDropLocal (5, 125, 1, 1) == 1,
		"40 Hz: explicit local off still drops promptly at 125 ms even while aiming at sky/far");
	CHECK (CL_FL_ShouldDropLocal (2, 50, 1, 0) == 0,
		"40 Hz: explicit local off waits 120 ms before dropping");
	CHECK (CL_FL_ShouldDropLocal (5, 125, 1, 0) == 1,
		"40 Hz: explicit local off drops promptly at 125 ms");
	CHECK (CL_FL_ShouldDropLocal (2, 200, 1, 0) == 1,
		"10 Hz: explicit local off drops on 2nd missed snapshot (200 ms)");

	/* Regression (40 Hz spectator chasecam view bracketing under cl_interp_auto): */
	{
		int times[4] = { 1000, 1025, 1050, 1075 };
		int fi = -1, ti = -1;
		float lf = -1.0f;
		CHECK (CL_View_BracketTimes (times, 4, 1037.5, 25.0f, &fi, &ti, &lf) == 1
			&& fi == 1 && ti == 2 && NearF (lf, 0.5f, 0.001f),
			"40 Hz spec view brackets 2 snapshots back smoothly (interp_bias=37.5ms)");
		CHECK (CL_View_BracketTimes (times, 4, 1010.0, 25.0f, &fi, &ti, &lf) == 1
			&& fi == 0 && ti == 1 && NearF (lf, 0.4f, 0.001f),
			"40 Hz spec view brackets 3 snapshots back cleanly");
		CHECK (CL_View_BracketTimes (times, 4, 980.0, 25.0f, &fi, &ti, &lf) == 1
			&& fi == 0 && ti == 0 && NearF (lf, 0.0f, 0.001f),
			"40 Hz spec view clamps at oldest contiguous frame without backward extrapolation");
		CHECK (CL_View_BracketTimes (times, 4, 1087.5, 25.0f, &fi, &ti, &lf) == 1
			&& fi == 2 && ti == 3 && NearF (lf, 1.5f, 0.001f),
			"40 Hz spec view allows bounded forward dead-reckoning past newest");
		CHECK (CL_View_BracketTimes (times, 4, 1200.0, 25.0f, &fi, &ti, &lf) == 1
			&& fi == 2 && ti == 3 && NearF (lf, 2.0f, 0.001f),
			"40 Hz spec view clamps forward dead-reckoning to max_extrap_ms");
	}
	CHECK (CL_FL_ShouldDropExternal (2, 50) == 0,
		"40 Hz: external 3P flashlight does not flicker off in 50 ms");
	CHECK (CL_FL_ShouldDropExternal (8, 200) == 1,
		"40 Hz: external 3P flashlight drops cleanly after 180+ ms");
	CHECK (CL_FL_ShouldDropExternal (2, 200) == 1,
		"10 Hz: external 3P flashlight drops on 2nd missed snapshot (200 ms)");

	/* Regression (MP flashlight owner tagging + Crash per-ucmd cluster deduplication): */
	CHECK (CL_FL_DecodeSpotOwner (0) == 0, "untagged frame 0 decodes to owner 0");
	CHECK (CL_FL_DecodeSpotOwner (12) == 0, "small non-magic frame decodes to owner 0");
	CHECK (CL_FL_DecodeSpotOwner ((int)(CL_FL_FRAME_MAGIC | 0u)) == 0, "magic with owner 0 rejected");
	CHECK (CL_FL_DecodeSpotOwner ((int)(CL_FL_FRAME_MAGIC | 7u)) == 7, "tagged player 7 decoded cleanly");
	CHECK (CL_FL_DecodeSpotOwner ((int)(CL_FL_FRAME_MAGIC | 512u)) == 512, "tagged NPC 512 decoded cleanly");
	{
		float spots[8][3];
		int owners[8];
		int count = 0;
		float a0[3] = { 100.0f, 50.0f, 10.0f };
		float a1[3] = { 106.0f, 53.0f, 12.0f };	/* 7u away -> merges with a0 */
		float a2[3] = { 140.0f, 50.0f, 10.0f };	/* 34u away -> separate untagged cluster */
		float t1[3] = { 200.0f, 10.0f, 20.0f };
		float t2[3] = { 300.0f, 20.0f, 30.0f };	/* same owner 3 -> overwrites in-place */

		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, a0, 0, 12.0f) == 1 && count == 1,
			"first untagged spot added");
		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, a1, 0, 12.0f) == 1 && count == 1
			&& NearF (spots[0][0], 106.0f, 0.01f),
			"micro-jittered Crash untagged spot within 12u collapses and updates origin");
		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, a2, 0, 12.0f) == 1 && count == 2,
			"distinct untagged spot beyond 12u gets new slot");
		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, t1, 3, 12.0f) == 1 && count == 3 && owners[2] == 3,
			"tagged owner 3 gets dedicated slot");
		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, t2, 3, 12.0f) == 1 && count == 3
			&& NearF (spots[2][0], 300.0f, 0.01f),
			"duplicate tagged owner 3 overwrites strictly in-place regardless of distance");
		CHECK (CL_FL_MergeSpotCluster (spots, owners, &count, 8, t2, 0, 12.0f) == 1 && count == 4,
			"untagged spot never merges into tagged owner slot");
	}
}

static void Test_HurtIndicator (void)
{
	float yaw = 0.0f;
	float victim[3] = { 0.0f, 0.0f, 0.0f };
	float east[3] = { 100.0f, 0.0f, 0.0f };
	float north[3] = { 0.0f, 100.0f, 0.0f };

	/* Facing North (yaw=90):
	   Front attack => d_pitch < 0, d_roll = 0 => attack_yaw = 90 => rel = 0 */
	CHECK (CL_Hurt_YawFromKickDelta (90.0f, -4.0f, 0.0f, &yaw) == 1 && NearF (yaw, 90.0f, 0.1f),
		"front hit yaw=%f", yaw);
	CHECK (NearF (CL_Hurt_RelativeAngle (90.0f, yaw), 0.0f, 0.1f), "front rel=0");

	/* Right attack (attacker at East, yaw=0) => d_roll > 0, d_pitch = 0 => attack_yaw = 0 => rel = +90 */
	CHECK (CL_Hurt_YawFromKickDelta (90.0f, 0.0f, 4.0f, &yaw) == 1 && NearF (yaw, 0.0f, 0.1f),
		"right hit yaw=%f", yaw);
	CHECK (NearF (CL_Hurt_RelativeAngle (90.0f, yaw), 90.0f, 0.1f), "right rel=+90");
	/* Now player turns right to face East (view_yaw=0): indicator rotates smoothly to front (rel=0)! */
	CHECK (NearF (CL_Hurt_RelativeAngle (0.0f, yaw), 0.0f, 0.1f), "turning toward attacker centers indicator");

	/* Left attack (attacker at West, yaw=180) => d_roll < 0 => attack_yaw = 180 => rel = -90 */
	CHECK (CL_Hurt_YawFromKickDelta (90.0f, 0.0f, -4.0f, &yaw) == 1 && NearF (fabsf (yaw), 180.0f, 0.1f),
		"left hit yaw=%f", yaw);
	CHECK (NearF (CL_Hurt_RelativeAngle (90.0f, yaw), -90.0f, 0.1f), "left rel=-90");

	/* Rear attack => d_pitch > 0 => rel = +/-180 */
	CHECK (CL_Hurt_YawFromKickDelta (90.0f, 4.0f, 0.0f, &yaw) == 1 && NearF (yaw, -90.0f, 0.1f),
		"back hit yaw=%f", yaw);
	CHECK (NearF (fabsf (CL_Hurt_RelativeAngle (90.0f, yaw)), 180.0f, 0.1f), "back rel=+/-180");

	/* Tiny noise rejected */
	CHECK (CL_Hurt_YawFromKickDelta (90.0f, 0.01f, -0.01f, &yaw) == 0, "tiny kick ignored");

	/* World points agree with kick delta */
	CHECK (CL_Hurt_YawFromWorldPoints (victim, east, &yaw) == 1 && NearF (yaw, 0.0f, 0.1f), "east point yaw=0");
	CHECK (CL_Hurt_YawFromWorldPoints (victim, north, &yaw) == 1 && NearF (yaw, 90.0f, 0.1f), "north point yaw=90");

	/* Edge weights peak at matching border and are 0 on opposite border */
	CHECK (CL_Hurt_EdgeWeight (0.0f, 0.0f, -1.0f) > 0.99f && CL_Hurt_EdgeWeight (0.0f, 0.0f, 1.0f) == 0.0f,
		"front peaks top, zero bottom");
	CHECK (CL_Hurt_EdgeWeight (90.0f, 1.0f, 0.0f) > 0.99f && CL_Hurt_EdgeWeight (90.0f, -1.0f, 0.0f) == 0.0f,
		"right peaks right, zero left");
	CHECK (CL_Hurt_EdgeWeight (-90.0f, -1.0f, 0.0f) > 0.99f && CL_Hurt_EdgeWeight (-90.0f, 1.0f, 0.0f) == 0.0f,
		"left peaks left, zero right");
	CHECK (CL_Hurt_EdgeWeight (180.0f, 0.0f, 1.0f) > 0.99f && CL_Hurt_EdgeWeight (180.0f, 0.0f, -1.0f) == 0.0f,
		"back peaks bottom, zero top");

	/* Fade envelope */
	CHECK (CL_Hurt_FadeAlpha (35, 1400, 1.0f) > 0.95f, "peak at 35ms");
	CHECK (CL_Hurt_FadeAlpha (700, 1400, 1.0f) < CL_Hurt_FadeAlpha (200, 1400, 1.0f), "decays monotonically");
	CHECK (CL_Hurt_FadeAlpha (1400, 1400, 1.0f) == 0.0f, "zero at end");

	/* Movement-compensated clean kick: walking/strafing bob must NOT fabricate a direction */
	{
		float strafe_right_vel[3] = { 0.0f, -300.0f, 0.0f };	/* facing East (yaw=0): right = -Y */
		float zero_vel[3] = { 0.0f, 0.0f, 0.0f };
		/* Pure run_roll (0.005*300 = 1.5 deg) + bob_roll (0.5 deg) with NO damage kick */
		CHECK (CL_Hurt_YawFromKickClean (0.0f, 0.5f, 2.0f, strafe_right_vel, 0, &yaw) == 0,
			"strafe run_roll + bob rejected as non-damage");
		/* Own weapon recoil rejected */
		CHECK (CL_Hurt_YawFromKickClean (0.0f, -4.0f, 0.0f, zero_vel, 1, &yaw) == 0,
			"local weapon recoil rejected");
		/* Standing still with real small damage kick (0.5 deg from behind) succeeds */
		CHECK (CL_Hurt_YawFromKickClean (0.0f, 0.5f, 0.0f, zero_vel, 0, &yaw) == 1 && NearF (fabsf (yaw), 180.0f, 0.1f),
			"standing still small damage kick accepted: yaw=%f", yaw);
		/* Moving right with heavy damage kick from left (-4.0 deg + 1.5 run_roll = -2.5) recovers left (+90 yaw) */
		CHECK (CL_Hurt_YawFromKickClean (0.0f, 0.0f, -2.5f, strafe_right_vel, 0, &yaw) == 1 && NearF (yaw, 90.0f, 1.0f),
			"moving + heavy damage kick subtracts run_roll: yaw=%f", yaw);
	}

	/* Multi-source shooter scoring (standing still with zero kick, LOS & aim filtering) */
	{
		float west[3] = { -200.0f, 0.0f, 0.0f };
		float fwd_east[3] = { 1.0f, 0.0f, 0.0f };
		float fwd_west[3] = { -1.0f, 0.0f, 0.0f };
		float fwd_angled[3] = { 0.707f, 0.707f, 0.0f };
		float s1, s2;

		/* Shooter behind us (West) aiming East at us with LOS -> accepted, yaw=180 */
		s1 = CL_Hurt_ScoreShooter (victim, west, fwd_east, 1, 1, 1, 0, 0, 0, 0, 0.0f, &yaw);
		CHECK (s1 > 100.0f && NearF (fabsf (yaw), 180.0f, 0.1f), "LOS shooter behind accepted: s=%f yaw=%f", s1, yaw);

		/* Occluded shooter behind wall -> rejected */
		CHECK (CL_Hurt_ScoreShooter (victim, west, fwd_east, 1, 0, 1, 0, 0, 0, 0, 0.0f, &yaw) <= 0.0f,
			"occluded shooter rejected");

		/* Shooter facing away -> rejected */
		CHECK (CL_Hurt_ScoreShooter (victim, west, fwd_west, 1, 1, 1, 0, 0, 0, 0, 0.0f, &yaw) <= 0.0f,
			"shooter facing away rejected");

		/* Shooter aiming straight at us beats shooter aiming 45 deg off */
		s2 = CL_Hurt_ScoreShooter (victim, west, fwd_angled, 1, 1, 1, 0, 0, 0, 0, 0.0f, &yaw);
		CHECK (s1 > s2 && s2 > 0.0f, "direct aim outscores angled aim: %f > %f", s1, s2);

		/* Distant projectile launch or distant melee swing rejected */
		CHECK (CL_Hurt_ScoreShooter (victim, west, fwd_east, 1, 1, 1, 0, 0, 1, 0, 0.0f, &yaw) <= 0.0f,
			"distant rocket launch rejected");
		CHECK (CL_Hurt_ScoreShooter (victim, west, fwd_east, 1, 1, 1, 0, 1, 0, 0, 0.0f, &yaw) <= 0.0f,
			"distant melee swing rejected");
		/* Close melee swing accepted */
		{
			float near_west[3] = { -64.0f, 0.0f, 0.0f };
			CHECK (CL_Hurt_ScoreShooter (victim, near_west, fwd_east, 1, 1, 1, 0, 1, 0, 0, 0.0f, &yaw) > 0.0f
				&& NearF (fabsf (yaw), 180.0f, 0.1f), "close melee swing accepted");
		}
	}
}

static void Test_KillNotifications (void)
{
	/* Obituary classification */
	CHECK (CL_ObitClassify ("Blunt bows to Joyeuse's Tommygun\n", "Joyeuse") == CL_NOTIFY_KILLER,
		"possessive killer match");
	CHECK (CL_ObitClassify ("Thug was perforated by Joyeuse\n", "Joyeuse") == CL_NOTIFY_KILLER,
		"end-of-line killer match");
	CHECK (CL_ObitClassify ("Joyeuse was maimed by Kingpin's H.M.G.\n", "Joyeuse") == CL_NOTIFY_VICTIM,
		"victim match");
	CHECK (CL_ObitClassify ("Joyeuse blew herself up\n", "Joyeuse") == CL_NOTIFY_VICTIM,
		"suicide counts as victim (pink)");
	CHECK (CL_ObitClassify ("Lamont was maimed by Kingpin's H.M.G.\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"unrelated kill is normal");
	CHECK (CL_ObitClassify ("Joyeuse2 was maimed by Lamont\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"substring victim rejected");
	CHECK (CL_ObitClassify ("Lamont bows to Joyeuse2's Tommygun\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"substring killer rejected");
	CHECK (CL_ObitClassify ("Joyeuse had 42 health\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"health readout rejected");
	CHECK (CL_ObitClassify ("Joyeuse deposited $180\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"bagman deposit rejected");
	CHECK (CL_ObitClassify ("Joyeuse entered the game\n", "Joyeuse") == CL_NOTIFY_NORMAL,
		"join message rejected");
	CHECK (CL_ObitClassify ("Blunt bows to Big Willie's Shotgun\n", "Big Willie") == CL_NOTIFY_KILLER,
		"multi-word player name killer match");

	/* 3-second top-pinning under rapid spam */
	{
		cl_notify_cand_t cands[7] = {
			{ 10, 1800, CL_NOTIFY_KILLER },	/* local kill, < 3000ms -> MUST stay pinned at top */
			{ 11, 1500, CL_NOTIFY_NORMAL },
			{ 12, 1200, CL_NOTIFY_NORMAL },
			{ 13,  900, CL_NOTIFY_NORMAL },
			{ 14,  600, CL_NOTIFY_NORMAL },
			{ 15,  300, CL_NOTIFY_NORMAL },
			{ 16,  100, CL_NOTIFY_NORMAL }
		};
		int out[8];
		int n = CL_NotifySelectLines (cands, 7, 4, 8000, 12000, 3000, out);
		CHECK (n == 4 && out[0] == 10 && out[1] == 14 && out[2] == 15 && out[3] == 16,
			"kill pinned at row 0 under flood: got %d [%d,%d,%d,%d]", n, out[0], out[1], out[2], out[3]);

		/* Once age >= 3000ms, newer lines scroll it off normally */
		cands[0].age_ms = 3100;
		n = CL_NotifySelectLines (cands, 7, 4, 8000, 12000, 3000, out);
		CHECK (n == 4 && out[0] == 13 && out[1] == 14 && out[2] == 15 && out[3] == 16,
			"kill scrolls off after 3000ms: got [%d,%d,%d,%d]", out[0], out[1], out[2], out[3]);

		/* Without newer lines pushing it off, highlighted line persists past 8000ms up to 12000ms */
		{
			cl_notify_cand_t quiet[2] = {
				{ 20, 9500, CL_NOTIFY_VICTIM },	/* alive up to 12000ms */
				{ 21, 9500, CL_NOTIFY_NORMAL }	/* expired at 8000ms */
			};
			n = CL_NotifySelectLines (quiet, 2, 4, 8000, 12000, 3000, out);
			CHECK (n == 1 && out[0] == 20, "highlighted line persists longer than normal line");
		}
	}

	/* Killer health & light/heavy armor line parsing */
	{
		cl_kill_stats_t ks;

		CHECK (CL_ParseKillerStats ("Rossi had 90 health\n", &ks) == 1
			&& strcmp (ks.killer_name, "Rossi") == 0
			&& ks.has_health == 1 && ks.health == 90
			&& ks.head_type == CL_ARMOR_NONE && ks.body_type == CL_ARMOR_NONE && ks.legs_type == CL_ARMOR_NONE,
			"classic MonkeyMod killer health parsed");

		CHECK (CL_ParseKillerStats ("Big Willie had -5 health\n", &ks) == 1
			&& strcmp (ks.killer_name, "Big Willie") == 0 && ks.has_health == 1 && ks.health == -5,
			"multi-word killer name and negative trade health parsed");

		CHECK (CL_ParseKillerStats ("I had fun had 75 health\n", &ks) == 1
			&& strcmp (ks.killer_name, "I had fun") == 0 && ks.has_health == 1 && ks.health == 75,
			"killer name containing 'had' parsed via last occurrence");

		CHECK (CL_ParseKillerStats ("Rossi had + 90  LH 100  HB 10  HL 50\n", &ks) == 1
			&& strcmp (ks.killer_name, "Rossi") == 0
			&& ks.has_health == 1 && ks.health == 90
			&& ks.head_type == CL_ARMOR_LIGHT && ks.head_val == 100
			&& ks.body_type == CL_ARMOR_HEAVY && ks.body_val == 10
			&& ks.legs_type == CL_ARMOR_HEAVY && ks.legs_val == 50,
			"merged health + mixed LH/HB/HL armor parsed");

		CHECK (CL_ParseKillerStats ("Rossi had HH 200  LB 40  LL 25\n", &ks) == 1
			&& strcmp (ks.killer_name, "Rossi") == 0
			&& ks.has_health == 0
			&& ks.head_type == CL_ARMOR_HEAVY && ks.head_val == 200
			&& ks.body_type == CL_ARMOR_LIGHT && ks.body_val == 40
			&& ks.legs_type == CL_ARMOR_LIGHT && ks.legs_val == 25,
			"armor-only HH/LB/LL parsed");

		CHECK (CL_ParseKillerStats ("Rossi had a great game\n", &ks) == 0, "unrelated prose rejected");
		CHECK (CL_ParseKillerStats ("Rossi had 90 frags\n", &ks) == 0, "wrong unit rejected");
		CHECK (CL_ParseKillerStats ("Rossi had + 90 bogus\n", &ks) == 0, "trailing garbage rejected");
		CHECK (CL_ParseKillerStats ("Rossi had LH 0\n", &ks) == 0, "zero-only armor rejected");
	}

	/* Death vs non-death server message classification */
	{
		CHECK (CL_IsDeathMessage ("Joyeuse was maimed by Rossi's H.M.G.\n", 1) == 1, "player kill is death message");
		CHECK (CL_IsDeathMessage ("Thug died.\n", 1) == 1, "generic death is death message");
		CHECK (CL_IsDeathMessage ("Blunt cratered.\n", 1) == 1, "fall death is death message");
		CHECK (CL_IsDeathMessage ("You got the Tommygun\n", 0) == 0, "PRINT_LOW pickup routed to server feed");
		CHECK (CL_IsDeathMessage ("Lamont entered the game\n", 0) == 0, "PRINT_HIGH join routed to server feed");
		CHECK (CL_IsDeathMessage ("Rossi deposited $180\n", 1) == 0, "Bagman deposit routed to server feed");
		CHECK (CL_IsDeathMessage ("Blunt stole $50 from Dragons's safe!\n", 1) == 0, "Bagman steal routed to server feed");
		CHECK (CL_IsDeathMessage ("$50 was returned to Dragons's safe\n", 1) == 0, "Bagman return routed to server feed");
		CHECK (CL_IsDeathMessage ("You received a bonus hit\n", 1) == 0, "bonus hit routed to server feed");
		CHECK (CL_IsDeathMessage ("Rossi had 90 health\n", 1) == 0, "killer health line is not death message");
		CHECK (CL_IsDeathMessage ("Rossi had + 90  LH 100  HB 10  HL 50\n", 1) == 0, "killer armor line is not death message");
	}

	/* Team-colored player names in teamplay death messages (skipped when local player is involved) */
	{
		cl_obit_player_t plist[] = {
			{ "Joyeuse",     1 }, /* Red (Dragons) */
			{ "Blunt",       1 }, /* Red */
			{ "Rossi",       3 }, /* Yellow (Nikki's) */
			{ "+Killa",      1 }, /* Red bot */
			{ "+willdeharp", 3 }, /* Yellow bot */
			{ "Tom",         3 }, /* Yellow */
			{ "Bob",         1 }, /* Red */
			{ "Bob Jr",      2 }, /* Blue (Crash) */
			{ "Mr Big",      2 }, /* Blue */
			{ "The Boss",    1 }, /* Red */
			{ "in",          3 }, /* False-positive trap */
			{ "the",         1 }, /* False-positive trap */
			{ "load",        3 }  /* Weapon-word trap */
		};
		int np = (int)(sizeof(plist) / sizeof(plist[0]));
		cl_obit_span_t sp[2];
		int n;

		/* Standard Bagman possessive kill between two other players */
		{
			const char *s = "Blunt bows to Rossi's Tommygun";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 5 && sp[0].team_color == 1
				&& sp[1].start == 14 && sp[1].len == 5 && sp[1].team_color == 3,
				"Bagman PvP colors victim Red and killer Yellow (not 's): n=%d", n);
		}

		/* Bot vs bot kill */
		{
			const char *s = "+Killa was maimed by +willdeharp's H.M.G.";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 6 && sp[0].team_color == 1
				&& sp[1].start == 21 && sp[1].len == 11 && sp[1].team_color == 3,
				"bot PvP colors +Killa and +willdeharp spans");
		}

		/* Non-possessive melee / telefrag kill (killer at end of line) */
		{
			const char *s = "Blunt couldn't co-exist with Rossi";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 5 && sp[0].team_color == 1
				&& sp[1].start == 29 && sp[1].len == 5 && sp[1].team_color == 3,
				"non-possessive telefrag colors victim and killer at EOL");
		}

		/* Self-death / world death of another player (1 span only) */
		{
			const char *s = "Rossi cratered.";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 1 && sp[0].start == 0 && sp[0].len == 5 && sp[0].team_color == 3,
				"other player suicide colors only victim");
		}

		/* Multi-word player names in Crash (Blue vs Red) */
		{
			const char *s = "Mr Big was sniped by The Boss's Arctic Warfare Super Magnum";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 6 && sp[0].team_color == 2
				&& sp[1].start == 21 && sp[1].len == 8 && sp[1].team_color == 1,
				"Crash multi-word names colored Blue vs Red");
		}

		/* Self-exclusion: local player as victim -> 0 spans */
		{
			const char *s = "Joyeuse was maimed by Rossi's H.M.G.";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "local player as victim skips team coloring");
		}

		/* Self-exclusion: local player as killer -> 0 spans */
		{
			const char *s = "Blunt bows to Joyeuse's Tommygun";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "local player as killer skips team coloring");
		}

		/* Self-exclusion: local player suicide -> 0 spans */
		{
			const char *s = "Joyeuse blew herself up";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "local player suicide skips team coloring");
		}

		/* Self-exclusion: case-insensitive match still excluded */
		{
			const char *s = "Blunt bows to joyeuse's Tommygun";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "case-insensitive local killer skips team coloring");
		}

		/* Prefix collision: local "Joy" does NOT block coloring "Joyeuse", and "Bob" does NOT block "Bob Jr" */
		{
			const char *s = "Joyeuse bows to Bob Jr's Tommygun";
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Joy", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 7 && sp[0].team_color == 1
				&& sp[1].start == 16 && sp[1].len == 6 && sp[1].team_color == 2,
				"prefix local name 'Joy' does not block 'Joyeuse' or 'Bob Jr'");
			n = CL_ObitResolveNameSpans (s, (int)strlen (s), "Bob", plist, np, sp);
			CHECK (n == 2 && sp[1].start == 16 && sp[1].len == 6 && sp[1].team_color == 2,
				"shorter local name 'Bob' does not falsely veto 'Bob Jr' killer");
		}

		/* Weapon-word & prose traps: 'Tom' != 'Tommygun', 'in'/'the' not matched, 'Rossi' beats 'load' */
		{
			const char *s1 = "Blunt bows to Tom's Tommygun";
			const char *s2 = "Blunt was in the wrong place";
			const char *s3 = "Blunt accepted Rossi's load";
			n = CL_ObitResolveNameSpans (s1, (int)strlen (s1), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[1].start == 14 && sp[1].len == 3 && sp[1].team_color == 3,
				"Tom matched before 's and not inside Tommygun");
			n = CL_ObitResolveNameSpans (s2, (int)strlen (s2), "Joyeuse", plist, np, sp);
			CHECK (n == 1 && sp[0].start == 0 && sp[0].len == 5,
				"prose words 'in'/'the' do not false-match as killer");
			n = CL_ObitResolveNameSpans (s3, (int)strlen (s3), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[1].start == 15 && sp[1].len == 5 && sp[1].team_color == 3,
				"possessive Rossi beats EOL weapon-word trap 'load'");
		}

		/* Crash sniper headshot obituary: "{victim}'s head blown smoove off by {killer}" */
		{
			const char *s1 = "Mr Big's head blown smoove off by The Boss";
			const char *s2 = "Joyeuse's head blown smoove off by Rossi";
			const char *s3 = "Blunt's head blown smoove off by Joyeuse";
			CHECK (CL_IsDeathMessage (s1, 1) == 1, "headshot obit is death message");
			CHECK (CL_ObitClassify (s2, "Joyeuse") == CL_NOTIFY_VICTIM, "possessive headshot victim classified");
			CHECK (CL_ObitClassify (s3, "Joyeuse") == CL_NOTIFY_KILLER, "possessive headshot killer classified");
			n = CL_ObitResolveNameSpans (s1, (int)strlen (s1), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 6 && sp[0].team_color == 2
				&& sp[1].start == 34 && sp[1].len == 8 && sp[1].team_color == 1,
				"Crash headshot obit colors both victim and killer cleanly: n=%d", n);
			n = CL_ObitResolveNameSpans (s2, (int)strlen (s2), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "Crash headshot obit skips team coloring when local player is victim");
			n = CL_ObitResolveNameSpans (s3, (int)strlen (s3), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "Crash headshot obit skips team coloring when local player is killer");
		}

		/* Crash melee backstab obituary: "{victim} was assassinated by {killer}" */
		{
			const char *s1 = "Mr Big was assassinated by The Boss\n";
			const char *s2 = "Joyeuse was assassinated by Rossi\n";
			const char *s3 = "Blunt was assassinated by Joyeuse\n";
			const char *s4 = "Blunt was assassinated by Bob Jr\n";
			CHECK (CL_IsDeathMessage (s1, 1) == 1, "backstab obit is death message");
			CHECK (CL_ObitClassify (s1, "Joyeuse") == CL_NOTIFY_NORMAL, "other-vs-other backstab classified normal");
			CHECK (CL_ObitClassify (s2, "Joyeuse") == CL_NOTIFY_VICTIM, "backstab victim classified");
			CHECK (CL_ObitClassify (s3, "Joyeuse") == CL_NOTIFY_KILLER, "backstab killer classified");
			n = CL_ObitResolveNameSpans (s1, (int)strlen (s1), "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 6 && sp[0].team_color == 2
				&& sp[1].start == 27 && sp[1].len == 8 && sp[1].team_color == 1,
				"Crash backstab obit colors both victim and killer cleanly: n=%d", n);
			n = CL_ObitResolveNameSpans (s2, (int)strlen (s2), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "Crash backstab obit skips team coloring when local player is victim");
			n = CL_ObitResolveNameSpans (s3, (int)strlen (s3), "Joyeuse", plist, np, sp);
			CHECK (n == 0, "Crash backstab obit skips team coloring when local player is killer");
			n = CL_ObitResolveNameSpans (s4, (int)strlen (s4), "Bob", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 5 && sp[1].start == 26 && sp[1].len == 6 && sp[1].team_color == 2,
				"Crash backstab obit shorter local prefix 'Bob' does not block 'Bob Jr'");
		}

		/* High-bit console chars match cleanly without offset drift */
		{
			char hi[64];
			int k, len;
			strcpy (hi, "Blunt bows to Rossi's Tommygun");
			len = (int)strlen (hi);
			for (k = 0; k < len; k++)
				hi[k] = (char)(hi[k] | 0x80);
			n = CL_ObitResolveNameSpans (hi, len, "Joyeuse", plist, np, sp);
			CHECK (n == 2 && sp[0].start == 0 && sp[0].len == 5 && sp[1].start == 14 && sp[1].len == 5,
				"high-bit masked console line resolves exact spans");
		}
	}
}

static void Test_Voting (void)
{
	kp_vote_voter_t voters[16];
	kp_vote_tally_t t;
	int i;

	/* Exact user example: 10 active players -> need 6 points to pass.
	   6 Yes + 1 No => score = 5 => still active, need 1 more Yes (7 total)! */
	memset (voters, 0, sizeof(voters));
	for (i = 0; i < 10; i++)
		voters[i].connected = 1;
	for (i = 0; i < 6; i++)
		voters[i].choice = KP_VOTE_YES;
	voters[6].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.active_players == 10 && t.needed == 6 && t.score == 5
		&& t.yes_more_needed == 1 && t.yes_total_needed == 7 && t.status == KP_VSTAT_ACTIVE,
		"10p 6Y 1N: needed=%d score=%d more=%d total=%d status=%d",
		t.needed, t.score, t.yes_more_needed, t.yes_total_needed, t.status);

	/* 7th Yes arrives => score = 6 >= 6 => PASSES IMMEDIATELY */
	voters[7].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.yes_count == 7 && t.no_count == 1 && t.score == 6 && t.status == KP_VSTAT_PASSED,
		"7th Yes passes immediately");

	/* Mathematical impossibility: 10 active players, 2 No => max possible = -2 + 8 = 6 (STILL ACTIVE) */
	memset (voters, 0, sizeof(voters));
	for (i = 0; i < 10; i++)
		voters[i].connected = 1;
	voters[0].choice = KP_VOTE_NO;
	voters[1].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.status == KP_VSTAT_ACTIVE, "10p 2N still mathematically possible");

	/* 3rd No => max possible = -3 + 7 = 4 < 6 => FAILS IMMEDIATELY */
	voters[2].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.status == KP_VSTAT_FAILED, "10p 3N immediately impossible");

	/* Voting spectators join the voter pool (both count and needed threshold);
	   non-voting spectators are disregarded.
	   10 active + 2 voting specs (2 active No + 2 spec Yes) => pool=12, needed=7, score=0, unvoted=8, ACTIVE */
	memset (voters, 0, sizeof(voters));
	for (i = 0; i < 10; i++)
		voters[i].connected = 1;
	voters[0].choice = KP_VOTE_NO;
	voters[1].choice = KP_VOTE_NO;
	voters[10].connected = 1; voters[10].is_spec = 1; voters[10].choice = KP_VOTE_YES;
	voters[11].connected = 1; voters[11].is_spec = 1; voters[11].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 12, &t);
	CHECK (t.active_players == 10 && t.spec_players == 2 && t.yes_count == 2 && t.no_count == 2
		&& t.needed == 7 && t.score == 0 && t.unvoted_count == 8 && t.status == KP_VSTAT_ACTIVE,
		"10 active + 2 voting specs: pool=12 needed=%d score=%d status=%d",
		t.needed, t.score, t.status);

	/* 3rd No from active => score=-1, max = -1 + 7 = 6 < 7 => FAILS IMMEDIATELY */
	voters[2].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 12, &t);
	CHECK (t.needed == 7 && t.score == -1 && t.status == KP_VSTAT_FAILED,
		"10 active (3N) + 2 spec (2Y): max=6 < needed=7 fails immediately");

	/* User example: 4 active players + 4 voting specs (+ 2 non-voting specs disregarded) => pool=8, need 5 */
	memset (voters, 0, sizeof(voters));
	for (i = 0; i < 4; i++)
		voters[i].connected = 1;
	for (i = 4; i < 10; i++)
	{
		voters[i].connected = 1;
		voters[i].is_spec = 1;
	}
	for (i = 4; i < 8; i++)
		voters[i].choice = KP_VOTE_YES;
	voters[8].choice = KP_VOTE_NONE;
	voters[9].choice = KP_VOTE_ABSTAIN;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.active_players == 4 && t.spec_players == 6 && t.yes_count == 4 && t.no_count == 0
		&& t.needed == 5 && t.score == 4 && t.unvoted_count == 4 && t.status == KP_VSTAT_ACTIVE,
		"4 active + 4 voting specs (+2 non-voting/abstain specs): needed=%d score=%d status=%d",
		t.needed, t.score, t.status);
	voters[0].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.needed == 5 && t.yes_count == 5 && t.score == 5 && t.status == KP_VSTAT_PASSED,
		"4 active + 4 voting specs: 5th Yes passes");

	/* Abstain reduces remaining unvoted: 10 active, 2 No + 1 Abstain => max = -2 + 7 = 5 < 6 -> FAILS */
	memset (voters, 0, sizeof(voters));
	for (i = 0; i < 10; i++)
		voters[i].connected = 1;
	voters[0].choice = KP_VOTE_NO;
	voters[1].choice = KP_VOTE_NO;
	voters[2].choice = KP_VOTE_ABSTAIN;
	KP_Vote_ComputeTally (voters, 10, &t);
	CHECK (t.abstain_count == 1 && t.score == -2 && t.status == KP_VSTAT_FAILED,
		"abstain reduces remaining unvoted and triggers immediate impossibility");

	/* Strict >50% with 2 active players: 1 Yes is NOT enough (need 2/2) */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].choice = KP_VOTE_YES;
	voters[1].connected = 1; voters[1].choice = KP_VOTE_NONE;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.score == 1 && t.status == KP_VSTAT_ACTIVE,
		"2 active players: 1 Yes stays ACTIVE (need 2/2)");
	voters[1].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.score == 2 && t.status == KP_VSTAT_PASSED,
		"2 active players: 2 Yes PASSES");
	voters[1].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.score == 0 && t.status == KP_VSTAT_FAILED,
		"2 active players: 1 Yes + 1 No FAILS");

	/* 1 active + 1 spectator:
	   - If spectator calls vote (votes Yes): pool=2, needed=2, score=1 => ACTIVE (waits for active player)
	   - When active player votes Yes: score=2 >= 2 => PASSES
	   - When active player votes No: score=0 < 2 => FAILS */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].is_spec = 0; voters[0].choice = KP_VOTE_NONE;
	voters[1].connected = 1; voters[1].is_spec = 1; voters[1].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.yes_count == 1 && t.score == 1 && t.unvoted_count == 1 && t.status == KP_VSTAT_ACTIVE,
		"1 active + 1 calling spec: pool=2 needed=2 waits for active player");
	voters[0].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.yes_count == 2 && t.score == 2 && t.status == KP_VSTAT_PASSED,
		"1 active + 1 calling spec: both Yes passes");
	voters[0].choice = KP_VOTE_NO;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.yes_count == 1 && t.no_count == 1 && t.score == 0 && t.status == KP_VSTAT_FAILED,
		"1 active + 1 calling spec: active No fails immediately");

	/* 1 active + 1 non-voting spectator: active calls vote (Yes) => non-voting spec disregarded, passes 1/1 */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].is_spec = 0; voters[0].choice = KP_VOTE_YES;
	voters[1].connected = 1; voters[1].is_spec = 1; voters[1].choice = KP_VOTE_NONE;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 1 && t.yes_count == 1 && t.score == 1 && t.status == KP_VSTAT_PASSED,
		"1 active + 1 non-voting spec: non-voting spec disregarded, passes 1/1");

	/* 0 active + 2 spectators: strict >50% of spectators => need 2/2 */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].is_spec = 1; voters[0].choice = KP_VOTE_YES;
	voters[1].connected = 1; voters[1].is_spec = 1; voters[1].choice = KP_VOTE_NONE;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.score == 1 && t.status == KP_VSTAT_ACTIVE,
		"2 spectators only: 1 Yes stays ACTIVE (need 2/2)");
	voters[1].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 2, &t);
	CHECK (t.needed == 2 && t.score == 2 && t.status == KP_VSTAT_PASSED,
		"2 spectators only: 2 Yes PASSES");

	/* 2 active + 2 non-voting/abstaining spectators: specs disregarded, pool=2 needed=2 */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].is_spec = 0; voters[0].choice = KP_VOTE_YES;
	voters[1].connected = 1; voters[1].is_spec = 0; voters[1].choice = KP_VOTE_NONE;
	voters[2].connected = 1; voters[2].is_spec = 1; voters[2].choice = KP_VOTE_NONE;
	voters[3].connected = 1; voters[3].is_spec = 1; voters[3].choice = KP_VOTE_ABSTAIN;
	KP_Vote_ComputeTally (voters, 4, &t);
	CHECK (t.needed == 2 && t.yes_count == 1 && t.score == 1 && t.unvoted_count == 1 && t.status == KP_VSTAT_ACTIVE,
		"2 active + 2 non-voting/abstaining specs: specs disregarded");

	/* 1 active player -> needed = 1, caller votes Yes -> passes immediately */
	memset (voters, 0, sizeof(voters));
	voters[0].connected = 1; voters[0].choice = KP_VOTE_YES;
	KP_Vote_ComputeTally (voters, 1, &t);
	CHECK (t.needed == 1 && t.score == 1 && t.status == KP_VSTAT_PASSED, "solo player passes immediately");

	/* Map filtering by BSP name OR map title (case-insensitive) */
	{
		kp_vote_map_t maps[4] = {
			{ "kpdm1", "The Alley", KP_MAPFLAG_DM },
			{ "team_rc", "Radio City", KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM },
			{ "ct_arcade", "Crazy Taxi Arcade", KP_MAPFLAG_SP },
			{ "dukeburger_b56", "Duke Burger", KP_MAPFLAG_DM }
		};
		int idx[4];
		int n;

		n = KP_Vote_FilterMaps (maps, 4, "", idx, 4);
		CHECK (n == 4, "empty filter returns all 4");
		n = KP_Vote_FilterMaps (maps, 4, "ALLEY", idx, 4);
		CHECK (n == 1 && idx[0] == 0, "title filter 'ALLEY' matches kpdm1");
		n = KP_Vote_FilterMaps (maps, 4, "team_", idx, 4);
		CHECK (n == 1 && idx[0] == 1, "bsp filter 'team_' matches team_rc");
		n = KP_Vote_FilterMaps (maps, 4, "burger", idx, 4);
		CHECK (n == 1 && idx[0] == 3, "substring filter matches dukeburger_b56");
		n = KP_Vote_FilterMaps (maps, 4, "zzz_nope", idx, 4);
		CHECK (n == 0, "non-matching filter returns 0");
	}

	/* BSP entity lump parser */
	{
		const char *lump =
			"{\n\"classname\" \"worldspawn\"\n\"message\" \"Radio City\\n\\nBagman\"\n}\n"
			"{\n\"classname\" \"trigger_once\"\n\"message\" \"Secret found!\"\n}\n"
			"{\n\"classname\" \"dm_safebag\"\n}\n"
			"{\n\"classname\" \"info_player_deathmatch\"\n}\n";
		char title[96];
		int flags = 0;

		KP_Vote_ParseEntLump (lump, (int)strlen (lump), title, sizeof(title), &flags);
		CHECK (strcmp (title, "Radio City - Bagman") == 0, "worldspawn title cleaned & not overwritten: '%s'", title);
		CHECK ((flags & KP_MAPFLAG_BAGMAN) && (flags & KP_MAPFLAG_DM) && !(flags & KP_MAPFLAG_SP),
			"gamemode flags parsed: %d", flags);
	}

	/* Legacy MonkeyMod print parser */
	{
		char desc[160];
		int y = 0, tot = 0;
		CHECK (KP_Vote_ParseLegacyPrint ("Joyeuse has requested a map change to team_rc. Please vote YES or NO\n",
			desc, sizeof(desc), &y, &tot) == KP_VLEG_START_MAP
			&& strcmp (desc, "Change map: team_rc") == 0, "legacy map vote start: '%s'", desc);
		CHECK (KP_Vote_ParseLegacyPrint ("4 out of 6 have voted YES\n",
			desc, sizeof(desc), &y, &tot) == KP_VLEG_PROGRESS && y == 4 && tot == 6, "legacy progress");
		CHECK (KP_Vote_ParseLegacyPrint ("The map change vote has passed\n",
			desc, sizeof(desc), &y, &tot) == KP_VLEG_PASSED, "legacy pass");
		CHECK (KP_Vote_ParseLegacyPrint ("The map change request has been voted down\n",
			desc, sizeof(desc), &y, &tot) == KP_VLEG_FAILED, "legacy fail");

		/* Coalesced multi-line kpded2 svc_print payloads (progress + terminal + bot-mode line) */
		{
			kp_vote_bot_print_t bp;
			const char *coalesced_pass =
				"2 out of 2 have voted YES\n"
				"The bot vote has passed (re-enabling bots)\n"
				"Bots have been re-enabled by vote\n";
			const char *coalesced_fail =
				"1 out of 3 have voted YES\n"
				"The map change request has been voted down\n";
			const char *coalesced_skill =
				"2 out of 2 have voted YES\n"
				"The bot vote has passed (bot skill 1.25)\n";
			const char *coalesced_chat_target =
				"3 out of 3 have voted YES\n"
				"The bot vote has passed (bot chat OFF)\n"
				"The bot vote has passed (target players = 8)\n";
			const char *coalesced_start_pass =
				"Joyeuse has called a vote to re-enable bots. Please vote YES or NO\n"
				"1 out of 1 have voted YES\n"
				"The bot vote has passed (re-enabling bots)\n"
				"Bots have been re-enabled by vote\n";
			const char *coalesced_reset =
				"2 out of 2 have voted YES\n"
				"The bot vote has passed (bot count reset to auto)\n"
				"All bots have been removed by vote\n";

			CHECK (KP_Vote_ParseLegacyPrint (coalesced_pass, desc, sizeof(desc), &y, &tot) == KP_VLEG_PASSED
				&& y == 2 && tot == 2,
				"coalesced progress+pass+botmode yields PASSED with tally 2/2 (got y=%d tot=%d)", y, tot);
			CHECK (KP_Vote_ParseBotPrint (coalesced_pass, &bp) == 1
				&& bp.has_mode == 1 && bp.mode == 0,
				"coalesced bot-mode line after pass updates bot_mode=0");

			CHECK (KP_Vote_ParseLegacyPrint (coalesced_fail, desc, sizeof(desc), &y, &tot) == KP_VLEG_FAILED
				&& y == 1 && tot == 3,
				"coalesced progress+fail yields FAILED with tally 1/3 (got y=%d tot=%d)", y, tot);

			CHECK (KP_Vote_ParseLegacyPrint (coalesced_skill, desc, sizeof(desc), &y, &tot) == KP_VLEG_PASSED
				&& y == 2 && tot == 2,
				"coalesced progress+skill pass yields PASSED");
			CHECK (KP_Vote_ParseBotPrint (coalesced_skill, &bp) == 1
				&& bp.has_skill == 1 && NearF (bp.skill, 1.25f, 0.001f),
				"coalesced bot skill line parsed as 1.25");

			CHECK (KP_Vote_ParseLegacyPrint (coalesced_chat_target, desc, sizeof(desc), &y, &tot) == KP_VLEG_PASSED,
				"coalesced chat+target pass yields PASSED");
			CHECK (KP_Vote_ParseBotPrint (coalesced_chat_target, &bp) == 1
				&& bp.has_chat == 1 && bp.chat == 0
				&& bp.has_target == 1 && bp.target_count == 8,
				"coalesced multi-line bot chat OFF + target players = 8 both parsed");

			CHECK (KP_Vote_ParseLegacyPrint (coalesced_start_pass, desc, sizeof(desc), &y, &tot) == KP_VLEG_PASSED
				&& strcmp (desc, "Re-enable bots") == 0 && y == 1 && tot == 1,
				"coalesced start+progress+pass preserves desc and yields PASSED: '%s'", desc);

			CHECK (KP_Vote_ParseBotPrint (coalesced_reset, &bp) == 1
				&& bp.has_target == 1 && bp.target_count == 0
				&& bp.has_mode == 1 && bp.mode == 1,
				"coalesced bot count reset + bots removed both parsed");

			/* Active vote expiry rules (including legacy JoyBots vote on a KPX server + 5s KPX safety grace) */
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, 100, 0, 1, 1) == 0,
				"legacy vote on KPX server does not expire while rem_ms > 0");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, 0, 0, 1, 1) == 1,
				"legacy vote on KPX server expires immediately at rem_ms == 0");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, 0, 1, 0, 1) == 1,
				"local sim vote expires at rem_ms == 0");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, 0, 0, 0, 0) == 1,
				"non-KPX server vote expires at rem_ms == 0");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, 0, 0, 0, 1) == 0,
				"authoritative KPX server vote waits at rem_ms == 0 for server vst");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, -4999, 0, 0, 1) == 0,
				"authoritative KPX server vote waits inside 5s grace window");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_ACTIVE, -5000, 0, 0, 1) == 1,
				"authoritative KPX server vote auto-expires at -5000ms grace timeout");
			CHECK (KP_Vote_ShouldExpireActive (KP_VSTAT_PASSED, -6000, 0, 1, 1) == 0,
				"non-active vote is not expired");
		}
	}

	/* Legacy MonkeyMod "cmd maplist" row parser & 4096 map cap */
	{
		char toks[4][KP_VOTE_BSP_LEN];
		int n;

		CHECK (KP_VOTE_MAX_MAPS >= 4096, "map cap supports large archives (>=4096)");
		n = KP_Vote_ParseLegacyMapLine ("   team_fucked_2018     team_japan2004\n", toks);
		CHECK (n == 2 && strcmp (toks[0], "team_fucked_2018") == 0 && strcmp (toks[1], "team_japan2004") == 0,
			"2-col MonkeyMod maplist row parsed: n=%d '%s' '%s'", n, toks[0], toks[1]);
		n = KP_Vote_ParseLegacyMapLine ("   team_fucked_2018.bsp\n", toks);
		CHECK (n == 1 && strcmp (toks[0], "team_fucked_2018") == 0, "1-col maplist row strips .bsp");
		n = KP_Vote_ParseLegacyMapLine ("Valid maps for this server:\n", toks);
		CHECK (n == 0, "non-indented header rejected");
		n = KP_Vote_ParseLegacyMapLine ("   Joyeuse: hello everyone how are you\n", toks);
		CHECK (n == 0, "chat/sentence line rejected");
	}

	/* Server-move address validation, sanitization, and live server filtering */
	{
		char clean[64];
		kp_vote_server_t srvs[3] = {
			{ "198.51.100.10:31510", "Boiler Room Bagman", "team_fucked_2018", "Bagman", 6, 16, 28 },
			{ "198.51.100.11:31510", "Oldschool DM EU", "kpdm1", "Deathmatch", 2, 12, 95 },
			{ "127.0.0.1:31522", "Boiler Room Target B", "team_rc", "Bagman", 0, 16, 4 }
		};
		int idx[4];
		int n;
		char too_long[72];

		memset (too_long, 'a', 55);
		memcpy (too_long + 55, ".example", 9); /* 63 chars > 60 */

		/* Valid addresses */
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510") == 1, "IPv4:port accepted");
		CHECK (KP_Vote_ServerAddrSafe ("198.51.100.10") == 1, "IPv4 without port accepted");
		CHECK (KP_Vote_ServerAddrSafe ("theboilerroom.party:31510") == 1, "hostname:port accepted");
		CHECK (KP_Vote_ServerAddrSafe ("localhost:31511") == 1, "localhost:port accepted");
		CHECK (KP_Vote_ServerAddrSafe ("a.b:1") == 1, "min port 1 accepted");
		CHECK (KP_Vote_ServerAddrSafe ("a.b:65535") == 1, "max port 65535 accepted");

		/* Injection & malformed addresses MUST be rejected */
		CHECK (KP_Vote_ServerAddrSafe (NULL) == 0, "NULL rejected");
		CHECK (KP_Vote_ServerAddrSafe ("") == 0, "empty rejected");
		CHECK (KP_Vote_ServerAddrSafe ("disconnect") == 0, "bare word rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510;quit") == 0, "semicolon injection rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510\nquit") == 0, "newline injection rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510 say hi") == 0, "space injection rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510\"x\"") == 0, "quote injection rejected");
		CHECK (KP_Vote_ServerAddrSafe ("$rcon_password.com:31510") == 0, "cvar expansion rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:0") == 0, "port 0 rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:65536") == 0, "port 65536 rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:abc") == 0, "non-numeric port rejected");
		CHECK (KP_Vote_ServerAddrSafe ("127.0.0.1:31510:1") == 0, "double colon rejected");
		CHECK (KP_Vote_ServerAddrSafe ("bad..host:31510") == 0, "double dot rejected");
		CHECK (KP_Vote_ServerAddrSafe ("-bad.host:31510") == 0, "leading hyphen rejected");
		CHECK (KP_Vote_ServerAddrSafe (too_long) == 0, ">60 char address rejected");

		/* Display text sanitization */
		KP_Vote_SanitizeText ("  Boiler; \"Room\"\n\t$DM|  1  ", clean, sizeof(clean));
		CHECK (strcmp (clean, "Boiler Room DM 1") == 0, "sanitized text: '%s'", clean);

		/* Server list filtering across name, map, gametype, address */
		n = KP_Vote_FilterServers (srvs, 3, "", idx, 4);
		CHECK (n == 3, "empty server filter returns all 3");
		n = KP_Vote_FilterServers (srvs, 3, "boiler", idx, 4);
		CHECK (n == 2 && idx[0] == 0 && idx[1] == 2, "name filter 'boiler' matches 2 servers");
		n = KP_Vote_FilterServers (srvs, 3, "kpdm1", idx, 4);
		CHECK (n == 1 && idx[0] == 1, "map filter 'kpdm1' matches server 1");
		n = KP_Vote_FilterServers (srvs, 3, "bagman", idx, 4);
		CHECK (n == 2 && idx[0] == 0 && idx[1] == 2, "gametype filter 'bagman' matches 2 servers");
		n = KP_Vote_FilterServers (srvs, 3, "31522", idx, 4);
		CHECK (n == 1 && idx[0] == 2, "address/port filter '31522' matches server 2");
		n = KP_Vote_FilterServers (srvs, 3, "nope_xyz", idx, 4);
		CHECK (n == 0, "non-matching server filter returns 0");
	}

	/* F4 vote menu cursor speed scales linearly with player's sensitivity cvar */
	{
		float s_low = KP_Vote_MouseSpeedScale (0.085f);
		float s_mid = KP_Vote_MouseSpeedScale (1.5f);
		float s_def = KP_Vote_MouseSpeedScale (3.0f);
		float s_hi  = KP_Vote_MouseSpeedScale (6.0f);
		float s_zero = KP_Vote_MouseSpeedScale (0.0f);
		float s_neg  = KP_Vote_MouseSpeedScale (-2.0f);
		float s_tiny = KP_Vote_MouseSpeedScale (0.0001f);
		float s_huge = KP_Vote_MouseSpeedScale (999.0f);

		CHECK (NearF (s_low, 0.085f * 0.25f, 0.0001f), "ultra-low high-DPI sensitivity (0.085) preserved: %f", s_low);
		CHECK (NearF (s_mid * 2.0f, s_def, 0.0001f), "doubling sensitivity doubles menu cursor speed");
		CHECK (NearF (s_def * 2.0f, s_hi, 0.0001f), "sensitivity 6.0 is 2x sensitivity 3.0");
		CHECK (NearF (s_zero, s_def, 0.0001f), "zero sensitivity falls back to default 3.0");
		CHECK (NearF (s_neg, s_def, 0.0001f), "negative sensitivity falls back to default 3.0");
		CHECK (NearF (s_tiny, 0.005f * 0.25f, 0.0001f), "sub-floor positive sensitivity clamps to 0.005");
		CHECK (NearF (s_huge, 100.0f * 0.25f, 0.0001f), "excessive sensitivity clamps to 100.0");
	}

	/* Vote countdown seconds and auto-slide-out after voting */
	{
		CHECK (KP_Vote_RemainingSeconds (30000, 0) == 30, "30000ms left = 30s");
		CHECK (KP_Vote_RemainingSeconds (30000, 1) == 30, "29999ms left rounds up to 30s");
		CHECK (KP_Vote_RemainingSeconds (30000, 1000) == 29, "29000ms left = 29s");
		CHECK (KP_Vote_RemainingSeconds (5001, 0) == 6, "5001ms left = 6s");
		CHECK (KP_Vote_RemainingSeconds (5000, 0) == 5, "5000ms left = 5s");
		CHECK (KP_Vote_RemainingSeconds (1, 0) == 1, "1ms left = 1s");
		CHECK (KP_Vote_RemainingSeconds (0, 500) == 0, "expired clamps to 0s");

		/* Active + unvoted stays visible */
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_NONE, 10000, 0, 0, 0, 2200) == 1,
			"active unvoted panel stays visible");
		/* Active + voted stays visible for brief cast_hold_ms confirmation, then slides out */
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_YES, 10500, 10000, 750, 0, 2200) == 1,
			"active voted panel stays visible during 750ms confirmation beat");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_YES, 10800, 10000, 750, 0, 2200) == 0,
			"active voted panel slides out after confirmation beat");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_NO, 10800, 10000, 750, 0, 2200) == 0,
			"active voted NO panel slides out");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_ABSTAIN, 10800, 10000, 750, 0, 2200) == 0,
			"active voted ABSTAIN panel slides out");
		/* Caller hold gives caller a brief view then slides out */
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_YES, 11000, 10000, 1600, 0, 2200) == 1,
			"caller panel visible during 1600ms hold");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_ACTIVE, KP_VOTE_YES, 11700, 10000, 1600, 0, 2200) == 0,
			"caller panel slides out after 1600ms hold");
		/* Vote finishes -> slides back IN for result banner, then slides out */
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_PASSED, KP_VOTE_YES, 21000, 10000, 750, 20000, 2200) == 1,
			"passed result slides panel back in");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_PASSED, KP_VOTE_YES, 22500, 10000, 750, 20000, 2200) == 0,
			"passed result slides back out after hold");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_FAILED, KP_VOTE_NO, 20500, 10000, 750, 20000, 2200) == 1,
			"failed result slides panel back in");
		CHECK (KP_Vote_HudWantVisible (KP_VSTAT_IDLE, KP_VOTE_NONE, 25000, 0, 0, 20000, 2200) == 0,
			"idle state stays hidden");
	}

	/* Multi-line legacy maplist capture + interleaved PRINT_HIGH resilience */
	{
		char maps[16][KP_VOTE_BSP_LEN];
		int state = 1;
		int saw_hdr = 0, saw_any = 0, consume = 0;
		int n;

		/* Chunk 1: header + multiple rows packed in one svc_print */
		n = KP_Vote_ParseLegacyMapChunk (
			"Valid maps for this server:\n"
			"   bm_marbles               curse_x_urb\n"
			"   easter_4shades           stigmabm1\n",
			&state, maps, 16, &saw_hdr, &saw_any, &consume);
		CHECK (state == 2 && saw_hdr == 1 && saw_any == 0 && consume == 1 && n == 4
			&& strcmp (maps[0], "bm_marbles") == 0 && strcmp (maps[3], "stigmabm1") == 0,
			"header+rows multi-line chunk parsed all 4 maps: n=%d state=%d", n, state);

		/* Interleaved live Bagman PRINT_HIGH deposit MUST NOT abort capture and MUST NOT be swallowed */
		n = KP_Vote_ParseLegacyMapChunk ("Joyeuse deposited $100\n",
			&state, maps, 16, &saw_hdr, &saw_any, &consume);
		CHECK (state == 2 && n == 0 && consume == 0,
			"interleaved deposit preserved capture state=%d consume=%d", state, consume);

		/* Chunk 2: remaining rows including team_fucked_2018 still captured cleanly */
		n = KP_Vote_ParseLegacyMapChunk (
			"   team_fucked_2018         team_waste_beta1\n"
			"   team_japan\n",
			&state, maps, 16, &saw_hdr, &saw_any, &consume);
		CHECK (state == 2 && consume == 1 && n == 3
			&& strcmp (maps[0], "team_fucked_2018") == 0
			&& strcmp (maps[1], "team_waste_beta1") == 0
			&& strcmp (maps[2], "team_japan") == 0,
			"chunk 2 after interleaved deposit captured team_fucked_2018: n=%d", n);

		/* Any-map server reply */
		state = 1;
		n = KP_Vote_ParseLegacyMapChunk ("Any map on this server may be loaded\n",
			&state, maps, 16, &saw_hdr, &saw_any, &consume);
		CHECK (saw_any == 1 && n == 0, "anymap reply detected");
	}

	/* Legacy vote caller detection + F1 key unlock once voted */
	{
		CHECK (KP_Vote_IsLegacyCaller ("Joyeuse has requested a map change to team_fucked_2018. Please vote YES or NO\n", "Joyeuse") == 1,
			"caller matched on changemap");
		CHECK (KP_Vote_IsLegacyCaller ("Joyeuse has called a vote to remove all bots. Please vote YES or NO\n", "joyeuse") == 1,
			"caller matched case-insensitively on nobots");
		CHECK (KP_Vote_IsLegacyCaller ("Joyeuse has called a vote to set bots to level teams only. Please vote YES or NO\n", "Joyeuse") == 1,
			"caller matched on levelbots");
		{
			char ldesc[KP_VOTE_DESC_LEN];
			CHECK (KP_Vote_ParseLegacyPrint ("Joyeuse has called a vote to set bots to level teams only. Please vote YES or NO\n", ldesc, sizeof(ldesc), NULL, NULL) == KP_VLEG_START_MAP
				&& strcmp (ldesc, "Bots: Level Teams") == 0,
				"levelbots vote start parsed: '%s'", ldesc);
			CHECK (KP_Vote_ParseLegacyPrint ("Bots set to level teams only by vote (until all humans leave)\n", ldesc, sizeof(ldesc), NULL, NULL) == KP_VLEG_PASSED,
				"levelbots vote passed parsed");
		}
		CHECK (KP_Vote_IsLegacyCaller ("TainT has requested a map change to team_fucked_2018. Please vote YES or NO\n", "Joyeuse") == 0,
			"other player not matched as caller");
		CHECK (KP_Vote_IsLegacyCaller ("Joyeuse2 has requested a map change to team_fucked_2018. Please vote YES or NO\n", "Joyeuse") == 0,
			"prefix collision not matched as caller");

		CHECK (KP_Vote_ShouldInterceptVoteKey (KP_VSTAT_ACTIVE, KP_VOTE_NONE) == 1,
			"F1/F2/F3 intercepted while active and unvoted");
		CHECK (KP_Vote_ShouldInterceptVoteKey (KP_VSTAT_ACTIVE, KP_VOTE_YES) == 0,
			"F1 unlocked immediately after voting YES");
		CHECK (KP_Vote_ShouldInterceptVoteKey (KP_VSTAT_ACTIVE, KP_VOTE_NO) == 0,
			"F1 unlocked immediately after voting NO");
		CHECK (KP_Vote_ShouldInterceptVoteKey (KP_VSTAT_ACTIVE, KP_VOTE_ABSTAIN) == 0,
			"F1 unlocked immediately after abstaining");
		CHECK (KP_Vote_ShouldInterceptVoteKey (KP_VSTAT_PASSED, KP_VOTE_NONE) == 0,
			"F1 unlocked once vote ended");
	}

	/* General server-setting voting security guard (KP_Vote_IsSafeServerCvar) */
	{
		/* Safe gameplay & JoyBots settings MUST be accepted */
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "20") == 1, "timelimit accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("cashlimit", "4000") == 1, "cashlimit accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("fraglimit", "50") == 1, "fraglimit accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("dmflags", "16") == 1, "dmflags accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_gravity", "600") == 1, "sv_gravity accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_reload_cancel", "1") == 1, "sv_reload_cancel accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("g_weapon_cancel", "1") == 1, "g_weapon_cancel accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_easy_ladders", "1") == 1, "sv_easy_ladders accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_stealth_doors", "1") == 1, "sv_stealth_doors accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_pull_doors", "1") == 1, "sv_pull_doors accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_auto_balance", "1") == 1, "sv_auto_balance accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("dm_realmode", "1") == 1, "dm_realmode accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("dm_props", "0") == 1, "dm_props accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_skill", "3") == 1, "jb_skill accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_botchat", "0") == 1, "jb_botchat accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_botskill", "2") == 1, "jb_botskill accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_killer_armor", "1") == 1, "sv_killer_armor accepted");
		CHECK (KP_Vote_IsSafeServerCvar ("crash_vip_escape", "1") == 1, "crash_vip_escape accepted");

		/* Sensitive, dangerous, path, network, engine & admin cvars MUST be blocked */
		CHECK (KP_Vote_IsSafeServerCvar ("rcon_password", "hacked") == 0, "rcon_password blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("password", "secret") == 0, "password blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("admin_code", "1234") == 0, "admin_code blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("gamedir", "evil") == 0, "gamedir blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("game", "evil") == 0, "game blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("port", "31599") == 0, "port blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("hostname", "pwned") == 0, "hostname blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_cheats", "1") == 0, "sv_cheats blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("cheats", "1") == 0, "cheats blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("dedicated", "0") == 0, "dedicated blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("maxclients", "64") == 0, "maxclients blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("logfile", "2") == 0, "logfile blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_maplist", "evil.txt") == 0, "sv_maplist blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("allow_download", "0") == 0, "allow_download blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("kp_writedir", "C:/evil") == 0, "kp_writedir blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_postbeginmapcmd", "quit") == 0, "sv_postbeginmapcmd blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_allow_vote", "0") == 0, "sv_allow_vote blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("sv_autorecord", "0") == 0, "sv_autorecord blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_debug_menu", "1") == 0, "jb_debug_menu blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_test", "1") == 0, "jb_test blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_log_file", "x") == 0, "jb_log_file blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("jb_admin_pass", "x") == 0, "jb_admin_pass blocked");

		/* Injection & malformed inputs MUST be blocked */
		CHECK (KP_Vote_IsSafeServerCvar (NULL, "1") == 0, "NULL cvar blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", NULL) == 0, "NULL val blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("", "1") == 0, "empty cvar blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "") == 0, "empty val blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit;quit", "1") == 0, "semicolon in cvar blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "20; quit") == 0, "semicolon injection in val blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "20\nquit") == 0, "newline injection in val blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "\"20\"") == 0, "quote injection in val blocked");
		CHECK (KP_Vote_IsSafeServerCvar ("timelimit", "$rcon_password") == 0, "macro expansion in val blocked");

		/* Every Crash / Bagman / DM / MonkeyMod / Mapping voteable gameplay setting MUST pass allowlist,
		 * while dangerous kick/ban/key/admin/download cvars stay blocked */
		{
			const char *voteable_cvars[] = {
				"map_timelimit", "timelimit", "cashlimit", "fraglimit", "sv_gravity",
				"sv_auto_balance", "sv_reload_cancel", "g_weapon_cancel",
				"crash_sniper_hs", "crash_kick", "crash_pointblank_2x", "crash_melee_50", "crash_backstab",
				"crash_quick_nade", "crash_fast_equip",
				"crash_nade_sync", "crash_easy_bomb", "crash_bomb_retract",
				"crash_team_outline", "crash_extra_models", "crash_fix_corpses",
				"crash_radar_teammates", "crash_weap_order", "crash_round_hold",
				"jb_crash_bot_vip", "jb_crash_bot_bomb",
				"bm_cash_transfer", "bm_cash_models", "bm_team_grenades", "bm_cash_particles",
				"bm_bag_return_near", "bm_bag_return_auto", "bm_team_softcoll",
				"sv_team_outline", "sv_easy_ladders", "sv_stealth_doors", "sv_pull_doors",
				"sv_no_weapon_rng", "sv_melee_balance", "sv_melee_cone", "sv_flame_hit",
				"sv_activate_range", "sv_item_timers", "sv_killer_armor", "sv_killer_health",
				"sv_fall_impact", "sv_magmod_drop_invuln", "sv_persist_pistol_mods",
				"sv_respawn_time", "sv_respawn_armor", "sv_respawn_health",
				"sv_respawn_mods", "sv_respawn_weapons", "sv_respawn_ammo", "sv_respawn_powerups",
				"sv_dm_spawn_fix", "sv_antilag", "antilag", "props", "bonus", "no_zoom",
				"dm_realmode", "dm_props", "anti_spawncamp", "dm_ragdoll_corpses", "dm_gore",
				"dm_lightramp", "dm_cast_bum", "dm_jumppad_lock", "dm_modern_entities", "dm_cast",
				"sv_allow_dm_entities", "sv_dm_cutscenes",
				"g_props_model", "g_entity_scale", "g_unrestricted_keys", "g_rat_no_damage"
			};
			int vi;
			for (vi = 0; vi < (int)(sizeof(voteable_cvars) / sizeof(voteable_cvars[0])); vi++)
				CHECK (KP_Vote_IsSafeServerCvar (voteable_cvars[vi], "1") == 1,
					"voteable server setting allowed: %s", voteable_cvars[vi]);
			CHECK (KP_Vote_IsSafeServerCvar ("sv_respawn_armor", "-1") == 1
				&& KP_Vote_IsSafeServerCvar ("sv_respawn_time", "1.5") == 1
				&& KP_Vote_IsSafeServerCvar ("dm_realmode", "2") == 1,
				"numeric / negative / decimal voteable values allowed");
			CHECK (KP_Vote_IsSafeServerCvar ("crash_pointblank_2x", "0") == 1
				&& KP_Vote_IsSafeServerCvar ("crash_pointblank_2x", "2") == 1
				&& KP_Vote_IsSafeServerCvar ("crash_pointblank_2x", "off") == 1
				&& KP_Vote_IsSafeServerCvar ("crash_pointblank_2x", "shotgun") == 1
				&& KP_Vote_IsSafeServerCvar ("crash_pointblank_2x", "all") == 1,
				"crash_pointblank_2x accepts numeric and friendly values");
			CHECK (KP_Vote_IsSafeServerCvar ("kick_flamehack", "0") == 0, "kick_flamehack remains blocked");
			CHECK (KP_Vote_IsSafeServerCvar ("sv_kick_idle", "0") == 0, "sv_kick_idle remains blocked");
			CHECK (KP_Vote_IsSafeServerCvar ("sv_antiwallhack", "0") == 0, "sv_antiwallhack remains blocked");
			CHECK (KP_Vote_IsSafeServerCvar ("allow_download_paks", "0") == 0, "allow_download_paks remains blocked");
			CHECK (KP_Vote_IsSafeServerCvar ("sv_key", "1") == 0, "sv_key remains blocked by key rule");
			CHECK (KP_Vote_IsSafeServerCvar ("key_secret", "1") == 0, "key_secret remains blocked by key rule");
		}
	}

	/* General JoyBots legacy vote broadcast parsing */
	{
		char ldesc[KP_VOTE_DESC_LEN];
		CHECK (KP_Vote_ParseLegacyPrint ("Joyeuse has called a vote to set botskill to 3. Please vote YES or NO\n",
			ldesc, sizeof(ldesc), NULL, NULL) == KP_VLEG_START_MAP
			&& strcmp (ldesc, "Set botskill to 3") == 0,
			"JoyBots botskill vote broadcast parsed: '%s'", ldesc);
	}

	/* Admin/local-host/cheats F4 Bot Debug / Test wire command ("\x7fp vbotdbg <allowed> <mask_hex> <hud_on>") */
	{
		int allowed = -1, hud = -1;
		unsigned int mask = 0;

		CHECK (KP_Vote_ParseBotDbgCmd ("\x7fp vbotdbg 1 0fff 1\n", &allowed, &mask, &hud) == 1
			&& allowed == 1 && mask == 0x0FFFu && hud == 1,
			"vbotdbg allowed=1 mask=0x0fff hud=1 parsed");
		CHECK (KP_Vote_ParseBotDbgCmd ("\x7fp vbotdbg 1 3FFF 0\n", &allowed, &mask, &hud) == 1
			&& allowed == 1 && mask == 0x3FFFu && hud == 0,
			"vbotdbg Crash Phase 2 mask=0x3fff hud=0 parsed");
		CHECK (KP_Vote_ParseBotDbgCmd ("\x7fp vbotdbg 0 0 0\n", &allowed, &mask, &hud) == 1
			&& allowed == 0 && mask == 0u && hud == 0,
			"vbotdbg allowed=0 revokes sandbox access");
		CHECK (KP_Vote_ParseBotDbgCmd ("\x7fp vbotdbg 2 0fff 1\n", &allowed, &mask, &hud) == 1
			&& allowed == 0,
			"vbotdbg strictly requires allowed==1");
		CHECK (KP_Vote_ParseBotDbgCmd ("\x7fp vbots 2\n", &allowed, &mask, &hud) == 0,
			"unrelated patch cmd ignored by vbotdbg parser");
		CHECK (KP_Vote_ParseBotDbgCmd ("vbotdbg 1 0fff 1\n", &allowed, &mask, &hud) == 0,
			"missing \\x7fp prefix rejected");
	}

	/* Toggle opposite helper */
	{
		CHECK (strcmp (KP_Vote_ToggleOppositeValue (1), "0") == 0, "toggle ON -> opposite 0");
		CHECK (strcmp (KP_Vote_ToggleOppositeValue (0), "1") == 0, "toggle OFF -> opposite 1");
		CHECK (strcmp (KP_Vote_ToggleOppositeValue (2), "0") == 0, "toggle non-zero -> opposite 0");
	}

	/* Numeric setting input validation */
	{
		int val = -1;
		CHECK (KP_Vote_ValidateNumericInput ("25", 1, 180, 1, &val) == 1 && val == 25, "valid timelimit 25");
		CHECK (KP_Vote_ValidateNumericInput (" 0 ", 1, 180, 1, &val) == 1 && val == 0, "valid timelimit 0 (unlimited)");
		CHECK (KP_Vote_ValidateNumericInput ("180", 1, 180, 1, &val) == 1 && val == 180, "valid max timelimit 180");
		CHECK (KP_Vote_ValidateNumericInput ("181", 1, 180, 1, &val) == 0, "timelimit 181 rejected");
		CHECK (KP_Vote_ValidateNumericInput ("800", 50, 2000, 0, &val) == 1 && val == 800, "valid gravity 800");
		CHECK (KP_Vote_ValidateNumericInput ("0", 50, 2000, 0, &val) == 0, "gravity 0 rejected when allow_zero=0");
		CHECK (KP_Vote_ValidateNumericInput ("49", 50, 2000, 0, &val) == 0, "gravity 49 rejected");
		CHECK (KP_Vote_ValidateNumericInput ("2001", 50, 2000, 0, &val) == 0, "gravity 2001 rejected");
		CHECK (KP_Vote_ValidateNumericInput ("0", 2, 24, 1, &val) == 1 && val == 0, "botcount 0 (auto) accepted");
		CHECK (KP_Vote_ValidateNumericInput ("1", 2, 24, 1, &val) == 0, "botcount 1 rejected");
		CHECK (KP_Vote_ValidateNumericInput ("6", 2, 24, 1, &val) == 1 && val == 6, "botcount 6 accepted");
		CHECK (KP_Vote_ValidateNumericInput ("", 0, 100, 1, &val) == 0, "empty input rejected");
		CHECK (KP_Vote_ValidateNumericInput ("-10", 0, 100, 1, &val) == 0, "negative rejected");
		CHECK (KP_Vote_ValidateNumericInput ("12a", 0, 100, 1, &val) == 0, "alphanumeric rejected");
		CHECK (KP_Vote_ValidateNumericInput ("12.5", 0, 100, 1, &val) == 0, "decimal rejected");
		CHECK (KP_Vote_ValidateNumericInput ("12345678", 0, 99999999, 1, &val) == 0, "overlong digits rejected");
	}

	/* Bot skill tier mapping (Soft / Easy / Medium / Hard / Real) & vbots parser */
	{
		int mode = -1, chat = -1, hs = 0, hc = 0;
		float skill = 0.0f;

		CHECK (KP_Vote_BotSkillTierFromFloat (0.65f) == 0
			&& strcmp (KP_Vote_BotSkillTierLabel (0), "Soft") == 0
			&& strcmp (KP_Vote_BotSkillTierArg (0), "soft") == 0, "0.65 -> Soft");
		CHECK (KP_Vote_BotSkillTierFromFloat (0.85f) == 1
			&& strcmp (KP_Vote_BotSkillTierLabel (1), "Easy") == 0
			&& strcmp (KP_Vote_BotSkillTierArg (1), "easy") == 0, "0.85 -> Easy");
		CHECK (KP_Vote_BotSkillTierFromFloat (1.00f) == 2
			&& strcmp (KP_Vote_BotSkillTierLabel (2), "Medium") == 0
			&& strcmp (KP_Vote_BotSkillTierArg (2), "medium") == 0, "1.00 -> Medium");
		CHECK (KP_Vote_BotSkillTierFromFloat (1.25f) == 3
			&& strcmp (KP_Vote_BotSkillTierLabel (3), "Hard") == 0
			&& strcmp (KP_Vote_BotSkillTierArg (3), "hard") == 0, "1.25 -> Hard");
		CHECK (KP_Vote_BotSkillTierFromFloat (1.50f) == 4
			&& strcmp (KP_Vote_BotSkillTierLabel (4), "Real") == 0
			&& strcmp (KP_Vote_BotSkillTierArg (4), "real") == 0, "1.50 -> Real");

		CHECK (KP_Vote_ParseBotStateCmd ("\x7fp vbots 2\n", &mode, &skill, &hs, &chat, &hc) == 1
			&& mode == 2 && hs == 0 && hc == 0, "legacy 1-arg vbots parsed");
		CHECK (KP_Vote_ParseBotStateCmd ("\x7fp vbots 0 1.25 0\n", &mode, &skill, &hs, &chat, &hc) == 1
			&& mode == 0 && hs == 1 && NearF (skill, 1.25f, 0.001f) && hc == 1 && chat == 0,
			"extended 3-arg vbots parsed");
		CHECK (KP_Vote_ParseBotStateCmd ("\x7fp vbotdbg 1 0fff 1\n", &mode, &skill, &hs, &chat, &hc) == 0,
			"unrelated command rejected by vbots parser");
	}

	/* Vote menu UI scale multiplier (menusize / hudsize / clamping) */
	{
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 0.0f, 10.0f, 1), 1.8f, 0.001f),
			"1080p hudsize 10 -> 1.8x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (2560, 1440, 0.0f, 10.0f, 1), 2.4f, 0.001f),
			"1440p hudsize 10 -> 2.4x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (3840, 2160, 0.0f, 10.0f, 1), 3.6f, 0.001f),
			"4K hudsize 10 -> 3.6x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 0.0f, 5.0f, 1), 1080.0f / 840.0f, 0.001f),
			"1080p hudsize 5 -> 1.286x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 0.0f, 0.0f, 1), 1.0f, 0.001f),
			"1080p hudsize 0 -> 1.0x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 0.0f, -1.0f, 1), 1.8f, 0.001f),
			"1080p classic hudsize -1 -> menu scale 1.8x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 2.0f, 5.0f, 1), 2.0f, 0.001f),
			"1080p explicit menusize 2.0 overrides hudsize");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 4.0f, 5.0f, 1), 2.25f, 0.001f),
			"1080p menusize 4.0 clamped to 2.25x (>=640x480)");
		CHECK (NearF (KP_Vote_ComputeMenuScale (640, 480, 2.0f, 10.0f, 1), 1.0f, 0.001f),
			"640x480 stays 1.0x");
		CHECK (NearF (KP_Vote_ComputeMenuScale (1920, 1080, 0.0f, 10.0f, 0), 1.0f, 0.001f),
			"legacy renderer without Set2DScale stays 1.0x");
	}

	/* Map voting Popular vs A-Z sort & server play-count batch parsing */
	{
		kp_vote_map_t mlist[5];
		int updated;

		memset (mlist, 0, sizeof(mlist));
		strcpy (mlist[0].bsp, "team_sr");          strcpy (mlist[0].title, "Skid Row");
		strcpy (mlist[1].bsp, "team_arabian");     strcpy (mlist[1].title, "Arabian Nights");
		strcpy (mlist[2].bsp, "team_rc");          strcpy (mlist[2].title, "Radio City");
		strcpy (mlist[3].bsp, "team_fucked_2018"); strcpy (mlist[3].title, "Team Fucked 2018");
		strcpy (mlist[4].bsp, "team_pv");          strcpy (mlist[4].title, "Poisonville");

		updated = KP_Vote_ApplyMapPlaysBatch (mlist, 5,
			"team_rc=42|TEAM_FUCKED_2018=42|team_sr=12|unknown_map=99|team_pv=7");
		CHECK (updated == 4, "vmp batch updates 4 known maps (case-insensitive, ignores unknown)");
		CHECK (mlist[2].plays == 42 && mlist[3].plays == 42 && mlist[0].plays == 12 && mlist[4].plays == 7 && mlist[1].plays == 0,
			"vmp batch assigns exact play counts");

		/* Popular mode: descending by plays, tie-break A-Z */
		KP_Vote_SortMaps (mlist, 5, 1);
		CHECK (strcmp (mlist[0].bsp, "team_fucked_2018") == 0, "popular #1: team_fucked_2018 (42, A-Z tie-break before team_rc)");
		CHECK (strcmp (mlist[1].bsp, "team_rc") == 0, "popular #2: team_rc (42)");
		CHECK (strcmp (mlist[2].bsp, "team_sr") == 0, "popular #3: team_sr (12)");
		CHECK (strcmp (mlist[3].bsp, "team_pv") == 0, "popular #4: team_pv (7)");
		CHECK (strcmp (mlist[4].bsp, "team_arabian") == 0, "popular #5: team_arabian (0)");

		/* A - Z mode: alphabetical A -> Z */
		KP_Vote_SortMaps (mlist, 5, KP_MAPSORT_ALPHA);
		CHECK (strcmp (mlist[0].bsp, "team_arabian") == 0, "A-Z #1: team_arabian");
		CHECK (strcmp (mlist[1].bsp, "team_fucked_2018") == 0, "A-Z #2: team_fucked_2018");
		CHECK (strcmp (mlist[2].bsp, "team_pv") == 0, "A-Z #3: team_pv");
		CHECK (strcmp (mlist[3].bsp, "team_rc") == 0, "A-Z #4: team_rc");
		CHECK (strcmp (mlist[4].bsp, "team_sr") == 0, "A-Z #5: team_sr");

		/* Extended vmp batch with ",mtime" timestamps + non-clobbering baseline plays + Date descending sort */
		{
			char dbuf[16];
			int u2 = KP_Vote_ApplyMapPlaysBatch (mlist, 5,
				"team_arabian=0,1793923200|team_pv=2,1709164800|team_sr=15,930700800|team_rc=50,1793923200");
			CHECK (u2 == 4, "vmp batch with ,mtime updates 4 maps");
			CHECK (mlist[0].plays == 0 && mlist[0].mtime == 1793923200u, "unplayed map gets server mtime");
			CHECK (mlist[2].plays == 7 && mlist[2].mtime == 1709164800u, "smaller old-server play count does not clobber existing plays");
			CHECK (mlist[3].plays == 50 && mlist[3].mtime == 1793923200u, "higher server play count updates plays and mtime");
			CHECK (mlist[4].plays == 15 && mlist[4].mtime == 930700800u, "stock map gets 1999 mtime and updated plays");

			/* Date sort descending: newest first, tie-break A-Z, unknown (0) last */
			KP_Vote_SortMaps (mlist, 5, KP_MAPSORT_DATE);
			CHECK (strcmp (mlist[0].bsp, "team_arabian") == 0, "Date #1: team_arabian (2026-11-06, A-Z before team_rc)");
			CHECK (strcmp (mlist[1].bsp, "team_rc") == 0, "Date #2: team_rc (2026-11-06)");
			CHECK (strcmp (mlist[2].bsp, "team_pv") == 0, "Date #3: team_pv (2024-02-29)");
			CHECK (strcmp (mlist[3].bsp, "team_sr") == 0, "Date #4: team_sr (1999-06-30)");
			CHECK (strcmp (mlist[4].bsp, "team_fucked_2018") == 0, "Date #5: team_fucked_2018 (mtime=0 last)");

			/* 3-way sort button cycle & labels */
			CHECK (strcmp (KP_Vote_MapSortLabel (KP_MAPSORT_ALPHA), "A - Z") == 0, "sort label ALPHA == A - Z");
			CHECK (strcmp (KP_Vote_MapSortLabel (KP_MAPSORT_POPULAR), "Popular") == 0, "sort label POPULAR == Popular");
			CHECK (strcmp (KP_Vote_MapSortLabel (KP_MAPSORT_DATE), "Date") == 0, "sort label DATE == Date");
			CHECK (KP_Vote_NextMapSortMode (KP_MAPSORT_ALPHA) == KP_MAPSORT_POPULAR, "next(ALPHA) == POPULAR");
			CHECK (KP_Vote_NextMapSortMode (KP_MAPSORT_POPULAR) == KP_MAPSORT_DATE, "next(POPULAR) == DATE");
			CHECK (KP_Vote_NextMapSortMode (KP_MAPSORT_DATE) == KP_MAPSORT_ALPHA, "next(DATE) == ALPHA");

			/* UTC YYYY-MM-DD formatter */
			KP_Vote_FormatMapDate (930700800u, dbuf, sizeof(dbuf));
			CHECK (strcmp (dbuf, "1999-06-30") == 0, "FormatMapDate(930700800) == 1999-06-30");
			KP_Vote_FormatMapDate (1709164800u, dbuf, sizeof(dbuf));
			CHECK (strcmp (dbuf, "2024-02-29") == 0, "FormatMapDate(1709164800) == 2024-02-29 (leap day)");
			KP_Vote_FormatMapDate (1793923200u, dbuf, sizeof(dbuf));
			CHECK (strcmp (dbuf, "2026-11-06") == 0, "FormatMapDate(1793923200) == 2026-11-06");
			KP_Vote_FormatMapDate (0u, dbuf, sizeof(dbuf));
			CHECK (dbuf[0] == 0, "FormatMapDate(0) == empty string");

			/* Future / bogus timestamp sanitization (impossible 2027/2099 dates rejected as 0) */
			{
				kp_vote_map_t flist[2];
				CHECK (KP_Vote_SanitizeMtime (1804012480u) == 0u, "future 2027-03-02 sanitized to 0");
				CHECK (KP_Vote_SanitizeMtime (4102444800u) == 0u, "future 2100-01-01 sanitized to 0");
				CHECK (KP_Vote_SanitizeMtime (100u) == 0u, "pre-1997 timestamp sanitized to 0");
				CHECK (KP_Vote_SanitizeMtime (1793923200u) == 1793923200u, "valid 2026-11-06 timestamp preserved");
				KP_Vote_FormatMapDate (1804012480u, dbuf, sizeof(dbuf));
				CHECK (dbuf[0] == 0, "FormatMapDate(future 2027) == empty string");

				memset (flist, 0, sizeof(flist));
				strcpy (flist[0].bsp, "team_fof2_beta_h");
				strcpy (flist[1].bsp, "team_valley_2026");
				KP_Vote_ApplyMapPlaysBatch (flist, 2, "team_fof2_beta_h=3,1804012480|team_valley_2026=1,1794009600");
				CHECK (flist[0].mtime == 0u && flist[1].mtime == 1794009600u,
					"vmp batch sanitizes future 2027 mtime to 0 while keeping valid 2026 date");
				flist[0].mtime = 1804012480u; /* even if injected directly, Date sort ignores future mtime */
				KP_Vote_SortMaps (flist, 2, KP_MAPSORT_DATE);
				CHECK (strcmp (flist[0].bsp, "team_valley_2026") == 0,
					"Date sort places valid 2026 map ahead of bogus future-dated map");
			}

			/* Demo-derived baseline map play counts (case-insensitive binary search) */
			CHECK (KP_Vote_BaselineMapPlays ("team_terra_firma_b12") >= 100, "baseline plays: team_terra_firma_b12");
			CHECK (KP_Vote_BaselineMapPlays ("TEAM_STACK") >= 90, "baseline plays: case-insensitive TEAM_STACK");
			CHECK (KP_Vote_BaselineMapPlays ("bom_dukeburger_b56") >= 50, "baseline plays: Crash bom_dukeburger_b56");
			CHECK (KP_Vote_BaselineMapPlays ("nonexistent_xyz_map_999") == 0, "baseline plays: unknown map == 0");
		}
	}

	/* Vote menu click debounce, Add Specific Bot filter, and JoyBots "has requested" legacy print */
	{
		kp_vote_bot_t blist[3];
		int bidx[3];
		int bn;
		char desc[KP_VOTE_DESC_LEN];
		int yes = 0, tot = 0;

		CHECK (KP_Vote_ShouldIgnoreClick (1000, 0, KP_VOTE_CLICK_DEBOUNCE_MS) == 0, "first click never debounced");
		CHECK (KP_Vote_ShouldIgnoreClick (1000, 1000, KP_VOTE_CLICK_DEBOUNCE_MS) == 1, "0ms double-click ignored");
		CHECK (KP_Vote_ShouldIgnoreClick (1249, 1000, KP_VOTE_CLICK_DEBOUNCE_MS) == 1, "249ms click ignored");
		CHECK (KP_Vote_ShouldIgnoreClick (1250, 1000, KP_VOTE_CLICK_DEBOUNCE_MS) == 0, "250ms click accepted");
		CHECK (KP_Vote_ShouldIgnoreClick (500, 1000, KP_VOTE_CLICK_DEBOUNCE_MS) == 0, "clock wrap does not stick");

		memset (blist, 0, sizeof(blist));
		strcpy (blist[0].slug, "socratez"); strcpy (blist[0].name, "socratez"); strcpy (blist[0].info, "Skill 1.43 (Manual)");
		strcpy (blist[1].slug, "joyeuse");  strcpy (blist[1].name, "Joyeuse");  strcpy (blist[1].info, "Skill 1.45");
		strcpy (blist[2].slug, "titan");    strcpy (blist[2].name, ")TPA(TITAN"); strcpy (blist[2].info, "Skill 1.30");

		bn = KP_Vote_FilterBots (blist, 3, "", bidx, 3);
		CHECK (bn == 3, "empty bot filter returns all 3");
		bn = KP_Vote_FilterBots (blist, 3, "soc", bidx, 3);
		CHECK (bn == 1 && bidx[0] == 0, "filter 'soc' matches socratez");
		bn = KP_Vote_FilterBots (blist, 3, "manual", bidx, 3);
		CHECK (bn == 1 && bidx[0] == 0, "filter 'manual' matches info tag");
		bn = KP_Vote_FilterBots (blist, 3, "tpa", bidx, 3);
		CHECK (bn == 1 && bidx[0] == 2, "filter 'tpa' matches clan-tagged display name");

		CHECK (KP_Vote_ParseLegacyPrint ("Joyeuse has requested adding bot +socratez. Please vote YES or NO\n",
			desc, sizeof(desc), &yes, &tot) == KP_VLEG_START_MAP
			&& strcmp (desc, "Adding bot +socratez") == 0,
			"JoyBots addbot request parsed cleanly: '%s'", desc);
		CHECK (KP_Vote_ParseLegacyPrint ("Joyeuse has requested bot skill 1.25. Please vote YES or NO\n",
			desc, sizeof(desc), &yes, &tot) == KP_VLEG_START_MAP
			&& strcmp (desc, "Bot skill 1.25") == 0,
			"JoyBots fractional skill request preserves decimal: '%s'", desc);
	}

	/* Auto-balance 3-mode helpers (0=Off, 1=Per Map [default], 2=Per Round) */
	{
		CHECK (KP_Vote_AutoBalModeFromInt (-2) == 0 && KP_Vote_AutoBalModeFromInt (0) == 0, "autobal <=0 maps to Off");
		CHECK (KP_Vote_AutoBalModeFromInt (1) == 1, "autobal 1 maps to Per Map");
		CHECK (KP_Vote_AutoBalModeFromInt (2) == 2 && KP_Vote_AutoBalModeFromInt (9) == 2, "autobal >=2 maps to Per Round");
		CHECK (strcmp (KP_Vote_AutoBalModeLabel (0), "Off") == 0, "autobal label 0 = Off");
		CHECK (strcmp (KP_Vote_AutoBalModeLabel (1), "Per Map") == 0, "autobal label 1 = Per Map");
		CHECK (strcmp (KP_Vote_AutoBalModeLabel (2), "Per Round") == 0, "autobal label 2 = Per Round");
		CHECK (strcmp (KP_Vote_AutoBalModeArg (0), "0") == 0
			&& strcmp (KP_Vote_AutoBalModeArg (1), "1") == 0
			&& strcmp (KP_Vote_AutoBalModeArg (2), "2") == 0, "autobal args 0/1/2");
		CHECK (KP_Vote_ParseAutoBalValue ("0") == 0 && KP_Vote_ParseAutoBalValue ("off") == 0, "parse Off");
		CHECK (KP_Vote_ParseAutoBalValue ("1") == 1 && KP_Vote_ParseAutoBalValue ("permap") == 1
			&& KP_Vote_ParseAutoBalValue ("map") == 1 && KP_Vote_ParseAutoBalValue ("per_map") == 1, "parse Per Map");
		CHECK (KP_Vote_ParseAutoBalValue ("2") == 2 && KP_Vote_ParseAutoBalValue ("perround") == 2
			&& KP_Vote_ParseAutoBalValue ("round") == 2 && KP_Vote_ParseAutoBalValue ("per_round") == 2, "parse Per Round");
		CHECK (KP_Vote_ParseAutoBalValue ("3") == -1 && KP_Vote_ParseAutoBalValue ("invalid") == -1
			&& KP_Vote_ParseAutoBalValue ("") == -1, "invalid autobal mode rejected");
	}

	/* Crash 2x point-blank damage 3-mode helpers (0=Off, 1=Shotgun [default], 2=All) */
	{
		CHECK (KP_Vote_PointBlankModeFromInt (-2) == 0 && KP_Vote_PointBlankModeFromInt (0) == 0, "pointblank <=0 maps to Off");
		CHECK (KP_Vote_PointBlankModeFromInt (1) == 1, "pointblank 1 maps to Shotgun");
		CHECK (KP_Vote_PointBlankModeFromInt (2) == 2 && KP_Vote_PointBlankModeFromInt (9) == 2, "pointblank >=2 maps to All");
		CHECK (strcmp (KP_Vote_PointBlankModeLabel (0), "Off") == 0, "pointblank label 0 = Off");
		CHECK (strcmp (KP_Vote_PointBlankModeLabel (1), "Shotgun") == 0, "pointblank label 1 = Shotgun");
		CHECK (strcmp (KP_Vote_PointBlankModeLabel (2), "All") == 0, "pointblank label 2 = All");
		CHECK (strcmp (KP_Vote_PointBlankModeArg (0), "0") == 0
			&& strcmp (KP_Vote_PointBlankModeArg (1), "1") == 0
			&& strcmp (KP_Vote_PointBlankModeArg (2), "2") == 0, "pointblank args 0/1/2");
		CHECK (KP_Vote_ParsePointBlankValue ("0") == 0 && KP_Vote_ParsePointBlankValue ("off") == 0
			&& KP_Vote_ParsePointBlankValue ("OFF") == 0, "parse pointblank Off");
		CHECK (KP_Vote_ParsePointBlankValue ("1") == 1 && KP_Vote_ParsePointBlankValue ("shotgun") == 1
			&& KP_Vote_ParsePointBlankValue ("Shotgun") == 1, "parse pointblank Shotgun");
		CHECK (KP_Vote_ParsePointBlankValue ("2") == 2 && KP_Vote_ParsePointBlankValue ("all") == 2
			&& KP_Vote_ParsePointBlankValue ("ALL") == 2, "parse pointblank All");
		CHECK (KP_Vote_ParsePointBlankValue ("3") == -1 && KP_Vote_ParsePointBlankValue ("melee") == -1
			&& KP_Vote_ParsePointBlankValue ("") == -1 && KP_Vote_ParsePointBlankValue (NULL) == -1,
			"invalid pointblank mode rejected");
	}

	/* Lower-left active vote HUD panel GUI scale (scales with hudsize/gui_scale to match chat text, clamped to viewport) */
	{
		float s0 = KP_Vote_ComputeHudPanelScale (1920, 1080, 1.0f, 236, 54, 1);
		float s5 = KP_Vote_ComputeHudPanelScale (1920, 1080, 1080.0f / 840.0f, 236, 54, 1);
		float s10 = KP_Vote_ComputeHudPanelScale (1920, 1080, 1.80f, 236, 54, 1);
		float s43 = KP_Vote_ComputeHudPanelScale (1024, 768, 768.0f / 600.0f, 236, 54, 1);
		float s1440 = KP_Vote_ComputeHudPanelScale (2560, 1440, 2.40f, 236, 54, 1);
		float sno = KP_Vote_ComputeHudPanelScale (1920, 1080, 1.80f, 236, 54, 0);

		CHECK (NearF (s0, 1.50f, 0.01f), "1080p hudsize 0 vote HUD scale: %f", s0);
		CHECK (s5 > s0 && s10 > s5, "vote HUD scale grows monotonically with hudsize: %f < %f < %f", s0, s5, s10);
		CHECK (NearF (s10, 2.70f, 0.01f), "1080p hudsize 10 vote HUD scale matches chat text: %f", s10);
		CHECK (NearF (s1440, 3.60f, 0.01f), "1440p hudsize 10 vote HUD scale matches 1440p chat: %f", s1440);
		CHECK (236.0f * s43 <= 1024.0f * 0.44f + 0.5f && 54.0f * s43 <= 768.0f * 0.22f + 0.5f,
			"4:3 1024x768 vote HUD panel clamped safely inside viewport: %f", s43);
		CHECK (NearF (sno, 1.0f, 0.001f), "no Set2DScale falls back to 1.0");
	}
	/* Server PRINT_CHAT connection-notice routing to system message feed */
	{
		CHECK (CL_IsServerConnectMessage ("Joyeuse connected\n") == 1, "plain connect routes to system feed");
		CHECK (CL_IsServerConnectMessage ("Joyeuse connected from United States\n") == 1, "country connect routes to system feed");
		CHECK (CL_IsServerConnectMessage ("Joyeuse (1.2.3.4) connected\n") == 1, "admin IP connect routes to system feed");
		CHECK (CL_IsServerConnectMessage ("Joyeuse (1.2.3.4) connected from Australia\n") == 1, "admin IP+country connect routes to system feed");
		CHECK (CL_IsServerConnectMessage ("+BLACKIC connected\n") == 1, "bot connect routes to system feed");
		CHECK (CL_IsServerConnectMessage (" :colonname connected\n") == 1, "ChatName space-padded leading-colon name still routes to system feed");
		CHECK (CL_IsServerConnectMessage ("MrDamage is connecting\n") == 1, "is connecting routes to system feed");
		CHECK (CL_IsServerConnectMessage ("MrDamage cancelled connecting\n") == 1, "cancelled connecting routes to system feed");
		CHECK (CL_IsServerConnectMessage ("MrDamage checked out\n") == 1, "checked out routes to system feed");
		CHECK (CL_IsServerConnectMessage ("MrDamage disconnected\n") == 1, "disconnected routes to system feed");
		CHECK (CL_IsServerConnectMessage ("MrDamage entered the game\n") == 1, "entered the game routes to system feed");

		/* Player chat / team chat / radio MUST NOT misclassify as system connect notices */
		CHECK (CL_IsServerConnectMessage (":Bob: Alice connected\n") == 0, "MonkeyMod say chat must stay in chat");
		CHECK (CL_IsServerConnectMessage ("Bob: Alice connected from Mars\n") == 0, "stock say chat must stay in chat");
		CHECK (CL_IsServerConnectMessage (">(Bob): Alice connected\n") == 0, "team chat must stay in chat");
		CHECK (CL_IsServerConnectMessage ("(+Trickle):RADIO: I see them\n") == 0, "radio line must stay in chat");
		CHECK (CL_IsServerConnectMessage ("> Joyeuse Dropped The Bomb!\n") == 0, "arrow status chat must stay in chat");
		CHECK (CL_IsServerConnectMessage ("connected\n") == 0, "bare keyword without name rejected");
		CHECK (CL_IsServerConnectMessage ("Joyeuse connected from \n") == 0, "empty country rejected");
	}

	/* Crash gamedir detection, BSP Crash entity flag parsing, and gamemode maplist filtering */
	{
		const char *bomb_lump =
			"{\n\"classname\" \"worldspawn\"\n\"message\" \"550 Hope\"\n}\n"
			"{\n\"classname\" \"info_crash_start\"\n}\n"
			"{\n\"classname\" \"info_gang_start\"\n}\n"
			"{\n\"classname\" \"trigger_bomb\"\n}\n";
		const char *vip_lump =
			"{\n\"classname\" \"worldspawn\"\n\"message\" \"No Mercy\"\n}\n"
			"{\n\"classname\" \"info_crash_start\"\n}\n"
			"{\n\"classname\" \"trigger_vip\"\n}\n";
		const char *crash_dm_lump =
			"{\n\"classname\" \"worldspawn\"\n\"message\" \"Iceworld\"\n}\n"
			"{\n\"classname\" \"info_crash_start\"\n}\n"
			"{\n\"classname\" \"info_gang_start\"\n}\n";
		const char *stray_lump =
			"{\n\"classname\" \"worldspawn\"\n\"message\" \"Bagman Stray\"\n}\n"
			"{\n\"classname\" \"dm_safebag\"\n}\n"
			"{\n\"classname\" \"info_crash_start\"\n}\n";
		char title[96];
		int flags = 0;

		KP_Vote_ParseEntLump (bomb_lump, (int)strlen (bomb_lump), title, sizeof(title), &flags);
		CHECK ((flags & KP_MAPFLAG_CRASH) != 0 && !(flags & KP_MAPFLAG_DM), "trigger_bomb sets KP_MAPFLAG_CRASH");
		KP_Vote_ParseEntLump (vip_lump, (int)strlen (vip_lump), title, sizeof(title), &flags);
		CHECK ((flags & KP_MAPFLAG_CRASH) != 0, "trigger_vip sets KP_MAPFLAG_CRASH");
		KP_Vote_ParseEntLump (crash_dm_lump, (int)strlen (crash_dm_lump), title, sizeof(title), &flags);
		CHECK ((flags & KP_MAPFLAG_CRASH) != 0, "info_crash_start + info_gang_start sets KP_MAPFLAG_CRASH");
		KP_Vote_ParseEntLump (stray_lump, (int)strlen (stray_lump), title, sizeof(title), &flags);
		CHECK ((flags & KP_MAPFLAG_BAGMAN) != 0 && !(flags & KP_MAPFLAG_CRASH),
			"stray single info_crash_start without gang_start/trigger does not mark Bagman map as Crash");

		CHECK (KP_Vote_IsCrashGamedir ("crash") == 1, "bare 'crash' detected");
		CHECK (KP_Vote_IsCrashGamedir ("./crash") == 1, "'./crash' detected");
		CHECK (KP_Vote_IsCrashGamedir ("C:\\Games\\kingpin2\\crash\\") == 1, "Windows crash path with trailing slash detected");
		CHECK (KP_Vote_IsCrashGamedir ("/opt/kp/crash_xmas") == 1, "crash_xmas variant detected");
		CHECK (KP_Vote_IsCrashGamedir ("./kpx_crash") == 1, "kpx_crash variant detected");
		CHECK (KP_Vote_IsCrashGamedir ("./main") == 0, "main is not crash");
		CHECK (KP_Vote_IsCrashGamedir ("./bagman") == 0, "bagman is not crash");
		CHECK (KP_Vote_IsCrashGamedir ("./notcrash") == 0, "notcrash is not crash");
		CHECK (KP_Vote_IsCrashGamedir ("") == 0, "empty gdir is not crash");

		/* Crash server: deathmatch=1, teamplay=4, gamedir="./crash" */
		{
			kp_vote_map_t m_hope     = { "bom_550hope",         "550 Hope",    KP_MAPFLAG_CRASH | KP_MAPFLAG_SP };
			kp_vote_map_t m_xmashope = { "xmas_bom_hope_b1",    "Xmas Hope",   KP_MAPFLAG_CRASH | KP_MAPFLAG_SP };
			kp_vote_map_t m_felicity = { "vip_felicity_ext_b6", "Felicity",    KP_MAPFLAG_CRASH | KP_MAPFLAG_DM };
			kp_vote_map_t m_office   = { "bom_office_cz_b13",   "Office",      KP_MAPFLAG_CRASH | KP_MAPFLAG_DM };
			kp_vote_map_t m_nomercy  = { "vip_no_mercy",        "No Mercy",    KP_MAPFLAG_CRASH | KP_MAPFLAG_SP };
			kp_vote_map_t m_prefix   = { "xmas_banmonorc_vip",  "Xmas VIP",    KP_MAPFLAG_SP };
			kp_vote_map_t m_duke     = { "dukeburger_crash_b1", "Duke Crash",  KP_MAPFLAG_CRASH };
			kp_vote_map_t m_3dmark   = { "3dmark_hw_b1",        "3DMark HW",   KP_MAPFLAG_DM | KP_MAPFLAG_BAGMAN };
			kp_vote_map_t m_kpdm1    = { "kpdm1",               "The Alley",   KP_MAPFLAG_DM };
			kp_vote_map_t m_teamc    = { "team_combat",         "Team Combat", KP_MAPFLAG_DM | KP_MAPFLAG_BAGMAN };
			kp_vote_map_t m_dmbom    = { "dm_bom_warehouse",    "DM Bom",      KP_MAPFLAG_DM };
			kp_vote_map_t m_teambom  = { "team_bomba",          "Team Bomba",  KP_MAPFLAG_DM | KP_MAPFLAG_BAGMAN };

			CHECK (KP_Vote_MapMatchesMode (&m_hope,     1, 4, "./crash") == 1, "Crash accepts bom_550hope");
			CHECK (KP_Vote_MapMatchesMode (&m_xmashope, 1, 4, "./crash") == 1, "Crash accepts xmas_bom_hope_b1");
			CHECK (KP_Vote_MapMatchesMode (&m_felicity, 1, 4, "./crash") == 1, "Crash accepts vip_felicity_ext_b6");
			CHECK (KP_Vote_MapMatchesMode (&m_office,   1, 4, "./crash") == 1, "Crash accepts bom_office_cz_b13");
			CHECK (KP_Vote_MapMatchesMode (&m_nomercy,  1, 4, "./crash") == 1, "Crash accepts vip_no_mercy");
			CHECK (KP_Vote_MapMatchesMode (&m_prefix,   1, 4, "./crash") == 1, "Crash accepts _vip prefix fallback");
			CHECK (KP_Vote_MapMatchesMode (&m_duke,     1, 4, "./crash") == 1, "Crash accepts entity-flagged dukeburger_crash_b1");

			CHECK (KP_Vote_MapMatchesMode (&m_3dmark,   1, 4, "./crash") == 0, "Crash rejects 3dmark_hw_b1");
			CHECK (KP_Vote_MapMatchesMode (&m_kpdm1,    1, 4, "./crash") == 0, "Crash rejects kpdm1");
			CHECK (KP_Vote_MapMatchesMode (&m_teamc,    1, 4, "./crash") == 0, "Crash rejects team_combat");
			CHECK (KP_Vote_MapMatchesMode (&m_dmbom,    1, 4, "./crash") == 0, "Crash rejects dm_bom_warehouse");
			CHECK (KP_Vote_MapMatchesMode (&m_teambom,  1, 4, "./crash") == 0, "Crash rejects team_bomba");

			/* Regular DM & Bagman modes unaffected */
			CHECK (KP_Vote_MapMatchesMode (&m_kpdm1,    1, 0, "./main") == 1, "DM accepts kpdm1");
			CHECK (KP_Vote_MapMatchesMode (&m_3dmark,   1, 0, "./main") == 1, "DM accepts 3dmark_hw_b1");
			CHECK (KP_Vote_MapMatchesMode (&m_hope,     1, 0, "./main") == 0, "DM rejects bom_550hope without DM spawns");
			CHECK (KP_Vote_MapMatchesMode (&m_teamc,    1, 1, "./main") == 1, "Bagman accepts team_combat");
			CHECK (KP_Vote_MapMatchesMode (&m_kpdm1,    1, 1, "./main") == 0, "Bagman rejects kpdm1");

			/* KPQ2 maps omitted on all non-kpq2 servers, allowed on kpq2* gamedirs */
			{
				kp_vote_map_t m_kpq2dm = { "kpq2dm1", "KPQ2 DM 1", KP_MAPFLAG_DM };
				kp_vote_map_t m_kpq2bm = { "kpq2-team_jf_beta", "KPQ2 Team JF", KP_MAPFLAG_DM | KP_MAPFLAG_BAGMAN };
				kp_vote_map_t m_kpq2hi = { "KPQ2DM8_HYPO", "KPQ2 DM 8", KP_MAPFLAG_DM };

				CHECK (KP_Vote_IsKpq2Gamedir ("kpq2") == 1, "bare kpq2 gamedir detected");
				CHECK (KP_Vote_IsKpq2Gamedir ("./kpq2v3") == 1, "./kpq2v3 gamedir detected");
				CHECK (KP_Vote_IsKpq2Gamedir ("C:\\kingpin\\kpq2v3\\") == 1, "Windows kpq2v3 path detected");
				CHECK (KP_Vote_IsKpq2Gamedir ("./main") == 0, "main is not kpq2");
				CHECK (KP_Vote_IsKpq2Gamedir ("./joybots_bm") == 0, "joybots_bm is not kpq2");
				CHECK (KP_Vote_IsKpq2Gamedir ("./ec") == 0, "ec is not kpq2");
				CHECK (KP_Vote_IsKpq2Gamedir ("./crash") == 0, "crash is not kpq2");

				CHECK (KP_Vote_IsKpq2Map ("kpq2dm1") == 1, "kpq2dm1 flagged as kpq2 map");
				CHECK (KP_Vote_IsKpq2Map ("kpq2-team_jf_beta") == 1, "kpq2-team_jf_beta flagged as kpq2 map");
				CHECK (KP_Vote_IsKpq2Map ("KPQ2DM8_HYPO") == 1, "KPQ2DM8_HYPO flagged as kpq2 map");
				CHECK (KP_Vote_IsKpq2Map ("team_jf") == 0, "team_jf is not a kpq2 map");
				CHECK (KP_Vote_IsKpq2Map ("kpdm1") == 0, "kpdm1 is not a kpq2 map");

				CHECK (KP_Vote_MapMatchesMode (&m_kpq2dm, 1, 0, "./main") == 0, "DM non-kpq2 rejects kpq2dm1");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2dm, 1, 0, "./joybots_dm") == 0, "joybots_dm rejects kpq2dm1");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2hi, 1, 0, "./main") == 0, "DM non-kpq2 rejects KPQ2DM8_HYPO");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2bm, 1, 1, "./joybots_bm") == 0, "joybots_bm rejects kpq2-team_jf_beta");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2bm, 1, 1, "./ec") == 0, "ec rejects kpq2-team_jf_beta");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2dm, 1, 4, "./crash") == 0, "crash rejects kpq2dm1");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2dm, 0, 0, "./main") == 0, "SP non-kpq2 rejects kpq2dm1");

				CHECK (KP_Vote_MapMatchesMode (&m_kpq2dm, 1, 0, "./kpq2v3") == 1, "kpq2v3 DM accepts kpq2dm1");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2hi, 1, 0, "./kpq2v3") == 1, "kpq2v3 DM accepts KPQ2DM8_HYPO");
				CHECK (KP_Vote_MapMatchesMode (&m_kpq2bm, 1, 1, "./kpq2v3") == 1, "kpq2v3 Bagman accepts kpq2-team_jf_beta");
			}

			/* Unified read-only map catalog, CRC32 maplist hash, disk cache CSV, and delta vmp override */
			{
				kp_vote_catalog_info_t c1, c2, c3;
				char csv_line[320], pbsp[KP_VOTE_BSP_LEN], ptitle[KP_VOTE_TITLE_LEN];
				unsigned int pfsize = 0u, pmtime = 0u;
				int pflags = 0;

				CHECK (KP_Vote_CatalogCount () >= 2500, "unified catalog contains local+VPS maps (>= 2500)");
				CHECK (KP_Vote_LookupCatalog ("kpdm1", &c1) == 1, "catalog lookup finds kpdm1");
				CHECK (c1.base_mtime == 930700800u, "kpdm1 canonical stock pak0 mtime is 1999-06-30");
				CHECK ((c1.flags & KP_MAPFLAG_DM) != 0, "kpdm1 has DM flag in catalog");
				CHECK (KP_Vote_LookupCatalog ("KPDM1", &c2) == 1 && strcmp (c1.title, c2.title) == 0,
					"catalog lookup is case-insensitive");
				CHECK (KP_Vote_LookupCatalog ("bom_dukeburger_b56", &c3) == 1, "catalog finds Crash map bom_dukeburger_b56");
				CHECK (c3.base_plays == 58 && c3.base_mtime > 0u, "catalog preserves demo baseline plays and date");
				CHECK (KP_Vote_LookupCatalog ("definitely_not_a_real_map_xyz", &c3) == 0, "unknown map returns 0");

				/* Disk cache CSV round-trip: plain title, comma+quote title, empty title, comments/headers skipped */
				CHECK (KP_Vote_FormatMapCacheLine ("bom_test", 123456u, 1700000000u, 8, "Plain Title", csv_line, sizeof(csv_line)) > 0,
					"format plain disk cache CSV line");
				CHECK (KP_Vote_ParseMapCacheLine (csv_line, pbsp, sizeof(pbsp), &pfsize, &pmtime, &pflags, ptitle, sizeof(ptitle)) == 1
					&& strcmp (pbsp, "bom_test") == 0 && pfsize == 123456u && pmtime == 1700000000u
					&& pflags == 8 && strcmp (ptitle, "Plain Title") == 0,
					"parse plain disk cache CSV line");

				CHECK (KP_Vote_FormatMapCacheLine ("dm_quote", 654321u, 1600000000u, 2, "Hell, \"High\" Water", csv_line, sizeof(csv_line)) > 0,
					"format quoted disk cache CSV line");
				CHECK (KP_Vote_ParseMapCacheLine (csv_line, pbsp, sizeof(pbsp), &pfsize, &pmtime, &pflags, ptitle, sizeof(ptitle)) == 1
					&& strcmp (pbsp, "dm_quote") == 0 && pfsize == 654321u && pmtime == 1600000000u
					&& pflags == 2 && strcmp (ptitle, "Hell, \"High\" Water") == 0,
					"parse quoted disk cache CSV line with comma and quotes");

				CHECK (KP_Vote_FormatMapCacheLine ("dm_notitle", 9999u, 930700800u, 2, "", csv_line, sizeof(csv_line)) > 0,
					"format empty-title disk cache CSV line");
				CHECK (KP_Vote_ParseMapCacheLine (csv_line, pbsp, sizeof(pbsp), &pfsize, &pmtime, &pflags, ptitle, sizeof(ptitle)) == 1
					&& strcmp (pbsp, "dm_notitle") == 0 && pfsize == 9999u && ptitle[0] == 0,
					"parse empty-title disk cache CSV line");
				CHECK (KP_Vote_ParseMapCacheLine ("bsp,filesize,mtime,flags,title\n", pbsp, sizeof(pbsp), &pfsize, &pmtime, &pflags, ptitle, sizeof(ptitle)) == 0,
					"CSV header line ignored");
				CHECK (KP_Vote_ParseMapCacheLine ("# comment line\n", pbsp, sizeof(pbsp), &pfsize, &pmtime, &pflags, ptitle, sizeof(ptitle)) == 0,
					"CSV comment line ignored");

				/* Maplist CRC32 hash sensitivity & determinism */
				{
					kp_vote_map_t ml_a[2] = {
						{ "kpdm1", "The Alley", KP_MAPFLAG_DM, 5, 930700800u },
						{ "team_rc", "Rival Club", KP_MAPFLAG_BAGMAN, 12, 1000000000u }
					};
					kp_vote_map_t ml_b[2];
					unsigned int ha, hb;

					memcpy (ml_b, ml_a, sizeof(ml_a));
					CHECK (KP_Vote_HashMapList (ml_a, 0) == 0u, "empty maplist hash is 0");
					ha = KP_Vote_HashMapList (ml_a, 2);
					hb = KP_Vote_HashMapList (ml_b, 2);
					CHECK (ha != 0u && ha == hb, "identical maplists produce identical non-zero CRC32");

					strcpy (ml_b[0].bsp, "KPDM1");
					CHECK (KP_Vote_HashMapList (ml_b, 2) == ha, "hash is case-insensitive on BSP name");

					ml_b[0].plays = 6;
					CHECK (KP_Vote_HashMapList (ml_b, 2) != ha, "hash changes when play count changes");
					ml_b[0].plays = 5;

					ml_b[1].mtime = 1000000001u;
					CHECK (KP_Vote_HashMapList (ml_b, 2) != ha, "hash changes when mtime changes");
					ml_b[1].mtime = 1000000000u;

					strcpy (ml_b[1].title, "Rival Club v2");
					CHECK (KP_Vote_HashMapList (ml_b, 2) != ha, "hash changes when title changes");

					/* Explicit ,0 mtime in vmp clears catalog base_mtime cleanly */
					CHECK (KP_Vote_ApplyMapPlaysBatch (ml_a, 2, "kpdm1=5,0") == 1 && ml_a[0].mtime == 0u,
						"vmp explicit ,0 clears prefilled catalog mtime");
				}
			}
		}
	}
}

static void Test_CrashHudFx (void)
{
	int disp = 0, ally = 0, enemy = 0;
	float frac = 0.0f, pop = 0.0f, pulse = 0.0f, p0 = 0.0f, p1 = 0.0f;

	/* Pre-round hold countdown math & instant zero teardown */
	CHECK (CL_CrashHold_Eval (3000, 3000, 0, &disp, &frac, &pop) == 1
		&& disp == 3 && frac > 0.99f && pop > 0.95f,
		"3000ms hold start: disp=%d frac=%.3f pop=%.3f", disp, frac, pop);
	CHECK (CL_CrashHold_Eval (3000, 3000, 1000, &disp, &frac, &pop) == 1
		&& disp == 2 && frac > 0.65f && frac < 0.68f,
		"3000ms hold at 1s: disp=%d frac=%.3f", disp, frac);
	CHECK (CL_CrashHold_Eval (3000, 3000, 2500, &disp, &frac, &pop) == 1
		&& disp == 1 && frac > 0.15f && frac < 0.18f && pop == 0.0f,
		"3000ms hold at 2.5s: disp=%d frac=%.3f pop=%.3f", disp, frac, pop);
	CHECK (CL_CrashHold_Eval (3000, 3000, 3000, &disp, &frac, &pop) == 0,
		"hold clears cleanly at exact expiry (3000ms)");
	CHECK (CL_CrashHold_Eval (3000, 3000, 3050, &disp, &frac, &pop) == 0,
		"hold clears cleanly past expiry");
	CHECK (CL_CrashHold_Eval (0, 3000, 0, &disp, &frac, &pop) == 0,
		"zero rem_ms clears immediately");
	CHECK (CL_CrashHold_Eval (1000, 1000, 200, &disp, &frac, &pop) == 1
		&& disp == 1 && frac > 0.79f && frac < 0.81f,
		"1s hold (crash_round_hold 0) works cleanly");

	/* Last-player-alive fast pulsing glow eligibility & teardown */
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 1, 1, 3, 0, 0, 83, &p0) == 1 && p0 > 0.95f,
		"active when alive on Crash Squad (1 v 3) at 3Hz peak (t=83ms): %.3f", p0);
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 1, 1, 3, 0, 0, 250, &p1) == 1 && p1 < 0.05f,
		"3Hz trough at t=250ms smoothly fades down: %.3f", p1);
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 2, 1, 0, 1, 0, 83, &pulse) == 1,
		"active when 1 v 0 with bomb planted (still contested)");
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 2, 1, 0, 0, 0, 83, &pulse) == 0,
		"inactive when 1 v 0 and no bomb planted (empty/prematch)");
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 1, 2, 3, 0, 0, 83, &pulse) == 0,
		"inactive when team alive count > 1 (2 v 3)");
	CHECK (CL_CrashLastAlive_Eval (1, 1, 0, 1, 1, 3, 0, 0, 83, &pulse) == 0,
		"inactive when dead or spectating/PM_FREEZE");
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 0, 1, 3, 0, 0, 83, &pulse) == 0,
		"inactive when unassigned/spectator team=0");
	CHECK (CL_CrashLastAlive_Eval (1, 1, 1, 1, 1, 3, 0, 1, 83, &pulse) == 0,
		"inactive immediately on round over");
	CHECK (CL_CrashLastAlive_Eval (0, 1, 1, 1, 1, 3, 0, 0, 83, &pulse) == 0,
		"inactive outside Crash mode");
	CHECK (CL_CrashLastAlive_Eval (1, 0, 1, 1, 1, 3, 0, 0, 83, &pulse) == 0,
		"inactive when feature disabled (Vanilla/Patched)");

	/* Legacy Crash dmstr parser */
	CHECK (CL_CrashParseLegacyAlivePair ("1 v 4", &ally, &enemy) == 1 && ally == 1 && enemy == 4,
		"parses legacy '1 v 4'");
	CHECK (CL_CrashParseLegacyAlivePair ("12 v 10", &ally, &enemy) == 1 && ally == 12 && enemy == 10,
		"parses two-digit '12 v 10'");
	CHECK (CL_CrashParseLegacyAlivePair ("Press Z to use the scope", &ally, &enemy) == 0,
		"rejects unrelated Crash dmstr text");
	CHECK (CL_CrashParseLegacyAlivePair ("1 v 4 extra", &ally, &enemy) == 0,
		"rejects trailing text");

	/* Crash radar visibility in alive, dead/free-cam spec, chasecam, and endgame intermission */
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_TEAM1 | CL_CRADAR_FLAG_COUNTS, 0) == 1,
		"radar draws for alive player");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_SPECTATOR | CL_CRADAR_FLAG_COUNTS, 0) == 1,
		"radar draws for neutral team-0 free-cam spectator (PM_SPECTATOR)");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 1, 1,
		CL_CRADAR_FLAG_TEAM2 | CL_CRADAR_FLAG_SPECTATOR | CL_CRADAR_FLAG_CHASING | CL_CRADAR_FLAG_COUNTS, 0) == 1,
		"radar draws during chasecam PM_FREEZE (dead teammate or team-0 spec chasing)");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 1, 1,
		CL_CRADAR_FLAG_TEAM1 | CL_CRADAR_FLAG_COUNTS, 0) == 1,
		"radar draws during chasecam PM_FREEZE even against legacy server without CHASING flag");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 1, 0,
		CL_CRADAR_FLAG_TEAM1 | CL_CRADAR_FLAG_COUNTS, 0) == 0,
		"radar hides during endgame intermission PM_FREEZE (not chasing)");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 0, 1, 1,
		CL_CRADAR_FLAG_TEAM1 | CL_CRADAR_FLAG_SPECTATOR | CL_CRADAR_FLAG_CHASING, 1) == 0,
		"radar hides when endgame winner banner is active");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 100, 1500, 1, 1, 1, 0, 0,
		CL_CRADAR_FLAG_TEAM1, 0) == 0,
		"radar hides when STAT_HIDE_HUD is set");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 1, 1600, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_TEAM1, 0) == 0,
		"radar hides when cradar packet timed out (>1500ms)");
	CHECK (CL_CrashRadar_ShouldDraw (0, 1, 1, 100, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_TEAM1, 0) == 0,
		"radar hides when cl_crash_radar disabled");
	CHECK (CL_CrashRadar_ShouldDraw (1, 0, 1, 100, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_TEAM1, 0) == 0,
		"radar hides when kp_client_kpx_opts disabled");
	CHECK (CL_CrashRadar_ShouldDraw (1, 1, 0, 100, 1500, 1, 1, 0, 0, 0,
		CL_CRADAR_FLAG_TEAM1, 0) == 0,
		"radar hides when cleared (e.g. MOTD / cradar off)");
}

static void Test_BotIconDetection (void)
{
	static const char *const bots[] = {
		"+[OG]KORE",
		"+Corpus_Cal",
		"+)TPA(TITAN",
		"+Killa",
		"+ThunderGoose",
		"+j0rpi",
		"+LongClanBotName123"
	};
	const int nb = (int)(sizeof(bots) / sizeof(bots[0]));

	/* CL_BotIsPlayerName basic checks */
	CHECK (CL_BotIsPlayerName ("+Killa") == 1, "standard +Bot name");
	CHECK (CL_BotIsPlayerName ("+[OG]KORE") == 1, "clan-tag +[OG]KORE bot name");
	CHECK (CL_BotIsPlayerName ("+)TPA(TITAN") == 1, "paren-clan +)TPA(TITAN bot name");
	CHECK (CL_BotIsPlayerName ("+") == 0, "bare '+' is not a bot name");
	CHECK (CL_BotIsPlayerName ("+ ") == 0, "'+ ' is not a bot name");
	CHECK (CL_BotIsPlayerName ("SaintRat") == 0, "human name is not a bot");
	CHECK (CL_BotIsPlayerName (NULL) == 0, "NULL is not a bot");

	/* Alive bot chat, radio, killfeed, autobalance, chase HUD, scoreboard truncation */
	{
		const char *s1 = "+[OG]KORE: nice shot";
		const char *s2 = ":+Corpus_Cal: gg";
		const char *s3 = "(+Killa):RADIO: Hold this ground";
		const char *s4 = "(+[OG]KORE):RADIO: Let's go";
		const char *s5 = "+ThunderGoose's head blown smoove off by Joyeuse";
		const char *s6 = "Joyeuse was fatally wounded by +)TPA(TITAN's Colt m4a1 Carbine";
		const char *s7 = "Auto-balance: moved +j0rpi to Crash Squad";
		const char *s8 = "chasing +)TPA(TITAN in eyecam mode";
		const char *s9 = "+LongClanBotN  10   2   150";
		const char *s10 = "+LongClanBot  10";

		CHECK (CL_BotIsPlusInText (s1, 0, (int)strlen (s1), bots, nb) == 1, "alive chat +[OG]KORE");
		CHECK (CL_BotIsPlusInText (s2, 1, (int)strlen (s2), bots, nb) == 1, "raw colon chat :+Corpus_Cal");
		CHECK (CL_BotIsPlusInText (s3, 1, (int)strlen (s3), bots, nb) == 1, "radio (+Killa):RADIO:");
		CHECK (CL_BotIsPlusInText (s4, 1, (int)strlen (s4), bots, nb) == 1, "clan radio (+[OG]KORE):RADIO:");
		CHECK (CL_BotIsPlusInText (s5, 0, (int)strlen (s5), bots, nb) == 1, "killfeed victim +ThunderGoose's");
		CHECK (CL_BotIsPlusInText (s6, 31, (int)strlen (s6), bots, nb) == 1, "killfeed killer +)TPA(TITAN's");
		CHECK (CL_BotIsPlusInText (s7, 20, (int)strlen (s7), bots, nb) == 1, "server feed +j0rpi");
		CHECK (CL_BotIsPlusInText (s8, 8, (int)strlen (s8), bots, nb) == 1, "chase HUD +)TPA(TITAN");
		CHECK (CL_BotIsPlusInText (s9, 0, (int)strlen (s9), bots, nb) == 1, "13-char scoreboard truncation");
		CHECK (CL_BotIsPlusInText (s10, 0, (int)strlen (s10), bots, nb) == 1, "12-char scoreboard truncation");
	}

	/* Dead bot / team / spec tag prefixes (exact demo lines + variants) */
	{
		const char *d1 = "(dead)+[OG]KORE: omg";
		const char *d2 = ":(dead)+[OG]KORE: omg";
		const char *d3 = ":(dead)+Corpus_Cal: gg";
		const char *d4 = "(dead)+Corpus_Cal: gg";
		const char *d5 = ":(dead)+)TPA(TITAN: lol cleo";
		const char *d6 = "(dead)+)TPA(TITAN: bs cleo";
		const char *d7 = "(TEAM)+Killa: push A";
		const char *d8 = "[dead]+Killa: gg";
		const char *d9 = ":(SPEC)+[OG]KORE: nice";
		const char *d10 = "+(dead)Killa: gg";
		const char *d11 = ":(dead) +Killa: spaced";
		char hi_buf[64];
		int k, hi_len;

		CHECK (CL_BotIsPlusInText (d1, 6, (int)strlen (d1), bots, nb) == 1, "(dead)+[OG]KORE: omg");
		CHECK (CL_BotIsPlusInText (d2, 7, (int)strlen (d2), bots, nb) == 1, ":(dead)+[OG]KORE: omg");
		CHECK (CL_BotIsPlusInText (d3, 7, (int)strlen (d3), bots, nb) == 1, ":(dead)+Corpus_Cal: gg");
		CHECK (CL_BotIsPlusInText (d4, 6, (int)strlen (d4), bots, nb) == 1, "(dead)+Corpus_Cal: gg");
		CHECK (CL_BotIsPlusInText (d5, 7, (int)strlen (d5), bots, nb) == 1, ":(dead)+)TPA(TITAN: lol cleo");
		CHECK (CL_BotIsPlusInText (d6, 6, (int)strlen (d6), bots, nb) == 1, "(dead)+)TPA(TITAN: bs cleo");
		CHECK (CL_BotIsPlusInText (d7, 6, (int)strlen (d7), bots, nb) == 1, "(TEAM)+Killa: push A");
		CHECK (CL_BotIsPlusInText (d8, 6, (int)strlen (d8), bots, nb) == 1, "[dead]+Killa: gg");
		CHECK (CL_BotIsPlusInText (d9, 7, (int)strlen (d9), bots, nb) == 1, ":(SPEC)+[OG]KORE: nice");
		CHECK (CL_BotIsPlusInText (d10, 0, (int)strlen (d10), bots, nb) == 1, "+(dead)Killa: gg");
		CHECK (CL_BotIsPlusInText (d11, 8, (int)strlen (d11), bots, nb) == 1, ":(dead) +Killa: spaced");

		/* High-bit chat encoding (con.text sets bit 7 on chat lines) */
		hi_len = (int)strlen (d5);
		for (k = 0; k < hi_len; k++)
			hi_buf[k] = (char)((unsigned char)d5[k] | 0x80u);
		hi_buf[hi_len] = 0;
		CHECK (CL_BotIsPlusInText (hi_buf, 7, hi_len, bots, nb) == 1,
			"high-bit encoded :(dead)+)TPA(TITAN: lol cleo");
	}

	/* Non-bot '+' and math strings MUST NEVER false-positive */
	{
		const char *n1 = "1+1";
		const char *n2 = "a+b";
		const char *n3 = "(1+2)+3";
		const char *n4 = "(1+2)+Killa";
		const char *n5 = "(a+b)+Killa";
		const char *n6 = "C++";
		const char *n7 = "foo+Killa";
		const char *n8 = "2+Killa";
		const char *n9 = ":(dead)+NotABot: hi";
		const char *n10 = "+100 health";
		const char *n11 = "(x=1)+Killa";
		const char *n12 = "()+Killa";
		const char *n13 = "unmatched)+Killa";

		CHECK (CL_BotIsPlusInText (n1, 1, (int)strlen (n1), bots, nb) == 0, "reject 1+1");
		CHECK (CL_BotIsPlusInText (n2, 1, (int)strlen (n2), bots, nb) == 0, "reject a+b");
		CHECK (CL_BotIsPlusInText (n3, 2, (int)strlen (n3), bots, nb) == 0
			&& CL_BotIsPlusInText (n3, 5, (int)strlen (n3), bots, nb) == 0, "reject (1+2)+3");
		CHECK (CL_BotIsPlusInText (n4, 5, (int)strlen (n4), bots, nb) == 0, "reject math (1+2)+Killa");
		CHECK (CL_BotIsPlusInText (n5, 5, (int)strlen (n5), bots, nb) == 0, "reject math (a+b)+Killa");
		CHECK (CL_BotIsPlusInText (n6, 1, (int)strlen (n6), bots, nb) == 0
			&& CL_BotIsPlusInText (n6, 2, (int)strlen (n6), bots, nb) == 0, "reject C++");
		CHECK (CL_BotIsPlusInText (n7, 3, (int)strlen (n7), bots, nb) == 0, "reject mid-word foo+Killa");
		CHECK (CL_BotIsPlusInText (n8, 1, (int)strlen (n8), bots, nb) == 0, "reject 2+Killa");
		CHECK (CL_BotIsPlusInText (n9, 7, (int)strlen (n9), bots, nb) == 0, "reject unknown :(dead)+NotABot");
		CHECK (CL_BotIsPlusInText (n10, 0, (int)strlen (n10), bots, nb) == 0, "reject +100 health");
		CHECK (CL_BotIsPlusInText (n11, 5, (int)strlen (n11), bots, nb) == 0, "reject (x=1)+Killa");
		CHECK (CL_BotIsPlusInText (n12, 2, (int)strlen (n12), bots, nb) == 0, "reject empty ()+Killa");
		CHECK (CL_BotIsPlusInText (n13, 10, (int)strlen (n13), bots, nb) == 0, "reject unmatched)+Killa");
	}
}

static void Test_VoteKeyBinds (void)
{
	int vkeys[CL_VKEY_COUNT];
	int clear_reg = -1;
	char lbl[16];

	/* Command-to-slot mapping & situational flags */
	CHECK (CL_VoteKey_SlotFromCmd ("votemenu") == CL_VKEY_MENU, "slot votemenu");
	CHECK (CL_VoteKey_SlotFromCmd ("VOTE_YES") == CL_VKEY_YES, "slot vote_yes CI");
	CHECK (CL_VoteKey_SlotFromCmd ("vote_no") == CL_VKEY_NO, "slot vote_no");
	CHECK (CL_VoteKey_SlotFromCmd ("vote_abstain") == CL_VKEY_ABSTAIN, "slot vote_abstain");
	CHECK (CL_VoteKey_SlotFromCmd ("+attack") == -1, "non-vote command -1");
	CHECK (CL_VoteKey_SlotFromCmd ("") == -1 && CL_VoteKey_SlotFromCmd (NULL) == -1, "empty cmd -1");

	CHECK (CL_VoteKey_IsSituational (CL_VKEY_MENU) == 0, "vote menu mutually exclusive");
	CHECK (CL_VoteKey_IsSituational (CL_VKEY_YES) == 1, "vote yes situational");
	CHECK (CL_VoteKey_IsSituational (CL_VKEY_NO) == 1, "vote no situational");
	CHECK (CL_VoteKey_IsSituational (CL_VKEY_ABSTAIN) == 1, "vote abstain situational");
	CHECK (CL_VoteKey_IsSituational (-1) == 0 && CL_VoteKey_IsSituational (99) == 0, "invalid slot not situational");

	/* Normalization & reserved key rejection */
	CHECK (CL_VoteKey_Normalize ('Y') == 'y', "uppercase Y normalizes to y");
	CHECK (CL_VoteKey_Normalize ('f') == 'f', "lowercase f unchanged");
	CHECK (CL_VoteKey_Normalize (135) == 135, "function keynum preserved");
	CHECK (CL_VoteKey_Normalize (27) == -1, "reject ESCAPE");
	CHECK (CL_VoteKey_Normalize ('`') == -1 && CL_VoteKey_Normalize ('~') == -1, "reject console tilde");
	CHECK (CL_VoteKey_Normalize (0) == -1 && CL_VoteKey_Normalize (-1) == -1 && CL_VoteKey_Normalize (256) == -1, "reject out-of-range");

	/* Default F4/F1/F2/F3 layout (K_F1=135, K_F2=136, K_F3=137, K_F4=138) */
	vkeys[CL_VKEY_MENU] = 138;
	vkeys[CL_VKEY_YES] = 135;
	vkeys[CL_VKEY_NO] = 136;
	vkeys[CL_VKEY_ABSTAIN] = 137;

	/* Binding situational Yes/No/Abstain NEVER requests clearing regular binds */
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_YES, '1', &clear_reg) == 1 && clear_reg == 0 && vkeys[CL_VKEY_YES] == '1',
		"vote yes on '1' preserves regular bind");
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_NO, '2', &clear_reg) == 1 && clear_reg == 0 && vkeys[CL_VKEY_NO] == '2',
		"vote no on '2' preserves regular bind");
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_ABSTAIN, '3', &clear_reg) == 1 && clear_reg == 0 && vkeys[CL_VKEY_ABSTAIN] == '3',
		"vote abstain on '3' preserves regular bind");

	/* Binding Vote Menu DOES request clearing regular binds on the target key */
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_MENU, 'V', &clear_reg) == 1 && clear_reg == 1 && vkeys[CL_VKEY_MENU] == 'v',
		"vote menu on 'V' normalizes to 'v' and clears colliding regular bind");

	/* Cross-slot deduplication across the 4 vote slots */
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_YES, '2', &clear_reg) == 1 && clear_reg == 0
		&& vkeys[CL_VKEY_YES] == '2' && vkeys[CL_VKEY_NO] == -1,
		"moving vote yes onto vote no clears vote no only");
	CHECK (CL_VoteKey_Assign (vkeys, CL_VKEY_ABSTAIN, 'v', &clear_reg) == 1 && clear_reg == 0
		&& vkeys[CL_VKEY_ABSTAIN] == 'v' && vkeys[CL_VKEY_MENU] == -1,
		"moving vote abstain onto vote menu clears vote menu without clearing regular bind");

	/* Binding a regular command clears Vote Menu if colliding, but NEVER clears situational Yes/No/Abstain */
	vkeys[CL_VKEY_MENU] = 138;
	vkeys[CL_VKEY_YES] = 135;
	vkeys[CL_VKEY_NO] = 136;
	vkeys[CL_VKEY_ABSTAIN] = 137;
	CHECK (CL_VoteKey_OnRegularBound (vkeys, 135) == 0 && vkeys[CL_VKEY_YES] == 135,
		"regular bind on F1 preserves situational vote yes");
	CHECK (CL_VoteKey_OnRegularBound (vkeys, 136) == 0 && vkeys[CL_VKEY_NO] == 136,
		"regular bind on F2 preserves situational vote no");
	CHECK (CL_VoteKey_OnRegularBound (vkeys, 137) == 0 && vkeys[CL_VKEY_ABSTAIN] == 137,
		"regular bind on F3 preserves situational vote abstain");
	CHECK (CL_VoteKey_OnRegularBound (vkeys, 138) == 1 && vkeys[CL_VKEY_MENU] == -1
		&& vkeys[CL_VKEY_YES] == 135 && vkeys[CL_VKEY_NO] == 136 && vkeys[CL_VKEY_ABSTAIN] == 137,
		"regular bind on F4 clears vote menu only");

	/* Dynamic HUD keycap label formatting */
	CL_VoteKey_FormatHudLabel ("f1", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "F1") == 0, "hud label f1 -> F1");
	CL_VoteKey_FormatHudLabel ("y", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "Y") == 0, "hud label y -> Y");
	CL_VoteKey_FormatHudLabel ("MOUSE4", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "M4") == 0, "hud label MOUSE4 -> M4");
	CL_VoteKey_FormatHudLabel ("MWHEELUP", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "MWU") == 0, "hud label MWHEELUP -> MWU");
	CL_VoteKey_FormatHudLabel ("SPACE", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "SPC") == 0, "hud label SPACE -> SPC");
	CL_VoteKey_FormatHudLabel ("KP_INS", lbl, sizeof(lbl));
	CHECK (strcmp (lbl, "KP0") == 0, "hud label KP_INS -> KP0");
	CL_VoteKey_FormatHudLabel ("<KEY NOT FOUND>", lbl, sizeof(lbl));
	CHECK (lbl[0] == '\0', "hud label invalid -> empty");
	CL_VoteKey_FormatHudLabel ("", lbl, sizeof(lbl));
	CHECK (lbl[0] == '\0', "hud label empty -> empty");
}

static void Test_VoteOMaticUi (void)
{
	kp_vote_flap_t fl;
	char odom[4];

	/* Resting card MUST have identical brightness on top & bottom halves (no lower-half darkening) */
	KP_Vote_EvalSplitFlap (-1, 0, &fl);
	CHECK (fl.active == 0 && fl.phase == KP_VOTE_FLAP_REST, "negative elapsed -> rest");
	CHECK (NearF (fl.top_shade, 1.0f, 0.0001f) && NearF (fl.bot_shade, 1.0f, 0.0001f),
		"resting card top_shade == bot_shade == 1.0");

	/* Slower Pawn-O-Matic split-flap cadence (>= 350ms duration, >= 40ms stagger) */
	CHECK (KP_VOTE_FLAP_DURATION_MS >= 350 && KP_VOTE_FLAP_STAGGER_MS >= 40 && KP_VOTE_FLAP_SCROLL_MS >= 250,
		"slower Pawn-O-Matic split-flap timings configured");

	/* Row 2 at elapsed=40ms is still in stagger wait (2 * 45 = 90ms) */
	KP_Vote_EvalSplitFlap (40, 2, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_WAIT, "row 2 at 40ms in stagger wait");
	CHECK (NearF (fl.top_shade, 1.0f, 0.0001f) && NearF (fl.bot_shade, 1.0f, 0.0001f),
		"stagger wait keeps evenly lit top/bottom halves");

	/* Row 0 at mid-fold (25% of duration) -> FOLD_TOP with darkened moving top flap & flare */
	KP_Vote_EvalSplitFlap (KP_VOTE_FLAP_DURATION_MS / 4, 0, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_FOLD_TOP, "25%% duration row 0 in FOLD_TOP");
	CHECK (fl.flap_scale > 0.0f && fl.flap_scale < 1.0f, "FOLD_TOP foreshortens moving flap");
	CHECK (fl.flap_flare > 0.0f && fl.flap_shade < 1.0f && fl.flap_shade >= 0.40f,
		"FOLD_TOP applies perspective flare and angle shading only while folding");
	CHECK (fl.top_shade >= 0.72f && fl.top_shade <= 1.0f && NearF (fl.bot_shade, 1.0f, 0.0001f),
		"FOLD_TOP casts soft shadow on upper reveal while keeping bottom lit");

	/* Row 0 at mid-unfold (75% of duration) -> UNFOLD_BOT unfolding down to flat */
	KP_Vote_EvalSplitFlap ((KP_VOTE_FLAP_DURATION_MS * 3) / 4, 0, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_UNFOLD_BOT, "75%% duration row 0 in UNFOLD_BOT");
	CHECK (fl.flap_scale > 0.0f && fl.flap_scale < 1.0f, "UNFOLD_BOT scales bottom flap toward flat");
	CHECK (fl.flap_flare > 0.0f && fl.flap_shade > 0.45f && fl.flap_shade < 1.0f,
		"UNFOLD_BOT brightens moving bottom flap as it settles");
	CHECK (NearF (fl.top_shade, 1.0f, 0.0001f) && fl.bot_shade >= 0.72f && fl.bot_shade <= 1.0f,
		"UNFOLD_BOT keeps top fully lit while bottom flap settles");

	/* Row 0 settled at >= KP_VOTE_FLAP_DURATION_MS -> REST with identical 1.0 top/bottom brightness */
	KP_Vote_EvalSplitFlap (KP_VOTE_FLAP_DURATION_MS, 0, &fl);
	CHECK (fl.active == 0 && fl.phase == KP_VOTE_FLAP_REST, "row 0 settles to REST at duration");
	CHECK (NearF (fl.top_shade, 1.0f, 0.0001f) && NearF (fl.bot_shade, 1.0f, 0.0001f),
		"settled card top_shade == bot_shade == 1.0");

	/* Staggered row 5 takes 5*stagger + duration to settle */
	KP_Vote_EvalSplitFlap (5 * KP_VOTE_FLAP_STAGGER_MS + (KP_VOTE_FLAP_DURATION_MS * 3) / 4, 5, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_UNFOLD_BOT, "row 5 still unfolding at 5*stagger+75%%dur");
	KP_Vote_EvalSplitFlap (5 * KP_VOTE_FLAP_STAGGER_MS + KP_VOTE_FLAP_DURATION_MS, 5, &fl);
	CHECK (fl.active == 0 && fl.phase == KP_VOTE_FLAP_REST, "row 5 settled at 5*stagger+duration");

	/* Individual zero-stagger scroll-in reveal transitions WAIT -> FOLD_TOP -> UNFOLD_BOT -> REST */
	KP_Vote_EvalSplitFlapEx (0, 0, KP_VOTE_FLAP_SCROLL_MS, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_WAIT, "scroll-in t=0 starts blank WAIT");
	KP_Vote_EvalSplitFlapEx (KP_VOTE_FLAP_SCROLL_MS / 4, 0, KP_VOTE_FLAP_SCROLL_MS, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_FOLD_TOP, "scroll-in 25%% in FOLD_TOP");
	KP_Vote_EvalSplitFlapEx ((KP_VOTE_FLAP_SCROLL_MS * 3) / 4, 0, KP_VOTE_FLAP_SCROLL_MS, &fl);
	CHECK (fl.active == 1 && fl.phase == KP_VOTE_FLAP_UNFOLD_BOT, "scroll-in 75%% in UNFOLD_BOT");
	KP_Vote_EvalSplitFlapEx (KP_VOTE_FLAP_SCROLL_MS, 0, KP_VOTE_FLAP_SCROLL_MS, &fl);
	CHECK (fl.active == 0 && fl.phase == KP_VOTE_FLAP_REST
		&& NearF (fl.top_shade, 1.0f, 0.0001f) && NearF (fl.bot_shade, 1.0f, 0.0001f),
		"scroll-in settles cleanly at KP_VOTE_FLAP_SCROLL_MS with even top/bottom shade");

	/* Mechanical Pawn-O-Matic split-flap SFX pacing */
	CHECK (KP_Vote_ShouldPlayFlapTick (1000, 0, 0, KP_VOTE_FLAP_SFX_INTERVAL_MS) == 0,
		"flap SFX never plays when nothing is moving");
	CHECK (KP_Vote_ShouldPlayFlapTick (1000, 0, 1, KP_VOTE_FLAP_SFX_INTERVAL_MS) == 1,
		"flap SFX plays immediately on first moving frame");
	CHECK (KP_Vote_ShouldPlayFlapTick (1050, 1000, 1, KP_VOTE_FLAP_SFX_INTERVAL_MS) == 0,
		"flap SFX throttled within interval");
	CHECK (KP_Vote_ShouldPlayFlapTick (1000 + KP_VOTE_FLAP_SFX_INTERVAL_MS, 1000, 1, KP_VOTE_FLAP_SFX_INTERVAL_MS) == 1,
		"flap SFX fires again once interval elapses");
	CHECK (KP_Vote_ShouldPlayFlapTick (50, 1000, 1, KP_VOTE_FLAP_SFX_INTERVAL_MS) == 1,
		"flap SFX recovers cleanly across clock reset");

	/* Twin-cabinet category routing (6 top-level categories; BOT DEBUG & ADD BOT nested inside BOT OPTIONS) */
	CHECK (KP_VCAT_MAIN_COUNT == 6, "left cabinet has exactly 6 top-level categories");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_MAP) == KP_VCAT_MAP, "MAP -> cat 0");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_SERVER) == KP_VCAT_SERVER, "SERVER -> cat 1");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_KICK) == KP_VCAT_KICK, "KICK -> cat 2");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_RESTART) == KP_VCAT_RESTART, "RESTART -> cat 3");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_BOTS) == KP_VCAT_BOTS, "BOTS -> cat 4");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_ADDBOT) == KP_VCAT_BOTS, "ADDBOT nested under BOT OPTIONS");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_REMOVEBOT) == KP_VCAT_BOTS, "REMOVEBOT nested under BOT OPTIONS");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_BOTDBG) == KP_VCAT_BOTS, "BOTDBG nested under BOT OPTIONS");
	CHECK (KP_Vote_LeftCategoryForScreen (KP_VSCR_SETTINGS) == KP_VCAT_SETTINGS, "SETTINGS -> cat 5");

	/* Nested Bot Debug row count inside BOT OPTIONS */
	CHECK (KP_Vote_BotOptionCount (0) == 7, "BOT OPTIONS has 7 rows when botdbg disallowed");
	CHECK (KP_Vote_BotOptionCount (1) == 8, "BOT OPTIONS adds nested Bot Debug row (8 total) when allowed");

	/* Mechanical 3-digit & 4-digit split-flap odometer formatting */
	{
		char odom5[6];
		KP_Vote_FormatOdometer (-5, odom);
		CHECK (strcmp (odom, "000") == 0, "odometer clamps negative to 000");
		KP_Vote_FormatOdometer (0, odom);
		CHECK (strcmp (odom, "000") == 0, "odometer 0 -> 000");
		KP_Vote_FormatOdometer (7, odom);
		CHECK (strcmp (odom, "007") == 0, "odometer 7 -> 007");
		KP_Vote_FormatOdometer (42, odom);
		CHECK (strcmp (odom, "042") == 0, "odometer 42 -> 042");
		KP_Vote_FormatOdometer (516, odom);
		CHECK (strcmp (odom, "516") == 0, "odometer 516 -> 516");
		KP_Vote_FormatOdometer (1420, odom);
		CHECK (strcmp (odom, "999") == 0, "3-digit odometer clamps >999 to 999");

		CHECK (KP_Vote_FormatOdometerEx (-10, odom5, sizeof(odom5)) == 3 && strcmp (odom5, "000") == 0,
			"odometerEx -10 -> 000 (3 digits)");
		CHECK (KP_Vote_FormatOdometerEx (0, odom5, sizeof(odom5)) == 3 && strcmp (odom5, "000") == 0,
			"odometerEx 0 -> 000 (3 digits)");
		CHECK (KP_Vote_FormatOdometerEx (46, odom5, sizeof(odom5)) == 3 && strcmp (odom5, "046") == 0,
			"odometerEx 46 -> 046 (3 digits)");
		CHECK (KP_Vote_FormatOdometerEx (999, odom5, sizeof(odom5)) == 3 && strcmp (odom5, "999") == 0,
			"odometerEx 999 -> 999 (3 digits)");
		CHECK (KP_Vote_FormatOdometerEx (1000, odom5, sizeof(odom5)) == 4 && strcmp (odom5, "1000") == 0,
			"odometerEx 1000 -> 1000 (4 digits)");
		CHECK (KP_Vote_FormatOdometerEx (1428, odom5, sizeof(odom5)) == 4 && strcmp (odom5, "1428") == 0,
			"odometerEx 1428 -> 1428 (4 digits)");
		CHECK (KP_Vote_FormatOdometerEx (9999, odom5, sizeof(odom5)) == 4 && strcmp (odom5, "9999") == 0,
			"odometerEx 9999 -> 9999 (4 digits)");
		CHECK (KP_Vote_FormatOdometerEx (12000, odom5, sizeof(odom5)) == 4 && strcmp (odom5, "9999") == 0,
			"odometerEx 12000 clamps -> 9999 (4 digits)");
		CHECK (KP_Vote_FormatOdometerEx (1428, odom, 4) == 3 && strcmp (odom, "999") == 0,
			"odometerEx with max_digits=4 clamps 1428 -> 999 (3 digits)");
	}
}

static void Test_VidModeFallback (void)
{
	static const kp_vid_size_t office_1080p[] = {
		{ 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 },
		{ 1366, 768 }, { 1440, 900 }, { 1600, 900 }, { 1680, 1050 },
		{ 1920, 1080 }
	};
	static const kp_vid_size_t crt_43[] = {
		{ 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 960 }, { 1600, 1200 }
	};
	static const kp_vid_size_t equal_area[] = {
		{ 1200, 900 }, /* 4:3, area 1,080,000 */
		{ 1600, 675 }  /* ~21:9, area 1,080,000 */
	};
	int n1080 = (int)(sizeof(office_1080p) / sizeof(office_1080p[0]));
	int n43 = (int)(sizeof(crt_43) / sizeof(crt_43[0]));
	int w = 0, h = 0, x = 0, y = 0;

	/* Exclusive fullscreen 2560x1440 & 3840x2160 on 1920x1080 monitor -> picks 1920x1080 */
	CHECK (KP_VidMode_PickLargestFitting (office_1080p, n1080, 2560, 1440, 1920, 1080, &w, &h) == 1
		&& w == 1920 && h == 1080, "FS 2560x1440 on 1080p picks 1920x1080 (got %dx%d)", w, h);
	CHECK (KP_VidMode_PickLargestFitting (office_1080p, n1080, 3840, 2160, 1920, 1080, &w, &h) == 1
		&& w == 1920 && h == 1080, "FS 4K on 1080p picks 1920x1080 (got %dx%d)", w, h);

	/* Exclusive fullscreen 2560x1440 on 1600x1200 monitor -> picks 1600x1200 */
	CHECK (KP_VidMode_PickLargestFitting (crt_43, n43, 2560, 1440, 1600, 1200, &w, &h) == 1
		&& w == 1600 && h == 1200, "FS 2560x1440 on 1600x1200 picks 1600x1200 (got %dx%d)", w, h);

	/* Equal-area tie-breaker picks aspect ratio closer to requested 16:9 */
	CHECK (KP_VidMode_PickLargestFitting (equal_area, 2, 1920, 1080, 1920, 1080, &w, &h) == 1
		&& w == 1200 && h == 900, "equal-area tie-breaker prefers closer aspect (got %dx%d)", w, h);

	/* Windowed 2560x1440 on 1920x1080 monitor (work 1920x1040, chrome 16x39) -> largest fitting 1600x900 */
	CHECK (KP_VidMode_FitWindowed (office_1080p, n1080, 2560, 1440, 1920, 1080, 1920, 1040, 16, 39, &w, &h) == 1
		&& w == 1600 && h == 900, "Windowed 2560x1440 on 1080p steps down to 1600x900 (got %dx%d)", w, h);

	/* Windowed 1920x1080 and 1280x720 on 1920x1080 monitor -> preserved untouched */
	CHECK (KP_VidMode_FitWindowed (office_1080p, n1080, 1920, 1080, 1920, 1080, 1920, 1040, 16, 39, &w, &h) == 0
		&& w == 1920 && h == 1080, "Windowed 1920x1080 on 1080p preserved untouched");
	CHECK (KP_VidMode_FitWindowed (office_1080p, n1080, 1280, 720, 1920, 1080, 1920, 1040, 16, 39, &w, &h) == 0
		&& w == 1280 && h == 720, "Windowed 1280x720 on 1080p preserved untouched");

	/* Windowed fallback with empty mode list clamps proportionally inside work area minus chrome */
	CHECK (KP_VidMode_FitWindowed (NULL, 0, 2560, 1440, 1920, 1080, 1920, 1040, 16, 39, &w, &h) == 1
		&& w <= 1904 && h <= 1001 && w >= 640 && h >= 480 && (w & 1) == 0 && (h & 1) == 0,
		"Windowed proportional clamp fits work area cleanly (got %dx%d)", w, h);

	/* Off-screen window position pulled cleanly onto target monitor work area */
	CHECK (KP_VidMode_ClampWindowPos (2600, 50, 1296, 759, 0, 0, 1920, 1040, &x, &y) == 1
		&& x >= 0 && x + 1296 <= 1920 && y == 50, "Off-screen right window pulled back (%d,%d)", x, y);
	CHECK (KP_VidMode_ClampWindowPos (-1500, -40, 1296, 759, 0, 0, 1920, 1040, &x, &y) == 1
		&& x == 0 && y == 0, "Off-screen negative window pulled to (0,0) (%d,%d)", x, y);
	CHECK (KP_VidMode_ClampWindowPos (100, 80, 1296, 759, 0, 0, 1920, 1040, &x, &y) == 0
		&& x == 100 && y == 80, "On-screen window position untouched");

	/* gl_mode guard: only valid classic modes (0..6) may clear vid_size */
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (0, 7) == 1, "gl_mode 0 valid");
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (3, 7) == 1, "gl_mode 3 valid");
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (6, 7) == 1, "gl_mode 6 valid");
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (-1, 7) == 0, "gl_mode -1 rejected (never clears vid_size)");
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (7, 7) == 0, "gl_mode 7 rejected");
	CHECK (KP_VidMode_ShouldClearVidSizeOnGlMode (99, 7) == 0, "gl_mode 99 rejected");
}

static void WriteTestPak (const char *path, const char *const *names, int count)
{
	FILE *fp = fopen (path, "wb");
	unsigned char hdr[12];
	unsigned char rec[64];
	int i;
	unsigned int dirofs = 12u;
	unsigned int dirlen = (unsigned int)count * 64u;
	if (!fp)
		return;
	memcpy (hdr, "PACK", 4);
	hdr[4] = (unsigned char)(dirofs & 0xffu);
	hdr[5] = (unsigned char)((dirofs >> 8) & 0xffu);
	hdr[6] = (unsigned char)((dirofs >> 16) & 0xffu);
	hdr[7] = (unsigned char)((dirofs >> 24) & 0xffu);
	hdr[8] = (unsigned char)(dirlen & 0xffu);
	hdr[9] = (unsigned char)((dirlen >> 8) & 0xffu);
	hdr[10] = (unsigned char)((dirlen >> 16) & 0xffu);
	hdr[11] = (unsigned char)((dirlen >> 24) & 0xffu);
	fwrite (hdr, 1, 12, fp);
	for (i = 0; i < count; i++)
	{
		memset (rec, 0, sizeof(rec));
		strncpy ((char *)rec, names[i], 55);
		rec[56] = 12; /* filepos */
		rec[60] = 0;  /* filelen */
		fwrite (rec, 1, 64, fp);
	}
	fclose (fp);
}

static void MkTestDir (const char *p)
{
#ifdef _WIN32
	_mkdir (p);
#else
	mkdir (p, 0755);
#endif
}

static void TouchTestFile (const char *p, const char *content)
{
	FILE *fp = fopen (p, "wb");
	if (fp)
	{
		if (content && content[0])
			fwrite (content, 1, strlen (content), fp);
		fclose (fp);
	}
}

static void Test_LauncherMaps (void)
{
	const char *root = "build-opt\\_test_lmaps";
	static const char *const main_pak[] = { "maps/kpdm1.bsp", "maps/kpdm2.bsp", "models/foo.mdx" };
	static const char *const crash_pak[] = { "maps/vip_no_mercy.bsp" };
	kp_lmap_list_t list;
	kp_vote_catalog_info_t cat_open;
	int n, i, found_kpdm1 = 0, found_open = 0, found_custom = 0, found_hd = 0, found_vip = 0, found_skip = 0;
	char dbuf[16], detail[256];

	MkTestDir ("build-opt");
	MkTestDir (root);
	MkTestDir ("build-opt\\_test_lmaps\\main");
	MkTestDir ("build-opt\\_test_lmaps\\main\\maps");
	MkTestDir ("build-opt\\_test_lmaps\\crash");
	MkTestDir ("build-opt\\_test_lmaps\\crash\\maps");
	MkTestDir ("build-opt\\_test_lmaps\\packs");
	MkTestDir ("build-opt\\_test_lmaps\\packs\\hd");
	MkTestDir ("build-opt\\_test_lmaps\\packs\\hd\\maps");
	MkTestDir ("build-opt\\_test_lmaps\\_backups");
	MkTestDir ("build-opt\\_test_lmaps\\_backups\\maps");
	MkTestDir ("build-opt\\_test_lmaps\\demos");
	MkTestDir ("build-opt\\_test_lmaps\\demos\\maps");

	TouchTestFile ("build-opt\\_test_lmaps\\main\\maps\\team_open.bsp", "IBSP");
	TouchTestFile ("build-opt\\_test_lmaps\\main\\maps\\z_custom_new.bsp", "IBSP");
	TouchTestFile ("build-opt\\_test_lmaps\\main\\kpx_mapplays.dat", "team_open 25\nz_custom_new 7\n");
	WriteTestPak ("build-opt\\_test_lmaps\\main\\pak0.pak", main_pak, 3);
	TouchTestFile ("build-opt\\_test_lmaps\\crash\\maps\\bom_550hope.bsp", "IBSP");
	WriteTestPak ("build-opt\\_test_lmaps\\crash\\pak1.pak", crash_pak, 1);
	TouchTestFile ("build-opt\\_test_lmaps\\packs\\hd\\maps\\hd_arena.bsp", "IBSP");
	TouchTestFile ("build-opt\\_test_lmaps\\_backups\\maps\\skip_bak.bsp", "IBSP");
	TouchTestFile ("build-opt\\_test_lmaps\\demos\\maps\\skip_demo.bsp", "IBSP");

	KP_LMaps_Init (&list);
	n = KP_LMaps_Scan (&list, root, root);
	CHECK (n == 7, "scanned exactly 7 maps across main/mods/packs/paks (got %d)", n);

	memset (&cat_open, 0, sizeof(cat_open));
	KP_Vote_LookupCatalog ("team_open", &cat_open);

	for (i = 0; i < list.count; i++)
	{
		const kp_lmap_entry_t *e = &list.items[i];
		if (strcmp (e->bsp, "kpdm1") == 0)
		{
			found_kpdm1 = 1;
			CHECK (strcmp (e->rel_loc, "main/pak0.pak") == 0, "kpdm1 rel_loc is main/pak0.pak (got %s)", e->rel_loc);
			CHECK (e->from_pak == 1, "kpdm1 flagged from_pak");
			KP_LMaps_FormatDate (e->mtime, dbuf, sizeof(dbuf));
			CHECK (strcmp (dbuf, "1999-06-30") == 0, "kpdm1 pak date from catalog is 1999-06-30 (got %s)", dbuf);
		}
		else if (strcmp (e->bsp, "team_open") == 0)
		{
			found_open = 1;
			CHECK (strcmp (e->rel_loc, "main/maps") == 0, "team_open rel_loc is main/maps (got %s)", e->rel_loc);
			CHECK (e->plays == cat_open.base_plays + 25, "team_open merges catalog (%d) + local 25 (got %d)", cat_open.base_plays, e->plays);
		}
		else if (strcmp (e->bsp, "z_custom_new") == 0)
		{
			found_custom = 1;
			CHECK (e->plays == 7, "z_custom_new picks up local kpx_mapplays.dat count 7 (got %d)", e->plays);
			CHECK (e->mtime > 0u, "loose custom bsp has valid mtime");
		}
		else if (strcmp (e->bsp, "hd_arena") == 0)
		{
			found_hd = 1;
			CHECK (strcmp (e->rel_loc, "packs/hd/maps") == 0 && strcmp (e->mod_dir, "packs/hd") == 0,
				"packs/hd map carries packs/hd/maps location (got %s)", e->rel_loc);
		}
		else if (strcmp (e->bsp, "vip_no_mercy") == 0)
		{
			found_vip = 1;
			CHECK (strcmp (e->rel_loc, "crash/pak1.pak") == 0 && strcmp (e->mod_dir, "crash") == 0,
				"crash pak1 map carries crash/pak1.pak (got %s)", e->rel_loc);
		}
		else if (strncmp (e->bsp, "skip_", 5) == 0)
		{
			found_skip = 1;
		}
	}
	CHECK (found_kpdm1 && found_open && found_custom && found_hd && found_vip && !found_skip,
		"all expected main/mod/pak/pack maps present and _backups/demos skipped");

	/* Name sort ascending (default) then toggle descending */
	CHECK (KP_LMaps_ApplyFilterAndSort (&list, "") == 7, "empty filter keeps all 7 maps");
	CHECK (strcmp (list.items[list.view[0]].bsp, "bom_550hope") == 0
		&& strcmp (list.items[list.view[6]].bsp, "z_custom_new") == 0,
		"name asc puts bom_550hope first and z_custom_new last");
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_NAME);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_desc == 1 && strcmp (list.items[list.view[0]].bsp, "z_custom_new") == 0,
		"name desc puts z_custom_new first");

	/* Location sort ascending then descending */
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_LOC);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_col == KP_LMAP_SORT_LOC && list.sort_desc == 0
		&& strcmp (list.items[list.view[0]].rel_loc, "crash/maps") == 0,
		"location asc starts with crash/maps (got %s)", list.items[list.view[0]].rel_loc);
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_LOC);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_desc == 1 && strcmp (list.items[list.view[0]].rel_loc, "packs/hd/maps") == 0,
		"location desc starts with packs/hd/maps (got %s)", list.items[list.view[0]].rel_loc);

	/* Popularity defaults to descending, then flips to ascending */
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_PLAYS);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_col == KP_LMAP_SORT_PLAYS && list.sort_desc == 1
		&& list.items[list.view[0]].plays >= list.items[list.view[6]].plays,
		"popularity defaults descending");
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_PLAYS);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_desc == 0 && list.items[list.view[0]].plays <= list.items[list.view[6]].plays,
		"popularity toggles ascending");

	/* Date Added defaults to descending, unknown mtime (0) stays last in both directions */
	for (i = 0; i < list.count; i++)
	{
		if (strcmp (list.items[i].bsp, "hd_arena") == 0)
			list.items[i].mtime = 0u;
	}
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_DATE);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_col == KP_LMAP_SORT_DATE && list.sort_desc == 1
		&& strcmp (list.items[list.view[6]].bsp, "hd_arena") == 0,
		"date desc keeps unknown date last");
	KP_LMaps_ToggleSortColumn (&list, KP_LMAP_SORT_DATE);
	KP_LMaps_ApplyFilterAndSort (&list, "");
	CHECK (list.sort_desc == 0
		&& strcmp (list.items[list.view[0]].bsp, "kpdm1") == 0
		&& strcmp (list.items[list.view[6]].bsp, "hd_arena") == 0,
		"date asc puts 1999 kpdm1 first and unknown date still last");

	/* Substring filter matches map name and relative location */
	CHECK (KP_LMaps_ApplyFilterAndSort (&list, "crash/") == 2, "filter 'crash/' matches 2 crash maps");
	CHECK (KP_LMaps_ApplyFilterAndSort (&list, "pak0.pak") == 2, "filter 'pak0.pak' matches 2 pak0 maps");
	CHECK (KP_LMaps_ApplyFilterAndSort (&list, "KPDM1") == 1, "case-insensitive filter matches kpdm1");

	/* Format helpers */
	KP_LMaps_FormatDate (0u, dbuf, sizeof(dbuf));
	CHECK (strcmp (dbuf, "-") == 0, "zero mtime formats as '-'");
	KP_LMaps_FormatDetail (&list.items[list.view[0]], detail, sizeof(detail));
	CHECK (strstr (detail, "kpdm1") != NULL && strstr (detail, "main/pak0.pak") != NULL,
		"detail string contains bsp and rel_loc");

	KP_LMaps_Free (&list);

	/* Cleanup temp files */
	remove ("build-opt\\_test_lmaps\\main\\maps\\team_open.bsp");
	remove ("build-opt\\_test_lmaps\\main\\maps\\z_custom_new.bsp");
	remove ("build-opt\\_test_lmaps\\main\\kpx_mapplays.dat");
	remove ("build-opt\\_test_lmaps\\main\\pak0.pak");
	remove ("build-opt\\_test_lmaps\\crash\\maps\\bom_550hope.bsp");
	remove ("build-opt\\_test_lmaps\\crash\\pak1.pak");
	remove ("build-opt\\_test_lmaps\\packs\\hd\\maps\\hd_arena.bsp");
	remove ("build-opt\\_test_lmaps\\_backups\\maps\\skip_bak.bsp");
	remove ("build-opt\\_test_lmaps\\demos\\maps\\skip_demo.bsp");
#ifdef _WIN32
	_rmdir ("build-opt\\_test_lmaps\\main\\maps");
	_rmdir ("build-opt\\_test_lmaps\\main");
	_rmdir ("build-opt\\_test_lmaps\\crash\\maps");
	_rmdir ("build-opt\\_test_lmaps\\crash");
	_rmdir ("build-opt\\_test_lmaps\\packs\\hd\\maps");
	_rmdir ("build-opt\\_test_lmaps\\packs\\hd");
	_rmdir ("build-opt\\_test_lmaps\\packs");
	_rmdir ("build-opt\\_test_lmaps\\_backups\\maps");
	_rmdir ("build-opt\\_test_lmaps\\_backups");
	_rmdir ("build-opt\\_test_lmaps\\demos\\maps");
	_rmdir ("build-opt\\_test_lmaps\\demos");
	_rmdir (root);
#endif
}

static void Test_BagmanBannerGating (void)
{
	const char *chase_eyecam =
		"xm -190 yb -64 dmstr 773 \"chasing n@m in antilag eyecam mode\" "
		"xm -225 yb -40 dmstr 552 \"[ and ] cycles, JUMP changes mode, ACTIVATE quits\" ";
	const char *chase_locked_with_f1 =
		"xm -85 yt 5 dmstr 752 \"team_yakumo_beta2\" yi 17 "
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" "
		"xm -150 yb -64 dmstr 773 \"chasing n@m in locked mode\" "
		"xm -225 yb -40 dmstr 552 \"[ and ] cycles, JUMP changes mode, ACTIVATE quits\" ";
	const char *stock_chase =
		"xm -80 yb -68 dmstr 773 \"Chasing Bob\" "
		"xm -230 yb -40 dmstr 552 \".. use [ and ] to cycle, ACTIVATE to disable ..\" ";
	const char *gib_respawn =
		"xm -105 yb -50 dmstr 773 \"press FIRE to respawn\" ";
	const char *pregame_join =
		"xm -90 yt 5 dmstr 752 \"team_rc\" "
		"xm -230 yv -109 dmstr 999 \"Press the corresponding number to join a team:\" "
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" ";
	const char *match_setup =
		"xm -160 yv -109 cstring \"This server is running Bagman\nin match setup mode.\" "
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" ";
	const char *nospec_freeze =
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" "
		"xm -110 yb -50 dmstr 773 \"spectating is disabled\" ";
	const char *deposit_popup =
		"hud xm -80 yv -29 dmstr 999 \"You deposited $200\" ";
	const char *real_intermission =
		"xm -85 yt 5 dmstr 752 \"team_yakumo_beta2\" yi 17 "
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" "
		"yv -37 dmstr 663 \"NAME         ping hits depst \" "
		"yv -16 ds 999 3 31 21 1590 "
		"xm -230 yb -40 dmstr 552 \"hit your scoreboard key (f1) for the vote menu\" ";
	const char *nick_chasing_intermission =
		"xm -85 yt 5 dmstr 752 \"team_rc\" "
		"xm -170 yv -65 tscore 1 xm -310 teampic 1 dmstr 677 \"Dragons\" "
		"yv -16 dmstr 999 \"Chasing        25   10   500 \" ";
	int f;

	/* Exact repro from live playtest: chasing n@m in antilag eyecam mode mid-match */
	f = CL_BagmanLayout_Classify (chase_eyecam);
	CHECK ((f & CL_BMLAYOUT_HAS_SCOREBOARD) == 0 && (f & CL_BMLAYOUT_NON_INTERMISSION) != 0,
		"chase eyecam layout classified as non-intermission without scoreboard");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 1, 3, 16, 12, 1, 0, 98, 0, f) == 0,
		"chase eyecam mid-match suppresses premature Bagman banner");

	/* Chase locked/freelook (gunindex=0) even with F1 scoreboard open */
	f = CL_BagmanLayout_Classify (chase_locked_with_f1);
	CHECK ((f & CL_BMLAYOUT_HAS_SCOREBOARD) != 0 && (f & CL_BMLAYOUT_NON_INTERMISSION) != 0,
		"chase + F1 scoreboard still flagged non-intermission");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 1, 3, 16, 0, 1, 0, 100, 0, f) == 0,
		"chase locked + F1 scoreboard suppresses banner (live)");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 1, 1, 3, 16, 0, 1, 0, 100, 0, f) == 0,
		"chase locked + F1 scoreboard suppresses banner (demo)");

	/* Stock 1.21 chase-cam (pm_time=0, PMF_NO_PREDICTION=1, Chasing Bob) */
	f = CL_BagmanLayout_Classify (stock_chase);
	CHECK ((f & CL_BMLAYOUT_NON_INTERMISSION) != 0, "stock 1.21 chase layout flagged non-intermission");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 1, 0, 16, 0, 1, 0, 100, 0, f) == 0,
		"stock 1.21 chase-cam suppresses banner");

	/* Gibbed dead player: without F1 and with F1 during respawn delay (before press FIRE) */
	f = CL_BagmanLayout_Classify (gib_respawn);
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 0, 0, f) == 0,
		"gibbed dead player with respawn prompt suppresses banner");
	f = CL_BagmanLayout_Classify (real_intermission);
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 0, 0, f) == 0,
		"gibbed dead player holding F1 mid-match (no intermission darken) suppresses banner");

	/* Pregame team join, match setup, no-spec freeze, and deposit popup */
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0,
		CL_BagmanLayout_Classify (pregame_join)) == 0, "pregame join team suppresses banner");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0,
		CL_BagmanLayout_Classify (match_setup)) == 0, "match setup layout suppresses banner");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0,
		CL_BagmanLayout_Classify (nospec_freeze)) == 0, "no-spec frozen spectator suppresses banner");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0,
		CL_BagmanLayout_Classify (deposit_popup)) == 0, "deposit HUD popup suppresses banner");

	/* Real intermissions MUST still show cleanly */
	f = CL_BagmanLayout_Classify (real_intermission);
	CHECK ((f & CL_BMLAYOUT_HAS_SCOREBOARD) != 0 && (f & CL_BMLAYOUT_NON_INTERMISSION) == 0,
		"real ENDGAMEVOTE intermission scoreboard classified cleanly");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 0, 1, f) == 1,
		"vanilla/MonkeyMod intermission shows banner even if player died (darkened)");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0, f) == 1,
		"stock 1.21 intermission shows banner (respawned alive, no darken)");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 1, 1, 3, 16, 0, 1, 0, 0, 1, f) == 1,
		"demo playback intermission shows banner despite demo PMF_NO_PREDICTION");
	CHECK (CL_BagmanBanner_ShouldShow (1, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 1, f) == 1,
		"authoritative bmwin intermission shows banner");
	CHECK (CL_BagmanBanner_ShouldShow (1, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 0, 0, 100, 1, 0) == 1,
		"authoritative bmwin shows banner even during map vote / non-tscore intermission");
	CHECK (CL_BagmanBanner_ShouldShow (1, 1, 1, 1, 1, 1, 0, 1, 3, 16, 0, 1, 0, 100, 0,
		CL_BagmanLayout_Classify (chase_eyecam)) == 0,
		"stale bmwin still blocked if player is actively chasing");

	/* Player literally named "Chasing" on legacy text scoreboard must NOT false-suppress banner */
	f = CL_BagmanLayout_Classify (nick_chasing_intermission);
	CHECK ((f & CL_BMLAYOUT_HAS_SCOREBOARD) != 0 && (f & CL_BMLAYOUT_NON_INTERMISSION) == 0,
		"player named 'Chasing' on scoreboard is not misclassified as chase-cam");
	CHECK (CL_BagmanBanner_ShouldShow (0, 1, 1, 1, 1, 1, 0, 0, 0, 16, 0, 1, 0, 100, 0, f) == 1,
		"intermission with player named 'Chasing' still shows banner");
}

int main (void)
{
	Test_Flashlight ();
	Test_HurtIndicator ();
	Test_KillNotifications ();
	Test_Voting ();
	Test_CrashHudFx ();
	Test_BotIconDetection ();
	Test_VoteKeyBinds ();
	Test_VoteOMaticUi ();
	Test_VidModeFallback ();
	Test_LauncherMaps ();
	Test_BagmanBannerGating ();

	printf ("hudvote_test: %d checks, %d failed\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
