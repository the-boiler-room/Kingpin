/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_hudfx.c: Red screen-edge directional hurt indicator.
 *
 * Resolves attack direction at packet end (after svc_frame AND all same-tick
 * svc_muzzleflash / svc_temp_entity / svc_sound messages have been parsed),
 * tracking world-space attack yaw so the red edge gradient smoothly follows
 * the last attack's direction even as the player rotates the camera.
 */
#define KPLOG_AREA	LA_CLIENT
#include "client.h"
#include "cl_hudcore.h"
#include "cl_hudfx.h"

#include <ctype.h>

#define HURT_DURATION_MS	1450
#define HURT_EVT_MAX		48
#define HURT_EVT_MAX_AGE	260
#define HURT_EDGE_SEGS		20
#ifndef SURF_ALPHA
#define SURF_ALPHA			0x1000
#endif

static float HurtDist3 (const vec3_t a, const vec3_t b)
{
	float dx = a[0] - b[0];
	float dy = a[1] - b[1];
	float dz = a[2] - b[2];
	return (float)sqrt ((double)(dx * dx + dy * dy + dz * dz));
}

enum
{
	HURT_EVT_NONE = 0,
	HURT_EVT_EXPLOSION,
	HURT_EVT_MUZZLE,
	HURT_EVT_SOUND,
	HURT_EVT_BLOOD_DIR,
	HURT_EVT_BLOOD_POS
};

typedef struct
{
	int			kind;
	int			time_ms;
	int			serverframe;
	int			entnum;
	int			weapon;
	qboolean	has_dir;
	vec3_t		origin;
	vec3_t		dir;
} hurt_evt_t;

typedef struct
{
	qboolean		valid;
	int				serverframe;
	int				parse_entities;
	int				num_entities;
	vec3_t			origin;
	vec3_t			velocity;
	player_state_t	ps;
	qboolean		old_valid;
	player_state_t	ops;
} hurt_pending_frame_t;

static cvar_t				*cl_hurt_indicator = NULL;
static cvar_t				*cl_hurt_debug = NULL;

static qboolean				hurt_active = false;
static float				hurt_attack_yaw = 0.0f;
static int					hurt_time_ms = 0;
static float				hurt_intensity = 0.0f;

static int					hurt_last_sframe = -1;
static int					hurt_last_health = 0;
static int					hurt_last_armor[3] = { 0, 0, 0 };
static qboolean				hurt_have_stats = false;
static int					hurt_last_self_fire_ms = -10000;

static hurt_evt_t			hurt_evts[HURT_EVT_MAX];
static int					hurt_evt_head = 0;
static hurt_pending_frame_t	hurt_pending;

static int DecodeArmorStat (int raw)
{
	if (raw <= 0)
		return 0;
	if (raw > 0x400)
		raw -= 0x400;
	if (raw < 0 || raw > 200)
		return 0;
	return raw;
}

static qboolean StrContainsCI (const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		size_t i = 0;
		while (i < nlen && hay[i] && tolower ((unsigned char)hay[i]) == tolower ((unsigned char)needle[i]))
			i++;
		if (i == nlen)
			return true;
	}
	return false;
}

static qboolean HurtSoundIsAttack (int channel, const char *name)
{
	if (!name || !name[0])
		return (channel == CHAN_WEAPON);

	/* Reject victim reaction / impact / footstep / movement sounds */
	if (StrContainsCI (name, "pain") || StrContainsCI (name, "death") || StrContainsCI (name, "drown")
		|| StrContainsCI (name, "step") || StrContainsCI (name, "land") || StrContainsCI (name, "jump")
		|| StrContainsCI (name, "bullethit") || StrContainsCI (name, "ric")
		|| StrContainsCI (name, "pickup") || StrContainsCI (name, "item") || StrContainsCI (name, "cash"))
		return false;

	if (channel == CHAN_WEAPON)
		return true;

	if (StrContainsCI (name, "weapons/") || StrContainsCI (name, "flame")
		|| StrContainsCI (name, "swing") || StrContainsCI (name, "melee")
		|| StrContainsCI (name, "bite") || StrContainsCI (name, "punch")
		|| StrContainsCI (name, "shot") || StrContainsCI (name, "pistol")
		|| StrContainsCI (name, "machg") || StrContainsCI (name, "hmg")
		|| StrContainsCI (name, "rl_fire") || StrContainsCI (name, "gl_fire"))
		return true;

	return false;
}

