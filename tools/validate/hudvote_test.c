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

#include "cl_hudcore.h"
#include "cl_votecore.h"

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

	/* Spectators CAN vote (+1/-1) but are NOT counted in majority threshold!
	   10 active + 2 specs => needed is STILL 6; with 3 No, 2 specs voting Yes leaves max = -3 + 9 = 6 -> STILL POSSIBLE! */
	voters[10].connected = 1; voters[10].is_spec = 1;
	voters[11].connected = 1; voters[11].is_spec = 1;
	KP_Vote_ComputeTally (voters, 12, &t);
	CHECK (t.active_players == 10 && t.spec_players == 2 && t.needed == 6 && t.status == KP_VSTAT_ACTIVE,
		"specs excluded from threshold (needed=6) but can vote to keep vote alive");

	/* Abstain counts as 0 and locks voter out -> if 1 spec abstains, max = -3 + 8 = 5 < 6 -> FAILS IMMEDIATELY */
	voters[10].choice = KP_VOTE_ABSTAIN;
	KP_Vote_ComputeTally (voters, 12, &t);
	CHECK (t.abstain_count == 1 && t.score == -3 && t.status == KP_VSTAT_FAILED,
		"abstain reduces remaining unvoted and triggers immediate impossibility");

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
}

int main (void)
{
	Test_Flashlight ();
	Test_HurtIndicator ();
	Test_KillNotifications ();
	Test_Voting ();

	printf ("hudvote_test: %d checks, %d failed\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
