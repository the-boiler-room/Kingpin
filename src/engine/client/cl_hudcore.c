/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_hudcore.c: Pure core logic for smooth flashlight, hurt direction indicator,
 * and player-relevant kill notifications. No engine dependencies.
 */
#include "cl_hudcore.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* =========================================================================
   1. SMOOTH FLASHLIGHT
   ========================================================================= */

static float Vec3Dist (const float a[3], const float b[3])
{
	float dx = a[0] - b[0];
	float dy = a[1] - b[1];
	float dz = a[2] - b[2];
	return sqrtf (dx * dx + dy * dy + dz * dz);
}

float CL_FL_RayPointDist (const float ray_org[3], const float ray_fwd[3], const float pt[3], float *out_along)
{
	float vx = pt[0] - ray_org[0];
	float vy = pt[1] - ray_org[1];
	float vz = pt[2] - ray_org[2];
	float t = vx * ray_fwd[0] + vy * ray_fwd[1] + vz * ray_fwd[2];
	float cx, cy, cz;

	if (out_along)
		*out_along = t;

	if (t < 0.0f)
		return sqrtf (vx * vx + vy * vy + vz * vz);

	cx = vx - t * ray_fwd[0];
	cy = vy - t * ray_fwd[1];
	cz = vz - t * ray_fwd[2];
	return sqrtf (cx * cx + cy * cy + cz * cz);
}

int CL_FL_MatchLocalSpot (const cl_fl_pose_t *hist, int hist_count, int now_ms, int max_age_ms,
	const float live_hit[3], int has_live_hit, const float spot[3],
	float best_other_dist, int was_local_active)
{
	float	min_ray_dist = 1e9f;
	float	hit_dist = 1e9f;
	int		i;
	float	ray_thresh;

	if (has_live_hit && live_hit)
		hit_dist = Vec3Dist (spot, live_hit);

	for (i = 0; i < hist_count; i++)
	{
		float along = 0.0f;
		float d;
		int age = now_ms - hist[i].time_ms;

		if (age < 0 || age > max_age_ms)
			continue;
		d = CL_FL_RayPointDist (hist[i].origin, hist[i].forward, spot, &along);
		if (along < -24.0f)
			continue;
		if (d < min_ray_dist)
			min_ray_dist = d;
	}

	/* Allow a bit more angular slack while already active to cover fast mouse flicks + ping. */
	ray_thresh = was_local_active ? 88.0f : 48.0f;

	if (hit_dist <= 96.0f || min_ray_dist <= ray_thresh)
	{
		float local_score = (hit_dist < min_ray_dist) ? hit_dist : min_ray_dist;
		/* If another player's aim ray is clearly much closer, don't hijack their flashlight. */
		if (best_other_dist < 1e8f && best_other_dist + 20.0f < local_score && !was_local_active)
			return 0;
		return 1;
	}
	return 0;
}

void CL_FL_SmoothStep (float smooth_pos[3], const float target_pos[3], float dt_sec, float tau_sec, float snap_dist)
{
	float dist;
	float alpha;
	int i;

	if (dt_sec <= 0.0f || tau_sec <= 0.0f)
	{
		smooth_pos[0] = target_pos[0];
		smooth_pos[1] = target_pos[1];
		smooth_pos[2] = target_pos[2];
		return;
	}

	dist = Vec3Dist (smooth_pos, target_pos);
	if (snap_dist > 0.0f && dist > snap_dist)
	{
		smooth_pos[0] = target_pos[0];
		smooth_pos[1] = target_pos[1];
		smooth_pos[2] = target_pos[2];
		return;
	}

	alpha = 1.0f - expf (-dt_sec / tau_sec);
	if (alpha < 0.0f)
		alpha = 0.0f;
	else if (alpha > 1.0f)
		alpha = 1.0f;

	for (i = 0; i < 3; i++)
		smooth_pos[i] += alpha * (target_pos[i] - smooth_pos[i]);
}

int CL_FL_IsOtherPlayerCandidate (int entnum, int local_entnum, int sv_max_clients, int engine_max_clients,
	int same_frame, int modelindex, int solid, unsigned int effects, unsigned int renderfx, int has_playerskin)
{
	int cap = engine_max_clients;

	if (sv_max_clients > 0 && sv_max_clients < cap)
		cap = sv_max_clients;
	if (cap <= 1)
		return 0;
	if (entnum < 1 || entnum > cap || entnum == local_entnum)
		return 0;
	if (!same_frame)
		return 0;
	/* Kingpin players always use modelindex 255 and non-zero solid while alive;
	   explicitly reject EF_FLASHLIGHT (0x00200000) and RF_BEAM (0x80) entities too. */
	if (modelindex != 255 || solid == 0)
		return 0;
	if ((effects & 0x00200000u) || (renderfx & 128u))
		return 0;
	if (!has_playerskin)
		return 0;
	return 1;
}

int CL_FL_DecodeSpotOwner (int s_frame)
{
	unsigned int f = (unsigned int)s_frame;
	if ((f & CL_FL_FRAME_MASK) == CL_FL_FRAME_MAGIC)
	{
		int owner = (int)(f & CL_FL_OWNER_MASK);
		if (owner > 0)
			return owner;
	}
	return 0;
}

int CL_FL_MergeSpotCluster (float spots[][3], int owners[], int *count, int max_spots,
	const float origin[3], int owner, float merge_dist)
{
	int i, n;
	float merge_sq = (merge_dist > 0.0f) ? (merge_dist * merge_dist) : 0.0f;

	if (!spots || !owners || !count || !origin || max_spots <= 0)
		return 0;

	n = *count;
	if (n < 0)
		n = 0;
	if (n > max_spots)
		n = max_spots;

	if (owner > 0)
	{
		/* Tagged KPX server: strictly 1 spot per owner edict; overwrite with latest edict origin. */
		for (i = 0; i < n; i++)
		{
			if (owners[i] == owner)
			{
				spots[i][0] = origin[0];
				spots[i][1] = origin[1];
				spots[i][2] = origin[2];
				return 1;
			}
		}
	}
	else
	{
		/* Untagged legacy server (e.g. unpatched Crash per-ucmd G_Spawn bursts):
		 * merge spatially tight clusters within merge_dist so moving aim doesn't flood FL_MAX_SPOTS. */
		for (i = 0; i < n; i++)
		{
			float dx, dy, dz, d2;
			if (owners[i] != 0)
				continue;
			dx = spots[i][0] - origin[0];
			dy = spots[i][1] - origin[1];
			dz = spots[i][2] - origin[2];
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 <= merge_sq)
			{
				/* Keep the latest edict's origin (higher edict slot in Crash bursts is usually freshest) */
				spots[i][0] = origin[0];
				spots[i][1] = origin[1];
				spots[i][2] = origin[2];
				return 1;
			}
		}
	}

	if (n >= max_spots)
		return 0;

	spots[n][0] = origin[0];
	spots[n][1] = origin[1];
	spots[n][2] = origin[2];
	owners[n] = owner;
	*count = n + 1;
	return 1;
}

int CL_FL_ComputeStallShift (int raw_dt_ms, int pending_stall_ms, int is_paused, int was_paused, int local_missed)
{
	if (raw_dt_ms <= 0)
		return 0;
	if (is_paused || was_paused)
		return raw_dt_ms;
	if (pending_stall_ms > 0)
		return (pending_stall_ms < raw_dt_ms) ? pending_stall_ms : raw_dt_ms;
	if (raw_dt_ms > 180 && local_missed == 0)
		return raw_dt_ms - 16;
	return 0;
}

int CL_FL_ShouldDropLocal (int missed_snaps, int unseen_ms, int recent_off, int cull_likely)
{
	if (recent_off)
		return (missed_snaps >= 2 && unseen_ms >= 120) ? 1 : 0;
	if (cull_likely)
		return 0;
	return (missed_snaps >= 4 && unseen_ms >= 1800) ? 1 : 0;
}

