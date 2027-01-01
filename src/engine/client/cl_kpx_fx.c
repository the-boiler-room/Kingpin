/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_kpx_fx.c: Client-side KPX gameplay visuals, sideband parsers, and HUD overlays.
 */

#include "client.h"
#include "cl_kpx_fx.h"
#include "cl_hudfx.h"
#include "cl_vr.h"
#include "../qcommon/kp_svopts.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
#endif

#include <ctype.h>

extern int		cl_hmg_flash_time;
extern int		CL_HMGFlashActive (void);
extern void		SCR_HudBegin (void);
extern void		SCR_HudEnd (void);
extern float	SCR_HudScale (void);
extern cvar_t	*cl_parental_lock;

#ifndef SFX_FLAG_GRAVITY
#define SFX_FLAG_GRAVITY	1
#endif

/* ============================================================================
 * Client CVARs (registered on CL_KPX_FX_Init and lazily ensured)
 * ============================================================================ */
static cvar_t	*cv_cl_armor_puff = NULL;
static cvar_t	*cv_r_blood_lighting = NULL;
static cvar_t	*cv_cl_hmg_muzzle = NULL;
static cvar_t	*cv_cl_hmg_sfx = NULL;
static cvar_t	*cv_cl_bag_view = NULL;
static cvar_t	*cv_cl_bm_winner = NULL;
static cvar_t	*cv_cl_taunt_anim_fix = NULL;
static cvar_t	*cv_g_entity_scale = NULL;
static cvar_t	*cv_cl_crash_radar = NULL;
static cvar_t	*cv_cl_crash_scope = NULL;
static cvar_t	*cv_cl_crash_countdown = NULL;
static cvar_t	*cv_cl_crash_last_alive = NULL;
static cvar_t	*cv_cl_bot_icon = NULL;

static void CL_KPX_EnsureCvars (void)
{
	if (!cv_cl_armor_puff)
		cv_cl_armor_puff = Cvar_Get ("cl_armor_puff", "1", CVAR_ARCHIVE);
	if (!cv_r_blood_lighting)
		cv_r_blood_lighting = Cvar_Get ("r_blood_lighting", "1", CVAR_ARCHIVE);
	if (!cv_cl_hmg_muzzle)
		cv_cl_hmg_muzzle = Cvar_Get ("cl_hmg_muzzle", "1", CVAR_ARCHIVE);
	if (!cv_cl_hmg_sfx)
		cv_cl_hmg_sfx = Cvar_Get ("cl_hmg_sfx", "1", CVAR_ARCHIVE);
	if (!cv_cl_bag_view)
		cv_cl_bag_view = Cvar_Get ("cl_bag_view", "1", CVAR_ARCHIVE);
	if (!cv_cl_bm_winner)
		cv_cl_bm_winner = Cvar_Get ("cl_bm_winner", "1", CVAR_ARCHIVE);
	if (!cv_cl_taunt_anim_fix)
		cv_cl_taunt_anim_fix = Cvar_Get ("cl_taunt_anim_fix", "1", CVAR_ARCHIVE);
	if (!cv_g_entity_scale)
		cv_g_entity_scale = Cvar_Get ("g_entity_scale", "1", CVAR_ARCHIVE);
	if (!cv_cl_crash_radar)
		cv_cl_crash_radar = Cvar_Get ("cl_crash_radar", "1", CVAR_ARCHIVE);
	if (!cv_cl_crash_scope)
		cv_cl_crash_scope = Cvar_Get ("cl_crash_scope", "1", CVAR_ARCHIVE);
	if (!cv_cl_crash_countdown)
		cv_cl_crash_countdown = Cvar_Get ("cl_crash_countdown", "1", CVAR_ARCHIVE);
	if (!cv_cl_crash_last_alive)
		cv_cl_crash_last_alive = Cvar_Get ("cl_crash_last_alive", "1", CVAR_ARCHIVE);
	if (!cv_cl_bot_icon)
		cv_cl_bot_icon = Cvar_Get ("cl_bot_icon", "1", CVAR_ARCHIVE);
}

/* ============================================================================
 * State pools (cleared per map / connection in CL_KPX_FX_Clear)
 * ============================================================================ */

/* 1. World-space item respawn cooldown timers */
typedef struct
{
	qboolean	active;
	int			entnum;
	vec3_t		origin;
	int			elapsed_ms;
	int			dur_ms;
	int			category;
	char		icon[32];
} cl_item_timer_t;

static cl_item_timer_t	cl_item_timers[KP_MAX_WORLD_WHEELS];
static int				cl_item_timer_last_rt = 0;

/* 2. Uncapped entity scale sideband overrides (Protocol 32 fallback) */
#ifdef KPX_DEFAULT_MAX_EDICTS
#define KPX_ESCALE_MAX	KPX_DEFAULT_MAX_EDICTS
#else
#define KPX_ESCALE_MAX	MAX_EDICTS
#endif

static float			cl_escales[KPX_ESCALE_MAX];
static byte				cl_escale_valid[KPX_ESCALE_MAX];

/* 3. Carrying >= $100 fluttering dollar bills */
#define KPX_MAX_CASH_BILLS	256

typedef struct
{
	qboolean	active;
	vec3_t		origin;
	vec3_t		vel;
	float		age;
	float		max_age;
	float		phase;
	float		flutter_freq;
	float		flutter_amp;
	float		term_vel;
	float		yaw;
	float		size;
} cl_cash_bill_t;

typedef struct
{
	int			seen_sframe;
	int			tier;
	qboolean	is_local;
	vec3_t		origin;
	float		accum;
} cl_cash_carrier_t;

static cl_cash_bill_t		cl_cash_bills[KPX_MAX_CASH_BILLS];
static cl_cash_carrier_t	cl_cash_carriers[KPX_DEFAULT_MAX_CLIENTS];
static int					cl_cash_last_rt = 0;

/* 4. First-person view bag bob + quick raise/lower state */
static float				cl_viewbag_bob_phase = 0.0f;
static float				cl_viewbag_bob_amp = 0.0f;
static float				cl_viewbag_raise = 0.0f;
static int					cl_viewbag_last_cash = 0;
static int					cl_viewbag_last_rt = 0;

/* Centerprint deposit enrichment state */
static int					cl_last_deposit_cp_rt = 0;
static int					cl_center_deposit_team = 0;

/* 5. Bagman end-of-game winner + MVP ("Louie's house") state */
typedef struct
{
	qboolean	valid;
	qboolean	seen_intermission;
	int			recv_rt;
	int			win_team;		/* 0=tie, 1=team1, 2=team2 */
	int			t1_score;
	int			t2_score;
	int			mvp_team;		/* 0=neutral, 1=team1, 2=team2 */
	char		mvp_name[64];
	char		win_team_name[64];
} cl_bm_winner_state_t;

static cl_bm_winner_state_t	cl_bm_winner_state;
static char					cl_bm_layout_mvp_name[64];
static int					cl_bm_layout_mvp_team = 0;

/* 5b. Auto-balance team assignment banner ("\x7Fp autobal <team> <team_name>") */
#define KPX_AUTOBAL_DEFAULT_MS	6500
#define KPX_AUTOBAL_FADEIN_MS	220
#define KPX_AUTOBAL_FADEOUT_MS	600

typedef struct
{
	qboolean	active;
	qboolean	is_test;
	int			team;				/* 1=team1, 2=team2 */
	char		team_name_upper[64];
	int			start_rt;
	int			dur_ms;
} cl_autobal_banner_t;

static cl_autobal_banner_t	cl_autobal_banner;

#ifdef KPX_ENABLE_VISUAL_ARMOR
/* 6. Fitted player armor probe cache (avoids repeated FS_LoadFile hits per frame;
 *    stores only presence flags, never renderer pointers, so vid_restart is safe) */
#define KPX_ARMOR_PROBE_CACHE	32

typedef struct
{
	char		model_dir[48];
	signed char	mdx_state[3][2];	/* [zone: 0=head,1=body,2=legs][heavy: 0=lt,1=hv]: 0=unknown, -1=no, 1=yes */
	signed char	skin_state[3][2];	/* 0=unknown, -1=none, 1=.tga, 2=.pcx */
} cl_armor_probe_t;

static cl_armor_probe_t		cl_armor_probes[KPX_ARMOR_PROBE_CACHE];
static int					cl_armor_probe_count = 0;
#endif

/* 7. Crash smooth high-FPS vector radar ("\x7Fp cradar ..." + Wave 2 binary svc_cradar) */
#define KPX_CRADAR_TIMEOUT_MS	1500

typedef struct
{
	qboolean			valid;
	int					last_rt;
	float				server_yaw;
	float				range_u;
	int					flags;		/* CL_CRADAR_FLAG_* (1=team1, 2=team2, 4=planted, 8=carry, 16=VIP, 32=spec, 64=chasing, 128=counts) */
	int					num_blips;
	cl_cradar_blip_t	blips[KPX_MAX_CRADAR_BLIPS];
} cl_cradar_state_t;

static cl_cradar_state_t	cl_cradar;

/* 7c. Wave 2 B5 instant hit confirmation cue (svc_hitconfirm) */
#define KPX_HITCONF_DUR_MS	180

typedef struct
{
	qboolean	active;
	int			start_rt;
	byte		flags;
	int			damage;
	byte		weapon_id;
	byte		recent_seqs[16];
	int			recent_pos;
	int			recent_cnt;
} cl_hitconfirm_t;

static cl_hitconfirm_t		cl_hitconfirm;

/* 7b. Crash pre-round movement-lock countdown ("\x7Fp chold <rem_ms> [total_ms]" + PMF_NO_PREDICTION fallback) */
#define KPX_CRASH_GO_MS		480

typedef struct
{
	qboolean	active;
	qboolean	from_wire;
	qboolean	prev_locked;
	qboolean	go_armed;
	int			recv_rt;
	int			rem_ms;
	int			total_ms;
	int			go_start_rt;
} cl_crash_hold_t;

static cl_crash_hold_t		cl_crash_hold;
static qboolean				cl_crash_roundover = false;
static int					cl_crash_last_round = -1;

/* 8. Crash client-side bomb lowering while planting / raising on retract / lowered drop */
typedef struct
{
	float		prog;
	int			last_stars;
	int			dir;
	int			last_rt;
	int			planted_rt;
	float		planted_frac;
	vec3_t		planted_org;
	int			world_entnum;
	int			world_start_rt;
	int			world_last_seen_rt;
	float		world_spawn_z;
	float		world_rest_z;
	float		world_lowered_z;
	qboolean	world_active;
} cl_bomb_lower_t;

static cl_bomb_lower_t		cl_bomb_lower;

/* 8b. Crash melee kick animation state per player entity (1..KPX_DEFAULT_MAX_CLIENTS) */
typedef struct
{
	qboolean	active;
	qboolean	hold_air;
	qboolean	retracting;
	int			start_rt;
	int			dur_ms;
	int			retract_start_rt;
	int			retract_dur_ms;
	float		retract_from_ext;
	float		retract_from_deg;
	float		retract_from_lean;
	int			hit_kind;
} cl_crash_kick_t;

static cl_crash_kick_t		cl_crash_kicks[KPX_DEFAULT_MAX_CLIENTS];

#define KPX_KICK_MDX_CACHE_MAX	12

typedef struct
{
	char		model_dir[48];
	qboolean	loaded;
	qboolean	has_isolated_leg;
	unsigned	leg_mask;
	int			num_frames;
	int			pose_frame;
	vec3_t		pose_hip;
	vec3_t		f0_hip;
	vec3_t		*pelvis_hip;
	vec3_t		*waist;
} cl_kpx_kick_mdx_t;

static cl_kpx_kick_mdx_t	cl_kick_mdx_cache[KPX_KICK_MDX_CACHE_MAX];
static int					cl_kick_mdx_cache_count = 0;

static void CL_KPX_KickCacheClear (void)
{
	int	i;

	for (i = 0; i < KPX_KICK_MDX_CACHE_MAX; i++)
	{
		if (cl_kick_mdx_cache[i].pelvis_hip)
		{
			free (cl_kick_mdx_cache[i].pelvis_hip);
			cl_kick_mdx_cache[i].pelvis_hip = NULL;
		}
		if (cl_kick_mdx_cache[i].waist)
		{
			free (cl_kick_mdx_cache[i].waist);
			cl_kick_mdx_cache[i].waist = NULL;
		}
		cl_kick_mdx_cache[i].loaded = false;
		cl_kick_mdx_cache[i].model_dir[0] = 0;
	}
	cl_kick_mdx_cache_count = 0;
}

/* 9. Client team & bot-name cache (survives disconnects within a map, cleared on map change) */
#define KPX_CLIENT_CACHE_MAX	64

typedef struct
{
	char	name[MAX_QPATH];
	int		team_live;		/* 0=unknown, 1=team1, 2=team2 (from RF2_TEAM / stats / join msg) */
	int		team_skin;		/* 0=unknown, 1=team1, 2=team2 (from CS_PLAYERSKINS 05x/03x) */
	byte	is_bot;			/* 1 if name starts with '+' and len >= 2 */
} cl_kpx_client_entry_t;

static cl_kpx_client_entry_t	cl_kpx_clients[KPX_CLIENT_CACHE_MAX];
static int						cl_kpx_client_count = 0;
static int						cl_kpx_client_scan_frame = -1;
static int						cl_bot_icon_avail = 0;
static int						cl_bot_icon_check_frame = -1;

extern kbutton_t			in_attack;

/* ============================================================================
 * Helpers
 * ============================================================================ */

static void CL_KPX_CopyStr (char *dst, const char *src, size_t dst_sz)
{
	if (!dst || dst_sz == 0)
		return;
	if (!src)
	{
		dst[0] = 0;
		return;
	}
	strncpy (dst, src, dst_sz - 1);
	dst[dst_sz - 1] = 0;
}

static qboolean CL_KPX_StrContainsI (const char *hay, const char *needle);

static void CL_KPX_ParseTeamNamesFromStatusbar (char *t1_out, size_t t1_sz, char *t2_out, size_t t2_sz)
{
	const char	*sb;
	const char	*p;
	int			t;

	CL_KPX_CopyStr (t1_out, "Dragons", t1_sz);
	CL_KPX_CopyStr (t2_out, "Nikki's Boyz", t2_sz);

	if (!cl.configstrings)
		return;
	sb = cl.configstrings[CS_STATUSBAR];
	if (!sb || !sb[0])
		return;
	p = strstr (sb, "teams ");
	if (!p)
		return;
	p += 6;

	for (t = 0; t < 2; t++)
	{
		char	*dst = (t == 0) ? t1_out : t2_out;
		size_t	dsz = (t == 0) ? t1_sz : t2_sz;
		size_t	n = 0;

		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;
		if (*p == '"')
		{
			p++;
			while (*p && *p != '"')
			{
				if (n + 1 < dsz)
					dst[n++] = *p;
				p++;
			}
			if (*p == '"')
				p++;
		}
		else
		{
			while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
			{
				if (n + 1 < dsz)
					dst[n++] = *p;
				p++;
			}
		}
		if (n > 0)
			dst[n] = 0;
	}
}

qboolean CL_KPX_IsCrashMode (void)
{
	const char	*gvar = Cvar_VariableString ("game");
	const char	*sb;

	if (Q_strncasecmp (cl.gamedir, "crash", 5) == 0)
		return true;
	if (gvar && Q_strncasecmp (gvar, "crash", 5) == 0)
		return true;
	if (cl_cradar.valid && (cls.realtime - cl_cradar.last_rt) <= KPX_CRADAR_TIMEOUT_MS)
		return true;
	if (cl.configstrings)
	{
		sb = cl.configstrings[CS_STATUSBAR];
		if (sb && strstr (sb, "teams "))
		{
			char	t1[64], t2[64];
			CL_KPX_ParseTeamNamesFromStatusbar (t1, sizeof(t1), t2, sizeof(t2));
			if (CL_KPX_StrContainsI (t1, "crash") || CL_KPX_StrContainsI (t2, "mafia"))
				return true;
		}
	}
	return false;
}

static qboolean CL_KPX_IsBagmanActive (void)
{
	const char	*sb;

	if (!cl.configstrings)
		return false;
	if (CL_KPX_IsCrashMode ())
		return false;
	sb = cl.configstrings[CS_STATUSBAR];
	if (!sb || !sb[0])
		return false;
	if (strstr (sb, "bagcash"))
		return true;
	return false;
}

static void CL_KPX_TrimSpaces (char *s)
{
	char	*start;
	size_t	len;

	if (!s || !s[0])
		return;
	start = s;
	while (*start && isspace ((unsigned char)*start))
		start++;
	if (start != s)
		memmove (s, start, strlen (start) + 1);
	len = strlen (s);
	while (len > 0 && isspace ((unsigned char)s[len - 1]))
		s[--len] = 0;
}

static void CL_KPX_ParsePlayerModelDir (int pslot, char *out_dir, size_t out_sz)
{
	const char	*cs;
	const char	*p;
	const char	*slash;
	size_t		n;

	out_dir[0] = 0;
	if (!cl.configstrings || pslot < 0 || pslot >= CL_MAX_CLIENTS ())
		return;
	cs = cl.configstrings[CL_CS_PLAYERSKINS () + pslot];
	if (!cs || !cs[0])
		return;
	p = strchr (cs, '\\');
	if (!p)
		return;
	p++;
	slash = strchr (p, '/');
	if (!slash)
		slash = strchr (p, '\\');
	if (!slash || slash <= p)
		return;
	n = (size_t)(slash - p);
	if (n >= out_sz)
		n = out_sz - 1;
	memcpy (out_dir, p, n);
	out_dir[n] = 0;
}

/* ============================================================================
 * Lifecycle: Init & Clear
 * ============================================================================ */

static void CL_KPX_TriggerAutoBalanceBanner (int team, const char *team_name, int dur_ms, qboolean is_test)
{
	char	t1[64], t2[64];
	char	raw[64];
	size_t	i, n;

	if (team != 1 && team != 2)
		return;
	if (!is_test && !KP_OptEnabled ("sv_auto_balance"))
		return;

	raw[0] = 0;
	if (team_name && team_name[0])
	{
		CL_KPX_CopyStr (raw, team_name, sizeof(raw));
		CL_KPX_TrimSpaces (raw);
	}
	if (!raw[0])
	{
		CL_KPX_ParseTeamNamesFromStatusbar (t1, sizeof(t1), t2, sizeof(t2));
		CL_KPX_CopyStr (raw, (team == 1) ? t1 : t2, sizeof(raw));
		CL_KPX_TrimSpaces (raw);
	}
	if (!raw[0])
		CL_KPX_CopyStr (raw, (team == 1) ? "DRAGONS" : "NIKKI'S BOYZ", sizeof(raw));

	n = strlen (raw);
	if (n >= sizeof(cl_autobal_banner.team_name_upper))
		n = sizeof(cl_autobal_banner.team_name_upper) - 1;
	for (i = 0; i < n; i++)
		cl_autobal_banner.team_name_upper[i] = (char)toupper ((unsigned char)raw[i]);
	cl_autobal_banner.team_name_upper[n] = 0;

	cl_autobal_banner.team = team;
	cl_autobal_banner.start_rt = cls.realtime;
	cl_autobal_banner.dur_ms = (dur_ms >= 1000) ? dur_ms : KPX_AUTOBAL_DEFAULT_MS;
	cl_autobal_banner.is_test = is_test;
	cl_autobal_banner.active = true;
}

static void CL_KPX_AutoBalTest_f (void)
{
	const char	*arg1;
	const char	*arg2;
	int			team;
	int			dur_ms = KPX_AUTOBAL_DEFAULT_MS;

	if (Cmd_Argc () < 2)
	{
		Com_Printf ("Usage: cl_autobal_test <1|2|off> [team_name] [dur_ms]\n");
		return;
	}
	arg1 = Cmd_Argv (1);
	if (!Q_stricmp (arg1, "off") || !Q_stricmp (arg1, "clear") || !Q_stricmp (arg1, "0"))
	{
		memset (&cl_autobal_banner, 0, sizeof(cl_autobal_banner));
		return;
	}
	team = atoi (arg1);
	if (team != 1 && team != 2)
		team = 1;
	arg2 = (Cmd_Argc () >= 3) ? Cmd_Argv (2) : "";
	if (Cmd_Argc () >= 4)
		dur_ms = atoi (Cmd_Argv (3));
	CL_KPX_TriggerAutoBalanceBanner (team, arg2, dur_ms, true);
}

void CL_KPX_FX_Init (void)
{
	CL_KPX_EnsureCvars ();
	CL_KPX_FX_Clear ();
	Cmd_AddCommand ("cl_autobal_test", CL_KPX_AutoBalTest_f);
}

void CL_KPX_FX_Clear (void)
{
	memset (cl_item_timers, 0, sizeof(cl_item_timers));
	cl_item_timer_last_rt = 0;

	memset (cl_escales, 0, sizeof(cl_escales));
	memset (cl_escale_valid, 0, sizeof(cl_escale_valid));

	memset (cl_cash_bills, 0, sizeof(cl_cash_bills));
	memset (cl_cash_carriers, 0, sizeof(cl_cash_carriers));
	cl_cash_last_rt = 0;

	cl_viewbag_bob_phase = 0.0f;
	cl_viewbag_bob_amp = 0.0f;
	cl_viewbag_raise = 0.0f;
	cl_viewbag_last_cash = 0;
	cl_viewbag_last_rt = 0;
	cl_last_deposit_cp_rt = 0;
	cl_center_deposit_team = 0;

	memset (&cl_bm_winner_state, 0, sizeof(cl_bm_winner_state));
	cl_bm_layout_mvp_name[0] = 0;
	cl_bm_layout_mvp_team = 0;

	memset (&cl_autobal_banner, 0, sizeof(cl_autobal_banner));

#ifdef KPX_ENABLE_VISUAL_ARMOR
	memset (cl_armor_probes, 0, sizeof(cl_armor_probes));
	cl_armor_probe_count = 0;
#endif

	memset (&cl_cradar, 0, sizeof(cl_cradar));
	memset (&cl_hitconfirm, 0, sizeof(cl_hitconfirm));
	memset (&cl_crash_hold, 0, sizeof(cl_crash_hold));
	cl_crash_roundover = false;
	cl_crash_last_round = -1;

	memset (&cl_bomb_lower, 0, sizeof(cl_bomb_lower));
	cl_bomb_lower.last_stars = -1;

	memset (cl_crash_kicks, 0, sizeof(cl_crash_kicks));
	CL_KPX_KickCacheClear ();

	memset (cl_kpx_clients, 0, sizeof(cl_kpx_clients));
	cl_kpx_client_count = 0;
	cl_kpx_client_scan_frame = -1;
	cl_bot_icon_avail = 0;
	cl_bot_icon_check_frame = -1;

	if (re.SetWorldWheels)
		re.SetWorldWheels (NULL, 0);
}

/* ============================================================================
 * Sideband Patch Command Parser ("\x7Fp itm / itmc / escale / bmwin")
 * ============================================================================ */

static void CL_KPX_RemoveItemTimer (int entnum)
{
	int	i;

	for (i = 0; i < KP_MAX_WORLD_WHEELS; i++)
	{
		if (cl_item_timers[i].active && (entnum < 0 || cl_item_timers[i].entnum == entnum))
			cl_item_timers[i].active = false;
	}
}

static void CL_KPX_NormalizeIconName (const char *raw, int cat, char *out, size_t out_sz)
{
	static const char *const fallback_icons[6] = {
		"h_chest_hvy",
		"h_lmed",
		"h_pistol_mag",
		"h_tgun",
		"h_missle",
		"h_adrenaline"
	};
	const char	*s = raw;
	size_t		n = 0;

	if (!out || out_sz == 0)
		return;
	out[0] = 0;

	if (s && s[0])
	{
		while (*s == '/' || *s == '\\')
			s++;
		if (Q_strncasecmp (s, "pics/", 5) == 0 || Q_strncasecmp (s, "pics\\", 5) == 0)
			s += 5;
		while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && n + 1 < out_sz)
		{
			char c = *s++;
			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			if (c == '\\')
				c = '/';
			out[n++] = c;
		}
		out[n] = 0;
		if (n > 4 && !Q_stricmp (out + n - 4, ".tga"))
			out[n - 4] = 0;
		else if (n > 4 && !Q_stricmp (out + n - 4, ".pcx"))
			out[n - 4] = 0;
		else if (n > 4 && !Q_stricmp (out + n - 4, ".png"))
			out[n - 4] = 0;
	}

	if (!out[0])
	{
		if (cat < 0 || cat > 5)
			cat = 0;
		CL_KPX_CopyStr (out, fallback_icons[cat], out_sz);
	}
}

static void CL_KPX_UpsertItemTimer (int entnum, float x, float y, float z, int dur_ms, int cat, const char *icon)
{
	int	i;
	int	slot = -1;
	int	oldest_slot = 0;
	int	smallest_rem = 0x7fffffff;

	if (dur_ms <= 0)
	{
		CL_KPX_RemoveItemTimer (entnum);
		return;
	}
	if (cat < 0)
		cat = 0;
	if (cat > 5)
		cat = 5;

	for (i = 0; i < KP_MAX_WORLD_WHEELS; i++)
	{
		if (cl_item_timers[i].active && cl_item_timers[i].entnum == entnum)
		{
			slot = i;
			break;
		}
		if (slot < 0 && !cl_item_timers[i].active)
			slot = i;
		if (cl_item_timers[i].active)
		{
			int rem = cl_item_timers[i].dur_ms - cl_item_timers[i].elapsed_ms;
			if (rem < smallest_rem)
			{
				smallest_rem = rem;
				oldest_slot = i;
			}
		}
	}

	if (slot < 0)
		slot = oldest_slot;

	cl_item_timers[slot].active = true;
	cl_item_timers[slot].entnum = entnum;
	cl_item_timers[slot].origin[0] = x;
	cl_item_timers[slot].origin[1] = y;
	cl_item_timers[slot].origin[2] = z;
	cl_item_timers[slot].elapsed_ms = 0;
	cl_item_timers[slot].dur_ms = dur_ms;
	cl_item_timers[slot].category = cat;
	CL_KPX_NormalizeIconName (icon, cat, cl_item_timers[slot].icon, sizeof(cl_item_timers[slot].icon));
}

qboolean CL_KPX_HandlePatchCmd (const char *cmd)
{
	char		buf[1536];
	const char	*p;
	size_t		len;

	if (!cmd || !cmd[0])
		return false;

	CL_KPX_CopyStr (buf, cmd, sizeof(buf));
	len = strlen (buf);
	while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n'
		|| buf[len - 1] == ' ' || buf[len - 1] == '\t'))
	{
		buf[--len] = 0;
	}

	p = buf;
	if ((unsigned char)p[0] == 0x7f && p[1] == 'p' && (p[2] == ' ' || p[2] == '\t' || p[2] == 0))
		p += 2;
	while (*p == ' ' || *p == '\t')
		p++;

	/* itm <entnum> <x> <y> <z> <dur_ms> <cat> [icon] */
	if (strncmp (p, "itm", 3) == 0 && (p[3] == ' ' || p[3] == '\t'))
	{
		int		entnum, dur_ms, cat, parsed;
		float	x, y, z;
		char	icon[32];

		icon[0] = 0;
		parsed = sscanf (p + 3, "%d %f %f %f %d %d %31s", &entnum, &x, &y, &z, &dur_ms, &cat, icon);
		if (parsed >= 6)
			CL_KPX_UpsertItemTimer (entnum, x, y, z, dur_ms, cat, (parsed >= 7) ? icon : NULL);
		return true;
	}

	/* itmc <entnum> */
	if (strncmp (p, "itmc", 4) == 0 && (p[4] == ' ' || p[4] == '\t' || p[4] == 0))
	{
		int	entnum = -1;

		if (p[4] != 0 && sscanf (p + 4, "%d", &entnum) == 1)
			CL_KPX_RemoveItemTimer (entnum);
		else if (p[4] == 0)
			CL_KPX_RemoveItemTimer (-1);
		return true;
	}

	/* escale <entnum> <float_scale> */
	if (strncmp (p, "escale", 6) == 0 && (p[6] == ' ' || p[6] == '\t'))
	{
		int		entnum;
		float	fscale;

		if (sscanf (p + 6, "%d %f", &entnum, &fscale) == 2)
		{
			if (entnum >= 0 && entnum < KPX_ESCALE_MAX)
			{
				cl_escales[entnum] = fscale;
				cl_escale_valid[entnum] = 1;
			}
		}
		return true;
	}

	/* vrfl <0|1> — authoritative local flashlight state from KPX server */
	if (strncmp (p, "vrfl", 4) == 0 && (p[4] == ' ' || p[4] == '\t'))
	{
		int fl_on = 0;
		if (sscanf (p + 4, "%d", &fl_on) == 1)
			CL_FL_SetAuthoritativeLocal (fl_on ? 1 : 0);
		return true;
	}

	/* vrapi <0|1> — server supports KPX VR helper commands (vr_act_or_reload, vr_left_trigger, vr_melee) */
	if (strncmp (p, "vrapi", 5) == 0 && (p[5] == ' ' || p[5] == '\t'))
	{
		int on = 0;
		if (sscanf (p + 5, "%d", &on) == 1)
			CL_VR_SetServerVRAPI (on ? 1 : 0);
		return true;
	}

	/* bmwin <win_team> <t1_score> <t2_score> <mvp_team> <mvp_name>|<win_team_name> */
	if (strncmp (p, "bmwin", 5) == 0 && (p[5] == ' ' || p[5] == '\t'))
	{
		int			win_team = 0, t1_score = 0, t2_score = 0, mvp_team = 0;
		int			consumed = 0;
		const char	*rest;
		const char	*bar;

		if (sscanf (p + 5, "%d %d %d %d%n", &win_team, &t1_score, &t2_score, &mvp_team, &consumed) >= 4)
		{
			memset (&cl_bm_winner_state, 0, sizeof(cl_bm_winner_state));
			cl_bm_winner_state.valid = true;
			cl_bm_winner_state.seen_intermission = false;
			cl_bm_winner_state.recv_rt = cls.realtime;
			cl_bm_winner_state.win_team = win_team;
			cl_bm_winner_state.t1_score = t1_score;
			cl_bm_winner_state.t2_score = t2_score;
			cl_bm_winner_state.mvp_team = mvp_team;

			rest = p + 5 + consumed;
			while (*rest == ' ' || *rest == '\t')
				rest++;

			if (*rest)
			{
				bar = strchr (rest, '|');
				if (bar)
				{
					size_t	mlen = (size_t)(bar - rest);
					if (mlen >= sizeof(cl_bm_winner_state.mvp_name))
						mlen = sizeof(cl_bm_winner_state.mvp_name) - 1;
					memcpy (cl_bm_winner_state.mvp_name, rest, mlen);
					cl_bm_winner_state.mvp_name[mlen] = 0;
					CL_KPX_CopyStr (cl_bm_winner_state.win_team_name, bar + 1,
						sizeof(cl_bm_winner_state.win_team_name));
				}
				else
				{
					CL_KPX_CopyStr (cl_bm_winner_state.mvp_name, rest,
						sizeof(cl_bm_winner_state.mvp_name));
				}
				CL_KPX_TrimSpaces (cl_bm_winner_state.mvp_name);
				CL_KPX_TrimSpaces (cl_bm_winner_state.win_team_name);
			}
		}
		return true;
	}

	/* cradar <yaw_deg> <range_u> <flags> <count> <type,dx,dy,dz> ...  (or "cradar off" / "cradar clear") */
	if (strncmp (p, "cradar", 6) == 0 && (p[6] == ' ' || p[6] == '\t'))
	{
		float		yaw_deg = 0.0f, range_u = 2200.0f;
		int			flags = 0, count = 0, consumed = 0;
		const char	*q = p + 6;

		while (*q == ' ' || *q == '\t')
			q++;
		if (Q_strncasecmp ((char *)q, "off", 3) == 0 || Q_strncasecmp ((char *)q, "clear", 5) == 0)
		{
			cl_cradar.valid = false;
			cl_cradar.num_blips = 0;
			return true;
		}

		if (sscanf (p + 6, "%f %f %d %d%n", &yaw_deg, &range_u, &flags, &count, &consumed) >= 4)
		{
			if (range_u < 100.0f)
				range_u = 2200.0f;
			if (count < 0)
				count = 0;
			if (count > KPX_MAX_CRADAR_BLIPS)
				count = KPX_MAX_CRADAR_BLIPS;

			cl_cradar.valid = true;
			cl_cradar.last_rt = cls.realtime;
			cl_cradar.server_yaw = yaw_deg;
			cl_cradar.range_u = range_u;
			cl_cradar.flags = flags;
			cl_cradar.num_blips = 0;

			q = p + 6 + consumed;
			while (*q && cl_cradar.num_blips < count)
			{
				int		btype = 0, tok_n = 0;
				float	bdx = 0.0f, bdy = 0.0f, bdz = 0.0f;

				while (*q == ' ' || *q == '\t')
					q++;
				if (!*q)
					break;
				if (sscanf (q, "%d,%f,%f,%f%n", &btype, &bdx, &bdy, &bdz, &tok_n) == 4 && tok_n > 0)
				{
					cl_cradar_blip_t *bl = &cl_cradar.blips[cl_cradar.num_blips++];
					bl->type = btype;
					bl->dx = bdx;
					bl->dy = bdy;
					bl->dz = bdz;
					q += tok_n;
				}
				else
				{
					while (*q && *q != ' ' && *q != '\t')
						q++;
				}
			}
		}
		return true;
	}

	/* sndofs <entnum> <chan> <sound_idx> <vol> <atten> <offset_ms> */
	if (strncmp (p, "sndofs", 6) == 0 && (p[6] == ' ' || p[6] == '\t'))
	{
		int		entnum = 0, chan = 0, sound_idx = 0, offset_ms = 0;
		float	vol = 1.0f, atten = 3.0f;

		if (KP_OptEnabled ("sv_stealth_doors")
			&& sscanf (p + 6, "%d %d %d %f %f %d", &entnum, &chan, &sound_idx, &vol, &atten, &offset_ms) == 6)
		{
			if (sound_idx > 0 && sound_idx < CL_MAX_SOUNDS ())
			{
				struct sfx_s *sfx = cl.sound_precache[sound_idx];
				if (!sfx && cl.configstrings && cl.configstrings[CL_CS_SOUNDS () + sound_idx][0])
				{
					sfx = S_RegisterSound (cl.configstrings[CL_CS_SOUNDS () + sound_idx]);
					cl.sound_precache[sound_idx] = sfx;
				}
				if (vol < 0.0f) vol = 0.0f;
				else if (vol > 1.0f) vol = 1.0f;
				if (atten < 0.0f) atten = 0.0f;
				if (offset_ms < 0) offset_ms = 0;
				Com_DPrintf ("KPX sndofs: ent=%d chan=%d idx=%d vol=%.2f atten=%.2f ofs=%dms\n",
					entnum, chan, sound_idx, vol, atten, offset_ms);
				if (sfx)
					S_StartSoundOffset (NULL, entnum, chan & 7, sfx, vol, atten, 0.0f, offset_ms * 0.001f);
			}
		}
		return true;
	}

	/* ckick <entnum> <dur_ms> <hit_kind> [hold_air] */
	if (strncmp (p, "ckick", 5) == 0 && (p[5] == ' ' || p[5] == '\t'))
	{
		int	entnum = 0, dur_ms = 420, hit_kind = 0, hold_air = 0;
		int	n = sscanf (p + 5, "%d %d %d %d", &entnum, &dur_ms, &hit_kind, &hold_air);

		if (KP_OptEnabled ("crash_kick") && n >= 1 && entnum >= 1 && entnum <= CL_MAX_CLIENTS ())
		{
			if (dur_ms < 120) dur_ms = 120;
			else if (dur_ms > 1200) dur_ms = 1200;
			CL_KPX_OnCrashKick (entnum, dur_ms, hit_kind, (n >= 4 && hold_air != 0) ? true : false);
		}
		return true;
	}

	/* ckickend <entnum> [retract_ms] */
	if (strncmp (p, "ckickend", 8) == 0 && (p[8] == ' ' || p[8] == '\t'))
	{
		int	entnum = 0, retract_ms = 160;
		int	n = sscanf (p + 8, "%d %d", &entnum, &retract_ms);

		if (KP_OptEnabled ("crash_kick") && n >= 1 && entnum >= 1 && entnum <= CL_MAX_CLIENTS ())
			CL_KPX_OnCrashKickEnd (entnum, retract_ms);
		return true;
	}

	/* cround <roundnum>: Crash round restart — purge leftover previous-round client ragdoll corpses */
	if (strncmp (p, "cround", 6) == 0 && (p[6] == ' ' || p[6] == '\t' || p[6] == '\0'))
	{
		int	roundnum = 0;
		int	n = (p[6] != '\0') ? sscanf (p + 6, "%d", &roundnum) : 0;

		if (n < 1 || roundnum != cl_crash_last_round)
		{
			cl_crash_last_round = (n >= 1) ? roundnum : (cl_crash_last_round + 1);
			cl_crash_roundover = false;
			cl_bomb_lower.world_entnum = 0;
			cl_bomb_lower.world_start_rt = 0;
#ifdef KP_OPTIONAL_RAGDOLL
			if (cl.configstrings && cl.configstrings[CL_CS_MODELS () + 1][0])
				rd_joy_client_map (cl.configstrings[CL_CS_MODELS () + 1]);
#endif
		}
		return true;
	}

	/* autobal <team> [team_name] */
	if (strncmp (p, "autobal", 7) == 0 && (p[7] == ' ' || p[7] == '\t'))
	{
		int			team = 0;
		int			consumed = 0;
		const char	*rest;

		if (KP_OptEnabled ("sv_auto_balance")
			&& sscanf (p + 7, "%d%n", &team, &consumed) >= 1 && (team == 1 || team == 2))
		{
			rest = p + 7 + consumed;
			while (*rest == ' ' || *rest == '\t')
				rest++;
			CL_KPX_TriggerAutoBalanceBanner (team, rest, KPX_AUTOBAL_DEFAULT_MS, false);
		}
		return true;
	}

	/* chold <rem_ms> [total_ms] */
	if (strncmp (p, "chold", 5) == 0 && (p[5] == ' ' || p[5] == '\t'))
	{
		int rem_ms = 0, total_ms = 0;
		int n = sscanf (p + 5, "%d %d", &rem_ms, &total_ms);

		if (n >= 1)
		{
			if (rem_ms <= 0)
			{
				if (cl_crash_hold.active && cl_crash_hold.go_armed && !cl_crash_roundover)
					cl_crash_hold.go_start_rt = cls.realtime;
				cl_crash_hold.active = false;
				cl_crash_hold.from_wire = false;
				cl_crash_hold.go_armed = false;
				cl_crash_hold.rem_ms = 0;
			}
			else
			{
				if (rem_ms > 15000) rem_ms = 15000;
				if (n < 2 || total_ms < rem_ms)
					total_ms = (rem_ms > 1200) ? 3000 : 1000;
				if (total_ms > 15000) total_ms = 15000;
				cl_crash_hold.active = true;
				cl_crash_hold.from_wire = true;
				cl_crash_hold.go_armed = true;
				cl_crash_hold.go_start_rt = 0;
				cl_crash_hold.recv_rt = cls.realtime;
				cl_crash_hold.rem_ms = rem_ms;
				cl_crash_hold.total_ms = total_ms;
				cl_crash_roundover = false;
			}
		}
		return true;
	}

	return false;
}