static qboolean HurtHasWorldLOS (const vec3_t from_pt, const vec3_t to_pt)
{
	vec3_t	a, b;
	trace_t	tr;

	if (CM_NumClusters () <= 0)
		return true;

	VectorCopy (from_pt, a);
	VectorCopy (to_pt, b);
	tr = CM_BoxTrace (a, b, vec3_origin, vec3_origin, 0, MASK_SOLID);
	if (tr.fraction >= 0.94f)
		return true;
	/* Kingpin bullets pass through SURF_ALPHA chain-link fences / grates */
	if (tr.surface && (tr.surface->flags & (SURF_ALPHA | SURF_TRANS33 | SURF_TRANS66)))
		return true;
	return false;
}

static qboolean HurtCheckEntityLOS (const vec3_t shooter_org, const vec3_t player_org, const vec3_t player_eye)
{
	vec3_t	shooter_eye, player_mid;

	VectorCopy (shooter_org, shooter_eye);
	shooter_eye[2] += 22.0f;
	if (HurtHasWorldLOS (shooter_eye, player_eye))
		return true;

	VectorCopy (player_org, player_mid);
	player_mid[2] += 8.0f;
	if (HurtHasWorldLOS (shooter_eye, player_mid))
		return true;

	/* Try crouching height for shooter */
	shooter_eye[2] = shooter_org[2] + 6.0f;
	if (HurtHasWorldLOS (shooter_eye, player_eye))
		return true;

	return false;
}

static void HurtPushEvent (const hurt_evt_t *ev)
{
	hurt_evts[hurt_evt_head] = *ev;
	hurt_evt_head = (hurt_evt_head + 1) % HURT_EVT_MAX;
}

static void CL_Hurt_Test_f (void)
{
	float rel = 0.0f;
	if (Cmd_Argc () >= 2)
		rel = (float)atof (Cmd_Argv (1));
	hurt_attack_yaw = CL_Hurt_NormAngle180 (cl.refdef.viewangles[YAW] - rel);
	hurt_time_ms = cls.realtime;
	hurt_intensity = 0.95f;
	hurt_active = true;
}

void CL_Hurt_Init (void)
{
	if (!cl_hurt_indicator)
		cl_hurt_indicator = Cvar_Get ("cl_hurt_indicator", "1", CVAR_ARCHIVE);
	if (!cl_hurt_debug)
		cl_hurt_debug = Cvar_Get ("cl_hurt_debug", "0", 0);
	Cmd_AddCommand ("cl_hurt_test", CL_Hurt_Test_f);
}

void CL_Hurt_Clear (void)
{
	hurt_active = false;
	hurt_attack_yaw = 0.0f;
	hurt_time_ms = 0;
	hurt_intensity = 0.0f;
	hurt_last_sframe = -1;
	hurt_last_health = 0;
	hurt_last_armor[0] = hurt_last_armor[1] = hurt_last_armor[2] = 0;
	hurt_have_stats = false;
	hurt_last_self_fire_ms = -10000;
	memset (hurt_evts, 0, sizeof(hurt_evts));
	hurt_evt_head = 0;
	memset (&hurt_pending, 0, sizeof(hurt_pending));
}

void CL_Hurt_RecordExplosion (const vec3_t pos)
{
	hurt_evt_t ev;

	if (!pos || cls.state != ca_active)
		return;

	memset (&ev, 0, sizeof(ev));
	ev.kind = HURT_EVT_EXPLOSION;
	ev.time_ms = cls.realtime;
	ev.serverframe = cl.frame.serverframe;
	VectorCopy (pos, ev.origin);
	HurtPushEvent (&ev);
}

void CL_Hurt_RecordMuzzle (int entnum, const vec3_t origin, const vec3_t angles, int weapon, qboolean is_local)
{
	hurt_evt_t ev;

	if (cls.state != ca_active)
		return;

	/* Ignore non-combat login/logout/respawn flashes */
	if (weapon == MZ_LOGIN || weapon == MZ_LOGOUT || weapon == MZ_RESPAWN)
		return;

	if (is_local || entnum == cl.playernum + 1)
	{
		hurt_last_self_fire_ms = cls.realtime;
		return;
	}

	if (!origin || entnum < 1 || entnum >= CL_MAX_EDICTS ())
		return;

	/* Ignore stale entities not updated in recent snapshots */
	if (cl_entities[entnum].serverframe < cl.frame.serverframe - 4)
		return;

	memset (&ev, 0, sizeof(ev));
	ev.kind = HURT_EVT_MUZZLE;
	ev.time_ms = cls.realtime;
	ev.serverframe = cl.frame.serverframe;
	ev.entnum = entnum;
	ev.weapon = weapon;
	VectorCopy (origin, ev.origin);
	if (angles)
	{
		vec3_t ang_copy;
		VectorCopy (angles, ang_copy);
		AngleVectors (ang_copy, ev.dir, NULL, NULL);
		ev.has_dir = true;
	}
	HurtPushEvent (&ev);
}