int CL_View_BracketTimes (const int *times, int count, double render_ms, float max_extrap_ms,
	int *out_from_idx, int *out_to_idx, float *out_lerp)
{
	int i;

	if (!times || count <= 0 || !out_from_idx || !out_to_idx || !out_lerp)
		return 0;

	if (count == 1 || render_ms <= (double)times[0])
	{
		*out_from_idx = 0;
		*out_to_idx = 0;
		*out_lerp = 0.0f;
		return 1;
	}

	if (render_ms >= (double)times[count - 1])
	{
		int span = times[count - 1] - times[count - 2];
		float over = (float)(render_ms - (double)times[count - 1]);
		if (max_extrap_ms < 0.0f)
			max_extrap_ms = 0.0f;
		if (over > max_extrap_ms)
			over = max_extrap_ms;
		*out_from_idx = count - 2;
		*out_to_idx = count - 1;
		*out_lerp = (span > 0) ? (1.0f + over / (float)span) : 1.0f;
		return 1;
	}

	for (i = 0; i < count - 1; i++)
	{
		if (render_ms >= (double)times[i] && render_ms <= (double)times[i + 1])
		{
			int span = times[i + 1] - times[i];
			*out_from_idx = i;
			*out_to_idx = i + 1;
			*out_lerp = (span > 0) ? (float)((render_ms - (double)times[i]) / (double)span) : 1.0f;
			return 1;
		}
	}

	*out_from_idx = count - 2;
	*out_to_idx = count - 1;
	*out_lerp = 1.0f;
	return 1;
}

int CL_FL_ShouldDropExternal (int missed_snaps, int unseen_ms)
{
	return (missed_snaps >= 2 && unseen_ms >= 180) ? 1 : 0;
}

/* =========================================================================
   2. HURT DIRECTION INDICATOR
   ========================================================================= */

float CL_Hurt_NormAngle180 (float deg)
{
	float a = fmodf (deg, 360.0f);
	if (a > 180.0f)
		a -= 360.0f;
	if (a <= -180.0f)
		a += 360.0f;
	return a;
}

int CL_Hurt_YawFromKickDelta (float view_yaw, float d_pitch, float d_roll, float *out_attack_yaw)
{
	float fwd = -d_pitch;
	float right = d_roll;
	float mag = sqrtf (fwd * fwd + right * right);
	float rel_deg;

	if (mag < 0.08f)
		return 0;

	/* rel_deg: 0 = front, +90 = right, -90 = left, +/-180 = behind.
	   In Quake/Kingpin world yaw, turning right DECREASES yaw, so attack_yaw = view_yaw - rel_deg. */
	rel_deg = (float)(atan2 ((double)right, (double)fwd) * (180.0 / M_PI));
	if (out_attack_yaw)
		*out_attack_yaw = CL_Hurt_NormAngle180 (view_yaw - rel_deg);
	return 1;
}

int CL_Hurt_YawFromKickClean (float view_yaw, float kick_pitch, float kick_roll,
	const float vel[3], int recently_fired, float *out_attack_yaw)
{
	float vx = vel ? vel[0] : 0.0f;
	float vy = vel ? vel[1] : 0.0f;
	float xyspeed = sqrtf (vx * vx + vy * vy);
	float rad = (float)((double)view_yaw * (M_PI / 180.0));
	float cy = cosf (rad);
	float sy = sinf (rad);
	/* Kingpin horizontal forward = (cos, sin), right = (sin, -cos) */
	float v_fwd = vx * cy + vy * sy;
	float v_right = vx * sy - vy * cy;
	float p_clean, r_clean, mag, thresh;

	if (recently_fired)
		return 0;

	/* Subtract Kingpin's SV_CalcViewOffset run_pitch (0.002) and run_roll (0.005) */
	p_clean = kick_pitch - v_fwd * 0.002f;
	r_clean = kick_roll - v_right * 0.005f;
	mag = sqrtf (p_clean * p_clean + r_clean * r_clean);

	/* Reject walking bob (bob_pitch/bob_roll = 0.002 * xyspeed, up to ~0.7 deg at full run) */
	if (xyspeed < 20.0f)
		thresh = 0.18f;
	else
		thresh = 0.40f + xyspeed * 0.0032f;

	if (mag < thresh)
		return 0;

	return CL_Hurt_YawFromKickDelta (view_yaw, p_clean, r_clean, out_attack_yaw);
}

float CL_Hurt_ScoreShooter (const float victim_org[3], const float shooter_org[3],
	const float shooter_fwd[3], int has_fwd, int los_clear, int same_frame, int age_ms,
	int is_melee, int is_projectile, int has_blood_yaw, float blood_yaw, float *out_yaw)
{
	float dx, dy, dz, hdist, dist, yaw;
	float score = 0.0f;

	if (!victim_org || !shooter_org || !los_clear || age_ms < 0 || age_ms > 280)
		return 0.0f;

	dx = shooter_org[0] - victim_org[0];
	dy = shooter_org[1] - victim_org[1];
	dz = shooter_org[2] - victim_org[2];
	hdist = sqrtf (dx * dx + dy * dy);
	dist = sqrtf (dx * dx + dy * dy + dz * dz);

	if (hdist < 2.0f || dist > 3200.0f)
		return 0.0f;
	if (is_melee && dist > 160.0f)
		return 0.0f;
	if (is_projectile && dist > 180.0f)
		return 0.0f;

	yaw = CL_Hurt_NormAngle180 ((float)(atan2 ((double)dy, (double)dx) * (180.0 / M_PI)));

	/* Check horizontal aim alignment of shooter toward victim */
	if (has_fwd && shooter_fwd)
	{
		float flen = sqrtf (shooter_fwd[0] * shooter_fwd[0] + shooter_fwd[1] * shooter_fwd[1]);
		if (flen > 0.05f)
		{
			/* Direction from shooter to victim is (-dx, -dy) */
			float to_vx = -dx / hdist;
			float to_vy = -dy / hdist;
			float cos_yaw = (shooter_fwd[0] / flen) * to_vx + (shooter_fwd[1] / flen) * to_vy;
			float min_cos = (dist < 110.0f) ? 0.15f : 0.50f;
			if (cos_yaw < min_cos)
				return 0.0f;
			score += 55.0f * cos_yaw;
		}
		else
		{
			score += 20.0f;
		}
	}
	else
	{
		score += 25.0f;
	}

	if (same_frame)
		score += 110.0f;
	else
		score += 65.0f - (float)age_ms * 0.20f;

	if (!is_projectile)
		score += 20.0f;
	if (is_melee && dist < 120.0f)
		score += 18.0f;

	/* Mild proximity preference so closer threats win ties */
	score -= dist * 0.012f;

	/* Bonus when shooter's world direction agrees with body blood impact point */
	if (has_blood_yaw)
	{
		float diff = fabsf (CL_Hurt_NormAngle180 (yaw - blood_yaw));
		score += 22.0f * cosf ((float)((double)diff * (M_PI / 180.0)));
	}

	if (score <= 1.0f)
		score = 1.0f;
	if (out_yaw)
		*out_yaw = yaw;
	return score;
}

int CL_Hurt_YawFromWorldPoints (const float victim_org[3], const float source_org[3], float *out_attack_yaw)
{
	float dx = source_org[0] - victim_org[0];
	float dy = source_org[1] - victim_org[1];

	if (dx * dx + dy * dy < 1.0f)
		return 0;

	if (out_attack_yaw)
		*out_attack_yaw = CL_Hurt_NormAngle180 ((float)(atan2 ((double)dy, (double)dx) * (180.0 / M_PI)));
	return 1;
}

float CL_Hurt_RelativeAngle (float view_yaw, float attack_yaw)
{
	return CL_Hurt_NormAngle180 (view_yaw - attack_yaw);
}

float CL_Hurt_EdgeWeight (float rel_deg, float sample_x, float sample_y)
{
	float rad = (float)((double)rel_deg * (M_PI / 180.0));
	float tx = sinf (rad);
	float ty = -cosf (rad);
	float len = sqrtf (sample_x * sample_x + sample_y * sample_y);
	float dot, w;

	if (len < 1e-5f)
		return 0.0f;

	dot = (sample_x / len) * tx + (sample_y / len) * ty;
	if (dot <= 0.18f)
		return 0.0f;

	w = (dot - 0.18f) / 0.82f;
	if (w > 1.0f)
		w = 1.0f;
	/* Focused lobe with smooth falloff around corners */
	return powf (w, 2.2f);
}

