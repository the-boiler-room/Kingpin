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

/* 7. Crash smooth high-FPS vector radar ("\x7Fp cradar ...") */
#define KPX_MAX_CRADAR_BLIPS	64
#define KPX_CRADAR_TIMEOUT_MS	1500

typedef struct
{
	int		type;	/* 0=teammate, 1=bomb carrier, 2=bomb, 3=VIP, 4=escape, 5=enemy, 6=bomb site */
	float	dx;
	float	dy;
	float	dz;
} cl_cradar_blip_t;

typedef struct
{
	qboolean			valid;
	int					last_rt;
	float				server_yaw;
	float				range_u;
	int					flags;		/* 1=team1, 2=team2, 4=bomb planted, 8=carrying bomb, 16=VIP mode */
	int					num_blips;
	cl_cradar_blip_t	blips[KPX_MAX_CRADAR_BLIPS];
} cl_cradar_state_t;

static cl_cradar_state_t	cl_cradar;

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
	int			start_rt;
	int			dur_ms;
	int			hit_kind;
} cl_crash_kick_t;

static cl_crash_kick_t		cl_crash_kicks[KPX_DEFAULT_MAX_CLIENTS];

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
	if (CL_KPX_CrashLocalTeamBit () != 0)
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

void CL_KPX_FX_Init (void)
{
	CL_KPX_EnsureCvars ();
	CL_KPX_FX_Clear ();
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

#ifdef KPX_ENABLE_VISUAL_ARMOR
	memset (cl_armor_probes, 0, sizeof(cl_armor_probes));
	cl_armor_probe_count = 0;
#endif

	memset (&cl_cradar, 0, sizeof(cl_cradar));

	memset (&cl_bomb_lower, 0, sizeof(cl_bomb_lower));
	cl_bomb_lower.last_stars = -1;

	memset (cl_crash_kicks, 0, sizeof(cl_crash_kicks));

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

	/* cradar <yaw_deg> <range_u> <flags> <count> <type,dx,dy,dz> ... */
	if (strncmp (p, "cradar", 6) == 0 && (p[6] == ' ' || p[6] == '\t'))
	{
		float		yaw_deg = 0.0f, range_u = 2200.0f;
		int			flags = 0, count = 0, consumed = 0;
		const char	*q;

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

		if (sscanf (p + 6, "%d %d %d %f %f %d", &entnum, &chan, &sound_idx, &vol, &atten, &offset_ms) == 6)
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

	/* ckick <entnum> <dur_ms> <hit_kind> */
	if (strncmp (p, "ckick", 5) == 0 && (p[5] == ' ' || p[5] == '\t'))
	{
		int	entnum = 0, dur_ms = 420, hit_kind = 0;
		int	n = sscanf (p + 5, "%d %d %d", &entnum, &dur_ms, &hit_kind);

		if (n >= 1 && entnum >= 1 && entnum <= CL_MAX_CLIENTS ())
		{
			if (dur_ms < 120) dur_ms = 120;
			else if (dur_ms > 1200) dur_ms = 1200;
			CL_KPX_OnCrashKick (entnum, dur_ms, hit_kind);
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
 * Lit Brown / Off-White Armor Impact Puff (TE_SPLASH + SPLASH_ARMOR)
 * ============================================================================ */

void CL_KPX_ArmorImpact (vec3_t org, vec3_t dir, int count)
{
	vec3_t	nrm, right, up, p, vel;
	int		i, puffs;

	CL_KPX_EnsureCvars ();

	/* Always notify directional hurt HUD on armor hits too */
	CL_Hurt_RecordImpact (org, dir, true);

	if (!KP_OptEnabled ("cl_armor_puff"))
	{
		/* Vanilla 1.21 fallback for SPLASH_ARMOR (>6) */
		CL_ParticleEffect (org, dir, 0, count);
		return;
	}

	if (!re.SFXSpritesNew)
		return;

	VectorCopy (dir, nrm);
	if (VectorNormalize (nrm) < 0.01f)
		VectorSet (nrm, 0.0f, 0.0f, 1.0f);

	PerpendicularVector (right, nrm);
	CrossProduct (nrm, right, up);

	puffs = 3 + (count / 6);
	if (puffs < 4)
		puffs = 4;
	if (puffs > 9)
		puffs = 9;

	for (i = 0; i < puffs; i++)
	{
		float	fwd_off = 2.0f + frand () * 3.5f;
		float	r_off = crand () * 3.5f;
		float	u_off = crand () * 3.5f;
		float	fwd_spd = 24.0f + frand () * 56.0f;
		float	r_spd = crand () * 34.0f;
		float	u_spd = crand () * 28.0f + 10.0f;
		float	life = 0.28f + frand () * 0.24f;
		float	alpha0 = 0.72f + frand () * 0.18f;
		float	w0 = 5.0f + frand () * 4.0f;
		float	w1 = w0 * (2.2f + frand () * 0.8f);
		int		flags = (i & 1) ? SFX_FLAG_GRAVITY : 0;

		VectorMA (org, fwd_off, nrm, p);
		VectorMA (p, r_off, right, p);
		VectorMA (p, u_off, up, p);

		VectorScale (nrm, fwd_spd, vel);
		VectorMA (vel, r_spd, right, vel);
		VectorMA (vel, u_spd, up, vel);

		re.SFXSpritesNew (
			KP_SPR_ARMOR_PUFF,
			flags,
			p,
			vel,
			0,
			life,
			alpha0,
			0.0f,
			0.05f,
			w0,
			w1,
			w0,
			w1);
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

void CL_KPX_OnCrashKick (int entnum, int dur_ms, int hit_kind)
{
	cl_crash_kick_t	*k;

	if (entnum < 1 || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return;
	if (dur_ms < 120)
		dur_ms = 120;
	else if (dur_ms > 1200)
		dur_ms = 1200;

	k = &cl_crash_kicks[entnum - 1];
	k->active = true;
	k->start_rt = cls.realtime;
	k->dur_ms = dur_ms;
	k->hit_kind = hit_kind;
	Com_DPrintf ("KPX ckick: ent=%d dur=%d hit=%d\n", entnum, dur_ms, hit_kind);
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

qboolean CL_KPX_GetKickAnim (int entnum, float *out_kick_deg, float *out_lean_deg)
{
	cl_crash_kick_t	*k;
	int				elapsed;
	float			t;

	if (entnum < 1 || entnum > KPX_DEFAULT_MAX_CLIENTS)
		return false;

	k = &cl_crash_kicks[entnum - 1];
	if (!k->active)
		return false;

	elapsed = cls.realtime - k->start_rt;
	if (elapsed < 0 || elapsed >= k->dur_ms)
	{
		k->active = false;
		return false;
	}

	t = (float)elapsed / (float)k->dur_ms;
	CL_KPX_EvalKickCurve (t, NULL, out_kick_deg, out_lean_deg);
	return true;
}

qboolean CL_KPX_GetPlayerKickLegSpec (int pslot, unsigned *out_leg_mask, vec3_t out_hip)
{
	char	dir[48];

	if (pslot < 0 || pslot >= CL_MAX_CLIENTS ())
		return false;

	CL_KPX_ParsePlayerModelDir (pslot, dir, sizeof(dir));
	if (!dir[0] || !Q_stricmp (dir, "male_thug"))
	{
		/* male_thug/legs.mdx: obj 0=pelvis, 1..3=left, 4..6=right (bits 4,5,6 = 0x70) */
		if (out_leg_mask)
			*out_leg_mask = 0x70u;
		if (out_hip)
			VectorSet (out_hip, -13.0f, -7.0f, 9.0f);
		return true;
	}
	if (!Q_stricmp (dir, "male_runt"))
	{
		/* male_runt/legs.mdx: obj 0=pelvis, 1..3=right (bits 1,2,3 = 0x0E), 4..6=left */
		if (out_leg_mask)
			*out_leg_mask = 0x0Eu;
		if (out_hip)
			VectorSet (out_hip, -2.0f, -7.0f, 4.0f);
		return true;
	}
	if (!Q_stricmp (dir, "female_chick"))
	{
		/* female_chick/legs.mdx: obj 0=pelvis, 1..3=right (bits 1,2,3 = 0x0E), 4..6=left */
		if (out_leg_mask)
			*out_leg_mask = 0x0Eu;
		if (out_hip)
			VectorSet (out_hip, -5.0f, -4.0f, 10.0f);
		return true;
	}
	return false;
}

void CL_KPX_AddViewKickLeg (const player_state_t *ps, const player_state_t *ops)
{
	cl_crash_kick_t	*k;
	clientinfo_t	*ci;
	struct model_s	*mod = NULL;
	struct image_s	*skin = NULL;
	entity_t		leg;
	unsigned		leg_mask = 0x70u;
	vec3_t			hip = { -13.0f, -7.0f, 9.0f };
	vec3_t			target_hip, efwd, eright, eup;
	int				elapsed;
	float			t, ext, kick_deg, yaw_ofs, roll_ofs;
	float			cam_fwd, cam_right, cam_up;
	float			leg_scale = 0.72f;

	(void)ops;

	if (!ps || cl.playernum < 0 || cl.playernum >= KPX_DEFAULT_MAX_CLIENTS)
		return;
	if (ps->pmove.pm_type >= PM_DEAD || ps->stats[STAT_HEALTH] <= 0)
	{
		cl_crash_kicks[cl.playernum].active = false;
		return;
	}

	k = &cl_crash_kicks[cl.playernum];
	if (!k->active)
		return;

	elapsed = cls.realtime - k->start_rt;
	if (elapsed < 0 || elapsed >= k->dur_ms)
	{
		k->active = false;
		return;
	}

	t = (float)elapsed / (float)k->dur_ms;
	CL_KPX_EvalKickCurve (t, &ext, NULL, NULL);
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
		/* Custom player model fallback: render standard male_thug right leg cleanly */
		mod = cl.baseclientinfo.model[1];
		skin = cl.baseclientinfo.skin[1];
		leg_mask = 0x70u;
		VectorSet (hip, -13.0f, -7.0f, 9.0f);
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
	cl_crash_kick_t	*k;
	int				elapsed;
	float			t, ext;

	if (!gun || cl.playernum < 0 || cl.playernum >= KPX_DEFAULT_MAX_CLIENTS)
		return;
	k = &cl_crash_kicks[cl.playernum];
	if (!k->active)
		return;
	elapsed = cls.realtime - k->start_rt;
	if (elapsed < 0 || elapsed >= k->dur_ms)
		return;

	t = (float)elapsed / (float)k->dur_ms;
	CL_KPX_EvalKickCurve (t, &ext, NULL, NULL);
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
	team_grenades = KP_OptEnabled ("bm_team_grenades");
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
	float				safe_x, safe_y, R, cx, cy;
	float				yaw_deg, yaw_rad, cyaw, syaw;
	float				fov_half_rad, pulse;
	float				team_r, team_g, team_b;
	float				enemy_r, enemy_g, enemy_b;
	float				rim_alpha;

	CL_KPX_EnsureCvars ();

	if (!KP_OptEnabled ("cl_crash_radar"))
		return;
	if (!cl_cradar.valid)
		return;

	age_ms = cls.realtime - cl_cradar.last_rt;
	if (age_ms < 0 || age_ms > KPX_CRADAR_TIMEOUT_MS)
	{
		cl_cradar.valid = false;
		return;
	}

	if (cls.state != ca_active || !cl.frame.valid)
		return;
	if (cl.frame.playerstate.pmove.pm_type == PM_FREEZE)
		return;
	if (cl.frame.playerstate.stats[STAT_HIDE_HUD])
		return;

	SCR_HudBegin ();

	vw = viddef.width;
	vh = viddef.height;
	step = (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;

	/* Larger radar tucked cleanly toward the top-left edge (matching right-side HUD's 16px margin) */
	safe_x = 16.0f;
	safe_y = 16.0f;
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

	/* Crash team color-coding: Team 1 (Crash Squad) = BLUE, Team 2 (Crenshaw Mafia) = RED */
	if (cl_cradar.flags & 1)
	{
		team_r  = 0.24f; team_g  = 0.62f; team_b  = 1.00f;
		enemy_r = 1.00f; enemy_g = 0.26f; enemy_b = 0.22f;
	}
	else if (cl_cradar.flags & 2)
	{
		team_r  = 1.00f; team_g  = 0.26f; team_b  = 0.22f;
		enemy_r = 0.24f; enemy_g = 0.62f; enemy_b = 1.00f;
	}
	else
	{
		team_r  = 0.62f; team_g  = 0.74f; team_b  = 0.86f;
		enemy_r = 1.00f; enemy_g = 0.26f; enemy_b = 0.22f;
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

	/* 4. Outer bezel ring strictly color-coded to your team (gentle pulse when bomb is planted) */
	rim_alpha = (cl_cradar.flags & 4) ? (0.68f + 0.28f * pulse) : 0.86f;
	CL_KPX_DrawDiscRGBA (cx, cy, R - 0.7f, R + 2.2f, 48, team_r, team_g, team_b, rim_alpha);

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
			/* Elevation carats on teammates (0, 1), dropped/planted bomb (2), and objectives (3, 4, 6) */
			show_carat = (bl->type == 0 || bl->type == 1 || bl->type == 2 || bl->type == 3 || bl->type == 4 || bl->type == 6) ? true : false;

			switch (bl->type)
			{
			case 0: /* Teammate: your team color (Crash=blue, Mafia=red) */
			case 1: /* Bomb carrier teammate: your team color + yellow carry halo */
				br = team_r; bg = team_g; bb = team_b; ba = 0.96f;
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

		/* 7. Center player directional chevron, color-coded to your team with dark border */
		CL_KPX_DrawTriRGBA (cx, cy - 5.6f * bscale, cx - 4.1f * bscale, cy + 4.0f * bscale, cx + 4.1f * bscale, cy + 4.0f * bscale,
			0.03f, 0.04f, 0.06f, 0.90f);
		CL_KPX_DrawTriRGBA (cx, cy - 4.5f * bscale, cx - 3.0f * bscale, cy + 3.0f * bscale, cx + 3.0f * bscale, cy + 3.0f * bscale,
			team_r, team_g, team_b, 0.98f);
	}

	/* 8. Remaining alive player counts ("2 v 1") centered directly below the radar */
	{
		float	below_y = cy + R + 8.0f;

		if ((cl_cradar.flags & 0x80) && re.DrawCharScoreboard)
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

			ally_col[0] = team_r * 0.48f + 0.52f;
			ally_col[1] = team_g * 0.48f + 0.52f;
			ally_col[2] = team_b * 0.48f + 0.52f;
			enemy_col[0] = enemy_r * 0.48f + 0.52f;
			enemy_col[1] = enemy_g * 0.48f + 0.52f;
			enemy_col[2] = enemy_b * 0.48f + 0.52f;

			total_w = CL_KPX_MeasureScoreText (full_str, sc, false, false, false);
			draw_x = (int)(cx - (float)total_w * 0.5f + 0.5f);
			draw_y = (int)below_y;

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

	memset (out, 0, sizeof(*out));
	CL_KPX_EnsureCvars ();

	if (cls.state != ca_active || !cl.frame.valid || cl.frame.playerstate.pmove.pm_type != PM_FREEZE)
	{
		cl_bm_layout_mvp_name[0] = 0;
		cl_bm_layout_mvp_team = 0;
		return false;
	}
	if (!KP_OptEnabled ("cl_bm_winner"))
		return false;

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
		/* Vanilla / 3rd-party Bagman fallback (e.g. joybots): require Bagman HUD + intermission scoreboard */
		if (!CL_KPX_IsBagmanActive ())
			return false;
		if (!(cl.frame.playerstate.stats[STAT_LAYOUTS] & 1))
			return false;
		if (cl.frame.playerstate.stats[STAT_HIDE_HUD])
			return false;

		t1_score = cl.frame.playerstate.stats[STAT_TEAM1_SCORE];
		t2_score = cl.frame.playerstate.stats[STAT_TEAM2_SCORE];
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

void CL_KPX_DrawBagmanBanner (void)
{
	CL_KPX_DrawCrashRadar ();
	CL_KPX_DrawBagmanBannerInner ();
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

			/* Keep the bomb in Deploy1 pose (frame 13) so it stays on-screen while smoothly
			 * lowering toward the floor and raising back up on retract instead of plunging
			 * off-screen in 0.3s on frames 14..16. */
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

static int CL_KPX_TeamFromSkinString (const char *skin_cs)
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
	return 0;
}

qboolean CL_KPX_IsBotPlayerName (const char *name)
{
	if (!name)
		return false;
	return ((name[0] & 0x7f) == '+' && (unsigned char)(name[1] & 0x7f) > ' ') ? true : false;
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
		if (sb && strstr (sb, "mmod/team1"))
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
			if (is_crash)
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
		if (CL_KPX_ContainsWordCI (sub, "Dragons"))
			m1 = true;
		if (CL_KPX_ContainsWordCI (sub, "Nikki's Boyz")
			|| CL_KPX_ContainsWordCI (sub, "Nikki's")
			|| CL_KPX_ContainsWordCI (sub, "Nikki"))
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

static int CL_KPX_LocalPlayerTeam (qboolean allow_skin_fallback)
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

	if (CL_KPX_GetTeamplayContext (&is_crash, t1, sizeof(t1), t2, sizeof(t2)))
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
		|| CL_KPX_FindSubstrCI (clean, "became a spectator"))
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

	/* 4. Explicit team join / leave ("<player> joined <team>", "<player> left <team>") */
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

static qboolean CL_KPX_IsBotNameBoundaryAfter (unsigned char c)
{
	return (c == 0 || c == ' ' || c == '\t' || c == '\'' || c == ':'
		|| c == ')' || c == ']' || c == ',' || c == '.'
		|| c == '!' || c == '?' || c == '"' || c == ';') ? true : false;
}

static qboolean CL_KPX_MatchMaskedCI (const char *text, int pos, const char *name, int count)
{
	int	k;

	for (k = 0; k < count; k++)
	{
		int a = tolower ((unsigned char)(text[pos + k] & 0x7f));
		int b = tolower ((unsigned char)(name[k] & 0x7f));
		if (a != b)
			return false;
	}
	return true;
}

qboolean CL_KPX_IsBotPlusInText (const char *text, int pos, int len)
{
	int	i;

	if (!text || pos < 0 || pos + 1 >= len)
		return false;
	if ((text[pos] & 0x7f) != '+')
		return false;
	if ((unsigned char)(text[pos + 1] & 0x7f) <= ' ')
		return false;

	if (pos > 0)
	{
		unsigned char prev = (unsigned char)(text[pos - 1] & 0x7f);
		if (prev != ' ' && prev != '\t' && prev != '(' && prev != '['
			&& prev != ':' && prev != '>' && prev != '"' && prev != '\'')
			return false;
	}

	CL_KPX_RefreshClientCache ();

	for (i = 0; i < cl_kpx_client_count; i++)
	{
		const cl_kpx_client_entry_t *e = &cl_kpx_clients[i];
		int blen;

		if (!e->is_bot)
			continue;
		blen = (int)strlen (e->name);
		if (blen < 2)
			continue;

		/* Full bot name match */
		if (pos + blen <= len && CL_KPX_MatchMaskedCI (text, pos, e->name, blen))
		{
			if (pos + blen == len || CL_KPX_IsBotNameBoundaryAfter ((unsigned char)(text[pos + blen] & 0x7f)))
				return true;
		}

		/* Scoreboard-truncated bot name match (13-char ds/dt/dmstr or 12-char ctf field) */
		if (blen > 13 && pos + 13 <= len && CL_KPX_MatchMaskedCI (text, pos, e->name, 13))
		{
			if (pos + 13 == len || (text[pos + 13] & 0x7f) == ' ')
				return true;
		}
		if (blen > 12 && pos + 12 <= len && CL_KPX_MatchMaskedCI (text, pos, e->name, 12))
		{
			if (pos + 12 == len || (text[pos + 12] & 0x7f) == ' ')
				return true;
		}
	}

	return false;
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