void CL_Hurt_RecordImpact (const vec3_t pos, const vec3_t dir, qboolean has_dir)
{
	hurt_evt_t ev;

	if (!pos || cls.state != ca_active)
		return;

	memset (&ev, 0, sizeof(ev));
	ev.kind = (has_dir && dir) ? HURT_EVT_BLOOD_DIR : HURT_EVT_BLOOD_POS;
	ev.time_ms = cls.realtime;
	ev.serverframe = cl.frame.serverframe;
	VectorCopy (pos, ev.origin);
	if (has_dir && dir)
	{
		VectorCopy (dir, ev.dir);
		ev.has_dir = true;
	}
	HurtPushEvent (&ev);
}

void CL_Hurt_RecordSound (int entnum, const vec3_t pos, qboolean has_pos, int channel, const char *sound_name)
{
	hurt_evt_t	ev;
	int			local_ent = cl.playernum + 1;

	if (cls.state != ca_active)
		return;
	if (entnum == local_ent)
		return;
	if (!HurtSoundIsAttack (channel, sound_name))
		return;

	memset (&ev, 0, sizeof(ev));
	ev.kind = HURT_EVT_SOUND;
	ev.time_ms = cls.realtime;
	ev.serverframe = cl.frame.serverframe;
	ev.entnum = entnum;

	if (has_pos && pos)
	{
		VectorCopy (pos, ev.origin);
	}
	else if (entnum >= 1 && entnum < CL_MAX_EDICTS ())
	{
		if (cl_entities[entnum].serverframe < cl.frame.serverframe - 4)
			return;
		VectorCopy (cl_entities[entnum].current.origin, ev.origin);
		AngleVectors (cl_entities[entnum].current.angles, ev.dir, NULL, NULL);
		ev.has_dir = true;
	}
	else
	{
		return;
	}

	HurtPushEvent (&ev);
}

void CL_Hurt_QueueFrame (const frame_t *oldframe, const frame_t *newframe)
{
	if (!newframe || !newframe->valid || cls.state != ca_active)
		return;
	if (newframe->serverframe == hurt_last_sframe)
		return;

	hurt_pending.valid = true;
	hurt_pending.serverframe = newframe->serverframe;
	hurt_pending.parse_entities = newframe->parse_entities;
	hurt_pending.num_entities = newframe->num_entities;
	hurt_pending.origin[0] = newframe->kpx_pm_origin[0] * 0.125f;
	hurt_pending.origin[1] = newframe->kpx_pm_origin[1] * 0.125f;
	hurt_pending.origin[2] = newframe->kpx_pm_origin[2] * 0.125f;
	hurt_pending.velocity[0] = newframe->kpx_pm_velocity[0] * 0.125f;
	hurt_pending.velocity[1] = newframe->kpx_pm_velocity[1] * 0.125f;
	hurt_pending.velocity[2] = newframe->kpx_pm_velocity[2] * 0.125f;
	hurt_pending.ps = newframe->playerstate;
	if (oldframe && oldframe->valid)
	{
		hurt_pending.old_valid = true;
		hurt_pending.ops = oldframe->playerstate;
	}
	else
	{
		hurt_pending.old_valid = false;
		hurt_pending.ops = newframe->playerstate;
	}
}

static qboolean HurtSuppressedForState (const player_state_t *ps)
{
	if (!ps)
		return true;
	if (ps->pmove.pm_type == PM_SPECTATOR)
		return true;
	if (ps->pmove.pm_type == PM_FREEZE)
	{
		if (!cl.attractloop)
			return true;
		/* Demo playback forces PM_FREEZE on every frame; still clear during darkened intermission */
		if (ps->gunindex == 0 && ps->blend[0] == 0.0f && ps->blend[1] == 0.0f
			&& ps->blend[2] == 0.0f && ps->blend[3] >= 0.45f)
			return true;
	}
	return false;
}