float CL_Hurt_FadeAlpha (int age_ms, int duration_ms, float peak_intensity)
{
	float t, fade;

	if (age_ms < 0 || duration_ms <= 0 || age_ms >= duration_ms || peak_intensity <= 0.0f)
		return 0.0f;

	if (peak_intensity > 1.0f)
		peak_intensity = 1.0f;

	/* Crisp 35ms punch-in so hits feel immediate, then smooth ease-out decay */
	if (age_ms < 35)
		fade = 0.55f + 0.45f * ((float)age_ms / 35.0f);
	else
	{
		t = (float)(age_ms - 35) / (float)(duration_ms - 35);
		if (t < 0.0f)
			t = 0.0f;
		else if (t > 1.0f)
			t = 1.0f;
		fade = powf (1.0f - t, 1.65f);
	}

	return peak_intensity * fade;
}

/* =========================================================================
   3. PLAYER-RELEVANT KILL NOTIFICATIONS
   ========================================================================= */

static void CleanLine (const char *src, char *dst, size_t dst_size)
{
	size_t n = 0;
	const unsigned char *p = (const unsigned char *)src;

	if (!dst || dst_size == 0)
		return;
	dst[0] = 0;
	if (!src)
		return;

	/* Skip leading control bytes (\1, \2, whitespace) */
	while (*p && ((*p & 0x7f) <= ' '))
		p++;

	while (*p && n + 1 < dst_size)
	{
		unsigned char c = (unsigned char)(*p & 0x7f);
		if (c == '\r' || c == '\n')
			break;
		if (c >= 32)
			dst[n++] = (char)c;
		p++;
	}
	while (n > 0 && dst[n - 1] == ' ')
		n--;
	dst[n] = 0;
}

static int IsBoundaryAfter (char c)
{
	return (c == '\0' || c == ' ' || c == '\'' || c == '.' || c == '!' || c == ',' || c == ';' || c == ':');
}

static int HasSubstring (const char *hay, const char *needle)
{
	return (hay && needle && strstr (hay, needle) != NULL);
}

static int StartsWithWord (const char *s, const char *word)
{
	size_t n = strlen (word);
	return (strncmp (s, word, n) == 0 && (s[n] == ' ' || s[n] == '\0' || s[n] == '.' || s[n] == '!'));
}

static int ParseIntToken (const char **pp, int *out_val)
{
	const char *p = *pp;
	int neg = 0;
	int val = 0;
	int digits = 0;

	while (*p == ' ')
		p++;
	if (*p == '-')
	{
		neg = 1;
		p++;
	}
	while (*p >= '0' && *p <= '9')
	{
		if (digits < 7)
			val = val * 10 + (*p - '0');
		digits++;
		p++;
	}
	if (digits == 0)
		return 0;
	if (*p != '\0' && *p != ' ' && *p != '.' && *p != '!')
		return 0;
	if (out_val)
		*out_val = neg ? -val : val;
	*pp = p;
	return 1;
}

int CL_ParseKillerStats (const char *msg, cl_kill_stats_t *out)
{
	char			clean[512];
	const char		*had = NULL;
	const char		*scan;
	const char		*p;
	size_t			klen;
	cl_kill_stats_t	tmp;
	int				any_stat = 0;

	if (!msg)
		return 0;

	CleanLine (msg, clean, sizeof(clean));
	if (!clean[0])
		return 0;

	/* Find the LAST occurrence of " had " so player names containing "had" still parse cleanly */
	scan = clean;
	while ((scan = strstr (scan, " had ")) != NULL)
	{
		had = scan;
		scan += 5;
	}
	if (!had || had == clean)
		return 0;

	memset (&tmp, 0, sizeof(tmp));
	klen = (size_t)(had - clean);
	while (klen > 0 && clean[klen - 1] == ' ')
		klen--;
	if (klen == 0)
		return 0;
	if (klen >= sizeof(tmp.killer_name))
		klen = sizeof(tmp.killer_name) - 1;
	memcpy (tmp.killer_name, clean, klen);
	tmp.killer_name[klen] = 0;

	p = had + 5;
	while (*p == ' ')
		p++;
	if (!*p)
		return 0;

	/* Format 1: classic MonkeyMod "<killer> had <N> health" */
	{
		const char *p1 = p;
		int hp = 0;
		if (ParseIntToken (&p1, &hp))
		{
			while (*p1 == ' ')
				p1++;
			if (strncmp (p1, "health", 6) == 0)
			{
				p1 += 6;
				while (*p1 == ' ' || *p1 == '.' || *p1 == '!')
					p1++;
				if (*p1 == '\0')
				{
					tmp.has_health = 1;
					tmp.health = hp;
					if (out)
						*out = tmp;
					return 1;
				}
			}
		}
	}

	/* Format 2: compact KPX / vanilla merged line:
	   "+ <hp>", "LH/HH <val>", "LB/HB <val>", "LL/HL <val>" in any subset */
	while (*p)
	{
		int val = 0;
		while (*p == ' ')
			p++;
		if (!*p)
			break;

		if (*p == '+' && (p[1] == ' ' || p[1] == '-' || (p[1] >= '0' && p[1] <= '9')))
		{
			p++;
			if (!ParseIntToken (&p, &val))
				return 0;
			tmp.has_health = 1;
			tmp.health = val;
			any_stat = 1;
		}
		else if ((p[0] == 'L' || p[0] == 'H') && (p[1] == 'H' || p[1] == 'B' || p[1] == 'L')
			&& (p[2] == ' ' || (p[2] >= '0' && p[2] <= '9')))
		{
			int tier = (p[0] == 'H') ? CL_ARMOR_HEAVY : CL_ARMOR_LIGHT;
			char slot = p[1];
			p += 2;
			if (!ParseIntToken (&p, &val))
				return 0;
			if (val > 0)
			{
				if (slot == 'H')
				{
					tmp.head_type = tier;
					tmp.head_val = val;
				}
				else if (slot == 'B')
				{
					tmp.body_type = tier;
					tmp.body_val = val;
				}
				else
				{
					tmp.legs_type = tier;
					tmp.legs_val = val;
				}
				any_stat = 1;
			}
		}
		else
		{
			return 0;
		}
	}

	if (!any_stat)
		return 0;

	if (out)
		*out = tmp;
	return 1;
}

static int IsNonObituaryStatus (const char *clean, size_t after_first_name)
{
	const char *rest;

	/* Filter known non-kill PRINT_MEDIUM messages in Kingpin / MonkeyMod / KPX */
	if (CL_ParseKillerStats (clean, NULL))
		return 1;
	if (clean[0] == '$')
		return 1;
	if (strcmp (clean, "You received a bonus hit") == 0)
		return 1;
	if (StartsWithWord (clean, "You") || StartsWithWord (clean, "Server")
		|| StartsWithWord (clean, "Match") || StartsWithWord (clean, "Warmup")
		|| StartsWithWord (clean, "Round") || StartsWithWord (clean, "Vote")
		|| StartsWithWord (clean, "VOTE") || strncmp (clean, "[KPX]", 5) == 0)
		return 1;
	if (HasSubstring (clean, " deposited $") || HasSubstring (clean, " stole $")
		|| HasSubstring (clean, " returned to ") || HasSubstring (clean, "'s safe")
		|| HasSubstring (clean, " dropped ") || HasSubstring (clean, " picked up ")
		|| HasSubstring (clean, " has requested ") || HasSubstring (clean, " vote ")
		|| HasSubstring (clean, " voted ") || HasSubstring (clean, " became a spectator")
		|| HasSubstring (clean, " entered the game") || HasSubstring (clean, " fled the scene")
		|| HasSubstring (clean, " checked out") || HasSubstring (clean, " was kicked")
		|| HasSubstring (clean, " timed out") || HasSubstring (clean, " changed name"))
		return 1;

	if (after_first_name > 0 && clean[after_first_name] == ' ')
	{
		rest = clean + after_first_name + 1;
		if (StartsWithWord (rest, "connected")
			|| StartsWithWord (rest, "disconnected")
			|| StartsWithWord (rest, "entered")
			|| StartsWithWord (rest, "left")
			|| StartsWithWord (rest, "joined")
			|| StartsWithWord (rest, "switched")
			|| StartsWithWord (rest, "changed")
			|| StartsWithWord (rest, "became")
			|| StartsWithWord (rest, "fled")
			|| StartsWithWord (rest, "checked")
			|| StartsWithWord (rest, "is"))
			return 1;
	}
	return 0;
}