/* ============================================================================
 * Protocol 32 Uncapped Entity Scale Resolution
 * ============================================================================ */

float CL_KPX_ResolveScale (int entnum, float wire_scale)
{
	CL_KPX_EnsureCvars ();

	if (cls.serverProtocol == PROTOCOL_KPX)
		return wire_scale;
	if (!KP_OptEnabled ("g_entity_scale"))
		return wire_scale;
	if (entnum < 0 || entnum >= KPX_ESCALE_MAX || !cl_escale_valid[entnum])
		return wire_scale;

	/* Protect against recycled edict slots on Protocol 32: a scaled point entity carries
	 * either a non-zero clamped wire_scale or RF2_SCALE_NO_ZOFF on its current state. */
	if (fabsf (wire_scale) < 0.005f)
	{
		if (!cl_entities || entnum >= CL_MAX_EDICTS ()
			|| !(cl_entities[entnum].current.renderfx2 & RF2_SCALE_NO_ZOFF))
			return wire_scale;
	}

	return cl_escales[entnum];
}

/* ============================================================================
 * Silent Armor Ricochet Sparks (TE_SPLASH + SPLASH_ARMOR)
 * Matches SPLASH_SPARKS_P visuals without cl_sfx_arc "BZZT" electrical noise.
 * ============================================================================ */

void CL_KPX_ArmorImpact (vec3_t org, vec3_t dir, int count)
{
	vec3_t		vel;
	cspark_t	*sp;
	int			i;

	CL_KPX_EnsureCvars ();

	/* Always notify directional hurt HUD on armor hits too */
	CL_Hurt_RecordImpact (org, dir, true);

	if (!KP_OptEnabled ("cl_armor_puff"))
	{
		/* Vanilla 1.21 fallback for SPLASH_ARMOR (>6) */
		CL_ParticleEffect (org, dir, 0, count);
		return;
	}

	if (count < 1)
		count = 1;
	else if (count > 32)
		count = 32;

	for (i = count; i > 0; i--)
	{
		vel[0] = (float)((Q_rand () & 255) - 128);
		vel[1] = (float)((Q_rand () & 255) - 128);
		vel[2] = dir[2];
		sp = CL_SpawnSpark (org, vel, (float)(frand () * 0.6400000000000001), 0.1f);
		if (sp)
			sp->light = 32;
		vel[0] = (float)((Q_rand () & 255) - 128);
		vel[1] = (float)((Q_rand () & 255) - 128);
		CL_SpawnSpark (org, vel, 0.2f, 0.05f);
	}
}

/* ============================================================================
 * Visual 3-Zone Player Armor Models with 3 Wear States (deferred: KPX_ENABLE_VISUAL_ARMOR)
 * ============================================================================ */

#ifdef KPX_ENABLE_VISUAL_ARMOR
static cl_armor_probe_t *CL_KPX_GetArmorProbe (const char *model_dir)
{
	int	i;

	if (!model_dir || !model_dir[0])
		return NULL;

	for (i = 0; i < cl_armor_probe_count; i++)
	{
		if (Q_stricmp (cl_armor_probes[i].model_dir, (char *)model_dir) == 0)
			return &cl_armor_probes[i];
	}

	if (cl_armor_probe_count >= KPX_ARMOR_PROBE_CACHE)
		return NULL;

	i = cl_armor_probe_count++;
	memset (&cl_armor_probes[i], 0, sizeof(cl_armor_probes[i]));
	CL_KPX_CopyStr (cl_armor_probes[i].model_dir, model_dir, sizeof(cl_armor_probes[i].model_dir));
	return &cl_armor_probes[i];
}

static qboolean CL_KPX_GetLerpedPartBBox (struct model_s *mod, int frame, int oldframe, float backlerp,
	vec3_t out_mins, vec3_t out_maxs)
{
	vec3_t	cmin, cmax, omin, omax;
	int		k;
	float	flerp;

	if (!mod || !re.ModelPartBBox)
		return false;

	if (!re.ModelPartBBox (mod, frame, cmin, cmax))
		return false;

	if (oldframe != frame && backlerp > 0.001f && re.ModelPartBBox (mod, oldframe, omin, omax))
	{
		flerp = 1.0f - backlerp;
		for (k = 0; k < 3; k++)
		{
			out_mins[k] = omin[k] * backlerp + cmin[k] * flerp;
			out_maxs[k] = omax[k] * backlerp + cmax[k] * flerp;
		}
	}
	else
	{
		VectorCopy (cmin, out_mins);
		VectorCopy (cmax, out_maxs);
	}
	return true;
}

static void CL_KPX_LocalToWorldOffset (const vec3_t angles, const vec3_t local_off, vec3_t out_world)
{
	vec3_t	fwd, right, up;
	int		k;

	/* Matches R_RotateForEntity / cl_ents.c waist-ring convention: +X=fwd, +Y=-right, +Z=up */
	AngleVectors ((float *)angles, fwd, right, up);
	for (k = 0; k < 3; k++)
		out_world[k] = fwd[k] * local_off[0] - right[k] * local_off[1] + up[k] * local_off[2];
}

/* Matches gl_armorskin.h bit layout: bits 0..3 wear, 8..9 team, 10..11 zone, 12 heavy */
#define KPX_ARMORSKIN_PACK(wear, team, zone, heavy) \
	(((wear) & 0x0F) | (((team) & 0x03) << 8) | (((zone) & 0x03) << 10) | (((heavy) & 0x01) << 12))

static qboolean CL_KPX_GetTeamplayContext (qboolean *out_is_crash,
	char *t1_out, size_t t1_sz, char *t2_out, size_t t2_sz);
static int CL_KPX_TeamFromSkinString (const char *skin_cs);

void CL_KPX_AddPlayerArmor (const entity_state_t *s1, const clientinfo_t *ci,
	const entity_t *base_ent, const vec3_t upper_offset,
	float upper_pitch, float upper_roll, qboolean upper_active)
{
	static const char *const zone_names[3] = { "head", "body", "legs" };
	static const int part_indices[3] = { 0, 2, 1 };		/* ci->model[]: 0=head, 1=legs, 2=body */
	static const char *const pu_models[3][2] = {
		{ "models/pu_icon/armor_head/armor_head.md2", "models/pu_icon/armor_head/armor_head_hd.md2" },
		{ "models/pu_icon/armor/tris.md2",            "models/pu_icon/armor/armorhdtop.md2" },
		{ "models/pu_icon/armor_lo/armor_lo.md2",     "models/pu_icon/armor_lo/armor_lo_hd.md2" }
	};
	static const char *const pu_skins[3][2] = {
		{ "models/pu_icon/armor_head/armor_head.tga", "models/pu_icon/armor_head/armor_head_hd.tga" },
		{ "models/pu_icon/armor/armor_vest.tga",      "models/pu_icon/armor/armor_hd_top.tga" },
		{ "models/pu_icon/armor_lo/armor_lo.tga",     "models/pu_icon/armor_lo/armor_lo_hd.tga" }
	};

	int					codes[3];
	int					z;
	int					pslot;
	int					armor_team = 0;
	char				model_dir[48];
	cl_armor_probe_t	*probe;
	float				player_grow;
	qboolean			crouching;
	qboolean			have_head_bb, have_body_bb, have_legs_bb;
	vec3_t				head_min, head_max, body_min, body_max, legs_min, legs_max;
#ifdef KP_OPTIONAL_RAGDOLL
	uint32_t			rd_extra_inv[3] = { 0, 0, 0 };
#endif

	if (!s1 || !ci || !base_ent)
		return;
	if (!KP_OptEnabled ("sv_visual_armor"))
		return;
	if (base_ent->flags & RF_VIEWERMODEL)
		return;

	codes[0] = (int)((s1->renderfx2 >> RF2_ARMOR_HEAD_SHIFT) & RF2_ARMOR_MASK);
	codes[1] = (int)((s1->renderfx2 >> RF2_ARMOR_BODY_SHIFT) & RF2_ARMOR_MASK);
	codes[2] = (int)((s1->renderfx2 >> RF2_ARMOR_LEGS_SHIFT) & RF2_ARMOR_MASK);
	if (!codes[0] && !codes[1] && !codes[2])
		return;

	/* Skip dead / corpse / ragdoll actors */
	if ((s1->frame >= 231 && s1->frame <= 306) || s1->frame >= 374 || s1->model_parts[3].modelindex != 255)
		return;
#ifdef KP_OPTIONAL_RAGDOLL
	if (rd_joy_has_actor ((uint32_t)s1->number))
		return;
	rd_joy_get_invisible ((uint32_t)s1->number, rd_extra_inv);
#endif

	pslot = s1->skinnum & 0xff;
	CL_KPX_ParsePlayerModelDir (pslot, model_dir, sizeof(model_dir));
	probe = CL_KPX_GetArmorProbe (model_dir);

	/* Bagman/TDM team-coordinated armor styling (Variation 2: Dragons crimson / Nikki ochre-gold).
	 * Leave DM, SP, and Crash on stock neutral charcoal armor. */
	if (!CL_KPX_IsCrashMode ())
	{
		int tbits = s1->renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
		if (tbits == RF2_TEAM1)
			armor_team = 1;
		else if (tbits == RF2_TEAM2)
			armor_team = 2;
		else
		{
			qboolean is_crash_ctx = false;
			int max_c = CL_MAX_CLIENTS ();
			int cs_ps = CL_CS_PLAYERSKINS ();
			if (CL_KPX_GetTeamplayContext (&is_crash_ctx, NULL, 0, NULL, 0) && !is_crash_ctx
				&& cl.configstrings && pslot >= 0 && pslot < max_c)
			{
				armor_team = CL_KPX_TeamFromSkinString (cl.configstrings[cs_ps + pslot]);
			}
		}
	}

	player_grow = base_ent->scale + 1.0f;
	if (player_grow < 0.05f)
		player_grow = 0.05f;
	crouching = (s1->frame >= 307 && s1->frame <= 373) ? true : false;

	/* Query tight per-part vertex bounds once so head/torso/legs stay anatomically aligned
	 * (avoids outstretched pistol/rifle arm bias on body.mdx and wide-stride bias on legs.mdx). */
	have_head_bb = CL_KPX_GetLerpedPartBBox (ci->model[0] ? ci->model[0] : cl.baseclientinfo.model[0],
		base_ent->frame, base_ent->oldframe, base_ent->backlerp, head_min, head_max);
	have_legs_bb = CL_KPX_GetLerpedPartBBox (ci->model[1] ? ci->model[1] : cl.baseclientinfo.model[1],
		base_ent->frame, base_ent->oldframe, base_ent->backlerp, legs_min, legs_max);
	have_body_bb = CL_KPX_GetLerpedPartBBox (ci->model[2] ? ci->model[2] : cl.baseclientinfo.model[2],
		base_ent->frame, base_ent->oldframe, base_ent->backlerp, body_min, body_max);

	for (z = 0; z < 3; z++)
	{
		int				code = codes[z];
		int				heavy, wear, part_idx;
		qboolean		is_upper;
		entity_t		armor;
		struct model_s	*fitted_mod = NULL;
		struct model_s	*part_mod;
		struct model_s	*pu_mod;
		char			path[MAX_QPATH];

		if (code <= 0 || code > 6)
			continue;

		part_idx = part_indices[z];
		is_upper = (z != 2) ? true : false;

		/* Respect hidden/gibbed limb masks (including ragdoll hide masks, e.g. headless) */
		if (!cl_parental_lock->value)
		{
			unsigned int	inv_mask = (unsigned int)s1->model_parts[part_idx].invisible_objects;
#ifdef KP_OPTIONAL_RAGDOLL
			inv_mask |= rd_extra_inv[part_idx];
#endif
			if (inv_mask & 1u)
				continue;
		}

		heavy = (code >= 4) ? 1 : 0;
		wear = heavy ? (code - 4) : (code - 1);
		if (wear < 0)
			wear = 0;
		if (wear > 2)
			wear = 2;

		/* Prepare base armor entity (strip team-grenade bits so armor is never team-tinted!) */
		memset (&armor, 0, sizeof(armor));
		armor.model_lighting = base_ent->model_lighting;
		armor.flags = base_ent->flags & ~(RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE | RF_VIEWERMODEL);
		armor.alpha = base_ent->alpha;
		armor.renderfx2 = (base_ent->renderfx2 & ~(RF2_DIR_LIGHTS | RF2_TEAM1 | RF2_TEAM2
			| RF2_MONEYBAG | RF2_CASH_TIER_MASK
			| RF2_ARMOR_HEAD_MASK | RF2_ARMOR_BODY_MASK | RF2_ARMOR_LEGS_MASK));
		armor.anim = 0;
		armor.has_parts = 0;
		armor.invisible_objects = 0;
		armor.skinnum = 0;
		armor.skin = NULL;

		/* 1. Prefer fitted players/<model>/armor_{head,body,legs}_{lt,hv}.mdx if installed */
		if (probe)
		{
			Com_sprintf (path, sizeof(path), "players/%s/armor_%s_%s.mdx",
				model_dir, zone_names[z], heavy ? "hv" : "lt");
			if (probe->mdx_state[z][heavy] == 0)
				probe->mdx_state[z][heavy] = (FS_LoadFile (path, NULL) > 0) ? 1 : -1;

			if (probe->mdx_state[z][heavy] > 0)
				fitted_mod = re.RegisterModel (path);
		}

		if (fitted_mod)
		{
			armor.model = fitted_mod;
			armor.frame = base_ent->frame;
			armor.oldframe = base_ent->oldframe;
			armor.backlerp = base_ent->backlerp;
			armor.scale = base_ent->scale;
			VectorCopy (base_ent->origin, armor.origin);
			VectorCopy (base_ent->oldorigin, armor.oldorigin);
			VectorCopy (base_ent->angles, armor.angles);

			if (is_upper && upper_active)
			{
				if (upper_offset)
				{
					VectorAdd (armor.origin, upper_offset, armor.origin);
					VectorCopy (armor.origin, armor.oldorigin);
				}
				armor.angles[PITCH] += upper_pitch;
				armor.angles[ROLL] += upper_roll;
			}

			if ((wear > 0 || armor_team != 0) && re.BuildArmorWearSkin && probe)
			{
				char	spath[MAX_QPATH];
				struct image_s *bskin = NULL;

				if (probe->skin_state[z][heavy] == 0)
				{
					Com_sprintf (spath, sizeof(spath), "players/%s/armor_%s_%s.tga",
						model_dir, zone_names[z], heavy ? "hv" : "lt");
					if (FS_LoadFile (spath, NULL) > 0)
						probe->skin_state[z][heavy] = 1;
					else
					{
						Com_sprintf (spath, sizeof(spath), "players/%s/armor_%s_%s.pcx",
							model_dir, zone_names[z], heavy ? "hv" : "lt");
						probe->skin_state[z][heavy] = (FS_LoadFile (spath, NULL) > 0) ? 2 : -1;
					}
				}
				if (probe->skin_state[z][heavy] > 0)
				{
					Com_sprintf (spath, sizeof(spath), "players/%s/armor_%s_%s.%s",
						model_dir, zone_names[z], heavy ? "hv" : "lt",
						(probe->skin_state[z][heavy] == 1) ? "tga" : "pcx");
					bskin = re.RegisterSkin (spath);
					if (bskin)
						armor.skin = re.BuildArmorWearSkin (bskin, KPX_ARMORSKIN_PACK (wear, armor_team, z, heavy));
				}
			}

			V_AddEntity (&armor);
			continue;
		}

		/* 2. Fallback: anchor stock Kingpin pu_icon armor MD2 via tight re.ModelPartBBox */
		pu_mod = re.RegisterModel ((char *)pu_models[z][heavy]);
		if (!pu_mod)
			continue;

		part_mod = ci->model[part_idx];
		if (!part_mod)
			part_mod = cl.baseclientinfo.model[part_idx];
		(void)part_mod;

		{
			vec3_t	pmin, pmax, pctr, psize;
			vec3_t	amin, amax, actr, asize;
			vec3_t	target_local, rot_actr, world_off, armor_angles;
			float	fit_scale = 0.55f;
			float	eff_grow;
			qboolean have_bb = false;

			if (z == 0 && have_head_bb)
			{
				VectorCopy (head_min, pmin);
				VectorCopy (head_max, pmax);
				have_bb = true;
			}
			else if (z == 1 && have_body_bb)
			{
				VectorCopy (body_min, pmin);
				VectorCopy (body_max, pmax);
				have_bb = true;
			}
			else if (z == 2 && have_legs_bb)
			{
				VectorCopy (legs_min, pmin);
				VectorCopy (legs_max, pmax);
				have_bb = true;
			}

			if (!have_bb)
			{
				/* Safe anatomical fallback bounds matching male_thug if ModelPartBBox unavailable */
				if (z == 0)
				{
					VectorSet (pmin, -8.0f, -5.0f, crouching ? 25.0f : 38.0f);
					VectorSet (pmax,  2.0f,  3.0f, crouching ? 35.0f : 48.0f);
				}
				else if (z == 1)
				{
					VectorSet (pmin, -12.0f, -10.0f, crouching ? 7.0f  : 20.0f);
					VectorSet (pmax,   6.0f,   8.0f, crouching ? 28.0f : 42.0f);
				}
				else
				{
					VectorSet (pmin, -12.0f, -10.0f, -25.0f);
					VectorSet (pmax,   6.0f,   8.0f, crouching ? 7.0f : 20.0f);
				}
			}

			VectorAdd (pmin, pmax, pctr);
			VectorScale (pctr, 0.5f, pctr);
			VectorSubtract (pmax, pmin, psize);

			if (!re.ModelPartBBox || !re.ModelPartBBox (pu_mod, 0, amin, amax))
			{
				if (z == 0)
				{
					VectorSet (amin, -11.3f, -9.4f, -15.0f);
					VectorSet (amax,  10.0f,  9.9f,   3.0f);
				}
				else if (z == 1)
				{
					VectorSet (amin, heavy ? -25.4f : -11.3f, -9.2f, -15.5f);
					VectorSet (amax, heavy ?  25.5f :  11.2f,  8.5f,  15.3f);
				}
				else
				{
					VectorSet (amin, -22.1f, -12.8f, -15.1f);
					VectorSet (amax,  21.7f,  12.8f,  -3.4f);
				}
			}

			VectorAdd (amin, amax, actr);
			VectorScale (actr, 0.5f, actr);
			VectorSubtract (amax, amin, asize);

			VectorCopy (base_ent->angles, armor_angles);
			if (is_upper && upper_active)
			{
				armor_angles[PITCH] += upper_pitch;
				armor_angles[ROLL] += upper_roll;
			}

			VectorCopy (pctr, target_local);

			if (z == 0)
			{
				/* Helmet sits snugly over the upper skull facing +X (head.mdx ~10u tall) */
				float	az = (asize[2] > 1.0f) ? asize[2] : 18.0f;
				float	head_h = psize[2];
				if (head_h < 6.0f) head_h = 10.0f;
				if (head_h > 16.0f) head_h = 11.0f;
				fit_scale = (head_h / az) * (heavy ? 0.80f : 0.86f);
				if (fit_scale < 0.35f) fit_scale = 0.35f;
				if (fit_scale > 0.72f) fit_scale = 0.72f;
				target_local[2] += head_h * 0.12f;
				VectorCopy (actr, rot_actr);
			}
			else if (z == 1)
			{
				/* Vest/Jacket MD2 spans shoulders along local X and depth along Y -> yaw +90.
				 * Anchor torso along the spine between head & legs (avoids outstretched arm bias
				 * in body.mdx on pistol/rifle frames where body bbox Z stretches to 35u and X shifts forward). */
				float	az = (asize[2] > 1.0f) ? asize[2] : 30.5f;
				float	torso_h = psize[2];

				if (have_head_bb && have_legs_bb)
				{
					float	hcx = 0.5f * (head_min[0] + head_max[0]);
					float	hcy = 0.5f * (head_min[1] + head_max[1]);
					float	lcx = 0.5f * (legs_min[0] + legs_max[0]);
					float	lcy = 0.5f * (legs_min[1] + legs_max[1]);
					float	top_z = have_body_bb ? body_max[2] : head_min[2];
					float	bot_z = legs_max[2];

					if (top_z - bot_z >= 10.0f && top_z - bot_z <= 32.0f)
						torso_h = top_z - bot_z;
					target_local[0] = hcx * 0.65f + lcx * 0.35f;
					target_local[1] = hcy * 0.65f + lcy * 0.35f;
					target_local[2] = 0.5f * (bot_z + head_min[2]);
				}
				if (torso_h < 14.0f) torso_h = 18.0f;
				if (torso_h > 26.0f) torso_h = 22.0f;

				fit_scale = (torso_h / az) * (heavy ? 0.78f : 0.90f);
				if (fit_scale < 0.38f) fit_scale = 0.38f;
				if (fit_scale > (heavy ? 0.64f : 0.74f))
					fit_scale = heavy ? 0.64f : 0.74f;

				armor_angles[YAW] += 90.0f;
				/* Rotating armor local coords by +90 deg around +Z maps (x, y, z) -> (-y, x, z) */
				rot_actr[0] = -actr[1];
				rot_actr[1] =  actr[0];
				rot_actr[2] =  actr[2];
			}
			else
			{
				/* Leg armor MD2 lies horizontally along X (waist at +X, ankles at -X) -> pitch -90.
				 * Blend XY toward head spine slightly so wide running strides keep pelvis centered. */
				float	ax = (asize[0] > 1.0f) ? asize[0] : 43.9f;
				float	legs_h = psize[2];

				if (legs_h < 18.0f) legs_h = 28.0f;
				if (legs_h > 50.0f) legs_h = 45.0f;

				if (have_head_bb)
				{
					float	hcx = 0.5f * (head_min[0] + head_max[0]);
					float	hcy = 0.5f * (head_min[1] + head_max[1]);
					target_local[0] = pctr[0] * 0.75f + hcx * 0.25f;
					target_local[1] = pctr[1] * 0.75f + hcy * 0.25f;
				}
				target_local[2] += legs_h * 0.08f;

				fit_scale = (legs_h / ax) * 0.72f;
				if (fit_scale < 0.35f) fit_scale = 0.35f;
				if (fit_scale > 0.78f) fit_scale = 0.78f;

				armor_angles[PITCH] -= 90.0f;
				/* Under gl_rmdraw's Ry(pitch=-90 deg): (x, y, z) -> (-z, y, x) */
				rot_actr[0] = -actr[2];
				rot_actr[1] =  actr[1];
				rot_actr[2] =  actr[0];
			}

			/* Convert (target_local - rot_actr * fit_scale) * player_grow into world space */
			target_local[0] = (target_local[0] - rot_actr[0] * fit_scale) * player_grow;
			target_local[1] = (target_local[1] - rot_actr[1] * fit_scale) * player_grow;
			target_local[2] = (target_local[2] - rot_actr[2] * fit_scale) * player_grow;

			CL_KPX_LocalToWorldOffset (base_ent->angles, target_local, world_off);

			eff_grow = fit_scale * player_grow;
			armor.model = pu_mod;
			armor.frame = 0;
			armor.oldframe = 0;
			armor.backlerp = 0.0f;
			armor.scale = eff_grow - 1.0f;
			armor.renderfx2 |= RF2_SCALE_NO_ZOFF;

			VectorAdd (base_ent->origin, world_off, armor.origin);
			if (is_upper && upper_active && upper_offset)
				VectorAdd (armor.origin, upper_offset, armor.origin);
			VectorCopy (armor.origin, armor.oldorigin);
			VectorCopy (armor_angles, armor.angles);

			if ((wear > 0 || armor_team != 0) && re.BuildArmorWearSkin)
			{
				struct image_s *bskin = re.RegisterSkin ((char *)pu_skins[z][heavy]);
				if (bskin)
					armor.skin = re.BuildArmorWearSkin (bskin, KPX_ARMORSKIN_PACK (wear, armor_team, z, heavy));
			}

			V_AddEntity (&armor);
		}
	}
}
#else
void CL_KPX_AddPlayerArmor (const entity_state_t *s1, const clientinfo_t *ci,
	const entity_t *base_ent, const vec3_t upper_offset,
	float upper_pitch, float upper_roll, qboolean upper_active)
{
	(void)s1;
	(void)ci;
	(void)base_ent;
	(void)upper_offset;
	(void)upper_pitch;
	(void)upper_roll;
	(void)upper_active;
}
#endif

/* ============================================================================
 * First-Person Slung Money Bag Carry Indicator (Bagman)
 * ============================================================================ */

void CL_KPX_AddViewBag (const player_state_t *ps, const player_state_t *ops)
{
	extern int		scr_shot_flags;
	entity_t		bag;
	struct model_s	*mod;
	vec3_t			bfwd;
	float			dt, vx, vy, hspeed, target_amp;
	float			bob_x, bob_z, bob_roll;
	float			bag_grow, bag_fwd, bag_right, bag_up;
	float			inv, ease, raise_drop, raise_roll;
	int				dt_ms, bag_cash, eff_cash;
	qboolean		big_bag;

	(void)ops;
	CL_KPX_EnsureCvars ();

	if (!ps)
		return;
	if (scr_shot_flags & 4)
		return;
	if (!KP_OptEnabled ("cl_bag_view")
		|| ps->pmove.pm_type >= PM_DEAD
		|| ps->stats[STAT_HEALTH] <= 0
		|| (ps->pmove.pm_flags & PMF_CHASECAM)
		|| !CL_KPX_IsBagmanActive ())
	{
		/* Instant drop on death, spectator, chasecam, or leaving Bagman */
		cl_viewbag_raise = 0.0f;
		cl_viewbag_last_cash = 0;
		cl_viewbag_last_rt = 0;
		return;
	}

	if (cl_viewbag_last_rt == 0 || cl_paused->value)
		dt_ms = 0;
	else
		dt_ms = cls.realtime - cl_viewbag_last_rt;
	cl_viewbag_last_rt = cls.realtime;
	if (dt_ms < 0)
		dt_ms = 0;
	if (dt_ms > 50)
		dt_ms = 50;
	dt = dt_ms * 0.001f;

	bag_cash = ps->stats[STAT_BAGCASH];
	if (bag_cash > 0)
	{
		cl_viewbag_last_cash = bag_cash;
		if (dt > 0.0f)
		{
			cl_viewbag_raise += dt / 0.20f;
			if (cl_viewbag_raise > 1.0f)
				cl_viewbag_raise = 1.0f;
		}
		else if (cl_viewbag_raise <= 0.0f)
		{
			cl_viewbag_raise = 0.05f;
		}
	}
	else
	{
		if (cl_viewbag_raise <= 0.001f || cl_viewbag_last_cash <= 0)
		{
			cl_viewbag_raise = 0.0f;
			cl_viewbag_last_cash = 0;
			return;
		}
		if (dt > 0.0f)
		{
			cl_viewbag_raise -= dt / 0.18f;
			if (cl_viewbag_raise <= 0.0f)
			{
				cl_viewbag_raise = 0.0f;
				cl_viewbag_last_cash = 0;
				return;
			}
		}
	}

	eff_cash = (bag_cash > 0) ? bag_cash : cl_viewbag_last_cash;

	/* Stolen cash >= $100 switches to the full large sack at a bigger viewmodel scale;
	 * < $100 uses the smaller pouch so the upgrade at $100+ reads immediately in first-person.
	 * Distances keep closest vertices safely beyond r_gunnear (4.0). */
	big_bag = (eff_cash >= 100) ? true : false;
	if (big_bag)
	{
		mod = re.RegisterModel ("models/pu_icon/money/money_lg.md2");
		bag_grow = 0.42f;
		bag_fwd = 12.4f;
		bag_right = -9.2f;
		bag_up = -7.0f;
	}
	else
	{
		mod = re.RegisterModel ("models/pu_icon/money/money_sm.md2");
		if (mod)
		{
			bag_grow = 0.38f;
			bag_fwd = 12.2f;
			bag_right = -8.6f;
			bag_up = -4.8f;
		}
		else
		{
			mod = re.RegisterModel ("models/pu_icon/money/money_lg.md2");
			bag_grow = 0.28f;
			bag_fwd = 12.2f;
			bag_right = -8.6f;
			bag_up = -6.6f;
		}
	}
	if (!mod)
		return;

	/* Smooth ease-out cubic raise on pickup / lower on deposit */
	inv = 1.0f - cl_viewbag_raise;
	ease = 1.0f - inv * inv * inv;
	raise_drop = (1.0f - ease) * -10.5f;
	raise_roll = (1.0f - ease) * -18.0f;

	/* Smooth walk bob driven by horizontal player speed */
	vx = (float)cl.frame.kpx_pm_velocity[0] * 0.125f;
	vy = (float)cl.frame.kpx_pm_velocity[1] * 0.125f;
	if (vx == 0.0f && vy == 0.0f)
	{
		vx = (float)ps->pmove.velocity[0] * 0.125f;
		vy = (float)ps->pmove.velocity[1] * 0.125f;
	}
	hspeed = sqrtf (vx * vx + vy * vy);
	target_amp = hspeed / 280.0f;
	if (target_amp > 1.0f)
		target_amp = 1.0f;

	if (dt > 0.0f)
	{
		float	blend = dt * 8.0f;
		if (blend > 1.0f)
			blend = 1.0f;
		cl_viewbag_bob_amp += (target_amp - cl_viewbag_bob_amp) * blend;
		cl_viewbag_bob_phase += dt * (4.2f + cl_viewbag_bob_amp * 5.6f);
		if (cl_viewbag_bob_phase > 628.3185f)
			cl_viewbag_bob_phase -= 628.3185f;
	}

	bob_z = sinf (cl_viewbag_bob_phase * 2.0f) * (0.28f * cl_viewbag_bob_amp)
		+ sinf (cl.time * 0.002f) * 0.06f;
	bob_x = cosf (cl_viewbag_bob_phase) * (0.22f * cl_viewbag_bob_amp);
	bob_roll = cosf (cl_viewbag_bob_phase) * (2.2f * cl_viewbag_bob_amp);

	memset (&bag, 0, sizeof(bag));
	bag.model = mod;
	bag.flags = RF_WEAPONMODEL | RF_DEPTHHACK | RF_MINLIGHT;
	bag.renderfx2 = RF2_SCALE_NO_ZOFF;
	bag.scale = bag_grow - 1.0f;
	bag.frame = 0;
	bag.oldframe = 0;
	bag.backlerp = 0.0f;
	bag.anim = 0;

	/* Position close on the lower-left in camera space so it frames naturally like a slung sack.
	 * Note: gl_rmdraw automatically mirrors projection X (qglScalef(-1, 1, 1)) for
	 * RF_WEAPONMODEL when r_lefthand == 1 (hand 1), moving the bag cleanly to the right
	 * side opposite the left-handed weapon without double-flipping! */
	VectorCopy (cl.refdef.vieworg, bag.origin);
	VectorMA (bag.origin, bag_fwd, cl.v_forward, bag.origin);
	VectorMA (bag.origin, bag_right + bob_x, cl.v_right, bag.origin);
	VectorMA (bag.origin, bag_up + raise_drop + bob_z, cl.v_up, bag.origin);
	VectorCopy (bag.origin, bag.oldorigin);

	/* Angle in camera space so front/top of the bag show cleanly slung over the shoulder */
	VectorScale (cl.v_forward, 0.86f, bfwd);
	VectorMA (bfwd, 0.34f, cl.v_right, bfwd);
	VectorMA (bfwd, -0.38f, cl.v_up, bfwd);
	VectorNormalize (bfwd);
	vectoangles (bfwd, bag.angles);
	bag.angles[ROLL] = cl.refdef.viewangles[ROLL] - 14.0f + raise_roll + bob_roll;

	V_AddEntity (&bag);
}

/* ============================================================================
 * Crash Melee Kick (crash_kick): 1st-Person Kicking Leg & 3rd-Person Kick Anim
 * ============================================================================ */

static void CL_KPX_EvalKickCurve (float t, float *out_1p_ext, float *out_3p_deg, float *out_lean_deg);