void CL_Hurt_FlushPacket (void)
{
	const player_state_t *ps;
	int			flashes, health, health_drop, armor[3], armor_drop;
	qboolean	was_alive, took_hit;
	vec3_t		player_org, player_eye;
	float		attack_yaw = 0.0f;
	qboolean	got_yaw = false;
	const char	*src_name = "none";
	int			local_ent;
	int			i;
	qboolean	has_body_blood = false;
	float		body_blood_yaw = 0.0f;
	int			body_blood_pri = -1;
	float		intensity;

	if (!hurt_pending.valid || cls.state != ca_active)
		return;

	hurt_pending.valid = false;
	if (hurt_pending.serverframe == hurt_last_sframe)
		return;
	hurt_last_sframe = hurt_pending.serverframe;

	ps = &hurt_pending.ps;
	health = ps->stats[STAT_HEALTH];
	flashes = ps->stats[STAT_FLASHES] & 3;
	armor[0] = DecodeArmorStat (ps->stats[STAT_ARMOR1]);
	armor[1] = DecodeArmorStat (ps->stats[STAT_ARMOR2]);
	armor[2] = DecodeArmorStat (ps->stats[STAT_ARMOR3]);

	if (HurtSuppressedForState (ps))
	{
		hurt_active = false;
		hurt_last_health = health;
		hurt_last_armor[0] = armor[0];
		hurt_last_armor[1] = armor[1];
		hurt_last_armor[2] = armor[2];
		hurt_have_stats = true;
		return;
	}

	was_alive = hurt_have_stats && (hurt_last_health > 0);
	health_drop = (was_alive && health < hurt_last_health) ? (hurt_last_health - health) : 0;
	armor_drop = 0;
	if (was_alive)
	{
		for (i = 0; i < 3; i++)
		{
			if (armor[i] < hurt_last_armor[i])
				armor_drop += hurt_last_armor[i] - armor[i];
		}
	}

	/* Respawn transition (dead -> alive): reset stats and clear stale hurt glow */
	if (hurt_have_stats && hurt_last_health <= 0 && health > 0)
	{
		hurt_active = false;
		hurt_last_health = health;
		hurt_last_armor[0] = armor[0];
		hurt_last_armor[1] = armor[1];
		hurt_last_armor[2] = armor[2];
		return;
	}

	hurt_last_health = health;
	hurt_last_armor[0] = armor[0];
	hurt_last_armor[1] = armor[1];
	hurt_last_armor[2] = armor[2];
	hurt_have_stats = true;

	/* Ignore continued corpse frames after death */
	if (!was_alive && health <= 0)
		return;

	took_hit = (flashes != 0) || (health_drop >= 1) || (armor_drop > 0 && armor_drop <= 150);
	if (!took_hit)
		return;

	VectorCopy (hurt_pending.origin, player_org);
	VectorAdd (player_org, ps->viewoffset, player_eye);
	if (ps->viewoffset[2] == 0.0f)
		player_eye[2] = player_org[2] + 22.0f;
	local_ent = cl.playernum + 1;

	/* Pre-scan body impact blood/spark events near the local player for corroboration & fallback */
	for (i = 0; i < HURT_EVT_MAX; i++)
	{
		const hurt_evt_t *ev = &hurt_evts[i];
		int age = cls.realtime - ev->time_ms;
		vec3_t body_mid;
		float d3, yaw;
		int pri;

		if (ev->kind != HURT_EVT_BLOOD_DIR && ev->kind != HURT_EVT_BLOOD_POS)
			continue;
		if (ev->time_ms <= 0 || age < 0 || age > 160)
			continue;

		VectorCopy (player_org, body_mid);
		body_mid[2] += 16.0f;
		d3 = HurtDist3 (body_mid, ev->origin);
		if (d3 > 58.0f)
			continue;

		if (ev->kind == HURT_EVT_BLOOD_DIR && ev->has_dir)
		{
			vec3_t src;
			src[0] = ev->origin[0] + 64.0f * ev->dir[0];
			src[1] = ev->origin[1] + 64.0f * ev->dir[1];
			src[2] = ev->origin[2] + 64.0f * ev->dir[2];
			if (!CL_Hurt_YawFromWorldPoints (ev->origin, src, &yaw))
				continue;
			pri = (ev->serverframe == hurt_pending.serverframe) ? 3 : 2;
		}
		else
		{
			float dx = ev->origin[0] - player_org[0];
			float dy = ev->origin[1] - player_org[1];
			if (dx * dx + dy * dy < 9.0f)	/* < 3 units horizontal: too centered on bbox */
				continue;
			if (!CL_Hurt_YawFromWorldPoints (player_org, ev->origin, &yaw))
				continue;
			pri = (ev->serverframe == hurt_pending.serverframe) ? 2 : 1;
		}

		if (pri > body_blood_pri)
		{
			body_blood_pri = pri;
			body_blood_yaw = yaw;
			has_body_blood = true;
		}
	}

	/* Tier 1: Explosion within splash radius on this frame or very recent */
	{
		float best_score = 0.0f;
		float best_yaw = 0.0f;

		for (i = 0; i < HURT_EVT_MAX; i++)
		{
			const hurt_evt_t *ev = &hurt_evts[i];
			int age = cls.realtime - ev->time_ms;
			float dist, yaw, score;
			vec3_t expl_lift;
			qboolean los;

			if (ev->kind != HURT_EVT_EXPLOSION || ev->time_ms <= 0 || age < 0 || age > 160)
				continue;

			dist = HurtDist3 (player_org, ev->origin);
			if (dist > 380.0f)
				continue;
			if (!CL_Hurt_YawFromWorldPoints (player_org, ev->origin, &yaw))
				continue;

			VectorCopy (ev->origin, expl_lift);
			expl_lift[2] += 10.0f;
			los = HurtHasWorldLOS (expl_lift, player_eye);
			if (!los && dist > 220.0f)
				continue;

			score = 400.0f - dist + (ev->serverframe == hurt_pending.serverframe ? 120.0f : 0.0f) + (los ? 60.0f : 0.0f);
			if (score > best_score)
			{
				best_score = score;
				best_yaw = yaw;
			}
		}

		if (best_score > 0.0f)
		{
			attack_yaw = best_yaw;
			got_yaw = true;
			src_name = "explosion";
		}
	}

	/* Tier 2: Enemy muzzle flash (hitscan gunfire & player melee swings) with LOS & aim check */
	if (!got_yaw)
	{
		float best_score = 0.0f;
		float best_yaw = 0.0f;

		for (i = 0; i < HURT_EVT_MAX; i++)
		{
			const hurt_evt_t *ev = &hurt_evts[i];
			int age = cls.realtime - ev->time_ms;
			vec3_t sorg, sfwd;
			qboolean has_fwd = ev->has_dir;
			qboolean is_melee, is_proj, los, same_fr;
			float yaw = 0.0f, sc;

			if (ev->kind != HURT_EVT_MUZZLE || ev->time_ms <= 0 || age < 0 || age > HURT_EVT_MAX_AGE)
				continue;
			if (ev->entnum == local_ent)
				continue;

			VectorCopy (ev->origin, sorg);
			VectorCopy (ev->dir, sfwd);

			/* Refresh shooter position/aim from latest snapshot if entity is active in this frame */
			if (ev->entnum >= 1 && ev->entnum < CL_MAX_EDICTS ()
				&& cl_entities[ev->entnum].serverframe == hurt_pending.serverframe)
			{
				VectorCopy (cl_entities[ev->entnum].current.origin, sorg);
				AngleVectors (cl_entities[ev->entnum].current.angles, sfwd, NULL, NULL);
				has_fwd = true;
			}

			is_melee = (ev->weapon == MZ_BLACKJACK_SWING || ev->weapon == MZ_BLACKJACK_HIT
				|| ev->weapon == MZ_CROWBAR_SWING || ev->weapon == MZ_CROWBAR_HIT);
			is_proj = (ev->weapon == MZ_ROCKET || ev->weapon == MZ_GRENADE);
			same_fr = (ev->serverframe == hurt_pending.serverframe);
			los = HurtCheckEntityLOS (sorg, player_org, player_eye);

			sc = CL_Hurt_ScoreShooter (player_org, sorg, sfwd, has_fwd ? 1 : 0, los ? 1 : 0,
				same_fr ? 1 : 0, age, is_melee ? 1 : 0, is_proj ? 1 : 0,
				has_body_blood ? 1 : 0, body_blood_yaw, &yaw);
			if (sc > best_score)
			{
				best_score = sc;
				best_yaw = yaw;
			}
		}

		if (best_score > 0.0f)
		{
			attack_yaw = best_yaw;
			got_yaw = true;
			src_name = "muzzle";
		}
	}

	/* Tier 3: Active enemy flamethrower (RF2_FLAMETHROWER) or enemy weapon/attack sound with LOS */
	if (!got_yaw)
	{
		float best_score = 0.0f;
		float best_yaw = 0.0f;
		int e;

		/* 3a. Scan current frame entities for active flamethrower streams */
		for (e = 0; e < hurt_pending.num_entities; e++)
		{
			const entity_state_t *s1 = &cl_parse_entities[(hurt_pending.parse_entities + e) & cl_parse_entities_mask];
			vec3_t sfwd;
			float dist, yaw = 0.0f, sc;
			qboolean los;

			if (s1->number == local_ent || !(s1->renderfx2 & RF2_FLAMETHROWER))
				continue;
			dist = HurtDist3 (player_org, s1->origin);
			if (dist > 512.0f)
				continue;
			AngleVectors ((float *)s1->angles, sfwd, NULL, NULL);
			los = HurtCheckEntityLOS (s1->origin, player_org, player_eye);
			sc = CL_Hurt_ScoreShooter (player_org, s1->origin, sfwd, 1, los ? 1 : 0,
				1, 0, 0, 0, has_body_blood ? 1 : 0, body_blood_yaw, &yaw);
			if (sc > best_score)
			{
				best_score = sc;
				best_yaw = yaw;
				src_name = "flame";
			}
		}

		/* 3b. Enemy attack sounds (NPC swings, custom weapon sounds without muzzleflash) */
		if (best_score <= 0.0f)
		{
			for (i = 0; i < HURT_EVT_MAX; i++)
			{
				const hurt_evt_t *ev = &hurt_evts[i];
				int age = cls.realtime - ev->time_ms;
				vec3_t sorg, sfwd;
				qboolean has_fwd = ev->has_dir;
				qboolean los, same_fr;
				float yaw = 0.0f, sc;

				if (ev->kind != HURT_EVT_SOUND || ev->time_ms <= 0 || age < 0 || age > HURT_EVT_MAX_AGE)
					continue;
				if (ev->entnum == local_ent)
					continue;

				VectorCopy (ev->origin, sorg);
				VectorCopy (ev->dir, sfwd);
				if (ev->entnum >= 1 && ev->entnum < CL_MAX_EDICTS ()
					&& cl_entities[ev->entnum].serverframe == hurt_pending.serverframe)
				{
					VectorCopy (cl_entities[ev->entnum].current.origin, sorg);
					AngleVectors (cl_entities[ev->entnum].current.angles, sfwd, NULL, NULL);
					has_fwd = true;
				}

				same_fr = (ev->serverframe == hurt_pending.serverframe);
				los = HurtCheckEntityLOS (sorg, player_org, player_eye);
				sc = CL_Hurt_ScoreShooter (player_org, sorg, sfwd, has_fwd ? 1 : 0, los ? 1 : 0,
					same_fr ? 1 : 0, age, 0, 0, has_body_blood ? 1 : 0, body_blood_yaw, &yaw);
				if (sc > best_score)
				{
					best_score = sc;
					best_yaw = yaw;
					src_name = "sound";
				}
			}
		}

		if (best_score > 0.0f)
		{
			attack_yaw = best_yaw;
			got_yaw = true;
		}
	}

	/* Tier 4: Fatal hit killer_yaw (Kingpin writes killer_yaw into ps.viewangles[YAW] on death) */
	if (!got_yaw && health <= 0)
	{
		attack_yaw = CL_Hurt_NormAngle180 (ps->viewangles[YAW]);
		got_yaw = true;
		src_name = "killer_yaw";
	}

	/* Tier 5: Direct body impact blood/spark hit location or surface normal */
	if (!got_yaw && has_body_blood)
	{
		attack_yaw = body_blood_yaw;
		got_yaw = true;
		src_name = "blood";
	}

	/* Tier 6: Adjacent melee hostile entity in current snapshot (catches zero-kick silent NPC melee) */
	if (!got_yaw)
	{
		float best_score = 0.0f;
		float best_yaw = 0.0f;
		int e;

		for (e = 0; e < hurt_pending.num_entities; e++)
		{
			const entity_state_t *s1 = &cl_parse_entities[(hurt_pending.parse_entities + e) & cl_parse_entities_mask];
			vec3_t sfwd;
			float dist, yaw = 0.0f, sc;
			qboolean los;

			if (s1->number == local_ent)
				continue;
			/* Only consider living characters/actors (players or multi-part MDX NPCs with solid collision) */
			if (!s1->solid || (s1->num_parts == 0 && s1->number > CL_MAX_CLIENTS ()))
				continue;
			dist = HurtDist3 (player_org, s1->origin);
			if (dist > 140.0f)
				continue;
			AngleVectors ((float *)s1->angles, sfwd, NULL, NULL);
			los = HurtCheckEntityLOS (s1->origin, player_org, player_eye);
			sc = CL_Hurt_ScoreShooter (player_org, s1->origin, sfwd, 1, los ? 1 : 0,
				1, 0, 1, 0, 0, 0.0f, &yaw);
			if (sc > best_score)
			{
				best_score = sc;
				best_yaw = yaw;
			}
		}

		if (best_score > 0.0f)
		{
			attack_yaw = best_yaw;
			got_yaw = true;
			src_name = "melee_ent";
		}
	}

	/* Tier 7: Movement- and recoil-filtered ps.kick_angles fallback (raw kick, NOT ps-ops delta) */
	if (!got_yaw && health > 0)
	{
		int recently_fired = (cls.realtime - hurt_last_self_fire_ms < 260) ? 1 : 0;
		float ref_yaw = ps->viewangles[YAW];

		if (CL_Hurt_YawFromKickClean (ref_yaw, ps->kick_angles[PITCH], ps->kick_angles[ROLL],
			hurt_pending.velocity, recently_fired, &attack_yaw))
		{
			got_yaw = true;
			src_name = "kick";
		}
	}

	/* Tier 8: Sustain previous direction on rapid DoT ticks (e.g. on-fire burning) */
	if (!got_yaw && hurt_active && cls.realtime - hurt_time_ms < HURT_DURATION_MS)
	{
		attack_yaw = hurt_attack_yaw;
		got_yaw = true;
		src_name = "sustain";
	}

	if (cl_hurt_debug && cl_hurt_debug->value)
	{
		float rel = got_yaw ? CL_Hurt_RelativeAngle (cl.refdef.viewangles[YAW], attack_yaw) : 999.0f;
		Com_Printf ("CL_Hurt: sf=%d hp=%d(-%d) arm=-%d fl=%d kick=(%.2f,%.2f) vel=(%.0f,%.0f) -> %s yaw=%.1f rel=%.1f\n",
			hurt_pending.serverframe, health, health_drop, armor_drop, flashes,
			ps->kick_angles[PITCH], ps->kick_angles[ROLL],
			hurt_pending.velocity[0], hurt_pending.velocity[1],
			src_name, attack_yaw, rel);
	}

	if (!got_yaw)
		return;

	intensity = 0.65f + (float)(health_drop + armor_drop) * 0.012f;
	if (health <= 0)
		intensity = 1.0f;
	if (intensity < 0.65f)
		intensity = 0.65f;
	else if (intensity > 1.0f)
		intensity = 1.0f;

	hurt_attack_yaw = attack_yaw;
	hurt_time_ms = cls.realtime;
	hurt_intensity = intensity;
	hurt_active = true;
}