int CL_IsDeathMessage (const char *msg, int is_print_medium)
{
	char clean[512];

	if (!is_print_medium || !msg)
		return 0;

	CleanLine (msg, clean, sizeof(clean));
	if (!clean[0])
		return 0;

	if (IsNonObituaryStatus (clean, 0))
		return 0;

	return 1;
}

static int EndsWithCI (const char *s, size_t len, const char *suffix)
{
	size_t slen = strlen (suffix);
	size_t i;

	if (len <= slen)
		return 0;
	for (i = 0; i < slen; i++)
	{
		if (tolower ((unsigned char)s[len - slen + i]) != tolower ((unsigned char)suffix[i]))
			return 0;
	}
	return 1;
}

int CL_IsServerConnectMessage (const char *msg)
{
	char		clean[512];
	const char	*raw = msg;
	const char	*p;
	size_t		len;

	if (!msg || !msg[0])
		return 0;

	/* Inspect raw prefix before trimming spaces so MonkeyMod/Crash chat prefixes stay distinct */
	while (*raw == '\r' || *raw == '\n')
		raw++;
	if (*raw == '>' || *raw == '(')
		return 0;
	if (*raw == ':' && strstr (raw + 1, ": ") != NULL)
		return 0;

	/* Reject multi-line fragments */
	{
		const char *nl = strchr (raw, '\n');
		if (nl && nl[1] != '\0' && !(nl[1] == '\r' && nl[2] == '\0'))
			return 0;
	}

	CleanLine (msg, clean, sizeof(clean));
	len = strlen (clean);
	if (len < 11)
		return 0;

	/* Reject player chat / radio lines ("name: ...", "(name):RADIO: ...") */
	if (strstr (clean, ": ") != NULL || strstr (clean, "):RADIO:") != NULL
		|| strncmp (clean, "RADIO:", 6) == 0)
		return 0;

	/* Connection lifecycle suffixes sent over PRINT_CHAT */
	if (EndsWithCI (clean, len, " connected")
		|| EndsWithCI (clean, len, " is connecting")
		|| EndsWithCI (clean, len, " is connecting...")
		|| EndsWithCI (clean, len, " is reconnecting")
		|| EndsWithCI (clean, len, " cancelled connecting")
		|| EndsWithCI (clean, len, " checked out")
		|| EndsWithCI (clean, len, " disconnected")
		|| EndsWithCI (clean, len, " entered the game")
		|| EndsWithCI (clean, len, " left the game"))
		return 1;

	/* "<name> connected from <country>" / "<name> (<ip>) connected from <country>" */
	p = strstr (clean, " connected from ");
	if (p && p > clean && p[16] != '\0')
		return 1;

	return 0;
}

int CL_ObitClassify (const char *msg, const char *player_name)
{
	char	clean[512];
	char	name[128];
	size_t	nlen, mlen;
	const char *p;

	CleanLine (msg, clean, sizeof(clean));
	CleanLine (player_name, name, sizeof(name));

	nlen = strlen (name);
	mlen = strlen (clean);
	if (nlen == 0 || mlen <= nlen + 1)
		return CL_NOTIFY_NORMAL;

	/* Check victim first: Kingpin obituaries always start with "<victim> <verb>..." */
	if (strncmp (clean, name, nlen) == 0 && (clean[nlen] == ' ' || (clean[nlen] == '\'' && clean[nlen + 1] == 's' && clean[nlen + 2] == ' ')))
	{
		if (IsNonObituaryStatus (clean, nlen))
			return CL_NOTIFY_NORMAL;
		return CL_NOTIFY_VICTIM;
	}

	if (IsNonObituaryStatus (clean, 0))
		return CL_NOTIFY_NORMAL;

	/* Check killer: local player's name appears after victim + verb with clean token boundaries */
	p = clean + 1;
	while ((p = strstr (p, name)) != NULL)
	{
		char before = *(p - 1);
		char after = p[nlen];
		if (before == ' ' && IsBoundaryAfter (after))
			return CL_NOTIFY_KILLER;
		p++;
	}

	return CL_NOTIFY_NORMAL;
}

static int ObitCharEqCI (char raw_a, char raw_b)
{
	unsigned char a = (unsigned char)(raw_a & 0x7f);
	unsigned char b = (unsigned char)(raw_b & 0x7f);
	if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
	if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
	return a == b;
}

static int ObitStrEqCI (const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		if (!ObitCharEqCI (*a, *b))
			return 0;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0);
}

static int ObitMatchAtCI (const char *line, int line_len, int pos, const char *name, int nlen)
{
	int k;
	if (pos < 0 || nlen <= 0 || pos + nlen > line_len)
		return 0;
	for (k = 0; k < nlen; k++)
	{
		if (!ObitCharEqCI (line[pos + k], name[k]))
			return 0;
	}
	return 1;
}

static int ObitIsPossessiveAfter (const char *line, int line_len, int end_pos)
{
	unsigned char c0, c1, c2;
	if (end_pos + 1 >= line_len)
		return 0;
	c0 = (unsigned char)(line[end_pos] & 0x7f);
	c1 = (unsigned char)(line[end_pos + 1] & 0x7f);
	if (c0 != '\'' || (c1 != 's' && c1 != 'S'))
		return 0;
	if (end_pos + 2 == line_len)
		return 1;
	c2 = (unsigned char)(line[end_pos + 2] & 0x7f);
	return (c2 == ' ' || c2 == '.' || c2 == '!' || c2 == ',' || c2 == '?');
}

static int ObitIsEndOfLineAfter (const char *line, int line_len, int end_pos)
{
	int k;
	for (k = end_pos; k < line_len; k++)
	{
		unsigned char c = (unsigned char)(line[k] & 0x7f);
		if (c != ' ' && c != '.' && c != '!' && c != '\r' && c != '\n')
			return 0;
	}
	return 1;
}

static int ObitHasKillerPrepBefore (const char *line, int pos)
{
	static const char *const preps[] = { " by ", " to ", " with ", " from ", " of " };
	int i;

	for (i = 0; i < (int)(sizeof(preps) / sizeof(preps[0])); i++)
	{
		int plen = (int)strlen (preps[i]);
		if (pos >= plen && ObitMatchAtCI (line, pos, pos - plen, preps[i], plen))
			return 1;
	}
	return 0;
}