void CL_KPX_OnCrashKick (int entnum, int dur_ms, int hit_kind, qboolean hold_air)
{
	cl_crash_kick_t	*k;

	if (!KP_OptEnabled ("crash_kick"))
		return;
	if (entnum < 1 || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return;
	if (dur_ms < 120)
		dur_ms = 120;
	else if (dur_ms > 1200)
		dur_ms = 1200;

	k = &cl_crash_kicks[entnum - 1];
	/* Seamless promotion when a same-frame jump upgrades an active kick into an airborne hold */
	if (hold_air && k->active && !k->retracting && (cls.realtime - k->start_rt) >= 0 && (cls.realtime - k->start_rt) < 160)
	{
		k->hold_air = true;
		Com_DPrintf ("KPX ckick promote hold_air: ent=%d\n", entnum);
		return;
	}

	memset (k, 0, sizeof(*k));
	k->active = true;
	k->hold_air = hold_air;
	k->start_rt = cls.realtime;
	k->dur_ms = dur_ms;
	k->hit_kind = hit_kind;
	Com_DPrintf ("KPX ckick: ent=%d dur=%d hit=%d air=%d\n", entnum, dur_ms, hit_kind, hold_air ? 1 : 0);
}

void CL_KPX_OnCrashKickEnd (int entnum, int retract_ms)
{
	cl_crash_kick_t	*k;
	int				elapsed;
	float			ext = 0.0f, deg = 0.0f, lean = 0.0f;

	if (entnum < 1 || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return;
	k = &cl_crash_kicks[entnum - 1];
	if (!k->active || k->retracting)
		return;
	if (retract_ms < 60)
		retract_ms = 60;
	else if (retract_ms > 400)
		retract_ms = 400;

	elapsed = cls.realtime - k->start_rt;
	if (elapsed < 0)
		elapsed = 0;

	if (k->hold_air)
	{
		if (elapsed < 145)
			CL_KPX_EvalKickCurve ((float)elapsed / 420.0f, &ext, &deg, &lean);
		else
		{
			float wave = sinf ((float)(elapsed - 145) * 0.015f);
			ext = 0.96f + 0.02f * wave;
			deg = 82.0f + 1.5f * wave;
			lean = 10.5f + 0.4f * wave;
		}
	}
	else if (k->dur_ms > 0 && elapsed < k->dur_ms)
	{
		CL_KPX_EvalKickCurve ((float)elapsed / (float)k->dur_ms, &ext, &deg, &lean);
	}
	else
	{
		k->active = false;
		return;
	}

	k->hold_air = false;
	k->retracting = true;
	k->retract_start_rt = cls.realtime;
	k->retract_dur_ms = retract_ms;
	k->retract_from_ext = ext;
	k->retract_from_deg = deg;
	k->retract_from_lean = lean;
	Com_DPrintf ("KPX ckickend: ent=%d retract=%dms ext=%.2f\n", entnum, retract_ms, ext);
}

static void CL_KPX_EvalKickCurve (float t, float *out_1p_ext, float *out_3p_deg, float *out_lean_deg)
{
	float	ext = 0.0f;
	float	deg = 0.0f;
	float	lean = 0.0f;

	if (t < 0.0f)
		t = 0.0f;
	if (t > 1.0f)
		t = 1.0f;

	if (t < 0.14f)
	{
		/* Quick wind-up / draw back */
		float u = t / 0.14f;
		float s = u * u * (3.0f - 2.0f * u);
		deg = -16.0f * s;
		ext = 0.16f * s;
		lean = -2.0f * s;
	}
	else if (t < 0.34f)
	{
		/* Snappy forward strike */
		float u = (t - 0.14f) / 0.20f;
		float inv = 1.0f - u;
		float s = 1.0f - inv * inv * inv;
		deg = -16.0f + 100.0f * s;	/* -16 -> +84 deg */
		ext = 0.16f + 0.84f * s;	/* 0.16 -> 1.00 */
		lean = -2.0f + 13.0f * s;	/* -2 -> +11 deg backward torso counterbalance */
	}
	else if (t < 0.56f)
	{
		/* Brief impact follow-through */
		float u = (t - 0.34f) / 0.22f;
		deg = 84.0f - 8.0f * u;		/* +84 -> +76 deg */
		ext = 1.00f - 0.08f * u;	/* 1.00 -> 0.92 */
		lean = 11.0f - 1.5f * u;
	}
	else
	{
		/* Smooth return to stance */
		float u = (t - 0.56f) / 0.44f;
		float s = u * u * (3.0f - 2.0f * u);
		deg = 76.0f * (1.0f - s);
		ext = 0.92f * (1.0f - s);
		lean = 9.5f * (1.0f - s);
	}

	if (out_1p_ext)
		*out_1p_ext = ext;
	if (out_3p_deg)
		*out_3p_deg = deg;
	if (out_lean_deg)
		*out_lean_deg = lean;
}

static qboolean CL_KPX_EvalKickState (int entnum, qboolean is_local, float *out_1p_ext, float *out_3p_deg, float *out_lean_deg)
{
	cl_crash_kick_t	*k;
	int				elapsed;
	float			t, ext = 0.0f, deg = 0.0f, lean = 0.0f;

	if (!KP_OptEnabled ("crash_kick"))
		return false;
	if (entnum < 1 || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return false;

	k = &cl_crash_kicks[entnum - 1];
	if (!k->active)
		return false;

	if (k->retracting)
	{
		int rel = cls.realtime - k->retract_start_rt;
		float u, s;
		if (rel < 0 || rel >= k->retract_dur_ms)
		{
			k->active = false;
			k->retracting = false;
			return false;
		}
		u = (float)rel / (float)k->retract_dur_ms;
		s = u * u * (3.0f - 2.0f * u);
		ext = k->retract_from_ext * (1.0f - s);
		deg = k->retract_from_deg * (1.0f - s);
		lean = k->retract_from_lean * (1.0f - s);
	}
	else if (k->hold_air)
	{
		elapsed = cls.realtime - k->start_rt;
		if (elapsed < 0 || elapsed >= 3200)
		{
			k->active = false;
			k->hold_air = false;
			return false;
		}
		/* Local ground-touch fallback so a dropped/delayed ckickend never leaves leg stuck after landing */
		if (is_local && elapsed >= 120 && (cl.frame.playerstate.pmove.pm_flags & PMF_ON_GROUND))
		{
			CL_KPX_OnCrashKickEnd (entnum, 140);
			return CL_KPX_EvalKickState (entnum, is_local, out_1p_ext, out_3p_deg, out_lean_deg);
		}
		if (elapsed < 145)
		{
			t = (float)elapsed / 420.0f;
			CL_KPX_EvalKickCurve (t, &ext, &deg, &lean);
		}
		else
		{
			float wave = sinf ((float)(elapsed - 145) * 0.015f);
			ext = 0.96f + 0.02f * wave;
			deg = 82.0f + 1.5f * wave;
			lean = 10.5f + 0.4f * wave;
		}
	}
	else
	{
		elapsed = cls.realtime - k->start_rt;
		if (elapsed < 0 || elapsed >= k->dur_ms)
		{
			k->active = false;
			return false;
		}
		t = (float)elapsed / (float)k->dur_ms;
		CL_KPX_EvalKickCurve (t, &ext, &deg, &lean);
	}

	if (out_1p_ext)
		*out_1p_ext = ext;
	if (out_3p_deg)
		*out_3p_deg = deg;
	if (out_lean_deg)
		*out_lean_deg = lean;
	return true;
}

qboolean CL_KPX_GetKickAnim (int entnum, float *out_kick_deg, float *out_lean_deg)
{
	qboolean is_local = (entnum == cl.playernum + 1) ? true : false;
	return CL_KPX_EvalKickState (entnum, is_local, NULL, out_kick_deg, out_lean_deg);
}

static void CL_KPX_DecodeMdxVertex (const byte *frame_ptr, int vidx, vec3_t out)
{
	float		sc[3], tr[3];
	const byte	*vp;

	memcpy (sc, frame_ptr, 12);
	memcpy (tr, frame_ptr + 12, 12);
	vp = frame_ptr + 40 + vidx * 4;
	out[0] = (float)vp[0] * sc[0] + tr[0];
	out[1] = (float)vp[1] * sc[1] + tr[1];
	out[2] = (float)vp[2] * sc[2] + tr[2];
}

static const cl_kpx_kick_mdx_t *CL_KPX_GetKickModelCache (const char *model_dir)
{
	char				dir[48];
	char				path[MAX_QPATH];
	cl_kpx_kick_mdx_t	*c = NULL;
	byte				*raw = NULL;
	int					flen, i, j;
	dmdx_t				hdr;
	unsigned char		*obj_bits = NULL;
	float				*f0_pos = NULL;
	int					thigh_obj = -1, foot_obj = -1;
	unsigned			leg_mask = 0u;
	int					seam_thigh[32], seam_pelvis[32], seam_count = 0;
	int					waist_v[10], waist_count = 0;
	int					best_pose = 0;
	float				best_pose_score = 1e30f;

	if (model_dir && model_dir[0])
		CL_KPX_CopyStr (dir, model_dir, sizeof(dir));
	else
		CL_KPX_CopyStr (dir, "male_thug", sizeof(dir));

	for (i = 0; i < cl_kick_mdx_cache_count; i++)
	{
		if (cl_kick_mdx_cache[i].loaded && !Q_stricmp (cl_kick_mdx_cache[i].model_dir, dir))
			return &cl_kick_mdx_cache[i];
	}

	if (cl_kick_mdx_cache_count < KPX_KICK_MDX_CACHE_MAX)
	{
		c = &cl_kick_mdx_cache[cl_kick_mdx_cache_count++];
	}
	else
	{
		c = &cl_kick_mdx_cache[KPX_KICK_MDX_CACHE_MAX - 1];
		if (c->pelvis_hip)
		{
			free (c->pelvis_hip);
			c->pelvis_hip = NULL;
		}
		if (c->waist)
		{
			free (c->waist);
			c->waist = NULL;
		}
	}

	memset (c, 0, sizeof(*c));
	CL_KPX_CopyStr (c->model_dir, dir, sizeof(c->model_dir));
	c->loaded = true;

	Com_sprintf (path, sizeof(path), "players/%s/legs.mdx", dir);
	flen = FS_LoadFile (path, (void **)&raw);
	if (flen < (int)sizeof(dmdx_t) || !raw)
	{
		if (raw)
			FS_FreeFile (raw);
		return c;
	}

	memcpy (&hdr, raw, sizeof(hdr));
	if (hdr.ident != IDMDXHEADER || hdr.version != MDX_VERSION
		|| hdr.num_frames <= 0 || hdr.num_frames > 2048
		|| hdr.num_xyz <= 0 || hdr.num_xyz > 4096
		|| hdr.framesize < 40 + 4 * hdr.num_xyz
		|| hdr.ofs_frames < (int)sizeof(dmdx_t)
		|| (int64_t)hdr.ofs_frames + (int64_t)hdr.num_frames * (int64_t)hdr.framesize > (int64_t)flen)
	{
		FS_FreeFile (raw);
		return c;
	}

	c->num_frames = hdr.num_frames;
	if (hdr.num_subobjects < 2 || hdr.ofs_glcmds < (int)sizeof(dmdx_t) || hdr.ofs_glcmds >= flen)
	{
		/* 1-subobject legs.mdx (e.g. stock male_vip & G-Man male_vip) -> whole-body jumping kick */
		FS_FreeFile (raw);
		return c;
	}

	obj_bits = (unsigned char *)calloc ((size_t)hdr.num_xyz, 1);
	f0_pos = (float *)malloc ((size_t)hdr.num_xyz * 3 * sizeof(float));
	if (!obj_bits || !f0_pos)
	{
		free (obj_bits);
		free (f0_pos);
		FS_FreeFile (raw);
		return c;
	}

	/* Walk MDX glcmds identically to gl_rmload.c to record per-vertex subobject membership */
	{
		int	pos = hdr.ofs_glcmds;
		while (pos + 4 <= flen)
		{
			int	count, obj, n, k;
			memcpy (&count, raw + pos, 4);
			pos += 4;
			if (count == 0)
				break;
			n = (count < 0) ? -count : count;
			if (pos + 4 > flen)
				break;
			memcpy (&obj, raw + pos, 4);
			pos += 4;
			if (n > 2048 || pos + n * 12 > flen)
				break;
			for (k = 0; k < n; k++)
			{
				int	vi;
				memcpy (&vi, raw + pos + k * 12 + 8, 4);
				if (vi >= 0 && vi < hdr.num_xyz && obj >= 0 && obj < 8)
					obj_bits[vi] |= (unsigned char)(1u << obj);
			}
			pos += n * 12;
		}
	}

	/* Decode frame 0 vertices */
	for (i = 0; i < hdr.num_xyz; i++)
		CL_KPX_DecodeMdxVertex (raw + hdr.ofs_frames, i, &f0_pos[i * 3]);

	/* Identify right-leg subobjects (obj 4..6 = 0x70 on male_thug; obj 1..3 = 0x0E on chick/runt;
	 * auto-detected by negative-Y right side on any custom 7-subobject model). */
	if (!Q_stricmp (dir, "male_thug"))
	{
		leg_mask = 0x70u;
		thigh_obj = 4;
		foot_obj = 6;
	}
	else if (!Q_stricmp (dir, "male_runt") || !Q_stricmp (dir, "female_chick"))
	{
		leg_mask = 0x0Eu;
		thigh_obj = 1;
		foot_obj = 3;
	}
	else
	{
		float	y1 = 0.0f, y4 = 0.0f;
		int		n1 = 0, n4 = 0;
		for (i = 0; i < hdr.num_xyz; i++)
		{
			if (obj_bits[i] & (1u << 1)) { y1 += f0_pos[i * 3 + 1]; n1++; }
			if (obj_bits[i] & (1u << 4)) { y4 += f0_pos[i * 3 + 1]; n4++; }
		}
		if (n1 >= 3 && n4 >= 3 && (y4 / (float)n4) < (y1 / (float)n1))
		{
			leg_mask = 0x70u;
			thigh_obj = 4;
			foot_obj = 6;
		}
		else if (n1 >= 3)
		{
			leg_mask = 0x0Eu;
			thigh_obj = 1;
			foot_obj = 3;
		}
	}

	if (thigh_obj < 0 || foot_obj < 0)
	{
		free (obj_bits);
		free (f0_pos);
		FS_FreeFile (raw);
		return c;
	}

	/* Find exact hip seam vertex pairs between pelvis (obj 0) and right thigh (thigh_obj) */
	for (j = 0; j < hdr.num_xyz && seam_count < 32; j++)
	{
		float	best_d2 = 1e30f;
		int		best_i = -1;
		if (!(obj_bits[j] & (1u << thigh_obj)))
			continue;
		for (i = 0; i < hdr.num_xyz; i++)
		{
			float	dx, dy, dz, d2;
			if (!(obj_bits[i] & 1u))
				continue;
			dx = f0_pos[j * 3 + 0] - f0_pos[i * 3 + 0];
			dy = f0_pos[j * 3 + 1] - f0_pos[i * 3 + 1];
			dz = f0_pos[j * 3 + 2] - f0_pos[i * 3 + 2];
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best_i = i;
			}
		}
		if (best_i >= 0 && best_d2 < (1.5f * 1.5f))
		{
			seam_thigh[seam_count] = j;
			seam_pelvis[seam_count] = best_i;
			seam_count++;
		}
	}

	/* Fallback for custom models with wider seam tolerance */
	if (seam_count == 0)
	{
		for (j = 0; j < hdr.num_xyz && seam_count < 8; j++)
		{
			float	best_d2 = 1e30f;
			int		best_i = -1;
			if (!(obj_bits[j] & (1u << thigh_obj)))
				continue;
			for (i = 0; i < hdr.num_xyz; i++)
			{
				float	dx, dy, dz, d2;
				if (!(obj_bits[i] & 1u))
					continue;
				dx = f0_pos[j * 3 + 0] - f0_pos[i * 3 + 0];
				dy = f0_pos[j * 3 + 1] - f0_pos[i * 3 + 1];
				dz = f0_pos[j * 3 + 2] - f0_pos[i * 3 + 2];
				d2 = dx * dx + dy * dy + dz * dz;
				if (d2 < best_d2)
				{
					best_d2 = d2;
					best_i = i;
				}
			}
			if (best_i >= 0 && best_d2 < (6.0f * 6.0f))
			{
				seam_thigh[seam_count] = j;
				seam_pelvis[seam_count] = best_i;
				seam_count++;
			}
		}
	}

	if (seam_count == 0)
	{
		free (obj_bits);
		free (f0_pos);
		FS_FreeFile (raw);
		return c;
	}

	/* Select top-10 highest-Z pelvis vertices for waist lean pivot */
	{
		int	k;
		for (k = 0; k < 10; k++)
		{
			float	max_z = -1e30f;
			int		best_i = -1;
			for (i = 0; i < hdr.num_xyz; i++)
			{
				int	used = 0, u;
				if (!(obj_bits[i] & 1u))
					continue;
				for (u = 0; u < waist_count; u++)
				{
					if (waist_v[u] == i)
					{
						used = 1;
						break;
					}
				}
				if (!used && f0_pos[i * 3 + 2] > max_z)
				{
					max_z = f0_pos[i * 3 + 2];
					best_i = i;
				}
			}
			if (best_i < 0)
				break;
			waist_v[waist_count++] = best_i;
		}
	}

	/* Record frame-0 hip seam for 1st-person view kick */
	VectorClear (c->f0_hip);
	for (i = 0; i < seam_count; i++)
	{
		c->f0_hip[0] += f0_pos[seam_thigh[i] * 3 + 0];
		c->f0_hip[1] += f0_pos[seam_thigh[i] * 3 + 1];
		c->f0_hip[2] += f0_pos[seam_thigh[i] * 3 + 2];
	}
	VectorScale (c->f0_hip, 1.0f / (float)seam_count, c->f0_hip);

	/* Find straightest forward-facing upright right-leg pose frame across standing/walking/running frames */
	{
		int	max_scan = (hdr.num_frames < 225) ? hdr.num_frames : 225;
		int	fi;
		for (fi = 0; fi < max_scan; fi++)
		{
			const byte	*fptr = raw + hdr.ofs_frames + fi * hdr.framesize;
			vec3_t		hip_f, foot_f, v;
			float		fx_min = 1e30f, fx_max = -1e30f, fy_min = 1e30f, fy_max = -1e30f;
			int			fc = 0;
			float		dx, dy, dz, score;

			VectorClear (hip_f);
			for (i = 0; i < seam_count; i++)
			{
				CL_KPX_DecodeMdxVertex (fptr, seam_thigh[i], v);
				VectorAdd (hip_f, v, hip_f);
			}
			VectorScale (hip_f, 1.0f / (float)seam_count, hip_f);

			VectorClear (foot_f);
			for (i = 0; i < hdr.num_xyz; i++)
			{
				if (!(obj_bits[i] & (1u << foot_obj)))
					continue;
				CL_KPX_DecodeMdxVertex (fptr, i, v);
				VectorAdd (foot_f, v, foot_f);
				if (v[0] < fx_min) fx_min = v[0];
				if (v[0] > fx_max) fx_max = v[0];
				if (v[1] < fy_min) fy_min = v[1];
				if (v[1] > fy_max) fy_max = v[1];
				fc++;
			}
			if (fc < 3)
				continue;
			VectorScale (foot_f, 1.0f / (float)fc, foot_f);

			dx = foot_f[0] - hip_f[0];
			dy = foot_f[1] - hip_f[1];
			dz = foot_f[2] - hip_f[2];
			if (-dz < 20.0f)
				continue;
			if ((fx_max - fx_min) < (fy_max - fy_min))
				continue;

			score = dx * dx + dy * dy;
			if (score < best_pose_score)
			{
				best_pose_score = score;
				best_pose = fi;
			}
		}
	}

	c->pelvis_hip = (vec3_t *)malloc ((size_t)hdr.num_frames * sizeof(vec3_t));
	c->waist = (vec3_t *)malloc ((size_t)hdr.num_frames * sizeof(vec3_t));
	if (!c->pelvis_hip || !c->waist)
	{
		free (c->pelvis_hip);
		free (c->waist);
		c->pelvis_hip = NULL;
		c->waist = NULL;
		free (obj_bits);
		free (f0_pos);
		FS_FreeFile (raw);
		return c;
	}

	/* Cache per-frame live pelvis hip socket and waist pivot across all frames */
	{
		int	fi;
		for (fi = 0; fi < hdr.num_frames; fi++)
		{
			const byte	*fptr = raw + hdr.ofs_frames + fi * hdr.framesize;
			vec3_t		sum, v;

			VectorClear (sum);
			for (i = 0; i < seam_count; i++)
			{
				CL_KPX_DecodeMdxVertex (fptr, seam_pelvis[i], v);
				VectorAdd (sum, v, sum);
			}
			VectorScale (sum, 1.0f / (float)seam_count, c->pelvis_hip[fi]);

			if (waist_count > 0)
			{
				VectorClear (sum);
				for (i = 0; i < waist_count; i++)
				{
					CL_KPX_DecodeMdxVertex (fptr, waist_v[i], v);
					VectorAdd (sum, v, sum);
				}
				VectorScale (sum, 1.0f / (float)waist_count, c->waist[fi]);
			}
			else
			{
				VectorCopy (c->pelvis_hip[fi], c->waist[fi]);
				c->waist[fi][2] += 8.0f;
			}

			if (fi == best_pose)
			{
				VectorClear (sum);
				for (i = 0; i < seam_count; i++)
				{
					CL_KPX_DecodeMdxVertex (fptr, seam_thigh[i], v);
					VectorAdd (sum, v, sum);
				}
				VectorScale (sum, 1.0f / (float)seam_count, c->pose_hip);
			}
		}
	}

	c->leg_mask = leg_mask;
	c->pose_frame = best_pose;
	c->has_isolated_leg = true;

	free (obj_bits);
	free (f0_pos);
	FS_FreeFile (raw);
	return c;
}

static void CL_KPX_SampleCacheVec (const vec3_t *arr, int num_frames, int frame, int oldframe, float backlerp, vec3_t out)
{
	int		f1, f0;
	float	front;

	if (!arr || num_frames <= 0)
	{
		VectorClear (out);
		return;
	}
	f1 = frame % num_frames;
	if (f1 < 0) f1 += num_frames;
	f0 = oldframe % num_frames;
	if (f0 < 0) f0 += num_frames;
	if (backlerp < 0.0f) backlerp = 0.0f;
	else if (backlerp > 1.0f) backlerp = 1.0f;
	front = 1.0f - backlerp;
	out[0] = arr[f1][0] * front + arr[f0][0] * backlerp;
	out[1] = arr[f1][1] * front + arr[f0][1] * backlerp;
	out[2] = arr[f1][2] * front + arr[f0][2] * backlerp;
}

/* Exact OpenGL alias/MDX entity transform matching gl_rmdraw.c (R_RotateForEntity with negated pitch + scale + zoff) */
static void CL_KPX_TransformModelPoint (const vec3_t local, const vec3_t origin, const vec3_t angles,
	float scale, int renderfx2, vec3_t out_world)
{
	const float	d2r = 3.14159265358979323846f / 180.0f;
	float		yaw = angles[YAW] * d2r;
	float		pitch = angles[PITCH] * d2r;
	float		roll = -angles[ROLL] * d2r;
	float		cy = cosf (yaw), sy = sinf (yaw);
	float		cp = cosf (pitch), sp = sinf (pitch);
	float		cr = cosf (roll), sr = sinf (roll);
	float		r[9], t[3];
	int			k;

	r[0] = cy * cp;  r[1] = cy * sp * sr - sy * cr;  r[2] = cy * sp * cr + sy * sr;
	r[3] = sy * cp;  r[4] = sy * sp * sr + cy * cr;  r[5] = sy * sp * cr - cy * sr;
	r[6] = -sp;      r[7] = cp * sr;                 r[8] = cp * cr;
	VectorCopy (origin, t);

	if (scale != 0.0f)
	{
		float	grow = scale + 1.0f;
		float	zoff = (renderfx2 & RF2_SCALE_NO_ZOFF) ? 0.0f : (scale * 24.0f);
		if (grow < 0.01f)
			grow = 0.01f;
		t[0] += r[2] * zoff * grow;
		t[1] += r[5] * zoff * grow;
		t[2] += r[8] * zoff * grow;
		for (k = 0; k < 9; k++)
			r[k] *= grow;
	}

	out_world[0] = t[0] + r[0] * local[0] + r[1] * local[1] + r[2] * local[2];
	out_world[1] = t[1] + r[3] * local[0] + r[4] * local[1] + r[5] * local[2];
	out_world[2] = t[2] + r[6] * local[0] + r[7] * local[1] + r[8] * local[2];
}

void CL_KPX_SolveEntityOriginForPivot (
	const vec3_t target_local, const vec3_t target_origin, const vec3_t target_angles,
	float target_scale, int target_rf2,
	const vec3_t src_local, const vec3_t src_angles,
	float src_scale, int src_rf2,
	vec3_t out_src_origin)
{
	vec3_t	w_target, w_src_zero;

	CL_KPX_TransformModelPoint (target_local, target_origin, target_angles, target_scale, target_rf2, w_target);
	CL_KPX_TransformModelPoint (src_local, vec3_origin, src_angles, src_scale, src_rf2, w_src_zero);
	VectorSubtract (w_target, w_src_zero, out_src_origin);
}

/* KPX per-head accessory fit transform (extras_fit.txt): applies scale, local pitch, and offset around
 * the rule's frame-0 pivot shifted by the accessory model's live-frame bbox delta so hats/eyewear stay
 * locked onto the head across standing, crouching, running, reloading, kicking, and menu preview frames. */
void CL_ApplyExtraFitTransform (entity_t *ent, const cl_extra_fit_t *fit)
{
	vec3_t	base_org, base_ang, live_pivot, target_local, new_org;
	float	base_scale, base_grow, fit_scale, fit_grow, acc_scale;
	int		base_rf2, acc_rf2;

	if (!ent || !fit || !fit->active || fit->hide)
		return;

	VectorCopy (fit->pivot, live_pivot);
	if (ent->model && re.ModelPartBBox && (ent->frame != 0 || ent->oldframe != 0))
	{
		vec3_t	mn0, mx0, mn1, mx1;

		if (re.ModelPartBBox (ent->model, 0, mn0, mx0)
			&& re.ModelPartBBox (ent->model, ent->frame, mn1, mx1))
		{
			vec3_t	c0, clive;
			int		k;

			for (k = 0; k < 3; k++)
			{
				c0[k] = 0.5f * (mn0[k] + mx0[k]);
				clive[k] = 0.5f * (mn1[k] + mx1[k]);
			}
			if (ent->oldframe != ent->frame && ent->backlerp > 0.0f)
			{
				vec3_t	mn2, mx2;

				if (re.ModelPartBBox (ent->model, ent->oldframe, mn2, mx2))
				{
					float	bl = ent->backlerp;
					float	fl;

					if (bl > 1.0f)
						bl = 1.0f;
					fl = 1.0f - bl;
					for (k = 0; k < 3; k++)
						clive[k] = clive[k] * fl + 0.5f * (mn2[k] + mx2[k]) * bl;
				}
			}
			for (k = 0; k < 3; k++)
				live_pivot[k] += (clive[k] - c0[k]);
		}
	}

	VectorAdd (live_pivot, fit->offset, target_local);
	VectorCopy (ent->origin, base_org);
	VectorCopy (ent->angles, base_ang);
	base_scale = ent->scale;
	base_rf2 = ent->renderfx2;

	base_grow = base_scale + 1.0f;
	if (base_grow < 0.01f)
		base_grow = 0.01f;
	fit_scale = (fit->scale > 0.01f) ? fit->scale : 1.0f;
	fit_grow = base_grow * fit_scale;
	if (fit_grow < 0.01f)
		fit_grow = 0.01f;
	acc_scale = fit_grow - 1.0f;
	acc_rf2 = base_rf2 | RF2_SCALE_NO_ZOFF;

	ent->angles[PITCH] = base_ang[PITCH] + fit->pitch;
	ent->scale = acc_scale;
	ent->renderfx2 = acc_rf2;

	CL_KPX_SolveEntityOriginForPivot (
		target_local, base_org, base_ang, base_scale, base_rf2,
		live_pivot, ent->angles, acc_scale, acc_rf2,
		new_org);
	VectorCopy (new_org, ent->origin);
	VectorCopy (new_org, ent->oldorigin);
}

qboolean CL_KPX_GetPlayerKickLegSpec (int pslot, unsigned *out_leg_mask, vec3_t out_hip)
{
	char					dir[48];
	const cl_kpx_kick_mdx_t	*c;

	if (pslot < 0 || pslot >= CL_MAX_CLIENTS ())
		return false;

	CL_KPX_ParsePlayerModelDir (pslot, dir, sizeof(dir));
	c = CL_KPX_GetKickModelCache (dir);
	if (c && c->has_isolated_leg)
	{
		if (out_leg_mask)
			*out_leg_mask = c->leg_mask;
		if (out_hip)
			VectorCopy (c->f0_hip, out_hip);
		return true;
	}

	/* 1-subobject models (stock male_vip, G-Man male_vip, custom 1-subobject models) cannot isolate a single leg */
	if (c && c->num_frames > 0 && !c->has_isolated_leg)
		return false;

	/* Fallback defaults only if legs.mdx was unreadable */
	if (!dir[0] || !Q_stricmp (dir, "male_thug"))
	{
		if (out_leg_mask)
			*out_leg_mask = 0x70u;
		if (out_hip)
			VectorSet (out_hip, -11.75f, -6.25f, 9.25f);
		return true;
	}
	if (!Q_stricmp (dir, "male_runt"))
	{
		if (out_leg_mask)
			*out_leg_mask = 0x0Eu;
		if (out_hip)
			VectorSet (out_hip, -0.25f, -6.27f, 2.66f);
		return true;
	}
	if (!Q_stricmp (dir, "female_chick"))
	{
		if (out_leg_mask)
			*out_leg_mask = 0x0Eu;
		if (out_hip)
			VectorSet (out_hip, -5.82f, -0.03f, 8.44f);
		return true;
	}
	return false;
}

qboolean CL_KPX_EvalKick3P (int entnum, int pslot,
	int legs_frame, int legs_oldframe, float legs_backlerp,
	int body_frame, int body_oldframe, float body_backlerp,
	cl_kpx_kick3p_t *out)
{
	const cl_kpx_kick_mdx_t	*c;
	char					dir[48];
	float					ext, kick_deg, lean_deg;
	qboolean				is_local;

	if (!out)
		return false;
	memset (out, 0, sizeof(*out));

	if (pslot < 0 || pslot >= CL_MAX_CLIENTS ())
		return false;

	is_local = (entnum == cl.playernum + 1) ? true : false;
	if (!CL_KPX_EvalKickState (entnum, is_local, &ext, &kick_deg, &lean_deg))
		return false;
	out->kick_deg = kick_deg;
	out->lean_deg = lean_deg;

	CL_KPX_ParsePlayerModelDir (pslot, dir, sizeof(dir));
	c = CL_KPX_GetKickModelCache (dir);

	if (c && c->has_isolated_leg && !cl_parental_lock->value)
	{
		out->whole_body = false;
		out->leg_mask = c->leg_mask;
		out->pose_frame = c->pose_frame;
		VectorCopy (c->pose_hip, out->pose_hip);
		CL_KPX_SampleCacheVec (c->pelvis_hip, c->num_frames, legs_frame, legs_oldframe, legs_backlerp, out->live_hip);
		CL_KPX_SampleCacheVec (c->waist, c->num_frames, body_frame, body_oldframe, body_backlerp, out->live_waist);
		return true;
	}

	/* Whole-body flying jumping kick for 1-subobject models (stock male_vip, G-Man male_vip, custom models)
	 * and parental-lock fallback: moves head, body, legs, and weapon together as one cohesive rigid body. */
	out->whole_body = true;
	out->jump_pitch = kick_deg * 0.62f;		/* -10 deg wind-up -> +52 deg flying drop-kick */
	out->jump_lift_z = 16.0f * ext;			/* crisp 16u vertical jump arc */
	out->jump_fwd = 6.0f * ext;				/* 6u forward lunge into target */
	VectorSet (out->body_pivot, 0.0f, 0.0f, 12.0f);

	if ((!c || c->num_frames > 128) && ext > 0.18f)
	{
		float	blend = (ext - 0.18f) / 0.22f;
		if (blend > 1.0f)
			blend = 1.0f;
		out->use_jump_pose = true;
		out->jump_frame = 128;				/* run_tg_sht_04: one leg thrust forward, rear knee tucked */
		out->jump_blend = blend;
	}
	return true;
}

void CL_KPX_AddViewKickLeg (const player_state_t *ps, const player_state_t *ops)
{
	clientinfo_t	*ci;
	struct model_s	*mod = NULL;
	struct image_s	*skin = NULL;
	entity_t		leg;
	unsigned		leg_mask = 0x70u;
	vec3_t			hip = { -13.0f, -7.0f, 9.0f };
	vec3_t			target_hip, efwd, eright, eup;
	float			ext, kick_deg, yaw_ofs, roll_ofs;
	float			cam_fwd, cam_right, cam_up;
	float			leg_scale = 0.72f;

	(void)ops;

	if (!KP_OptEnabled ("crash_kick"))
		return;
	if (!ps || cl.playernum < 0 || cl.playernum >= KPX_DEFAULT_MAX_CLIENTS)
		return;
	if (ps->pmove.pm_type >= PM_DEAD || ps->stats[STAT_HEALTH] <= 0)
	{
		cl_crash_kicks[cl.playernum].active = false;
		cl_crash_kicks[cl.playernum].hold_air = false;
		cl_crash_kicks[cl.playernum].retracting = false;
		return;
	}

	if (!CL_KPX_EvalKickState (cl.playernum + 1, true, &ext, NULL, NULL))
		return;
	if (ext <= 0.01f)
		return;

	ci = &cl.clientinfo[cl.playernum];
	if (CL_KPX_GetPlayerKickLegSpec (cl.playernum, &leg_mask, hip) && ci->model[1])
	{
		mod = ci->model[1];
		skin = ci->skin[1] ? ci->skin[1] : cl.baseclientinfo.skin[1];
	}
	else
	{
		/* Custom / 1-subobject player model fallback (e.g. male_vip): render standard male_thug right leg cleanly */
		mod = cl.baseclientinfo.model[1];
		skin = cl.baseclientinfo.skin[1];
		leg_mask = 0x70u;
		VectorSet (hip, -11.75f, -6.25f, 9.25f);
	}
	if (!mod)
		return;

	memset (&leg, 0, sizeof(leg));
	leg.model = mod;
	leg.skin = skin;
	leg.flags = RF_WEAPONMODEL | RF_DEPTHHACK | RF_MINLIGHT;
	leg.renderfx2 = RF2_SCALE_NO_ZOFF | RF2_KPX_EXACT_INVIS;
	leg.invisible_objects = (int)(0x7Fu & ~leg_mask);
	leg.scale = leg_scale - 1.0f;
	leg.frame = 0;
	leg.oldframe = 0;
	leg.backlerp = 0.0f;
	leg.anim = 0;

	/* Sweep right leg smoothly up from lower-center-left into a crisp center-screen boot strike
	 * clear of the right-handed weapon (and auto-mirrored cleanly when r_lefthand == 1).
	 * Keep the hip well past R_GunNear() and tucked below the bottom edge so the thigh never
	 * foreshortens across the lower-left corner while the knee, shin, and boot strike cleanly. */
	leg_scale = 0.58f;
	leg.scale = leg_scale - 1.0f;
	kick_deg = 22.0f + 72.0f * ext;		/* 22 -> 94 deg (crisp forward-slightly-upward boot strike) */
	yaw_ofs = -6.0f + 4.0f * ext;		/* straighten toe squarely toward crosshair at strike */
	roll_ofs = -3.0f + 2.0f * ext;		/* keep boot upright instead of canted sideways */

	leg.angles[PITCH] = cl.refdef.viewangles[PITCH] - kick_deg;
	leg.angles[YAW] = cl.refdef.viewangles[YAW] + yaw_ofs;
	leg.angles[ROLL] = cl.refdef.viewangles[ROLL] + roll_ofs;

	cam_fwd = -2.0f + 7.5f * ext;		/* -2.0 -> +5.5u (entire leg safely past R_GunNear 4.0) */
	cam_right = -4.5f + 1.4f * ext;		/* -4.5 -> -3.1u (boot lands right under center crosshair, clear of gun) */
	cam_up = -16.8f + 8.5f * ext;		/* -16.8 -> -8.3u (thigh tucked below screen bottom; shin+boot crisp) */

	VectorCopy (cl.refdef.vieworg, target_hip);
	VectorMA (target_hip, cam_fwd, cl.v_forward, target_hip);
	VectorMA (target_hip, cam_right, cl.v_right, target_hip);
	VectorMA (target_hip, cam_up, cl.v_up, target_hip);

	/* Solve exact entity origin so the leg's hip socket sits at target_hip */
	AngleVectors (leg.angles, efwd, eright, eup);
	VectorCopy (target_hip, leg.origin);
	VectorMA (leg.origin, -hip[0] * leg_scale, efwd, leg.origin);
	VectorMA (leg.origin,  hip[1] * leg_scale, eright, leg.origin);
	VectorMA (leg.origin, -hip[2] * leg_scale, eup, leg.origin);
	VectorCopy (leg.origin, leg.oldorigin);

	V_AddEntity (&leg);
}

void CL_KPX_ApplyKickViewWeapon (entity_t *gun)
{
	float			ext;

	if (!KP_OptEnabled ("crash_kick"))
		return;
	if (!gun || cl.playernum < 0 || cl.playernum >= KPX_DEFAULT_MAX_CLIENTS)
		return;
	if (!CL_KPX_EvalKickState (cl.playernum + 1, true, &ext, NULL, NULL))
		return;
	if (ext <= 0.01f)
		return;

	/* Subtle counterbalance weapon dip/shift during kick so gun never crowds the boot */
	VectorMA (gun->origin, -3.2f * ext, cl.v_up, gun->origin);
	VectorMA (gun->origin,  2.0f * ext, cl.v_right, gun->origin);
	VectorCopy (gun->origin, gun->oldorigin);
	gun->angles[PITCH] += 7.0f * ext;
	gun->angles[ROLL]  += 6.0f * ext;
}

/* ============================================================================
 * High-Cash (>= $100) Fluttering Dollar Bill Particles + 1s Fading Decals
 * ============================================================================ */

static int CL_KPX_CashTierFromAmount (int total_cash)
{
	if (total_cash >= 500)
		return 5;
	if (total_cash >= 300)
		return 4;
	if (total_cash >= 200)
		return 3;
	if (total_cash >= 150)
		return 2;
	if (total_cash >= 100)
		return 1;
	return 0;
}

void CL_KPX_ObserveCashCarrier (const entity_state_t *s1, const vec3_t lerp_org)
{
	int					pslot;
	int					tier;
	qboolean			is_local;
	cl_cash_carrier_t	*c;

	if (!s1 || !lerp_org)
		return;
	if (!KP_OptEnabled ("bm_cash_particles"))
		return;
	if (s1->number < 1 || s1->number > CL_MAX_CLIENTS () || s1->number > KPX_DEFAULT_MAX_CLIENTS)
		return;

	/* Never emit fresh bills from dead players / corpses */
	if ((s1->frame >= 231 && s1->frame <= 306) || s1->frame >= 374 || s1->model_parts[3].modelindex != 255)
		return;

	is_local = (s1->number == cl.playernum + 1) ? true : false;
	tier = (int)((s1->renderfx2 >> RF2_CASH_TIER_SHIFT) & 7u);

	if (is_local && CL_KPX_IsBagmanActive ())
	{
		int	local_cash = cl.frame.playerstate.stats[STAT_CASH]
			+ cl.frame.playerstate.stats[STAT_BAGCASH];
		int	local_tier = CL_KPX_CashTierFromAmount (local_cash);
		if (local_tier > tier)
			tier = local_tier;
	}

	if (tier <= 0)
		return;
	if (tier > 5)
		tier = 5;

	pslot = s1->number - 1;
	c = &cl_cash_carriers[pslot];
	c->seen_sframe = cl.frame.serverframe;
	c->tier = tier;
	c->is_local = is_local;
	VectorCopy (lerp_org, c->origin);
}

static void CL_KPX_SpawnDollarBill (const vec3_t base_org, qboolean is_local_1p)
{
	int				i;
	int				slot = -1;
	int				oldest = 0;
	float			max_age = -1.0f;
	cl_cash_bill_t	*b;

	for (i = 0; i < KPX_MAX_CASH_BILLS; i++)
	{
		if (!cl_cash_bills[i].active)
		{
			slot = i;
			break;
		}
		if (cl_cash_bills[i].age > max_age)
		{
			max_age = cl_cash_bills[i].age;
			oldest = i;
		}
	}
	if (slot < 0)
		slot = oldest;

	b = &cl_cash_bills[slot];
	memset (b, 0, sizeof(*b));
	b->active = true;

	VectorCopy (base_org, b->origin);
	if (is_local_1p)
	{
		/* Spawn slightly behind / beside camera so bills drift visibly around without clipping lens */
		VectorMA (b->origin, -12.0f + crand () * 6.0f, cl.v_forward, b->origin);
		VectorMA (b->origin, crand () * 16.0f, cl.v_right, b->origin);
		b->origin[2] += 4.0f + frand () * 14.0f;
	}
	else
	{
		b->origin[0] += crand () * 12.0f;
		b->origin[1] += crand () * 12.0f;
		b->origin[2] += 4.0f + frand () * 18.0f;
	}

	b->vel[0] = crand () * 22.0f;
	b->vel[1] = crand () * 22.0f;
	b->vel[2] = 6.0f + frand () * 14.0f;			/* gentle upward pop before slow paper drift */
	b->age = 0.0f;
	b->max_age = 8.5f;
	b->phase = frand () * 6.283185f;
	b->flutter_freq = 2.5f + frand () * 1.3f;
	b->flutter_amp = 22.0f + frand () * 14.0f;
	b->term_vel = 13.5f + frand () * 5.5f;			/* slow terminal paper fall: -13.5..-19.0 u/s */
	b->yaw = frand () * 360.0f;
	b->size = 11.4f + frand () * 3.0f;				/* ~1.7x larger airborne & landed bills */
}

void CL_KPX_UpdateCashParticles (void)
{
	static const float	tier_rates[6] = { 0.0f, 2.0f, 4.0f, 6.5f, 9.0f, 12.0f };
	int					i, dt_ms;
	float				dt;
	qboolean			enabled;
	qboolean			chasecam;

	if (!re.SFXSpritesNew)
		return;
	if (cl_paused->value)
		return;

	if (cl_cash_last_rt == 0)
		dt_ms = 0;
	else
		dt_ms = cls.realtime - cl_cash_last_rt;
	cl_cash_last_rt = cls.realtime;
	if (dt_ms < 0)
		dt_ms = 0;
	if (dt_ms > 50)
		dt_ms = 50;
	dt = dt_ms * 0.001f;

	enabled = KP_OptEnabled ("bm_cash_particles") ? true : false;
	chasecam = (cl.frame.playerstate.pmove.pm_flags & PMF_CHASECAM) ? true : false;

	/* 1. Emit new bills from observed carriers in the current snapshot */
	if (enabled && dt > 0.0f)
	{
		int	max_cl = CL_MAX_CLIENTS ();
		if (max_cl > KPX_DEFAULT_MAX_CLIENTS)
			max_cl = KPX_DEFAULT_MAX_CLIENTS;

		for (i = 0; i < max_cl; i++)
		{
			cl_cash_carrier_t	*c = &cl_cash_carriers[i];
			float				rate;

			if (c->seen_sframe != cl.frame.serverframe || c->tier <= 0)
			{
				c->accum = 0.0f;
				continue;
			}
			rate = tier_rates[(c->tier > 5) ? 5 : c->tier];
			c->accum += rate * dt;
			if (c->accum > 2.0f)
				c->accum = 2.0f;

			while (c->accum >= 1.0f)
			{
				c->accum -= 1.0f;
				CL_KPX_SpawnDollarBill (c->origin, (c->is_local && !chasecam) ? true : false);
			}
		}
	}

	/* 2. Simulate airborne bills, trace landing, and emit 1-frame airborne sprites */
	for (i = 0; i < KPX_MAX_CASH_BILLS; i++)
	{
		cl_cash_bill_t	*b = &cl_cash_bills[i];
		float			ang, bw, bh;

		if (!b->active)
			continue;

		if (dt > 0.0f)
		{
			vec3_t	step_v, next_org;
			trace_t	tr;

			b->age += dt;
			if (b->age >= b->max_age)
			{
				b->active = false;
				continue;
			}

			/* Low paper gravity + gentle horizontal air drag + slow terminal fall */
			{
				float	drag = 1.0f - 1.6f * dt;
				if (drag < 0.0f)
					drag = 0.0f;
				b->vel[0] *= drag;
				b->vel[1] *= drag;
				b->vel[2] -= 36.0f * dt;
				if (b->vel[2] < -b->term_vel)
					b->vel[2] = -b->term_vel;
			}

			ang = b->phase + b->age * b->flutter_freq;
			step_v[0] = b->vel[0] + cosf (ang) * b->flutter_amp;
			step_v[1] = b->vel[1] + sinf (ang * 0.78f + 1.1f) * b->flutter_amp;
			/* Subtle air-catch lift at the outer edges of each sway cycle */
			step_v[2] = b->vel[2] + fabsf (sinf (ang)) * 6.5f;

			VectorMA (b->origin, dt, step_v, next_org);
			tr = CL_PMTrace (b->origin, vec3_origin, vec3_origin, next_org);

			/* Ignore player/item bboxes so bills don't land in mid-air on carriers; keep world & bmodels */
			if (tr.fraction < 1.0f && tr.ent && tr.ent != (struct edict_s *)1)
			{
				entity_state_t *hit_ent = (entity_state_t *)tr.ent;
				if (hit_ent->solid != 31)
					tr = CM_BoxTrace (b->origin, next_org, vec3_origin, vec3_origin, 0, MASK_SOLID);
			}

			if (tr.startsolid || tr.allsolid)
			{
				b->active = false;
				continue;
			}

			if (tr.fraction < 1.0f)
			{
				if (!(tr.surface && (tr.surface->flags & SURF_SKY)))
				{
					vec3_t	land_pos, land_dir;
					int		land_flags;
					float	dw = b->size;
					float	dh = b->size * 0.62f;

					VectorMA (tr.endpos, 0.6f, tr.plane.normal, land_pos);
					if (tr.plane.normal[2] > 0.95f)
					{
						/* Flat on floor at the bill's natural resting yaw */
						VectorSet (land_dir, 0.0f, b->yaw, 0.0f);
						land_flags = SFX_FLAG_SURFACE_EFFECT | SFX_FLAG_VEL_IS_ANGLES | SFX_FLAG_NO_FLIP;
					}
					else
					{
						VectorCopy (tr.plane.normal, land_dir);
						land_flags = SFX_FLAG_SURFACE_EFFECT | SFX_FLAG_NO_FLIP;
					}
					re.SFXSpritesNew (
						KP_SPR_DOLLAR,
						land_flags,
						land_pos,
						land_dir,
						0,
						2.0f,		/* life = 2.0s fade strictly starting upon touchdown */
						1.0f,		/* alpha_start = 1.0 */
						0.0f,		/* alpha_end = 0.0 */
						0.0f,		/* fade_time = 0.0 -> linear 1.0 -> 0.0 over full 2.0s after landing */
						dw,
						dw,
						dh,
						dh);
				}
				b->active = false;
				continue;
			}

			VectorCopy (next_org, b->origin);
		}

		/* Submit 1-frame fluttering airborne dollar sprite (dir[0] = smooth paper roll-tilt in radians) */
		{
			vec3_t	tilt_dir;
			ang = b->phase + b->age * b->flutter_freq;
			VectorSet (tilt_dir, sinf (ang) * 0.58f, 0.0f, 0.0f);
			bw = b->size;
			bh = b->size * (0.44f + 0.22f * fabsf (cosf (ang * 0.9f)));

			re.SFXSpritesNew (
				KP_SPR_DOLLAR,
				SFX_FLAG_NO_FLIP,
				b->origin,
				tilt_dir,
				0,
				0.01f,
				0.96f,
				0.96f,
				0.0f,
				bw,
				bw,
				bh,
				bh);
		}
	}
}

/* ============================================================================
 * World-Space Item Respawn Cooldown Wheels
 * ============================================================================ */

void CL_KPX_SubmitWorldWheels (void)
{
	rworldwheel_t	wheels[KP_MAX_WORLD_WHEELS];
	int				i, dt_ms, count = 0;

	if (!re.SetWorldWheels)
		return;

	if (cl_item_timer_last_rt == 0 || cl_paused->value)
		dt_ms = 0;
	else
		dt_ms = cls.realtime - cl_item_timer_last_rt;
	cl_item_timer_last_rt = cls.realtime;
	if (dt_ms < 0)
		dt_ms = 0;
	if (dt_ms > 250)
		dt_ms = 250;

	if (!KP_OptEnabled ("sv_item_timers"))
	{
		/* Still advance timers so they don't freeze stale if toggled back on */
		for (i = 0; i < KP_MAX_WORLD_WHEELS; i++)
		{
			if (!cl_item_timers[i].active)
				continue;
			cl_item_timers[i].elapsed_ms += dt_ms;
			if (cl_item_timers[i].elapsed_ms >= cl_item_timers[i].dur_ms)
				cl_item_timers[i].active = false;
		}
		re.SetWorldWheels (NULL, 0);
		return;
	}

	for (i = 0; i < KP_MAX_WORLD_WHEELS; i++)
	{
		cl_item_timer_t	*t = &cl_item_timers[i];
		rworldwheel_t	*w;
		float			prog;
		int				cat;

		if (!t->active)
			continue;

		t->elapsed_ms += dt_ms;
		if (t->elapsed_ms >= t->dur_ms)
		{
			t->active = false;
			continue;
		}

		prog = (t->dur_ms > 0) ? ((float)t->elapsed_ms / (float)t->dur_ms) : 1.0f;
		if (prog < 0.0f) prog = 0.0f;
		if (prog > 1.0f) prog = 1.0f;

		cat = t->category;
		if (cat < 0 || cat > 5)
			cat = 0;

		w = &wheels[count++];
		memset (w, 0, sizeof(*w));
		VectorCopy (t->origin, w->origin);
		w->radius = 6.8f;
		w->progress = prog;
		/* R2-A weathered-brass spinner tint */
		w->color[0] = 0.886f;
		w->color[1] = 0.808f;
		w->color[2] = 0.604f;
		w->alpha = 1.0f;
		w->category = cat;
		CL_KPX_CopyStr (w->icon, t->icon, sizeof(w->icon));
	}

	re.SetWorldWheels (count > 0 ? wheels : NULL, count);
}

/* ============================================================================
 * Per-Frame KPX Renderer Visual Toggles
 * ============================================================================ */

void CL_KPX_SubmitRendererVisuals (void)
{
	int	blood_lighting, team_grenades, hmg_muzzle, hmg_flash_ms = 0;

	CL_KPX_EnsureCvars ();

	if (!re.SetKPXVisuals)
		return;

	blood_lighting = KP_OptEnabled ("r_blood_lighting");
	team_grenades = KP_OptEnabled ("bm_team_grenades") && !CL_KPX_IsCrashMode ();
	hmg_muzzle = KP_OptEnabled ("cl_hmg_muzzle");
	if (hmg_muzzle && CL_HMGFlashActive ())
	{
		int	rem = 55 - (cl.time - cl_hmg_flash_time);
		hmg_flash_ms = (rem > 0) ? rem : 1;
	}

	re.SetKPXVisuals (blood_lighting, team_grenades, hmg_muzzle, hmg_flash_ms);
}

/* ============================================================================
 * End-of-Game Bagman Winner + Team MVP ("Louie's house") Titlesafe Banner
 * ============================================================================ */

static void CL_KPX_DrawRectRGBA (float x, float y, float w, float h,
	float r, float g, float b, float a)
{
	if (re.DrawQuadRGBA)
	{
		float	xy[8];
		float	rgba[16];
		int		i;

		xy[0] = x;     xy[1] = y;
		xy[2] = x + w; xy[3] = y;
		xy[4] = x + w; xy[5] = y + h;
		xy[6] = x;     xy[7] = y + h;

		for (i = 0; i < 4; i++)
		{
			rgba[i * 4 + 0] = r;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = b;
			rgba[i * 4 + 3] = a;
		}
		re.DrawQuadRGBA (xy, rgba);
	}
	else if (re.DrawFillRGBAlpha)
	{
		re.DrawFillRGBAlpha ((int)x, (int)y, (int)w, (int)h, r, g, b, a);
	}
	else if (re.DrawFill)
	{
		re.DrawFill ((int)x, (int)y, (int)w, (int)h, 0);
	}
}

static void CL_KPX_DrawCenteredStringColorEx (int cx, int y, const char *text, int max_chars,
	int step, const float *rgb, qboolean bot_lead)
{
	static const float	shadow_rgb[3] = { 0.04f, 0.04f, 0.04f };
	int					len, i, x, total_w;
	qboolean			use_bot;

	if (!text || !text[0])
		return;
	len = (int)strlen (text);
	if (max_chars > 0 && len > max_chars)
		len = max_chars;

	use_bot = (bot_lead && len >= 2 && CL_KPX_BotIconEnabled () && CL_KPX_IsBotPlayerName (text)) ? true : false;
	total_w = use_bot ? CL_KPX_MeasureConText (text, len, step, true, false) : (len * step);
	x = cx - total_w / 2;

	for (i = 0; i < len; i++)
	{
		if (i == 0 && use_bot)
		{
			CL_KPX_DrawBotIcon (x, y, 8, 1.0f);
			x += CL_KPX_ConBotAdvance (step);
			continue;
		}
		{
			int	ch = (unsigned char)text[i] & 0x7f;
			if (re.DrawCharColor)
			{
				re.DrawCharColor (x + 1, y + 1, ch, shadow_rgb);
				re.DrawCharColor (x, y, ch, rgb);
			}
			else if (re.DrawChar)
			{
				re.DrawChar (x, y, ch);
			}
			x += step;
		}
	}
}

static void CL_KPX_DrawCenteredStringColor (int cx, int y, const char *text, int max_chars,
	int step, const float *rgb)
{
	CL_KPX_DrawCenteredStringColorEx (cx, y, text, max_chars, step, rgb, false);
}

static void CL_KPX_GetTeamColors (int team, float out_text[3], float out_bar[3])
{
	if (team == 1)
	{
		/* Dragons: Red */
		out_text[0] = 1.00f; out_text[1] = 0.30f; out_text[2] = 0.24f;
		out_bar[0]  = 0.92f; out_bar[1]  = 0.16f; out_bar[2]  = 0.12f;
	}
	else if (team == 2)
	{
		/* Nikki's Boyz: Yellow */
		out_text[0] = 1.00f; out_text[1] = 0.86f; out_text[2] = 0.18f;
		out_bar[0]  = 0.96f; out_bar[1]  = 0.78f; out_bar[2]  = 0.10f;
	}
	else
	{
		/* Tie / Neutral: Crisp Silver-White (distinct from Nikki's Boyz yellow) */
		out_text[0] = 0.92f; out_text[1] = 0.94f; out_text[2] = 0.96f;
		out_bar[0]  = 0.76f; out_bar[1]  = 0.78f; out_bar[2]  = 0.82f;
	}
}

/* ============================================================================
 * Crash Smooth High-FPS Vector Radar Overlay (top-left, 5% titlesafe)
 * ============================================================================ */

static void CL_KPX_DrawTriRGBA (float x0, float y0, float x1, float y1, float x2, float y2,
	float r, float g, float b, float a)
{
	if (re.DrawQuadRGBA)
	{
		float	xy[8];
		float	rgba[16];
		int		i;

		xy[0] = x0; xy[1] = y0;
		xy[2] = x1; xy[3] = y1;
		xy[4] = x2; xy[5] = y2;
		xy[6] = x2; xy[7] = y2;
		for (i = 0; i < 4; i++)
		{
			rgba[i * 4 + 0] = r;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = b;
			rgba[i * 4 + 3] = a;
		}
		re.DrawQuadRGBA (xy, rgba);
	}
	else
	{
		float	cx = (x0 + x1 + x2) * (1.0f / 3.0f);
		float	cy = (y0 + y1 + y2) * (1.0f / 3.0f);
		CL_KPX_DrawRectRGBA (cx - 2.0f, cy - 2.0f, 4.0f, 4.0f, r, g, b, a);
	}
}

static void CL_KPX_DrawLineRGBA (float x0, float y0, float x1, float y1, float half_w,
	float r, float g, float b, float a)
{
	float	dx = x1 - x0;
	float	dy = y1 - y0;
	float	len = sqrtf (dx * dx + dy * dy);
	float	px, py;

	if (len < 0.001f)
		return;

	px = (-dy / len) * half_w;
	py = ( dx / len) * half_w;

	if (re.DrawQuadRGBA)
	{
		float	xy[8];
		float	rgba[16];
		int		i;

		xy[0] = x0 - px; xy[1] = y0 - py;
		xy[2] = x0 + px; xy[3] = y0 + py;
		xy[4] = x1 + px; xy[5] = y1 + py;
		xy[6] = x1 - px; xy[7] = y1 - py;
		for (i = 0; i < 4; i++)
		{
			rgba[i * 4 + 0] = r;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = b;
			rgba[i * 4 + 3] = a;
		}
		re.DrawQuadRGBA (xy, rgba);
	}
}

static void CL_KPX_DrawDiscRGBA (float cx, float cy, float r_in, float r_out, int segs,
	float r, float g, float b, float a)
{
	int		i;
	float	step;

	if (segs < 6)
		segs = 6;
	if (!re.DrawQuadRGBA)
	{
		if (r_in <= 0.0f)
			CL_KPX_DrawRectRGBA (cx - r_out, cy - r_out, r_out * 2.0f, r_out * 2.0f, r, g, b, a);
		return;
	}

	step = 6.2831853f / (float)segs;
	for (i = 0; i < segs; i++)
	{
		float	a0 = step * (float)i;
		float	a1 = step * (float)(i + 1);
		float	c0 = cosf (a0), s0 = sinf (a0);
		float	c1 = cosf (a1), s1 = sinf (a1);
		float	xy[8];
		float	rgba[16];
		int		k;

		xy[0] = cx + c0 * r_in;  xy[1] = cy + s0 * r_in;
		xy[2] = cx + c0 * r_out; xy[3] = cy + s0 * r_out;
		xy[4] = cx + c1 * r_out; xy[5] = cy + s1 * r_out;
		xy[6] = cx + c1 * r_in;  xy[7] = cy + s1 * r_in;
		for (k = 0; k < 4; k++)
		{
			rgba[k * 4 + 0] = r;
			rgba[k * 4 + 1] = g;
			rgba[k * 4 + 2] = b;
			rgba[k * 4 + 3] = a;
		}
		re.DrawQuadRGBA (xy, rgba);
	}
}

static void CL_KPX_DrawRingFadeRGBA (float cx, float cy, float r_in, float r_out, int segs,
	float r, float g, float b, float a_in, float a_out)
{
	int		i;
	float	step;

	if (segs < 6 || !re.DrawQuadRGBA)
		return;

	step = 6.2831853f / (float)segs;
	for (i = 0; i < segs; i++)
	{
		float	a0 = step * (float)i;
		float	a1 = step * (float)(i + 1);
		float	c0 = cosf (a0), s0 = sinf (a0);
		float	c1 = cosf (a1), s1 = sinf (a1);
		float	xy[8];
		float	rgba[16];

		xy[0] = cx + c0 * r_in;  xy[1] = cy + s0 * r_in;
		xy[2] = cx + c0 * r_out; xy[3] = cy + s0 * r_out;
		xy[4] = cx + c1 * r_out; xy[5] = cy + s1 * r_out;
		xy[6] = cx + c1 * r_in;  xy[7] = cy + s1 * r_in;

		rgba[0]  = r; rgba[1]  = g; rgba[2]  = b; rgba[3]  = a_in;
		rgba[4]  = r; rgba[5]  = g; rgba[6]  = b; rgba[7]  = a_out;
		rgba[8]  = r; rgba[9]  = g; rgba[10] = b; rgba[11] = a_out;
		rgba[12] = r; rgba[13] = g; rgba[14] = b; rgba[15] = a_in;

		re.DrawQuadRGBA (xy, rgba);
	}
}

static void CL_KPX_DrawArcRGBA (float cx, float cy, float r_in, float r_out,
	float ang0, float ang1, int segs,
	float r, float g, float b, float a_in, float a_out)
{
	int		i;
	float	step;

	if (segs < 2 || !re.DrawQuadRGBA || ang1 <= ang0)
		return;

	step = (ang1 - ang0) / (float)segs;
	for (i = 0; i < segs; i++)
	{
		float	t0 = ang0 + step * (float)i;
		float	t1 = ang0 + step * (float)(i + 1);
		float	c0 = cosf (t0), s0 = sinf (t0);
		float	c1 = cosf (t1), s1 = sinf (t1);
		float	xy[8];
		float	rgba[16];

		xy[0] = cx + c0 * r_in;  xy[1] = cy + s0 * r_in;
		xy[2] = cx + c0 * r_out; xy[3] = cy + s0 * r_out;
		xy[4] = cx + c1 * r_out; xy[5] = cy + s1 * r_out;
		xy[6] = cx + c1 * r_in;  xy[7] = cy + s1 * r_in;

		rgba[0]  = r; rgba[1]  = g; rgba[2]  = b; rgba[3]  = a_in;
		rgba[4]  = r; rgba[5]  = g; rgba[6]  = b; rgba[7]  = a_out;
		rgba[8]  = r; rgba[9]  = g; rgba[10] = b; rgba[11] = a_out;
		rgba[12] = r; rgba[13] = g; rgba[14] = b; rgba[15] = a_in;

		re.DrawQuadRGBA (xy, rgba);
	}
}

static void CL_KPX_DrawWedgeRGBA (float cx, float cy, float radius, float ang0, float ang1,
	int segs, float r, float g, float b, float a_center, float a_rim)
{
	int		i;
	float	step;

	if (!re.DrawQuadRGBA || segs < 2)
		return;

	step = (ang1 - ang0) / (float)segs;
	for (i = 0; i < segs; i++)
	{
		float	t0 = ang0 + step * (float)i;
		float	t1 = ang0 + step * (float)(i + 1);
		float	xy[8];
		float	rgba[16];

		xy[0] = cx;                      xy[1] = cy;
		xy[2] = cx + cosf (t0) * radius; xy[3] = cy + sinf (t0) * radius;
		xy[4] = cx + cosf (t1) * radius; xy[5] = cy + sinf (t1) * radius;
		xy[6] = cx;                      xy[7] = cy;

		rgba[0]  = r; rgba[1]  = g; rgba[2]  = b; rgba[3]  = a_center;
		rgba[4]  = r; rgba[5]  = g; rgba[6]  = b; rgba[7]  = a_rim;
		rgba[8]  = r; rgba[9]  = g; rgba[10] = b; rgba[11] = a_rim;
		rgba[12] = r; rgba[13] = g; rgba[14] = b; rgba[15] = a_center;

		re.DrawQuadRGBA (xy, rgba);
	}
}

static void CL_KPX_DrawDiamondRGBA (float cx, float cy, float sz,
	float r, float g, float b, float a)
{
	if (re.DrawQuadRGBA)
	{
		float	xy[8];
		float	rgba[16];
		int		i;

		xy[0] = cx;      xy[1] = cy - sz;
		xy[2] = cx + sz; xy[3] = cy;
		xy[4] = cx;      xy[5] = cy + sz;
		xy[6] = cx - sz; xy[7] = cy;
		for (i = 0; i < 4; i++)
		{
			rgba[i * 4 + 0] = r;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = b;
			rgba[i * 4 + 3] = a;
		}
		re.DrawQuadRGBA (xy, rgba);
	}
	else
	{
		CL_KPX_DrawRectRGBA (cx - sz * 0.7f, cy - sz * 0.7f, sz * 1.4f, sz * 1.4f, r, g, b, a);
	}
}

static void CL_KPX_DrawCaratRGBA (float cx, float cy, qboolean up,
	float r, float g, float b, float a)
{
	/* Crisp '^' (above) or 'v' (below) chevron drawn ABOVE the blip */
	float	hw = 3.1f;
	float	hh = 2.8f;
	float	tip_y = up ? (cy - hh) : cy;
	float	leg_y = up ? cy : (cy - hh);

	/* Dark subtle backing for crisp readability over radar rings/grid */
	CL_KPX_DrawLineRGBA (cx - hw, leg_y + 0.6f, cx, tip_y + 0.6f, 1.25f, 0.03f, 0.04f, 0.06f, 0.78f * a);
	CL_KPX_DrawLineRGBA (cx, tip_y + 0.6f, cx + hw, leg_y + 0.6f, 1.25f, 0.03f, 0.04f, 0.06f, 0.78f * a);

	/* Colored foreground carat */
	CL_KPX_DrawLineRGBA (cx - hw, leg_y, cx, tip_y, 0.90f, r, g, b, a);
	CL_KPX_DrawLineRGBA (cx, tip_y, cx + hw, leg_y, 0.90f, r, g, b, a);
}

int CL_KPX_CrashLocalTeamBit (void)
{
	if (!cl_cradar.valid)
		return 0;
	if (cls.realtime - cl_cradar.last_rt > KPX_CRADAR_TIMEOUT_MS)
		return 0;
	if (cl_cradar.flags & 1)
		return RF2_TEAM1;
	if (cl_cradar.flags & 2)
		return RF2_TEAM2;
	return 0;
}

static int CL_KPX_CrashLocalTeamNum (void)
{
	if (cl_cradar.valid && (cls.realtime - cl_cradar.last_rt) <= KPX_CRADAR_TIMEOUT_MS)
	{
		if (cl_cradar.flags & 1) return 1;
		if (cl_cradar.flags & 2) return 2;
	}
	if (cl.playernum >= 0 && cl.playernum + 1 < CL_MAX_EDICTS ())
	{
		int rf2 = cl_entities[cl.playernum + 1].current.renderfx2;
		if (rf2 & RF2_TEAM1) return 1;
		if (rf2 & RF2_TEAM2) return 2;
	}
	return 0;
}

/* Silky feathered radial alert glow drawn BEHIND the "1" team alive digit */
static void CL_KPX_DrawLastAliveGlow (float gx, float gy, float sc, int team, float pulse)
{
	float	or_r, or_g, or_b;

	if (team == 1)
	{
		/* Crash Squad (blue): warm antique gold-amber outer aura */
		or_r = 0.96f; or_g = 0.70f; or_b = 0.26f;
	}
	else if (team == 2)
	{
		/* Crenshaw Mafia (red): fiery crimson-gold outer aura */
		or_r = 1.00f; or_g = 0.38f; or_b = 0.14f;
	}
	else
	{
		or_r = 1.00f; or_g = 0.72f; or_b = 0.18f;
	}

	if (re.DrawQuadRGBA)
	{
		/* Smooth radial vertex-alpha falloffs down to 0.0 (zero concentric ring bands!) */
		CL_KPX_DrawRingFadeRGBA (gx, gy, 3.0f * sc, (16.5f + 3.5f * pulse) * sc, 32,
			or_r, or_g, or_b, 0.10f + 0.36f * pulse, 0.0f);
		CL_KPX_DrawRingFadeRGBA (gx, gy, 0.0f, (11.2f + 2.0f * pulse) * sc, 28,
			1.00f, 0.78f, 0.22f, 0.16f + 0.44f * pulse, 0.0f);
		CL_KPX_DrawRingFadeRGBA (gx, gy, 0.0f, (5.8f + 1.0f * pulse) * sc, 24,
			1.00f, 0.94f, 0.62f, 0.14f + 0.38f * pulse, 0.0f);
	}
	else
	{
		CL_KPX_DrawDiscRGBA (gx, gy, 0.0f, (14.0f + 2.5f * pulse) * sc, 24,
			or_r, or_g, or_b, 0.08f + 0.22f * pulse);
		CL_KPX_DrawDiscRGBA (gx, gy, 0.0f, (8.5f + 1.4f * pulse) * sc, 20,
			1.00f, 0.80f, 0.24f, 0.14f + 0.34f * pulse);
	}
}

void CL_KPX_MaybeDrawLegacyLastAliveGlow (int x, int y, const char *dmstr_text)
{
	int		ally = 0, enemy = 0, team = 0, alive_normal = 0, enabled = 0;
	float	pulse = 0.0f;
	const player_state_t *ps;

	CL_KPX_EnsureCvars ();

	if (!dmstr_text || !dmstr_text[0])
		return;
	if (!CL_KPX_IsCrashMode ())
		return;
	if (!CL_CrashParseLegacyAlivePair (dmstr_text, &ally, &enemy))
		return;

	{
		cvar_t *cv_kpx = Cvar_FindVar ("kp_client_kpx_opts");
		enabled = (KP_OptEnabled ("cl_crash_last_alive") && (!cv_kpx || cv_kpx->value != 0.0f)) ? 1 : 0;
	}
	if (!enabled || cls.state != ca_active || !cl.frame.valid)
		return;

	ps = &cl.frame.playerstate;
	alive_normal = (ps->pmove.pm_type == PM_NORMAL
		&& ps->stats[STAT_HEALTH] > 0
		&& !ps->stats[STAT_HIDE_HUD]
		&& !(cl_cradar.valid && (cl_cradar.flags & CL_CRADAR_FLAG_SPECTATOR))) ? 1 : 0;
	team = CL_KPX_CrashLocalTeamNum ();

	if (CL_CrashLastAlive_Eval (1, enabled, alive_normal, team, ally, enemy,
		(cl_cradar.valid && (cl_cradar.flags & 4)) ? 1 : 0,
		cl_crash_roundover ? 1 : 0, cls.realtime, &pulse))
	{
		/* Draw_ScoreChar draws '1' inside a 22x22 quad with visual ink center at (+8.8, +9.0) */
		CL_KPX_DrawLastAliveGlow ((float)x + 8.8f, (float)y + 9.0f, 1.0f, team, pulse);
	}
}

static void CL_KPX_DrawVertGradRectRGBA (float x, float y, float w, float h,
	float r0, float g0, float b0, float a0,
	float r1, float g1, float b1, float a1);

static void CL_KPX_DrawCrashRoundCountdown (void)
{
	const player_state_t	*ps;
	qboolean				locked, is_go = false;
	int						disp_sec = 0;
	float					frac = 0.0f, pop = 0.0f, card_alpha = 1.0f;
	float					vw, vh, u;
	int						step, team;
	float					cx, cy, mcx, mcy, mh;
	int						dw_i, dh_i, dx_i, dy_i;
	const char				*card_pic;
	const char				*go_pic = "/pics/kpx_cd_go.tga";
	char					digit_pic[40];
	qboolean				has_card_art = false, has_dig_art = false;
	int						cw = 0, ch = 0, dw_p = 0, dh_p = 0;
	float					wing_r, wing_g, wing_b, band_r, band_g, band_b;
	float					arc_r, arc_g, arc_b, glow_r, glow_g, glow_b;
	float					hi_r, hi_g, hi_b, arc_sweep;
	char					digit_str[8];
	static const float		lbl_col[3] = { 0.99f, 0.95f, 0.84f };
	static const float		dig_col[3] = { 1.00f, 0.94f, 0.68f };
	static const float		sh_col[3]  = { 0.04f, 0.02f, 0.01f };

	CL_KPX_EnsureCvars ();

	if (!CL_KPX_IsCrashMode () || !KP_OptEnabled ("cl_crash_countdown"))
	{
		cl_crash_hold.active = false;
		cl_crash_hold.prev_locked = false;
		cl_crash_hold.go_armed = false;
		cl_crash_hold.go_start_rt = 0;
		return;
	}
	{
		cvar_t *cv_kpx = Cvar_FindVar ("kp_client_kpx_opts");
		if (cv_kpx && cv_kpx->value == 0.0f)
		{
			cl_crash_hold.active = false;
			cl_crash_hold.prev_locked = false;
			cl_crash_hold.go_armed = false;
			cl_crash_hold.go_start_rt = 0;
			return;
		}
	}
	if (cls.state != ca_active || !cl.frame.valid)
	{
		cl_crash_hold.active = false;
		cl_crash_hold.prev_locked = false;
		cl_crash_hold.go_armed = false;
		cl_crash_hold.go_start_rt = 0;
		return;
	}

	ps = &cl.frame.playerstate;
	if (ps->pmove.pm_type != PM_NORMAL || ps->stats[STAT_HEALTH] <= 0 || ps->stats[STAT_HIDE_HUD])
	{
		cl_crash_hold.active = false;
		cl_crash_hold.prev_locked = false;
		cl_crash_hold.go_armed = false;
		cl_crash_hold.go_start_rt = 0;
		return;
	}

	/* Fallback detection on unmodified Crash servers: PM_NORMAL + health>0 + PMF_NO_PREDICTION
	 * is uniquely set by Crash_IsRoundHoldActive() during the pre-round movement lock. */
	locked = (ps->pmove.pm_flags & PMF_NO_PREDICTION) ? true : false;
	if (!cl_crash_hold.from_wire)
	{
		if (locked && !cl_crash_hold.prev_locked)
		{
			int dur = KP_OptEnabled ("crash_round_hold") ? 3000 : 1000;
			cl_crash_hold.active = true;
			cl_crash_hold.go_armed = true;
			cl_crash_hold.go_start_rt = 0;
			cl_crash_hold.recv_rt = cls.realtime;
			cl_crash_hold.rem_ms = dur;
			cl_crash_hold.total_ms = dur;
			cl_crash_roundover = false;
		}
		else if (!locked && cl_crash_hold.prev_locked)
		{
			if (cl_crash_hold.active && cl_crash_hold.go_armed && !cl_crash_roundover)
				cl_crash_hold.go_start_rt = cls.realtime;
			cl_crash_hold.active = false;
			cl_crash_hold.go_armed = false;
		}
	}
	else if (!locked && (cls.realtime - cl_crash_hold.recv_rt) > 250)
	{
		/* Guard against dropped "\x7Fp chold 0" packet: clear immediately once movement unlocks */
		if (cl_crash_hold.active && cl_crash_hold.go_armed && !cl_crash_roundover)
			cl_crash_hold.go_start_rt = cls.realtime;
		cl_crash_hold.active = false;
		cl_crash_hold.from_wire = false;
		cl_crash_hold.go_armed = false;
	}
	cl_crash_hold.prev_locked = locked;

	if (cl_crash_hold.active)
	{
		if (!CL_CrashHold_Eval (cl_crash_hold.rem_ms, cl_crash_hold.total_ms,
			cls.realtime - cl_crash_hold.recv_rt, &disp_sec, &frac, &pop))
		{
			if (cl_crash_hold.go_armed && !cl_crash_roundover)
				cl_crash_hold.go_start_rt = cls.realtime;
			cl_crash_hold.active = false;
			cl_crash_hold.from_wire = false;
			cl_crash_hold.go_armed = false;
		}
		else
		{
			cl_crash_hold.go_armed = true;
		}
	}

	if (!cl_crash_hold.active)
	{
		int go_el;
		if (cl_crash_hold.go_start_rt <= 0 || cl_crash_roundover)
			return;
		go_el = cls.realtime - cl_crash_hold.go_start_rt;
		if (go_el < 0 || go_el >= KPX_CRASH_GO_MS)
		{
			cl_crash_hold.go_start_rt = 0;
			return;
		}
		is_go = true;
		frac = 1.0f;
		if (go_el < 140)
		{
			float t = 1.0f - (float)go_el / 140.0f;
			pop = t * t;
		}
		if (go_el > KPX_CRASH_GO_MS - 220)
		{
			card_alpha = (float)(KPX_CRASH_GO_MS - go_el) / 220.0f;
			if (card_alpha < 0.0f) card_alpha = 0.0f;
		}
	}

	/* Render in crisp native screen coords matching CL_KPX_DrawAutoBalanceBanner (vh / 1080) */
	if (re.Set2DScale)
		re.Set2DScale (1.0f);

	vw = (float)viddef.width;
	vh = (float)viddef.height;
	if (vw < 320.0f || vh < 200.0f)
		return;

	u = vh / 1080.0f;
	if (u < 0.50f) u = 0.50f;
	else if (u > 2.40f) u = 2.40f;
	if (424.0f * u > vw * 0.90f)
		u = (vw * 0.90f) / 424.0f;
	step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;

	/* Timer Option 7 ("Circular Deco Medallion + Wings"):
	 * Wings ALWAYS display fixed "ROUND" (left) and "START" (right) and stay strictly
	 * colored to the player's team through 3, 2, and 1 (never turning Crash Squad red at 1). */
	team = CL_KPX_CrashLocalTeamNum ();
	if (is_go)
	{
		/* Burnished gold launch beat (full 360-deg sweeping golden ring + bold GO!) */
		card_pic = "/pics/kpx_cd_t7_gold.tga";
		wing_r = 0.145f; wing_g = 0.108f; wing_b = 0.052f;
		band_r = 0.540f; band_g = 0.370f; band_b = 0.085f;
		arc_r  = 0.99f;  arc_g  = 0.83f;  arc_b  = 0.34f;
		glow_r = 1.00f;  glow_g = 0.86f;  glow_b = 0.36f;
		hi_r   = 1.00f;  hi_g   = 0.98f;  hi_b   = 0.86f;
		arc_sweep = 1.0f;
	}
	else if (team == 1)
	{
		/* Crash Squad (Team 1): rich weathered steel-blue wing inlay through 5..1 */
		card_pic = "/pics/kpx_cd_t7_blue.tga";
		wing_r = 0.082f; wing_g = 0.132f; wing_b = 0.210f;
		band_r = 0.140f; band_g = 0.290f; band_b = 0.500f;
		arc_r  = 0.91f;  arc_g  = 0.73f;  arc_b  = 0.30f;
		glow_r = 0.95f;  glow_g = 0.78f;  glow_b = 0.34f;
		hi_r   = 1.00f;  hi_g   = 0.96f;  hi_b   = 0.81f;
		arc_sweep = (frac > 0.035f) ? frac : 0.035f;
	}
	else
	{
		/* Crenshaw Mafia (Team 2) / neutral: rich weathered oxblood crimson wing inlay through 5..1 */
		card_pic = "/pics/kpx_cd_t7_red.tga";
		wing_r = 0.118f; wing_g = 0.090f; wing_b = 0.065f;
		band_r = 0.440f; band_g = 0.088f; band_b = 0.066f;
		arc_r  = 0.93f;  arc_g  = 0.72f;  arc_b  = 0.27f;
		glow_r = 1.00f;  glow_g = 0.78f;  glow_b = 0.28f;
		hi_r   = 1.00f;  hi_g   = 0.96f;  hi_b   = 0.81f;
		arc_sweep = (frac > 0.035f) ? frac : 0.035f;
	}
	if (arc_sweep > 1.0f)
		arc_sweep = 1.0f;

	digit_pic[0] = '\0';
	if (is_go)
		CL_KPX_CopyStr (digit_pic, go_pic, sizeof(digit_pic));
	else if (disp_sec >= 1 && disp_sec <= 5)
		Com_sprintf (digit_pic, sizeof(digit_pic), "/pics/kpx_cd_d%d.tga", disp_sec);

	if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
	{
		re.DrawGetPicSize (&cw, &ch, (char *)card_pic);
		has_card_art = (cw > 0 && ch > 0);
		if (digit_pic[0])
		{
			re.DrawGetPicSize (&dw_p, &dh_p, digit_pic);
			has_dig_art = (dw_p > 0 && dh_p > 0);
		}
	}

	/* Timer Option 7 centered placement (424x172 padded sprite; visible wings 382x68, medallion dia 132 at 1080p) */
	cx = vw * 0.5f;
	cy = floorf (vh * 0.20f + 0.5f);
	if (cy - 74.0f * u < 36.0f * u)
		cy = floorf (110.0f * u + 0.5f);
	if (cy + 74.0f * u > vh * 0.43f)
		cy = floorf (vh * 0.43f - 74.0f * u + 0.5f);

	dw_i = (int)(424.0f * u + 0.5f);
	dh_i = (int)(172.0f * u + 0.5f);
	dx_i = (int)(cx - (float)dw_i * 0.5f + 0.5f);
	dy_i = (int)(cy - (float)dh_i * 0.5f + 0.5f);
	mcx  = (float)dx_i + (float)dw_i * 0.5f;
	mcy  = (float)dy_i + (float)dh_i * 0.5f;
	mh   = (float)dh_i;

	/* 1. Weathered notched wings ("ROUND" / "START") + central brushed-bronze circular medallion */
	if (has_card_art)
	{
		re.DrawStretchPicAlpha (dx_i, dy_i, dw_i, dh_i, (char *)card_pic, 0.99f * card_alpha);
	}
	else
	{
		float rw = 382.0f * u, rh = 68.0f * u;
		float rx = mcx - rw * 0.5f, ry = mcy - rh * 0.5f;
		float bh = 36.0f * u, by = mcy - bh * 0.5f;
		float rad = mh * (132.0f / 344.0f);
		float r_in = mh * (114.0f / 344.0f);
		float r_core = mh * (80.0f / 344.0f);
		float bw = (u >= 0.85f) ? 2.0f : 1.0f;

		CL_KPX_DrawRectRGBA (rx + 4.0f * u, ry + 6.0f * u, rw, rh, 0.0f, 0.0f, 0.0f, 0.50f * card_alpha);
		CL_KPX_DrawRectRGBA (rx, ry, rw, rh, wing_r, wing_g, wing_b, 0.95f * card_alpha);
		CL_KPX_DrawRectRGBA (rx + 6.0f * u, by, rw - 12.0f * u, bh, band_r, band_g, band_b, 0.95f * card_alpha);
		CL_KPX_DrawRectRGBA (rx + 3.0f * u, ry + 3.0f * u, rw - 6.0f * u, bw, 0.85f, 0.66f, 0.28f, 0.92f * card_alpha);
		CL_KPX_DrawRectRGBA (rx + 3.0f * u, ry + rh - 3.0f * u - bw, rw - 6.0f * u, bw, 0.85f, 0.66f, 0.28f, 0.92f * card_alpha);
		CL_KPX_DrawRectRGBA (rx + 8.0f * u, by, rw - 16.0f * u, 1.0f, 0.96f, 0.83f, 0.49f, 0.88f * card_alpha);
		CL_KPX_DrawRectRGBA (rx + 8.0f * u, by + bh - 1.0f, rw - 16.0f * u, 1.0f, 0.96f, 0.83f, 0.49f, 0.88f * card_alpha);

		CL_KPX_DrawCenteredStringColor ((int)(mcx - 125.0f * u + 0.5f), (int)(mcy - 4.0f * u + 0.5f), "ROUND", 8, step, lbl_col);
		CL_KPX_DrawCenteredStringColor ((int)(mcx + 125.0f * u + 0.5f), (int)(mcy - 4.0f * u + 0.5f), "START", 8, step, lbl_col);

		CL_KPX_DrawDiscRGBA (mcx, mcy, 0.0f, rad, 48, 0.34f, 0.25f, 0.12f, 0.98f * card_alpha);
		CL_KPX_DrawDiscRGBA (mcx, mcy, rad - 3.0f * u, rad, 48, 0.95f, 0.82f, 0.48f, 0.95f * card_alpha);
		CL_KPX_DrawDiscRGBA (mcx, mcy, 0.0f, r_in, 48, 0.055f, 0.043f, 0.035f, 0.98f * card_alpha);
		CL_KPX_DrawDiscRGBA (mcx, mcy, mh * (82.0f / 344.0f), mh * (94.0f / 344.0f), 48, 0.17f, 0.13f, 0.09f, 0.84f * card_alpha);
		CL_KPX_DrawDiscRGBA (mcx, mcy, 0.0f, r_core, 48, 0.063f, 0.047f, 0.039f, 0.98f * card_alpha);
		CL_KPX_DrawDiscRGBA (mcx, mcy, r_core - 1.5f * u, r_core, 48, 0.85f, 0.66f, 0.28f, 0.95f * card_alpha);
	}

	/* 2. Smooth live sweeping glowing countdown arc inside the circular dial groove
	 *    (r = 83..94 in 2x canvas coords, strictly between velvet core rim r=80 and ticks r=98..111) */
	if (arc_sweep > 0.005f)
	{
		float	ang0 = -1.5707963f;	/* 12 o'clock (-PI/2) */
		float	ang1 = ang0 + arc_sweep * 6.2831853f;
		int		segs = (int)(64.0f * arc_sweep + 0.5f);
		float	r_arc_in   = mh * (83.0f / 344.0f);
		float	r_arc_out  = mh * (94.0f / 344.0f);
		float	r_glow_in  = mh * (79.5f / 344.0f);
		float	r_glow_out = mh * (97.5f / 344.0f);
		float	r_hi_in    = mh * (89.0f / 344.0f);
		float	r_hi_out   = mh * (92.0f / 344.0f);
		float	halo_boost = is_go ? 1.15f : 1.00f;

		if (segs < 8)
			segs = 8;

		/* Soft luminous inner & outer bloom halo */
		CL_KPX_DrawArcRGBA (mcx, mcy, r_arc_out, r_glow_out, ang0, ang1, segs,
			glow_r, glow_g, glow_b, 0.36f * halo_boost * card_alpha, 0.0f);
		CL_KPX_DrawArcRGBA (mcx, mcy, r_glow_in, r_arc_in, ang0, ang1, segs,
			glow_r, glow_g, glow_b, 0.0f, 0.32f * halo_boost * card_alpha);

		/* Solid glowing countdown sweep band */
		CL_KPX_DrawArcRGBA (mcx, mcy, r_arc_in, r_arc_out, ang0, ang1, segs,
			arc_r, arc_g, arc_b, 0.97f * card_alpha, 0.97f * card_alpha);

		/* Crisp warm champagne inner highlight rail */
		CL_KPX_DrawArcRGBA (mcx, mcy, r_hi_in, r_hi_out, ang0, ang1, segs,
			hi_r, hi_g, hi_b, (is_go ? 0.92f : 0.85f) * card_alpha, (is_go ? 0.92f : 0.85f) * card_alpha);

		/* Subtle leading-tip spark while actively draining */
		if (arc_sweep < 0.99f)
		{
			float	r_mid = 0.5f * (r_arc_in + r_arc_out);
			float	tip_x = mcx + cosf (ang1) * r_mid;
			float	tip_y = mcy + sinf (ang1) * r_mid;
			float	tip_r = (r_arc_out - r_arc_in) * 0.95f;
			CL_KPX_DrawRingFadeRGBA (tip_x, tip_y, 0.0f, tip_r, 16,
				hi_r, hi_g, hi_b, 0.50f * card_alpha, 0.0f);
		}
	}

	/* 3. Warm glowing center numeral (5, 4, 3, 2, 1) or GO! dead-centered inside velvet dial core */
	if (is_go)
		CL_KPX_CopyStr (digit_str, "GO!", sizeof(digit_str));
	else
		Com_sprintf (digit_str, sizeof(digit_str), "%d", disp_sec);

	if (has_dig_art)
	{
		float	pop_sc = 1.0f + 0.08f * pop;
		int		nw_i = (int)(96.0f * u * pop_sc + 0.5f);
		int		nh_i = (int)(64.0f * u * pop_sc + 0.5f);
		int		nx_i = (int)(mcx - (float)nw_i * 0.5f + 0.5f);
		int		ny_i = (int)(mcy - (float)nh_i * 0.5f + 0.5f);

		re.DrawStretchPicAlpha (nx_i, ny_i, nw_i, nh_i, digit_pic, 0.99f * card_alpha);
	}
	else if (re.DrawCharScoreboard)
	{
		float		dsc = (is_go ? (1.10f + 0.12f * pop) : (1.60f + 0.16f * pop)) * u;
		float		half_w = is_go ? (14.5f * dsc) : (8.5f * dsc);
		int			dx = (int)(mcx - half_w + 0.5f);
		int			dy = (int)(mcy - 9.0f * dsc + 0.5f);
		CL_KPX_DrawScoreText (dx + 2, dy + 2, digit_str, sh_col, dsc, 0.85f * card_alpha, false, false, false);
		CL_KPX_DrawScoreText (dx, dy, digit_str, dig_col, dsc, 0.99f * card_alpha, false, false, false);
	}
	else
	{
		CL_KPX_DrawCenteredStringColor ((int)(mcx + 0.5f), (int)(mcy - 4.0f * u + 0.5f),
			digit_str, 6, step, dig_col);
	}
}

static void CL_KPX_DrawCrashRadar (void)
{
	static const float	card_dirs[4][2] = {
		{  0.0f,  1.0f },	/* N (+Y) */
		{  1.0f,  0.0f },	/* E (+X) */
		{  0.0f, -1.0f },	/* S (-Y) */
		{ -1.0f,  0.0f }	/* W (-X) */
	};
	static const float	n_color[3] = { 1.00f, 0.36f, 0.28f };
	static const float	bomb_lbl_rgb[3] = { 1.00f, 0.88f, 0.16f };
	static const float	carry_lbl_rgb[3] = { 1.00f, 0.88f, 0.16f };
	int					vw, vh, step, i, age_ms;
	int					opt_on, kpx_on, is_chase_pmove;
	float				safe_x, safe_y, R, cx, cy;
	float				yaw_deg, yaw_rad, cyaw, syaw;
	float				fov_half_rad, pulse;
	float				team_r, team_g, team_b;
	float				enemy_r, enemy_g, enemy_b;
	float				rim_r, rim_g, rim_b;
	float				chev_r, chev_g, chev_b;
	float				rim_alpha;

	CL_KPX_EnsureCvars ();

	opt_on = KP_OptEnabled ("cl_crash_radar") ? 1 : 0;
	{
		cvar_t *cv_kpx = Cvar_FindVar ("kp_client_kpx_opts");
		kpx_on = (!cv_kpx || cv_kpx->value != 0.0f) ? 1 : 0;
	}
	age_ms = cls.realtime - cl_cradar.last_rt;
	if (cl_cradar.valid && (age_ms < 0 || age_ms > KPX_CRADAR_TIMEOUT_MS))
		cl_cradar.valid = false;

	is_chase_pmove = (cl.frame.valid
		&& cl.frame.playerstate.pmove.pm_type == PM_FREEZE
		&& (cl.frame.playerstate.pmove.pm_flags & PMF_NO_PREDICTION) != 0
		&& cl.frame.playerstate.pmove.pm_time >= 1
		&& cl.frame.playerstate.pmove.pm_time <= CL_MAX_CLIENTS ()) ? 1 : 0;

	if (cl_bm_winner_state.valid && cl.frame.valid
		&& (cl.frame.playerstate.pmove.pm_type != PM_FREEZE || cl.frame.playerstate.gunindex != 0 || (!cl.attractloop && is_chase_pmove))
		&& (cl_bm_winner_state.seen_intermission || cls.realtime - cl_bm_winner_state.recv_rt > 3000 || cls.realtime < cl_bm_winner_state.recv_rt))
	{
		memset (&cl_bm_winner_state, 0, sizeof(cl_bm_winner_state));
	}

	if (!CL_CrashRadar_ShouldDraw (opt_on, kpx_on,
		cl_cradar.valid ? 1 : 0, age_ms, KPX_CRADAR_TIMEOUT_MS,
		(cls.state == ca_active) ? 1 : 0, cl.frame.valid ? 1 : 0,
		(cl.frame.valid && cl.frame.playerstate.stats[STAT_HIDE_HUD]) ? 1 : 0,
		(cl.frame.valid && cl.frame.playerstate.pmove.pm_type == PM_FREEZE) ? 1 : 0,
		is_chase_pmove, cl_cradar.flags, cl_bm_winner_state.valid ? 1 : 0))
		return;

	SCR_HudBegin ();

	vw = viddef.width;
	vh = viddef.height;
	step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;

	/* Larger radar tucked cleanly toward the top-left edge (pulled inward in VR safe-area) */
	{
		int vr_ix = 0, vr_iy = 0;
		CL_VR_GetHudInset (vw, vh, &vr_ix, &vr_iy);
		safe_x = 16.0f + (float)vr_ix;
		safe_y = 16.0f + (float)vr_iy;
	}
	R = (float)vh * 0.115f;
	if (R < 54.0f)
		R = 54.0f;
	if (R > 84.0f)
		R = 84.0f;

	cx = safe_x + R + 2.0f;
	cy = safe_y + R + 2.0f;

	/* Live client view yaw for 60+ FPS butter-smooth rotation */
	yaw_deg = cl.refdef.viewangles[YAW];
	yaw_rad = yaw_deg * (3.14159265f / 180.0f);
	cyaw = cosf (yaw_rad);
	syaw = sinf (yaw_rad);

	pulse = 0.5f + 0.5f * sinf ((float)cls.realtime * 0.0085f);

	/* Crash team color-coding: Team 1 (Crash Squad) = BLUE, Team 2 (Crenshaw Mafia) = RED.
	 * Neutral free-cam spectator (flags & 3 == 0) uses weathered brass/slate trim so it stays
	 * immediately distinguishable from team-perspective play and chasing. */
	if (cl_cradar.flags & CL_CRADAR_FLAG_TEAM1)
	{
		team_r  = 0.24f; team_g  = 0.62f; team_b  = 1.00f;
		enemy_r = 1.00f; enemy_g = 0.26f; enemy_b = 0.22f;
		rim_r   = 0.11f; rim_g   = 0.27f; rim_b   = 0.48f;
		chev_r  = team_r; chev_g = team_g; chev_b = team_b;
	}
	else if (cl_cradar.flags & CL_CRADAR_FLAG_TEAM2)
	{
		team_r  = 1.00f; team_g  = 0.26f; team_b  = 0.22f;
		enemy_r = 0.24f; enemy_g = 0.62f; enemy_b = 1.00f;
		rim_r   = 0.48f; rim_g   = 0.11f; rim_b   = 0.10f;
		chev_r  = team_r; chev_g = team_g; chev_b = team_b;
	}
	else
	{
		team_r  = 0.74f; team_g  = 0.70f; team_b  = 0.56f;
		enemy_r = 1.00f; enemy_g = 0.26f; enemy_b = 0.22f;
		rim_r   = 0.46f; rim_g   = 0.40f; rim_b   = 0.28f;
		chev_r  = 0.90f; chev_g  = 0.85f; chev_b  = 0.68f;
	}

	/* 1. Dark translucent circular backing disc */
	CL_KPX_DrawDiscRGBA (cx, cy, 0.0f, R + 1.8f, 44, 0.04f, 0.06f, 0.09f, 0.74f);

	/* 2. Subtle team-tinted player FOV cone wedge facing straight up (-PI/2) */
	fov_half_rad = ((cl.refdef.fov_x > 10.0f) ? cl.refdef.fov_x : 90.0f) * 0.5f * (3.14159265f / 180.0f);
	if (fov_half_rad < 0.45f)
		fov_half_rad = 0.45f;
	if (fov_half_rad > 1.00f)
		fov_half_rad = 1.00f;
	CL_KPX_DrawWedgeRGBA (cx, cy, R * 0.96f, -1.5707963f - fov_half_rad, -1.5707963f + fov_half_rad,
		12, team_r, team_g, team_b, 0.18f, 0.02f);

	/* 3. Subtle concentric range rings & crosshair axes */
	CL_KPX_DrawDiscRGBA (cx, cy, R * 0.33f - 0.5f, R * 0.33f + 0.5f, 36, team_r, team_g, team_b, 0.14f);
	CL_KPX_DrawDiscRGBA (cx, cy, R * 0.66f - 0.5f, R * 0.66f + 0.5f, 40, team_r, team_g, team_b, 0.14f);
	CL_KPX_DrawLineRGBA (cx - R * 0.92f, cy, cx + R * 0.92f, cy, 0.55f, team_r, team_g, team_b, 0.12f);
	CL_KPX_DrawLineRGBA (cx, cy - R * 0.92f, cx, cy + R * 0.92f, 0.55f, team_r, team_g, team_b, 0.12f);

	/* 4. Outer bezel ring strictly color-coded to your team (dark tactical trim; gentle pulse when bomb is planted) */
	rim_alpha = (cl_cradar.flags & 4) ? (0.58f + 0.26f * pulse) : 0.82f;
	CL_KPX_DrawDiscRGBA (cx, cy, R - 0.7f, R + 2.2f, 48, rim_r, rim_g, rim_b, rim_alpha);

	/* 5. Rotating cardinal N / E / S / W ticks + North indicator */
	for (i = 0; i < 4; i++)
	{
		float	wx = card_dirs[i][0];
		float	wy = card_dirs[i][1];
		float	fd = wx * cyaw + wy * syaw;
		float	rd = wx * syaw - wy * cyaw;
		float	sx = rd;
		float	sy = -fd;
		float	inner = (i == 0) ? (R * 0.83f) : (R * 0.89f);

		CL_KPX_DrawLineRGBA (cx + sx * inner, cy + sy * inner,
			cx + sx * (R - 0.5f), cy + sy * (R - 0.5f),
			(i == 0) ? 1.25f : 0.8f,
			(i == 0) ? 1.00f : 0.75f,
			(i == 0) ? 0.36f : 0.84f,
			(i == 0) ? 0.28f : 0.92f,
			(i == 0) ? 0.94f : 0.45f);

		if (i == 0 && re.DrawCharColor)
		{
			int	nx = (int)(cx + sx * (R - 11.5f)) - step / 2;
			int	ny = (int)(cy + sy * (R - 11.5f)) - 4;
			re.DrawCharColor (nx, ny, 'N', n_color);
		}
	}

	/* 6. Blips (crash=blue, mafia=red, objective=green, dropped/planted bomb=yellow) + ^/v elevation carats */
	{
		float bscale = 1.0f + (R / 52.0f - 1.0f) * 0.45f;
		if (bscale < 1.0f)
			bscale = 1.0f;

		for (i = 0; i < cl_cradar.num_blips; i++)
		{
			const cl_cradar_blip_t	*bl = &cl_cradar.blips[i];
			float					fd = bl->dx * cyaw + bl->dy * syaw;
			float					rd = bl->dx * syaw - bl->dy * cyaw;
			float					nx = rd / cl_cradar.range_u;
			float					ny = -fd / cl_cradar.range_u;
			float					dist = sqrtf (nx * nx + ny * ny);
			float					br, bg, bb, ba;
			float					bx, by, carat_y;
			qboolean				is_obj;
			qboolean				show_carat;

			is_obj = (bl->type == 2 || bl->type == 3 || bl->type == 4 || bl->type == 6) ? true : false;
			/* Elevation carats on player blips (0, 1, 5, 7, 8), dropped/planted bomb (2), and objectives (3, 4, 6) */
			show_carat = (bl->type >= 0 && bl->type <= 8) ? true : false;

			switch (bl->type)
			{
			case 0: /* Teammate: perspective team color (Crash=blue, Mafia=red) */
				br = team_r; bg = team_g; bb = team_b; ba = 0.96f;
				break;
			case 1: /* Bomb carrier: always Mafia red (only Team 2 carries bomb) + yellow carry halo */
				br = 1.00f; bg = 0.26f; bb = 0.22f; ba = 0.96f;
				break;
			case 2: /* Dropped / planted bomb: yellow */
				br = 1.00f; bg = 0.88f; bb = 0.14f; ba = 0.98f;
				break;
			case 3: /* VIP objective: green */
			case 4: /* VIP escape zone objective: green */
			case 6: /* Bomb site objective: green */
				br = 0.20f; bg = 0.94f; bb = 0.34f; ba = 0.96f;
				break;
			case 5: /* Spotted enemy: opposing team color */
				br = enemy_r; bg = enemy_g; bb = enemy_b; ba = 0.96f;
				break;
			case 7: /* Team 1 (Crash Squad) player — explicit blue for spectator/global radar */
				br = 0.24f; bg = 0.62f; bb = 1.00f; ba = 0.96f;
				break;
			case 8: /* Team 2 (Crenshaw Mafia) player — explicit red for spectator/global radar */
				br = 1.00f; bg = 0.26f; bb = 0.22f; ba = 0.96f;
				break;
			default:
				br = 0.85f; bg = 0.85f; bb = 0.85f; ba = 0.90f;
				break;
			}

			if (dist > 0.88f)
			{
				/* Out-of-range: edge-clamped directional arrow pointing toward blip */
				float	ux = nx / dist;
				float	uy = ny / dist;
				float	px = -uy;
				float	py = ux;
				float	tip_r = R * 0.95f;
				float	len_a = (is_obj ? 6.2f : 4.6f) * bscale;
				float	wid_a = (is_obj ? 3.9f : 2.9f) * bscale;
				float	tx = cx + ux * tip_r;
				float	ty = cy + uy * tip_r;
				float	base_x = tx - ux * len_a;
				float	base_y = ty - uy * len_a;

				CL_KPX_DrawTriRGBA (tx, ty,
					base_x + px * wid_a, base_y + py * wid_a,
					base_x - px * wid_a, base_y - py * wid_a,
					br, bg, bb, ba);

				if (show_carat && (bl->dz >= 64.0f || bl->dz <= -64.0f))
				{
					float	mx = (tx + base_x) * 0.5f;
					float	my = ((ty < base_y) ? ty : base_y) - 3.4f * bscale;
					CL_KPX_DrawCaratRGBA (mx, my, (bl->dz >= 64.0f) ? true : false, br, bg, bb, 0.96f);
				}
				continue;
			}

			bx = cx + nx * R;
			by = cy + ny * R;
			carat_y = by - 5.4f * bscale;

			if (bl->type == 4)
			{
				/* Escape zone objective: green diamond with dark outline */
				CL_KPX_DrawDiamondRGBA (bx, by, 5.4f * bscale, 0.04f, 0.06f, 0.09f, 0.85f);
				CL_KPX_DrawDiamondRGBA (bx, by, 4.2f * bscale, br, bg, bb, ba);
				carat_y = by - 6.8f * bscale;
			}
			else if (bl->type == 6)
			{
				/* Bomb site objective: pulsing green ring */
				float	pr = (4.6f + 1.4f * pulse) * bscale;
				CL_KPX_DrawDiscRGBA (bx, by, 2.8f * bscale, pr, 18, br, bg, bb, ba);
				CL_KPX_DrawDiscRGBA (bx, by, 0.0f, 1.9f * bscale, 12, br, bg, bb, 0.95f);
				carat_y = by - 7.0f * bscale;
			}
			else if (bl->type == 2)
			{
				/* Dropped / planted bomb: yellow core dot + pulsing yellow ring */
				float	pr = (4.6f + 2.8f * pulse) * bscale;
				CL_KPX_DrawDiscRGBA (bx, by, pr - 1.4f * bscale, pr, 18, br, bg, bb, 0.86f * (1.0f - 0.30f * pulse));
				CL_KPX_DrawDiscRGBA (bx, by, 0.0f, 3.8f * bscale, 14, 0.05f, 0.05f, 0.05f, 0.85f);
				CL_KPX_DrawDiscRGBA (bx, by, 0.0f, 2.8f * bscale, 14, br, bg, bb, ba);
				carat_y = by - 6.8f * bscale;
			}
			else
			{
				float	rad = ((bl->type == 1 || bl->type == 3) ? 3.5f : 3.0f) * bscale;
				if (bl->type == 1)
					CL_KPX_DrawDiscRGBA (bx, by, rad + 0.8f * bscale, rad + 2.2f * bscale, 16, 1.00f, 0.88f, 0.14f, 0.60f + 0.30f * pulse);
				else if (bl->type == 3)
					CL_KPX_DrawDiscRGBA (bx, by, rad + 0.8f * bscale, rad + 2.1f * bscale, 16, br, bg, bb, 0.50f + 0.25f * pulse);
				CL_KPX_DrawDiscRGBA (bx, by, 0.0f, rad + 1.0f, 14, 0.04f, 0.05f, 0.08f, 0.88f);
				CL_KPX_DrawDiscRGBA (bx, by, 0.0f, rad, 14, br, bg, bb, ba);
				carat_y = by - (rad + 3.0f * bscale);
			}

			/* Little color-coded up/down carat above blip when >= 2m (64 units) above or below you */
			if (show_carat && (bl->dz >= 64.0f || bl->dz <= -64.0f))
			{
				CL_KPX_DrawCaratRGBA (bx, carat_y, (bl->dz >= 64.0f) ? true : false, br, bg, bb, 0.96f);
			}
		}

		/* 7. Center player/camera directional chevron with dark border */
		CL_KPX_DrawTriRGBA (cx, cy - 5.6f * bscale, cx - 4.1f * bscale, cy + 4.0f * bscale, cx + 4.1f * bscale, cy + 4.0f * bscale,
			0.03f, 0.04f, 0.06f, 0.90f);
		CL_KPX_DrawTriRGBA (cx, cy - 4.5f * bscale, cx - 3.0f * bscale, cy + 3.0f * bscale, cx + 3.0f * bscale, cy + 3.0f * bscale,
			chev_r, chev_g, chev_b, 0.98f);
	}

	/* 8. Remaining alive player counts ("2 v 1") centered directly below the radar */
	{
		float	below_y = cy + R + 8.0f;

		if ((cl_cradar.flags & CL_CRADAR_FLAG_COUNTS) && re.DrawCharScoreboard)
		{
			int			alive_ally = (cl_cradar.flags >> 8) & 0xFF;
			int			alive_enemy = (cl_cradar.flags >> 16) & 0xFF;
			char		s_ally[16], s_enemy[16], full_str[40];
			const float	sc = 0.88f;
			int			total_w, draw_x, draw_y;
			float		ally_col[3], enemy_col[3];
			static const float v_col[3] = { 0.72f, 0.78f, 0.74f };
			static const float sh_col[3] = { 0.04f, 0.05f, 0.06f };

			Com_sprintf (s_ally, sizeof(s_ally), "%d", alive_ally);
			Com_sprintf (s_enemy, sizeof(s_enemy), "%d", alive_enemy);
			Com_sprintf (full_str, sizeof(full_str), "%s v %s", s_ally, s_enemy);

			if (cl_cradar.flags & (CL_CRADAR_FLAG_TEAM1 | CL_CRADAR_FLAG_TEAM2))
			{
				ally_col[0] = team_r * 0.48f + 0.52f;
				ally_col[1] = team_g * 0.48f + 0.52f;
				ally_col[2] = team_b * 0.48f + 0.52f;
				enemy_col[0] = enemy_r * 0.48f + 0.52f;
				enemy_col[1] = enemy_g * 0.48f + 0.52f;
				enemy_col[2] = enemy_b * 0.48f + 0.52f;
			}
			else
			{
				/* Neutral spectator: left = Team 1 (Crash Squad blue), right = Team 2 (Crenshaw Mafia red) */
				ally_col[0] = 0.24f * 0.48f + 0.52f;
				ally_col[1] = 0.62f * 0.48f + 0.52f;
				ally_col[2] = 1.00f * 0.48f + 0.52f;
				enemy_col[0] = 1.00f * 0.48f + 0.52f;
				enemy_col[1] = 0.26f * 0.48f + 0.52f;
				enemy_col[2] = 0.22f * 0.48f + 0.52f;
			}

			total_w = CL_KPX_MeasureScoreText (full_str, sc, false, false, false);
			draw_x = (int)(cx - (float)total_w * 0.5f + 0.5f);
			draw_y = (int)below_y;

			/* Fast pulsing glow behind the "1" digit ONLY when local player is alive and last on their team */
			{
				const player_state_t *ps = &cl.frame.playerstate;
				int local_team = (cl_cradar.flags & CL_CRADAR_FLAG_TEAM1) ? 1 : ((cl_cradar.flags & CL_CRADAR_FLAG_TEAM2) ? 2 : 0);
				int alive_normal = (ps->pmove.pm_type == PM_NORMAL
					&& ps->stats[STAT_HEALTH] > 0
					&& !ps->stats[STAT_HIDE_HUD]
					&& !(cl_cradar.flags & CL_CRADAR_FLAG_SPECTATOR)) ? 1 : 0;
				cvar_t *cv_kpx = Cvar_FindVar ("kp_client_kpx_opts");
				int la_enabled = (KP_OptEnabled ("cl_crash_last_alive") && (!cv_kpx || cv_kpx->value != 0.0f)) ? 1 : 0;
				float la_pulse = 0.0f;

				if (CL_CrashLastAlive_Eval (1, la_enabled, alive_normal, local_team,
					alive_ally, alive_enemy, (cl_cradar.flags & 4) ? 1 : 0,
					cl_crash_roundover ? 1 : 0, cls.realtime, &la_pulse))
				{
					/* Draw_ScoreChar draws '1' in a 22*sc quad with exact ink center at (+8.8*sc, +9.0*sc) */
					CL_KPX_DrawLastAliveGlow ((float)draw_x + 8.8f * sc,
						(float)draw_y + 9.0f * sc, sc, local_team, la_pulse);
				}
			}

			/* Crisp dark shadow for contrast on bright walls, then team-tinted counts */
			CL_KPX_DrawScoreText (draw_x + 1, draw_y + 1, full_str, sh_col, sc, 0.78f, false, false, false);
			draw_x += CL_KPX_DrawScoreText (draw_x, draw_y, s_ally, ally_col, sc, 0.96f, false, false, false);
			draw_x += CL_KPX_DrawScoreText (draw_x, draw_y, " v ", v_col, sc, 0.90f, false, false, false);
			CL_KPX_DrawScoreText (draw_x, draw_y, s_enemy, enemy_col, sc, 0.96f, false, false, false);

			below_y += 22.0f;
		}

		/* 9. Compact status label centered below alive counts when bomb planted or carried */
		if (cl_cradar.flags & 4)
		{
			CL_KPX_DrawCenteredStringColor ((int)cx, (int)below_y,
				"BOMB PLANTED", 16, step, bomb_lbl_rgb);
		}
		else if (cl_cradar.flags & 8)
		{
			CL_KPX_DrawCenteredStringColor ((int)cx, (int)below_y,
				"CARRYING BOMB", 16, step, carry_lbl_rgb);
		}
	}

	SCR_HudEnd ();
}

/*
 * CL_KPX_CrashScopeActive / CL_KPX_DrawCrashScope:
 * Resolution- and aspect-ratio-independent optical scope overlay for Crash sniper
 * zoom (AWSM / MSG90). Masks the full screen outside the centered circular aperture
 * in solid black and draws an authentic Crash mil-dot rangefinder reticle, replacing
 * the broken 4:3 fixed-resolution SCORE_SCOPE tile tables disabled in Crash 0.6d.
 */
qboolean CL_KPX_CrashScopeActive (void)
{
	const player_state_t *ps;

	CL_KPX_EnsureCvars ();

	if (!KP_OptEnabled ("cl_crash_scope"))
		return false;
	{
		cvar_t *cv_kpx = Cvar_FindVar ("kp_client_kpx_opts");
		if (cv_kpx && cv_kpx->value == 0.0f)
			return false;
	}
	if (cls.state != ca_active || !cl.frame.valid)
		return false;
	if (!CL_KPX_IsCrashMode ())
		return false;
	ps = &cl.frame.playerstate;
	if (ps->pmove.pm_type == PM_DEAD || ps->pmove.pm_type == PM_GIB)
		return false;
	if (ps->stats[STAT_HIDE_HUD])
		return false;
	/* Crash clamps normal FOV to 90..160 and sets ps.fov = 40 (1st zoom) or 15 (2nd zoom). */
	if (ps->fov <= 0.0f || ps->fov > 55.0f)
		return false;
	return true;
}

void CL_KPX_DrawCrashScope (void)
{
	extern vrect_t	scr_vrect;
	float			vx, vy, vw, vh;
	float			cx, cy, R, R_far, px_s;
	float			thin_hw, thick_hw, tick_hw;
	int				i;
	static const float	outer_pos[3] = { 0.86f, 0.70f, 0.55f };
	static const float	outer_len[3] = { 0.145f, 0.105f, 0.068f };
	static const float	inner_pos[3] = { 0.12f, 0.22f, 0.32f };
	static const float	inner_len[3] = { 4.0f, 5.5f, 7.0f };

	if (!CL_KPX_CrashScopeActive ())
		return;

	if (re.Set2DScale)
		re.Set2DScale (1.0f);

	if (scr_vrect.width > 0 && scr_vrect.height > 0)
	{
		vx = (float)scr_vrect.x;
		vy = (float)scr_vrect.y;
		vw = (float)scr_vrect.width;
		vh = (float)scr_vrect.height;
	}
	else
	{
		vx = 0.0f;
		vy = 0.0f;
		vw = (float)viddef.width;
		vh = (float)viddef.height;
	}

	cx = vx + vw * 0.5f;
	cy = vy + vh * 0.5f;
	R = vh * 0.395f;
	if (R < 48.0f)
		R = 48.0f;
	R_far = sqrtf ((float)viddef.width * (float)viddef.width + (float)viddef.height * (float)viddef.height) + 16.0f;
	px_s = R / 420.0f;
	if (px_s < 0.6f)
		px_s = 0.6f;

	/* 1. Solid black mask covering the entire viewport outside the centered scope circle */
	if (re.DrawQuadRGBA)
	{
		CL_KPX_DrawDiscRGBA (cx, cy, R, R_far, 128, 0.0f, 0.0f, 0.0f, 1.0f);
		/* Smooth anti-aliased optical aperture rim & subtle outer tube lens vignette */
		CL_KPX_DrawRingFadeRGBA (cx, cy, R - 4.5f * px_s, R + 1.0f, 128, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
		CL_KPX_DrawRingFadeRGBA (cx, cy, R * 0.86f, R - 4.0f * px_s, 128, 0.0f, 0.0f, 0.0f, 0.0f, 0.28f);
	}
	else
	{
		/* Fallback scanline circle mask for renderers without DrawQuadRGBA */
		int y_top = (int)(cy - R);
		int y_bot = (int)(cy + R);
		int y;

		if (y_top > 0)
			re.DrawFillRGBAlpha (0, 0, viddef.width, y_top, 0.0f, 0.0f, 0.0f, 1.0f);
		if (y_bot < viddef.height)
			re.DrawFillRGBAlpha (0, y_bot, viddef.width, viddef.height - y_bot, 0.0f, 0.0f, 0.0f, 1.0f);
		for (y = (y_top > 0 ? y_top : 0); y < y_bot && y < viddef.height; y++)
		{
			float dy = ((float)y + 0.5f) - cy;
			float dx2 = R * R - dy * dy;
			int x_l, x_r;
			if (dx2 <= 0.0f)
			{
				re.DrawFillRGBAlpha (0, y, viddef.width, 1, 0.0f, 0.0f, 0.0f, 1.0f);
				continue;
			}
			x_l = (int)(cx - sqrtf (dx2));
			x_r = (int)(cx + sqrtf (dx2) + 1.0f);
			if (x_l > 0)
				re.DrawFillRGBAlpha (0, y, x_l, 1, 0.0f, 0.0f, 0.0f, 1.0f);
			if (x_r < viddef.width)
				re.DrawFillRGBAlpha (x_r, y, viddef.width - x_r, 1, 0.0f, 0.0f, 0.0f, 1.0f);
		}
	}

	/* 2. Authentic Crash optical reticle: inner thin ring, fine crosshairs, outer stadia posts & ticks */
	thin_hw = 0.65f * px_s;
	if (thin_hw < 0.55f)
		thin_hw = 0.55f;
	thick_hw = 1.85f * px_s;
	if (thick_hw < 1.2f)
		thick_hw = 1.2f;
	tick_hw = 1.10f * px_s;
	if (tick_hw < 0.85f)
		tick_hw = 0.85f;

	/* Inner thin reference ring matching classic Crash scope proportions (0.765 * R) */
	if (re.DrawQuadRGBA)
		CL_KPX_DrawDiscRGBA (cx, cy, R * 0.765f - 0.75f * px_s, R * 0.765f + 0.75f * px_s, 96, 0.0f, 0.0f, 0.0f, 0.62f);

	/* Fine full-diameter crosshair lines intersecting cleanly at exact center */
	CL_KPX_DrawLineRGBA (cx - R, cy, cx + R, cy, thin_hw, 0.0f, 0.0f, 0.0f, 0.90f);
	CL_KPX_DrawLineRGBA (cx, cy - R, cx, cy + R, thin_hw, 0.0f, 0.0f, 0.0f, 0.90f);

	/* Heavy outer stadia posts along all 4 axes (from rim inward to 0.42 * R) */
	CL_KPX_DrawLineRGBA (cx - R, cy, cx - R * 0.42f, cy, thick_hw, 0.0f, 0.0f, 0.0f, 0.96f);
	CL_KPX_DrawLineRGBA (cx + R * 0.42f, cy, cx + R, cy, thick_hw, 0.0f, 0.0f, 0.0f, 0.96f);
	CL_KPX_DrawLineRGBA (cx, cy - R, cx, cy - R * 0.42f, thick_hw, 0.0f, 0.0f, 0.0f, 0.96f);
	CL_KPX_DrawLineRGBA (cx, cy + R * 0.42f, cx, cy + R, thick_hw, 0.0f, 0.0f, 0.0f, 0.96f);

	/* Graduated perpendicular rangefinder cross-bars matching classic Crash scope */
	for (i = 0; i < 3; i++)
	{
		float d = R * outer_pos[i];
		float h = R * outer_len[i];
		CL_KPX_DrawLineRGBA (cx - d, cy - h, cx - d, cy + h, tick_hw, 0.0f, 0.0f, 0.0f, 0.88f);
		CL_KPX_DrawLineRGBA (cx + d, cy - h, cx + d, cy + h, tick_hw, 0.0f, 0.0f, 0.0f, 0.88f);
		CL_KPX_DrawLineRGBA (cx - h, cy - d, cx + h, cy - d, tick_hw, 0.0f, 0.0f, 0.0f, 0.88f);
		CL_KPX_DrawLineRGBA (cx - h, cy + d, cx + h, cy + d, tick_hw, 0.0f, 0.0f, 0.0f, 0.88f);
	}

	/* Fine inner mil-dot range ticks near center */
	for (i = 0; i < 3; i++)
	{
		float d = R * inner_pos[i];
		float h = inner_len[i] * px_s;
		float mhw = (0.75f * px_s < 0.6f) ? 0.6f : (0.75f * px_s);
		CL_KPX_DrawLineRGBA (cx - d, cy - h, cx - d, cy + h, mhw, 0.0f, 0.0f, 0.0f, 0.82f);
		CL_KPX_DrawLineRGBA (cx + d, cy - h, cx + d, cy + h, mhw, 0.0f, 0.0f, 0.0f, 0.82f);
		CL_KPX_DrawLineRGBA (cx - h, cy - d, cx + h, cy - d, mhw, 0.0f, 0.0f, 0.0f, 0.82f);
		CL_KPX_DrawLineRGBA (cx - h, cy + d, cx + h, cy + d, mhw, 0.0f, 0.0f, 0.0f, 0.82f);
	}
}

static void CL_KPX_FormatDollars (int amount, char *out, size_t out_sz)
{
	char	raw[32];
	char	buf[48];
	int		len, i, j = 0, rem;

	if (!out || !out_sz)
		return;
	if (amount < 0)
		amount = -amount;
	Com_sprintf (raw, sizeof(raw), "%d", amount);
	len = (int)strlen (raw);
	rem = len % 3;
	for (i = 0; i < len && j + 2 < (int)sizeof(buf); i++)
	{
		if (i > 0 && ((i - rem) % 3 == 0))
			buf[j++] = ',';
		buf[j++] = raw[i];
	}
	buf[j] = 0;
	CL_KPX_CopyStr (out, buf, out_sz);
}

typedef struct
{
	qboolean	active;
	qboolean	has_mvp;
	qboolean	mvp_is_bot;
	int			win_team;
	int			mvp_team;
	int			step;
	char		line1[128];
	char		line2[128];
	float		s1;
	float		s2;
	float		top_y_real;
	float		y2_real;
	float		bottom_y_real;
} cl_bm_banner_layout_t;

static void CL_KPX_ResolveClientNameByIndex (int idx, char *out, size_t out_sz)
{
	int			max_c = CL_MAX_CLIENTS ();
	const char	*cs;
	const char	*slash;
	size_t		n;

	if (!out || !out_sz)
		return;
	out[0] = 0;
	if (idx < 0 || idx >= max_c)
		return;

	if (cl.configstrings)
	{
		cs = cl.configstrings[CL_CS_PLAYERSKINS () + idx];
		if (cs && cs[0])
		{
			slash = strchr (cs, '\\');
			if (slash && slash > cs)
			{
				n = (size_t)(slash - cs);
				if (n >= out_sz)
					n = out_sz - 1;
				memcpy (out, cs, n);
				out[n] = 0;
				CL_KPX_TrimSpaces (out);
				if (out[0])
					return;
			}
		}
	}
	if (cl.clientinfo && cl.clientinfo[idx].name[0])
	{
		CL_KPX_CopyStr (out, cl.clientinfo[idx].name, out_sz);
		CL_KPX_TrimSpaces (out);
	}
}

static qboolean CL_KPX_ParseTrailInt (const char *buf, int *pos, int *out_val)
{
	int		end, start;
	char	num[24];
	int		len;

	end = *pos;
	while (end > 0 && isspace ((unsigned char)buf[end - 1]))
		end--;
	start = end;
	while (start > 0 && isdigit ((unsigned char)buf[start - 1]))
		start--;
	if (start == end)
		return false;
	if (start > 0 && buf[start - 1] == '-')
		start--;
	if (start > 0 && !isspace ((unsigned char)buf[start - 1]))
		return false;
	len = end - start;
	if (len <= 0 || len >= (int)sizeof(num))
		return false;
	memcpy (num, buf + start, (size_t)len);
	num[len] = 0;
	*out_val = atoi (num);
	*pos = start;
	return true;
}

static qboolean CL_KPX_ParseTextScoreRow (const char *row, char *out_name, size_t out_sz,
	int *out_hits, int *out_depst)
{
	char	buf[256];
	int		pos, ping = 0, hits = 0, depst = 0;

	if (!row || !row[0] || !out_name || !out_sz)
		return false;
	CL_KPX_CopyStr (buf, row, sizeof(buf));
	CL_KPX_TrimSpaces (buf);
	if (!buf[0] || buf[0] == '(' || buf[0] == '[')
		return false;
	if (CL_KPX_StrContainsI (buf, "NAME") || CL_KPX_StrContainsI (buf, "players"))
		return false;

	pos = (int)strlen (buf);
	if (!CL_KPX_ParseTrailInt (buf, &pos, &depst))
		return false;
	if (!CL_KPX_ParseTrailInt (buf, &pos, &hits))
		return false;
	if (!CL_KPX_ParseTrailInt (buf, &pos, &ping))
		return false;
	(void)ping;

	while (pos > 0 && isspace ((unsigned char)buf[pos - 1]))
		pos--;
	if (pos <= 0)
		return false;
	buf[pos] = 0;
	CL_KPX_TrimSpaces (buf);
	if (!buf[0])
		return false;

	CL_KPX_CopyStr (out_name, buf, out_sz);
	if (out_hits)
		*out_hits = hits;
	if (out_depst)
		*out_depst = depst;
	return true;
}

static qboolean CL_KPX_FindBagmanMvpFromLayout (int win_team, const char *t1_name, const char *t2_name,
	char *out_name, size_t out_sz, int *out_team)
{
	char		*s;
	char		*token;
	int			cur_team = 0;
	qboolean	section_has_depst = false;
	int			best_depst = 0;
	int			best_hits = -0x7fffffff;
	char		best_name[64];

	if (!out_name || !out_sz)
		return false;
	out_name[0] = 0;
	if (out_team)
		*out_team = 0;
	if ((win_team != 1 && win_team != 2) || !cl.layout[0])
		return false;

	best_name[0] = 0;
	s = cl.layout;
	while (s && *s)
	{
		token = COM_Parse (&s);
		if (!token[0])
			break;

		if (!strcmp (token, "tscore") || !strcmp (token, "teampic"))
		{
			int t;
			token = COM_Parse (&s);
			t = atoi (token);
			if (t == 1 || t == 2)
			{
				cur_team = t;
				section_has_depst = true;
			}
			continue;
		}
		if (!strcmp (token, "ds"))
		{
			int		idx, ping, hits, depst;
			char	cname[64];

			COM_Parse (&s);						/* color */
			idx = atoi (COM_Parse (&s));
			ping = atoi (COM_Parse (&s));
			hits = atoi (COM_Parse (&s));
			depst = atoi (COM_Parse (&s));
			(void)ping;
			if (cur_team == win_team && section_has_depst && idx != 999 && depst > 0)
			{
				CL_KPX_ResolveClientNameByIndex (idx, cname, sizeof(cname));
				if (cname[0] && (depst > best_depst || (depst == best_depst && hits > best_hits)))
				{
					best_depst = depst;
					best_hits = hits;
					CL_KPX_CopyStr (best_name, cname, sizeof(best_name));
				}
			}
			continue;
		}
		if (!strcmp (token, "dt"))
		{
			int		idx, ping = 0, hits = 0, depst = 0;
			char	cname[64];
			char	*cols;

			COM_Parse (&s);						/* color */
			idx = atoi (COM_Parse (&s));
			cols = COM_Parse (&s);
			if (cur_team == win_team && section_has_depst && idx != 999
				&& sscanf (cols, "%d %d %d", &ping, &hits, &depst) == 3 && depst > 0)
			{
				CL_KPX_ResolveClientNameByIndex (idx, cname, sizeof(cname));
				if (cname[0] && (depst > best_depst || (depst == best_depst && hits > best_hits)))
				{
					best_depst = depst;
					best_hits = hits;
					CL_KPX_CopyStr (best_name, cname, sizeof(best_name));
				}
			}
			continue;
		}
		if (!strcmp (token, "dmstr"))
		{
			char	*str;
			COM_Parse (&s);						/* color */
			str = COM_Parse (&s);
			if (t1_name && t1_name[0] && Q_stricmp (str, (char *)t1_name) == 0)
			{
				cur_team = 1;
				section_has_depst = true;
			}
			else if (t2_name && t2_name[0] && Q_stricmp (str, (char *)t2_name) == 0)
			{
				cur_team = 2;
				section_has_depst = true;
			}
			else if (CL_KPX_StrContainsI (str, "NAME"))
			{
				section_has_depst = (CL_KPX_StrContainsI (str, "dep")
					|| CL_KPX_StrContainsI (str, "cash")) ? true : false;
			}
			else if (cur_team == win_team && section_has_depst)
			{
				char	cname[64];
				int		hits = 0, depst = 0;
				if (CL_KPX_ParseTextScoreRow (str, cname, sizeof(cname), &hits, &depst) && depst > 0)
				{
					if (depst > best_depst || (depst == best_depst && hits > best_hits))
					{
						best_depst = depst;
						best_hits = hits;
						CL_KPX_CopyStr (best_name, cname, sizeof(best_name));
					}
				}
			}
			continue;
		}

		/* Skip exact argument counts of all other SCR_ExecuteLayoutString opcodes */
		if (!strcmp (token, "xl") || !strcmp (token, "xr") || !strcmp (token, "xv")
			|| !strcmp (token, "yt") || !strcmp (token, "yb") || !strcmp (token, "yv")
			|| !strcmp (token, "xm") || !strcmp (token, "ym") || !strcmp (token, "yi")
			|| !strcmp (token, "pica") || !strcmp (token, "alpha")
			|| !strcmp (token, "leader") || !strcmp (token, "picn") || !strcmp (token, "anum")
			|| !strcmp (token, "cstring") || !strcmp (token, "string")
			|| !strcmp (token, "cstring2") || !strcmp (token, "string2")
			|| !strcmp (token, "if"))
		{
			COM_Parse (&s);
		}
		else if (!strcmp (token, "num") || !strcmp (token, "stat_string"))
		{
			COM_Parse (&s);
			COM_Parse (&s);
		}
		else if (!strcmp (token, "picnote"))
		{
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
		}
		else if (!strcmp (token, "ctf"))
		{
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
		}
		else if (!strcmp (token, "client"))
		{
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
			COM_Parse (&s);
		}
	}

	if (!best_name[0] || best_depst <= 0)
		return false;

	CL_KPX_CopyStr (out_name, best_name, out_sz);
	if (out_team)
		*out_team = win_team;
	return true;
}

static qboolean CL_KPX_CalcBagmanBannerLayout (cl_bm_banner_layout_t *out)
{
	int			win_team, t1_score, t2_score, mvp_team, diff;
	char		t1_name[64], t2_name[64];
	char		win_name[64], mvp_name[64], diff_str[32];
	int			len1, len2;
	int			layout_flags = 0;
	int			is_pm_freeze, is_demo, pm_no_pred, is_darken, should_show;
	const player_state_t *ps;

	memset (out, 0, sizeof(*out));
	CL_KPX_EnsureCvars ();

	if (cls.state != ca_active || !cl.frame.valid)
	{
		cl_bm_layout_mvp_name[0] = 0;
		cl_bm_layout_mvp_team = 0;
		return false;
	}

	ps = &cl.frame.playerstate;
	is_pm_freeze = (ps->pmove.pm_type == PM_FREEZE) ? 1 : 0;
	is_demo = cl.attractloop ? 1 : 0;
	pm_no_pred = ((ps->pmove.pm_flags & PMF_NO_PREDICTION) != 0) ? 1 : 0;
	is_darken = (ps->blend[0] <= 0.02f && ps->blend[1] <= 0.02f && ps->blend[2] <= 0.02f && ps->blend[3] >= 0.45f) ? 1 : 0;
	if ((ps->stats[STAT_LAYOUTS] & 1) && cl.layout[0])
		layout_flags = CL_BagmanLayout_Classify (cl.layout);

	/* Expire stale \x7Fp bmwin once gameplay resumes on the same map (e.g. MATCHSETUP -> MATCH). */
	if (cl_bm_winner_state.valid)
	{
		if (is_pm_freeze && ps->gunindex == 0 && (is_demo || !pm_no_pred)
			&& !(layout_flags & CL_BMLAYOUT_NON_INTERMISSION))
		{
			cl_bm_winner_state.seen_intermission = true;
		}
		else if (cl_bm_winner_state.seen_intermission
			|| cls.realtime - cl_bm_winner_state.recv_rt > 3000
			|| cls.realtime < cl_bm_winner_state.recv_rt)
		{
			memset (&cl_bm_winner_state, 0, sizeof(cl_bm_winner_state));
		}
	}

	should_show = CL_BagmanBanner_ShouldShow (
		cl_bm_winner_state.valid ? 1 : 0,
		CL_KPX_IsBagmanActive () ? 1 : 0,
		KP_OptEnabled ("cl_bm_winner") ? 1 : 0,
		(cls.state == ca_active) ? 1 : 0,
		cl.frame.valid ? 1 : 0,
		is_pm_freeze,
		is_demo,
		pm_no_pred,
		ps->pmove.pm_time,
		CL_MAX_CLIENTS (),
		ps->gunindex,
		(ps->stats[STAT_LAYOUTS] & 1) ? 1 : 0,
		ps->stats[STAT_HIDE_HUD] ? 1 : 0,
		ps->stats[STAT_HEALTH],
		is_darken,
		layout_flags);

	if (!should_show)
	{
		if (!is_pm_freeze)
		{
			cl_bm_layout_mvp_name[0] = 0;
			cl_bm_layout_mvp_team = 0;
		}
		return false;
	}

	CL_KPX_ParseTeamNamesFromStatusbar (t1_name, sizeof(t1_name), t2_name, sizeof(t2_name));

	if (cl_bm_winner_state.valid)
	{
		win_team = cl_bm_winner_state.win_team;
		t1_score = cl_bm_winner_state.t1_score;
		t2_score = cl_bm_winner_state.t2_score;
		mvp_team = cl_bm_winner_state.mvp_team;
		CL_KPX_CopyStr (mvp_name, cl_bm_winner_state.mvp_name, sizeof(mvp_name));
		if (cl_bm_winner_state.win_team_name[0])
			CL_KPX_CopyStr (win_name, cl_bm_winner_state.win_team_name, sizeof(win_name));
		else if (win_team == 1)
			CL_KPX_CopyStr (win_name, t1_name, sizeof(win_name));
		else if (win_team == 2)
			CL_KPX_CopyStr (win_name, t2_name, sizeof(win_name));
		else
			win_name[0] = 0;
	}
	else
	{
		t1_score = ps->stats[STAT_TEAM1_SCORE];
		t2_score = ps->stats[STAT_TEAM2_SCORE];
		if (t1_score > t2_score)
		{
			win_team = 1;
			CL_KPX_CopyStr (win_name, t1_name, sizeof(win_name));
		}
		else if (t2_score > t1_score)
		{
			win_team = 2;
			CL_KPX_CopyStr (win_name, t2_name, sizeof(win_name));
		}
		else
		{
			win_team = 0;
			win_name[0] = 0;
		}
		mvp_team = 0;
		mvp_name[0] = 0;
	}

	/* Parse highest-depositing player on the winning team from cl.layout when bmwin omitted/was absent */
	if ((win_team == 1 || win_team == 2)
		&& (mvp_name[0] == 0 || Q_stricmp (mvp_name, "None") == 0))
	{
		if (CL_KPX_FindBagmanMvpFromLayout (win_team, t1_name, t2_name, mvp_name, sizeof(mvp_name), &mvp_team))
		{
			CL_KPX_CopyStr (cl_bm_layout_mvp_name, mvp_name, sizeof(cl_bm_layout_mvp_name));
			cl_bm_layout_mvp_team = mvp_team;
		}
		else if (cl_bm_layout_mvp_name[0] && cl_bm_layout_mvp_team == win_team)
		{
			CL_KPX_CopyStr (mvp_name, cl_bm_layout_mvp_name, sizeof(mvp_name));
			mvp_team = cl_bm_layout_mvp_team;
		}
	}

	diff = (t1_score >= t2_score) ? (t1_score - t2_score) : (t2_score - t1_score);
	if (win_team == 1 || win_team == 2)
	{
		CL_KPX_FormatDollars (diff, diff_str, sizeof(diff_str));
		Com_sprintf (out->line1, sizeof(out->line1), "%s win! (+$%s)", win_name, diff_str);
	}
	else
	{
		Com_sprintf (out->line1, sizeof(out->line1), "Tie game!");
	}

	out->has_mvp = (mvp_name[0] != 0 && Q_stricmp (mvp_name, "None") != 0) ? true : false;
	out->mvp_is_bot = (out->has_mvp && CL_KPX_IsBotPlayerName (mvp_name)) ? true : false;
	if (out->has_mvp)
		Com_sprintf (out->line2, sizeof(out->line2), "%s's house", mvp_name);
	else
		Com_sprintf (out->line2, sizeof(out->line2), "No one's home");

	out->win_team = win_team;
	out->mvp_team = mvp_team;
	out->step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
	len1 = (int)strlen (out->line1);
	len2 = (int)strlen (out->line2);

	if (re.Set2DScale)
	{
		float	real_w = (float)viddef.width;
		float	real_h = (float)viddef.height;
		float	glyph_h = (out->step == 5) ? 8.8f : 8.0f;
		float	max_safe_w = real_w * 0.88f;
		float	s1, s2, w1_virt, w2_virt, map_clear;

		/* Large headline (~6.2% screen height) & MVP subtitle (~4.0% screen height), no plaque */
		s1 = (real_h * 0.062f) / glyph_h;
		w1_virt = (float)(len1 * out->step + 4);
		if (w1_virt > 1.0f && w1_virt * s1 > max_safe_w)
			s1 = max_safe_w / w1_virt;
		if (s1 < 1.5f)
			s1 = 1.5f;

		s2 = (real_h * 0.040f) / glyph_h;
		w2_virt = (float)(CL_KPX_MeasureConText (out->line2, len2, out->step, out->mvp_is_bot, false) + 4);
		if (w2_virt > 1.0f && w2_virt * s2 > max_safe_w)
			s2 = max_safe_w / w2_virt;
		if (s2 < 1.25f)
			s2 = 1.25f;

		/* Clear top titlesafe margin AND any top map-name line (yt 5, ~24 virtual px tall) */
		out->top_y_real = ceilf (real_h * 0.052f);
		map_clear = ceilf (24.0f * SCR_HudScale ());
		if (map_clear > out->top_y_real && map_clear <= real_h * 0.11f)
			out->top_y_real = map_clear;

		out->s1 = s1;
		out->s2 = s2;
		out->y2_real = out->top_y_real + glyph_h * s1 + real_h * 0.012f;
		out->bottom_y_real = out->y2_real + glyph_h * s2;
	}
	else
	{
		float	vh = (float)viddef.height;
		out->top_y_real = ceilf (vh * 0.055f);
		out->y2_real = out->top_y_real + 14.0f;
		out->bottom_y_real = out->y2_real + 10.0f;
	}

	out->active = true;
	return true;
}

int CL_KPX_BagmanBannerBottomPx (void)
{
	cl_bm_banner_layout_t	lay;

	if (!CL_KPX_CalcBagmanBannerLayout (&lay))
		return 0;
	if (re.Set2DScale)
		return (int)ceilf (lay.bottom_y_real + (float)viddef.height * 0.025f);
	return (int)ceilf (lay.bottom_y_real + 8.0f);
}

static void CL_KPX_DrawBagmanBannerInner (void)
{
	static const float		no_mvp_rgb[3] = { 0.88f, 0.86f, 0.80f };
	cl_bm_banner_layout_t	lay;
	float					win_rgb[3], bar_rgb[3], mvp_rgb[3], dummy_bar[3];
	const float				*line2_rgb;

	if (!CL_KPX_CalcBagmanBannerLayout (&lay))
		return;

	CL_KPX_GetTeamColors (lay.win_team, win_rgb, bar_rgb);
	CL_KPX_GetTeamColors ((lay.mvp_team == 1 || lay.mvp_team == 2) ? lay.mvp_team : lay.win_team, mvp_rgb, dummy_bar);
	line2_rgb = lay.has_mvp ? mvp_rgb : no_mvp_rgb;

	if (re.Set2DScale)
	{
		viddef_t	saved_vid = viddef;
		float		real_w = (float)saved_vid.width;
		float		real_h = (float)saved_vid.height;
		int			vw1, vh1, vw2, vh2;

		re.Set2DScale (lay.s1);
		vw1 = (int)(real_w / lay.s1);
		vh1 = (int)(real_h / lay.s1);
		viddef.width = vw1;
		viddef.height = vh1;
		CL_KPX_DrawCenteredStringColorEx (vw1 / 2, (int)(lay.top_y_real / lay.s1),
			lay.line1, 0, lay.step, win_rgb, false);

		re.Set2DScale (lay.s2);
		vw2 = (int)(real_w / lay.s2);
		vh2 = (int)(real_h / lay.s2);
		viddef.width = vw2;
		viddef.height = vh2;
		CL_KPX_DrawCenteredStringColorEx (vw2 / 2, (int)(lay.y2_real / lay.s2),
			lay.line2, 0, lay.step, line2_rgb, lay.mvp_is_bot);

		viddef = saved_vid;
		re.Set2DScale (1.0f);
	}
	else
	{
		/* Legacy retail ref_gl fallback (no Set2DScale) */
		int	vw, vh, top_y, cx, max_chars;

		SCR_HudBegin ();
		vw = viddef.width;
		vh = viddef.height;
		top_y = (int)ceilf (vh * 0.055f);
		cx = vw / 2;
		max_chars = (int)(vw * 0.88f) / lay.step;
		if (max_chars < 8)
			max_chars = 8;

		CL_KPX_DrawCenteredStringColorEx (cx, top_y, lay.line1, max_chars, lay.step, win_rgb, false);
		CL_KPX_DrawCenteredStringColorEx (cx, top_y + 14, lay.line2, max_chars, lay.step, line2_rgb, lay.mvp_is_bot);
		SCR_HudEnd ();
	}
}

static void CL_KPX_DrawVertGradRectRGBA (float x, float y, float w, float h,
	float r0, float g0, float b0, float a0,
	float r1, float g1, float b1, float a1)
{
	if (w <= 0.0f || h <= 0.0f)
		return;
	if (re.DrawQuadRGBA)
	{
		float	xy[8];
		float	rgba[16];

		xy[0] = x;     xy[1] = y;
		xy[2] = x + w; xy[3] = y;
		xy[4] = x + w; xy[5] = y + h;
		xy[6] = x;     xy[7] = y + h;

		rgba[0]  = r0; rgba[1]  = g0; rgba[2]  = b0; rgba[3]  = a0;
		rgba[4]  = r0; rgba[5]  = g0; rgba[6]  = b0; rgba[7]  = a0;
		rgba[8]  = r1; rgba[9]  = g1; rgba[10] = b1; rgba[11] = a1;
		rgba[12] = r1; rgba[13] = g1; rgba[14] = b1; rgba[15] = a1;
		re.DrawQuadRGBA (xy, rgba);
	}
	else
	{
		CL_KPX_DrawRectRGBA (x, y, w, h,
			(r0 + r1) * 0.5f, (g0 + g1) * 0.5f, (b0 + b1) * 0.5f, (a0 + a1) * 0.5f);
	}
}

typedef struct
{
	char		gamedir[64];
	char		pic[64];
	int			w, h;
	float		bx0, by0, bx1, by1;
	qboolean	valid;
} kpx_icon_bounds_t;

static kpx_icon_bounds_t	s_autobal_icon_cache[4];

static void CL_KPX_GetPicOpaqueBounds (const char *pic_name, int fallback_w, int fallback_h,
	float *out_bx0, float *out_by0, float *out_bx1, float *out_by1)
{
	const char			*gd = FS_Gamedir ();
	const char			*rel;
	byte				*buf = NULL;
	int					flen, i, slot = 0;
	kpx_icon_bounds_t	*c = NULL;

	if (!gd) gd = "";
	for (i = 0; i < 4; i++)
	{
		if (s_autobal_icon_cache[i].valid
			&& !Q_stricmp (s_autobal_icon_cache[i].gamedir, (char *)gd)
			&& !Q_stricmp (s_autobal_icon_cache[i].pic, (char *)pic_name))
		{
			c = &s_autobal_icon_cache[i];
			break;
		}
		if (!s_autobal_icon_cache[i].valid)
			slot = i;
	}

	if (!c)
	{
		c = &s_autobal_icon_cache[slot];
		memset (c, 0, sizeof(*c));
		Com_sprintf (c->gamedir, sizeof(c->gamedir), "%s", gd);
		Com_sprintf (c->pic, sizeof(c->pic), "%s", pic_name);
		c->w = fallback_w;
		c->h = fallback_h;
		c->bx0 = 0.0f;
		c->by0 = 0.0f;
		c->bx1 = (float)fallback_w;
		c->by1 = (float)fallback_h;
		c->valid = true;

		rel = (pic_name[0] == '/' || pic_name[0] == '\\') ? (pic_name + 1) : pic_name;
		flen = FS_LoadFile ((char *)rel, (void **)&buf);
		if (flen >= 18 && buf)
		{
			int		idlen = buf[0];
			int		cmap  = buf[1];
			int		itype = buf[2];
			int		w     = buf[12] | (buf[13] << 8);
			int		h     = buf[14] | (buf[15] << 8);
			int		bpp   = buf[16];
			int		desc  = buf[17];
			int		topdown = (desc & 0x20) ? 1 : 0;
			int		bytes_pp = bpp / 8;

			if (cmap == 0 && (itype == 2 || itype == 10) && (bpp == 24 || bpp == 32)
				&& w > 0 && h > 0 && w <= 512 && h <= 512)
			{
				const byte	*p = buf + 18 + idlen;
				const byte	*end = buf + flen;
				int			minx = w, miny = h, maxx = -1, maxy = -1;
				int			pix_idx = 0, total = w * h;

				if (itype == 2)
				{
					while (pix_idx < total && p + bytes_pp <= end)
					{
						int opaque = (bpp == 32) ? (p[3] > 16) : ((p[0] | p[1] | p[2]) > 8);
						if (opaque)
						{
							int px = pix_idx % w;
							int raw_y = pix_idx / w;
							int py = topdown ? raw_y : (h - 1 - raw_y);
							if (px < minx) minx = px;
							if (px > maxx) maxx = px;
							if (py < miny) miny = py;
							if (py > maxy) maxy = py;
						}
						p += bytes_pp;
						pix_idx++;
					}
				}
				else /* type 10 RLE */
				{
					while (pix_idx < total && p < end)
					{
						byte	hdr = *p++;
						int		cnt = (hdr & 0x7F) + 1;
						if (hdr & 0x80)
						{
							int opaque;
							if (p + bytes_pp > end)
								break;
							opaque = (bpp == 32) ? (p[3] > 16) : ((p[0] | p[1] | p[2]) > 8);
							p += bytes_pp;
							while (cnt-- > 0 && pix_idx < total)
							{
								if (opaque)
								{
									int px = pix_idx % w;
									int raw_y = pix_idx / w;
									int py = topdown ? raw_y : (h - 1 - raw_y);
									if (px < minx) minx = px;
									if (px > maxx) maxx = px;
									if (py < miny) miny = py;
									if (py > maxy) maxy = py;
								}
								pix_idx++;
							}
						}
						else
						{
							while (cnt-- > 0 && pix_idx < total && p + bytes_pp <= end)
							{
								int opaque = (bpp == 32) ? (p[3] > 16) : ((p[0] | p[1] | p[2]) > 8);
								if (opaque)
								{
									int px = pix_idx % w;
									int raw_y = pix_idx / w;
									int py = topdown ? raw_y : (h - 1 - raw_y);
									if (px < minx) minx = px;
									if (px > maxx) maxx = px;
									if (py < miny) miny = py;
									if (py > maxy) maxy = py;
								}
								p += bytes_pp;
								pix_idx++;
							}
						}
					}
				}

				if (maxx >= minx && maxy >= miny)
				{
					/* Map bounds cleanly into DrawGetPicSize space (in case of hires override) */
					float sx = (fallback_w > 0) ? ((float)fallback_w / (float)w) : 1.0f;
					float sy = (fallback_h > 0) ? ((float)fallback_h / (float)h) : 1.0f;
					c->bx0 = (float)minx * sx;
					c->by0 = (float)miny * sy;
					c->bx1 = (float)(maxx + 1) * sx;
					c->by1 = (float)(maxy + 1) * sy;
				}
			}
			FS_FreeFile (buf);
		}
	}

	*out_bx0 = c->bx0;
	*out_by0 = c->by0;
	*out_bx1 = c->bx1;
	*out_by1 = c->by1;
}

static void CL_KPX_DrawAutoBalanceBanner (void)
{
	static const char	hdr_text[] = "TEAMS AUTO-BALANCED";
	static const char	body1_text[] = "Teams have been auto-balanced.";
	static const char	body2_prefix[] = "You are now on ";
	char				body2_team[80];
	char				body2_full[112];
	int					elapsed, dur;
	float				alpha, slide_y;
	float				vw, vh, u;
	float				hdr_scale, body_scale;
	int					w_hdr, w_b1, w_b2, w_b2_pre, text_w;
	float				card_w, card_h, card_x, card_y;
	float				well_x, well_y, well_w, well_h;
	float				text_x, text_right, y_hdr, hdr_draw_w, hdr_draw_h, y_div, y_b1, y_b2;
	qboolean			is_crash, has_card_art, has_hdr_art;
	int					color_mode;		/* 0=red (Dragons/Mafia), 1=gold (Nikki's Boyz), 2=blue (Crash Squad) */
	const char			*card_pic;
	const char			*hdr_pic = "/pics/kpx_autobal_hdr.tga";
	const char			*icon_pic;
	float				top_r, top_g, top_b;
	float				bot_r, bot_g, bot_b;
	float				brd_r, brd_g, brd_b;
	float				div_acc_r, div_acc_g, div_acc_b;
	float				hdr_col[3], body_col[3], team_col[3], sh_col[3], out_col[3];
	int					pw = 0, ph = 0, cw = 0, ch = 0, hw = 0, hh = 0;

	if (!cl_autobal_banner.active)
		return;
	if (!cl_autobal_banner.is_test && !KP_OptEnabled ("sv_auto_balance"))
	{
		cl_autobal_banner.active = false;
		return;
	}
	if (cls.state != ca_active || !cl.frame.valid)
		return;

	elapsed = cls.realtime - cl_autobal_banner.start_rt;
	dur = cl_autobal_banner.dur_ms;
	if (elapsed < 0)
		elapsed = 0;
	if (elapsed >= dur)
	{
		cl_autobal_banner.active = false;
		return;
	}

	alpha = 1.0f;
	slide_y = 0.0f;
	if (elapsed < KPX_AUTOBAL_FADEIN_MS)
	{
		float t = (float)elapsed / (float)KPX_AUTOBAL_FADEIN_MS;
		float ease = 1.0f - (1.0f - t) * (1.0f - t);
		alpha = ease;
		slide_y = -10.0f * (1.0f - ease);
	}
	else if (elapsed > dur - KPX_AUTOBAL_FADEOUT_MS)
	{
		float rem = (float)(dur - elapsed) / (float)KPX_AUTOBAL_FADEOUT_MS;
		if (rem < 0.0f) rem = 0.0f;
		alpha = rem * rem;
	}
	if (alpha <= 0.01f)
		return;

	vw = (float)viddef.width;
	vh = (float)viddef.height;
	if (vw < 320.0f || vh < 200.0f)
		return;

	u = vh / 1080.0f;
	if (u < 0.50f) u = 0.50f;
	else if (u > 2.40f) u = 2.40f;

	is_crash = CL_KPX_IsCrashMode ()
		|| CL_KPX_StrContainsI (cl_autobal_banner.team_name_upper, "CRASH")
		|| CL_KPX_StrContainsI (cl_autobal_banner.team_name_upper, "MAFIA");

	if (is_crash)
		color_mode = (cl_autobal_banner.team == 1) ? 2 : 0;
	else
		color_mode = (cl_autobal_banner.team == 2) ? 1 : 0;

	out_col[0] = 0.04f; out_col[1] = 0.015f; out_col[2] = 0.01f;
	if (color_mode == 2)
	{
		/* Crash Squad: Weathered Tactical Navy */
		card_pic = "/pics/kpx_autobal_blue.tga";
		top_r = 0.14f; top_g = 0.29f; top_b = 0.50f;
		bot_r = 0.07f; bot_g = 0.16f; bot_b = 0.31f;
		brd_r = 0.05f; brd_g = 0.08f; brd_b = 0.14f;
		div_acc_r = 0.88f; div_acc_g = 0.78f; div_acc_b = 0.44f;
		hdr_col[0]  = 0.99f; hdr_col[1]  = 0.96f; hdr_col[2]  = 0.88f;
		body_col[0] = 0.96f; body_col[1] = 0.94f; body_col[2] = 0.89f;
		team_col[0] = 0.99f; team_col[1] = 0.84f; team_col[2] = 0.36f;
		sh_col[0]   = 0.02f; sh_col[1]   = 0.04f; sh_col[2]   = 0.08f;
		out_col[0]  = 0.015f; out_col[1] = 0.03f; out_col[2]  = 0.06f;
	}
	else if (color_mode == 1)
	{
		/* Nikki's Boyz: Weathered Antique Gold */
		card_pic = "/pics/kpx_autobal_gold.tga";
		top_r = 0.57f; top_g = 0.40f; top_b = 0.08f;
		bot_r = 0.35f; bot_g = 0.24f; bot_b = 0.04f;
		brd_r = 0.10f; brd_g = 0.06f; brd_b = 0.02f;
		div_acc_r = 0.96f; div_acc_g = 0.84f; div_acc_b = 0.46f;
		hdr_col[0]  = 0.99f; hdr_col[1]  = 0.96f; hdr_col[2]  = 0.88f;
		body_col[0] = 0.98f; body_col[1] = 0.95f; body_col[2] = 0.87f;
		team_col[0] = 1.00f; team_col[1] = 0.94f; team_col[2] = 0.56f;
		sh_col[0]   = 0.07f; sh_col[1]   = 0.04f; sh_col[2]   = 0.01f;
	}
	else
	{
		/* Dragons / Crenshaw Mafia: Weathered Crimson Cardstock */
		card_pic = "/pics/kpx_autobal_red.tga";
		top_r = 0.56f; top_g = 0.12f; top_b = 0.10f;
		bot_r = 0.32f; bot_g = 0.06f; bot_b = 0.05f;
		brd_r = 0.09f; brd_g = 0.03f; brd_b = 0.03f;
		div_acc_r = 0.89f; div_acc_g = 0.73f; div_acc_b = 0.38f;
		hdr_col[0]  = 0.99f; hdr_col[1]  = 0.95f; hdr_col[2]  = 0.87f;
		body_col[0] = 0.97f; body_col[1] = 0.93f; body_col[2] = 0.86f;
		team_col[0] = 0.99f; team_col[1] = 0.78f; team_col[2] = 0.28f;
		sh_col[0]   = 0.05f; sh_col[1]   = 0.02f; sh_col[2]   = 0.01f;
	}

	Com_sprintf (body2_team, sizeof(body2_team), "%s.", cl_autobal_banner.team_name_upper);
	Com_sprintf (body2_full, sizeof(body2_full), "%s%s", body2_prefix, body2_team);

	/* Keep header & body font sizes comfortable while giving the card more room around them */
	hdr_scale = 1.36f * u;
	body_scale = 1.05f * u;

	if (re.DrawCharScoreboard)
	{
		w_hdr = CL_KPX_MeasureScoreText (hdr_text, hdr_scale, false, false, false) + (int)(8.0f * hdr_scale);
		w_b1 = CL_KPX_MeasureScoreText (body1_text, body_scale, false, false, false) + (int)(8.0f * body_scale);
		w_b2_pre = CL_KPX_MeasureScoreText (body2_prefix, body_scale, false, false, false);
		w_b2 = CL_KPX_MeasureScoreText (body2_full, body_scale, false, false, false) + (int)(10.0f * body_scale);
	}
	else
	{
		w_hdr = (int)strlen (hdr_text) * 8;
		w_b1 = (int)strlen (body1_text) * 8;
		w_b2_pre = (int)strlen (body2_prefix) * 8;
		w_b2 = (int)strlen (body2_full) * 8;
	}

	text_w = w_b1;
	if (w_b2 > text_w) text_w = w_b2;
	if (text_w < (int)(336.0f * u))
		text_w = (int)(336.0f * u);

	has_card_art = false;
	has_hdr_art = false;
	if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
	{
		re.DrawGetPicSize (&cw, &ch, (char *)card_pic);
		has_card_art = (cw > 0 && ch > 0);
		re.DrawGetPicSize (&hw, &hh, (char *)hdr_pic);
		has_hdr_art = (hw > 0 && hh > 0);
	}
	if (!has_hdr_art && w_hdr > text_w)
		text_w = w_hdr;

	/* Slightly taller, slightly narrower card (556x168 at 1080p) with unchanged font sizes and balanced margins */
	card_h = 168.0f * u;
	card_w = 556.0f * u;
	{
		float min_w = ((float)text_w + 88.0f * u) / (1.0f - (116.0f / 512.0f));
		if (min_w > card_w)
			card_w = min_w;
		if (card_w > vw * 0.86f)
			card_w = vw * 0.86f;
	}

	/* Midway between top (0) and vertical center (vh * 0.5) => vh * 0.25, horizontally centered */
	card_x = floorf ((vw - card_w) * 0.5f + 0.5f);
	card_y = floorf (vh * 0.25f - card_h * 0.5f + slide_y * u + 0.5f);

	/* Emblem well matches baked weathered cardstock recess (x=28..116/512, y=21..107/128) */
	well_x = card_x + card_w * (28.0f / 512.0f);
	well_w = card_w * ((116.0f - 28.0f) / 512.0f);
	well_y = card_y + card_h * (21.0f / 128.0f);
	well_h = card_h * ((107.0f - 21.0f) / 128.0f);

	/* 1. Rivet-free Weathered Alley Notice cardstock (with graceful fallback for stock ref_gl) */
	if (has_card_art)
	{
		re.DrawStretchPicAlpha ((int)card_x, (int)card_y, (int)(card_w + 0.5f), (int)(card_h + 0.5f),
			(char *)card_pic, 0.99f * alpha);
	}
	else
	{
		float bw = (u >= 0.85f) ? 2.0f : 1.0f;
		CL_KPX_DrawRectRGBA (card_x + 4.0f * u, card_y + 5.0f * u, card_w, card_h,
			0.0f, 0.0f, 0.0f, 0.48f * alpha);
		CL_KPX_DrawVertGradRectRGBA (card_x, card_y, card_w, card_h,
			top_r, top_g, top_b, 0.93f * alpha,
			bot_r, bot_g, bot_b, 0.96f * alpha);
		CL_KPX_DrawRectRGBA (card_x + 6.0f * u, card_y + 6.0f * u, card_w - 12.0f * u, bw, brd_r, brd_g, brd_b, 0.90f * alpha);
		CL_KPX_DrawRectRGBA (card_x + 6.0f * u, card_y + card_h - 6.0f * u - bw, card_w - 12.0f * u, bw, brd_r, brd_g, brd_b, 0.90f * alpha);
		CL_KPX_DrawRectRGBA (card_x + 6.0f * u, card_y + 6.0f * u, bw, card_h - 12.0f * u, brd_r, brd_g, brd_b, 0.90f * alpha);
		CL_KPX_DrawRectRGBA (card_x + card_w - 6.0f * u - bw, card_y + 6.0f * u, bw, card_h - 12.0f * u, brd_r, brd_g, brd_b, 0.90f * alpha);
		CL_KPX_DrawVertGradRectRGBA (well_x, well_y, well_w, well_h,
			0.03f, 0.02f, 0.02f, 0.58f * alpha,
			0.01f, 0.01f, 0.01f, 0.68f * alpha);
	}

	/* 2. Aspect-preserved team icon scaled by its opaque artwork bounds and centered H+V in the emblem box */
	icon_pic = (cl_autobal_banner.team == 2) ? "/pics/team2_icon.tga" : "/pics/team1_icon.tga";
	if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
	{
		re.DrawGetPicSize (&pw, &ph, (char *)icon_pic);
		if (pw > 0 && ph > 0)
		{
			float bx0, by0, bx1, by1, art_w, art_h, art_cx, art_cy;
			float max_iw = well_w - 20.0f * u;
			float max_ih = well_h - 22.0f * u;
			float sx, sy, sc;
			int draw_w, draw_h, draw_x, draw_y;

			CL_KPX_GetPicOpaqueBounds (icon_pic, pw, ph, &bx0, &by0, &bx1, &by1);
			art_w = bx1 - bx0;
			art_h = by1 - by0;
			if (art_w < 1.0f) art_w = (float)pw;
			if (art_h < 1.0f) art_h = (float)ph;
			art_cx = (bx0 + bx1) * 0.5f;
			art_cy = (by0 + by1) * 0.5f;

			sx = max_iw / art_w;
			sy = max_ih / art_h;
			sc = (sx < sy) ? sx : sy;

			draw_w = (int)floorf ((float)pw * sc + 0.5f);
			draw_h = (int)floorf ((float)ph * sc + 0.5f);
			draw_x = (int)floorf (well_x + well_w * 0.5f - art_cx * sc + 0.5f);
			draw_y = (int)floorf (well_y + well_h * 0.5f - art_cy * sc + 0.5f);

			re.DrawStretchPicAlpha (draw_x, draw_y, draw_w, draw_h, (char *)icon_pic, 0.98f * alpha);
		}
	}

	/* 3. Radio City Art Deco header, weathered ink+gold divider, and native Kingpin subtext */
	text_x = well_x + well_w + 44.0f * u;
	text_right = card_x + card_w - 48.0f * u;
	y_hdr = card_y + 26.0f * u;

	hdr_draw_h = 45.0f * u;
	hdr_draw_w = hdr_draw_h * 8.0f;		/* 512x64 = 8:1 aspect ratio (unchanged font size) */
	{
		/* Active glyph extent inside 512px header atlas is 436px; fit cleanly to text column */
		float max_active_w = text_right - text_x;
		float active_w = hdr_draw_w * (436.0f / 512.0f);
		if (active_w > max_active_w && max_active_w > 32.0f)
		{
			float sc_h = max_active_w / active_w;
			hdr_draw_w *= sc_h;
			hdr_draw_h *= sc_h;
		}
	}

	if (has_hdr_art)
	{
		re.DrawStretchPicAlpha ((int)(text_x - 2.0f * u + 0.5f), (int)(y_hdr + 0.5f),
			(int)(hdr_draw_w + 0.5f), (int)(hdr_draw_h + 0.5f), (char *)hdr_pic, 0.99f * alpha);
		y_div = y_hdr + hdr_draw_h + 1.0f * u;
	}
	else
	{
		float hdr_h = 22.0f * hdr_scale;
		if (re.DrawCharScoreboard)
		{
			int sh_off = (u >= 0.85f) ? 2 : 1;
			int tx = (int)(text_x + 0.5f);
			CL_KPX_DrawScoreText (tx + sh_off, (int)(y_hdr + 4.0f * u + 0.5f) + sh_off, hdr_text,
				sh_col, hdr_scale, 0.82f * alpha, false, false, false);
			CL_KPX_DrawScoreText (tx, (int)(y_hdr + 4.0f * u + 0.5f), hdr_text,
				hdr_col, hdr_scale, 0.99f * alpha, false, false, false);
		}
		else if (re.DrawCharColor)
		{
			CL_KPX_DrawConText ((int)text_x, (int)(y_hdr + 4.0f * u), hdr_text, (int)strlen (hdr_text),
				8, 0, hdr_col, alpha, false, false);
		}
		y_div = y_hdr + 4.0f * u + hdr_h + 6.0f * u;
	}

	/* Weathered charcoal ink + subtle antique-gold accent divider rule */
	{
		float div_w = text_right - text_x;
		float div_h = (u >= 0.85f) ? 2.0f : 1.0f;
		if (div_w > 8.0f)
		{
			CL_KPX_DrawRectRGBA (text_x, y_div, div_w, div_h,
				0.07f, 0.03f, 0.02f, 0.72f * alpha);
			CL_KPX_DrawRectRGBA (text_x, y_div + div_h, div_w, 1.0f,
				div_acc_r, div_acc_g, div_acc_b, 0.40f * alpha);
		}
	}

	y_b1 = y_div + 11.0f * u;
	y_b2 = y_b1 + 27.0f * u;

	if (re.DrawCharScoreboard)
	{
		int tx = (int)(text_x + 0.5f);
		int iy1 = (int)(y_b1 + 0.5f);
		int iy2 = (int)(y_b2 + 0.5f);
		int team_x = tx + w_b2_pre;
		static const int outline_ofs[9][2] = {
			{-1,-1}, {0,-1}, {1,-1},
			{-1, 0},         {2, 0},
			{-1, 1}, {0, 1}, {1, 1},
			{ 2, 2}
		};
		int k;

		/* Body line 1: "Teams have been auto-balanced." (native Kingpin scoreboard font) */
		CL_KPX_DrawScoreText (tx + 1, iy1 + 1, body1_text,
			sh_col, body_scale, 0.68f * alpha, false, false, false);
		CL_KPX_DrawScoreText (tx, iy1, body1_text,
			body_col, body_scale, 0.97f * alpha, false, false, false);

		/* Body line 2: "You are now on " + chunky dark-outlined bold native Kingpin "{TEAM}." */
		CL_KPX_DrawScoreText (tx + 1, iy2 + 1, body2_prefix,
			sh_col, body_scale, 0.68f * alpha, false, false, false);
		CL_KPX_DrawScoreText (tx, iy2, body2_prefix,
			body_col, body_scale, 0.97f * alpha, false, false, false);

		for (k = 0; k < 9; k++)
		{
			CL_KPX_DrawScoreText (team_x + outline_ofs[k][0], iy2 + outline_ofs[k][1], body2_team,
				out_col, body_scale, 0.78f * alpha, false, false, false);
		}
		CL_KPX_DrawScoreText (team_x, iy2, body2_team,
			team_col, body_scale, 1.00f * alpha, false, false, false);
		CL_KPX_DrawScoreText (team_x + 1, iy2, body2_team,
			team_col, body_scale, 0.88f * alpha, false, false, false);
	}
	else if (re.DrawCharColor)
	{
		int step = 8;
		int tx = (int)(text_x + 0.5f);
		CL_KPX_DrawConText (tx, (int)y_b1, body1_text, (int)strlen (body1_text), step, 0, body_col, alpha, false, false);
		CL_KPX_DrawConText (tx, (int)y_b2, body2_full, (int)strlen (body2_full), step, 0, team_col, alpha, false, false);
	}
}

void CL_KPX_DrawBagmanBanner (void)
{
	CL_KPX_DrawCrashRadar ();
	CL_KPX_DrawCrashRoundCountdown ();
	CL_KPX_DrawBagmanBannerInner ();
	CL_KPX_DrawAutoBalanceBanner ();
}

/* ============================================================================
 * Crash Bomb Lowering Visual (Client-Only, Non-Server Feature)
 * ============================================================================ */

static qboolean CL_KPX_StrContainsI (const char *hay, const char *needle)
{
	size_t	nlen;

	if (!hay || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	while (*hay)
	{
		if (Q_strncasecmp (hay, needle, (int)nlen) == 0)
			return true;
		hay++;
	}
	return false;
}

static qboolean CL_KPX_ParseBombActivationLayout (int *out_stars)
{
	const char	*p;
	int			stars = 0;

	if (!(cl.frame.playerstate.stats[STAT_LAYOUTS] & 1))
		return false;
	p = strstr (cl.layout, "Bomb Activation Status");
	if (!p)
		return false;
	p = strchr (p, '[');
	if (!p)
		return false;
	p++;
	while (*p && *p != ']')
	{
		if (*p == '*')
			stars++;
		p++;
	}
	if (out_stars)
		*out_stars = stars;
	return true;
}

void CL_KPX_ApplyBombLowerView (entity_t *gun, const player_state_t *ps)
{
	const char	*mname = NULL;
	qboolean	is_v_c4 = false;
	float		dt;

	if (!gun || !ps)
		return;

	CL_KPX_EnsureCvars ();
	if (!KP_OptEnabled ("cl_crash_bomb_lower"))
	{
		cl_bomb_lower.prog = 0.0f;
		cl_bomb_lower.last_stars = -1;
		cl_bomb_lower.dir = 0;
		cl_bomb_lower.world_active = false;
		return;
	}

	if (cl_bomb_lower.last_rt <= 0 || cls.realtime < cl_bomb_lower.last_rt)
		dt = 0.0f;
	else
	{
		dt = (float)(cls.realtime - cl_bomb_lower.last_rt) * 0.001f;
		if (dt > 0.1f)
			dt = 0.1f;
	}
	cl_bomb_lower.last_rt = cls.realtime;

	if (cl.configstrings && ps->gunindex > 0 && ps->gunindex < CL_MAX_MODELS ())
	{
		mname = cl.configstrings[CL_CS_MODELS () + ps->gunindex];
		if (mname && CL_KPX_StrContainsI (mname, "v_c4"))
			is_v_c4 = true;
	}

	if (is_v_c4)
	{
		int			stars = 0;
		qboolean	hud_active = CL_KPX_ParseBombActivationLayout (&stars);
		qboolean	in_fire = (ps->gunframe >= 13 && ps->gunframe <= 16) ? true : false;
		qboolean	crouched = (ps->pmove.pm_flags & PMF_DUCKED) ? true : false;
		qboolean	holding_btn = ((in_attack.state & 3) != 0
			|| ((in_activate.state & 3) != 0 && KP_OptEnabled ("crash_easy_bomb"))) ? true : false;

		if (hud_active && in_fire)
		{
			if (cl_bomb_lower.last_stars >= 0 && stars > cl_bomb_lower.last_stars)
				cl_bomb_lower.dir = 1;
			else if (cl_bomb_lower.last_stars >= 0 && stars < cl_bomb_lower.last_stars)
				cl_bomb_lower.dir = -1;
			else
				cl_bomb_lower.dir = holding_btn ? 1 : -1;

			/* 4.0s plant duration -> 0.25/sec both lowering and raising */
			cl_bomb_lower.prog += (float)cl_bomb_lower.dir * (dt * 0.25f);

			if (cl_bomb_lower.last_stars != stars)
			{
				float	notch_min = (float)(stars / 3) * (5.0f / 40.0f);
				float	notch_max = notch_min + (5.0f / 40.0f);
				if (cl_bomb_lower.dir > 0 && cl_bomb_lower.prog < notch_min)
					cl_bomb_lower.prog = notch_min;
				else if (cl_bomb_lower.dir < 0 && cl_bomb_lower.prog > notch_max)
					cl_bomb_lower.prog = notch_max;
			}
			if (cl_bomb_lower.prog < 0.0f)
				cl_bomb_lower.prog = 0.0f;
			else if (cl_bomb_lower.prog > 1.0f)
				cl_bomb_lower.prog = 1.0f;
			cl_bomb_lower.last_stars = stars;
		}
		else if (in_fire && crouched && holding_btn)
		{
			cl_bomb_lower.dir = 1;
			cl_bomb_lower.prog += dt * 0.25f;
			if (cl_bomb_lower.prog > 1.0f)
				cl_bomb_lower.prog = 1.0f;
		}
		else
		{
			cl_bomb_lower.prog = 0.0f;
			cl_bomb_lower.last_stars = -1;
			cl_bomb_lower.dir = 0;
		}

		if (cl_bomb_lower.prog > 0.0f)
		{
			vec3_t	start, end;
			trace_t	tr;
			float	floor_dist, max_drop, lower_z;

			/* Keep the 21-frame stock Crash bomb in Deploy1 pose (frame 13) so it stays on-screen
			 * while smoothly lowering toward the floor and raising back up on retract instead of
			 * plunging off-screen in 0.3s on frames 14..16. */
			gun->frame = 13;
			gun->oldframe = 13;
			gun->backlerp = 0.0f;

			VectorCopy (cl.predicted_origin, start);
			VectorCopy (start, end);
			end[2] -= 512.0f;
			tr = CM_BoxTrace (start, end, vec3_origin, vec3_origin, 0, MASK_SOLID);
			floor_dist = start[2] - tr.endpos[2];
			if (floor_dist < 0.0f)
				floor_dist = 0.0f;
			max_drop = 0.50f * floor_dist;
			if (max_drop > 14.0f)
				max_drop = 14.0f;

			lower_z = cl_bomb_lower.prog * max_drop;
			gun->origin[2] -= lower_z;
			gun->oldorigin[2] = gun->origin[2];
		}
	}
	else
	{
		if (cl_bomb_lower.prog >= 0.70f)
		{
			cl_bomb_lower.planted_rt = cls.realtime;
			cl_bomb_lower.planted_frac = cl_bomb_lower.prog;
			VectorCopy (cl.predicted_origin, cl_bomb_lower.planted_org);
		}
		cl_bomb_lower.prog = 0.0f;
		cl_bomb_lower.last_stars = -1;
		cl_bomb_lower.dir = 0;
	}
}

void CL_KPX_ApplyBombLowerWorld (const entity_state_t *s1, entity_t *ent)
{
	const char	*mname;
	vec3_t		start, end, bmins, bmaxs;
	trace_t		tr;
	float		rest_z, fall_dist;

	if (!s1 || !ent || !cl.configstrings)
		return;
	if (!KP_OptEnabled ("cl_crash_bomb_lower"))
		return;
	if (s1->modelindex <= 0 || s1->modelindex >= CL_MAX_MODELS ())
		return;

	mname = cl.configstrings[CL_CS_MODELS () + s1->modelindex];
	if (!mname || !CL_KPX_StrContainsI (mname, "world_c4"))
		return;

	if (cl_bomb_lower.world_entnum == s1->number && cls.realtime - cl_bomb_lower.world_last_seen_rt > 2000)
	{
		cl_bomb_lower.world_entnum = 0;
		cl_bomb_lower.world_active = false;
	}
	cl_bomb_lower.world_last_seen_rt = cls.realtime;

	if (s1->number != cl_bomb_lower.world_entnum)
	{
		VectorCopy (ent->origin, start);
		VectorCopy (start, end);
		end[2] -= 512.0f;
		VectorSet (bmins, -15.0f, -15.0f, -15.0f);
		VectorSet (bmaxs,  15.0f,  15.0f,  15.0f);
		tr = CM_BoxTrace (start, end, bmins, bmaxs, 0, MASK_SOLID);
		rest_z = tr.endpos[2];
		fall_dist = start[2] - rest_z;

		cl_bomb_lower.world_entnum = s1->number;
		if (fall_dist > 1.5f)
		{
			cl_bomb_lower.world_start_rt = cls.realtime;
			cl_bomb_lower.world_spawn_z = start[2];
			cl_bomb_lower.world_rest_z = rest_z;
			cl_bomb_lower.world_lowered_z = start[2] - 0.50f * fall_dist;
			cl_bomb_lower.world_active = true;
		}
		else
		{
			cl_bomb_lower.world_active = false;
		}
	}

	if (cl_bomb_lower.world_active && s1->number == cl_bomb_lower.world_entnum)
	{
		float t = (float)(cls.realtime - cl_bomb_lower.world_start_rt) * 0.001f;
		float sim_z;

		if (t < 0.0f)
			t = 0.0f;
		sim_z = cl_bomb_lower.world_lowered_z - 0.5f * 800.0f * t * t;
		if (sim_z <= cl_bomb_lower.world_rest_z || t > 1.5f)
		{
			cl_bomb_lower.world_active = false;
		}
		else
		{
			if (sim_z > ent->origin[2])
				sim_z = ent->origin[2];
			ent->origin[2] = sim_z;
			ent->oldorigin[2] = sim_z;
		}
	}
}

/* ============================================================================
 * Team Color-Coding for Server Notifications (cl_server_feed) & Bot Robot Icon
 * ============================================================================ */

static void CL_KPX_CleanServerLine (const char *src, char *dst, size_t dst_sz)
{
	size_t				n = 0;
	const unsigned char	*p = (const unsigned char *)src;

	if (!dst || dst_sz == 0)
		return;
	dst[0] = 0;
	if (!src)
		return;

	while (*p && ((*p & 0x7f) <= ' '))
		p++;

	while (*p && n + 1 < dst_sz)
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

static const char *CL_KPX_FindSubstrCI (const char *hay, const char *needle)
{
	size_t	nlen;

	if (!hay || !needle || !needle[0])
		return NULL;
	nlen = strlen (needle);
	while (*hay)
	{
		if (Q_strncasecmp (hay, needle, (int)nlen) == 0)
			return hay;
		hay++;
	}
	return NULL;
}

static qboolean CL_KPX_StartsWithCI (const char *s, const char *prefix)
{
	size_t	n;

	if (!s || !prefix || !prefix[0])
		return false;
	n = strlen (prefix);
	return (Q_strncasecmp (s, prefix, (int)n) == 0) ? true : false;
}

static qboolean CL_KPX_StartsWithWordCI (const char *s, const char *word)
{
	size_t	n;

	if (!s || !word || !word[0])
		return false;
	n = strlen (word);
	if (Q_strncasecmp (s, word, (int)n) != 0)
		return false;
	return (!s[n] || !isalnum ((unsigned char)s[n])) ? true : false;
}

static qboolean CL_KPX_ContainsWordCI (const char *hay, const char *needle)
{
	size_t		nlen;
	const char	*p = hay;

	if (!hay || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	while (*p)
	{
		if (Q_strncasecmp (p, needle, (int)nlen) == 0)
		{
			qboolean ok_before = (p == hay || !isalnum ((unsigned char)*(p - 1))) ? true : false;
			qboolean ok_after = (!p[nlen] || !isalnum ((unsigned char)p[nlen])) ? true : false;
			if (ok_before && ok_after)
				return true;
		}
		p++;
	}
	return false;
}

static qboolean CL_KPX_GetTeamplayContext (qboolean *out_is_crash,
	char *t1_out, size_t t1_sz, char *t2_out, size_t t2_sz)
{
	const char	*sb = NULL;
	const char	*gvar = Cvar_VariableString ("game");
	qboolean	has_teams_sb = false;
	qboolean	is_crash = false;

	if (t1_out && t1_sz) t1_out[0] = 0;
	if (t2_out && t2_sz) t2_out[0] = 0;

	if (Q_strncasecmp (cl.gamedir, "crash", 5) == 0
		|| (gvar && Q_strncasecmp (gvar, "crash", 5) == 0)
		|| CL_KPX_CrashLocalTeamBit () != 0)
	{
		is_crash = true;
	}

	if (cl.configstrings)
	{
		sb = cl.configstrings[CS_STATUSBAR];
		if (sb && strstr (sb, "teams "))
			has_teams_sb = true;
	}

	if (has_teams_sb)
	{
		CL_KPX_ParseTeamNamesFromStatusbar (t1_out, t1_sz, t2_out, t2_sz);
		if (CL_KPX_StrContainsI (t1_out, "crash") || CL_KPX_StrContainsI (t2_out, "mafia"))
			is_crash = true;
	}
	else if (is_crash)
	{
		CL_KPX_CopyStr (t1_out, "Crash Squad", t1_sz);
		CL_KPX_CopyStr (t2_out, "Crenshaw Mafia", t2_sz);
	}
	else if (Com_ServerState () && Cvar_VariableValue ("teamplay") != 0.0f)
	{
		CL_KPX_CopyStr (t1_out, "Dragons", t1_sz);
		CL_KPX_CopyStr (t2_out, "Nikki's Boyz", t2_sz);
	}
	else
	{
		if (out_is_crash)
			*out_is_crash = false;
		return false;
	}

	if (out_is_crash)
		*out_is_crash = is_crash;
	return true;
}

static int CL_KPX_TeamToColor (int team, qboolean is_crash)
{
	if (team == 1)
		return is_crash ? KPX_TEAMCOLOR_BLUE : KPX_TEAMCOLOR_RED;
	if (team == 2)
		return is_crash ? KPX_TEAMCOLOR_RED : KPX_TEAMCOLOR_YELLOW;
	return KPX_TEAMCOLOR_NONE;
}

int CL_KPX_TeamFromSkinString (const char *skin_cs)
{
	const char	*p, *slash;
	const char	*body, *legs;

	if (!skin_cs || !skin_cs[0])
		return 0;
	p = strchr (skin_cs, '\\');
	if (!p)
		return 0;
	slash = strchr (p + 1, '/');
	if (!slash || strlen (slash) < 12)
		return 0;

	/* Format after '/': "HHH BBB LLL[ extras]" (head=1..3, body=5..7, legs=9..11) */
	body = slash + 5;
	legs = slash + 9;

	/* Team 1 (Dragons / Crash Squad): legs 056..058, body 056..058 / 091 */
	if (legs[0] == '0' && legs[1] == '5' && legs[2] >= '6' && legs[2] <= '8')
		return 1;
	/* Team 2 (Nikki's Boyz / Crenshaw Mafia): legs 030..033, body 030..032 / 035 */
	if (legs[0] == '0' && legs[1] == '3' && legs[2] >= '0' && legs[2] <= '3')
		return 2;
	if (body[0] == '0' && body[1] == '5' && body[2] >= '6' && body[2] <= '8')
		return 1;
	if (body[0] == '0' && body[1] == '9' && body[2] == '1')
		return 1;
	if (body[0] == '0' && body[1] == '3' && (body[2] == '0' || body[2] == '1' || body[2] == '2' || body[2] == '5'))
		return 2;

	/* Crash non-colliding team skins: Crash Squad (Team 1) = csq; Crenshaw Mafia (Team 2) = cmf */
	if (Q_strncasecmp (legs, "csq", 3) == 0 || Q_strncasecmp (body, "csq", 3) == 0)
		return 1;
	if (Q_strncasecmp (legs, "cmf", 3) == 0 || Q_strncasecmp (body, "cmf", 3) == 0)
		return 2;

	/* Xmas Bagman (Xmas 1.63): Santas (Team 1) use snt/fxm/slh; Elves (Team 2) use elf/elt */
	if (Q_strncasecmp (legs, "snt", 3) == 0 || Q_strncasecmp (legs, "fxm", 3) == 0 || Q_strncasecmp (legs, "slh", 3) == 0)
		return 1;
	if (Q_strncasecmp (legs, "elf", 3) == 0 || Q_strncasecmp (legs, "elt", 3) == 0)
		return 2;
	if (Q_strncasecmp (body, "snt", 3) == 0 || Q_strncasecmp (body, "fxm", 3) == 0 || Q_strncasecmp (body, "slh", 3) == 0)
		return 1;
	if (Q_strncasecmp (body, "elf", 3) == 0 || Q_strncasecmp (body, "elt", 3) == 0)
		return 2;
	return 0;
}

qboolean CL_KPX_IsBotPlayerName (const char *name)
{
	return CL_BotIsPlayerName (name) ? true : false;
}

static void CL_KPX_UpsertClientCache (const char *name, int team_live, int team_skin, qboolean clear_live)
{
	int						i;
	cl_kpx_client_entry_t	*e;

	if (!name || !name[0])
		return;

	for (i = 0; i < cl_kpx_client_count; i++)
	{
		if (Q_stricmp (cl_kpx_clients[i].name, (char *)name) == 0)
		{
			e = &cl_kpx_clients[i];
			if (clear_live)
				e->team_live = 0;
			else if (team_live == 1 || team_live == 2)
				e->team_live = team_live;
			else if (e->team_skin != 0 && (team_skin == 1 || team_skin == 2) && e->team_skin != team_skin)
				e->team_live = 0;
			if (team_skin == 1 || team_skin == 2)
				e->team_skin = team_skin;
			e->is_bot = CL_KPX_IsBotPlayerName (e->name) ? 1 : 0;
			return;
		}
	}

	if (cl_kpx_client_count < KPX_CLIENT_CACHE_MAX)
	{
		e = &cl_kpx_clients[cl_kpx_client_count++];
	}
	else
	{
		memmove (&cl_kpx_clients[0], &cl_kpx_clients[1], sizeof(cl_kpx_clients[0]) * (KPX_CLIENT_CACHE_MAX - 1));
		e = &cl_kpx_clients[KPX_CLIENT_CACHE_MAX - 1];
	}

	memset (e, 0, sizeof(*e));
	CL_KPX_CopyStr (e->name, name, sizeof(e->name));
	e->team_live = (team_live == 1 || team_live == 2) ? team_live : 0;
	e->team_skin = (team_skin == 1 || team_skin == 2) ? team_skin : 0;
	e->is_bot = CL_KPX_IsBotPlayerName (e->name) ? 1 : 0;
}

void CL_KPX_RefreshClientCache (void)
{
	int			i, max_c, cs_ps, max_e;
	qboolean	is_crash = false;
	qboolean	has_mmod_team_stats = false;
	const char	*my_name;

	if (cl_kpx_client_scan_frame == cls.framecount)
		return;
	cl_kpx_client_scan_frame = cls.framecount;

	if (cl.configstrings)
	{
		const char *sb = cl.configstrings[CS_STATUSBAR];
		if (sb && (strstr (sb, "mmod/team1") || strstr (sb, "/pics/team1.tga") || strstr (sb, "pics/team1.tga")))
			has_mmod_team_stats = true;
	}
	CL_KPX_GetTeamplayContext (&is_crash, NULL, 0, NULL, 0);

	max_c = CL_MAX_CLIENTS ();
	if (max_c > KPX_DEFAULT_MAX_CLIENTS)
		max_c = KPX_DEFAULT_MAX_CLIENTS;
	cs_ps = CL_CS_PLAYERSKINS ();
	max_e = CL_MAX_EDICTS ();

	for (i = 0; i < max_c; i++)
	{
		const char	*cs = (cl.configstrings) ? cl.configstrings[cs_ps + i] : NULL;
		const char	*slash;
		char		pname[MAX_QPATH];
		int			team_live = 0;
		int			team_skin = 0;

		pname[0] = 0;
		if (cs && cs[0])
		{
			slash = strchr (cs, '\\');
			if (slash && slash > cs)
			{
				size_t n = (size_t)(slash - cs);
				if (n >= sizeof(pname))
					n = sizeof(pname) - 1;
				memcpy (pname, cs, n);
				pname[n] = 0;
			}
			else
			{
				CL_KPX_CopyStr (pname, cs, sizeof(pname));
			}
			team_skin = CL_KPX_TeamFromSkinString (cs);
		}
		else if (cl.clientinfo && cl.clientinfo[i].name[0])
		{
			CL_KPX_CopyStr (pname, cl.clientinfo[i].name, sizeof(pname));
		}

		if (!pname[0])
			continue;

		if (i == cl.playernum)
		{
			if (is_crash && !(cl_cradar.valid && (cl_cradar.flags & CL_CRADAR_FLAG_SPECTATOR)))
			{
				int cbit = CL_KPX_CrashLocalTeamBit ();
				if (cbit == RF2_TEAM1) team_live = 1;
				else if (cbit == RF2_TEAM2) team_live = 2;
			}
			if (!team_live && has_mmod_team_stats && cl.frame.valid)
			{
				if (cl.frame.playerstate.stats[24])
					team_live = 1;
				else if (cl.frame.playerstate.stats[25])
					team_live = 2;
			}
		}

		if (!team_live && cl_entities && (i + 1) < max_e)
		{
			int rf2 = cl_entities[i + 1].current.renderfx2 & (RF2_TEAM1 | RF2_TEAM2);
			if (cl_entities[i + 1].serverframe == cl.frame.serverframe)
			{
				if (rf2 == RF2_TEAM1) team_live = 1;
				else if (rf2 == RF2_TEAM2) team_live = 2;
			}
			else if (cl_entities[i + 1].serverframe > 0 && team_skin == 0)
			{
				if (rf2 == RF2_TEAM1) team_live = 1;
				else if (rf2 == RF2_TEAM2) team_live = 2;
			}
		}

		CL_KPX_UpsertClientCache (pname, team_live, team_skin, false);
	}

	my_name = Cvar_VariableString ("name");
	if (my_name && CL_KPX_IsBotPlayerName (my_name))
		CL_KPX_UpsertClientCache (my_name, 0, 0, false);

	if (cl_bm_winner_state.valid && CL_KPX_IsBotPlayerName (cl_bm_winner_state.mvp_name))
		CL_KPX_UpsertClientCache (cl_bm_winner_state.mvp_name, cl_bm_winner_state.mvp_team, 0, false);
}

static int CL_KPX_MatchTeamNameInSubstr (const char *sub, qboolean is_crash, const char *t1, const char *t2)
{
	qboolean	m1 = false, m2 = false;

	if (!sub || !sub[0])
		return 0;

	if (t1 && t1[0] && CL_KPX_ContainsWordCI (sub, t1))
		m1 = true;
	if (t2 && t2[0] && CL_KPX_ContainsWordCI (sub, t2))
		m2 = true;

	if (!is_crash)
	{
		if (CL_KPX_ContainsWordCI (sub, "Dragons") || CL_KPX_ContainsWordCI (sub, "Santas"))
			m1 = true;
		if (CL_KPX_ContainsWordCI (sub, "Nikki's Boyz")
			|| CL_KPX_ContainsWordCI (sub, "Nikki's")
			|| CL_KPX_ContainsWordCI (sub, "Nikki")
			|| CL_KPX_ContainsWordCI (sub, "Elves"))
			m2 = true;
	}
	else
	{
		if (CL_KPX_ContainsWordCI (sub, "Crash Squad") || CL_KPX_ContainsWordCI (sub, "Crash"))
			m1 = true;
		if (CL_KPX_ContainsWordCI (sub, "Crenshaw Mafia") || CL_KPX_ContainsWordCI (sub, "Mafia"))
			m2 = true;
	}

	if (m1 && !m2)
		return 1;
	if (m2 && !m1)
		return 2;
	return 0;
}

static int CL_KPX_FindPlayerTeamExact (const char *pname, qboolean allow_skin_fallback)
{
	int	i;

	if (!pname || !pname[0])
		return 0;
	for (i = 0; i < cl_kpx_client_count; i++)
	{
		if (Q_stricmp (cl_kpx_clients[i].name, (char *)pname) == 0)
		{
			if (cl_kpx_clients[i].team_live)
				return cl_kpx_clients[i].team_live;
			if (allow_skin_fallback && cl_kpx_clients[i].team_skin)
				return cl_kpx_clients[i].team_skin;
			return 0;
		}
	}
	return 0;
}

static int CL_KPX_FindPlayerTeamAtStart (const char *clean, qboolean allow_skin_fallback)
{
	int	i;
	int	best_len = 0;
	int	best_team = 0;

	if (!clean || !clean[0])
		return 0;

	for (i = 0; i < cl_kpx_client_count; i++)
	{
		const cl_kpx_client_entry_t *e = &cl_kpx_clients[i];
		int nlen = (int)strlen (e->name);
		int team = e->team_live ? e->team_live : (allow_skin_fallback ? e->team_skin : 0);

		if (nlen <= best_len || team == 0)
			continue;
		if (Q_strncasecmp (clean, e->name, nlen) == 0)
		{
			char next = clean[nlen];
			if (next == '\0' || next == ' ' || next == '\'' || next == ':'
				|| next == '!' || next == '.' || next == ',')
			{
				best_len = nlen;
				best_team = team;
			}
		}
	}
	return best_team;
}

int CL_KPX_LocalPlayerTeam (qboolean allow_skin_fallback)
{
	if (cl.playernum < 0 || cl.playernum >= CL_MAX_CLIENTS ())
		return 0;
	if (cl.clientinfo && cl.clientinfo[cl.playernum].name[0])
	{
		int t = CL_KPX_FindPlayerTeamExact (cl.clientinfo[cl.playernum].name, allow_skin_fallback);
		if (t)
			return t;
	}
	if (cl.configstrings)
	{
		const char *cs = cl.configstrings[CL_CS_PLAYERSKINS () + cl.playernum];
		if (cs && cs[0])
		{
			int t = CL_KPX_TeamFromSkinString (cs);
			if (t && allow_skin_fallback)
				return t;
		}
	}
	return 0;
}

qboolean CL_KPX_IsTeamStatusMessage (const char *msg)
{
	char		clean[512];
	char		t1[64], t2[64];
	qboolean	is_crash = false;
	const char	*p;

	if (!msg || !msg[0])
		return false;
	CL_KPX_CleanServerLine (msg, clean, sizeof(clean));
	if (!clean[0])
		return false;
	if (!CL_KPX_GetTeamplayContext (&is_crash, t1, sizeof(t1), t2, sizeof(t2)))
		return false;

	p = CL_KPX_FindSubstrCI (clean, " left ");
	if (p && CL_KPX_MatchTeamNameInSubstr (p + 6, is_crash, t1, t2) != 0)
		return true;
	p = CL_KPX_FindSubstrCI (clean, " joined ");
	if (p && CL_KPX_MatchTeamNameInSubstr (p + 8, is_crash, t1, t2) != 0)
		return true;
	return false;
}

void CL_KPX_ObserveServerLine (const char *line)
{
	char		clean[512];
	char		t1[64], t2[64];
	qboolean	is_crash = false;
	const char	*p;

	if (!line || !line[0])
		return;
	CL_KPX_CleanServerLine (line, clean, sizeof(clean));
	if (!clean[0])
		return;

	/* Crash round-state hints: instant countdown teardown on "RADIO: Let's go",
	 * and round-over tracking so last-alive glow clears immediately when round ends. */
	if (CL_KPX_IsCrashMode ())
	{
		if (CL_KPX_FindSubstrCI (clean, "RADIO: Let's go"))
		{
			if (cl_crash_hold.active && cl_crash_hold.go_armed && !cl_crash_roundover)
				cl_crash_hold.go_start_rt = cls.realtime;
			cl_crash_hold.active = false;
			cl_crash_hold.from_wire = false;
			cl_crash_hold.go_armed = false;
			cl_crash_roundover = false;
		}
		else if (CL_KPX_FindSubstrCI (clean, "Wins Round")
			|| CL_KPX_FindSubstrCI (clean, "There is a Tie!"))
		{
			cl_crash_hold.active = false;
			cl_crash_hold.from_wire = false;
			cl_crash_hold.go_armed = false;
			cl_crash_hold.go_start_rt = 0;
			cl_crash_roundover = true;
		}
		else if (CL_KPX_FindSubstrCI (clean, "Starting Round")
			|| CL_KPX_FindSubstrCI (clean, "PREMATCH mode"))
		{
			cl_crash_roundover = false;
		}
	}

	/* Track name changes even outside teamplay so bot cache stays fresh */
	p = CL_KPX_FindSubstrCI (clean, " changed name to ");
	if (p && p > clean)
	{
		char	old_name[MAX_QPATH], new_name[MAX_QPATH];
		size_t	olen = (size_t)(p - clean);
		int		prev_team;

		if (olen >= sizeof(old_name))
			olen = sizeof(old_name) - 1;
		memcpy (old_name, clean, olen);
		old_name[olen] = 0;
		CL_KPX_CopyStr (new_name, p + 17, sizeof(new_name));
		CL_KPX_TrimSpaces (old_name);
		CL_KPX_TrimSpaces (new_name);
		prev_team = CL_KPX_FindPlayerTeamExact (old_name, false);
		if (new_name[0])
			CL_KPX_UpsertClientCache (new_name, prev_team, 0, false);
		return;
	}

	if (!CL_KPX_GetTeamplayContext (&is_crash, t1, sizeof(t1), t2, sizeof(t2)))
		return;

	p = CL_KPX_FindSubstrCI (clean, "Auto-balance: moved ");
	if (p)
	{
		const char *name_start = p + 20;
		const char *to_pos = NULL;
		const char *scan = name_start;
		while ((scan = CL_KPX_FindSubstrCI (scan, " to ")) != NULL)
		{
			to_pos = scan;
			scan += 4;
		}
		if (to_pos && to_pos > name_start)
		{
			int team = CL_KPX_MatchTeamNameInSubstr (to_pos + 4, is_crash, t1, t2);
			if (team == 1 || team == 2)
			{
				char	pname[MAX_QPATH];
				size_t	plen = (size_t)(to_pos - name_start);
				if (plen >= sizeof(pname))
					plen = sizeof(pname) - 1;
				memcpy (pname, name_start, plen);
				pname[plen] = 0;
				CL_KPX_TrimSpaces (pname);
				if (pname[0])
					CL_KPX_UpsertClientCache (pname, team, 0, false);
			}
			return;
		}
	}

	p = CL_KPX_FindSubstrCI (clean, " joined ");
	if (p && p > clean)
	{
		int team = CL_KPX_MatchTeamNameInSubstr (p + 8, is_crash, t1, t2);
		if (team == 1 || team == 2)
		{
			char	pname[MAX_QPATH];
			size_t	plen = (size_t)(p - clean);
			if (plen >= sizeof(pname))
				plen = sizeof(pname) - 1;
			memcpy (pname, clean, plen);
			pname[plen] = 0;
			CL_KPX_TrimSpaces (pname);
			if (pname[0])
				CL_KPX_UpsertClientCache (pname, team, 0, false);
		}
		return;
	}

	p = CL_KPX_FindSubstrCI (clean, " left ");
	if (p && p > clean && CL_KPX_MatchTeamNameInSubstr (p + 6, is_crash, t1, t2) != 0)
	{
		char	pname[MAX_QPATH];
		size_t	plen = (size_t)(p - clean);
		if (plen >= sizeof(pname))
			plen = sizeof(pname) - 1;
		memcpy (pname, clean, plen);
		pname[plen] = 0;
		CL_KPX_TrimSpaces (pname);
		if (pname[0])
			CL_KPX_UpsertClientCache (pname, 0, 0, true);
		return;
	}

	p = CL_KPX_FindSubstrCI (clean, " became a spectator");
	if (p && p > clean)
	{
		char	pname[MAX_QPATH];
		size_t	plen = (size_t)(p - clean);
		if (plen >= sizeof(pname))
			plen = sizeof(pname) - 1;
		memcpy (pname, clean, plen);
		pname[plen] = 0;
		CL_KPX_TrimSpaces (pname);
		if (pname[0])
			CL_KPX_UpsertClientCache (pname, 0, 0, true);
		return;
	}

	/* Local Bagman deposit centerprint fallback for 3rd-party / Joybots servers that only emit bprintf */
	if (CL_KPX_IsBagmanActive () && (cls.realtime - cl_last_deposit_cp_rt > 350 || cl_last_deposit_cp_rt == 0))
	{
		p = CL_KPX_FindSubstrCI (clean, " deposited $");
		if (p && p > clean)
		{
			char	actor[MAX_QPATH];
			char	local_name[MAX_QPATH];
			size_t	alen = (size_t)(p - clean);
			int		amt = atoi (p + 12);
			int		lteam = CL_KPX_LocalPlayerTeam (true);

			if (amt > 0 && (lteam == 1 || lteam == 2))
			{
				const char *ci_name = NULL;
				if (cl.playernum >= 0 && cl.playernum < MAX_CLIENTS)
					ci_name = cl.clientinfo[cl.playernum].name;
				if (!ci_name || !ci_name[0])
					ci_name = Cvar_VariableString ("name");

				if (alen >= sizeof(actor))
					alen = sizeof(actor) - 1;
				memcpy (actor, clean, alen);
				actor[alen] = 0;
				CL_KPX_TrimSpaces (actor);

				CL_KPX_CopyStr (local_name, ci_name ? ci_name : "", sizeof(local_name));
				CL_KPX_TrimSpaces (local_name);

				if (local_name[0] && !Q_stricmp (actor, local_name))
				{
					char msg[128];
					Com_sprintf (msg, sizeof(msg), "You deposited $%i", amt);
					cl_center_deposit_team = lteam;
					SCR_CenterPrint (msg);
				}
			}
		}
	}
}

static int CL_KPX_TeamColorForIndex (int team, qboolean is_crash)
{
	if (team == 1)
		return is_crash ? KPX_TEAMCOLOR_BLUE : KPX_TEAMCOLOR_RED;
	if (team == 2)
		return is_crash ? KPX_TEAMCOLOR_RED : KPX_TEAMCOLOR_YELLOW;
	return KPX_TEAMCOLOR_NONE;
}

void CL_KPX_OnCenterPrint (const char *str)
{
	if (!str || !str[0])
	{
		cl_center_deposit_team = 0;
		return;
	}
	if (CL_KPX_FindSubstrCI (str, "You deposited $") != NULL)
	{
		cl_last_deposit_cp_rt = cls.realtime;
		if (strchr (str, '\n') == NULL)
		{
			int lteam = CL_KPX_LocalPlayerTeam (true);
			if (lteam == 1 || lteam == 2)
				cl_center_deposit_team = lteam;
		}
		else
		{
			cl_center_deposit_team = 0;
		}
	}
	else
	{
		cl_center_deposit_team = 0;
	}
}

void CL_KPX_FormatCenterPrint (const char *raw, char *out_buf, size_t out_sz, int *out_team_color)
{
	char		t1[64], t2[64];
	qboolean	is_crash = false;
	int			tcol = KPX_TEAMCOLOR_NONE;

	if (out_team_color)
		*out_team_color = KPX_TEAMCOLOR_NONE;
	if (!out_buf || out_sz == 0)
		return;
	out_buf[0] = 0;
	if (!raw || !raw[0])
		return;

	CL_KPX_CopyStr (out_buf, raw, out_sz);

	/* Suppress duplicate legacy "Auto-balanced to ..." centerprint line while KPX banner is showing */
	if (cl_autobal_banner.active && Q_strncasecmp (out_buf, "Auto-balanced to ", 17) == 0)
	{
		const char *nl = strchr (out_buf, '\n');
		if (nl && nl[1])
			memmove (out_buf, nl + 1, strlen (nl + 1) + 1);
		else
		{
			out_buf[0] = 0;
			return;
		}
	}

	if (KP_OptEnabled ("cl_server_feed")
		&& CL_KPX_GetTeamplayContext (&is_crash, t1, sizeof(t1), t2, sizeof(t2)))
	{
		/* Append live "<TeamName>: $<total>" on single-line Bagman deposit centerprints */
		if (!is_crash && CL_KPX_IsBagmanActive ()
			&& CL_KPX_FindSubstrCI (out_buf, "You deposited $") != NULL
			&& strchr (out_buf, '\n') == NULL)
		{
			int team = cl_center_deposit_team;
			if (team != 1 && team != 2)
				team = CL_KPX_LocalPlayerTeam (true);
			if (team == 1 || team == 2)
			{
				const char	*tname = (team == 1) ? t1 : t2;
				int			score = (team == 1)
					? cl.frame.playerstate.stats[STAT_TEAM1_SCORE]
					: cl.frame.playerstate.stats[STAT_TEAM2_SCORE];
				char		cash_str[32];
				size_t		cur_len = strlen (out_buf);

				if (!tname || !tname[0])
					tname = (team == 1) ? "Dragons" : "Nikki's Boyz";
				CL_KPX_FormatDollars (score, cash_str, sizeof(cash_str));
				if (cur_len + 48 < out_sz)
					Com_sprintf (out_buf + cur_len, (int)(out_sz - cur_len), "\n%s: $%s", tname, cash_str);
				tcol = CL_KPX_TeamColorForIndex (team, false);
			}
		}

		/* Color team-related centerprints (deposits, steals, team totals) in team color */
		if (tcol == KPX_TEAMCOLOR_NONE)
		{
			if (CL_KPX_FindSubstrCI (out_buf, "You deposited") != NULL
				|| CL_KPX_FindSubstrCI (out_buf, "You stole") != NULL
				|| CL_KPX_FindSubstrCI (out_buf, "You returned") != NULL)
			{
				int lteam = CL_KPX_LocalPlayerTeam (true);
				if (lteam == 1 || lteam == 2)
					tcol = CL_KPX_TeamColorForIndex (lteam, is_crash);
			}
		}
		if (tcol == KPX_TEAMCOLOR_NONE)
		{
			int mteam = CL_KPX_MatchTeamNameInSubstr (out_buf, is_crash, t1, t2);
			if (mteam == 1 || mteam == 2)
				tcol = CL_KPX_TeamColorForIndex (mteam, is_crash);
		}
	}

	if (out_team_color)
		*out_team_color = tcol;
}

int CL_KPX_ClassifyServerLineTeam (const char *line)
{
	char		clean[512];
	char		t1[64], t2[64];
	qboolean	is_crash = false;
	const char	*p;
	int			team = 0;

	if (!line || !line[0])
		return KPX_TEAMCOLOR_NONE;

	CL_KPX_CleanServerLine (line, clean, sizeof(clean));
	if (!clean[0])
		return KPX_TEAMCOLOR_NONE;

	if (!CL_KPX_GetTeamplayContext (&is_crash, t1, sizeof(t1), t2, sizeof(t2)))
		return KPX_TEAMCOLOR_NONE;

	/* Refresh live client & team cache before matching */
	CL_KPX_RefreshClientCache ();

	/* 1. Bagman teammate cash transfers ("Gave $N to <mate>" / "Received $N from <mate>") */
	if (CL_KPX_StartsWithCI (clean, "Gave $") || CL_KPX_StartsWithCI (clean, "Received $"))
	{
		team = CL_KPX_LocalPlayerTeam (true);
		if (!team)
		{
			p = CL_KPX_FindSubstrCI (clean, " to ");
			if (!p)
				p = CL_KPX_FindSubstrCI (clean, " from ");
			if (p)
			{
				const char *mname = (p[1] == 't') ? (p + 4) : (p + 6);
				team = CL_KPX_FindPlayerTeamExact (mname, true);
			}
		}
		return CL_KPX_TeamToColor (team, is_crash);
	}

	/* 2. Guaranteed-neutral system, vote, meta, tie, and personal pickup messages */
	if (CL_KPX_StartsWithCI (clean, "[KPX]")
		|| CL_KPX_StartsWithWordCI (clean, "Vote")
		|| CL_KPX_StartsWithWordCI (clean, "Server")
		|| CL_KPX_StartsWithWordCI (clean, "Match")
		|| CL_KPX_StartsWithWordCI (clean, "Warmup")
		|| CL_KPX_StartsWithWordCI (clean, "PREMATCH")
		|| CL_KPX_StartsWithWordCI (clean, "COUNTDOWN")
		|| CL_KPX_StartsWithWordCI (clean, "Restarting")
		|| CL_KPX_StartsWithWordCI (clean, "Resetting")
		|| CL_KPX_StartsWithWordCI (clean, "Timelimit")
		|| CL_KPX_StartsWithCI (clean, "Map Timelimit")
		|| CL_KPX_StartsWithWordCI (clean, "Cashlimit")
		|| CL_KPX_StartsWithWordCI (clean, "Fraglimit")
		|| CL_KPX_StartsWithCI (clean, "The timelimit")
		|| CL_KPX_StartsWithCI (clean, "The fraglimit")
		|| CL_KPX_StartsWithCI (clean, "The cashlimit")
		|| CL_KPX_StartsWithCI (clean, "The idle time")
		|| CL_KPX_StartsWithCI (clean, "The match")
		|| CL_KPX_StartsWithCI (clean, "The server")
		|| CL_KPX_StartsWithCI (clean, "The request")
		|| CL_KPX_StartsWithCI (clean, "The map change")
		|| CL_KPX_StartsWithCI (clean, "The Round Timelimit")
		|| CL_KPX_StartsWithCI (clean, "The Map Timelimit")
		|| CL_KPX_StartsWithCI (clean, "The bonus")
		|| CL_KPX_StartsWithCI (clean, "The Last Player On Both Teams")
		|| CL_KPX_StartsWithCI (clean, "Players need to")
		|| CL_KPX_StartsWithCI (clean, "Spectating is")
		|| CL_KPX_StartsWithCI (clean, "Anti-spawn")
		|| CL_KPX_StartsWithCI (clean, "Bunny-hopping")
		|| CL_KPX_StartsWithCI (clean, "Shadows are")
		|| CL_KPX_StartsWithCI (clean, "FOV zooming")
		|| CL_KPX_StartsWithWordCI (clean, "You")
		|| CL_KPX_StartsWithCI (clean, "Can't drop")
		|| CL_KPX_StartsWithCI (clean, "No cells")
		|| CL_KPX_StartsWithCI (clean, "Out of grenades")
		|| CL_KPX_StartsWithCI (clean, "Flood protection")
		|| CL_KPX_StartsWithCI (clean, "Another player")
		|| CL_KPX_StartsWithCI (clean, "A new player")
		|| CL_KPX_FindSubstrCI (clean, "is a Tie")
		|| CL_KPX_FindSubstrCI (clean, "There is a Tie")
		|| CL_KPX_FindSubstrCI (clean, "VIP Left The Game")
		|| CL_KPX_FindSubstrCI (clean, "voted YES")
		|| CL_KPX_FindSubstrCI (clean, "voted NO")
		|| CL_KPX_FindSubstrCI (clean, "have voted")
		|| CL_KPX_FindSubstrCI (clean, "requested a map")
		|| CL_KPX_FindSubstrCI (clean, "requested admin")
		|| CL_KPX_FindSubstrCI (clean, "became a spectator")
		|| CL_IsServerConnectMessage (clean))
	{
		return KPX_TEAMCOLOR_NONE;
	}

	/* 3. Crash-specific round outcome & objective events */
	if (is_crash)
	{
		/* Two-team elimination sentences: winning team is the subject at the start */
		if (CL_KPX_FindSubstrCI (clean, " Destroyed The ") || CL_KPX_FindSubstrCI (clean, " Eliminated The "))
		{
			if (CL_KPX_StartsWithCI (clean, t1) || CL_KPX_StartsWithCI (clean, "Crash Squad"))
				return CL_KPX_TeamToColor (1, true);
			if (CL_KPX_StartsWithCI (clean, t2) || CL_KPX_StartsWithCI (clean, "Crenshaw Mafia"))
				return CL_KPX_TeamToColor (2, true);
		}

		/* Crash Squad (Team 1 = BLUE) objective events */
		if (CL_KPX_FindSubstrCI (clean, "Target Not Successfully Bombed")
			|| CL_KPX_FindSubstrCI (clean, "Bomb Successfully Defused")
			|| CL_KPX_FindSubstrCI (clean, "Bomb Defused")
			|| CL_KPX_FindSubstrCI (clean, "Has Been Defused")
			|| CL_KPX_FindSubstrCI (clean, "VIP Escaped")
			|| CL_KPX_FindSubstrCI (clean, "is the VIP"))
		{
			return CL_KPX_TeamToColor (1, true);
		}

		/* Crenshaw Mafia (Team 2 = RED) objective events */
		if (CL_KPX_FindSubstrCI (clean, "Target Successfully Bombed")
			|| CL_KPX_FindSubstrCI (clean, "Target Bombed")
			|| CL_KPX_FindSubstrCI (clean, "Has Been Planted")
			|| CL_KPX_FindSubstrCI (clean, "VIP Was Killed")
			|| CL_KPX_FindSubstrCI (clean, "VIP Did Not Escape")
			|| CL_KPX_FindSubstrCI (clean, "has the bomb")
			|| CL_KPX_FindSubstrCI (clean, "Dropped The Bomb")
			|| CL_KPX_FindSubstrCI (clean, "Picked Up The Bomb"))
		{
			return CL_KPX_TeamToColor (2, true);
		}

		if (CL_KPX_FindSubstrCI (clean, "Wins Round")
			|| CL_KPX_FindSubstrCI (clean, "win this round")
			|| CL_KPX_FindSubstrCI (clean, "win this map"))
		{
			team = CL_KPX_MatchTeamNameInSubstr (clean, true, t1, t2);
			if (team)
				return CL_KPX_TeamToColor (team, true);
		}
	}

	/* 4. Explicit team join / leave / auto-balance ("<player> joined <team>", "<player> left <team>", "Auto-balance: moved <player> to <team>") */
	p = CL_KPX_FindSubstrCI (clean, "Auto-balance: moved ");
	if (p)
	{
		const char *to_pos = NULL;
		const char *scan = p + 20;
		while ((scan = CL_KPX_FindSubstrCI (scan, " to ")) != NULL)
		{
			to_pos = scan;
			scan += 4;
		}
		if (to_pos)
		{
			int team = CL_KPX_MatchTeamNameInSubstr (to_pos + 4, is_crash, t1, t2);
			if (team)
				return CL_KPX_TeamToColor (team, is_crash);
		}
	}

	p = CL_KPX_FindSubstrCI (clean, " joined ");
	if (p)
	{
		team = CL_KPX_MatchTeamNameInSubstr (p + 8, is_crash, t1, t2);
		if (team)
			return CL_KPX_TeamToColor (team, is_crash);
	}
	p = CL_KPX_FindSubstrCI (clean, " left ");
	if (p)
	{
		team = CL_KPX_MatchTeamNameInSubstr (p + 6, is_crash, t1, t2);
		if (team)
			return CL_KPX_TeamToColor (team, is_crash);
	}

	/* 5. Bagman safe steal ("<thief> stole $<N> from <victim_team>'s safe!"):
	 *    colored by the thief's team (player lookup first, else opposite of victim safe team). */
	p = CL_KPX_FindSubstrCI (clean, " stole ");
	if (p && (CL_KPX_FindSubstrCI (p, " from ") || CL_KPX_FindSubstrCI (p, "'s safe")))
	{
		team = CL_KPX_FindPlayerTeamAtStart (clean, true);
		if (!team)
		{
			const char *from_p = CL_KPX_FindSubstrCI (p, " from ");
			int safe_team = CL_KPX_MatchTeamNameInSubstr (from_p ? (from_p + 6) : p, is_crash, t1, t2);
			if (safe_team == 1 || safe_team == 2)
				team = 3 - safe_team;
		}
		return CL_KPX_TeamToColor (team, is_crash);
	}

	/* 6. Bagman safe return ("$<N> [was ]returned to <team>'s safe[!]"):
	 *    colored by the safe owner's team. */
	p = CL_KPX_FindSubstrCI (clean, "returned to ");
	if (p)
	{
		team = CL_KPX_MatchTeamNameInSubstr (p + 12, is_crash, t1, t2);
		if (team)
			return CL_KPX_TeamToColor (team, is_crash);
	}

	/* 7. Player-actor lookup at start of line (e.g., "<player> deposited $180",
	 *    "<player> checked out", "<player> stopped timer...").
	 *    For "entered the game", require live team (RF2_TEAM / joined hint) so
	 *    spectators joining before picking a team stay neutral instead of using a random skin. */
	{
		qboolean is_enter = CL_KPX_FindSubstrCI (clean, " entered the game") ? true : false;
		team = CL_KPX_FindPlayerTeamAtStart (clean, is_enter ? false : true);
		if (team)
			return CL_KPX_TeamToColor (team, is_crash);
	}

	/* 8. Final fallback: line uniquely references one team's name (never both) */
	team = CL_KPX_MatchTeamNameInSubstr (clean, is_crash, t1, t2);
	return CL_KPX_TeamToColor (team, is_crash);
}

int CL_KPX_ResolveDeathNameSpans (const char *line, int line_len,
	const char *local_player_name, cl_obit_span_t out_spans[2])
{
	qboolean			is_crash = false;
	cl_obit_player_t	plist[KPX_CLIENT_CACHE_MAX];
	int					i, count = 0;

	if (!line || line_len <= 0 || !out_spans)
		return 0;

	if (!CL_KPX_GetTeamplayContext (&is_crash, NULL, 0, NULL, 0))
		return 0;

	/* Force fresh scan so same-frame CS_PLAYERSKINS / RF2_TEAM updates are visible */
	cl_kpx_client_scan_frame = -1;
	CL_KPX_RefreshClientCache ();

	for (i = 0; i < cl_kpx_client_count && count < KPX_CLIENT_CACHE_MAX; i++)
	{
		const cl_kpx_client_entry_t *e = &cl_kpx_clients[i];
		int team;

		if (!e->name[0])
			continue;
		team = e->team_live ? e->team_live : e->team_skin;
		plist[count].name = e->name;
		plist[count].team_color = CL_KPX_TeamToColor (team, is_crash);
		count++;
	}

	if (count <= 0)
		return 0;

	return CL_ObitResolveNameSpans (line, line_len, local_player_name, plist, count, out_spans);
}

/* ---- Bot Robot Icon Replacement (cl_bot_icon) ---- */

qboolean CL_KPX_BotIconEnabled (void)
{
	CL_KPX_EnsureCvars ();
	if (!KP_OptEnabled ("cl_bot_icon"))
		return false;
	if (!re.DrawStretchPicAlpha || !re.DrawGetPicSize)
		return false;

	if (cl_bot_icon_check_frame != cls.framecount)
	{
		int w = 0, h = 0;
		re.DrawGetPicSize (&w, &h, "/pics/kpx_bot_icon.tga");
		cl_bot_icon_avail = (w > 0 && h > 0) ? 1 : 0;
		cl_bot_icon_check_frame = cls.framecount;
	}
	return cl_bot_icon_avail ? true : false;
}

qboolean CL_KPX_IsBotPlusInText (const char *text, int pos, int len)
{
	const char	*bot_names[KPX_CLIENT_CACHE_MAX];
	int			i, n = 0;

	if (!text || pos < 0 || pos + 1 >= len)
		return false;
	if ((text[pos] & 0x7f) != '+')
		return false;
	if ((unsigned char)(text[pos + 1] & 0x7f) <= ' ')
		return false;

	CL_KPX_RefreshClientCache ();

	for (i = 0; i < cl_kpx_client_count && n < KPX_CLIENT_CACHE_MAX; i++)
	{
		if (cl_kpx_clients[i].is_bot && cl_kpx_clients[i].name[0])
			bot_names[n++] = cl_kpx_clients[i].name;
	}

	return CL_BotIsPlusInText (text, pos, len, bot_names, n) ? true : false;
}

void CL_KPX_DrawBotIcon (int x, int y, int size, float alpha)
{
	if (!re.DrawStretchPicAlpha || size <= 0 || alpha <= 0.005f)
		return;
	if (alpha > 1.0f)
		alpha = 1.0f;
	re.DrawStretchPicAlpha (x, y, size, size, "/pics/kpx_bot_icon.tga", alpha);
}

int CL_KPX_ConBotAdvance (int step)
{
	/* 8px robot icon + half-space gap (~2u at step=5 with glyph bearing; 4u at step=8) */
	return 8 + ((step <= 5) ? 2 : 4);
}

int CL_KPX_MeasureConText (const char *text, int len, int step,
	qboolean force_bot_lead, qboolean detect_bots)
{
	int			i, w = 0;
	qboolean	enabled;

	if (!text || len <= 0)
		return 0;
	enabled = CL_KPX_BotIconEnabled ();
	if (enabled && detect_bots)
		CL_KPX_RefreshClientCache ();

	for (i = 0; i < len; i++)
	{
		if (enabled && ((text[i] & 0x7f) == '+')
			&& ((i == 0 && force_bot_lead && len >= 2 && (unsigned char)(text[1] & 0x7f) > ' ')
				|| (detect_bots && CL_KPX_IsBotPlusInText (text, i, len))))
		{
			w += CL_KPX_ConBotAdvance (step);
		}
		else
		{
			w += step;
		}
	}
	return w;
}

int CL_KPX_DrawConText (int x, int y, const char *text, int len, int step,
	int xor_mask, const float *rgb, float icon_alpha,
	qboolean force_bot_lead, qboolean detect_bots)
{
	int			i, cx = x;
	qboolean	enabled;

	if (!text || len <= 0)
		return 0;
	enabled = CL_KPX_BotIconEnabled ();
	if (enabled && detect_bots)
		CL_KPX_RefreshClientCache ();

	for (i = 0; i < len; i++)
	{
		int raw = (unsigned char)text[i];
		if (enabled && ((raw & 0x7f) == '+')
			&& ((i == 0 && force_bot_lead && len >= 2 && (unsigned char)(text[1] & 0x7f) > ' ')
				|| (detect_bots && CL_KPX_IsBotPlusInText (text, i, len))))
		{
			CL_KPX_DrawBotIcon (cx, y, 8, icon_alpha);
			cx += CL_KPX_ConBotAdvance (step);
		}
		else
		{
			if (rgb && re.DrawCharColor)
				re.DrawCharColor (cx, y, raw & 0x7f, rgb);
			else
				re.DrawChar (cx, y, raw ^ xor_mask);
			cx += step;
		}
	}
	return cx - x;
}

static void CL_KPX_ScoreMetrics (float scale, int *pitch, int *icon_xoff,
	int *icon_yoff, int *icon_sz, int *icon_adv)
{
	int	p = (int)(10.0f * scale + 0.5f);
	int	xo = (int)(1.0f * scale + 0.5f);
	int	yo = (int)(2.0f * scale + 0.5f);
	int	sz = (int)(16.0f * scale + 0.5f);
	int	gap = (int)(3.0f * scale + 0.5f);

	if (p < 1) p = 1;
	if (sz < 6) sz = 6;
	*pitch = p;
	*icon_xoff = xo;
	*icon_yoff = yo;
	*icon_sz = sz;
	*icon_adv = xo + sz + gap;
}

int CL_KPX_MeasureScoreText (const char *s, float scale,
	qboolean force_bot_lead, qboolean detect_bots, qboolean absorb_pad)
{
	int			len, i, cx = 0;
	int			pitch, xo, yo, sz, icon_adv;
	int			debt = 0;
	qboolean	enabled;

	if (!s || !s[0])
		return 0;

	len = (int)strlen (s);
	CL_KPX_ScoreMetrics (scale, &pitch, &xo, &yo, &sz, &icon_adv);
	enabled = CL_KPX_BotIconEnabled ();
	if (enabled && detect_bots)
		CL_KPX_RefreshClientCache ();

	for (i = 0; i < len; i++)
	{
		int raw = (unsigned char)s[i];
		if (enabled && ((raw & 0x7f) == '+')
			&& ((i == 0 && force_bot_lead && len >= 2 && (unsigned char)(s[1] & 0x7f) > ' ')
				|| (detect_bots && CL_KPX_IsBotPlusInText (s, i, len))))
		{
			cx += icon_adv;
			if (absorb_pad)
				debt += (icon_adv - pitch);
			continue;
		}

		if (absorb_pad && debt > 0 && (raw & 0x7f) == ' ')
		{
			int run = 0;
			while (i + run < len && (s[i + run] & 0x7f) == ' ')
				run++;
			if (run >= 2)
			{
				int avail = (run - 1) * pitch;
				int eat = (debt < avail) ? debt : avail;
				cx += run * pitch - eat;
				debt -= eat;
				i += run - 1;
				continue;
			}
		}

		cx += pitch;
	}
	return cx;
}

int CL_KPX_DrawScoreText (int x, int y, const char *s, const float *color,
	float scale, float alpha, qboolean force_bot_lead, qboolean detect_bots,
	qboolean absorb_pad)
{
	int			len, i, cx = x;
	int			pitch, xo, yo, sz, icon_adv;
	int			debt = 0;
	qboolean	enabled;

	if (!s || !s[0])
		return 0;

	len = (int)strlen (s);
	CL_KPX_ScoreMetrics (scale, &pitch, &xo, &yo, &sz, &icon_adv);
	enabled = CL_KPX_BotIconEnabled ();
	if (enabled && detect_bots)
		CL_KPX_RefreshClientCache ();

	for (i = 0; i < len; i++)
	{
		int raw = (unsigned char)s[i];
		if (enabled && ((raw & 0x7f) == '+')
			&& ((i == 0 && force_bot_lead && len >= 2 && (unsigned char)(s[1] & 0x7f) > ' ')
				|| (detect_bots && CL_KPX_IsBotPlusInText (s, i, len))))
		{
			CL_KPX_DrawBotIcon (cx + xo, y + yo, sz, alpha);
			cx += icon_adv;
			if (absorb_pad)
				debt += (icon_adv - pitch);
			continue;
		}

		if (absorb_pad && debt > 0 && (raw & 0x7f) == ' ')
		{
			int run = 0;
			while (i + run < len && (s[i + run] & 0x7f) == ' ')
				run++;
			if (run >= 2)
			{
				int avail = (run - 1) * pitch;
				int eat = (debt < avail) ? debt : avail;
				cx += run * pitch - eat;
				debt -= eat;
				i += run - 1;
				continue;
			}
		}

		re.DrawCharScoreboard (cx, y, raw, color, scale, alpha);
		cx += pitch;
	}
	return cx - x;
}

void CL_KPX_SetBinaryCradar (float yaw_deg, float range_u, int flags, int count, const cl_cradar_blip_t *blips)
{
	int i;

	if (range_u <= 0.0f)
	{
		cl_cradar.valid = false;
		cl_cradar.num_blips = 0;
		return;
	}
	if (range_u < 100.0f)
		range_u = 2200.0f;
	if (count < 0)
		count = 0;
	if (count > KPX_MAX_CRADAR_BLIPS)
		count = KPX_MAX_CRADAR_BLIPS;

	cl_cradar.valid = true;
	cl_cradar.last_rt = cls.realtime;
	cl_cradar.server_yaw = yaw_deg;
	cl_cradar.range_u = range_u;
	cl_cradar.flags = flags;
	cl_cradar.num_blips = count;
	for (i = 0; i < count && blips; i++)
		cl_cradar.blips[i] = blips[i];
}

void CL_KPX_OnHitConfirm (byte flags, int damage, byte weapon_id, byte seq8)
{
	int i;

	if (!CL_KPXClientOptsAllowed () || !(cls.kpxnet_mask & KPXNET_HITCONF))
		return;

	for (i = 0; i < cl_hitconfirm.recent_cnt; i++)
	{
		if (cl_hitconfirm.recent_seqs[i] == seq8)
			return;
	}
	cl_hitconfirm.recent_seqs[cl_hitconfirm.recent_pos] = seq8;
	cl_hitconfirm.recent_pos = (cl_hitconfirm.recent_pos + 1) & 15;
	if (cl_hitconfirm.recent_cnt < 16)
		cl_hitconfirm.recent_cnt++;

	cl_hitconfirm.active = true;
	cl_hitconfirm.start_rt = cls.realtime;
	cl_hitconfirm.flags = flags;
	cl_hitconfirm.damage = damage;
	cl_hitconfirm.weapon_id = weapon_id;

	if (cl_hitconfirm_sound && cl_hitconfirm_sound->value)
		S_StartLocalSound ("misc/menu1.wav");
}

void CL_KPX_DrawHitConfirm (void)
{
	int		age, cx, cy, gap, len, thick, s;
	int		r = 245, g = 245, b = 245;
	float	alpha, sc;

	if (!cl_hitconfirm_hud || !cl_hitconfirm_hud->value || !CL_KPXClientOptsAllowed () || !cl_hitconfirm.active)
		return;
	if (!re.DrawFillRGBAlpha)
		return;

	age = cls.realtime - cl_hitconfirm.start_rt;
	if (age < 0 || age > KPX_HITCONF_DUR_MS)
	{
		cl_hitconfirm.active = false;
		return;
	}

	alpha = 1.0f - (float)age / (float)KPX_HITCONF_DUR_MS;
	if (alpha < 0.0f) alpha = 0.0f;
	else if (alpha > 1.0f) alpha = 1.0f;

	if (cl_hitconfirm.flags & 0x04)			/* kill */
	{
		r = 255; g = 68; b = 52;
	}
	else if (cl_hitconfirm.flags & 0x01)	/* headshot */
	{
		r = 255; g = 212; b = 64;
	}
	else if (cl_hitconfirm.flags & 0x08)	/* teammate */
	{
		r = 120; g = 195; b = 255;
	}
	else if (cl_hitconfirm.flags & 0x02)	/* armor */
	{
		r = 255; g = 175; b = 90;
	}

	sc = (float)viddef.height / 720.0f;
	if (sc < 1.0f) sc = 1.0f;
	else if (sc > 2.5f) sc = 2.5f;

	cx = viddef.width / 2;
	cy = viddef.height / 2;
	gap = (int)(5.0f * sc + 0.5f);
	len = (int)(5.0f * sc + 0.5f);
	thick = (int)(2.0f * sc + 0.5f);
	if (thick < 2) thick = 2;

	for (s = 0; s < len; s++)
	{
		int d = gap + s;
		re.DrawFillRGBAlpha (cx - d - thick + 1, cy - d - thick + 1, thick, thick, r, g, b, alpha);
		re.DrawFillRGBAlpha (cx + d,             cy - d - thick + 1, thick, thick, r, g, b, alpha);
		re.DrawFillRGBAlpha (cx - d - thick + 1, cy + d,             thick, thick, r, g, b, alpha);
		re.DrawFillRGBAlpha (cx + d,             cy + d,             thick, thick, r, g, b, alpha);
	}
}