static void DrawGradientStrip (float x0, float y0, float x1, float y1,
	float ix1, float iy1, float ix0, float iy0,
	float a0, float a1)
{
	if (re.DrawQuadRGBA)
	{
		float xy[8];
		float rgba[16];

		xy[0] = x0;  xy[1] = y0;
		xy[2] = x1;  xy[3] = y1;
		xy[4] = ix1; xy[5] = iy1;
		xy[6] = ix0; xy[7] = iy0;

		/* Outer edge: vivid crimson red; inner edge: smooth fade to 0 alpha */
		rgba[0]  = 0.96f; rgba[1]  = 0.07f; rgba[2]  = 0.05f; rgba[3]  = a0;
		rgba[4]  = 0.96f; rgba[5]  = 0.07f; rgba[6]  = 0.05f; rgba[7]  = a1;
		rgba[8]  = 0.72f; rgba[9]  = 0.02f; rgba[10] = 0.02f; rgba[11] = 0.0f;
		rgba[12] = 0.72f; rgba[13] = 0.02f; rgba[14] = 0.02f; rgba[15] = 0.0f;

		re.DrawQuadRGBA (xy, rgba);
	}
	else if (re.DrawFillRGBAlpha)
	{
		/* Legacy ref_gl fallback: 4 stepped translucent strips */
		float amid = 0.5f * (a0 + a1);
		int s;
		for (s = 0; s < 4; s++)
		{
			float f0 = (float)s * 0.25f;
			float f1 = (float)(s + 1) * 0.25f;
			float bx0 = x0 + (ix0 - x0) * f0;
			float by0 = y0 + (iy0 - y0) * f0;
			float bx1 = x1 + (ix1 - x1) * f1;
			float by1 = y1 + (iy1 - y1) * f1;
			float minx = bx0 < bx1 ? bx0 : bx1;
			float miny = by0 < by1 ? by0 : by1;
			float w = (bx0 < bx1 ? bx1 - bx0 : bx0 - bx1) + 1.0f;
			float h = (by0 < by1 ? by1 - by0 : by0 - by1) + 1.0f;
			float sa = amid * (1.0f - (f0 + f1) * 0.5f);
			if (sa > 0.005f)
				re.DrawFillRGBAlpha ((int)minx, (int)miny, (int)w, (int)h, 0.94f, 0.06f, 0.04f, sa);
		}
	}
}