int CL_ObitResolveNameSpans (const char *line, int line_len,
	const char *local_player_name,
	const cl_obit_player_t *players, int num_players,
	cl_obit_span_t out_spans[2])
{
	char	clean_line[512];
	char	clean_local[128];
	int		i, start0, pos, k_search;
	int		v_idx = -1, v_len = 0;
	int		k_idx = -1, k_pos = -1, k_len = 0, k_prio = 0;
	int		span_count = 0;

	if (!line || line_len <= 0 || !players || num_players <= 0 || !out_spans)
		return 0;

	if (line_len > 511)
		line_len = 511;
	for (i = 0; i < line_len; i++)
		clean_line[i] = (char)(line[i] & 0x7f);
	clean_line[line_len] = 0;

	/* Belt-and-suspenders: clean local player name for self-involvement exclusion */
	clean_local[0] = 0;
	if (local_player_name && local_player_name[0])
		CleanLine (local_player_name, clean_local, sizeof(clean_local));

	start0 = 0;
	while (start0 < line_len && (unsigned char)(line[start0] & 0x7f) == ' ')
		start0++;
	if (start0 >= line_len)
		return 0;

	/* 1. Victim at start of line: longest matching player name on a clean boundary */
	for (i = 0; i < num_players; i++)
	{
		int nlen;
		if (!players[i].name || !players[i].name[0])
			continue;
		nlen = (int)strlen (players[i].name);
		if (nlen <= v_len || start0 + nlen > line_len)
			continue;
		if (!ObitMatchAtCI (line, line_len, start0, players[i].name, nlen))
			continue;
		if (start0 + nlen == line_len
			|| (unsigned char)(line[start0 + nlen] & 0x7f) == ' '
			|| ObitIsPossessiveAfter (line, line_len, start0 + nlen))
		{
			v_idx = i;
			v_len = nlen;
		}
	}

	/* Check local player as victim using same longest-match rule (even if not in players[]) */
	if (clean_local[0])
	{
		int llen = (int)strlen (clean_local);
		if (v_idx >= 0 && ObitStrEqCI (players[v_idx].name, clean_local))
			return 0;
		if (llen > v_len && ObitMatchAtCI (line, line_len, start0, clean_local, llen)
			&& (start0 + llen == line_len
				|| (unsigned char)(line[start0 + llen] & 0x7f) == ' '
				|| ObitIsPossessiveAfter (line, line_len, start0 + llen)))
		{
			return 0;
		}
	}

	/* Advance past victim (+ optional 's possessive) + at least one verb/noun token before searching for killer */
	if (v_idx >= 0)
	{
		k_search = start0 + v_len;
		if (ObitIsPossessiveAfter (line, line_len, k_search))
			k_search += 2;
		while (k_search < line_len && (unsigned char)(line[k_search] & 0x7f) == ' ')
			k_search++;
		while (k_search < line_len && (unsigned char)(line[k_search] & 0x7f) != ' ')
			k_search++;
		while (k_search < line_len && (unsigned char)(line[k_search] & 0x7f) == ' ')
			k_search++;
	}
	else
	{
		k_search = start0;
		while (k_search < line_len && (unsigned char)(line[k_search] & 0x7f) != ' ')
			k_search++;
		while (k_search < line_len && (unsigned char)(line[k_search] & 0x7f) == ' ')
			k_search++;
	}

	/* 2. Killer after victim + verb: prefer possessive ('s), then end-of-line, then prep fallback */
	for (pos = k_search; pos < line_len; pos++)
	{
		if (pos <= 0 || (unsigned char)(line[pos - 1] & 0x7f) != ' ')
			continue;

		/* Include local player in the same (prio, len, pos) tournament so a shorter
		   local name like "Bob" doesn't falsely veto a longer killer like "Bob Jr". */
		if (clean_local[0])
		{
			int llen = (int)strlen (clean_local);
			if (llen > 0 && ObitMatchAtCI (line, line_len, pos, clean_local, llen))
			{
				int lprio = 0;
				if (ObitIsPossessiveAfter (line, line_len, pos + llen))
					lprio = 3;
				else if (ObitIsEndOfLineAfter (line, line_len, pos + llen))
					lprio = 2;
				else if ((pos + llen < line_len && (unsigned char)(line[pos + llen] & 0x7f) == ' ')
					&& ObitHasKillerPrepBefore (line, pos))
					lprio = 1;
				if (lprio > 0 && (lprio > k_prio
					|| (lprio == k_prio && llen > k_len)
					|| (lprio == k_prio && llen == k_len && pos > k_pos)))
				{
					k_prio = lprio;
					k_idx = -2;
					k_pos = pos;
					k_len = llen;
				}
			}
		}

		for (i = 0; i < num_players; i++)
		{
			int nlen, prio = 0;
			if (!players[i].name || !players[i].name[0])
				continue;
			nlen = (int)strlen (players[i].name);
			if (nlen <= 0 || pos + nlen > line_len)
				continue;
			if (!ObitMatchAtCI (line, line_len, pos, players[i].name, nlen))
				continue;

			if (ObitIsPossessiveAfter (line, line_len, pos + nlen))
				prio = 3;
			else if (ObitIsEndOfLineAfter (line, line_len, pos + nlen))
				prio = 2;
			else if ((pos + nlen < line_len && (unsigned char)(line[pos + nlen] & 0x7f) == ' ')
				&& ObitHasKillerPrepBefore (line, pos))
				prio = 1;

			if (prio == 0)
				continue;

			if (prio > k_prio
				|| (prio == k_prio && nlen > k_len)
				|| (prio == k_prio && nlen == k_len && pos > k_pos))
			{
				k_prio = prio;
				k_idx = i;
				k_pos = pos;
				k_len = nlen;
			}
		}
	}

	if (k_idx == -2 || (k_idx >= 0 && clean_local[0] && ObitStrEqCI (players[k_idx].name, clean_local)))
		return 0;

	/* Final fallback against CL_ObitClassify when neither victim nor killer matched a longer player */
	if (v_idx < 0 && k_idx < 0 && clean_local[0] && CL_ObitClassify (clean_line, clean_local) != CL_NOTIFY_NORMAL)
		return 0;

	if (v_idx >= 0 && players[v_idx].team_color != 0)
	{
		out_spans[span_count].start = start0;
		out_spans[span_count].len = v_len;
		out_spans[span_count].team_color = players[v_idx].team_color;
		span_count++;
	}
	if (k_idx >= 0 && players[k_idx].team_color != 0)
	{
		out_spans[span_count].start = k_pos;
		out_spans[span_count].len = k_len;
		out_spans[span_count].team_color = players[k_idx].team_color;
		span_count++;
	}

	return span_count;
}

int CL_NotifySelectLines (const cl_notify_cand_t *cands, int count, int max_visible,
	int normal_life_ms, int highlight_life_ms, int pin_min_ms, int *out_ids)
{
	int live_idx[256];
	int live_count = 0;
	int pinned_idx[64];
	int pinned_count = 0;
	int i, tail_start, pinned_take, pinned_skip, tail_slots, tail_begin, out_n = 0;

	if (!cands || !out_ids || count <= 0 || max_visible <= 0)
		return 0;
	if (max_visible > 32)
		max_visible = 32;

	/* Collect all non-expired lines in chronological order (keep at most the newest 256) */
	for (i = 0; i < count; i++)
	{
		int life = (cands[i].kind != CL_NOTIFY_NORMAL) ? highlight_life_ms : normal_life_ms;
		if (cands[i].age_ms < 0 || cands[i].age_ms > life)
			continue;
		if (live_count < 256)
			live_idx[live_count++] = i;
		else
		{
			memmove (live_idx, live_idx + 1, sizeof(live_idx[0]) * 255);
			live_idx[255] = i;
		}
	}

	if (live_count <= max_visible)
	{
		for (i = 0; i < live_count; i++)
			out_ids[out_n++] = cands[live_idx[i]].line_id;
		return out_n;
	}

	/* Lines that would have scrolled past the top of the normal sliding window */
	tail_start = live_count - max_visible;
	for (i = 0; i < tail_start; i++)
	{
		const cl_notify_cand_t *c = &cands[live_idx[i]];
		if (c->kind != CL_NOTIFY_NORMAL && c->age_ms < pin_min_ms)
		{
			if (pinned_count < 64)
				pinned_idx[pinned_count++] = live_idx[i];
			else
			{
				memmove (pinned_idx, pinned_idx + 1, sizeof(pinned_idx[0]) * 63);
				pinned_idx[63] = live_idx[i];
			}
		}
	}

	/* Pin protected kill/death lines at the top (keep newest if more than max_visible) */
	pinned_take = pinned_count;
	pinned_skip = 0;
	if (pinned_take > max_visible)
	{
		pinned_skip = pinned_take - max_visible;
		pinned_take = max_visible;
	}
	for (i = 0; i < pinned_take; i++)
		out_ids[out_n++] = cands[pinned_idx[pinned_skip + i]].line_id;

	/* Fill remaining lower slots with the newest live lines */
	tail_slots = max_visible - out_n;
	if (tail_slots > 0)
	{
		tail_begin = live_count - tail_slots;
		if (tail_begin < 0)
			tail_begin = 0;
		for (i = tail_begin; i < live_count; i++)
			out_ids[out_n++] = cands[live_idx[i]].line_id;
	}

	return out_n;
}

/* ---- 4. Crash Pre-Round Hold Countdown & Last-Alive Team Counter Glow ---- */

int CL_CrashHold_Eval (int rem_ms, int total_ms, int elapsed_ms,
	int *out_disp_sec, float *out_frac, float *out_pop)
{
	int		live_rem, disp_sec, sub_ms;
	float	frac, pop;

	if (rem_ms <= 0 || elapsed_ms < 0 || elapsed_ms > 15000)
		return 0;

	live_rem = rem_ms - elapsed_ms;
	if (live_rem <= 0)
		return 0;

	if (total_ms < rem_ms)
		total_ms = rem_ms;
	if (total_ms <= 0)
		total_ms = 1000;

	disp_sec = (live_rem + 999) / 1000;
	if (disp_sec < 1)
		disp_sec = 1;

	frac = (float)live_rem / (float)total_ms;
	if (frac < 0.0f) frac = 0.0f;
	else if (frac > 1.0f) frac = 1.0f;

	/* Subtle pop accent during the first 220ms of each integer second tick */
	sub_ms = disp_sec * 1000 - live_rem;
	if (sub_ms < 0) sub_ms = 0;
	if (sub_ms < 220)
	{
		float t = 1.0f - (float)sub_ms / 220.0f;
		pop = t * t;
	}
	else
	{
		pop = 0.0f;
	}

	if (out_disp_sec) *out_disp_sec = disp_sec;
	if (out_frac) *out_frac = frac;
	if (out_pop) *out_pop = pop;
	return 1;
}

int CL_CrashLastAlive_Eval (int is_crash, int enabled, int is_alive_normal,
	int local_team, int alive_ally, int alive_enemy, int bomb_planted, int round_over,
	int realtime_ms, float *out_pulse)
{
	const float	two_pi_hz = 6.2831853f * 3.0f * 0.001f; /* 3.0 Hz fast urgent pulse */
	float		s, pulse;

	if (out_pulse)
		*out_pulse = 0.0f;
	if (!is_crash || !enabled || !is_alive_normal || round_over)
		return 0;
	if (local_team != 1 && local_team != 2)
		return 0;
	if (alive_ally != 1)
		return 0;
	if (alive_enemy <= 0 && !bomb_planted)
		return 0;

	/* Smoothstep-shaped 3 Hz sine wave: crisp bright surge + clean smooth fade */
	s = 0.5f + 0.5f * sinf ((float)realtime_ms * two_pi_hz);
	if (s < 0.0f) s = 0.0f;
	else if (s > 1.0f) s = 1.0f;
	pulse = s * s * (3.0f - 2.0f * s);
	if (out_pulse)
		*out_pulse = pulse;
	return 1;
}

int CL_CrashParseLegacyAlivePair (const char *str, int *out_ally, int *out_enemy)
{
	const char	*p = str;
	int			a = 0, b = 0, da = 0, db = 0;

	if (!p || !p[0])
		return 0;
	while (*p == ' ')
		p++;
	while (*p >= '0' && *p <= '9')
	{
		a = a * 10 + (*p - '0');
		da++;
		if (da > 2) return 0;
		p++;
	}
	if (da == 0 || p[0] != ' ' || (p[1] != 'v' && p[1] != 'V') || p[2] != ' ')
		return 0;
	p += 3;
	while (*p >= '0' && *p <= '9')
	{
		b = b * 10 + (*p - '0');
		db++;
		if (db > 2) return 0;
		p++;
	}
	if (db == 0)
		return 0;
	while (*p == ' ')
		p++;
	if (*p != '\0')
		return 0;

	if (out_ally) *out_ally = a;
	if (out_enemy) *out_enemy = b;
	return 1;
}

/* ---- 5. Bot Player Name & Inline '+' Icon Detection ---- */

int CL_BotIsPlayerName (const char *name)
{
	if (!name)
		return 0;
	return ((name[0] & 0x7f) == '+' && (unsigned char)(name[1] & 0x7f) > ' ') ? 1 : 0;
}

static int BotIsBoundaryAfter (unsigned char c)
{
	return (c == 0 || c == ' ' || c == '\t' || c == '\'' || c == ':'
		|| c == ')' || c == ']' || c == '}' || c == ',' || c == '.'
		|| c == '!' || c == '?' || c == '"' || c == ';') ? 1 : 0;
}

static int BotMatchMaskedCI (const char *text, int pos, const char *name, int count)
{
	int k;

	for (k = 0; k < count; k++)
	{
		int a = tolower ((unsigned char)(text[pos + k] & 0x7f));
		int b = tolower ((unsigned char)(name[k] & 0x7f));
		if (a != b)
			return 0;
	}
	return 1;
}

/* Accepts closing bracket right before '+' ONLY when it closes a valid chat tag
   like "(dead)", "(TEAM)", "[SPEC]", "{dead}" — containing at least one ASCII
   letter and no math operators ('+', '*', '/', '=') — so "(1+2)+3" and "(a+b)+c"
   never false-positive even if a bot name followed. */
static int BotIsTagPrefixBefore (const char *text, int close_pos)
{
	unsigned char	close_ch = (unsigned char)(text[close_pos] & 0x7f);
	unsigned char	open_ch;
	int				k, has_alpha = 0;
	int				min_k = close_pos - 24;

	if (close_ch == ')') open_ch = '(';
	else if (close_ch == ']') open_ch = '[';
	else if (close_ch == '}') open_ch = '{';
	else return 0;

	if (min_k < 0)
		min_k = 0;

	for (k = close_pos - 1; k >= min_k; k--)
	{
		unsigned char c = (unsigned char)(text[k] & 0x7f);
		if (c == open_ch)
			return has_alpha ? 1 : 0;
		if (c == '+' || c == '*' || c == '/' || c == '=')
			return 0;
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
			has_alpha = 1;
	}
	return 0;
}

int CL_BotIsPlusInText (const char *text, int pos, int len,
	const char *const *bot_names, int num_bots)
{
	int	i;
	int	dead_tag_after = 0;

	if (!text || !bot_names || num_bots <= 0 || pos < 0 || pos + 1 >= len)
		return 0;
	if ((text[pos] & 0x7f) != '+')
		return 0;
	if ((unsigned char)(text[pos + 1] & 0x7f) <= ' ')
		return 0;

	if (pos > 0)
	{
		unsigned char prev = (unsigned char)(text[pos - 1] & 0x7f);
		if (prev != ' ' && prev != '\t' && prev != '(' && prev != '[' && prev != '{'
			&& prev != ':' && prev != '>' && prev != '"' && prev != '\'')
		{
			if (!((prev == ')' || prev == ']' || prev == '}') && BotIsTagPrefixBefore (text, pos - 1)))
				return 0;
		}
	}

	if (pos + 7 < len
		&& (BotMatchMaskedCI (text, pos + 1, "(dead)", 6)
			|| BotMatchMaskedCI (text, pos + 1, "[dead]", 6)))
	{
		dead_tag_after = 1;
	}

	for (i = 0; i < num_bots; i++)
	{
		const char	*bname = bot_names[i];
		int			blen;

		if (!CL_BotIsPlayerName (bname))
			continue;
		blen = (int)strlen (bname);
		if (blen < 2)
			continue;

		/* Full bot name match */
		if (pos + blen <= len && BotMatchMaskedCI (text, pos, bname, blen))
		{
			if (pos + blen == len || BotIsBoundaryAfter ((unsigned char)(text[pos + blen] & 0x7f)))
				return 1;
		}

		/* Rare prefix-after-plus format such as "+(dead)Bot" */
		if (dead_tag_after)
		{
			int rest = pos + 7;
			int tail_len = blen - 1;
			if (rest < len && (text[rest] & 0x7f) == ' ')
				rest++;
			if (rest + tail_len <= len && BotMatchMaskedCI (text, rest, bname + 1, tail_len))
			{
				if (rest + tail_len == len || BotIsBoundaryAfter ((unsigned char)(text[rest + tail_len] & 0x7f)))
					return 1;
			}
		}

		/* Scoreboard-truncated bot name match (13-char ds/dt/dmstr or 12-char ctf field) */
		if (blen > 13 && pos + 13 <= len && BotMatchMaskedCI (text, pos, bname, 13))
		{
			if (pos + 13 == len || (text[pos + 13] & 0x7f) == ' ')
				return 1;
		}
		if (blen > 12 && pos + 12 <= len && BotMatchMaskedCI (text, pos, bname, 12))
		{
			if (pos + 12 == len || (text[pos + 12] & 0x7f) == ' ')
				return 1;
		}
	}

	return 0;
}