void CL_Hurt_Draw (void)
{
	int		age;
	float	base_alpha, rel_deg;
	float	W, H, max_depth;
	int		edge, k;

	if (!cl_hurt_indicator)
		cl_hurt_indicator = Cvar_Get ("cl_hurt_indicator", "1", CVAR_ARCHIVE);
	if (!cl_hurt_indicator->value || !hurt_active || cls.state != ca_active)
		return;
	if (cl.frame.valid && HurtSuppressedForState (&cl.frame.playerstate))
	{
		hurt_active = false;
		return;
	}

	age = cls.realtime - hurt_time_ms;
	if (age < 0 || age >= HURT_DURATION_MS)
	{
		hurt_active = false;
		return;
	}

	base_alpha = CL_Hurt_FadeAlpha (age, HURT_DURATION_MS, hurt_intensity) * 0.80f;
	if (base_alpha <= 0.004f)
		return;

	rel_deg = CL_Hurt_RelativeAngle (cl.refdef.viewangles[YAW], hurt_attack_yaw);

	W = (float)viddef.width;
	H = (float)viddef.height;
	max_depth = (W < H ? W : H) * 0.14f;
	if (max_depth < 36.0f)
		max_depth = 36.0f;

	/* Mitered 4-edge ring: corners share exact diagonal inner vertices (zero overlap/seams) */
	for (edge = 0; edge < 4; edge++)
	{
		for (k = 0; k < HURT_EDGE_SEGS; k++)
		{
			float t0 = (float)k / (float)HURT_EDGE_SEGS;
			float t1 = (float)(k + 1) / (float)HURT_EDGE_SEGS;
			float sx0, sy0, sx1, sy1;
			float w0, w1;

			if (edge == 0)		/* Top: left -> right */
			{
				sx0 = t0 * 2.0f - 1.0f; sy0 = -1.0f;
				sx1 = t1 * 2.0f - 1.0f; sy1 = -1.0f;
			}
			else if (edge == 1)	/* Right: top -> bottom */
			{
				sx0 = 1.0f; sy0 = t0 * 2.0f - 1.0f;
				sx1 = 1.0f; sy1 = t1 * 2.0f - 1.0f;
			}
			else if (edge == 2)	/* Bottom: right -> left */
			{
				sx0 = 1.0f - t0 * 2.0f; sy0 = 1.0f;
				sx1 = 1.0f - t1 * 2.0f; sy1 = 1.0f;
			}
			else				/* Left: bottom -> top */
			{
				sx0 = -1.0f; sy0 = 1.0f - t0 * 2.0f;
				sx1 = -1.0f; sy1 = 1.0f - t1 * 2.0f;
			}

			w0 = CL_Hurt_EdgeWeight (rel_deg, sx0, sy0);
			w1 = CL_Hurt_EdgeWeight (rel_deg, sx1, sy1);
			if (w0 > 0.002f || w1 > 0.002f)
			{
				float ox0 = (sx0 * 0.5f + 0.5f) * W;
				float oy0 = (sy0 * 0.5f + 0.5f) * H;
				float ox1 = (sx1 * 0.5f + 0.5f) * W;
				float oy1 = (sy1 * 0.5f + 0.5f) * H;
				float d0 = max_depth * (0.42f + 0.58f * w0);
				float d1 = max_depth * (0.42f + 0.58f * w1);
				float ix0 = ox0 - sx0 * d0;
				float iy0 = oy0 - sy0 * d0;
				float ix1 = ox1 - sx1 * d1;
				float iy1 = oy1 - sy1 * d1;

				DrawGradientStrip (ox0, oy0, ox1, oy1, ix1, iy1, ix0, iy0,
					base_alpha * w0, base_alpha * w1);
			}
		}
	}
}