/* ---- 6. Crash Vector Radar Visibility & Spectator Flags ---- */

int CL_CrashRadar_ShouldDraw (int opt_enabled, int kpx_opts_enabled,
	int radar_valid, int age_ms, int timeout_ms,
	int is_active, int frame_valid, int hide_hud,
	int is_pm_freeze, int is_chase_pmove, int cradar_flags,
	int has_winner_banner)
{
	if (!opt_enabled || !kpx_opts_enabled || !radar_valid)
		return 0;
	if (timeout_ms <= 0 || age_ms < 0 || age_ms > timeout_ms)
		return 0;
	if (!is_active || !frame_valid || hide_hud || has_winner_banner)
		return 0;
	if (is_pm_freeze && !is_chase_pmove && !(cradar_flags & CL_CRADAR_FLAG_CHASING))
		return 0;
	return 1;
}

/* ---- 6b. Bagman End-of-Match Winner Banner Intermission Gating ---- */

static int bm_strnicmp_ascii (const char *a, const char *b, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
	{
		unsigned char ca = (unsigned char)a[i];
		unsigned char cb = (unsigned char)b[i];
		int la = (ca >= 'A' && ca <= 'Z') ? (ca - 'A' + 'a') : ca;
		int lb = (cb >= 'A' && cb <= 'Z') ? (cb - 'A' + 'a') : cb;
		if (la != lb || !ca || !cb)
			return la - lb;
	}
	return 0;
}

static int bm_strcontainsi_ascii (const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		if (bm_strnicmp_ascii (hay, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static int bm_strendsi_ascii (const char *s, size_t slen, const char *suffix)
{
	size_t suflen = strlen (suffix);

	if (slen < suflen)
		return 0;
	return bm_strnicmp_ascii (s + slen - suflen, suffix, suflen) == 0;
}

static int bm_line_is_non_intermission (const char *line, size_t len)
{
	while (len > 0 && (unsigned char)*line <= ' ')
	{
		line++;
		len--;
	}
	while (len > 0 && (unsigned char)line[len - 1] <= ' ')
		len--;
	if (len == 0)
		return 0;

	/* Exact/prefix server prompts emitted only outside real end-of-match intermission */
	if (len >= 8 && bm_strnicmp_ascii (line, "chasing ", 8) == 0 && bm_strendsi_ascii (line, len, " mode"))
		return 1;
	if (len >= 21 && bm_strnicmp_ascii (line, "press fire to respawn", 21) == 0)
		return 1;
	if (len >= 21 && bm_strnicmp_ascii (line, "press fire when ready", 21) == 0)
		return 1;
	if (len >= 27 && bm_strnicmp_ascii (line, "the game will start shortly", 27) == 0)
		return 1;
	if (len >= 45 && bm_strnicmp_ascii (line, "press the corresponding number to join a team", 45) == 0)
		return 1;
	if (len >= 19 && bm_strnicmp_ascii (line, "you are a spectator", 19) == 0)
		return 1;
	if (len >= 22 && bm_strnicmp_ascii (line, "spectating is disabled", 22) == 0)
		return 1;
	if (len >= 21 && bm_strnicmp_ascii (line, "hit activate to chase", 21) == 0)
		return 1;
	if (len >= 23 && bm_strnicmp_ascii (line, "[hit activate to chase]", 23) == 0)
		return 1;
	if (len >= 33 && bm_strnicmp_ascii (line, "hit a weapon key to join the game", 33) == 0)
		return 1;
	if (len >= 22 && bm_strnicmp_ascii (line, "this server is running", 22) == 0)
		return 1;
	if (len >= 19 && bm_strnicmp_ascii (line, "in match setup mode", 19) == 0)
		return 1;
	if (len >= 29 && bm_strnicmp_ascii (line, "and a match is about to start", 29) == 0)
		return 1;
	if (len >= 33 && bm_strnicmp_ascii (line, "in public mode, so please join in", 33) == 0)
		return 1;
	if (len >= 34 && bm_strnicmp_ascii (line, "in match mode. please don't join in", 34) == 0)
		return 1;

	/* Unambiguous chase-cam control hints (MonkeyMod/JoyBots/Xmas and stock 1.21 retail) */
	{
		char tmp[256];
		size_t cp = (len < sizeof(tmp) - 1) ? len : (sizeof(tmp) - 1);
		memcpy (tmp, line, cp);
		tmp[cp] = 0;
		if (bm_strcontainsi_ascii (tmp, "[ and ] cycles, jump changes mode")
			|| bm_strcontainsi_ascii (tmp, "use [ and ] to cycle, activate to disable"))
			return 1;
	}
	return 0;
}

static int bm_text_is_non_intermission (const char *text)
{
	const char *p = text;

	if (!p || !p[0])
		return 0;
	while (*p)
	{
		const char *nl = strchr (p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen (p);
		if (bm_line_is_non_intermission (p, len))
			return 1;
		if (!nl)
			break;
		p = nl + 1;
	}
	return 0;
}

static int bm_next_layout_tok (const char **cursor, char *out, size_t out_sz)
{
	const char *s = *cursor;
	size_t n = 0;

	if (!s)
	{
		if (out && out_sz)
			out[0] = 0;
		return 0;
	}
	while (*s && (unsigned char)*s <= ' ')
		s++;
	if (!*s)
	{
		*cursor = s;
		if (out && out_sz)
			out[0] = 0;
		return 0;
	}
	if (*s == '"')
	{
		s++;
		while (*s && *s != '"')
		{
			if (out && n + 1 < out_sz)
				out[n++] = *s;
			s++;
		}
		if (*s == '"')
			s++;
	}
	else
	{
		while (*s && (unsigned char)*s > ' ')
		{
			if (out && n + 1 < out_sz)
				out[n++] = *s;
			s++;
		}
	}
	if (out && out_sz)
		out[n] = 0;
	*cursor = s;
	return 1;
}

int CL_BagmanLayout_Classify (const char *layout)
{
	const char	*s = layout;
	char		tok[256];
	int			flags = 0;
	int			first = 1;

	if (!s || !s[0])
		return 0;

	while (bm_next_layout_tok (&s, tok, sizeof(tok)))
	{
		int skip = 0;

		if (first)
		{
			first = 0;
			if (strcmp (tok, "hud") == 0)
			{
				flags |= CL_BMLAYOUT_NON_INTERMISSION;
				continue;
			}
		}

		if (strcmp (tok, "tscore") == 0 || strcmp (tok, "teampic") == 0)
		{
			flags |= CL_BMLAYOUT_HAS_SCOREBOARD;
			bm_next_layout_tok (&s, tok, sizeof(tok));
			continue;
		}
		if (strcmp (tok, "dmstr") == 0)
		{
			bm_next_layout_tok (&s, tok, sizeof(tok));	/* color */
			if (bm_next_layout_tok (&s, tok, sizeof(tok)) && bm_text_is_non_intermission (tok))
				flags |= CL_BMLAYOUT_NON_INTERMISSION;
			continue;
		}
		if (strcmp (tok, "cstring") == 0 || strcmp (tok, "cstring2") == 0
			|| strcmp (tok, "string") == 0 || strcmp (tok, "string2") == 0)
		{
			if (bm_next_layout_tok (&s, tok, sizeof(tok)) && bm_text_is_non_intermission (tok))
				flags |= CL_BMLAYOUT_NON_INTERMISSION;
			continue;
		}

		if (strcmp (tok, "xl") == 0 || strcmp (tok, "xr") == 0 || strcmp (tok, "xv") == 0
			|| strcmp (tok, "yt") == 0 || strcmp (tok, "yb") == 0 || strcmp (tok, "yv") == 0
			|| strcmp (tok, "xm") == 0 || strcmp (tok, "ym") == 0 || strcmp (tok, "yi") == 0
			|| strcmp (tok, "pica") == 0 || strcmp (tok, "alpha") == 0
			|| strcmp (tok, "leader") == 0 || strcmp (tok, "picn") == 0
			|| strcmp (tok, "pic") == 0
			|| strcmp (tok, "anum") == 0 || strcmp (tok, "if") == 0)
			skip = 1;
		else if (strcmp (tok, "num") == 0 || strcmp (tok, "stat_string") == 0 || strcmp (tok, "picnote") == 0)
			skip = 2;
		else if (strcmp (tok, "dt") == 0)
			skip = 3;
		else if (strcmp (tok, "ds") == 0 || strcmp (tok, "ctf") == 0)
			skip = 5;
		else if (strcmp (tok, "client") == 0)
			skip = 7;

		while (skip-- > 0 && bm_next_layout_tok (&s, tok, sizeof(tok)))
			;
	}
	return flags;
}

int CL_BagmanBanner_ShouldShow (int has_bmwin, int is_bagman, int opt_enabled,
	int is_active, int frame_valid, int is_pm_freeze, int is_demo,
	int pm_flags_no_pred, int pm_time, int max_clients,
	int gunindex, int layout_bit1, int hide_hud, int health,
	int is_intermission_darken, int layout_flags)
{
	(void)pm_time;
	(void)max_clients;

	if (!opt_enabled || !is_active || !frame_valid || !is_pm_freeze || hide_hud)
		return 0;

	/* MoveClientToIntermission always clears gunindex to 0 (eyecam chase & live play have gunindex != 0). */
	if (gunindex != 0)
		return 0;

	/* Live chase-cam (MonkeyMod/JoyBots/Xmas and stock 1.21) sets PMF_NO_PREDICTION while
	   MoveClientToIntermission clears it. Demo playback (is_demo) forces PMF_NO_PREDICTION on
	   every frame in cl_ents.c, so demos rely on the layout/gunindex/darken checks instead. */
	if (!is_demo && pm_flags_no_pred)
		return 0;

	/* Never show over chase-cam footers, respawn prompts, pregame/team-join, or transient HUD popups. */
	if (layout_flags & CL_BMLAYOUT_NON_INTERMISSION)
		return 0;

	if (has_bmwin)
		return 1;

	/* Vanilla / 3rd-party Bagman fallback (server did not send \x7Fp bmwin):
	   require Bagman HUD + an actual Bagman scoreboard layout, and reject gibbed dead players
	   (health <= 0 without MonkeyMod's darkened intermission background). */
	if (!is_bagman || !layout_bit1)
		return 0;
	if (!(layout_flags & CL_BMLAYOUT_HAS_SCOREBOARD))
		return 0;
	if (health <= 0 && !is_intermission_darken)
		return 0;
	return 1;
}

/* ---- 7. Bindable Vote Keys (F1-F4 defaults; situational non-exclusive F1-F3) ---- */

static int hud_stricmp (const char *a, const char *b)
{
	while (*a && *b)
	{
		int ca = tolower ((unsigned char)*a);
		int cb = tolower ((unsigned char)*b);
		if (ca != cb)
			return ca - cb;
		a++;
		b++;
	}
	return tolower ((unsigned char)*a) - tolower ((unsigned char)*b);
}

int CL_VoteKey_SlotFromCmd (const char *cmd)
{
	if (!cmd || !cmd[0])
		return -1;
	if (hud_stricmp (cmd, "votemenu") == 0)
		return CL_VKEY_MENU;
	if (hud_stricmp (cmd, "vote_yes") == 0)
		return CL_VKEY_YES;
	if (hud_stricmp (cmd, "vote_no") == 0)
		return CL_VKEY_NO;
	if (hud_stricmp (cmd, "vote_abstain") == 0)
		return CL_VKEY_ABSTAIN;
	return -1;
}

int CL_VoteKey_IsSituational (int slot)
{
	return (slot == CL_VKEY_YES || slot == CL_VKEY_NO || slot == CL_VKEY_ABSTAIN) ? 1 : 0;
}

int CL_VoteKey_Normalize (int keynum)
{
	if (keynum <= 0 || keynum >= 256)
		return -1;
	if (keynum == 27 || keynum == '`' || keynum == '~')
		return -1;
	if (keynum >= 'A' && keynum <= 'Z')
		keynum = (keynum - 'A') + 'a';
	return keynum;
}

int CL_VoteKey_Assign (int vote_keys[CL_VKEY_COUNT], int slot, int keynum, int *out_clear_regular)
{
	int norm, i;

	if (out_clear_regular)
		*out_clear_regular = 0;
	if (!vote_keys || slot < 0 || slot >= CL_VKEY_COUNT)
		return 0;
	norm = CL_VoteKey_Normalize (keynum);
	if (norm < 0)
		return 0;

	for (i = 0; i < CL_VKEY_COUNT; i++)
	{
		if (i != slot && CL_VoteKey_Normalize (vote_keys[i]) == norm)
			vote_keys[i] = -1;
	}
	vote_keys[slot] = norm;
	if (out_clear_regular)
		*out_clear_regular = CL_VoteKey_IsSituational (slot) ? 0 : 1;
	return 1;
}

int CL_VoteKey_OnRegularBound (int vote_keys[CL_VKEY_COUNT], int keynum)
{
	int norm;

	if (!vote_keys)
		return 0;
	norm = CL_VoteKey_Normalize (keynum);
	if (norm < 0)
		return 0;

	/* Only Vote Menu is mutually exclusive with regular game controls;
	   situational Yes/No/Abstain binds remain intact so they share the key. */
	if (CL_VoteKey_Normalize (vote_keys[CL_VKEY_MENU]) == norm)
	{
		vote_keys[CL_VKEY_MENU] = -1;
		return 1;
	}
	return 0;
}

void CL_VoteKey_FormatHudLabel (const char *raw_keyname, char *out, int out_sz)
{
	static const struct
	{
		const char *raw;
		const char *abbr;
	} kmap[] = {
		{ "MOUSE1", "M1" }, { "MOUSE2", "M2" }, { "MOUSE3", "M3" },
		{ "MOUSE4", "M4" }, { "MOUSE5", "M5" },
		{ "MWHEELUP", "MWU" }, { "MWHEELDOWN", "MWD" },
		{ "SPACE", "SPC" }, { "ENTER", "ENT" }, { "KP_ENTER", "KPE" },
		{ "BACKSPACE", "BKSP" }, { "ESCAPE", "ESC" }, { "TAB", "TAB" },
		{ "UPARROW", "UP" }, { "DOWNARROW", "DN" },
		{ "LEFTARROW", "LT" }, { "RIGHTARROW", "RT" },
		{ "PGUP", "PGU" }, { "PGDN", "PGD" },
		{ "HOME", "HOM" }, { "END", "END" }, { "INS", "INS" }, { "DEL", "DEL" },
		{ "SHIFT", "SHF" }, { "CTRL", "CTL" }, { "ALT", "ALT" },
		{ "SEMICOLON", ";" }, { "PAUSE", "PAU" },
		{ "KP_INS", "KP0" }, { "KP_END", "KP1" }, { "KP_DOWNARROW", "KP2" },
		{ "KP_PGDN", "KP3" }, { "KP_LEFTARROW", "KP4" }, { "KP_5", "KP5" },
		{ "KP_RIGHTARROW", "KP6" }, { "KP_HOME", "KP7" }, { "KP_UPARROW", "KP8" },
		{ "KP_PGUP", "KP9" }, { "KP_PLUS", "KP+" }, { "KP_MINUS", "KP-" },
		{ "KP_SLASH", "KP/" }, { "KP_DEL", "KP." },
		{ NULL, NULL }
	};
	int i;

	if (!out || out_sz <= 0)
		return;
	out[0] = 0;
	if (!raw_keyname || !raw_keyname[0] || raw_keyname[0] == '<')
		return;

	for (i = 0; kmap[i].raw; i++)
	{
		if (hud_stricmp (raw_keyname, kmap[i].raw) == 0)
		{
			int len = (int)strlen (kmap[i].abbr);
			if (len >= out_sz)
				len = out_sz - 1;
			memcpy (out, kmap[i].abbr, (size_t)len);
			out[len] = 0;
			return;
		}
	}

	/* Default: uppercase up to out_sz - 1 chars (e.g. "f1" -> "F1", "y" -> "Y") */
	for (i = 0; raw_keyname[i] && i < out_sz - 1; i++)
	{
		unsigned char c = (unsigned char)raw_keyname[i];
		out[i] = (char)((c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c);
	}
	out[i] = 0;
}
