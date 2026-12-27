/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_vote.c: F4 keyboard+mouse voting GUI (with live BSP/title map filter) and
 * lower-left semi-transparent slide-in vote HUD panel (F1 Yes, F2 No, F3 Abstain).
 */
#define KPLOG_AREA	LA_CLIENT
#include "client.h"
#include "../qcommon/cl_votecore.h"
#include "../qcommon/kp_svopts.h"
#include "../qcommon/kp_features.h"
#include "cl_hudcore.h"
#include "cl_inflate.h"
#include "cl_vote_assets.h"
#include "cl_vote.h"
#include "cl_vr.h"

#include <ctype.h>
#include <math.h>

extern float	SCR_ConScale (void);
extern float	SCR_HudScale (void);
extern float	SCR_GuiScale (void);
extern qboolean	CL_KPX_IsCrashMode (void);
extern qboolean	IN_IsPrimaryMouseDown (void);
extern int		con_chat_top_y;		/* console.c: top pixel Y of active lower-left chat block */

static float CL_Vote_MenuScale (void)
{
	static cvar_t *cv_menusize = NULL;
	static cvar_t *cv_hudsize = NULL;
	float base_s, fit_s, cap_w, cap_h, s;

	if (!cv_menusize)
		cv_menusize = Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	if (!cv_hudsize)
		cv_hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	base_s = KP_Vote_ComputeMenuScale (viddef.width, viddef.height,
		cv_menusize ? cv_menusize->value : 0.0f,
		cv_hudsize ? cv_hudsize->value : 5.0f,
		re.Set2DScale != NULL ? 1 : 0);
	if (!re.Set2DScale || viddef.width <= 0 || viddef.height <= 0)
		return base_s;

	/* Target a clean ~1024x576 virtual canvas on 16:9+ displays so the twin Pawn-O-Matic
	   cabinets fill ~65% width x ~80% height at 1280x720, 1920x1080, and 2560x1440 while
	   still respecting explicit menusize overrides and staying >= 760x480 virtual. */
	fit_s = (float)viddef.width / 1024.0f;
	if ((float)viddef.height / 576.0f < fit_s)
		fit_s = (float)viddef.height / 576.0f;
	s = (fit_s > base_s) ? fit_s : base_s;

	cap_w = (float)viddef.width / 760.0f;
	cap_h = (float)viddef.height / 480.0f;
	if (cap_w < s) s = cap_w;
	if (cap_h < s) s = cap_h;
	if (s < 1.0f) s = 1.0f;
	return s;
}

static float CL_Vote_HudScale (int panel_w, int panel_h)
{
	float s, cap_w, cap_h;

	if (!re.Set2DScale || viddef.width <= 0 || viddef.height <= 0)
		return 1.0f;

	/* Scale directly with the player's GUI / HUD size scaler (hudsize 0..10 or menusize >= 1)
	   without pre-clamping low values into a floor, while keeping viewport safety caps. */
	s = SCR_GuiScale () * 1.05f;
	if (panel_w > 0)
	{
		cap_w = ((float)viddef.width * 0.44f) / (float)panel_w;
		if (s > cap_w)
			s = cap_w;
	}
	if (panel_h > 0)
	{
		cap_h = ((float)viddef.height * 0.28f) / (float)panel_h;
		if (s > cap_h)
			s = cap_h;
	}
	if (s < 1.0f)
		s = 1.0f;
	return s;
}

typedef enum
{
	VMENU_MAIN = 0,
	VMENU_MAP = KP_VSCR_MAP,
	VMENU_KICK = KP_VSCR_KICK,
	VMENU_SERVER = KP_VSCR_SERVER,
	VMENU_BOTS = KP_VSCR_BOTS,
	VMENU_SETTINGS = KP_VSCR_SETTINGS,
	VMENU_BOTDBG = KP_VSCR_BOTDBG,
	VMENU_ADDBOT = KP_VSCR_ADDBOT,
	VMENU_RESTART = KP_VSCR_RESTART,
	VMENU_REMOVEBOT = KP_VSCR_REMOVEBOT
} vote_menu_screen_t;

#define KP_VOTE_MAX_SETTINGS	128
#define KP_VOTE_MAX_BOTDBG_BTNS	48
#define VOM_MAX_VIS_ROWS		12

typedef struct
{
	/* Protocol / server capability */
	qboolean		server_kpx;
	qboolean		server_legacy_vote;
	qboolean		server_allow_vote;
	qboolean		server_allow_vote_server;

	/* Map list received from server (or local fallback on legacy servers) */
	kp_vote_map_t	maps[KP_VOTE_MAX_MAPS];
	int				map_count;
	qboolean		maps_ready;
	qboolean		maps_requested;
	qboolean		maps_from_fallback;	/* true if populated from local disk timeout -> retry server on next open */
	unsigned int	server_map_hash;	/* CRC32 maplist version reported by KPX server (vcfg / vml0 / vmlh) */
	int				spawn_active_ms;	/* cls.realtime when ca_active was first observed for background prefetch */
	qboolean		prefetch_sent;		/* true once quiet post-spawn vmaps prefetch was dispatched */
	int				legacy_ml_state;	/* 0 = idle, 1 = waiting for header, 2 = collecting rows */
	int				legacy_ml_time;		/* realtime when cmd maplist was sent */
	int				legacy_ml_last_ms;	/* realtime of last received maplist row */
	int				legacy_ml_mode;		/* cached gamemode for local fallback (0=SP,1=DM,2=Bagman) */
	int				bot_mode;			/* 0 = On (auto-fill), 1 = Off, 2 = Level Teams only */
	qboolean		bot_state_known;	/* true once server confirms JoyBots support (vbots / '+' bot / local jb_*) */
	float			bot_skill;			/* live jb_skill float (default 1.0) */
	qboolean		bot_skill_known;
	int				bot_chat;			/* live jb_chat 0/1 (default 1) */
	qboolean		bot_chat_known;
	int				bot_target_count;	/* live jb_min_players (0 = auto) */
	qboolean		bot_target_known;
	int				bot_skill_sel;		/* 0..KP_VOTE_BOTSKILL_COUNT-1 keyboard focus inside Bot Skill row */
	int				bot_skill_hover;	/* 0..KP_VOTE_BOTSKILL_COUNT-1 mouse hover inside Bot Skill row, -1 = none */
	int				bot_mode_sel;		/* 0=Auto-Fill, 1=Level Teams, 2=Off */
	int				bot_mode_hover;		/* -1 = none */
	int				bot_step_sel;		/* 0=+2, 1=-2 */
	int				bot_step_hover;		/* -1 = none */
	int				set_choice_sel;		/* 0..choice_count-1 keyboard focus inside VSET_CHOICES row */
	int				set_choice_hover;	/* 0..choice_count-1 mouse hover inside VSET_CHOICES row, -1 = none */

	/* Inline numeric input state (VMENU_SETTINGS numeric rows & VMENU_BOTS Bot Count) */
	qboolean		num_edit_active;
	vote_menu_screen_t num_edit_screen;
	int				num_edit_idx;		/* s_vote_settings[] index or 0 for VMENU_BOTS Bot Count */
	char			num_buf[16];
	int				num_len;
	char			num_err[64];

	/* Server-gated admin/local/cheats Bot Debug / Test sandbox state ("\x7fp vbotdbg <allowed> <mask_hex> <hud_on>") */
	qboolean		botdbg_allowed;
	unsigned int	botdbg_mask;
	qboolean		botdbg_hud;
	int				botdbg_target;		/* 0=crosshair, 1=all, 2=team1, 3=team2 */
	int				botdbg_weapon;		/* 0..8 */
	int				botdbg_pace;		/* 0..4 */
	int				set_filtered_idx[KP_VOTE_MAX_SETTINGS];
	int				set_filtered_count;

	/* Active / recently ended vote HUD state */
	int				status;				/* KP_VSTAT_* */
	int				yes_count;
	int				no_count;
	int				abstain_count;
	int				needed;
	int				score;
	int				unvoted_count;
	int				msec_left;
	int				total_msec;
	int				update_realtime;
	int				end_realtime;
	int				my_vote;			/* KP_VOTE_* */
	int				my_vote_realtime;	/* realtime when local player voted (or initiated a vote) */
	int				my_vote_hold_ms;	/* brief confirmation hold before sliding panel back out */
	char			desc[KP_VOTE_DESC_LEN];
	float			hud_slide;			/* 0.0 (off-left) .. 1.0 (visible) */
	qboolean		legacy_vote;		/* true if current HUD vote came from MonkeyMod chat prints */
	qboolean		local_sim;			/* true only when driven by cl_vote_test */
	kp_vote_voter_t	sim_voters[16];
	int				sim_count;

	/* F4 Modal GUI state */
	qboolean		menu_open;
	vote_menu_screen_t screen;
	int				sel;
	int				scroll;
	char			filter[64];
	int				filter_len;
	int				filtered_idx[KP_VOTE_MAX_MAPS];
	int				filtered_count;
	int				map_sort_mode;			/* KP_MAPSORT_ALPHA / POPULAR / DATE */
	qboolean		maps_have_server_plays;
	qboolean		maps_have_server_dates;
	qboolean		maps_local_dates_filled;
	int				srv_filtered_idx[KP_VOTE_MAX_SERVERS];
	int				srv_filtered_count;
	int				kick_slots[MAX_CLIENTS];
	int				kick_count;

	/* Server bot roster for searchable Add Specific Bot submenu */
	kp_vote_bot_t	bots[KP_VOTE_MAX_BOTS];
	int				bot_count;
	qboolean		bots_ready;
	qboolean		bots_requested;
	int				bots_req_time;
	int				bot_filtered_idx[KP_VOTE_MAX_BOTS];
	int				bot_filtered_count;

	/* Connected active bots for searchable Remove Specific Bot submenu */
	kp_vote_bot_t	rem_bots[KP_VOTE_MAX_BOTS];
	int				rem_bot_count;
	int				rem_bot_filtered_idx[KP_VOTE_MAX_BOTS];
	int				rem_bot_filtered_count;
	unsigned int	rem_bot_hash;

	/* Click debounce to prevent accidental double-clicks bleeding into submenus */
	int				last_click_ms;

	/* Vote-O-Matic 3D Pawn-O-Matic UI state */
	int				flip_start_ms;						/* cls.realtime when right cascade switched (<=0 = resting) */
	int				flip_freeze_ms;						/* >0 only during cl_vote_test flip inspection (0 = live) */
	int				left_flip_start_ms;					/* cls.realtime when left cabinet opened (<=0 = resting) */
	int				row_flip_start_ms[VOM_MAX_VIS_ROWS];/* per-slot individual scroll-in reveal start ms */
	unsigned int	row_prev_key[VOM_MAX_VIS_ROWS];		/* item identity hash previously shown in slot i */
	int				row_prev_count;						/* valid entries in row_prev_key[] */
	int				row_prev_screen;					/* last screen rendered into row_prev_key[] */
	qboolean		row_keys_valid;						/* false right after cascade trigger or open */
	int				left_hover;							/* -1=none, 0..5=main category, 6=EXIT */
	qboolean		sb_dragging;						/* true while dragging the machined scrollbar thumb */
	float			sb_drag_offset;						/* cursor_y offset from thumb top when drag started */

	/* Authentic Pawn-O-Matic mechanical SFX pacing state */
	int				last_menu_sfx_ms;					/* throttle menu.wav clicks */
	int				last_flap_sfx_ms;					/* throttle counter.wav split-flap/odometer ticks */
	int				last_buzz_sfx_ms;					/* throttle menubuzz.wav error/locked buzz */
	int				last_odo_count;						/* detect odometer count changes */
	qboolean		odo_count_valid;					/* false until first drawn frame after menu open */

	/* Active Vote HUD Pawn-O-Matic split-flap transition state */
	int				hud_flap_start_ms;					/* cls.realtime when HUD subject card started flipping */
	int				hud_last_status;					/* last vote status observed by HUD card */
	char			hud_last_desc[KP_VOTE_DESC_LEN];	/* last vote description observed by HUD card */
	char			hud_odo_cur[4];						/* current displayed countdown odometer digits */
	char			hud_odo_old[4];						/* previous digit per slot while flipping down */
	int				hud_odo_flip_ms[4];					/* cls.realtime when digit slot i started flipping */
	int				hud_odo_ndig;						/* active odometer digit count (0 = uninitialized) */
	int				hud_odo_freeze_ms;					/* >0 only during cl_vote_test odo_flip inspection */

	/* Mouse state in virtual ConScale coordinates */
	float			cursor_x;
	float			cursor_y;
	qboolean		cursor_valid;
	qboolean		cursor_draw_custom;
} cl_vote_state_t;

static cl_vote_state_t	cl_vote;
static cvar_t			*cl_vote_menu = NULL;
static cvar_t			*cl_vote_key_cvars[CL_VKEY_COUNT] = { NULL, NULL, NULL, NULL };

static const char *const cl_vote_key_cvar_names[CL_VKEY_COUNT] = {
	"cl_vote_key_menu",
	"cl_vote_key_yes",
	"cl_vote_key_no",
	"cl_vote_key_abstain"
};

static const char *const cl_vote_key_defaults[CL_VKEY_COUNT] = {
	"F4",
	"F1",
	"F2",
	"F3"
};

static void CL_Vote_EnsureKeyCvars (void)
{
	int i;

	for (i = 0; i < CL_VKEY_COUNT; i++)
	{
		if (!cl_vote_key_cvars[i])
			cl_vote_key_cvars[i] = Cvar_Get ((char *)cl_vote_key_cvar_names[i],
				(char *)cl_vote_key_defaults[i], CVAR_ARCHIVE);
	}
}

int CL_Vote_GetKey (int slot)
{
	const char *s;
	int k;

	if (slot < 0 || slot >= CL_VKEY_COUNT)
		return -1;
	CL_Vote_EnsureKeyCvars ();
	if (!cl_vote_key_cvars[slot] || !cl_vote_key_cvars[slot]->string)
		return -1;
	s = cl_vote_key_cvars[slot]->string;
	while (*s == ' ' || *s == '\t')
		s++;
	if (!s[0])
		return -1;
	k = Key_StringToKeynum ((char *)s);
	return CL_VoteKey_Normalize (k);
}

qboolean CL_Vote_SetKey (int slot, int keynum, qboolean *out_clear_regular)
{
	int cur[CL_VKEY_COUNT];
	int clear_reg = 0;
	const char *kstr;
	int i;

	if (out_clear_regular)
		*out_clear_regular = false;
	if (slot < 0 || slot >= CL_VKEY_COUNT)
		return false;
	CL_Vote_EnsureKeyCvars ();

	for (i = 0; i < CL_VKEY_COUNT; i++)
		cur[i] = CL_Vote_GetKey (i);

	if (!CL_VoteKey_Assign (cur, slot, keynum, &clear_reg))
		return false;

	kstr = Key_KeynumToString (cur[slot]);
	if (!kstr || !kstr[0] || kstr[0] == '<')
		return false;

	for (i = 0; i < CL_VKEY_COUNT; i++)
	{
		if (i == slot)
			Cvar_Set ((char *)cl_vote_key_cvar_names[i], (char *)kstr);
		else if (cur[i] < 0 && cl_vote_key_cvars[i] && cl_vote_key_cvars[i]->string[0])
			Cvar_Set ((char *)cl_vote_key_cvar_names[i], "");
	}

	if (out_clear_regular)
		*out_clear_regular = clear_reg ? true : false;
	return true;
}

void CL_Vote_ClearKey (int slot)
{
	if (slot < 0 || slot >= CL_VKEY_COUNT)
		return;
	CL_Vote_EnsureKeyCvars ();
	Cvar_Set ((char *)cl_vote_key_cvar_names[slot], "");
}

void CL_Vote_OnRegularKeyBound (int keynum)
{
	int cur[CL_VKEY_COUNT];
	int i;

	CL_Vote_EnsureKeyCvars ();
	for (i = 0; i < CL_VKEY_COUNT; i++)
		cur[i] = CL_Vote_GetKey (i);
	if (CL_VoteKey_OnRegularBound (cur, keynum))
	{
		if (cur[CL_VKEY_MENU] < 0)
			Cvar_Set ((char *)cl_vote_key_cvar_names[CL_VKEY_MENU], "");
	}
}

qboolean CL_Vote_ControlsVisible (void)
{
	return KP_OptEnabled ("cl_vote_menu") ? true : false;
}

static void CL_Vote_FormatSlotHudButton (int slot, const char *action_text, char *out, size_t out_sz)
{
	char klbl[16];
	int k = CL_Vote_GetKey (slot);

	klbl[0] = 0;
	if (k > 0)
		CL_VoteKey_FormatHudLabel (Key_KeynumToString (k), klbl, (int)sizeof(klbl));
	if (klbl[0])
		Com_sprintf (out, (int)out_sz, "[%s] %s", klbl, action_text);
	else
		Com_sprintf (out, (int)out_sz, "%s", action_text);
}

/* Persistent live public server cache (survives map changes / server transitions) */
typedef struct
{
	kp_vote_server_t	info;
	netadr_t			adr;
} vote_server_entry_t;

static vote_server_entry_t	vote_servers[KP_VOTE_MAX_SERVERS];
static int					vote_server_count = 0;
static int					vote_server_last_refresh_ms = -60000;
static int					vote_server_refresh_until_ms = 0;
static char					vote_status_server[MAX_OSPATH];
static qboolean				vote_status_legacy = false;
static char					vote_status_info[MAX_INFO_STRING];

static qboolean VoteStrContainsCI (const char *hay, const char *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		if (Q_strncasecmp ((char *)hay, (char *)needle, (int)nlen) == 0)
			return true;
	}
	return false;
}

static qboolean VoteGametypeSupportsLegacyVote (const char *gt)
{
	if (!gt || !gt[0])
		return false;
	return (VoteStrContainsCI (gt, "monkey")
		|| VoteStrContainsCI (gt, "compbot")
		|| VoteStrContainsCI (gt, "crash")
		|| VoteStrContainsCI (gt, "botmatch")
		|| VoteStrContainsCI (gt, "bagman")) ? true : false;
}

static qboolean CL_Vote_IsSingleplayer (void)
{
	if (cl.attractloop)
		return true;
	if (Com_ServerState () && (Cvar_VariableValue ("maxclients") <= 1.0f || (int)Cvar_VariableValue ("deathmatch") == 0))
		return true;
	return false;
}

void CL_Vote_ObserveServerInfo (const char *info)
{
	const char *gt, *mod;

	if (!info || !cls.servername[0])
		return;
	gt = Info_ValueForKey ((char *)info, "gametype");
	mod = Info_ValueForKey ((char *)info, "game");
	if (!mod || !mod[0])
		mod = Info_ValueForKey ((char *)info, "mod");
	strncpy (vote_status_server, cls.servername, sizeof(vote_status_server) - 1);
	vote_status_server[sizeof(vote_status_server) - 1] = 0;
	strncpy (vote_status_info, info, sizeof(vote_status_info) - 1);
	vote_status_info[sizeof(vote_status_info) - 1] = 0;
	vote_status_legacy = (VoteGametypeSupportsLegacyVote (gt) || VoteGametypeSupportsLegacyVote (mod)) ? true : false;
	if (vote_status_legacy)
		cl_vote.server_legacy_vote = true;
}

static void CL_Vote_ClearNumEdit (void)
{
	cl_vote.num_edit_active = false;
	cl_vote.num_edit_idx = -1;
	cl_vote.num_buf[0] = 0;
	cl_vote.num_len = 0;
	cl_vote.num_err[0] = 0;
}

static void CL_Vote_GetLiveCvarStr (const char *cvar, const char *fallback, char *out, int out_sz)
{
	if (!out || out_sz <= 0)
		return;
	out[0] = 0;
	if (!cvar || !cvar[0])
	{
		if (fallback)
		{
			strncpy (out, fallback, (size_t)(out_sz - 1));
			out[out_sz - 1] = 0;
		}
		return;
	}

	if (Com_ServerState () != 0)
	{
		cvar_t *v = Cvar_FindVar ((char *)cvar);
		if (v && v->string && v->string[0])
		{
			strncpy (out, v->string, (size_t)(out_sz - 1));
			out[out_sz - 1] = 0;
			return;
		}
		if (Q_stricmp (cvar, "sv_reload_cancel") == 0)
		{
			v = Cvar_FindVar ("g_weapon_cancel");
			if (v && v->string && v->string[0])
			{
				strncpy (out, v->string, (size_t)(out_sz - 1));
				out[out_sz - 1] = 0;
				return;
			}
		}
	}
	else
	{
		if (KP_OptGetRemote (cvar, out, out_sz) && out[0])
			return;
		if (Q_stricmp (cvar, "sv_reload_cancel") == 0
			&& KP_OptGetRemote ("g_weapon_cancel", out, out_sz) && out[0])
			return;
		if (Q_stricmp (cvar, "jb_skill") == 0 && cl_vote.bot_skill_known)
		{
			Com_sprintf (out, out_sz, "%.2f", cl_vote.bot_skill);
			return;
		}
		if (Q_stricmp (cvar, "jb_chat") == 0 && cl_vote.bot_chat_known)
		{
			Com_sprintf (out, out_sz, "%d", cl_vote.bot_chat ? 1 : 0);
			return;
		}
		if (Q_stricmp (cvar, "jb_min_players") == 0 && cl_vote.bot_target_known)
		{
			Com_sprintf (out, out_sz, "%d", cl_vote.bot_target_count);
			return;
		}
		if (vote_status_info[0] && cls.servername[0] && Q_stricmp (cls.servername, vote_status_server) == 0)
		{
			const char *iv = Info_ValueForKey (vote_status_info, (char *)cvar);
			if (iv && iv[0])
			{
				strncpy (out, iv, (size_t)(out_sz - 1));
				out[out_sz - 1] = 0;
				return;
			}
		}
	}

	if (fallback)
	{
		strncpy (out, fallback, (size_t)(out_sz - 1));
		out[out_sz - 1] = 0;
	}
}

static int CL_Vote_GetLiveBool (const char *cvar, int fallback_on)
{
	char buf[32];
	CL_Vote_GetLiveCvarStr (cvar, fallback_on ? "1" : "0", buf, sizeof(buf));
	return (atof (buf) != 0.0) ? 1 : 0;
}

static float CL_Vote_GetLiveFloat (const char *cvar, float fallback_val)
{
	char buf[32], fbuf[32];
	Com_sprintf (fbuf, sizeof(fbuf), "%g", fallback_val);
	CL_Vote_GetLiveCvarStr (cvar, fbuf, buf, sizeof(buf));
	return (float)atof (buf);
}

static int CL_Vote_GetBotSkillTier (void)
{
	return KP_Vote_BotSkillTierFromFloat (CL_Vote_GetLiveFloat ("jb_skill", 1.0f));
}

static void VoteCopyStr (char *dst, const char *src, size_t dst_size)
{
	if (!dst || dst_size == 0)
		return;
	if (!src)
	{
		dst[0] = 0;
		return;
	}
	strncpy (dst, src, dst_size - 1);
	dst[dst_size - 1] = 0;
}

static int VoteCharStep (void)
{
	return (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
}

static void VoteDrawText (int x, int y, const char *s, int max_chars, const float *rgb)
{
	int step = VoteCharStep ();
	int i = 0;

	if (!s)
		return;
	while (s[i] && (max_chars <= 0 || i < max_chars))
	{
		int ch = (unsigned char)s[i] & 0x7f;
		if (rgb && re.DrawCharColor)
			re.DrawCharColor (x + i * step, y, ch, rgb);
		else
			re.DrawChar (x + i * step, y, ch);
		i++;
	}
}

static void VoteDrawTextEllipsis (int x, int y, const char *s, int max_chars, const float *rgb)
{
	char buf[256];
	int len;

	if (!s || max_chars <= 0)
		return;
	len = (int)strlen (s);
	if (len <= max_chars)
	{
		VoteDrawText (x, y, s, max_chars, rgb);
		return;
	}
	if (max_chars >= (int)sizeof(buf))
		max_chars = (int)sizeof(buf) - 1;
	if (max_chars <= 3)
	{
		VoteDrawText (x, y, s, max_chars, rgb);
		return;
	}
	memcpy (buf, s, (size_t)(max_chars - 3));
	buf[max_chars - 3] = '.';
	buf[max_chars - 2] = '.';
	buf[max_chars - 1] = '.';
	buf[max_chars] = 0;
	VoteDrawText (x, y, buf, max_chars, rgb);
}

/* Smooth vertical RGBA gradient quad (falls back cleanly on stock ref_gl) */
static void VoteDrawVertGradRect (int x, int y, int w, int h,
	float r0, float g0, float b0, float a0,
	float r1, float g1, float b1, float a1)
{
	if (w <= 0 || h <= 0)
		return;
	if (re.DrawQuadRGBA)
	{
		float xy[8];
		float rgba[16];
		xy[0] = (float)x;       xy[1] = (float)y;
		xy[2] = (float)(x + w); xy[3] = (float)y;
		xy[4] = (float)(x + w); xy[5] = (float)(y + h);
		xy[6] = (float)x;       xy[7] = (float)(y + h);
		rgba[0]  = r0; rgba[1]  = g0; rgba[2]  = b0; rgba[3]  = a0;
		rgba[4]  = r0; rgba[5]  = g0; rgba[6]  = b0; rgba[7]  = a0;
		rgba[8]  = r1; rgba[9]  = g1; rgba[10] = b1; rgba[11] = a1;
		rgba[12] = r1; rgba[13] = g1; rgba[14] = b1; rgba[15] = a1;
		re.DrawQuadRGBA (xy, rgba);
	}
	else
	{
		re.DrawFillRGBAlpha (x, y, w, h,
			(r0 + r1) * 0.5f, (g0 + g1) * 0.5f, (b0 + b1) * 0.5f, (a0 + a1) * 0.5f);
	}
}

/* Persistent client-side map play counts (fallback for offline / non-KPX servers) */
typedef struct
{
	char	bsp[KP_VOTE_BSP_LEN];
	int		plays;
} cl_vote_play_t;

static cl_vote_play_t	cl_vote_local_plays[KP_VOTE_MAX_MAPS];
static int				cl_vote_local_play_count = 0;
static char				cl_vote_local_plays_gdir[MAX_OSPATH];
static qboolean			cl_vote_local_plays_loaded = false;
static char				cl_vote_last_counted_map[KP_VOTE_BSP_LEN];

static void CL_Vote_LoadLocalMapPlays (void)
{
	const char	*gdir = FS_Gamedir ();
	char		path[MAX_OSPATH];
	FILE		*f;
	char		line[160];

	if (!gdir || !gdir[0])
		return;
	if (cl_vote_local_plays_loaded && strcmp (cl_vote_local_plays_gdir, gdir) == 0)
		return;

	cl_vote_local_play_count = 0;
	VoteCopyStr (cl_vote_local_plays_gdir, gdir, sizeof(cl_vote_local_plays_gdir));
	cl_vote_local_plays_loaded = true;

	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", gdir);
	f = FS_fopen (path, "r");
	if (!f)
		return;
	while (fgets (line, sizeof(line), f) && cl_vote_local_play_count < KP_VOTE_MAX_MAPS)
	{
		char bsp[KP_VOTE_BSP_LEN];
		int cnt = 0, i;
		qboolean found = false;
		if (sscanf (line, "%63s %d", bsp, &cnt) != 2 || cnt <= 0)
			continue;
		for (i = 0; i < cl_vote_local_play_count; i++)
		{
			if (Q_stricmp (cl_vote_local_plays[i].bsp, bsp) == 0)
			{
				if (cnt > cl_vote_local_plays[i].plays)
					cl_vote_local_plays[i].plays = cnt;
				found = true;
				break;
			}
		}
		if (!found)
		{
			VoteCopyStr (cl_vote_local_plays[cl_vote_local_play_count].bsp, bsp, KP_VOTE_BSP_LEN);
			cl_vote_local_plays[cl_vote_local_play_count].plays = cnt;
			cl_vote_local_play_count++;
		}
	}
	fclose (f);
}

static void CL_Vote_SaveLocalMapPlays (void)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		i;

	if (!cl_vote_local_plays_loaded || !cl_vote_local_plays_gdir[0])
		return;
	Com_sprintf (path, sizeof(path), "%s/kpx_mapplays.dat", cl_vote_local_plays_gdir);
	FS_CreatePath (path);
	f = FS_fopen (path, "w");
	if (!f)
		return;
	for (i = 0; i < cl_vote_local_play_count; i++)
	{
		if (cl_vote_local_plays[i].bsp[0] && cl_vote_local_plays[i].plays > 0)
			fprintf (f, "%s %d\n", cl_vote_local_plays[i].bsp, cl_vote_local_plays[i].plays);
	}
	fclose (f);
}

static void CL_Vote_ObserveActiveMap (void)
{
	const char	*cs;
	const char	*slash, *dot;
	char		bsp[KP_VOTE_BSP_LEN];
	size_t		len;
	int			i;

	if (cls.state != ca_active || !cl.configstrings)
		return;
	/* When hosting locally, sv_vote.c already increments <gamedir>/kpx_mapplays.dat */
	if (Com_ServerState () != 0)
		return;
	cs = cl.configstrings[CL_CS_MODELS () + 1];
	if (!cs || !cs[0])
		return;
	slash = strrchr (cs, '/');
	if (!slash)
		slash = strrchr (cs, '\\');
	cs = slash ? (slash + 1) : cs;
	dot = strrchr (cs, '.');
	len = dot ? (size_t)(dot - cs) : strlen (cs);
	if (len == 0 || len >= sizeof(bsp))
		return;
	memcpy (bsp, cs, len);
	bsp[len] = 0;

	if (Q_stricmp (cl_vote_last_counted_map, bsp) == 0)
		return;
	VoteCopyStr (cl_vote_last_counted_map, bsp, sizeof(cl_vote_last_counted_map));

	CL_Vote_LoadLocalMapPlays ();
	for (i = 0; i < cl_vote_local_play_count; i++)
	{
		if (Q_stricmp (cl_vote_local_plays[i].bsp, bsp) == 0)
		{
			cl_vote_local_plays[i].plays++;
			CL_Vote_SaveLocalMapPlays ();
			return;
		}
	}
	if (cl_vote_local_play_count < KP_VOTE_MAX_MAPS)
	{
		VoteCopyStr (cl_vote_local_plays[cl_vote_local_play_count].bsp, bsp, KP_VOTE_BSP_LEN);
		cl_vote_local_plays[cl_vote_local_play_count].plays = 1;
		cl_vote_local_play_count++;
		CL_Vote_SaveLocalMapPlays ();
	}
}

static void CL_Vote_ApplyLocalMapPlays (void)
{
	int	i, j;

	if (cl_vote.maps_have_server_plays || cl_vote.map_count <= 0)
		return;
	CL_Vote_LoadLocalMapPlays ();
	for (i = 0; i < cl_vote.map_count; i++)
	{
		int base = KP_Vote_BaselineMapPlays (cl_vote.maps[i].bsp);
		int local = 0;
		for (j = 0; j < cl_vote_local_play_count; j++)
		{
			if (Q_stricmp (cl_vote.maps[i].bsp, cl_vote_local_plays[j].bsp) == 0)
			{
				local = cl_vote_local_plays[j].plays;
				break;
			}
		}
		if (base + local > cl_vote.maps[i].plays)
			cl_vote.maps[i].plays = base + local;
	}
}

static void CL_Vote_ApplyLocalMapDatesFallback (void)
{
	int	i;

	if (cl_vote.maps_have_server_dates || cl_vote.maps_local_dates_filled || cl_vote.map_count <= 0)
		return;
	cl_vote.maps_local_dates_filled = true;
	for (i = 0; i < cl_vote.map_count; i++)
	{
		if (cl_vote.maps[i].mtime == 0u)
			FS_ReadBspMetaEx (cl_vote.maps[i].bsp, NULL, 0, NULL, &cl_vote.maps[i].mtime);
	}
}

static void CL_Vote_RebuildFilteredMaps (void)
{
	CL_Vote_ApplyLocalMapPlays ();
	KP_Vote_SortMaps (cl_vote.maps, cl_vote.map_count, cl_vote.map_sort_mode);
	cl_vote.filtered_count = KP_Vote_FilterMaps (cl_vote.maps, cl_vote.map_count,
		cl_vote.filter, cl_vote.filtered_idx, KP_VOTE_MAX_MAPS);
	if (cl_vote.filtered_count <= 0)
	{
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
	}
	else
	{
		if (cl_vote.sel >= cl_vote.filtered_count)
			cl_vote.sel = cl_vote.filtered_count - 1;
		if (cl_vote.sel < 0)
			cl_vote.sel = 0;
		if (cl_vote.scroll > cl_vote.sel)
			cl_vote.scroll = cl_vote.sel;
	}
}

static int VoteServerCmp (const void *a, const void *b)
{
	const vote_server_entry_t *sa = (const vote_server_entry_t *)a;
	const vote_server_entry_t *sb = (const vote_server_entry_t *)b;
	int pa = sa->info.players >= 0 ? sa->info.players : -1;
	int pb = sb->info.players >= 0 ? sb->info.players : -1;
	int r;

	/* Most populated servers first */
	if (pa != pb)
		return (pb > pa) ? 1 : -1;

	/* Lowest known ping next */
	if (sa->info.ping >= 0 && sb->info.ping >= 0 && sa->info.ping != sb->info.ping)
		return (sa->info.ping < sb->info.ping) ? -1 : 1;
	if (sa->info.ping >= 0 && sb->info.ping < 0)
		return -1;
	if (sa->info.ping < 0 && sb->info.ping >= 0)
		return 1;

	r = Q_stricmp (sa->info.name, sb->info.name);
	if (r != 0)
		return r;
	return Q_stricmp (sa->info.addr, sb->info.addr);
}

static qboolean CL_Vote_IsCurrentServer (const netadr_t *adr)
{
	if (!adr || cls.state < ca_connected)
		return false;
	return NET_CompareAdr (*adr, cls.netchan.remote_address);
}

static qboolean CL_Vote_ServerSupportsLegacyVote (void)
{
	int i;

	if (cl_vote.server_kpx)
		return false;
	if (cl_vote.server_legacy_vote || cl_vote.legacy_vote)
		return true;
	if (vote_status_legacy && cls.servername[0] && !Q_stricmp (cls.servername, vote_status_server))
		return true;
	if (!Com_ServerState () && cl.gamedir[0])
	{
		if (!Q_stricmp (cl.gamedir, "mmod")
			|| !Q_stricmp (cl.gamedir, "monkey")
			|| !Q_strncasecmp (cl.gamedir, "crash", 5)
			|| !Q_stricmp (cl.gamedir, "compbots")
			|| !Q_stricmp (cl.gamedir, "bm"))
			return true;
	}
	for (i = 0; i < vote_server_count; i++)
	{
		if (CL_Vote_IsCurrentServer (&vote_servers[i].adr))
		{
			if (VoteGametypeSupportsLegacyVote (vote_servers[i].info.gametype))
				return true;
			break;
		}
	}
	return false;
}

static void CL_Vote_RebuildFilteredServers (qboolean preserve_sel)
{
	char prev_addr[KP_VOTE_ADDR_LEN];
	int i;

	prev_addr[0] = 0;
	if (preserve_sel && cl_vote.srv_filtered_count > 0
		&& cl_vote.sel >= 0 && cl_vote.sel < cl_vote.srv_filtered_count)
	{
		int sidx = cl_vote.srv_filtered_idx[cl_vote.sel];
		if (sidx >= 0 && sidx < vote_server_count)
			VoteCopyStr (prev_addr, vote_servers[sidx].info.addr, sizeof(prev_addr));
	}

	cl_vote.srv_filtered_count = 0;
	for (i = 0; i < vote_server_count && cl_vote.srv_filtered_count < KP_VOTE_MAX_SERVERS; i++)
	{
		if (KP_Vote_ServerMatchesFilter (&vote_servers[i].info, cl_vote.filter))
			cl_vote.srv_filtered_idx[cl_vote.srv_filtered_count++] = i;
	}

	if (cl_vote.srv_filtered_count <= 0)
	{
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		return;
	}

	if (prev_addr[0])
	{
		for (i = 0; i < cl_vote.srv_filtered_count; i++)
		{
			if (Q_stricmp (vote_servers[cl_vote.srv_filtered_idx[i]].info.addr, prev_addr) == 0)
			{
				cl_vote.sel = i;
				break;
			}
		}
	}

	if (cl_vote.sel >= cl_vote.srv_filtered_count)
		cl_vote.sel = cl_vote.srv_filtered_count - 1;
	if (cl_vote.sel < 0)
		cl_vote.sel = 0;
	if (cl_vote.scroll > cl_vote.sel)
		cl_vote.scroll = cl_vote.sel;
}

void CL_Vote_ObserveServer (const netadr_t *adr, const char *hostname, const char *mapname,
	const char *gametype, int numplayers, int maxplayers, int ping)
{
	int i;
	vote_server_entry_t *e;
	const char *adr_str;
	char sel_addr[KP_VOTE_ADDR_LEN];

	if (!adr || adr->type == NA_LOOPBACK)
		return;
	adr_str = NET_AdrToString (*adr);
	if (!KP_Vote_ServerAddrSafe (adr_str))
		return;

	sel_addr[0] = 0;
	if (cl_vote.menu_open && cl_vote.screen == VMENU_SERVER
		&& cl_vote.srv_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.srv_filtered_count)
	{
		int sidx = cl_vote.srv_filtered_idx[cl_vote.sel];
		if (sidx >= 0 && sidx < vote_server_count)
			VoteCopyStr (sel_addr, vote_servers[sidx].info.addr, sizeof(sel_addr));
	}

	for (i = 0; i < vote_server_count; i++)
	{
		if (NET_CompareAdr (vote_servers[i].adr, *adr))
			break;
	}
	if (i == vote_server_count)
	{
		if (vote_server_count >= KP_VOTE_MAX_SERVERS)
			return;
		vote_server_count++;
		memset (&vote_servers[i], 0, sizeof(vote_servers[i]));
		vote_servers[i].info.players = -1;
		vote_servers[i].info.maxplayers = -1;
		vote_servers[i].info.ping = -1;
	}

	e = &vote_servers[i];
	e->adr = *adr;
	VoteCopyStr (e->info.addr, adr_str, sizeof(e->info.addr));
	KP_Vote_SanitizeText (hostname && hostname[0] ? hostname : adr_str, e->info.name, sizeof(e->info.name));
	if (!e->info.name[0])
		VoteCopyStr (e->info.name, adr_str, sizeof(e->info.name));
	KP_Vote_SanitizeText (mapname ? mapname : "", e->info.map, sizeof(e->info.map));
	KP_Vote_SanitizeText (gametype ? gametype : "", e->info.gametype, sizeof(e->info.gametype));
	if (numplayers >= 0)
		e->info.players = numplayers;
	if (maxplayers >= 0)
		e->info.maxplayers = maxplayers;
	if (ping >= 0)
		e->info.ping = ping;

	if (vote_server_count > 1)
		qsort (vote_servers, (size_t)vote_server_count, sizeof(vote_servers[0]), VoteServerCmp);

	if (cl_vote.menu_open && cl_vote.screen == VMENU_SERVER)
	{
		CL_Vote_RebuildFilteredServers (false);
		if (sel_addr[0])
		{
			for (i = 0; i < cl_vote.srv_filtered_count; i++)
			{
				if (Q_stricmp (vote_servers[cl_vote.srv_filtered_idx[i]].info.addr, sel_addr) == 0)
				{
					cl_vote.sel = i;
					break;
				}
			}
		}
	}
}

static void CL_Vote_RefreshServers (qboolean force)
{
	int now = Sys_Milliseconds ();

	if (!force && vote_server_count > 0 && now - vote_server_last_refresh_ms < 5000)
		return;
	vote_server_last_refresh_ms = now;
	vote_server_refresh_until_ms = now + 2200;
	CL_RefreshPublicServers ();
}

static int CL_Vote_DetectClientMode (void)
{
	const char *sb = cl.configstrings[CS_STATUSBAR];
	const char *map_cs = cl.configstrings[CS_MODELS + 1];

	/* Bagman: MonkeyMod/Kingpin Bagman statusbar always includes "bagcash" */
	if (sb && strstr (sb, "bagcash"))
		return 2;
	if (Com_ServerState () && (int)Cvar_VariableValue ("deathmatch") != 0 && (int)Cvar_VariableValue ("teamplay") == 1)
		return 2;
	if (sb && strstr (sb, "teams") && map_cs
		&& (Q_strncasecmp (map_cs, "maps/team_", 10) == 0 || Q_strncasecmp (map_cs, "maps/bm_", 8) == 0))
		return 2;

	/* Deathmatch / Team Deathmatch */
	if ((int)Cvar_VariableValue ("deathmatch") != 0)
		return 1;
	if (sb && (strstr (sb, "teams") || strstr (sb, "frags")))
		return 1;
	if (!Com_ServerState ())
		return 1;

	return 0;	/* Singleplayer */
}

static int CL_Vote_IsKpq2Active (void)
{
	const char *gdir = (!Com_ServerState () && cl.gamedir[0]) ? cl.gamedir : FS_Gamedir ();
	return KP_Vote_IsKpq2Gamedir (gdir);
}

static void CL_Vote_AddLegacyMap (const char *bsp)
{
	int i;
	kp_vote_map_t *m;
	kp_vote_catalog_info_t cat;

	if (!bsp || !bsp[0] || cl_vote.map_count >= KP_VOTE_MAX_MAPS)
		return;
	if (KP_Vote_IsKpq2Map (bsp) && !CL_Vote_IsKpq2Active ())
		return;
	for (i = 0; i < cl_vote.map_count; i++)
	{
		if (Q_stricmp (cl_vote.maps[i].bsp, bsp) == 0)
			return;
	}

	m = &cl_vote.maps[cl_vote.map_count++];
	memset (m, 0, sizeof(*m));
	VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
	/* Pre-fill instantly from read-only catalog with zero disk I/O (works even for un-downloaded maps);
	   only fall back to local BSP header read for unknown custom maps. */
	if (KP_Vote_LookupCatalog (m->bsp, &cat))
	{
		VoteCopyStr (m->title, cat.title, sizeof(m->title));
		m->flags = cat.flags;
		m->plays = cat.base_plays;
		m->mtime = cat.base_mtime;
	}
	else
	{
		FS_ReadBspMetaEx (bsp, m->title, sizeof(m->title), &m->flags, &m->mtime);
		m->mtime = KP_Vote_SanitizeMtime (m->mtime);
		m->plays = 0;
	}
}

/* ---- Per-server client maplist cache (in-memory across map changes + <gamedir>/kpx_srvmaps.cache) ---- */

typedef struct
{
	char			server_key[128];
	char			gamedir[64];
	unsigned int	hash;
	int				map_count;
	kp_vote_map_t	maps[KP_VOTE_MAX_MAPS];
} cl_vote_srvcache_t;

static cl_vote_srvcache_t	cl_vote_memcache;

#define CL_VOTE_SRVCACHE_MAX_DISK	8

static void CL_Vote_GetServerCacheKeys (char *out_srv, int srv_sz, char *out_gdir, int gdir_sz)
{
	const char *s;
	const char *g;
	int i;

	if (out_srv && srv_sz > 0)
	{
		s = (Com_ServerState () != 0) ? "local" : (cls.servername[0] ? cls.servername : "local");
		i = 0;
		while (*s && i + 1 < srv_sz)
		{
			char c = *s++;
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				c = '_';
			out_srv[i++] = (char)tolower ((unsigned char)c);
		}
		out_srv[i] = 0;
	}

	if (out_gdir && gdir_sz > 0)
	{
		const char *end, *seg;
		g = (!Com_ServerState () && cl.gamedir[0]) ? cl.gamedir : FS_Gamedir ();
		if (!g || !g[0])
			g = "main";
		end = g + strlen (g);
		while (end > g && (end[-1] == '/' || end[-1] == '\\'))
			end--;
		seg = end;
		while (seg > g && seg[-1] != '/' && seg[-1] != '\\')
			seg--;
		i = 0;
		while (seg < end && i + 1 < gdir_sz)
		{
			char c = *seg++;
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				c = '_';
			out_gdir[i++] = (char)tolower ((unsigned char)c);
		}
		if (i == 0)
		{
			VoteCopyStr (out_gdir, "main", (size_t)gdir_sz);
		}
		else
			out_gdir[i] = 0;
	}
}

static unsigned int CL_Vote_FindCachedHash (void)
{
	char srv_key[128], gdir_key[64], path[MAX_OSPATH], line[256];
	const char *gdir = FS_Gamedir ();
	FILE *f;

	CL_Vote_GetServerCacheKeys (srv_key, sizeof(srv_key), gdir_key, sizeof(gdir_key));
	if (cl_vote_memcache.hash != 0u && cl_vote_memcache.map_count > 0
		&& strcmp (cl_vote_memcache.server_key, srv_key) == 0
		&& strcmp (cl_vote_memcache.gamedir, gdir_key) == 0)
		return cl_vote_memcache.hash;

	if (!gdir || !gdir[0])
		return 0u;
	Com_sprintf (path, sizeof(path), "%s/kpx_srvmaps.cache", gdir);
	f = FS_fopen (path, "r");
	if (!f)
		return 0u;

	while (fgets (line, sizeof(line), f))
	{
		char f_srv[128], f_gdir[64];
		unsigned int f_hash = 0u;
		int f_cnt = 0;
		if (line[0] == '@' && strncmp (line, "@srv ", 5) == 0
			&& sscanf (line + 5, "%127s %63s %x %d", f_srv, f_gdir, &f_hash, &f_cnt) == 4)
		{
			if (f_hash != 0u && f_cnt > 0 && strcmp (f_srv, srv_key) == 0 && strcmp (f_gdir, gdir_key) == 0)
			{
				fclose (f);
				return f_hash;
			}
		}
	}
	fclose (f);
	return 0u;
}

static qboolean CL_Vote_TryLoadServerCache (unsigned int want_hash)
{
	char srv_key[128], gdir_key[64], path[MAX_OSPATH], line[320];
	const char *gdir = FS_Gamedir ();
	FILE *f;
	qboolean in_match = false;
	int loaded = 0;

	if (want_hash == 0u)
		return false;

	CL_Vote_GetServerCacheKeys (srv_key, sizeof(srv_key), gdir_key, sizeof(gdir_key));
	if (cl_vote_memcache.hash == want_hash && cl_vote_memcache.map_count > 0
		&& strcmp (cl_vote_memcache.server_key, srv_key) == 0
		&& strcmp (cl_vote_memcache.gamedir, gdir_key) == 0)
	{
		cl_vote.map_count = cl_vote_memcache.map_count;
		memcpy (cl_vote.maps, cl_vote_memcache.maps, sizeof(kp_vote_map_t) * (size_t)cl_vote.map_count);
		return true;
	}

	if (!gdir || !gdir[0])
		return false;
	Com_sprintf (path, sizeof(path), "%s/kpx_srvmaps.cache", gdir);
	f = FS_fopen (path, "r");
	if (!f)
		return false;

	while (fgets (line, sizeof(line), f))
	{
		size_t ll = strlen (line);
		while (ll > 0 && (line[ll - 1] == '\n' || line[ll - 1] == '\r'))
			line[--ll] = 0;
		if (ll == 0 || line[0] == '#')
			continue;

		if (line[0] == '@' && strncmp (line, "@srv ", 5) == 0)
		{
			char f_srv[128], f_gdir[64];
			unsigned int f_hash = 0u;
			int f_cnt = 0;
			if (in_match)
				break;
			if (sscanf (line + 5, "%127s %63s %x %d", f_srv, f_gdir, &f_hash, &f_cnt) == 4
				&& f_hash == want_hash && f_cnt > 0
				&& strcmp (f_srv, srv_key) == 0 && strcmp (f_gdir, gdir_key) == 0)
			{
				in_match = true;
				loaded = 0;
			}
			continue;
		}

		if (!in_match || loaded >= KP_VOTE_MAX_MAPS)
			continue;

		{
			kp_vote_map_t *m = &cl_vote_memcache.maps[loaded];
			kp_vote_catalog_info_t cat;
			char *tab1 = strchr (line, '\t');

			memset (m, 0, sizeof(*m));
			if (!tab1)
			{
				VoteCopyStr (m->bsp, line, sizeof(m->bsp));
				if (KP_Vote_LookupCatalog (m->bsp, &cat))
				{
					VoteCopyStr (m->title, cat.title, sizeof(m->title));
					m->flags = cat.flags;
					m->plays = cat.base_plays;
					m->mtime = cat.base_mtime;
				}
			}
			else
			{
				char *tab2, *tab3;
				*tab1++ = 0;
				VoteCopyStr (m->bsp, line, sizeof(m->bsp));
				tab2 = strchr (tab1, '\t');
				if (tab2)
				{
					*tab2++ = 0;
					VoteCopyStr (m->title, tab1, sizeof(m->title));
					tab3 = strchr (tab2, '\t');
					if (tab3)
					{
						*tab3++ = 0;
						m->plays = atoi (tab2);
						m->mtime = KP_Vote_SanitizeMtime ((unsigned int)strtoul (tab3, NULL, 10));
					}
					else
					{
						m->plays = atoi (tab2);
					}
				}
				else
				{
					VoteCopyStr (m->title, tab1, sizeof(m->title));
				}
			}
			if (m->bsp[0] && !(KP_Vote_IsKpq2Map (m->bsp) && !CL_Vote_IsKpq2Active ()))
				loaded++;
		}
	}
	fclose (f);

	if (in_match && loaded > 0)
	{
		KP_Vote_SortMaps (cl_vote_memcache.maps, loaded, KP_MAPSORT_ALPHA);
		if (KP_Vote_HashMapList (cl_vote_memcache.maps, loaded) == want_hash)
		{
			VoteCopyStr (cl_vote_memcache.server_key, srv_key, sizeof(cl_vote_memcache.server_key));
			VoteCopyStr (cl_vote_memcache.gamedir, gdir_key, sizeof(cl_vote_memcache.gamedir));
			cl_vote_memcache.hash = want_hash;
			cl_vote_memcache.map_count = loaded;
			cl_vote.map_count = loaded;
			memcpy (cl_vote.maps, cl_vote_memcache.maps, sizeof(kp_vote_map_t) * (size_t)loaded);
			return true;
		}
	}
	return false;
}

static void CL_Vote_SaveServerCache (unsigned int hash)
{
	char srv_key[128], gdir_key[64], path[MAX_OSPATH];
	const char *gdir = FS_Gamedir ();
	char *old_buf = NULL;
	size_t old_len = 0;
	FILE *f;
	int i;

	if (!cl_vote.server_kpx || cl_vote.map_count <= 0 || hash == 0u)
		return;

	CL_Vote_GetServerCacheKeys (srv_key, sizeof(srv_key), gdir_key, sizeof(gdir_key));
	VoteCopyStr (cl_vote_memcache.server_key, srv_key, sizeof(cl_vote_memcache.server_key));
	VoteCopyStr (cl_vote_memcache.gamedir, gdir_key, sizeof(cl_vote_memcache.gamedir));
	cl_vote_memcache.hash = hash;
	cl_vote_memcache.map_count = cl_vote.map_count;
	memcpy (cl_vote_memcache.maps, cl_vote.maps, sizeof(kp_vote_map_t) * (size_t)cl_vote.map_count);
	/* Always persist in canonical alphabetical order so CRC32 matches server's sorted maplist */
	KP_Vote_SortMaps (cl_vote_memcache.maps, cl_vote_memcache.map_count, KP_MAPSORT_ALPHA);

	if (!gdir || !gdir[0])
		return;
	Com_sprintf (path, sizeof(path), "%s/kpx_srvmaps.cache", gdir);

	/* Preserve up to (CL_VOTE_SRVCACHE_MAX_DISK - 1) other servers' cached blocks */
	f = FS_fopen (path, "rb");
	if (f)
	{
		long sz;
		fseek (f, 0, SEEK_END);
		sz = ftell (f);
		if (sz > 0 && sz < 512 * 1024)
		{
			fseek (f, 0, SEEK_SET);
			old_buf = (char *)malloc ((size_t)sz + 1);
			if (old_buf)
			{
				old_len = fread (old_buf, 1, (size_t)sz, f);
				old_buf[old_len] = 0;
			}
		}
		fclose (f);
	}

	FS_CreatePath (path);
	f = FS_fopen (path, "w");
	if (!f)
	{
		free (old_buf);
		return;
	}

	fprintf (f, "# kpx_srvmaps v1\n");
	fprintf (f, "@srv %s %s %08x %d\n", srv_key, gdir_key, hash, cl_vote_memcache.map_count);
	for (i = 0; i < cl_vote_memcache.map_count; i++)
	{
		const kp_vote_map_t *m = &cl_vote_memcache.maps[i];
		kp_vote_catalog_info_t cat;
		if (KP_Vote_LookupCatalog (m->bsp, &cat)
			&& strcmp (m->title, cat.title) == 0
			&& m->plays == cat.base_plays
			&& m->mtime == cat.base_mtime)
		{
			fprintf (f, "%s\n", m->bsp);
		}
		else
		{
			fprintf (f, "%s\t%s\t%d\t%u\n", m->bsp, m->title, m->plays, m->mtime);
		}
	}

	if (old_buf)
	{
		const char *p = old_buf;
		int kept_blocks = 0;
		qboolean copy_block = false;
		while (*p)
		{
			const char *eol = p;
			size_t ll;
			while (*eol && *eol != '\n' && *eol != '\r')
				eol++;
			ll = (size_t)(eol - p);
			if (ll > 5 && strncmp (p, "@srv ", 5) == 0)
			{
				char hdr[256], o_srv[128], o_gdir[64];
				unsigned int o_hash = 0u;
				int o_cnt = 0;
				size_t clen = ll < sizeof(hdr) - 1 ? ll : sizeof(hdr) - 1;
				memcpy (hdr, p, clen);
				hdr[clen] = 0;
				copy_block = false;
				if (kept_blocks < CL_VOTE_SRVCACHE_MAX_DISK - 1
					&& sscanf (hdr + 5, "%127s %63s %x %d", o_srv, o_gdir, &o_hash, &o_cnt) == 4
					&& !(strcmp (o_srv, srv_key) == 0 && strcmp (o_gdir, gdir_key) == 0))
				{
					copy_block = true;
					kept_blocks++;
				}
			}
			if (copy_block && ll > 0 && p[0] != '#')
			{
				fwrite (p, 1, ll, f);
				fputc ('\n', f);
			}
			p = eol;
			while (*p == '\r' || *p == '\n')
				p++;
		}
		free (old_buf);
	}
	fclose (f);
}

static void CL_Vote_SendStringCmd (const char *cmd);

static void CL_Vote_RequestKpxMaps (void)
{
	unsigned int cached_hash = CL_Vote_FindCachedHash ();
	cl_vote.maps_requested = true;
	cl_vote.prefetch_sent = true;
	if (cached_hash != 0u)
		CL_Vote_SendStringCmd (va ("\x7fp vmaps 2 %08x", cached_hash));
	else
		CL_Vote_SendStringCmd ("\x7fp vmaps 2");
}

static void CL_Vote_TickPrefetch (void)
{
	if (cls.state != ca_active || cl.attractloop)
	{
		cl_vote.spawn_active_ms = 0;
		return;
	}
	if (!cl_vote.server_kpx || !cl_vote.server_allow_vote)
		return;
	if (cl_vote.maps_ready || cl_vote.maps_requested || cl_vote.prefetch_sent)
		return;
	if (cl_vote.spawn_active_ms == 0)
	{
		cl_vote.spawn_active_ms = cls.realtime;
		return;
	}
	if (cls.realtime - cl_vote.spawn_active_ms < 1500)
		return;
	CL_Vote_RequestKpxMaps ();
}

static void CL_Vote_PopulateLocalFallbackMaps (void)
{
	static kp_vote_map_t all_maps[KP_VOTE_MAX_MAPS];
	int all_count = 0;
	int mode = CL_Vote_DetectClientMode ();
	char **files;
	int numfiles = 0, i;

	cl_vote.map_count = 0;
	cl_vote.legacy_ml_mode = mode;
	files = FS_ListFilesAll ("maps", "", ".bsp", &numfiles);
	if (files && numfiles > 1)
	{
		for (i = 0; i < numfiles - 1 && all_count < KP_VOTE_MAX_MAPS; i++)
		{
			char bsp[KP_VOTE_BSP_LEN];
			size_t len;
			kp_vote_map_t *m;

			if (!files[i])
				continue;
			VoteCopyStr (bsp, files[i], sizeof(bsp));
			len = strlen (bsp);
			if (len > 4 && Q_stricmp (bsp + len - 4, ".bsp") == 0)
				bsp[len - 4] = 0;
			if (!bsp[0])
				continue;
			if (KP_Vote_IsKpq2Map (bsp) && !CL_Vote_IsKpq2Active ())
				continue;

			m = &all_maps[all_count++];
			memset (m, 0, sizeof(*m));
			VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
			FS_ReadBspMetaEx (bsp, m->title, sizeof(m->title), &m->flags, &m->mtime);
			m->mtime = KP_Vote_SanitizeMtime (m->mtime);
			m->plays = KP_Vote_BaselineMapPlays (m->bsp);
		}
	}
	if (files)
	{
		for (i = 0; i < numfiles - 1; i++)
			free (files[i]);
		free (files);
	}

	if (mode == 2)
	{
		/* Bagman: only include Bagman maps (safebag/cash entities or team_/bm_ prefix) */
		for (i = 0; i < all_count && cl_vote.map_count < KP_VOTE_MAX_MAPS; i++)
		{
			if ((all_maps[i].flags & KP_MAPFLAG_BAGMAN)
				|| Q_strncasecmp (all_maps[i].bsp, "team_", 5) == 0
				|| Q_strncasecmp (all_maps[i].bsp, "bm_", 3) == 0)
				cl_vote.maps[cl_vote.map_count++] = all_maps[i];
		}
	}
	else if (mode == 1)
	{
		/* DM / Team DM: include DM maps */
		for (i = 0; i < all_count && cl_vote.map_count < KP_VOTE_MAX_MAPS; i++)
		{
			if (all_maps[i].flags & KP_MAPFLAG_DM)
				cl_vote.maps[cl_vote.map_count++] = all_maps[i];
		}
	}
	else
	{
		/* Singleplayer: allow all maps */
		for (i = 0; i < all_count && cl_vote.map_count < KP_VOTE_MAX_MAPS; i++)
			cl_vote.maps[cl_vote.map_count++] = all_maps[i];
	}

	/* Safety fallback if gamemode filter matched nothing */
	if (cl_vote.map_count == 0)
	{
		for (i = 0; i < all_count && cl_vote.map_count < KP_VOTE_MAX_MAPS; i++)
			cl_vote.maps[cl_vote.map_count++] = all_maps[i];
	}

	KP_Vote_SortMaps (cl_vote.maps, cl_vote.map_count, cl_vote.map_sort_mode);
	cl_vote.maps_ready = true;
	cl_vote.maps_requested = false;
	cl_vote.maps_from_fallback = true;
	cl_vote.maps_local_dates_filled = true;
	cl_vote.legacy_ml_state = 0;
	CL_Vote_RebuildFilteredMaps ();
}

static void CL_Vote_TickLegacyMapList (void)
{
	if (cl_vote.server_kpx || cl_vote.legacy_ml_state == 0)
		return;

	if (cl_vote.legacy_ml_state == 2)
	{
		/* Finalize after quiet period once all server maplist chunks have arrived */
		if (cls.realtime - cl_vote.legacy_ml_last_ms >= 650)
		{
			cl_vote.legacy_ml_state = 0;
			cl_vote.maps_requested = false;
			cl_vote.legacy_ml_mode = CL_Vote_DetectClientMode ();
			KP_Vote_SortMaps (cl_vote.maps, cl_vote.map_count, cl_vote.map_sort_mode);
			if (cl_vote.map_count > 0)
			{
				cl_vote.maps_ready = true;
				cl_vote.maps_from_fallback = false;
				CL_Vote_RebuildFilteredMaps ();
			}
			else
			{
				CL_Vote_PopulateLocalFallbackMaps ();
			}
		}
	}
	else if (cl_vote.legacy_ml_state == 1)
	{
		/* Server did not respond to "maplist" -> fall back to gamemode-filtered local maps */
		if (cls.realtime - cl_vote.legacy_ml_time >= 2000)
			CL_Vote_PopulateLocalFallbackMaps ();
	}
}

static int VoteBotCmp (const void *a, const void *b)
{
	const kp_vote_bot_t *ba = (const kp_vote_bot_t *)a;
	const kp_vote_bot_t *bb = (const kp_vote_bot_t *)b;
	int r = Q_stricmp ((char *)ba->name, (char *)bb->name);
	if (r != 0)
		return r;
	return Q_stricmp ((char *)ba->slug, (char *)bb->slug);
}

static void CL_Vote_RebuildFilteredBots (void)
{
	cl_vote.bot_filtered_count = KP_Vote_FilterBots (cl_vote.bots, cl_vote.bot_count,
		cl_vote.filter, cl_vote.bot_filtered_idx, KP_VOTE_MAX_BOTS);
	if (cl_vote.screen == VMENU_ADDBOT)
	{
		if (cl_vote.sel >= cl_vote.bot_filtered_count)
			cl_vote.sel = cl_vote.bot_filtered_count > 0 ? cl_vote.bot_filtered_count - 1 : 0;
		if (cl_vote.sel < 0)
			cl_vote.sel = 0;
		if (cl_vote.scroll > cl_vote.sel)
			cl_vote.scroll = cl_vote.sel;
	}
}

static unsigned int CL_Vote_HashActiveBots (void)
{
	int max_c = CL_MAX_CLIENTS ();
	int i;
	unsigned int h = 2166136261u;

	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	for (i = 0; i < max_c; i++)
	{
		const char *nm = cl.clientinfo[i].name;
		if (i == cl.playernum || !nm[0] || (nm[0] & 0x7f) != '+')
			continue;
		h ^= (unsigned int)(i + 1);
		h *= 16777619u;
		while (*nm)
		{
			h ^= (unsigned int)(unsigned char)*nm++;
			h *= 16777619u;
		}
	}
	return h;
}

static void CL_Vote_RebuildFilteredRemoveBots (void)
{
	cl_vote.rem_bot_filtered_count = KP_Vote_FilterBots (cl_vote.rem_bots, cl_vote.rem_bot_count,
		cl_vote.filter, cl_vote.rem_bot_filtered_idx, KP_VOTE_MAX_BOTS);
	if (cl_vote.screen == VMENU_REMOVEBOT)
	{
		if (cl_vote.sel >= cl_vote.rem_bot_filtered_count)
			cl_vote.sel = cl_vote.rem_bot_filtered_count > 0 ? cl_vote.rem_bot_filtered_count - 1 : 0;
		if (cl_vote.sel < 0)
			cl_vote.sel = 0;
		if (cl_vote.scroll > cl_vote.sel)
			cl_vote.scroll = cl_vote.sel;
	}
}

static void CL_Vote_RebuildActiveBots (void)
{
	int max_c = CL_MAX_CLIENTS ();
	int i;

	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	cl_vote.rem_bot_count = 0;

	for (i = 0; i < max_c && cl_vote.rem_bot_count < KP_VOTE_MAX_BOTS; i++)
	{
		const char *raw = cl.clientinfo[i].name;
		char clean[KP_VOTE_BOT_NAME_LEN];
		kp_vote_bot_t *b;

		if (i == cl.playernum || !raw[0] || (raw[0] & 0x7f) != '+')
			continue;
		KP_Vote_SanitizeText (raw + 1, clean, sizeof(clean));
		if (!clean[0])
			continue;

		b = &cl_vote.rem_bots[cl_vote.rem_bot_count++];
		memset (b, 0, sizeof(*b));
		VoteCopyStr (b->slug, clean, sizeof(b->slug));
		Com_sprintf (b->name, sizeof(b->name), "+%s", clean);
		Com_sprintf (b->info, sizeof(b->info), "Slot #%d", i);
	}
	if (cl_vote.rem_bot_count > 1)
		qsort (cl_vote.rem_bots, (size_t)cl_vote.rem_bot_count, sizeof(cl_vote.rem_bots[0]), VoteBotCmp);
	cl_vote.rem_bot_hash = CL_Vote_HashActiveBots ();
	CL_Vote_RebuildFilteredRemoveBots ();
}

static void CL_Vote_AddBotEntry (const char *slug, const char *name, const char *info)
{
	int i;
	kp_vote_bot_t *b;

	if (!slug || !slug[0] || cl_vote.bot_count >= KP_VOTE_MAX_BOTS)
		return;
	for (i = 0; i < cl_vote.bot_count; i++)
	{
		if (Q_stricmp (cl_vote.bots[i].slug, (char *)slug) == 0)
			return;
	}
	b = &cl_vote.bots[cl_vote.bot_count++];
	memset (b, 0, sizeof(*b));
	VoteCopyStr (b->slug, slug, sizeof(b->slug));
	VoteCopyStr (b->name, (name && name[0]) ? name : slug, sizeof(b->name));
	VoteCopyStr (b->info, info ? info : "", sizeof(b->info));
}

static void CL_Vote_PopulateLocalFallbackBots (void)
{
	char **files;
	int numfiles = 0, i;

	cl_vote.bot_count = 0;
	files = FS_ListFilesAll ("personas", "", ".jbp", &numfiles);
	if (files && numfiles > 1)
	{
		for (i = 0; i < numfiles - 1 && cl_vote.bot_count < KP_VOTE_MAX_BOTS; i++)
		{
			char slug[KP_VOTE_BOT_NAME_LEN];
			char disp[KP_VOTE_BOT_NAME_LEN];
			char info[KP_VOTE_BOT_INFO_LEN];
			char relpath[MAX_QPATH];
			void *raw = NULL;
			int fsize;
			size_t len;
			int auto_spawn = 1;
			float skill = 0.0f;

			if (!files[i])
				continue;
			VoteCopyStr (slug, files[i], sizeof(slug));
			len = strlen (slug);
			if (len > 4 && Q_stricmp (slug + len - 4, ".jbp") == 0)
				slug[len - 4] = 0;
			if (!slug[0] || Q_stricmp (slug, "generic") == 0)
				continue;

			VoteCopyStr (disp, slug, sizeof(disp));
			info[0] = 0;

			Com_sprintf (relpath, sizeof(relpath), "personas/%s.jbp", slug);
			fsize = FS_LoadFile (relpath, &raw);
			if (fsize > 0 && raw)
			{
				const char *p = (const char *)raw;
				const char *end = p + fsize;
				while (p < end)
				{
					char line[160];
					int ln = 0;
					while (p < end && *p != '\n' && *p != '\r')
					{
						if (ln + 1 < (int)sizeof(line))
							line[ln++] = *p;
						p++;
					}
					line[ln] = 0;
					while (p < end && (*p == '\n' || *p == '\r'))
						p++;

					if (Q_strncasecmp (line, "name", 4) == 0)
					{
						const char *eq = strchr (line, '=');
						if (eq)
						{
							eq++;
							while (*eq == ' ' || *eq == '\t')
								eq++;
							if (*eq)
								KP_Vote_SanitizeText (eq, disp, sizeof(disp));
						}
					}
					else if (Q_strncasecmp (line, "auto_spawn", 10) == 0)
					{
						const char *eq = strchr (line, '=');
						if (eq)
							auto_spawn = atoi (eq + 1);
					}
					else if (Q_strncasecmp (line, "skill", 5) == 0 && (line[5] == ' ' || line[5] == '\t' || line[5] == '='))
					{
						const char *eq = strchr (line, '=');
						if (eq)
							skill = (float)atof (eq + 1);
					}
				}
				FS_FreeFile (raw);
			}

			if (skill > 0.0f && !auto_spawn)
				Com_sprintf (info, sizeof(info), "Skill %.2f (Manual)", skill);
			else if (skill > 0.0f)
				Com_sprintf (info, sizeof(info), "Skill %.2f", skill);
			else if (!auto_spawn)
				VoteCopyStr (info, "(Manual)", sizeof(info));

			CL_Vote_AddBotEntry (slug, disp, info);
		}
	}
	if (files)
	{
		for (i = 0; i < numfiles - 1; i++)
			free (files[i]);
		free (files);
	}
	if (cl_vote.bot_count > 1)
		qsort (cl_vote.bots, (size_t)cl_vote.bot_count, sizeof(cl_vote.bots[0]), VoteBotCmp);
	cl_vote.bots_ready = true;
	cl_vote.bots_requested = false;
	CL_Vote_RebuildFilteredBots ();
}

static void CL_Vote_TickBotList (void)
{
	if (!cl_vote.bots_requested || cl_vote.bots_ready)
		return;
	if (cls.realtime - cl_vote.bots_req_time >= 1500)
		CL_Vote_PopulateLocalFallbackBots ();
}

static void CL_Vote_ParseBotBatch (const char *payload)
{
	const char *p = payload;

	while (p && *p && *p != '\n' && *p != '\r' && cl_vote.bot_count < KP_VOTE_MAX_BOTS)
	{
		char slug[KP_VOTE_BOT_NAME_LEN];
		char name[KP_VOTE_BOT_NAME_LEN];
		char info[KP_VOTE_BOT_INFO_LEN];
		int sn = 0, nn = 0, in = 0;

		while (*p && *p != '\t' && *p != '|' && *p != '\n' && *p != '\r')
		{
			if (sn + 1 < (int)sizeof(slug))
				slug[sn++] = *p;
			p++;
		}
		slug[sn] = 0;
		if (*p == '\t')
		{
			p++;
			while (*p && *p != '\t' && *p != '|' && *p != '\n' && *p != '\r')
			{
				if (nn + 1 < (int)sizeof(name))
					name[nn++] = *p;
				p++;
			}
		}
		name[nn] = 0;
		if (*p == '\t')
		{
			p++;
			while (*p && *p != '|' && *p != '\n' && *p != '\r')
			{
				if (in + 1 < (int)sizeof(info))
					info[in++] = *p;
				p++;
			}
		}
		info[in] = 0;
		if (*p == '|')
			p++;

		if (slug[0])
			CL_Vote_AddBotEntry (slug, name[0] ? name : slug, info);
	}
	if (cl_vote.menu_open && cl_vote.screen == VMENU_ADDBOT)
		CL_Vote_RebuildFilteredBots ();
}

static qboolean CL_Vote_ServerHasBots (void);

static void CL_Vote_RebuildKickList (void)
{
	int max_c = CL_MAX_CLIENTS ();
	int i;
	qboolean skip_bots = CL_Vote_ServerHasBots ();

	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	cl_vote.kick_count = 0;

	for (i = 0; i < max_c; i++)
	{
		if (i == cl.playernum)
			continue;
		if (!cl.clientinfo[i].name[0])
			continue;
		if (skip_bots && (cl.clientinfo[i].name[0] & 0x7f) == '+')
			continue;
		cl_vote.kick_slots[cl_vote.kick_count++] = i;
	}
	if (cl_vote.sel >= cl_vote.kick_count)
		cl_vote.sel = cl_vote.kick_count > 0 ? cl_vote.kick_count - 1 : 0;
}

static void CL_Vote_SendStringCmd (const char *cmd)
{
	if (cls.state < ca_connected)
		return;
	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	MSG_WriteString (&cls.netchan.message, (char *)cmd);
}

#define CL_VOTE_POST_CAST_HOLD_MS	750
#define CL_VOTE_CALLER_HOLD_MS		1600

static void CL_Vote_SimRecompute (void)
{
	kp_vote_tally_t tally;
	int prev_my_vote;

	if (!cl_vote.local_sim)
		return;

	prev_my_vote = cl_vote.my_vote;
	KP_Vote_ComputeTally (cl_vote.sim_voters, cl_vote.sim_count, &tally);
	cl_vote.yes_count = tally.yes_count;
	cl_vote.no_count = tally.no_count;
	cl_vote.abstain_count = tally.abstain_count;
	cl_vote.needed = tally.needed;
	cl_vote.score = tally.score;
	cl_vote.unvoted_count = tally.unvoted_count;
	cl_vote.my_vote = cl_vote.sim_voters[0].choice;
	if (prev_my_vote == KP_VOTE_NONE && cl_vote.my_vote != KP_VOTE_NONE)
	{
		cl_vote.my_vote_realtime = cls.realtime;
		cl_vote.my_vote_hold_ms = CL_VOTE_POST_CAST_HOLD_MS;
	}
	cl_vote.status = tally.status;
	cl_vote.update_realtime = cls.realtime;
	if (tally.status != KP_VSTAT_ACTIVE)
	{
		cl_vote.msec_left = 0;
		cl_vote.end_realtime = cls.realtime;
	}
}

typedef enum
{
	VOM_SFX_MENU = 0,		/* world/pawnomatic/menu.wav — mechanical switch click */
	VOM_SFX_COUNTER = 1,	/* world/pawnomatic/counter.wav — split-flap & odometer clack */
	VOM_SFX_BUZZ = 2,		/* world/pawnomatic/menubuzz.wav — locked / invalid action buzz */
	VOM_SFX_COUNT = 3
} vom_sfx_kind_t;

static qboolean		s_vom_sfx_probed[VOM_SFX_COUNT];
static const char	*s_vom_sfx_path[VOM_SFX_COUNT];

static void CL_Vote_ResetSfxCache (void)
{
	memset (s_vom_sfx_probed, 0, sizeof(s_vom_sfx_probed));
	memset (s_vom_sfx_path, 0, sizeof(s_vom_sfx_path));
}

static const char *CL_Vote_ResolvePawnSfx (vom_sfx_kind_t kind)
{
	static const char *const primary[VOM_SFX_COUNT] = {
		"world/pawnomatic/menu.wav",
		"world/pawnomatic/counter.wav",
		"world/pawnomatic/menubuzz.wav"
	};
	static const char *const fallback[VOM_SFX_COUNT] = {
		"misc/menu1.wav",
		"misc/menu2.wav",
		"misc/menu3.wav"
	};
	char fullpath[MAX_QPATH];

	if (kind < 0 || kind >= VOM_SFX_COUNT)
		return NULL;
	if (!s_vom_sfx_probed[kind])
	{
		s_vom_sfx_probed[kind] = true;
		Com_sprintf (fullpath, sizeof(fullpath), "sound/%s", primary[kind]);
		if (FS_LoadFile (fullpath, NULL) > 0)
			s_vom_sfx_path[kind] = primary[kind];
		else
			s_vom_sfx_path[kind] = fallback[kind];
	}
	return s_vom_sfx_path[kind];
}

static void CL_Vote_PlayPawnSfx (vom_sfx_kind_t kind)
{
	const char *snd;
	int now = (cls.realtime > 0) ? cls.realtime : Sys_Milliseconds ();

	if (cls.state != ca_active)
		return;
	if (kind == VOM_SFX_MENU)
	{
		if (cl_vote.last_menu_sfx_ms > 0 && now >= cl_vote.last_menu_sfx_ms
			&& (now - cl_vote.last_menu_sfx_ms) < 65)
			return;
		cl_vote.last_menu_sfx_ms = now;
	}
	else if (kind == VOM_SFX_COUNTER)
	{
		if (!KP_Vote_ShouldPlayFlapTick (now, cl_vote.last_flap_sfx_ms, 1, KP_VOTE_FLAP_SFX_INTERVAL_MS))
			return;
		cl_vote.last_flap_sfx_ms = now;
	}
	else if (kind == VOM_SFX_BUZZ)
	{
		if (cl_vote.last_buzz_sfx_ms > 0 && now >= cl_vote.last_buzz_sfx_ms
			&& (now - cl_vote.last_buzz_sfx_ms) < 120)
			return;
		cl_vote.last_buzz_sfx_ms = now;
	}
	snd = CL_Vote_ResolvePawnSfx (kind);
	if (snd && snd[0])
		S_StartLocalSound ((char *)snd);
}

static void CL_Vote_CastChoice (int choice)
{
	if (cl_vote.status != KP_VSTAT_ACTIVE)
		return;
	if (cl_vote.my_vote != KP_VOTE_NONE)
		return;

	CL_Vote_PlayPawnSfx (VOM_SFX_MENU);

	if (cl_vote.local_sim)
	{
		cl_vote.sim_voters[0].choice = choice;
		CL_Vote_SimRecompute ();
		return;
	}

	cl_vote.my_vote = choice;
	cl_vote.my_vote_realtime = cls.realtime;
	cl_vote.my_vote_hold_ms = CL_VOTE_POST_CAST_HOLD_MS;
	if (cl_vote.server_kpx && !cl_vote.legacy_vote)
	{
		if (choice == KP_VOTE_YES)
			CL_Vote_SendStringCmd ("\x7fp vcast yes");
		else if (choice == KP_VOTE_NO)
			CL_Vote_SendStringCmd ("\x7fp vcast no");
		else if (choice == KP_VOTE_ABSTAIN)
			CL_Vote_SendStringCmd ("\x7fp vcast abstain");
	}
	else
	{
		if (choice == KP_VOTE_YES)
			Cbuf_AddText ("cmd vote yes\n");
		else if (choice == KP_VOTE_NO)
			Cbuf_AddText ("cmd vote no\n");
	}
}

static void CL_Vote_CallMap (const char *bsp)
{
	if (!bsp || !bsp[0])
		return;
	if (cl_vote.server_kpx)
		CL_Vote_SendStringCmd (va ("\x7fp vcall map %s", bsp));
	else if (CL_Vote_ServerSupportsLegacyVote ())
		Cbuf_AddText (va ("cmd changemap %s\n", bsp));
	else
		Com_Printf ("Map voting is not supported on this server.\n");
	CL_Vote_CloseMenu ();
}

static void CL_Vote_CallServer (const vote_server_entry_t *entry)
{
	if (!entry || !KP_Vote_ServerAddrSafe (entry->info.addr))
		return;
	if (CL_Vote_IsCurrentServer (&entry->adr))
	{
		CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
		Com_Printf ("You are already connected to %s.\n", entry->info.addr);
		return;
	}
	if (cl_vote.server_kpx)
	{
		if (entry->info.name[0])
			CL_Vote_SendStringCmd (va ("\x7fp vcall server %s %s", entry->info.addr, entry->info.name));
		else
			CL_Vote_SendStringCmd (va ("\x7fp vcall server %s", entry->info.addr));
	}
	else
	{
		Com_Printf ("Server-move voting requires a KPX server.\n");
	}
	CL_Vote_CloseMenu ();
}

static void CL_Vote_CallKick (int slot)
{
	if (slot < 0)
		return;
	if (cl_vote.server_kpx)
		CL_Vote_SendStringCmd (va ("\x7fp vcall kick %d", slot));
	else
		Com_Printf ("Kick voting requires a KPX server.\n");
	CL_Vote_CloseMenu ();
}

static void CL_Vote_CallRestart (void)
{
	if (cl_vote.server_kpx)
		CL_Vote_SendStringCmd ("\x7fp vcall restart");
	else if (CL_Vote_ServerSupportsLegacyVote () && cl.configstrings[CS_MODELS + 1][0])
	{
		/* Legacy fallback: changemap to current map */
		char mapname[MAX_QPATH];
		const char *p = cl.configstrings[CS_MODELS + 1];
		const char *slash = strrchr (p, '/');
		size_t len;
		VoteCopyStr (mapname, slash ? slash + 1 : p, sizeof(mapname));
		len = strlen (mapname);
		if (len > 4 && Q_stricmp (mapname + len - 4, ".bsp") == 0)
			mapname[len - 4] = 0;
		Cbuf_AddText (va ("cmd changemap %s\n", mapname));
	}
	else
	{
		Com_Printf ("Map restart voting is not supported on this server.\n");
	}
	CL_Vote_CloseMenu ();
}

static qboolean CL_Vote_ServerHasBots (void)
{
	int i, max_c;

	if (cl_vote.bot_state_known)
		return true;
	if (Com_ServerState () != 0)
	{
		if (Cvar_FindVar ("jb_min_players") != NULL
			|| Cvar_FindVar ("jb_enable") != NULL
			|| Cvar_FindVar ("jb_skill") != NULL
			|| Cvar_FindVar ("jb_bot_mode") != NULL)
		{
			cl_vote.bot_state_known = true;
			return true;
		}
	}
	else
	{
		if (KP_OptGetRemote ("jb_enable", NULL, 0)
			|| KP_OptGetRemote ("jb_skill", NULL, 0)
			|| KP_OptGetRemote ("jb_min_players", NULL, 0)
			|| KP_OptGetRemote ("jb_bot_mode", NULL, 0)
			|| KP_OptGetRemote ("jb_chat", NULL, 0))
		{
			cl_vote.bot_state_known = true;
			return true;
		}
	}
	max_c = CL_MAX_CLIENTS ();
	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	for (i = 0; i < max_c; i++)
	{
		if (cl.clientinfo[i].name[0] && (cl.clientinfo[i].name[0] & 0x7f) == '+')
		{
			cl_vote.bot_state_known = true;
			return true;
		}
	}
	return false;
}

static int CL_Vote_GetBotMode (void)
{
	/* Only auto-clear Off (1) if a '+' bot actually appears; Level Teams (2) legitimately spawns bots on uneven teams. */
	if (cl_vote.bot_mode == 1)
	{
		int i, max_c = CL_MAX_CLIENTS ();
		if (max_c > MAX_CLIENTS)
			max_c = MAX_CLIENTS;
		for (i = 0; i < max_c; i++)
		{
			if (cl.clientinfo[i].name[0] && (cl.clientinfo[i].name[0] & 0x7f) == '+')
			{
				cl_vote.bot_mode = 0;
				cl_vote.bot_state_known = true;
				break;
			}
		}
	}
	return cl_vote.bot_mode;
}

static void CL_Vote_CallBotMode (int mode_wire)
{
	if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
	{
		Com_Printf ("Bot mode voting is not supported on this server.\n");
		CL_Vote_CloseMenu ();
		return;
	}
	if (mode_wire == 1)
		Cbuf_AddText ("cmd vote nobots\n");
	else if (mode_wire == 2)
		Cbuf_AddText ("cmd vote levelbots\n");
	else
		Cbuf_AddText ("cmd vote bots\n");
	CL_Vote_CloseMenu ();
}

typedef enum
{
	VBOT_MODE_BTNS = 0,
	VBOT_SKILL_BTNS = 1,
	VBOT_COUNT_NUM = 2,
	VBOT_STEP_BTNS = 3,
	VBOT_ADDBOT = 4,
	VBOT_REMOVEBOT = 5,
	VBOT_CHAT_TOGGLE = 6,
	VBOT_DEBUG = 7
} vote_bot_kind_t;

typedef struct
{
	const char		*label;
	const char		*sub;
	vote_bot_kind_t	kind;
} vote_bot_item_t;

static const vote_bot_item_t s_vote_bot_items[] = {
	{ "BOT MODE",            "Auto-Fill maps, Level Teams only, or turn all bots Off",     VBOT_MODE_BTNS   },
	{ "BOT SKILL",           "Vote bot AI difficulty tier (Soft .. Real)",                 VBOT_SKILL_BTNS  },
	{ "TARGET # PLAYERS",    "Set target player count (0 = Auto recommended per map)",     VBOT_COUNT_NUM   },
	{ "MORE / FEWER BOTS",   "Vote to add (+2) or remove (-2) bots on this server",        VBOT_STEP_BTNS   },
	{ "ADD SPECIFIC BOT",    "Search and summon any bot persona (incl. manual-only)",      VBOT_ADDBOT      },
	{ "REMOVE SPECIFIC BOT", "Search and kick an active bot from this match",              VBOT_REMOVEBOT   },
	{ "BOT CHAT",            "Toggle bot banter and team radio chatter",                   VBOT_CHAT_TOGGLE },
	{ "BOT DEBUG",           "Admin/local sandbox: toggle bot behaviors & QA actions",     VBOT_DEBUG       }
};

static int CL_Vote_BotItemCount (void)
{
	return KP_Vote_BotOptionCount (cl_vote.botdbg_allowed ? 1 : 0);
}

static int CL_Vote_BotModeBtnToWire (int btn_idx)
{
	/* Inline buttons order: 0=AUTO-FILL (wire 0), 1=LEVEL (wire 2), 2=OFF (wire 1) */
	if (btn_idx == 1) return 2;
	if (btn_idx == 2) return 1;
	return 0;
}

static int CL_Vote_BotModeWireToBtn (int wire_mode)
{
	if (wire_mode == 2) return 1;
	if (wire_mode == 1) return 2;
	return 0;
}

typedef enum
{
	VSET_NUMERIC = 0,
	VSET_TOGGLE  = 1,
	VSET_CHOICES = 2
} vote_setting_kind_t;

#define VMODE_DM        1
#define VMODE_BM        2
#define VMODE_CRASH     4
#define VMODE_TDM       8
#define VMODE_NONCRASH  (VMODE_DM | VMODE_BM | VMODE_TDM)
#define VMODE_TEAM      (VMODE_BM | VMODE_CRASH | VMODE_TDM)
#define VMODE_TEAM_NC   (VMODE_BM | VMODE_TDM)
#define VMODE_ALL       (VMODE_DM | VMODE_BM | VMODE_CRASH | VMODE_TDM)

typedef struct
{
	const char			*cvar;
	const char			*label;
	const char			*desc_on;	/* for numeric: range hint; for toggle: desc when voting ON */
	const char			*desc_off;	/* for toggle: desc when voting OFF */
	vote_setting_kind_t	kind;
	const char			*fallback;	/* fallback default if server has not synced this cvar */
	const char			*unit;		/* numeric display unit: "min", "$", or "" */
	int					min_val;
	int					max_val;
	int					allow_zero;	/* 1 = 0 means Unlimited */
	int					choice_count;
	const char			*choice_labels[4];
	const char			*choice_vals[4];
	int					mode_mask;	/* VMODE_* bitmask of game modes where this setting applies */
} vote_setting_def_t;

static const vote_setting_def_t s_vote_settings[] = {
	/* Match limits, game mode & physics (deathmatch intentionally omitted; synced with kpxded2 sv_vote.c) */
	{ "map_timelimit",         "Map Time Limit",           "Map minutes (0 = Unlimited)",                     NULL,                                           VSET_NUMERIC, "30",  "min", 1,   180,     1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "timelimit",             "Round Time Limit",         "Round minutes (0 = Unlimited)",                   NULL,                                           VSET_NUMERIC, "4",   "min", 1,   30,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "timelimit",             "Time Limit",               "Minutes (0 = Unlimited)",                         NULL,                                           VSET_NUMERIC, "20",  "min", 1,   180,     1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "fraglimit",             "Frag Limit",               "Frags (0 = Unlimited)",                           NULL,                                           VSET_NUMERIC, "0",   "",    1,   500,     1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "cashlimit",             "Cash Limit",               "Dollars (0 = Unlimited)",                         NULL,                                           VSET_NUMERIC, "0",   "$",   100, 100000,  1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "teamplay",              "Game Mode",                "Deathmatch (0) / Bagman (1) / Team DM (4)",       NULL,                                           VSET_CHOICES, "0",   "",    0,   4,       1, 3, { "Deathmatch (0)", "Bagman (1)", "Team DM (4)", NULL }, { "0", "1", "4", NULL }, VMODE_NONCRASH },
	{ "dmflags",               "DM Flags",                 "Deathmatch flags bitmask (0..1048575, def 788)",  NULL,                                           VSET_NUMERIC, "788", "",    0,   1048575, 0, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_gravity",            "Gravity",                  "Gravity (50..2000, default 800)",                 NULL,                                           VSET_NUMERIC, "800", "",    50,  2000,    0, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_maxvelocity",        "Max Velocity",             "Max entity velocity (200..10000, default 2000)",  NULL,                                           VSET_NUMERIC, "2000","",    200, 10000,   0, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_airaccelerate",      "Air Accelerate",           "Air control acceleration (0..100, default 0)",    NULL,                                           VSET_NUMERIC, "0",   "",    0,   100,     0, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "idle_client",           "Idle Kick Timer",          "Seconds before kicking idle players (0 = Off)",   NULL,                                           VSET_NUMERIC, "120", "s",   30,  3600,    1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "no_spec",               "Disable Spectators",       "Disallow spectating on this server",              "Allow players to spectate",                    VSET_TOGGLE,  "0",   "",    0,   1,       1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "weapon_spawn_delay",    "Weapon Spawn Delay",       "Seconds before weapons spawn (0..120, 0 = Off)",  NULL,                                           VSET_NUMERIC, "0",   "s",   0,   120,     1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "g_cashspawndelay",      "Cash Spawn Delay",         "Seconds before cash spawns (0..120, 0 = Off)",    NULL,                                           VSET_NUMERIC, "5",   "s",   0,   120,     1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "g_select_empty",        "Select Empty Weapon",      "Allow selecting weapons with no ammo",            "Skip empty weapons when switching",            VSET_TOGGLE,  "0",   "",    0,   1,       1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_fast_respawn",       "Fast Respawn",             "Faster respawn cycle between deaths",             "Standard respawn timing",                      VSET_TOGGLE,  "0",   "",    0,   1,       1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	/* Core team & movement options */
	{ "sv_auto_balance",       "Auto-Balance Teams",       "Off / Per Map (default) / Per Round",             NULL,                                           VSET_CHOICES, "1",   "",    0,   2,      1, 3, { "Off", "Per Map", "Per Round", NULL }, { "0", "1", "2", NULL }, VMODE_TEAM },
	{ "sv_reload_cancel",      "Reload Cancel",            "Allow switching weapons to cancel reloads",       "Require reloads to finish before switching",   VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	/* Crash-specific gameplay options */
	{ "crash_sniper_hs",       "Sniper 1-Shot Headshot",   "Sniper headshots deal fatal 1-shot decapitation", "Standard Crash sniper headshot damage",        VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_kick",            "Player Kicks",             "Allow kicking players, doors, and breakables",    "Disable Crash melee kick",                     VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_radar_teammates", "Teammate Radar Blips",     "Show teammate blips on the Crash radar",          "Hide teammate blips on the Crash radar",       VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_team_outline",    "Teammate Outlines",        "Show Crash teammate silhouettes through walls",   "Hide teammate silhouettes through walls",      VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "jb_crash_bot_vip",      "Bots Can Be VIP",          "Allow bots to be Crash Squad VIP (ignored if no humans)", "Only human players become Crash VIP when present", VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "jb_crash_bot_bomb",     "Bots Can Carry Bomb",      "Allow bots to carry C4 on Mafia (ignored if no humans)", "Only human players carry C4 when present",    VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_pointblank_2x",   "2x Point Blank Damage",    "Off / Shotgun (default) / All (no melee stack)",  NULL,                                           VSET_CHOICES, "1",   "",    0,   2,      1, 3, { "Off", "Shotgun", "All", NULL }, { "0", "1", "2", NULL }, VMODE_CRASH },
	{ "crash_melee_50",        "Increased Melee Damage",   "50 melee damage (does not stack with 2x point blank)", "Standard Crash melee damage",             VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_backstab",        "Backstab",                 "Melee from behind is an instant kill",            "Disable instant melee backstab kills",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_quick_nade",      "Quick Grenade / Molotov",  "Throw grenades/molotovs without switching guns",  "Require switching to grenade/molotov",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_fast_equip",      "Fast Weapon Equip",        "Faster, team-equalized weapon draw speed",        "Classic Crash weapon draw speed",              VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_nade_sync",       "Grenade Arm Timing Sync",  "Sync pin/lighter arm timing to animations",       "Classic Crash grenade throw timing",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_easy_bomb",       "Easy Bomb Plant / Defuse", "Crouch + activate auto-plants/defuses in site",   "Manually switch to bomb/kit to arm",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_bomb_retract",    "Retracting Bomb Bars",     "Smoothly retract plant/defuse progress on pause", "Reset plant/defuse bar immediately",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_fix_corpses",     "Round-Reset Corpse Fix",   "Clear dead body blockers cleanly on round reset", "Classic Crash corpse reset behavior",          VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_extra_models",    "Female & Runt Models",     "Allow female_chick and male_runt Crash models",   "Standard thug-only Crash models",              VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_weap_order",      "Key-Number Weapon Cycle",  "Cycle weapons in Crash key order (1 melee .. 8 bomb)", "Classic raw itemlist weapon cycle order",  VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "crash_round_hold",      "Pre-Round Spawn Hold (3s)","Hold spawns 3s at round start (swaps allowed)",    "Short 1s pre-round spawn hold",                VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_CRASH },
	/* Bagman & shared team options */
	{ "bm_cash_transfer",      "Teammate Cash Transfer",   "Press activate on teammate to pass carried cash", "Disable teammate cash transfers",              VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "bm_cash_models",        "Cash Drop Bag Models",     "Show small/large cash bags for $30+ / $100+ drops","Standard flat cash drop models",              VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "bm_team_grenades",      "Team-Colored Grenades",    "Tint grenades and glow in thrower's team color",  "Standard uncolored grenades",                  VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_TEAM_NC },
	{ "bm_cash_particles",     "Fluttering Cash Bills",    "High-cash carriers trail fluttering dollar bills","Disable fluttering cash particles",            VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "bm_bag_return_near",    "Safe-Zone Bag Return",     "Auto-return stolen bags dropped near home safe",  "Disable near-safe bag auto-return",            VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "bm_bag_return_auto",    "Instant Safe Bag Return",  "Instantly return bags dropped within 3m of safe", "Disable instant 3m bag return",                VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "bm_team_softcoll",      "Soft Teammate Collision",  "Pass smoothly past teammates without blocking",   "Solid classic teammate collision",             VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_TEAM },
	{ "sv_team_outline",       "Teammate Outlines",        "Show teammate outlines through walls",            "Hide teammate outlines through walls",         VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_TEAM_NC },
	/* Shared movement, door, and combat options */
	{ "sv_easy_ladders",       "Easy Ladders",             "Tight rung grip, controlled strafing & clean detach", "Classic sticky Kingpin ladders",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_stealth_doors",      "Slow-Open Stealth Doors",  "Hold +activate to open doors slowly and silently","Always open doors at full speed",              VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_pull_doors",         "Pull-Open Doors",          "Hold +activate + back to pull doors open",        "Doors only open away from player",             VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_no_weapon_rng",      "No Weapon Spread RNG",     "Deterministic weapon spread and damage rolls",    "Classic random spread and damage rolls",       VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_melee_balance",      "Balanced Melee & Backstab","Pipe 25 / Crowbar 50 dmg + 2x backstab bonus",    "Classic melee damage",                         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_melee_cone",         "Cone Melee Hit Detection", "Swept forward cone melee hit detection",          "Classic point-trace melee hits",               VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_flame_hit",          "Improved Flamethrower",    "Fix close-range flamethrower muzzle deadzone",    "Classic flamethrower hit detection",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_activate_range",     "Short 1m Activate Range",  "Reduce +activate range to ~1 meter",              "Classic long 192u activate range",             VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_item_timers",        "World Item Cooldowns",     "Show world-space item respawn cooldown wheels",   "Hide world-space item respawn wheels",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_respawn_time",       "Player Respawn Delay",     "Seconds before respawn (0..60, default 1)",       NULL,                                           VSET_NUMERIC, "1",   "s",   0,   60,     1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_respawn_armor",      "Armor Respawn Timer",      "Stock (45s) / 15s / 30s / 60s",            NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (45s)", "15s", "30s", "60s" },    { "-1", "15", "30", "60" }, VMODE_NONCRASH },
	{ "sv_respawn_health",     "Health Respawn Timer",     "Stock (30s, 20s mega) / 15s / 30s / 45s",  NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (30/20s)", "15s", "30s", "45s" }, { "-1", "15", "30", "45" }, VMODE_NONCRASH },
	{ "sv_respawn_mods",       "Weapon Mods Respawn",      "Stock (30s) / 15s / 45s / 60s",            NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (30s)", "15s", "45s", "60s" },    { "-1", "15", "45", "60" }, VMODE_NONCRASH },
	{ "sv_respawn_weapons",    "Weapons Respawn Timer",    "Stock (30s) / 15s / 45s / 60s",            NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (30s)", "15s", "45s", "60s" },    { "-1", "15", "45", "60" }, VMODE_NONCRASH },
	{ "sv_respawn_ammo",       "Ammo Respawn Timer",       "Stock (30s) / 15s / 45s / 60s",            NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (30s)", "15s", "45s", "60s" },    { "-1", "15", "45", "60" }, VMODE_NONCRASH },
	{ "sv_respawn_powerups",   "Powerups Respawn Timer",   "Stock (60s Adren, 180s Pack) / 15s-45s",   NULL,                                           VSET_CHOICES, "-1",  "",    -1,  600,    0, 4, { "Stock (60/180s)", "15s", "30s", "45s" }, { "-1", "15", "30", "45" }, VMODE_NONCRASH },
	{ "sv_killer_armor",       "Show Killer Armor",        "Show killer's remaining armor on death",          "Hide killer's remaining armor",                VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_killer_health",      "Show Killer Health",       "Show killer's remaining health on death",         "Hide killer's remaining health",               VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_fall_impact",        "Velocity Fall Damage",     "Compute fall damage from actual impact speed",    "Classic gravity-independent fall damage",      VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_magmod_drop_invuln", "Mag Mod Drops Spawn Shield","Drop spawn protection when taking pistol mag",   "Keep spawn shield on pistol mag pickup",       VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_persist_pistol_mods","Persist Pistol Mods",      "Keep pistol upgrades with Weapons Stay",          "Classic pistol mod pickup behavior",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_dm_spawn_fix",       "DM Spawn Selection Fix",   "Avoid re-spawning at exact death/previous spot",  "Classic Kingpin DM spawn selection",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	/* Mod, MonkeyMod, kpded2 & map-entity options */
	{ "antilag",               "Mod Anti-Lag",             "Enable hitscan lag compensation in mod DLL",      "Disable mod hitscan lag compensation",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_antilag",            "Server Anti-Lag (kpded2)", "Enable kpded2 engine hitscan anti-lag",           "Disable kpded2 engine anti-lag",               VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_realmode",           "Realmode / Rocketmode",    "Off / Realmode (1) / Rocketmode (2)",             NULL,                                           VSET_CHOICES, "0",   "",    0,   2,      1, 3, { "Off", "Realmode", "Rocket", NULL }, { "0", "1", "2", NULL }, VMODE_NONCRASH },
	{ "props",                 "MonkeyMod Map Props",      "Off (0) / Basic (1) / All incl. rats/fish (2)",   NULL,                                           VSET_CHOICES, "2",   "",    0,   2,      1, 3, { "Off", "Basic", "All", NULL }, { "0", "1", "2", NULL }, VMODE_NONCRASH },
	{ "bonus",                 "Frag-Deficit Bonus Hits",  "Frag lead threshold for +2 bonus (0 = Off)",      NULL,                                           VSET_NUMERIC, "0",   "",    1,   50,     1, 0, { NULL }, { NULL }, VMODE_DM | VMODE_TDM },
	{ "no_zoom",               "Disable FOV Zoom",         "Block player toggle_zoom command",                "Allow player FOV zooming",                     VSET_TOGGLE,  "0",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "anti_spawncamp",        "Anti-Spawncamp",           "Enable spawn protection",                         "Disable spawn protection",                     VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "dm_ragdoll_corpses",    "Ragdoll Corpses",          "Enable ragdoll-friendly non-solid corpses",       "Classic solid gibbable corpses",               VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_gore",               "Dismemberment & Pain Skins","Enable MP dismemberment and progressive pain skins","Disable MP dismemberment and pain skins",     VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_props",              "Map Props & Destructibles","Spawn props_* and destructible glass in MP",      "Disable MP map props and destructibles",       VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "dm_lightramp",          "MP Dynamic Lightramps",    "Enable target_lightramp entities in MP maps",     "Disable target_lightramp in MP maps",          VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_cast_bum",           "MP Sitting Bums",          "Allow cast_bum_sit entities in MP maps",          "Disable sitting bum entities in MP maps",      VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_jumppad_lock",       "Locked Jump Pads",         "Lock mid-air trajectory on jump pads",            "Allow mid-air steering off jump pads",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "dm_modern_entities",    "Modern MP Map Entities",   "Enable misc_model, target_timer & MP map fixes",  "Classic 1.21 MP entity spawning only",         VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "dm_cast",               "MP Full Cast & AI",        "Allow all cast_* and ai_* entities in MP maps",   "Disable cast/AI entities in MP maps",          VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "sv_allow_dm_entities",  "SP Entities in DM",        "Allow singleplayer map entities in DM maps",      "Classic strict DM entity filtering",           VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "sv_dm_cutscenes",       "MP Cutscene Cameras",      "Enable per-client cutscene cameras in MP",        "Disable cutscene cameras in MP",               VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "g_props_model",         "Generic props_model",      "Enable generic props_model mapper entity",        "Disable props_model mapper entity",            VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "g_entity_scale",        "Uncapped Entity Scale",    "Allow uncapped scale key on point entities",      "Clamp entity scale to legacy 2.0x cap",        VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "g_unrestricted_keys",   "Unrestricted Mapper Keys", "Allow extended mapper key/values (e.g. heal triggers)","Enforce legacy mapper key clamps",        VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL },
	{ "g_rat_no_damage",       "Harmless Rats (0 Dmg)",    "Rats deal 0 damage by default unless map sets dmg", "Classic rats deal 2 damage by default",       VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL }
};
#define NUM_VOTE_SETTINGS ((int)(sizeof(s_vote_settings) / sizeof(s_vote_settings[0])))

static int CL_Vote_CurrentSettingModeBit (void)
{
	const char *sb;
	int tp = 0;

	if (CL_KPX_IsCrashMode ())
		return VMODE_CRASH;
	if (CL_Vote_DetectClientMode () == 2)
		return VMODE_BM;

	if (Com_ServerState () != 0)
		tp = (int)Cvar_VariableValue ("teamplay");
	else if (vote_status_info[0] && cls.servername[0] && Q_stricmp (cls.servername, vote_status_server) == 0)
	{
		const char *iv = Info_ValueForKey (vote_status_info, "teamplay");
		if (iv && iv[0])
			tp = atoi (iv);
	}
	if (tp == 4)
		return VMODE_TDM;
	if (tp == 1)
		return VMODE_BM;
	sb = cl.configstrings[CS_STATUSBAR];
	if (tp != 0 || (sb && strstr (sb, "teams")))
		return VMODE_TDM;
	return VMODE_DM;
}

static int CL_Vote_GetSettingChoiceIdx (const vote_setting_def_t *s)
{
	char raw[32];
	int i, v;

	if (!s || s->choice_count <= 0)
		return 0;
	CL_Vote_GetLiveCvarStr (s->cvar, s->fallback, raw, sizeof(raw));
	if (Q_stricmp (s->cvar, "sv_auto_balance") == 0)
		return KP_Vote_AutoBalModeFromInt (atoi (raw));
	if (Q_stricmp (s->cvar, "crash_pointblank_2x") == 0)
	{
		int parsed = KP_Vote_ParsePointBlankValue (raw);
		return (parsed >= 0) ? parsed : KP_Vote_PointBlankModeFromInt (atoi (raw));
	}
	for (i = 0; i < s->choice_count; i++)
	{
		if (s->choice_vals[i] && Q_stricmp (raw, s->choice_vals[i]) == 0)
			return i;
	}
	v = atoi (raw);
	if (v < 0) v = 0;
	if (v >= s->choice_count) v = s->choice_count - 1;
	return v;
}

static qboolean CL_Vote_SettingZeroIsOff (const vote_setting_def_t *s)
{
	if (!s || !s->allow_zero)
		return false;
	if (s->unit && s->unit[0] == 's')
		return true;
	if (Q_stricmp (s->cvar, "bonus") == 0)
		return true;
	return false;
}

static void CL_Vote_FormatNumericCurrent (const vote_setting_def_t *s, char *out, int out_sz)
{
	char raw[32];
	int val;

	CL_Vote_GetLiveCvarStr (s->cvar, s->fallback, raw, sizeof(raw));
	val = atoi (raw);
	if (s->allow_zero && val <= 0)
		Com_sprintf (out, out_sz, CL_Vote_SettingZeroIsOff (s) ? "Now: Off" : "Now: Unlim");
	else if (s->unit && s->unit[0] == '$')
		Com_sprintf (out, out_sz, "Now: $%d", val);
	else if (s->unit && s->unit[0])
		Com_sprintf (out, out_sz, "Now: %d %s", val, s->unit);
	else
		Com_sprintf (out, out_sz, "Now: %d", val);
}

static void CL_Vote_CallBotSkill (int tier)
{
	if (tier < 0 || tier >= KP_VOTE_BOTSKILL_COUNT)
		return;
	if (tier == CL_Vote_GetBotSkillTier ())
		return;
	if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
	{
		Com_Printf ("Bot difficulty voting is not supported on this server.\n");
		CL_Vote_CloseMenu ();
		return;
	}
	Cbuf_AddText (va ("cmd vote botskill %s\n", KP_Vote_BotSkillTierArg (tier)));
	CL_Vote_CloseMenu ();
}

static void CL_Vote_CallBotCount (int count)
{
	if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
	{
		Com_Printf ("Bot count voting is not supported on this server.\n");
		CL_Vote_CloseMenu ();
		return;
	}
	if (count <= 0)
		Cbuf_AddText ("cmd vote botcount default\n");
	else
		Cbuf_AddText (va ("cmd vote botcount %d\n", count));
	CL_Vote_CloseMenu ();
}

static void CL_Vote_OpenAddBotScreen (void)
{
	CL_Vote_ClearNumEdit ();
	cl_vote.screen = VMENU_ADDBOT;
	cl_vote.sel = 0;
	cl_vote.scroll = 0;
	cl_vote.filter[0] = 0;
	cl_vote.filter_len = 0;
	if (!cl_vote.bots_ready && !cl_vote.bots_requested)
	{
		if (cl_vote.server_kpx || CL_Vote_ServerSupportsLegacyVote ())
		{
			cl_vote.bots_requested = true;
			cl_vote.bots_req_time = cls.realtime;
			CL_Vote_SendStringCmd ("jb_botlist");
		}
		else
		{
			CL_Vote_PopulateLocalFallbackBots ();
		}
	}
	CL_Vote_RebuildFilteredBots ();
}

static void CL_Vote_CallAddBot (const kp_vote_bot_t *bot)
{
	if (!bot || !bot->slug[0])
		return;
	if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
	{
		Com_Printf ("Bot voting is not supported on this server.\n");
		CL_Vote_CloseMenu ();
		return;
	}
	Cbuf_AddText (va ("cmd vote addbot %s\n", bot->slug));
	CL_Vote_CloseMenu ();
}

static void CL_Vote_OpenRemoveBotScreen (void)
{
	CL_Vote_ClearNumEdit ();
	cl_vote.screen = VMENU_REMOVEBOT;
	cl_vote.sel = 0;
	cl_vote.scroll = 0;
	cl_vote.filter[0] = 0;
	cl_vote.filter_len = 0;
	CL_Vote_RebuildActiveBots ();
}

static void CL_Vote_CallRemoveBot (const kp_vote_bot_t *bot)
{
	if (!bot || !bot->slug[0])
		return;
	if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
	{
		Com_Printf ("Bot voting is not supported on this server.\n");
		CL_Vote_CloseMenu ();
		return;
	}
	Cbuf_AddText (va ("cmd vote removebot \"%s\"\n", bot->slug));
	CL_Vote_CloseMenu ();
}

static void CL_Vote_StartNumEdit (vote_menu_screen_t screen, int idx)
{
	cl_vote.num_edit_active = true;
	cl_vote.num_edit_screen = screen;
	cl_vote.num_edit_idx = idx;
	cl_vote.num_buf[0] = 0;
	cl_vote.num_len = 0;
	cl_vote.num_err[0] = 0;
}

static void CL_Vote_CallCvar (const char *cvar, const char *val);

static qboolean CL_Vote_SubmitNumEdit (void)
{
	int parsed = 0;

	if (!cl_vote.num_edit_active)
		return false;

	if (cl_vote.num_edit_screen == VMENU_SETTINGS)
	{
		const vote_setting_def_t *s;
		if (cl_vote.num_edit_idx < 0 || cl_vote.num_edit_idx >= NUM_VOTE_SETTINGS)
		{
			CL_Vote_ClearNumEdit ();
			return false;
		}
		s = &s_vote_settings[cl_vote.num_edit_idx];
		if (!KP_Vote_ValidateNumericInput (cl_vote.num_buf, s->min_val, s->max_val, s->allow_zero, &parsed))
		{
			CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
			if (s->allow_zero && s->min_val > 0)
				Com_sprintf (cl_vote.num_err, sizeof(cl_vote.num_err), "Enter 0 (%s) or %d..%d",
					CL_Vote_SettingZeroIsOff (s) ? "Off" : "Unlimited", s->min_val, s->max_val);
			else
				Com_sprintf (cl_vote.num_err, sizeof(cl_vote.num_err), "Enter a number between %d and %d", s->min_val, s->max_val);
			return false;
		}
		CL_Vote_ClearNumEdit ();
		CL_Vote_CallCvar (s->cvar, va ("%d", parsed));
		return true;
	}
	else if (cl_vote.num_edit_screen == VMENU_BOTS)
	{
		if (!KP_Vote_ValidateNumericInput (cl_vote.num_buf, 2, 24, 1, &parsed))
		{
			CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
			Com_sprintf (cl_vote.num_err, sizeof(cl_vote.num_err), "Enter 0 (Auto) or 2..24 players");
			return false;
		}
		CL_Vote_ClearNumEdit ();
		CL_Vote_CallBotCount (parsed);
		return true;
	}
	return false;
}

static qboolean CL_Vote_ParseCustomCvarInput (const char *input, char *cvar_out, int cvar_sz, char *val_out, int val_sz)
{
	const char *p = input;
	int cn = 0, vn = 0;

	if (!input || !cvar_out || !val_out || cvar_sz <= 1 || val_sz <= 1)
		return false;
	cvar_out[0] = 0;
	val_out[0] = 0;
	while (*p == ' ' || *p == '\t')
		p++;
	while (*p && *p != ' ' && *p != '\t' && cn + 1 < cvar_sz)
		cvar_out[cn++] = *p++;
	cvar_out[cn] = 0;
	while (*p == ' ' || *p == '\t')
		p++;
	if (!cn || !*p)
		return false;
	while (*p && vn + 1 < val_sz)
		val_out[vn++] = *p++;
	while (vn > 0 && (val_out[vn - 1] == ' ' || val_out[vn - 1] == '\t'))
		vn--;
	val_out[vn] = 0;
	return (cn > 0 && vn > 0) ? true : false;
}

static void CL_Vote_SyncSelectedSettingChoice (void)
{
	if (cl_vote.set_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
	{
		const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
		cl_vote.set_choice_hover = -1;
		if (s->kind == VSET_CHOICES)
			cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s);
	}
}

static void CL_Vote_RebuildFilteredSettings (void)
{
	int i;
	int mode_bit = CL_Vote_CurrentSettingModeBit ();

	cl_vote.set_filtered_count = 0;
	for (i = 0; i < NUM_VOTE_SETTINGS && cl_vote.set_filtered_count < KP_VOTE_MAX_SETTINGS; i++)
	{
		const vote_setting_def_t *p = &s_vote_settings[i];
		if (p->mode_mask && !(p->mode_mask & mode_bit))
			continue;
		if (!cl_vote.filter[0]
			|| VoteStrContainsCI (p->cvar, cl_vote.filter)
			|| VoteStrContainsCI (p->label, cl_vote.filter)
			|| (p->desc_on && VoteStrContainsCI (p->desc_on, cl_vote.filter))
			|| (p->desc_off && VoteStrContainsCI (p->desc_off, cl_vote.filter)))
		{
			cl_vote.set_filtered_idx[cl_vote.set_filtered_count++] = i;
		}
	}
	if (cl_vote.set_filtered_count <= 0)
	{
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
	}
	else
	{
		if (cl_vote.sel >= cl_vote.set_filtered_count)
			cl_vote.sel = cl_vote.set_filtered_count - 1;
		if (cl_vote.sel < 0)
			cl_vote.sel = 0;
		if (cl_vote.scroll > cl_vote.sel)
			cl_vote.scroll = cl_vote.sel;
		CL_Vote_SyncSelectedSettingChoice ();
	}
}

static void CL_Vote_CallCvar (const char *cvar, const char *val)
{
	if (!KP_Vote_IsSafeServerCvar (cvar, val))
	{
		Com_Printf ("Setting '%s' cannot be changed by vote.\n", cvar ? cvar : "");
		return;
	}
	if (cl_vote.server_kpx)
		CL_Vote_SendStringCmd (va ("\x7fp vcall cvar %s %s", cvar, val));
	else
		Com_Printf ("Server-setting voting requires a KPX-enabled server (updated kpded2 or KPX host).\n");
	CL_Vote_CloseMenu ();
}

typedef enum
{
	BDBG_PRESET = 0,
	BDBG_TARGET = 1,
	BDBG_HUD    = 2,
	BDBG_BIT    = 3,
	BDBG_DO     = 4,
	BDBG_WEAP_CYCLE = 5,
	BDBG_WEAP_GIVE  = 6,
	BDBG_PACE_CYCLE = 7
} botdbg_btn_kind_t;

typedef struct
{
	int					x, y, w, h;
	botdbg_btn_kind_t	kind;
	int					ival;
	const char			*arg;
	char				label[44];
} botdbg_btn_t;

static const char *const s_botdbg_targets[4] = { "crosshair", "all", "team1", "team2" };
static const char *const s_botdbg_target_labels[4] = { "Target: Crosshair", "Target: All Bots", "Target: Team 1", "Target: Team 2" };
static const char *const s_botdbg_weapons[9] = { "pipe", "pistol", "shotgun", "tommy", "hmg", "coolhmg", "bazooka", "grenade", "flame" };
static const char *const s_botdbg_weapon_labels[9] = { "Pipe", "Pistol", "Shotgun", "Tommy", "HMG", "CoolHMG", "Bazooka", "Grenade", "Flame" };
static const char *const s_botdbg_paces[5] = { "normal", "run", "strafe", "walk", "follow" };
static const char *const s_botdbg_pace_labels[5] = { "Normal", "Run", "Strafe", "Walk", "Follow" };
static const char *const s_botdbg_bit_names[14] = {
	"0: Movement & Nav",
	"1: Combat Firing",
	"2: Target Humans",
	"3: Aiming & Looking",
	"4: Dodge/Strafe/Crouch",
	"5: Jump Pads & Ledges",
	"6: Doors/Buttons/Break",
	"7: Item Looting",
	"8: Bagman Cash & Safe",
	"9: Anchoring/Overwatch",
	"10: Acoustic Hearing",
	"11: Chat & Voice Taunts",
	"12: Bomb Plant/Defuse",
	"13: VIP Escort/Escape"
};

static void CL_Vote_ExecuteBotDbgBtn (const botdbg_btn_t *b)
{
	const char *tgt;
	if (!b || !cl_vote.botdbg_allowed)
		return;
	tgt = s_botdbg_targets[cl_vote.botdbg_target & 3];

	switch (b->kind)
	{
	case BDBG_PRESET:
		Cbuf_AddText (va ("cmd jb_test preset %s\n", b->arg));
		if (strcmp (b->arg, "all") == 0)
			cl_vote.botdbg_mask = 0x3FFFu;
		else if (strcmp (b->arg, "none") == 0)
			cl_vote.botdbg_mask = 0u;
		else if (strcmp (b->arg, "showcase") == 0)
			cl_vote.botdbg_mask = (1u << 0) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8);
		break;

	case BDBG_TARGET:
		cl_vote.botdbg_target = (cl_vote.botdbg_target + 1) % 4;
		break;

	case BDBG_HUD:
		cl_vote.botdbg_hud = !cl_vote.botdbg_hud;
		Cbuf_AddText (va ("cmd jb_test hud %d\n", cl_vote.botdbg_hud ? 1 : 0));
		break;

	case BDBG_BIT:
		cl_vote.botdbg_mask ^= (1u << b->ival);
		Cbuf_AddText (va ("cmd jb_test toggle %d\n", b->ival));
		break;

	case BDBG_DO:
		Cbuf_AddText (va ("cmd jb_test do %s %s\n", tgt, b->arg));
		break;

	case BDBG_WEAP_CYCLE:
		cl_vote.botdbg_weapon = (cl_vote.botdbg_weapon + 1) % 9;
		break;

	case BDBG_WEAP_GIVE:
		Cbuf_AddText (va ("cmd jb_test do %s weapon %s\n", tgt, s_botdbg_weapons[cl_vote.botdbg_weapon % 9]));
		break;

	case BDBG_PACE_CYCLE:
		cl_vote.botdbg_pace = (cl_vote.botdbg_pace + 1) % 5;
		Cbuf_AddText (va ("cmd jb_test do %s pace %s\n", tgt, s_botdbg_paces[cl_vote.botdbg_pace % 5]));
		break;
	}
}

static void CL_Vote_PrintConsoleHelp (void)
{
	Com_Printf ("\n=== KPX Console Voting Commands ===\n");
	Com_Printf ("  vote                          Open the F4 voting menu (in multiplayer)\n");
	Com_Printf ("  votemap <mapname>             Call a vote to change map\n");
	Com_Printf ("  voterestart                   Call a vote to restart the current map\n");
	Com_Printf ("  votekick <slot|name>          Call a vote to kick a player\n");
	Com_Printf ("  voteserver <addr:port> [name] Call a vote to move all players to another server\n");
	Com_Printf ("  voteset <cvar> <value>        Call a vote to change a server gameplay option\n");
	Com_Printf ("  vote set <cvar> <value>       Alias for voteset <cvar> <value>\n");
	Com_Printf ("  callvote <map|restart|kick|server|set> [args]\n");
	Com_Printf ("  vote bots | nobots | levelbots | morebots | lessbots\n");
	Com_Printf ("  vote botskill <soft|easy|medium|hard|real> | botcount <n|default>\n");
	Com_Printf ("  vote addbot <persona> | botchat <on|off>\n");
	Com_Printf ("  yes | no | abstain            Cast your vote (or F1 / F2 / F3 in KPX)\n");
	Com_Printf ("  votecommands | votecmds       Show this console voting command reference\n\n");
}

static void CL_Vote_Menu_f (void)
{
	if (!cl_vote.menu_open && cls.key_dest == key_console && cls.state == ca_active
		&& (!cl_vote_menu || cl_vote_menu->value))
	{
		Con_ToggleConsole_f ();
	}
	CL_Vote_ToggleMenu ();
}

static void CL_Vote_Console_f (void)
{
	if (Cmd_Argc () <= 1)
	{
		if (cls.state != ca_active)
		{
			Com_Printf ("Not connected to a game. Type 'votecommands' for console vote commands.\n");
			return;
		}
		if (cl_vote_menu && !cl_vote_menu->value)
		{
			Cmd_ForwardToServer ();
			return;
		}
		if (CL_Vote_IsSingleplayer ())
		{
			Com_Printf ("Voting is only available in multiplayer games.\n");
			return;
		}
		if (cls.key_dest == key_console)
			Con_ToggleConsole_f ();
		CL_Vote_OpenMenu ();
		return;
	}

	if (cls.state <= ca_connected)
	{
		Com_Printf ("Not connected to a server. Type 'votecommands' for console vote commands.\n");
		return;
	}
	Cmd_ForwardToServer ();
}

static void CL_Vote_Commands_f (void)
{
	if (cls.state == ca_active)
	{
		Cmd_ForwardToServer ();
		return;
	}
	CL_Vote_PrintConsoleHelp ();
}

static void CL_Vote_Yes_f (void)
{
	CL_Vote_CastChoice (KP_VOTE_YES);
}

static void CL_Vote_No_f (void)
{
	CL_Vote_CastChoice (KP_VOTE_NO);
}

static void CL_Vote_Abstain_f (void)
{
	CL_Vote_CastChoice (KP_VOTE_ABSTAIN);
}

/* Offline/solo testing command so the slide-in panel and net-score voting math can be inspected live */
static void CL_Vote_Test_f (void)
{
	char *arg = (Cmd_Argc () >= 2) ? Cmd_Argv (1) : "start";
	int i;

	if (Q_stricmp (arg, "clear") == 0)
	{
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
		cl_vote.hud_odo_freeze_ms = 0;
		cl_vote.hud_odo_ndig = 0;
		return;
	}
	if (Q_stricmp (arg, "sim_yes") == 0 && cl_vote.local_sim && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		for (i = 1; i < cl_vote.sim_count; i++)
		{
			if (cl_vote.sim_voters[i].choice == KP_VOTE_NONE)
			{
				cl_vote.sim_voters[i].choice = KP_VOTE_YES;
				CL_Vote_SimRecompute ();
				return;
			}
		}
		return;
	}
	if (Q_stricmp (arg, "sim_no") == 0 && cl_vote.local_sim && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		for (i = 1; i < cl_vote.sim_count; i++)
		{
			if (cl_vote.sim_voters[i].choice == KP_VOTE_NONE)
			{
				cl_vote.sim_voters[i].choice = KP_VOTE_NO;
				CL_Vote_SimRecompute ();
				return;
			}
		}
		return;
	}

	if (Q_stricmp (arg, "botdbg") == 0)
	{
		cl_vote.bot_state_known = true;
		cl_vote.botdbg_allowed = true;
		cl_vote.botdbg_mask = 0x0FFFu;
		cl_vote.botdbg_hud = true;
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_BOTDBG;
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		cl_vote.flip_start_ms = 0;
		cl_vote.flip_freeze_ms = 0;
		cl_vote.left_flip_start_ms = 0;
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
		return;
	}

	if (Q_stricmp (arg, "settings") == 0)
	{
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_SETTINGS;
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		cl_vote.flip_start_ms = 0;
		cl_vote.flip_freeze_ms = 0;
		cl_vote.left_flip_start_ms = 0;
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
		CL_Vote_RebuildFilteredSettings ();
		return;
	}

	if (Q_stricmp (arg, "bots") == 0)
	{
		cl_vote.bot_state_known = true;
		cl_vote.botdbg_allowed = true;
		cl_vote.botdbg_mask = 0x01EB; /* showcase / pacifist explore mask */
		cl_vote.bot_target_count = 12;
		cl_vote.bot_target_known = true;
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_BOTS;
		cl_vote.sel = 6; /* highlight nested BOT DEBUG row for instant preview */
		cl_vote.scroll = 0;
		cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
		cl_vote.bot_mode_sel = CL_Vote_BotModeWireToBtn (CL_Vote_GetBotMode ());
		cl_vote.flip_start_ms = 0;
		cl_vote.flip_freeze_ms = 0;
		cl_vote.left_flip_start_ms = 0;
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
		return;
	}

	if (Q_stricmp (arg, "maps") == 0 || Q_stricmp (arg, "active") == 0 || Q_stricmp (arg, "flip") == 0)
	{
		qboolean want_active = (Q_stricmp (arg, "active") == 0);
		qboolean want_flip = (Q_stricmp (arg, "flip") == 0);
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_MAP;
		cl_vote.sel = 1;
		cl_vote.scroll = 0;
		cl_vote.maps_ready = true;
		cl_vote.maps_have_server_plays = true;
		cl_vote.maps_have_server_dates = true;
		cl_vote.map_sort_mode = KP_MAPSORT_POPULAR;
		if (cl_vote.map_count < 8)
		{
			static const struct { const char *bsp; const char *title; int plays; unsigned int mtime; } sample_maps[] = {
				{ "team_sr",             "Skid Row (Bagman)",        84, 927763200u },
				{ "vip_felicity_ext_b6", "Felicity VIP Escape (b6)", 63, 1796083200u },
				{ "team_pv",             "Poisonville",              58, 927763200u },
				{ "team_rc",             "Radio City",               52, 927763200u },
				{ "team_sy",             "Shipyard",                 44, 927763200u },
				{ "bom_550hope",         "550 South Hope",           39, 1796083200u },
				{ "team_valley_2026",    "Team Valley",              34, 1793491200u },
				{ "bom_dust_cz_b7",      "Dust CZ Crash Ed.",        29, 1767225600u },
				{ "team_arabian",        "Arabian Nights",           21, 1514764800u },
				{ "team_fucked_2018",    "Team Fucked 2018",         18, 1530403200u },
				{ "team_up",             "Uptown",                   12, 927763200u }
			};
			cl_vote.map_count = 0;
			for (i = 0; i < (int)(sizeof(sample_maps) / sizeof(sample_maps[0])); i++)
			{
				kp_vote_map_t *m = &cl_vote.maps[cl_vote.map_count++];
				memset (m, 0, sizeof(*m));
				VoteCopyStr (m->bsp, sample_maps[i].bsp, sizeof(m->bsp));
				VoteCopyStr (m->title, sample_maps[i].title, sizeof(m->title));
				m->plays = sample_maps[i].plays;
				m->mtime = sample_maps[i].mtime;
				m->flags = KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM;
			}
		}
		CL_Vote_RebuildFilteredMaps ();
		if (cl_vote.filtered_count > 1)
			cl_vote.sel = 1;
		if (want_active)
		{
			memset (cl_vote.sim_voters, 0, sizeof(cl_vote.sim_voters));
			cl_vote.sim_count = 10;
			for (i = 0; i < 10; i++)
			{
				cl_vote.sim_voters[i].connected = 1;
				cl_vote.sim_voters[i].choice = KP_VOTE_NONE;
			}
			for (i = 1; i <= 5; i++)
				cl_vote.sim_voters[i].choice = KP_VOTE_YES;
			cl_vote.sim_voters[6].choice = KP_VOTE_NO;
			cl_vote.local_sim = true;
			cl_vote.total_msec = 30000;
			cl_vote.msec_left = 24000;
			cl_vote.my_vote = KP_VOTE_NONE;
			VoteCopyStr (cl_vote.desc, "Change map: vip_felicity_ext_b6 (Felicity VIP Escape)", sizeof(cl_vote.desc));
			CL_Vote_SimRecompute ();
		}
		else
		{
			cl_vote.local_sim = false;
			cl_vote.status = KP_VSTAT_IDLE;
		}
		cl_vote.left_flip_start_ms = 0;
		cl_vote.flip_start_ms = want_flip ? (cls.realtime - 315) : 0;
		cl_vote.flip_freeze_ms = want_flip ? 315 : 0;
		return;
	}

	if (Q_stricmp (arg, "restart") == 0)
	{
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_MAP;
		cl_vote.left_hover = KP_VCAT_RESTART;
		cl_vote.flip_start_ms = 0;
		cl_vote.flip_freeze_ms = 0;
		cl_vote.left_flip_start_ms = 0;
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
		return;
	}

	if (Q_stricmp (arg, "server") == 0)
	{
		cl_vote.menu_open = false;
		cl_vote.local_sim = true;
		cl_vote.status = KP_VSTAT_PASSED;
		cl_vote.yes_count = 6;
		cl_vote.no_count = 0;
		cl_vote.abstain_count = 0;
		cl_vote.needed = 6;
		cl_vote.score = 6;
		cl_vote.unvoted_count = 4;
		cl_vote.total_msec = KP_VOTE_MOVE_DELAY_MS;
		cl_vote.msec_left = KP_VOTE_MOVE_DELAY_MS;
		cl_vote.my_vote = KP_VOTE_YES;
		cl_vote.update_realtime = cls.realtime;
		cl_vote.end_realtime = cls.realtime;
		VoteCopyStr (cl_vote.desc, "Move server: Boiler Room DM (127.0.0.1:31511)", sizeof(cl_vote.desc));
		return;
	}

	if (Q_stricmp (arg, "hud_voted") == 0)
	{
		cl_vote.menu_open = false;
		memset (cl_vote.sim_voters, 0, sizeof(cl_vote.sim_voters));
		cl_vote.sim_count = 10;
		for (i = 0; i < 10; i++)
		{
			cl_vote.sim_voters[i].connected = 1;
			cl_vote.sim_voters[i].choice = KP_VOTE_NONE;
		}
		for (i = 0; i <= 4; i++)
			cl_vote.sim_voters[i].choice = KP_VOTE_YES;
		cl_vote.sim_voters[5].choice = KP_VOTE_NO;
		cl_vote.local_sim = true;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = 18000;
		cl_vote.my_vote = KP_VOTE_YES;
		cl_vote.my_vote_realtime = cls.realtime;
		cl_vote.my_vote_hold_ms = 8000;
		VoteCopyStr (cl_vote.desc, "Change map: vip_felicity_ext_b6 (Felicity VIP Escape)", sizeof(cl_vote.desc));
		CL_Vote_SimRecompute ();
		return;
	}

	if (Q_stricmp (arg, "hud_passed") == 0)
	{
		cl_vote.menu_open = false;
		cl_vote.local_sim = true;
		cl_vote.status = KP_VSTAT_PASSED;
		cl_vote.yes_count = 6;
		cl_vote.no_count = 1;
		cl_vote.abstain_count = 1;
		cl_vote.needed = 5;
		cl_vote.score = 5;
		cl_vote.unvoted_count = 2;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = 0;
		cl_vote.my_vote = KP_VOTE_YES;
		cl_vote.update_realtime = cls.realtime;
		cl_vote.end_realtime = cls.realtime;
		VoteCopyStr (cl_vote.desc, "Change map: team_sr (Skid Row Bagman)", sizeof(cl_vote.desc));
		return;
	}

	if (Q_stricmp (arg, "hud_failed") == 0)
	{
		cl_vote.menu_open = false;
		cl_vote.local_sim = true;
		cl_vote.status = KP_VSTAT_FAILED;
		cl_vote.yes_count = 2;
		cl_vote.no_count = 5;
		cl_vote.abstain_count = 0;
		cl_vote.needed = 5;
		cl_vote.score = -3;
		cl_vote.unvoted_count = 3;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = 0;
		cl_vote.my_vote = KP_VOTE_NO;
		cl_vote.update_realtime = cls.realtime;
		cl_vote.end_realtime = cls.realtime;
		VoteCopyStr (cl_vote.desc, "Kick player: RudeThug", sizeof(cl_vote.desc));
		return;
	}

	if (Q_stricmp (arg, "hud_urgent") == 0)
	{
		cl_vote.menu_open = false;
		cl_vote.hud_odo_freeze_ms = 0;
		memset (cl_vote.sim_voters, 0, sizeof(cl_vote.sim_voters));
		cl_vote.sim_count = 10;
		for (i = 0; i < 10; i++)
		{
			cl_vote.sim_voters[i].connected = 1;
			cl_vote.sim_voters[i].choice = KP_VOTE_NONE;
		}
		for (i = 1; i <= 5; i++)
			cl_vote.sim_voters[i].choice = KP_VOTE_YES;
		cl_vote.sim_voters[6].choice = KP_VOTE_NO;
		cl_vote.local_sim = true;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = 4200;
		cl_vote.my_vote = KP_VOTE_NONE;
		cl_vote.my_vote_realtime = 0;
		cl_vote.my_vote_hold_ms = 0;
		VoteCopyStr (cl_vote.desc, "Set timelimit 20", sizeof(cl_vote.desc));
		CL_Vote_SimRecompute ();
		return;
	}

	if (Q_stricmp (arg, "odo_flip1") == 0 || Q_stricmp (arg, "odo_flip2") == 0)
	{
		qboolean phase2 = (Q_stricmp (arg, "odo_flip2") == 0);
		cl_vote.menu_open = false;
		memset (cl_vote.sim_voters, 0, sizeof(cl_vote.sim_voters));
		cl_vote.sim_count = 10;
		for (i = 0; i < 10; i++)
		{
			cl_vote.sim_voters[i].connected = 1;
			cl_vote.sim_voters[i].choice = KP_VOTE_NONE;
		}
		for (i = 1; i <= 5; i++)
			cl_vote.sim_voters[i].choice = KP_VOTE_YES;
		cl_vote.sim_voters[6].choice = KP_VOTE_NO;
		cl_vote.local_sim = true;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = phase2 ? 19000 : 28000;
		cl_vote.my_vote = KP_VOTE_NONE;
		cl_vote.my_vote_realtime = 0;
		cl_vote.my_vote_hold_ms = 0;
		VoteCopyStr (cl_vote.desc, "Change map: kpdm1 (The Alley)", sizeof(cl_vote.desc));
		CL_Vote_SimRecompute ();
		cl_vote.hud_slide = 1.0f;
		cl_vote.hud_last_status = cl_vote.status;
		VoteCopyStr (cl_vote.hud_last_desc, cl_vote.desc, sizeof(cl_vote.hud_last_desc));
		cl_vote.hud_flap_start_ms = 0;
		cl_vote.hud_odo_ndig = 2;
		if (!phase2)
		{
			/* Single-digit flip: 29 -> 28 (tens '2' rock-steady, ones '9' folding down to reveal '8') */
			cl_vote.hud_odo_old[0] = '2'; cl_vote.hud_odo_cur[0] = '2'; cl_vote.hud_odo_flip_ms[0] = 0;
			cl_vote.hud_odo_old[1] = '9'; cl_vote.hud_odo_cur[1] = '8'; cl_vote.hud_odo_flip_ms[1] = 1;
			cl_vote.hud_odo_freeze_ms = 72; /* mid FOLD_TOP (0..130ms) */
		}
		else
		{
			/* Double-digit rollover: 20 -> 19 (both '1' and '9' bottom halves unfolding over '2' and '0') */
			cl_vote.hud_odo_old[0] = '2'; cl_vote.hud_odo_cur[0] = '1'; cl_vote.hud_odo_flip_ms[0] = 1;
			cl_vote.hud_odo_old[1] = '0'; cl_vote.hud_odo_cur[1] = '9'; cl_vote.hud_odo_flip_ms[1] = 1;
			cl_vote.hud_odo_freeze_ms = 188; /* mid UNFOLD_BOT (130..260ms) */
		}
		return;
	}

	cl_vote.hud_odo_freeze_ms = 0;

	/* Start a simulated 10-player vote (need 6 to pass): 5 Yes + 1 No -> Score 4, need 2 more Yes */
	memset (cl_vote.sim_voters, 0, sizeof(cl_vote.sim_voters));
	cl_vote.sim_count = 10;
	for (i = 0; i < 10; i++)
	{
		cl_vote.sim_voters[i].connected = 1;
		cl_vote.sim_voters[i].is_spec = 0;
		cl_vote.sim_voters[i].choice = KP_VOTE_NONE;
	}
	/* Slot 0 is local player (unvoted so F1/F2/F3 can be tested); slots 1..5 Yes, slot 6 No */
	for (i = 1; i <= 5; i++)
		cl_vote.sim_voters[i].choice = KP_VOTE_YES;
	cl_vote.sim_voters[6].choice = KP_VOTE_NO;

	cl_vote.local_sim = true;
	cl_vote.total_msec = 30000;
	cl_vote.msec_left = 30000;
	cl_vote.my_vote = KP_VOTE_NONE;
	cl_vote.my_vote_realtime = 0;
	cl_vote.my_vote_hold_ms = 0;
	VoteCopyStr (cl_vote.desc, "Change map: kpdm1 (The Alley)", sizeof(cl_vote.desc));
	CL_Vote_SimRecompute ();
}

void CL_Vote_Init (void)
{
	if (!cl_vote_menu)
		cl_vote_menu = Cvar_Get ("cl_vote_menu", "1", CVAR_ARCHIVE);
	CL_Vote_EnsureKeyCvars ();
	Cmd_AddCommand ("vote", CL_Vote_Console_f);
	Cmd_AddCommand ("votecommands", CL_Vote_Commands_f);
	Cmd_AddCommand ("votecmds", CL_Vote_Commands_f);
	Cmd_AddCommand ("votemenu", CL_Vote_Menu_f);
	Cmd_AddCommand ("vote_yes", CL_Vote_Yes_f);
	Cmd_AddCommand ("vote_no", CL_Vote_No_f);
	Cmd_AddCommand ("vote_abstain", CL_Vote_Abstain_f);
	Cmd_AddCommand ("cl_vote_test", CL_Vote_Test_f);
	CL_Vote_ClearState ();
}

void CL_Vote_ClearState (void)
{
	memset (&cl_vote, 0, sizeof(cl_vote));
	cl_vote_last_counted_map[0] = 0;
	cl_vote.server_allow_vote = true;			/* default ON */
	cl_vote.server_allow_vote_server = true;	/* default ON */
	cl_vote.bot_skill = 1.0f;
	cl_vote.bot_chat = 1;
	cl_vote.bot_skill_sel = 2;					/* Medium */
	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_mode_sel = 0;
	cl_vote.bot_mode_hover = -1;
	cl_vote.bot_step_sel = 0;
	cl_vote.bot_step_hover = -1;
	cl_vote.set_choice_sel = 1;					/* Per Map */
	cl_vote.set_choice_hover = -1;
	cl_vote.num_edit_idx = -1;
	cl_vote.left_hover = -1;
}

qboolean CL_Vote_IsMenuOpen (void)
{
	return cl_vote.menu_open;
}

qboolean CL_Vote_IsActive (void)
{
	return cl_vote.status == KP_VSTAT_ACTIVE;
}

void CL_Vote_OpenMenu (void)
{
	float ui_s;

	if (cls.state != ca_active)
		return;
	if (cl_vote_menu && !cl_vote_menu->value)
		return;

	cl_vote.menu_open = true;
	cl_vote.screen = VMENU_MAP;		/* Default active tab on open: CHANGE MAP */
	cl_vote.sel = 0;
	cl_vote.scroll = 0;
	cl_vote.filter[0] = 0;
	cl_vote.filter_len = 0;
	cl_vote.last_click_ms = 0;
	cl_vote.flip_freeze_ms = 0;
	cl_vote.flip_start_ms = (cls.realtime > 0) ? cls.realtime : 1;
	cl_vote.left_flip_start_ms = (cls.realtime > 0) ? cls.realtime : 1;
	memset (cl_vote.row_flip_start_ms, 0, sizeof(cl_vote.row_flip_start_ms));
	cl_vote.row_keys_valid = false;
	cl_vote.row_prev_count = 0;
	cl_vote.last_flap_sfx_ms = 0;
	cl_vote.odo_count_valid = false;
	CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
	cl_vote.left_hover = -1;
	cl_vote.sb_dragging = false;
	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
	cl_vote.bot_mode_hover = -1;
	cl_vote.bot_mode_sel = CL_Vote_BotModeWireToBtn (CL_Vote_GetBotMode ());
	cl_vote.bot_step_hover = -1;
	cl_vote.bot_step_sel = 0;
	cl_vote.set_choice_hover = -1;
	CL_Vote_ClearNumEdit ();

	/* Immediately sync Win32 mouse capture state (releases cursor in windowed mode)
	   and flush any pending raw deltas so the cursor never jumps or fights on open. */
	IN_Frame ();
	IN_ClearStates ();

	ui_s = CL_Vote_MenuScale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	{
		float vw = (float)viddef.width / ui_s;
		float vh = (float)viddef.height / ui_s;
		if (!cl_vote.cursor_valid)
		{
			cl_vote.cursor_x = vw * 0.5f;
			cl_vote.cursor_y = vh * 0.5f;
			cl_vote.cursor_valid = true;
		}
		if (cl_vote.cursor_x < 0.0f) cl_vote.cursor_x = 0.0f;
		if (cl_vote.cursor_y < 0.0f) cl_vote.cursor_y = 0.0f;
		if (cl_vote.cursor_x > vw - 1.0f) cl_vote.cursor_x = vw - 1.0f;
		if (cl_vote.cursor_y > vh - 1.0f) cl_vote.cursor_y = vh - 1.0f;
	}
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	Key_ClearStates ();

	if (cl_vote.server_kpx)
	{
		if (!cl_vote.maps_ready && !cl_vote.maps_requested)
			CL_Vote_RequestKpxMaps ();
	}
	else if ((!cl_vote.maps_ready || cl_vote.maps_from_fallback
		|| cl_vote.legacy_ml_mode != CL_Vote_DetectClientMode ()) && !cl_vote.maps_requested)
	{
		/* Only query MonkeyMod / CompBots / Crash servers for "maplist"; never send unknown
		 * commands on vanilla 1.21 / non-vote servers where they would leak into public chat. */
		cl_vote.maps_ready = false;
		cl_vote.maps_from_fallback = false;
		if (CL_Vote_ServerSupportsLegacyVote ())
		{
			cl_vote.maps_requested = true;
			cl_vote.legacy_ml_state = 1;
			cl_vote.legacy_ml_time = cls.realtime;
			cl_vote.legacy_ml_last_ms = cls.realtime;
			CL_Vote_SendStringCmd ("maplist");
		}
		else
		{
			CL_Vote_PopulateLocalFallbackMaps ();
		}
	}
	CL_Vote_RebuildFilteredMaps ();
	CL_Vote_RebuildKickList ();
}

void CL_Vote_CloseMenu (void)
{
	if (!cl_vote.menu_open)
		return;
	CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
	cl_vote.menu_open = false;
	cl_vote.cursor_draw_custom = false;
	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_mode_hover = -1;
	cl_vote.bot_step_hover = -1;
	cl_vote.set_choice_hover = -1;
	cl_vote.left_hover = -1;
	cl_vote.sb_dragging = false;
	CL_Vote_ClearNumEdit ();
	IN_Frame ();
	IN_ClearStates ();
	Key_ClearStates ();
}

void CL_Vote_ToggleMenu (void)
{
	if (cl_vote.menu_open)
		CL_Vote_CloseMenu ();
	else
		CL_Vote_OpenMenu ();
}

/* ---- Geometry helper shared by drawing and mouse hit-testing (Twin Pawn-O-Matic Cabinets) ---- */

#define VOM_LEFT_CAT_COUNT		KP_VCAT_MAIN_COUNT	/* 6 main categories */
#define VOM_LEFT_EXIT_IDX		KP_VCAT_MAIN_COUNT	/* 6 = EXIT row */
#define VOM_LEFT_TOTAL_ROWS		(KP_VCAT_MAIN_COUNT + 1)

static const char *const s_vom_left_labels[VOM_LEFT_TOTAL_ROWS] = {
	"CHANGE MAP",
	"MOVE SERVER",
	"KICK PLAYER",
	"RESTART MAP",
	"BOT OPTIONS",
	"SERVER OPTS",
	"EXIT"
};

typedef struct
{
	int vw, vh;

	/* Overhead arched neon sign & vertical riser stems */
	int sign_x, sign_y, sign_w, sign_h;
	int stem_lx, stem_rx, stem_y0, stem_y1;
	int sub_y, sub_h;

	/* Left Categories cabinet (shorter, NO 'CATEGORIES' header, solid-metal spacer + EXIT) */
	int lx, ly, lw, lh;
	int l_seam_x;
	int l_ruby_x, l_ruby_sz;
	int l_card_x, l_card_w;
	int l_row_y[VOM_LEFT_TOTAL_ROWS];
	int l_row_h;
	int l_spacer_y, l_spacer_h;

	/* Right Content cabinet (noticeably wider, tight gap from Left cabinet) */
	int rx, ry, rw, rh;
	int r_hdr_h;
	int r_seam_x;
	int r_sel_x, r_sel_y, r_sel_w, r_sel_h;
	int r_odo_x, r_odo_y, r_odo_w, r_odo_h;

	/* Optional compact Active Vote strip inside top of right cabinet (ONLY when active!) */
	int act_y, act_h;
	int act_yes_x, act_yes_y, act_yes_w, act_yes_h;
	int act_no_x, act_no_y, act_no_w, act_no_h;
	int act_abs_x, act_abs_y, act_abs_w, act_abs_h;

	/* Optional Filter bar + standalone raised SORT / REFRESH / BACK button */
	qboolean has_filter;
	int filter_x, filter_y, filter_w, filter_h;
	int clear_x, clear_y, clear_w, clear_h;
	qboolean has_action_btn;
	int action_x, action_y, action_w, action_h;

	/* Right list rows, ruby column, machined vertical scrollbar rail */
	int body_y, body_h;
	int r_ruby_x, r_ruby_sz;
	int card_x, card_w;
	int row_h, row_gap, row_pitch;
	int vis_rows;

	int sb_x, sb_y, sb_w, sb_h;
	int sb_up_y, sb_up_h;
	int sb_dn_y, sb_dn_h;
	int sb_track_y, sb_track_h;

	/* Restart Map centered call-vote button */
	int restart_btn_x, restart_btn_y, restart_btn_w, restart_btn_h;

	/* Bot Debug back button inside top row */
	int botdbg_back_x, botdbg_back_y, botdbg_back_w, botdbg_back_h;

	/* Clean recessed hover-preview description strip (ZERO lit vertical accent bars!) */
	int det_x, det_y, det_w, det_h;
} vote_layout_t;

static qboolean CL_Vote_ScreenHasFilter (vote_menu_screen_t scr)
{
	return (scr == VMENU_MAP || scr == VMENU_SERVER || scr == VMENU_SETTINGS
		|| scr == VMENU_ADDBOT || scr == VMENU_REMOVEBOT) ? true : false;
}

static int CL_Vote_CountConnectedBots (void)
{
	int i, cnt = 0, max_c = CL_MAX_CLIENTS ();
	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	for (i = 0; i < max_c; i++)
	{
		if (i != cl.playernum && cl.clientinfo[i].name[0] && (cl.clientinfo[i].name[0] & 0x7f) == '+')
			cnt++;
	}
	return cnt;
}

static int CL_Vote_CountLiveBots (void)
{
	int i, cnt = 0, max_c = CL_MAX_CLIENTS ();
	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	for (i = 0; i < max_c; i++)
	{
		if (cl.clientinfo[i].name[0] && (cl.clientinfo[i].name[0] & 0x7f) == '+')
			cnt++;
	}
	if (cnt == 0 && cl_vote.bot_target_known && cl_vote.bot_target_count > 0)
		cnt = cl_vote.bot_target_count;
	return cnt;
}

static int CL_Vote_CountConnectedPlayers (void)
{
	int i, cnt = 0, max_c = CL_MAX_CLIENTS ();
	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	for (i = 0; i < max_c; i++)
	{
		if (cl.clientinfo[i].name[0])
			cnt++;
	}
	return cnt;
}

static void CL_Vote_GetCurrentMapInfo (char *out_bsp, int bsp_sz, char *out_title, int title_sz)
{
	const char *p = (cl.configstrings && cl.configstrings[CL_CS_MODELS () + 1][0])
		? cl.configstrings[CL_CS_MODELS () + 1] : "";
	const char *slash;
	size_t len;
	kp_vote_catalog_info_t cat;

	out_bsp[0] = 0;
	out_title[0] = 0;
	if (p[0])
	{
		slash = strrchr (p, '/');
		if (!slash)
			slash = strrchr (p, '\\');
		VoteCopyStr (out_bsp, slash ? slash + 1 : p, (size_t)bsp_sz);
		len = strlen (out_bsp);
		if (len > 4 && Q_stricmp (out_bsp + len - 4, ".bsp") == 0)
			out_bsp[len - 4] = 0;
	}
	if (out_bsp[0] && KP_Vote_LookupCatalog (out_bsp, &cat) && cat.title && cat.title[0])
	{
		VoteCopyStr (out_title, cat.title, (size_t)title_sz);
	}
	else if (cl.configstrings && cl.configstrings[CS_NAME][0])
	{
		KP_Vote_SanitizeText (cl.configstrings[CS_NAME], out_title, title_sz);
	}
	if (!out_bsp[0])
		VoteCopyStr (out_bsp, "current_map", (size_t)bsp_sz);
	if (!out_title[0])
		VoteCopyStr (out_title, out_bsp, (size_t)title_sz);
}

static void CL_Vote_GetHeaderInfo (const char **out_title, const char **out_odo_label, int *out_odo_count)
{
	const char *tab_title = "CHANGE MAP";
	const char *odo_label = "MAPS";
	int odo_count = cl_vote.filtered_count;

	switch (cl_vote.screen)
	{
	case VMENU_SERVER:
		tab_title = "MOVE SERVER";
		odo_label = "SERVERS";
		odo_count = cl_vote.srv_filtered_count;
		break;
	case VMENU_KICK:
		tab_title = "KICK PLAYER";
		odo_label = "PLAYERS";
		odo_count = cl_vote.kick_count;
		break;
	case VMENU_BOTS:
		tab_title = "BOT OPTIONS";
		odo_label = "BOTS";
		odo_count = CL_Vote_CountLiveBots ();
		break;
	case VMENU_ADDBOT:
		tab_title = "ADD SPECIFIC BOT";
		odo_label = "BOTS";
		odo_count = cl_vote.bot_filtered_count;
		break;
	case VMENU_REMOVEBOT:
		tab_title = "REMOVE SPECIFIC BOT";
		odo_label = "ACTIVE BOTS";
		odo_count = cl_vote.rem_bot_filtered_count;
		break;
	case VMENU_BOTDBG:
		tab_title = "BOT DEBUG";
		odo_label = "BOTS";
		odo_count = CL_Vote_CountLiveBots ();
		break;
	case VMENU_SETTINGS:
		tab_title = "SERVER OPTS";
		odo_label = "TOTAL OPTIONS";
		odo_count = cl_vote.set_filtered_count;
		break;
	case VMENU_MAP:
	default:
		tab_title = "CHANGE MAP";
		odo_label = "MAPS";
		odo_count = cl_vote.filtered_count;
		break;
	}
	if (out_title) *out_title = tab_title;
	if (out_odo_label) *out_odo_label = odo_label;
	if (out_odo_count) *out_odo_count = odo_count;
}

static void CL_Vote_TriggerFlip (void)
{
	cl_vote.flip_freeze_ms = 0;
	cl_vote.flip_start_ms = cls.realtime;
	if (cl_vote.flip_start_ms <= 0)
		cl_vote.flip_start_ms = 1;
	memset (cl_vote.row_flip_start_ms, 0, sizeof(cl_vote.row_flip_start_ms));
	cl_vote.row_keys_valid = false;
	cl_vote.row_prev_count = 0;
}

static void CL_Vote_SwitchTab (vote_menu_screen_t next_screen, qboolean animate)
{
	if (next_screen == VMENU_MAIN || next_screen == VMENU_RESTART)
		next_screen = VMENU_MAP;

	CL_Vote_ClearNumEdit ();
	cl_vote.screen = next_screen;
	cl_vote.sel = 0;
	cl_vote.scroll = 0;
	cl_vote.filter[0] = 0;
	cl_vote.filter_len = 0;
	cl_vote.sb_dragging = false;
	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_mode_hover = -1;
	cl_vote.bot_step_hover = -1;
	cl_vote.set_choice_hover = -1;

	if (animate)
	{
		CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		CL_Vote_TriggerFlip ();
	}
	else
		cl_vote.flip_start_ms = 0;

	if (next_screen == VMENU_MAP)
	{
		CL_Vote_RebuildFilteredMaps ();
	}
	else if (next_screen == VMENU_SERVER)
	{
		CL_Vote_RebuildFilteredServers (false);
		CL_Vote_RefreshServers (false);
	}
	else if (next_screen == VMENU_KICK)
	{
		CL_Vote_RebuildKickList ();
	}
	else if (next_screen == VMENU_BOTS)
	{
		cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
		cl_vote.bot_mode_sel = CL_Vote_BotModeWireToBtn (CL_Vote_GetBotMode ());
		cl_vote.bot_step_sel = 0;
	}
	else if (next_screen == VMENU_SETTINGS)
	{
		CL_Vote_RebuildFilteredSettings ();
	}
	else if (next_screen == VMENU_ADDBOT)
	{
		CL_Vote_OpenAddBotScreen ();
		if (animate)
			CL_Vote_TriggerFlip ();
	}
	else if (next_screen == VMENU_REMOVEBOT)
	{
		CL_Vote_OpenRemoveBotScreen ();
		if (animate)
			CL_Vote_TriggerFlip ();
	}
}

static void CL_Vote_GetLayout (vote_layout_t *L)
{
	float ui_s = CL_Vote_MenuScale ();
	int total_w, gap, avail_h, sign_stack_h, cab_top_y, y;
	int i, active_h, filter_block_h, desired_rows, min_rows;

	memset (L, 0, sizeof(*L));
	if (ui_s < 1.0f)
		ui_s = 1.0f;

	L->vw = (int)(viddef.width / ui_s);
	L->vh = (int)(viddef.height / ui_s);

	/* Twin cabinets width: compact Left (194) + tight gap (18) + noticeably wider Right (468) = 680 */
	L->lw = 194;
	gap = 18;
	L->rw = 468;
	total_w = L->lw + gap + L->rw;
	if (total_w > L->vw - 16)
	{
		float k = (float)(L->vw - 16) / (float)total_w;
		L->lw = (int)(L->lw * k);
		gap = (int)(gap * k);
		if (gap < 8) gap = 8;
		L->rw = (L->vw - 16) - L->lw - gap;
		total_w = L->lw + gap + L->rw;
	}

	L->lx = (L->vw - total_w) / 2;
	L->rx = L->lx + L->lw + gap;

	/* Overhead arched neon sign sizing */
	L->sign_w = 384;
	if (L->sign_w > total_w - 30)
		L->sign_w = total_w - 30;
	L->sign_h = (L->sign_w * 120) / 512;
	L->sub_h = 18;
	sign_stack_h = L->sign_h + 24;

	/* Right cabinet vertical budget (chunky 3D Pawn-O-Matic mitered bays b=5, flush stacked row_gap=0!) */
	L->r_hdr_h = 60;
	if (!cl_vote.server_allow_vote)
		active_h = 24;
	else if (cl_vote.status == KP_VSTAT_ACTIVE)
		active_h = 46;
	else
		active_h = 0;

	L->has_filter = CL_Vote_ScreenHasFilter (cl_vote.screen);
	filter_block_h = L->has_filter ? 30 : 0;

	L->row_h = 30;
	L->row_gap = 0;
	L->row_pitch = L->row_h + L->row_gap;
	L->det_h = 46;

	if (cl_vote.screen == VMENU_BOTDBG)
	{
		L->body_h = 250;
		L->vis_rows = 7;
	}
	else
	{
		desired_rows = 8;
		if (active_h >= 40 && desired_rows > 7)
			desired_rows = 7;
		min_rows = 5;
		avail_h = L->vh - 20 - sign_stack_h - L->r_hdr_h - active_h - filter_block_h - 8 - 10 - L->det_h - 12;
		L->vis_rows = desired_rows;
		while (L->vis_rows > min_rows && (L->vis_rows * L->row_h + (L->vis_rows - 1) * L->row_gap) > avail_h)
			L->vis_rows--;
		if (L->vis_rows < 4)
			L->vis_rows = 4;
		if (L->vis_rows > VOM_MAX_VIS_ROWS)
			L->vis_rows = VOM_MAX_VIS_ROWS;
		L->body_h = L->vis_rows * L->row_h + (L->vis_rows - 1) * L->row_gap;
	}

	L->rh = L->r_hdr_h + active_h + filter_block_h + 8 + L->body_h + 10 + L->det_h + 12;

	/* Left cabinet height (shorter than Right cabinet; flush-stacked 3D bays!) */
	L->l_row_h = 30;
	L->l_spacer_h = 16;
	L->lh = 14 + (VOM_LEFT_CAT_COUNT * L->l_row_h) + L->l_spacer_h + L->l_row_h + 14;

	/* Center the full neon-sign + twin-cabinets assembly vertically */
	cab_top_y = (L->vh - (sign_stack_h + L->rh)) / 2 + sign_stack_h;
	if (cab_top_y < sign_stack_h + 6)
		cab_top_y = sign_stack_h + 6;
	if (cab_top_y + L->rh > L->vh - 6)
		cab_top_y = L->vh - 6 - L->rh;
	if (cab_top_y < 60)
		cab_top_y = 60;

	L->ly = cab_top_y;
	L->ry = cab_top_y;

	/* Position overhead curved neon sign centered over screen, with BOTH vertical riser stems
	   anchored squarely onto the solid roofs of Left & Right cabinets! */
	{
		int sign_cx = L->vw / 2 - 4;
		int min_lx = L->lx + 24;
		int max_lx = L->lx + L->lw - 22;
		int flx;

		L->sign_x = sign_cx - L->sign_w / 2;
		flx = L->sign_x + (int)(L->sign_w * 0.059f + 0.5f);
		if (flx > max_lx)
			L->sign_x -= (flx - max_lx);
		if (flx < min_lx)
			L->sign_x += (min_lx - flx);

		L->sign_y = cab_top_y - sign_stack_h + 4;
		if (L->sign_y < 2)
			L->sign_y = 2;

		L->stem_lx = L->sign_x + (int)(L->sign_w * 0.059f + 0.5f);
		L->stem_rx = L->sign_x + (int)(L->sign_w * 0.941f + 0.5f);
		L->stem_y0 = L->sign_y + (int)(L->sign_h * 0.640f + 0.5f);
		L->stem_y1 = cab_top_y;
		L->sub_y = L->sign_y + L->sign_h - 4;
		if (L->sub_y + L->sub_h > cab_top_y - 4)
			L->sub_y = cab_top_y - L->sub_h - 4;
	}

	/* Left cabinet internal slots (flush stacked 3D bays, solid iron spacer above EXIT) */
	L->l_seam_x = L->lx + 40;
	L->l_ruby_sz = 22;
	L->l_ruby_x = L->lx + 13;
	L->l_card_x = L->l_seam_x + 6;
	L->l_card_w = (L->lx + L->lw - 11) - L->l_card_x;

	y = L->ly + 14;
	for (i = 0; i < VOM_LEFT_CAT_COUNT; i++)
	{
		L->l_row_y[i] = y;
		y += L->l_row_h;
	}
	L->l_spacer_y = y;
	y += L->l_spacer_h;
	L->l_row_y[VOM_LEFT_EXIT_IDX] = y;

	/* Right cabinet header: active title slot (left) + 3- or 4-digit hinged Odometer (right) */
	{
		int odo_count = 0;
		CL_Vote_GetHeaderInfo (NULL, NULL, &odo_count);
		L->r_odo_w = (odo_count >= 1000) ? 116 : 90;
	}
	L->r_odo_h = 30;
	L->r_odo_x = L->rx + L->rw - 14 - L->r_odo_w;
	L->r_odo_y = L->ry + 19;

	L->r_sel_x = L->rx + 14;
	L->r_sel_y = L->ry + 19;
	L->r_sel_w = (L->r_odo_x - 10) - L->r_sel_x;
	L->r_sel_h = 30;

	/* Right cabinet vertical stack below header */
	y = L->ry + L->r_hdr_h;

	/* Optional Active Vote strip */
	L->act_y = y;
	L->act_h = active_h;
	if (cl_vote.status == KP_VSTAT_ACTIVE && cl_vote.server_allow_vote)
	{
		int ax = L->rx + 14;
		int aw = L->rw - 28;
		int bgap = 6;
		int bw = (aw - bgap * 2) / 3;
		int by = y + 20;
		L->act_yes_x = ax;              L->act_yes_y = by; L->act_yes_w = bw; L->act_yes_h = 18;
		L->act_no_x  = ax + bw + bgap;  L->act_no_y  = by; L->act_no_w  = bw; L->act_no_h  = 18;
		L->act_abs_x = ax + (bw + bgap) * 2; L->act_abs_y = by; L->act_abs_w = aw - (bw + bgap) * 2; L->act_abs_h = 18;
	}
	y += active_h;

	/* Optional Filter bar + standalone raised SORT / REFRESH / BACK button */
	L->has_action_btn = false;
	if (L->has_filter)
	{
		int fy = y + 4;
		int fh = 24;
		L->filter_x = L->rx + 14;
		L->filter_y = fy;
		L->filter_h = fh;

		if (cl_vote.screen == VMENU_MAP)
		{
			L->has_action_btn = true;
			L->action_w = 128;
		}
		else if (cl_vote.screen == VMENU_SERVER)
		{
			L->has_action_btn = true;
			L->action_w = 78;
		}
		else if (cl_vote.screen == VMENU_ADDBOT || cl_vote.screen == VMENU_REMOVEBOT)
		{
			L->has_action_btn = true;
			L->action_w = 104;
		}

		if (L->has_action_btn)
		{
			L->action_h = fh;
			L->action_x = L->rx + L->rw - 14 - L->action_w;
			L->action_y = fy;
			/* Clean solid cabinet steel separation (10 virtual px) between Filter box & Sort button! */
			L->filter_w = (L->action_x - 10) - L->filter_x;
		}
		else
		{
			L->filter_w = L->rw - 28;
		}

		L->clear_w = 34;
		L->clear_h = 14;
		L->clear_x = L->filter_x + L->filter_w - L->clear_w - 4;
		L->clear_y = L->filter_y + (L->filter_h - L->clear_h) / 2;
		y += filter_block_h;
	}

	y += 8;
	L->body_y = y;

	/* Right cabinet ruby rail, split-flap cards, and machined 3D scrollbar rail */
	L->r_seam_x = L->rx + 40;
	L->r_ruby_sz = 22;
	L->r_ruby_x = L->rx + 13;

	L->sb_w = 16;
	L->sb_x = L->rx + L->rw - 12 - L->sb_w;
	L->sb_y = L->body_y;
	L->sb_h = L->body_h;
	L->sb_up_h = 16;
	L->sb_dn_h = 16;
	L->sb_up_y = L->sb_y + 2;
	L->sb_dn_y = L->sb_y + L->sb_h - 2 - L->sb_dn_h;
	L->sb_track_y = L->sb_up_y + L->sb_up_h + 2;
	L->sb_track_h = L->sb_dn_y - 2 - L->sb_track_y;
	if (L->sb_track_h < 16)
		L->sb_track_h = 16;

	L->card_x = L->r_seam_x + 6;
	L->card_w = (L->sb_x - 8) - L->card_x;

	/* Restart Map prominent centered call-vote button */
	L->restart_btn_w = 236;
	if (L->restart_btn_w > L->rw - 48)
		L->restart_btn_w = L->rw - 48;
	L->restart_btn_h = 32;
	L->restart_btn_x = L->rx + (L->rw - L->restart_btn_w) / 2;
	L->restart_btn_y = L->body_y + 116;

	/* Bot Debug back button */
	L->botdbg_back_x = L->rx + 12;
	L->botdbg_back_y = L->body_y;
	L->botdbg_back_w = 54;
	L->botdbg_back_h = 16;

	/* Bottom recessed hover-preview description strip */
	L->det_x = L->rx + 14;
	L->det_y = L->body_y + L->body_h + 10;
	L->det_w = L->rw - 28;
}

static void CL_Vote_GetBotModeBtnRect (const vote_layout_t *L, int ry, int idx,
	int *bx, int *by, int *bw, int *bh)
{
	int x0 = L->card_x + L->card_w - 208;
	int right = L->card_x + L->card_w - 14;
	int gap = 4;
	int w = (right - x0 - gap * 2) / 3;
	int h = L->row_h - 14;

	if (x0 < L->card_x + 96) x0 = L->card_x + 96;
	w = (right - x0 - gap * 2) / 3;
	if (w < 34) w = 34;
	if (h < 14) h = 14;
	*bx = x0 + idx * (w + gap);
	*bw = (idx == 2) ? (right - *bx) : w;
	*by = ry + (L->row_h - h) / 2;
	*bh = h;
}

static void CL_Vote_GetBotSkillBtnRect (const vote_layout_t *L, int ry, int tier,
	int *bx, int *by, int *bw, int *bh)
{
	int x0 = L->card_x + 108;
	int right = L->card_x + L->card_w - 14;
	int gap = 3;
	int avail = right - x0;
	int w = (avail - gap * (KP_VOTE_BOTSKILL_COUNT - 1)) / KP_VOTE_BOTSKILL_COUNT;
	int h = L->row_h - 14;

	if (w < 32) w = 32;
	if (h < 14) h = 14;
	*bx = x0 + tier * (w + gap);
	*bw = (tier == KP_VOTE_BOTSKILL_COUNT - 1) ? (right - *bx) : w;
	if (*bw < 32) *bw = 32;
	*bh = h;
	*by = ry + (L->row_h - h) / 2;
}

static void CL_Vote_GetBotStepBtnRect (const vote_layout_t *L, int ry, int idx,
	int *bx, int *by, int *bw, int *bh)
{
	int right = L->card_x + L->card_w - 14;
	int w = 74;
	int gap = 6;
	int h = L->row_h - 14;
	int x0 = right - (w * 2 + gap);

	if (h < 14) h = 14;
	*bx = x0 + idx * (w + gap);
	*bw = w;
	*by = ry + (L->row_h - h) / 2;
	*bh = h;
}

static void CL_Vote_GetSettingChoiceBtnRect (const vote_layout_t *L, int ry,
	const vote_setting_def_t *s, int idx, int *bx, int *by, int *bw, int *bh)
{
	int x0 = L->card_x + 164;
	int right = L->card_x + L->card_w - 14;
	int gap = 3;
	int avail = right - x0;
	int count = (s && s->choice_count > 0) ? s->choice_count : 1;
	int widths[4];
	int total_w = 0, i, cur_x;
	int h = L->row_h - 14;

	if (count > 4) count = 4;
	for (i = 0; i < count; i++)
	{
		const char *lbl = (s && s->choice_labels[i]) ? s->choice_labels[i] : "";
		int need = (int)strlen (lbl) * 6 + 10;
		if (need < 34) need = 34;
		widths[i] = need;
		total_w += need;
	}
	{
		int usable = avail - gap * (count - 1);
		if (usable < count * 28) usable = count * 28;
		if (total_w <= usable)
		{
			int extra = (usable - total_w) / count;
			for (i = 0; i < count; i++)
				widths[i] += extra;
		}
		else if (total_w > 0)
		{
			for (i = 0; i < count; i++)
			{
				widths[i] = (widths[i] * usable) / total_w;
				if (widths[i] < 28) widths[i] = 28;
			}
		}
	}

	if (h < 14) h = 14;
	cur_x = x0;
	for (i = 0; i < idx && i < count; i++)
		cur_x += widths[i] + gap;
	*bx = cur_x;
	*bw = (idx == count - 1) ? (right - cur_x) : widths[idx];
	if (*bw < 28) *bw = 28;
	*bh = h;
	*by = ry + (L->row_h - h) / 2;
}

static void CL_Vote_GetSettingsNumRects (const vote_layout_t *L, int ry,
	int *in_x, int *in_y, int *in_w, int *in_h,
	int *btn_x, int *btn_y, int *btn_w, int *btn_h)
{
	int right = L->card_x + L->card_w - 14;
	int bw = 46;
	int iw = 70;
	int h = L->row_h - 14;

	if (h < 14) h = 14;
	*btn_w = bw;
	*btn_x = right - bw;
	*btn_y = ry + (L->row_h - h) / 2;
	*btn_h = h;

	*in_w = iw;
	*in_x = *btn_x - 4 - iw;
	*in_y = *btn_y;
	*in_h = h;
}

static void CL_Vote_GetBotCountNumRects (const vote_layout_t *L, int ry,
	int *in_x, int *in_y, int *in_w, int *in_h,
	int *btn_x, int *btn_y, int *btn_w, int *btn_h)
{
	CL_Vote_GetSettingsNumRects (L, ry, in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h);
}

static void BotDbgAddBtn (botdbg_btn_t *btns, int *n, int x, int y, int w, int h,
	botdbg_btn_kind_t kind, int ival, const char *arg, const char *label)
{
	botdbg_btn_t *b;
	if (*n >= KP_VOTE_MAX_BOTDBG_BTNS)
		return;
	b = &btns[(*n)++];
	b->x = x; b->y = y; b->w = w; b->h = h;
	b->kind = kind;
	b->ival = ival;
	b->arg = arg;
	VoteCopyStr (b->label, label, sizeof(b->label));
}

static void CL_Vote_BuildBotDbgLayout (const vote_layout_t *L, botdbg_btn_t *btns, int *out_count,
	int *out_sec_y)
{
	int n = 0;
	int x0 = L->rx + 12;
	int iw = L->rw - 24;
	int y = L->body_y;
	int gap = 4;
	int i;

	/* Row 0: [< Back] (reserved at L->botdbg_back_*) + Presets + Target + Debug HUD */
	{
		int rx0 = L->botdbg_back_x + L->botdbg_back_w + gap;
		int rw0 = (x0 + iw) - rx0;
		int bw_all = 48, bw_none = 52, bw_show = 76, bw_hud = 74;
		int bw_tgt = rw0 - (bw_all + bw_none + bw_show + bw_hud + gap * 4);
		int cx = rx0;
		if (bw_tgt < 72) bw_tgt = 72;
		BotDbgAddBtn (btns, &n, cx, y, bw_all, 16, BDBG_PRESET, 0, "all", "All On");
		cx += bw_all + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_none, 16, BDBG_PRESET, 0, "none", "All Off");
		cx += bw_none + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_show, 16, BDBG_PRESET, 0, "showcase", "Showcase");
		cx += bw_show + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_tgt, 16, BDBG_TARGET, 0, NULL, s_botdbg_target_labels[cl_vote.botdbg_target & 3]);
		cx += bw_tgt + gap;
		BotDbgAddBtn (btns, &n, cx, y, (x0 + iw) - cx, 16, BDBG_HUD, 0, NULL,
			cl_vote.botdbg_hud ? "[x] HUD" : "[ ] HUD");
	}
	y += 20;

	/* Section 1: 14 Behavior Checkboxes (2 columns x 7 rows) */
	if (out_sec_y) out_sec_y[0] = y;
	y += 10;
	{
		int cw = (iw - gap) / 2;
		for (i = 0; i < 14; i++)
		{
			int col = i / 7;
			int row = i % 7;
			int bx = x0 + col * (cw + gap);
			int by = y + row * 15;
			qboolean on = ((cl_vote.botdbg_mask & (1u << i)) != 0);
			char lbl[44];
			Com_sprintf (lbl, sizeof(lbl), "[%c] %s", on ? 'x' : ' ', s_botdbg_bit_names[i]);
			BotDbgAddBtn (btns, &n, bx, by, cw, 14, BDBG_BIT, i, NULL, lbl);
		}
	}
	y += 7 * 15 + 4;

	/* Section 2: Animations & Combat (2 rows) */
	if (out_sec_y) out_sec_y[1] = y;
	y += 10;
	{
		int bw6 = (iw - gap * 5) / 6;
		int cx = x0;
		char wlbl[44], plbl[44];
		Com_sprintf (wlbl, sizeof(wlbl), "Weap:%s", s_botdbg_weapon_labels[cl_vote.botdbg_weapon % 9]);
		Com_sprintf (plbl, sizeof(plbl), "Pace:%s", s_botdbg_pace_labels[cl_vote.botdbg_pace % 5]);

		BotDbgAddBtn (btns, &n, cx, y, bw6, 15, BDBG_DO, 0, "reload", "Reload"); cx += bw6 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6, 15, BDBG_DO, 0, "nextweap", "Next Wp"); cx += bw6 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 + 14, 15, BDBG_WEAP_CYCLE, 0, NULL, wlbl); cx += bw6 + 14 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 - 6, 15, BDBG_WEAP_GIVE, 0, NULL, "Give Wp"); cx += bw6 - 6 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 - 4, 15, BDBG_DO, 0, "crouch", "Crouch"); cx += bw6 - 4 + gap;
		BotDbgAddBtn (btns, &n, cx, y, (x0 + iw) - cx, 15, BDBG_DO, 0, "jump", "Jump");

		y += 17;
		{
			int bw4 = (iw - gap * 3) / 4;
			cx = x0;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "fire", "Fire Burst"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "grenade", "Throw Nade"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "taunt", "Voice Taunt"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, (x0 + iw) - cx, 15, BDBG_PACE_CYCLE, 0, NULL, plbl);
		}
	}
	y += 19;

	/* Section 3: Bagman / Economy QA */
	if (out_sec_y) out_sec_y[2] = y;
	y += 10;
	{
		int bw4 = (iw - gap * 3) / 4;
		int cx = x0;
		BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "givebag 200", "Give $200 Bag"); cx += bw4 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "givecash 100", "Give $100 Cash"); cx += bw4 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "raidsafe", "Force Raid Safe"); cx += bw4 + gap;
		BotDbgAddBtn (btns, &n, cx, y, (x0 + iw) - cx, 15, BDBG_DO, 0, "gotocash", "Go To Cash Drop");
	}
	y += 19;

	/* Section 4: Ragdoll & Placement QA */
	if (out_sec_y) out_sec_y[3] = y;
	y += 10;
	{
		int bw5 = (iw - gap * 4) / 5;
		int cx = x0;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill bullet", "Kill Bullet"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill shotgun", "Kill Shotgn"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill rocket", "Kill Rocket"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "hurt 50", "Hurt -50 HP"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, (x0 + iw) - cx, 15, BDBG_DO, 0, "tphere", "Teleport Here");
	}

	*out_count = n;
}

static qboolean PtInRect (float px, float py, int rx, int ry, int rw, int rh)
{
	return (px >= (float)rx && px < (float)(rx + rw) && py >= (float)ry && py < (float)(ry + rh));
}

static qboolean VotePtInPanel (const vote_layout_t *L, float px, float py)
{
	if (PtInRect (px, py, L->lx, L->ly, L->lw, L->lh))
		return true;
	if (PtInRect (px, py, L->rx, L->ry, L->rw, L->rh))
		return true;
	if (PtInRect (px, py, L->sign_x, L->sign_y, L->sign_w, (L->ly - L->sign_y) + 4))
		return true;
	return false;
}

static int CL_Vote_CurrentListCount (void)
{
	switch (cl_vote.screen)
	{
	case VMENU_MAP:      return cl_vote.filtered_count;
	case VMENU_SERVER:   return cl_vote.srv_filtered_count;
	case VMENU_KICK:     return cl_vote.kick_count;
	case VMENU_BOTS:     return CL_Vote_BotItemCount ();
	case VMENU_SETTINGS: return cl_vote.set_filtered_count;
	case VMENU_ADDBOT:    return cl_vote.bot_filtered_count;
	case VMENU_REMOVEBOT: return cl_vote.rem_bot_filtered_count;
	case VMENU_RESTART:   return 1;
	default:             return 0;
	}
}

static void CL_Vote_GetScrollThumbRect (const vote_layout_t *L, int total_items, int *ty, int *th)
{
	int max_scroll = total_items - L->vis_rows;
	int track_h = L->sb_track_h;
	int thumb_h, thumb_y;

	if (total_items <= L->vis_rows || max_scroll <= 0)
	{
		*ty = L->sb_track_y;
		*th = track_h;
		return;
	}
	thumb_h = (track_h * L->vis_rows) / total_items;
	if (thumb_h < 22)
		thumb_h = 22;
	if (thumb_h > track_h)
		thumb_h = track_h;
	thumb_y = L->sb_track_y + ((track_h - thumb_h) * cl_vote.scroll) / max_scroll;
	*ty = thumb_y;
	*th = thumb_h;
}

static void CL_Vote_EnsureSelVisible (int vis_rows, int total_items)
{
	if (total_items <= 0)
	{
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		return;
	}
	if (cl_vote.sel < 0)
		cl_vote.sel = 0;
	if (cl_vote.sel >= total_items)
		cl_vote.sel = total_items - 1;
	if (cl_vote.sel < cl_vote.scroll)
		cl_vote.scroll = cl_vote.sel;
	if (cl_vote.sel >= cl_vote.scroll + vis_rows)
		cl_vote.scroll = cl_vote.sel - vis_rows + 1;
	if (cl_vote.scroll < 0)
		cl_vote.scroll = 0;
	if (cl_vote.scroll > total_items - vis_rows)
	{
		cl_vote.scroll = total_items - vis_rows;
		if (cl_vote.scroll < 0)
			cl_vote.scroll = 0;
	}
}

static void CL_Vote_UpdateScrollDrag (const vote_layout_t *L)
{
	int total_items = CL_Vote_CurrentListCount ();
	int max_scroll = total_items - L->vis_rows;
	int ty, th, usable;
	float rel;

	if (!cl_vote.sb_dragging || max_scroll <= 0)
		return;
	CL_Vote_GetScrollThumbRect (L, total_items, &ty, &th);
	usable = L->sb_track_h - th;
	if (usable <= 0)
		return;
	rel = (cl_vote.cursor_y - cl_vote.sb_drag_offset - (float)L->sb_track_y) / (float)usable;
	if (rel < 0.0f) rel = 0.0f;
	if (rel > 1.0f) rel = 1.0f;
	cl_vote.scroll = (int)(rel * (float)max_scroll + 0.5f);
	if (cl_vote.scroll < 0) cl_vote.scroll = 0;
	if (cl_vote.scroll > max_scroll) cl_vote.scroll = max_scroll;
}

static void CL_Vote_UpdateHover (void)
{
	vote_layout_t L;
	int i, row;

	if (!cl_vote.menu_open || !cl_vote.cursor_valid)
		return;
	CL_Vote_GetLayout (&L);

	if (cl_vote.sb_dragging && !IN_IsPrimaryMouseDown ())
		cl_vote.sb_dragging = false;

	if (cl_vote.sb_dragging)
	{
		CL_Vote_UpdateScrollDrag (&L);
		return;
	}

	/* Left cabinet hover detection (6 categories + EXIT) */
	cl_vote.left_hover = -1;
	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.lx, L.ly, L.lw, L.lh))
	{
		for (i = 0; i < VOM_LEFT_TOTAL_ROWS; i++)
		{
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.lx + 6, L.l_row_y[i], L.lw - 12, L.l_row_h))
			{
				cl_vote.left_hover = i;
				break;
			}
		}
	}

	if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0;
		CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
		for (i = 0; i < n; i++)
		{
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btns[i].x, btns[i].y, btns[i].w, btns[i].h))
			{
				cl_vote.sel = i;
				break;
			}
		}
		return;
	}

	if (cl_vote.screen == VMENU_RESTART)
		return;

	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_mode_hover = -1;
	cl_vote.bot_step_hover = -1;
	cl_vote.set_choice_hover = -1;

	/* Right cabinet list rows (ruby socket OR split-flap card) */
	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.r_ruby_x - 2, L.body_y,
		(L.card_x + L.card_w) - (L.r_ruby_x - 2), L.body_h))
	{
		int local_y = (int)cl_vote.cursor_y - L.body_y;
		row = local_y / L.row_pitch;
		if (row >= 0 && row < L.vis_rows && (local_y % L.row_pitch) < L.row_h)
		{
			int idx = cl_vote.scroll + row;
			int ry = L.body_y + row * L.row_pitch;
			if (cl_vote.screen == VMENU_MAP)
			{
				if (idx >= 0 && idx < cl_vote.filtered_count)
					cl_vote.sel = idx;
			}
			else if (cl_vote.screen == VMENU_SERVER)
			{
				if (idx >= 0 && idx < cl_vote.srv_filtered_count)
					cl_vote.sel = idx;
			}
			else if (cl_vote.screen == VMENU_KICK)
			{
				if (idx >= 0 && idx < cl_vote.kick_count)
					cl_vote.sel = idx;
			}
			else if (cl_vote.screen == VMENU_ADDBOT)
			{
				if (idx >= 0 && idx < cl_vote.bot_filtered_count)
					cl_vote.sel = idx;
			}
			else if (cl_vote.screen == VMENU_REMOVEBOT)
			{
				if (idx >= 0 && idx < cl_vote.rem_bot_filtered_count)
					cl_vote.sel = idx;
			}
			else if (cl_vote.screen == VMENU_BOTS)
			{
				int bcnt = CL_Vote_BotItemCount ();
				if (idx >= 0 && idx < bcnt)
				{
					const vote_bot_item_t *bi = &s_vote_bot_items[idx];
					if (!cl_vote.num_edit_active)
						cl_vote.sel = idx;
					if (bi->kind == VBOT_MODE_BTNS)
					{
						int m;
						for (m = 0; m < 3; m++)
						{
							int bx, by, bw, bh;
							CL_Vote_GetBotModeBtnRect (&L, ry, m, &bx, &by, &bw, &bh);
							if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
							{
								cl_vote.bot_mode_hover = m;
								cl_vote.bot_mode_sel = m;
								break;
							}
						}
					}
					else if (bi->kind == VBOT_SKILL_BTNS)
					{
						int t;
						for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
						{
							int bx, by, bw, bh;
							CL_Vote_GetBotSkillBtnRect (&L, ry, t, &bx, &by, &bw, &bh);
							if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
							{
								cl_vote.bot_skill_hover = t;
								cl_vote.bot_skill_sel = t;
								break;
							}
						}
					}
					else if (bi->kind == VBOT_STEP_BTNS)
					{
						int k;
						for (k = 0; k < 2; k++)
						{
							int bx, by, bw, bh;
							CL_Vote_GetBotStepBtnRect (&L, ry, k, &bx, &by, &bw, &bh);
							if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
							{
								cl_vote.bot_step_hover = k;
								cl_vote.bot_step_sel = k;
								break;
							}
						}
					}
				}
			}
			else if (cl_vote.screen == VMENU_SETTINGS)
			{
				if (!cl_vote.num_edit_active && idx >= 0 && idx < cl_vote.set_filtered_count)
				{
					int sidx = cl_vote.set_filtered_idx[idx];
					const vote_setting_def_t *s = &s_vote_settings[sidx];
					if (cl_vote.sel != idx && s->kind == VSET_CHOICES)
						cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s);
					cl_vote.sel = idx;
					if (s->kind == VSET_CHOICES && s->choice_count > 0)
					{
						int c;
						for (c = 0; c < s->choice_count; c++)
						{
							int bx, by, bw, bh;
							CL_Vote_GetSettingChoiceBtnRect (&L, ry, s, c, &bx, &by, &bw, &bh);
							if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
							{
								cl_vote.set_choice_hover = c;
								cl_vote.set_choice_sel = c;
								break;
							}
						}
					}
				}
			}
		}
	}
}

void CL_Vote_MousePos (int win_x, int win_y)
{
	float ui_s;

	if (!cl_vote.menu_open || IN_IsMouseCaptured ())
		return;
	ui_s = CL_Vote_MenuScale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	cl_vote.cursor_x = (float)win_x / ui_s;
	cl_vote.cursor_y = (float)win_y / ui_s;
	cl_vote.cursor_valid = true;
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();
	CL_Vote_UpdateHover ();
}

void CL_Vote_VRMousePos (int win_x, int win_y)
{
	float ui_s;

	if (!cl_vote.menu_open)
		return;
	ui_s = CL_Vote_MenuScale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;
	cl_vote.cursor_x = (float)win_x / ui_s;
	cl_vote.cursor_y = (float)win_y / ui_s;
	cl_vote.cursor_valid = true;
	cl_vote.cursor_draw_custom = true;
	CL_Vote_UpdateHover ();
}

void CL_Vote_MouseDelta (float dx, float dy)
{
	vote_layout_t L;
	float scale;

	if (!cl_vote.menu_open)
		return;
	CL_Vote_GetLayout (&L);
	if (!cl_vote.cursor_valid)
	{
		cl_vote.cursor_x = L.vw * 0.5f;
		cl_vote.cursor_y = L.vh * 0.5f;
		cl_vote.cursor_valid = true;
	}
	scale = KP_Vote_MouseSpeedScale (sensitivity ? sensitivity->value : 3.0f);
	cl_vote.cursor_x += dx * scale;
	cl_vote.cursor_y += dy * scale;
	if (cl_vote.cursor_x < 0.0f) cl_vote.cursor_x = 0.0f;
	if (cl_vote.cursor_y < 0.0f) cl_vote.cursor_y = 0.0f;
	if (cl_vote.cursor_x > (float)(L.vw - 1)) cl_vote.cursor_x = (float)(L.vw - 1);
	if (cl_vote.cursor_y > (float)(L.vh - 1)) cl_vote.cursor_y = (float)(L.vh - 1);
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();
	CL_Vote_UpdateHover ();
}

static void CL_Vote_ActivateCurrent (void)
{
	qboolean can_call = cl_vote.server_allow_vote && (cl_vote.status != KP_VSTAT_ACTIVE);

	if (cl_vote.screen == VMENU_MAP)
	{
		if (can_call && cl_vote.filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.filtered_count)
		{
			int midx = cl_vote.filtered_idx[cl_vote.sel];
			CL_Vote_CallMap (cl_vote.maps[midx].bsp);
		}
	}
	else if (cl_vote.screen == VMENU_SERVER)
	{
		if (can_call && (!cl_vote.server_kpx || cl_vote.server_allow_vote_server)
			&& cl_vote.srv_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.srv_filtered_count)
		{
			int sidx = cl_vote.srv_filtered_idx[cl_vote.sel];
			if (sidx >= 0 && sidx < vote_server_count)
				CL_Vote_CallServer (&vote_servers[sidx]);
		}
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		if (can_call && cl_vote.kick_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.kick_count)
			CL_Vote_CallKick (cl_vote.kick_slots[cl_vote.sel]);
	}
	else if (cl_vote.screen == VMENU_RESTART)
	{
		if (can_call)
			CL_Vote_CallRestart ();
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		int bcnt = CL_Vote_BotItemCount ();
		if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS)
		{
			CL_Vote_SubmitNumEdit ();
			return;
		}
		if (cl_vote.sel >= 0 && cl_vote.sel < bcnt)
		{
			const vote_bot_item_t *bi = &s_vote_bot_items[cl_vote.sel];
			if (bi->kind == VBOT_DEBUG)
			{
				if (cl_vote.botdbg_allowed)
					CL_Vote_SwitchTab (VMENU_BOTDBG, true);
				return;
			}
			if (!can_call || !CL_Vote_ServerHasBots ())
				return;
			if (bi->kind == VBOT_MODE_BTNS)
			{
				int wire = CL_Vote_BotModeBtnToWire (cl_vote.bot_mode_sel);
				if (wire != CL_Vote_GetBotMode ())
					CL_Vote_CallBotMode (wire);
			}
			else if (bi->kind == VBOT_SKILL_BTNS)
			{
				CL_Vote_CallBotSkill (cl_vote.bot_skill_sel);
			}
			else if (bi->kind == VBOT_COUNT_NUM)
			{
				CL_Vote_StartNumEdit (VMENU_BOTS, 0);
			}
			else if (bi->kind == VBOT_STEP_BTNS)
			{
				if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
					Com_Printf ("Bot voting is not supported on this server.\n");
				else
					Cbuf_AddText (cl_vote.bot_step_sel == 0 ? "cmd vote morebots\n" : "cmd vote lessbots\n");
				CL_Vote_CloseMenu ();
			}
			else if (bi->kind == VBOT_ADDBOT)
			{
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
				CL_Vote_OpenAddBotScreen ();
				CL_Vote_TriggerFlip ();
			}
			else if (bi->kind == VBOT_REMOVEBOT)
			{
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
				CL_Vote_OpenRemoveBotScreen ();
				CL_Vote_TriggerFlip ();
			}
			else if (bi->kind == VBOT_CHAT_TOGGLE)
			{
				int chat_on = CL_Vote_GetLiveBool ("jb_chat", 1);
				if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
					Com_Printf ("Bot voting is not supported on this server.\n");
				else
					Cbuf_AddText (chat_on ? "cmd vote botchat off\n" : "cmd vote botchat on\n");
				CL_Vote_CloseMenu ();
			}
		}
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		char cv[64], val[64];
		if (!can_call)
			return;
		if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_SETTINGS)
		{
			CL_Vote_SubmitNumEdit ();
			return;
		}
		if (CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val)))
		{
			CL_Vote_CallCvar (cv, val);
		}
		else if (cl_vote.set_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			int sidx = cl_vote.set_filtered_idx[cl_vote.sel];
			const vote_setting_def_t *s = &s_vote_settings[sidx];
			if (s->kind == VSET_NUMERIC)
			{
				CL_Vote_StartNumEdit (VMENU_SETTINGS, sidx);
			}
			else if (s->kind == VSET_CHOICES && s->choice_count > 0)
			{
				int cur_c = CL_Vote_GetSettingChoiceIdx (s);
				int want = cl_vote.set_choice_sel;
				if (want < 0 || want >= s->choice_count)
					want = cur_c;
				if (want != cur_c && s->choice_vals[want])
					CL_Vote_CallCvar (s->cvar, s->choice_vals[want]);
			}
			else
			{
				int cur_on = CL_Vote_GetLiveBool (s->cvar, atoi (s->fallback));
				CL_Vote_CallCvar (s->cvar, KP_Vote_ToggleOppositeValue (cur_on));
			}
		}
	}
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		vote_layout_t L;
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0;
		CL_Vote_GetLayout (&L);
		CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
		if (cl_vote.sel >= 0 && cl_vote.sel < n)
			CL_Vote_ExecuteBotDbgBtn (&btns[cl_vote.sel]);
	}
	else if (cl_vote.screen == VMENU_ADDBOT)
	{
		if (can_call && cl_vote.bot_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.bot_filtered_count)
		{
			int bidx = cl_vote.bot_filtered_idx[cl_vote.sel];
			if (bidx >= 0 && bidx < cl_vote.bot_count)
				CL_Vote_CallAddBot (&cl_vote.bots[bidx]);
		}
	}
	else if (cl_vote.screen == VMENU_REMOVEBOT)
	{
		if (can_call && cl_vote.rem_bot_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.rem_bot_filtered_count)
		{
			int bidx = cl_vote.rem_bot_filtered_idx[cl_vote.sel];
			if (bidx >= 0 && bidx < cl_vote.rem_bot_count)
				CL_Vote_CallRemoveBot (&cl_vote.rem_bots[bidx]);
		}
	}
}

static void CL_Vote_HandleClick (void)
{
	vote_layout_t L;
	int i;
	qboolean can_call = cl_vote.server_allow_vote && (cl_vote.status != KP_VSTAT_ACTIVE);

	CL_Vote_GetLayout (&L);

	/* Machined 3D vertical scrollbar click/drag (responsive without vote-debounce delay) */
	if (cl_vote.screen != VMENU_BOTDBG && cl_vote.screen != VMENU_RESTART
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sb_x, L.sb_y, L.sb_w, L.sb_h))
	{
		int total_items = CL_Vote_CurrentListCount ();
		int max_scroll = total_items - L.vis_rows;
		if (max_scroll > 0)
		{
			int ty, th;
			int old_scroll = cl_vote.scroll;
			CL_Vote_GetScrollThumbRect (&L, total_items, &ty, &th);
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sb_x, L.sb_up_y, L.sb_w, L.sb_up_h))
			{
				cl_vote.scroll--;
				if (cl_vote.scroll < 0) cl_vote.scroll = 0;
			}
			else if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sb_x, L.sb_dn_y, L.sb_w, L.sb_dn_h))
			{
				cl_vote.scroll++;
				if (cl_vote.scroll > max_scroll) cl_vote.scroll = max_scroll;
			}
			else if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sb_x, ty, L.sb_w, th))
			{
				cl_vote.sb_dragging = true;
				cl_vote.sb_drag_offset = cl_vote.cursor_y - (float)ty;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
			else if (cl_vote.cursor_y < (float)ty)
			{
				cl_vote.scroll -= L.vis_rows;
				if (cl_vote.scroll < 0) cl_vote.scroll = 0;
			}
			else
			{
				cl_vote.scroll += L.vis_rows;
				if (cl_vote.scroll > max_scroll) cl_vote.scroll = max_scroll;
			}
			if (cl_vote.scroll != old_scroll)
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return;
	}

	/* Standalone raised SORT / REFRESH / BACK button on filter bar (snappy without debounce) */
	if (L.has_filter && L.has_action_btn
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.action_x, L.action_y, L.action_w, L.action_h))
	{
		if (cl_vote.screen == VMENU_MAP)
		{
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			cl_vote.map_sort_mode = KP_Vote_NextMapSortMode (cl_vote.map_sort_mode);
			if (cl_vote.map_sort_mode == KP_MAPSORT_DATE && cl_vote.maps_ready && !cl_vote.maps_have_server_dates)
				CL_Vote_ApplyLocalMapDatesFallback ();
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			CL_Vote_RebuildFilteredMaps ();
			CL_Vote_TriggerFlip ();
		}
		else if (cl_vote.screen == VMENU_SERVER)
		{
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			CL_Vote_RefreshServers (true);
		}
		else if (cl_vote.screen == VMENU_ADDBOT || cl_vote.screen == VMENU_REMOVEBOT)
		{
			CL_Vote_SwitchTab (VMENU_BOTS, true);
		}
		return;
	}

	/* Bot Debug rapid QA clicks (no debounce so toggling checkboxes feels instant) */
	if (cl_vote.screen == VMENU_BOTDBG)
	{
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.botdbg_back_x, L.botdbg_back_y, L.botdbg_back_w, L.botdbg_back_h))
		{
			CL_Vote_SwitchTab (VMENU_BOTS, true);
			return;
		}
		{
			botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
			int n = 0;
			CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
			for (i = 0; i < n; i++)
			{
				if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btns[i].x, btns[i].y, btns[i].w, btns[i].h))
				{
					cl_vote.sel = i;
					CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
					CL_Vote_ExecuteBotDbgBtn (&btns[i]);
					return;
				}
			}
		}
	}

	/* Debounce panel/vote clicks so rapid double-clicks don't accidentally fire a vote after switching tabs */
	if (KP_Vote_ShouldIgnoreClick (cls.realtime, cl_vote.last_click_ms, KP_VOTE_CLICK_DEBOUNCE_MS))
		return;
	cl_vote.last_click_ms = cls.realtime;

	/* Clicking outside BOTH twin cabinets and the neon sign closes menu */
	if (!VotePtInPanel (&L, cl_vote.cursor_x, cl_vote.cursor_y))
	{
		CL_Vote_CloseMenu ();
		return;
	}

	/* Left Categories cabinet click: 5 panel categories + one-click RESTART MAP + EXIT */
	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.lx, L.ly, L.lw, L.lh))
	{
		static const vote_menu_screen_t cat_screens[VOM_LEFT_CAT_COUNT] = {
			VMENU_MAP, VMENU_SERVER, VMENU_KICK, VMENU_RESTART, VMENU_BOTS, VMENU_SETTINGS
		};
		for (i = 0; i < VOM_LEFT_TOTAL_ROWS; i++)
		{
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.lx + 6, L.l_row_y[i], L.lw - 12, L.l_row_h))
			{
				if (i == VOM_LEFT_EXIT_IDX)
				{
					CL_Vote_CloseMenu ();
				}
				else if (i == KP_VCAT_RESTART)
				{
					if (can_call)
						CL_Vote_CallRestart ();
					else if (!cl_vote.server_allow_vote)
					{
						CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
						Com_Printf ("Voting is disabled on this server.\n");
					}
					else
					{
						CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
						Com_Printf ("A vote is already in progress.\n");
					}
				}
				else if (cl_vote.screen != cat_screens[i])
				{
					CL_Vote_SwitchTab (cat_screens[i], true);
				}
				return;
			}
		}
		return;
	}

	/* Active vote quick-vote buttons in top strip of Right cabinet */
	if (cl_vote.status == KP_VSTAT_ACTIVE && cl_vote.server_allow_vote)
	{
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_yes_x, L.act_yes_y, L.act_yes_w, L.act_yes_h))
		{
			CL_Vote_CastChoice (KP_VOTE_YES);
			CL_Vote_CloseMenu ();
			return;
		}
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_no_x, L.act_no_y, L.act_no_w, L.act_no_h))
		{
			CL_Vote_CastChoice (KP_VOTE_NO);
			CL_Vote_CloseMenu ();
			return;
		}
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_abs_x, L.act_abs_y, L.act_abs_w, L.act_abs_h))
		{
			CL_Vote_CastChoice (KP_VOTE_ABSTAIN);
			CL_Vote_CloseMenu ();
			return;
		}
	}

	/* Filter Clear / Call Vote button on filterable screens */
	if (L.has_filter && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.filter_x, L.filter_y, L.filter_w, L.filter_h))
	{
		CL_Vote_ClearNumEdit ();
		if (cl_vote.filter_len > 0)
		{
			if (cl_vote.screen == VMENU_SETTINGS)
			{
				char cv[64], val[64];
				int call_w = 56;
				int call_x = L.clear_x - call_w - 4;
				if (can_call && CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val))
					&& KP_Vote_IsSafeServerCvar (cv, val)
					&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, call_x, L.clear_y, call_w, L.clear_h))
				{
					CL_Vote_CallCvar (cv, val);
					return;
				}
			}
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.clear_x, L.clear_y, L.clear_w, L.clear_h))
			{
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
				cl_vote.filter[0] = 0;
				cl_vote.filter_len = 0;
				if (cl_vote.screen == VMENU_MAP)
					CL_Vote_RebuildFilteredMaps ();
				else if (cl_vote.screen == VMENU_SERVER)
					CL_Vote_RebuildFilteredServers (false);
				else if (cl_vote.screen == VMENU_SETTINGS)
					CL_Vote_RebuildFilteredSettings ();
				else if (cl_vote.screen == VMENU_ADDBOT)
					CL_Vote_RebuildFilteredBots ();
				else if (cl_vote.screen == VMENU_REMOVEBOT)
					CL_Vote_RebuildFilteredRemoveBots ();
				CL_Vote_TriggerFlip ();
				return;
			}
		}
		return;
	}

	/* Restart Map prominent clickable button */
	if (cl_vote.screen == VMENU_RESTART)
	{
		if (can_call && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y,
			L.restart_btn_x, L.restart_btn_y, L.restart_btn_w, L.restart_btn_h))
		{
			CL_Vote_CallRestart ();
		}
		return;
	}

	/* Right cabinet list row click (ruby socket OR split-flap card) */
	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.r_ruby_x - 2, L.body_y,
		(L.card_x + L.card_w) - (L.r_ruby_x - 2), L.body_h))
	{
		int local_y = (int)cl_vote.cursor_y - L.body_y;
		int row = local_y / L.row_pitch;
		if (row < 0 || row >= L.vis_rows || (local_y % L.row_pitch) >= L.row_h)
			return;

		if (cl_vote.screen == VMENU_SETTINGS)
		{
			int idx = cl_vote.scroll + row;
			if (!can_call || idx < 0 || idx >= cl_vote.set_filtered_count)
			{
				if (!can_call && idx >= 0 && idx < cl_vote.set_filtered_count)
					CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
				return;
			}
			{
				int sidx = cl_vote.set_filtered_idx[idx];
				const vote_setting_def_t *s = &s_vote_settings[sidx];
				int ry = L.body_y + row * L.row_pitch;
				cl_vote.sel = idx;
				if (s->kind == VSET_NUMERIC)
				{
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					CL_Vote_GetSettingsNumRects (&L, ry,
						&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);
					if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_SETTINGS
						&& cl_vote.num_edit_idx == sidx
						&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btn_x, btn_y, btn_w, btn_h))
					{
						CL_Vote_SubmitNumEdit ();
					}
					else if (!(cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_SETTINGS
						&& cl_vote.num_edit_idx == sidx))
					{
						CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
						CL_Vote_StartNumEdit (VMENU_SETTINGS, sidx);
					}
				}
				else if (s->kind == VSET_CHOICES && s->choice_count > 0)
				{
					int cur_c = CL_Vote_GetSettingChoiceIdx (s);
					int c;
					CL_Vote_ClearNumEdit ();
					for (c = 0; c < s->choice_count; c++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetSettingChoiceBtnRect (&L, ry, s, c, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.set_choice_sel = c;
							if (c != cur_c && s->choice_vals[c])
								CL_Vote_CallCvar (s->cvar, s->choice_vals[c]);
							return;
						}
					}
				}
				else
				{
					int cur_on = CL_Vote_GetLiveBool (s->cvar, atoi (s->fallback));
					CL_Vote_ClearNumEdit ();
					CL_Vote_CallCvar (s->cvar, KP_Vote_ToggleOppositeValue (cur_on));
				}
			}
		}
		else if (cl_vote.screen == VMENU_BOTS)
		{
			int idx = cl_vote.scroll + row;
			int bcnt = CL_Vote_BotItemCount ();
			if (idx >= 0 && idx < bcnt)
			{
				const vote_bot_item_t *bi = &s_vote_bot_items[idx];
				int ry = L.body_y + row * L.row_pitch;
				cl_vote.sel = idx;

				if (bi->kind == VBOT_DEBUG)
				{
					CL_Vote_ClearNumEdit ();
					if (cl_vote.botdbg_allowed)
						CL_Vote_SwitchTab (VMENU_BOTDBG, true);
					return;
				}
				if (!can_call || !CL_Vote_ServerHasBots ())
				{
					CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
					return;
				}

				if (bi->kind == VBOT_MODE_BTNS)
				{
					int m;
					CL_Vote_ClearNumEdit ();
					for (m = 0; m < 3; m++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetBotModeBtnRect (&L, ry, m, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							int wire = CL_Vote_BotModeBtnToWire (m);
							cl_vote.bot_mode_sel = m;
							if (wire != CL_Vote_GetBotMode ())
								CL_Vote_CallBotMode (wire);
							return;
						}
					}
				}
				else if (bi->kind == VBOT_SKILL_BTNS)
				{
					int t;
					CL_Vote_ClearNumEdit ();
					for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetBotSkillBtnRect (&L, ry, t, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.bot_skill_sel = t;
							CL_Vote_CallBotSkill (t);
							return;
						}
					}
				}
				else if (bi->kind == VBOT_COUNT_NUM)
				{
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					CL_Vote_GetBotCountNumRects (&L, ry,
						&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);
					if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS
						&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btn_x, btn_y, btn_w, btn_h))
					{
						CL_Vote_SubmitNumEdit ();
					}
					else if (!(cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS))
					{
						CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
						CL_Vote_StartNumEdit (VMENU_BOTS, 0);
					}
				}
				else if (bi->kind == VBOT_STEP_BTNS)
				{
					int k;
					CL_Vote_ClearNumEdit ();
					for (k = 0; k < 2; k++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetBotStepBtnRect (&L, ry, k, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.bot_step_sel = k;
							CL_Vote_ActivateCurrent ();
							return;
						}
					}
				}
				else
				{
					CL_Vote_ClearNumEdit ();
					CL_Vote_ActivateCurrent ();
				}
			}
		}
		else
		{
			CL_Vote_UpdateHover ();
			if (!can_call && CL_Vote_CurrentListCount () > 0)
				CL_Vote_PlayPawnSfx (VOM_SFX_BUZZ);
			else
				CL_Vote_ActivateCurrent ();
		}
	}
}

qboolean CL_Vote_KeyEvent (int key, qboolean down)
{
	vote_layout_t L;
	int total_items;
	int norm_key = CL_VoteKey_Normalize (key);
	int k_menu = CL_Vote_GetKey (CL_VKEY_MENU);
	int k_yes = CL_Vote_GetKey (CL_VKEY_YES);
	int k_no = CL_Vote_GetKey (CL_VKEY_NO);
	int k_abstain = CL_Vote_GetKey (CL_VKEY_ABSTAIN);

	/* Outside the menu: intercept configured Vote Menu key (default F4) and
	   situational Yes/No/Abstain keys (default F1/F2/F3, only when a vote is active) */
	if (!cl_vote.menu_open)
	{
		if (!down || cls.state != ca_active || cls.key_dest != key_game)
			return false;
		if ((cl_vote_menu && !cl_vote_menu->value) || !KP_OptEnabled ("cl_vote_menu"))
			return false;

		if (norm_key > 0 && k_menu > 0 && norm_key == k_menu)
		{
			if (CL_Vote_IsSingleplayer ())
				return false;
			CL_Vote_OpenMenu ();
			return true;
		}
		if (norm_key > 0 && KP_Vote_ShouldInterceptVoteKey (cl_vote.status, cl_vote.my_vote))
		{
			if (k_yes > 0 && norm_key == k_yes)
			{
				CL_Vote_CastChoice (KP_VOTE_YES);
				return true;
			}
			if (k_no > 0 && norm_key == k_no)
			{
				CL_Vote_CastChoice (KP_VOTE_NO);
				return true;
			}
			if (k_abstain > 0 && norm_key == k_abstain)
			{
				CL_Vote_CastChoice (KP_VOTE_ABSTAIN);
				return true;
			}
		}
		return false;
	}

	/* Menu is open: release scrollbar drag on MOUSE1 up, let key-ups pass through */
	if (!down)
	{
		if (key == K_MOUSE1)
			cl_vote.sb_dragging = false;
		return false;
	}

	/* Always allow screenshot key (F11) while vote menu is open */
	if (key == K_F11)
		return false;

	{
		qboolean typing_text = (cl_vote.num_edit_active || CL_Vote_ScreenHasFilter (cl_vote.screen)) ? true : false;
		qboolean is_printable = (key >= 32 && key < 127) ? true : false;

		if (norm_key > 0 && k_menu > 0 && norm_key == k_menu && !(typing_text && is_printable))
		{
			CL_Vote_CloseMenu ();
			return true;
		}
		if (key == K_ESCAPE)
		{
			if (cl_vote.num_edit_active)
			{
				CL_Vote_ClearNumEdit ();
				return true;
			}
			if (cl_vote.screen == VMENU_ADDBOT || cl_vote.screen == VMENU_REMOVEBOT || cl_vote.screen == VMENU_BOTDBG)
			{
				CL_Vote_SwitchTab (VMENU_BOTS, true);
				return true;
			}
			CL_Vote_CloseMenu ();
			return true;
		}

		if (norm_key > 0 && !(typing_text && is_printable)
			&& KP_Vote_ShouldInterceptVoteKey (cl_vote.status, cl_vote.my_vote)
			&& ((k_yes > 0 && norm_key == k_yes)
				|| (k_no > 0 && norm_key == k_no)
				|| (k_abstain > 0 && norm_key == k_abstain)))
		{
			CL_Vote_CastChoice ((k_yes > 0 && norm_key == k_yes) ? KP_VOTE_YES
				: ((k_no > 0 && norm_key == k_no) ? KP_VOTE_NO : KP_VOTE_ABSTAIN));
			CL_Vote_CloseMenu ();
			return true;
		}
	}

	CL_Vote_GetLayout (&L);
	if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0;
		CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
		total_items = n;
	}
	else
	{
		total_items = CL_Vote_CurrentListCount ();
	}

	switch (key)
	{
	case K_TAB:
	{
		static const vote_menu_screen_t tab_order[5] = {
			VMENU_MAP, VMENU_SERVER, VMENU_KICK, VMENU_BOTS, VMENU_SETTINGS
		};
		vote_menu_screen_t cur = cl_vote.screen;
		int idx = 0, k;
		if (cur == VMENU_ADDBOT || cur == VMENU_REMOVEBOT || cur == VMENU_BOTDBG)
			cur = VMENU_BOTS;
		for (k = 0; k < 5; k++)
		{
			if (tab_order[k] == cur)
			{
				idx = k;
				break;
			}
		}
		CL_Vote_SwitchTab (tab_order[(idx + 1) % 5], true);
		return true;
	}

	case K_UPARROW:
	case K_KP_UPARROW:
		CL_Vote_ClearNumEdit ();
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel - 1 + total_items) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		CL_Vote_ClearNumEdit ();
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel + 1) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_LEFTARROW:
	case K_KP_LEFTARROW:
		if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < CL_Vote_BotItemCount ())
		{
			vote_bot_kind_t k = s_vote_bot_items[cl_vote.sel].kind;
			if (k == VBOT_MODE_BTNS)
			{
				cl_vote.bot_mode_sel = (cl_vote.bot_mode_sel + 2) % 3;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
			else if (k == VBOT_SKILL_BTNS)
			{
				cl_vote.bot_skill_sel = (cl_vote.bot_skill_sel - 1 + KP_VOTE_BOTSKILL_COUNT) % KP_VOTE_BOTSKILL_COUNT;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
			else if (k == VBOT_STEP_BTNS)
			{
				cl_vote.bot_step_sel = (cl_vote.bot_step_sel + 1) % 2;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
		}
		else if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
			if (s->kind == VSET_CHOICES && s->choice_count > 0)
			{
				cl_vote.set_choice_sel = (cl_vote.set_choice_sel - 1 + s->choice_count) % s->choice_count;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
		}
		return true;

	case K_RIGHTARROW:
	case K_KP_RIGHTARROW:
		if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < CL_Vote_BotItemCount ())
		{
			vote_bot_kind_t k = s_vote_bot_items[cl_vote.sel].kind;
			if (k == VBOT_MODE_BTNS)
			{
				cl_vote.bot_mode_sel = (cl_vote.bot_mode_sel + 1) % 3;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
			else if (k == VBOT_SKILL_BTNS)
			{
				cl_vote.bot_skill_sel = (cl_vote.bot_skill_sel + 1) % KP_VOTE_BOTSKILL_COUNT;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
			else if (k == VBOT_STEP_BTNS)
			{
				cl_vote.bot_step_sel = (cl_vote.bot_step_sel + 1) % 2;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
		}
		else if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
			if (s->kind == VSET_CHOICES && s->choice_count > 0)
			{
				cl_vote.set_choice_sel = (cl_vote.set_choice_sel + 1) % s->choice_count;
				CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
			}
		}
		return true;

	case K_PGUP:
	case K_KP_PGUP:
		if (total_items > 0)
		{
			cl_vote.sel -= L.vis_rows;
			if (cl_vote.sel < 0) cl_vote.sel = 0;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_PGDN:
	case K_KP_PGDN:
		if (total_items > 0)
		{
			cl_vote.sel += L.vis_rows;
			if (cl_vote.sel >= total_items) cl_vote.sel = total_items - 1;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_HOME:
	case K_KP_HOME:
		if (total_items > 0)
		{
			cl_vote.sel = 0;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_END:
	case K_KP_END:
		if (total_items > 0)
		{
			cl_vote.sel = total_items - 1;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
			CL_Vote_PlayPawnSfx (VOM_SFX_MENU);
		}
		return true;

	case K_MWHEELUP:
		if (cl_vote.screen != VMENU_BOTDBG && cl_vote.screen != VMENU_RESTART && total_items > L.vis_rows)
		{
			cl_vote.scroll -= 3;
			if (cl_vote.scroll < 0) cl_vote.scroll = 0;
			CL_Vote_UpdateHover ();
		}
		return true;

	case K_MWHEELDOWN:
		if (cl_vote.screen != VMENU_BOTDBG && cl_vote.screen != VMENU_RESTART && total_items > L.vis_rows)
		{
			cl_vote.scroll += 3;
			if (cl_vote.scroll > total_items - L.vis_rows)
				cl_vote.scroll = total_items - L.vis_rows;
			CL_Vote_UpdateHover ();
		}
		return true;

	case K_ENTER:
	case K_KP_ENTER:
		CL_Vote_ActivateCurrent ();
		return true;

	case K_MOUSE1:
		CL_Vote_HandleClick ();
		return true;

	case K_MOUSE2:
		if (cl_vote.num_edit_active)
		{
			CL_Vote_ClearNumEdit ();
			return true;
		}
		if (cl_vote.screen == VMENU_ADDBOT || cl_vote.screen == VMENU_REMOVEBOT || cl_vote.screen == VMENU_BOTDBG)
		{
			CL_Vote_SwitchTab (VMENU_BOTS, true);
			return true;
		}
		CL_Vote_CloseMenu ();
		return true;

	case K_BACKSPACE:
		if (cl_vote.num_edit_active)
		{
			if (cl_vote.num_len > 0)
			{
				cl_vote.num_buf[--cl_vote.num_len] = 0;
				cl_vote.num_err[0] = 0;
			}
			return true;
		}
		if (CL_Vote_ScreenHasFilter (cl_vote.screen))
		{
			if (cl_vote.filter_len > 0)
			{
				cl_vote.filter[--cl_vote.filter_len] = 0;
				if (cl_vote.screen == VMENU_MAP)
					CL_Vote_RebuildFilteredMaps ();
				else if (cl_vote.screen == VMENU_SERVER)
					CL_Vote_RebuildFilteredServers (false);
				else if (cl_vote.screen == VMENU_SETTINGS)
					CL_Vote_RebuildFilteredSettings ();
				else if (cl_vote.screen == VMENU_REMOVEBOT)
					CL_Vote_RebuildFilteredRemoveBots ();
				else
					CL_Vote_RebuildFilteredBots ();
				CL_Vote_TriggerFlip ();
			}
		}
		else if (cl_vote.screen == VMENU_BOTDBG)
		{
			CL_Vote_SwitchTab (VMENU_BOTS, true);
		}
		return true;

	case K_DEL:
	case K_KP_DEL:
		if (cl_vote.num_edit_active)
		{
			cl_vote.num_buf[0] = 0;
			cl_vote.num_len = 0;
			cl_vote.num_err[0] = 0;
			return true;
		}
		if (CL_Vote_ScreenHasFilter (cl_vote.screen) && cl_vote.filter_len > 0)
		{
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			if (cl_vote.screen == VMENU_MAP)
				CL_Vote_RebuildFilteredMaps ();
			else if (cl_vote.screen == VMENU_SERVER)
				CL_Vote_RebuildFilteredServers (false);
			else if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_RebuildFilteredSettings ();
			else if (cl_vote.screen == VMENU_REMOVEBOT)
				CL_Vote_RebuildFilteredRemoveBots ();
			else
				CL_Vote_RebuildFilteredBots ();
			CL_Vote_TriggerFlip ();
		}
		return true;
	}

	return true;
}

qboolean CL_Vote_CharEvent (int ch)
{
	if (!cl_vote.menu_open)
		return false;

	if (cl_vote.num_edit_active)
	{
		if (ch >= '0' && ch <= '9')
		{
			if (cl_vote.num_len < 7)
			{
				cl_vote.num_buf[cl_vote.num_len++] = (char)ch;
				cl_vote.num_buf[cl_vote.num_len] = 0;
				cl_vote.num_err[0] = 0;
			}
		}
		return true;
	}

	if (ch >= '0' && ch <= '9')
	{
		if (cl_vote.screen == VMENU_SETTINGS && cl_vote.filter_len == 0
			&& cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			int sidx = cl_vote.set_filtered_idx[cl_vote.sel];
			if (s_vote_settings[sidx].kind == VSET_NUMERIC)
			{
				CL_Vote_StartNumEdit (VMENU_SETTINGS, sidx);
				cl_vote.num_buf[0] = (char)ch;
				cl_vote.num_buf[1] = 0;
				cl_vote.num_len = 1;
				return true;
			}
		}
		else if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < CL_Vote_BotItemCount ()
			&& s_vote_bot_items[cl_vote.sel].kind == VBOT_COUNT_NUM)
		{
			CL_Vote_StartNumEdit (VMENU_BOTS, 0);
			cl_vote.num_buf[0] = (char)ch;
			cl_vote.num_buf[1] = 0;
			cl_vote.num_len = 1;
			return true;
		}
	}

	if (CL_Vote_ScreenHasFilter (cl_vote.screen) && ch >= 32 && ch < 127)
	{
		if (cl_vote.filter_len + 1 < (int)sizeof(cl_vote.filter))
		{
			cl_vote.filter[cl_vote.filter_len++] = (char)ch;
			cl_vote.filter[cl_vote.filter_len] = 0;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			if (cl_vote.screen == VMENU_MAP)
				CL_Vote_RebuildFilteredMaps ();
			else if (cl_vote.screen == VMENU_SERVER)
				CL_Vote_RebuildFilteredServers (false);
			else if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_RebuildFilteredSettings ();
			else if (cl_vote.screen == VMENU_REMOVEBOT)
				CL_Vote_RebuildFilteredRemoveBots ();
			else
				CL_Vote_RebuildFilteredBots ();
			CL_Vote_TriggerFlip ();
		}
	}
	return true;
}

/* ---- Protocol handlers ---- */

static void CL_Vote_ParseMapBatch (const char *payload)
{
	const char *p = payload;

	while (p && *p && *p != '\n' && *p != '\r' && cl_vote.map_count < KP_VOTE_MAX_MAPS)
	{
		char bsp[KP_VOTE_BSP_LEN];
		char title[KP_VOTE_TITLE_LEN];
		int bn = 0, tn = 0;
		qboolean has_tab = false;

		while (*p && *p != '\t' && *p != '|' && *p != '\n' && *p != '\r')
		{
			if (bn + 1 < (int)sizeof(bsp))
				bsp[bn++] = *p;
			p++;
		}
		bsp[bn] = 0;
		if (*p == '\t')
		{
			has_tab = true;
			p++;
			while (*p && *p != '|' && *p != '\n' && *p != '\r')
			{
				if (tn + 1 < (int)sizeof(title))
					title[tn++] = *p;
				p++;
			}
		}
		title[tn] = 0;
		if (*p == '|')
			p++;

		if (bsp[0] && !(KP_Vote_IsKpq2Map (bsp) && !CL_Vote_IsKpq2Active ()))
		{
			kp_vote_map_t *m = &cl_vote.maps[cl_vote.map_count++];
			kp_vote_catalog_info_t cat;
			int cat_found;

			memset (m, 0, sizeof(*m));
			VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
			cat_found = KP_Vote_LookupCatalog (m->bsp, &cat);
			if (has_tab)
				VoteCopyStr (m->title, title, sizeof(m->title));
			else if (cat_found)
				VoteCopyStr (m->title, cat.title, sizeof(m->title));
			if (cat_found)
			{
				m->flags = cat.flags;
				m->plays = cat.base_plays;
				m->mtime = cat.base_mtime;
			}
		}
	}
	if (cl_vote.menu_open && cl_vote.screen == VMENU_MAP)
		CL_Vote_RebuildFilteredMaps ();
}

qboolean CL_Vote_HandlePatchCmd (const char *s)
{
	const char *w;

	if (!s || (unsigned char)s[0] != 0x7f || s[1] != 'p' || s[2] != ' ')
		return false;
	w = s + 3;
	while (*w == ' ')
		w++;

	{
		int bmode = 0, bchat = 1, has_skill = 0, has_chat = 0;
		float bskill = 1.0f;
		if (KP_Vote_ParseBotStateCmd (s, &bmode, &bskill, &has_skill, &bchat, &has_chat))
		{
			cl_vote.bot_mode = bmode;
			cl_vote.bot_state_known = true;
			if (has_skill)
			{
				cl_vote.bot_skill = bskill;
				cl_vote.bot_skill_known = true;
			}
			if (has_chat)
			{
				cl_vote.bot_chat = bchat;
				cl_vote.bot_chat_known = true;
			}
			return true;
		}
	}

	{
		int dbg_allow = 0, dbg_hud = 0;
		unsigned int dbg_mask = 0;
		if (KP_Vote_ParseBotDbgCmd (s, &dbg_allow, &dbg_mask, &dbg_hud))
		{
			cl_vote.botdbg_allowed = (dbg_allow == 1) ? true : false;
			cl_vote.botdbg_mask = dbg_mask;
			cl_vote.botdbg_hud = (dbg_hud != 0) ? true : false;
			if (!cl_vote.botdbg_allowed && cl_vote.screen == VMENU_BOTDBG)
			{
				cl_vote.screen = VMENU_BOTS;
				cl_vote.sel = 0;
				cl_vote.scroll = 0;
			}
			return true;
		}
	}

	if (strncmp (w, "vcfg", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		int allow = 1, allow_srv = 1;
		unsigned int srv_hash = 0u;
		int n = sscanf (w + 4, "%d %d %x", &allow, &allow_srv, &srv_hash);
		cl_vote.server_kpx = true;
		cl_vote.server_allow_vote = (allow != 0);
		cl_vote.server_allow_vote_server = (n >= 2) ? (allow != 0 && allow_srv != 0) : (allow != 0);
		if (n >= 3 && srv_hash != 0u)
		{
			cl_vote.server_map_hash = srv_hash;
			if (!cl_vote.maps_ready && CL_Vote_TryLoadServerCache (srv_hash))
			{
				cl_vote.maps_ready = true;
				cl_vote.maps_requested = false;
				cl_vote.prefetch_sent = true;
				cl_vote.maps_have_server_plays = true;
				cl_vote.maps_have_server_dates = true;
				CL_Vote_RebuildFilteredMaps ();
			}
		}
		return true;
	}

	if (strncmp (w, "vmlh", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		unsigned int srv_hash = 0u;
		cl_vote.server_kpx = true;
		sscanf (w + 4, "%x", &srv_hash);
		if (srv_hash != 0u && CL_Vote_TryLoadServerCache (srv_hash))
		{
			cl_vote.server_map_hash = srv_hash;
			cl_vote.maps_ready = true;
			cl_vote.maps_requested = false;
			cl_vote.prefetch_sent = true;
			cl_vote.maps_have_server_plays = true;
			cl_vote.maps_have_server_dates = true;
			CL_Vote_RebuildFilteredMaps ();
		}
		else
		{
			/* Defensive fallback if local cache disappeared between request and ack */
			cl_vote.maps_requested = true;
			CL_Vote_SendStringCmd ("\x7fp vmaps 2 0");
		}
		return true;
	}

	if (strncmp (w, "vml0", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		unsigned int srv_hash = 0u;
		sscanf (w + 4, "%x", &srv_hash);
		cl_vote.server_kpx = true;
		cl_vote.map_count = 0;
		cl_vote.maps_ready = false;
		cl_vote.server_map_hash = srv_hash;
		/* Catalog-delta servers include non-zero hash and skip unchanged Phase-2 entries */
		cl_vote.maps_have_server_plays = (srv_hash != 0u) ? true : false;
		cl_vote.maps_have_server_dates = (srv_hash != 0u) ? true : false;
		cl_vote.maps_local_dates_filled = false;
		return true;
	}

	if (strncmp (w, "vmlb ", 5) == 0)
	{
		cl_vote.server_kpx = true;
		CL_Vote_ParseMapBatch (w + 5);
		return true;
	}

	if (strncmp (w, "vmp ", 4) == 0)
	{
		cl_vote.server_kpx = true;
		cl_vote.maps_have_server_plays = true;
		if (strchr (w + 4, ',') != NULL)
			cl_vote.maps_have_server_dates = true;
		KP_Vote_ApplyMapPlaysBatch (cl_vote.maps, cl_vote.map_count, w + 4);
		if (cl_vote.menu_open && cl_vote.screen == VMENU_MAP)
			CL_Vote_RebuildFilteredMaps ();
		return true;
	}

	if (strncmp (w, "vml1", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		cl_vote.server_kpx = true;
		cl_vote.maps_ready = true;
		cl_vote.maps_requested = false;
		if (cl_vote.server_map_hash != 0u && cl_vote.map_count > 0)
			CL_Vote_SaveServerCache (cl_vote.server_map_hash);
		if (!cl_vote.maps_have_server_dates && cl_vote.map_sort_mode == KP_MAPSORT_DATE)
			CL_Vote_ApplyLocalMapDatesFallback ();
		CL_Vote_RebuildFilteredMaps ();
		return true;
	}

	if (strncmp (w, "vbl0", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		cl_vote.bot_count = 0;
		cl_vote.bots_ready = false;
		return true;
	}

	if (strncmp (w, "vblb ", 5) == 0)
	{
		CL_Vote_ParseBotBatch (w + 5);
		return true;
	}

	if (strncmp (w, "vbl1", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		if (cl_vote.bot_count > 1)
			qsort (cl_vote.bots, (size_t)cl_vote.bot_count, sizeof(cl_vote.bots[0]), VoteBotCmp);
		cl_vote.bots_ready = true;
		cl_vote.bots_requested = false;
		CL_Vote_RebuildFilteredBots ();
		return true;
	}

	if (strncmp (w, "vst ", 4) == 0)
	{
		int st = 0, yes = 0, no = 0, abst = 0, need = 1, sc = 0, unv = 0, ml = 0, tot = 30000, myv = 0;
		int consumed = 0;
		const char *desc_p;
		char clean_desc[KP_VOTE_DESC_LEN];
		int dn = 0;

		if (sscanf (w + 4, "%d %d %d %d %d %d %d %d %d %d%n",
			&st, &yes, &no, &abst, &need, &sc, &unv, &ml, &tot, &myv, &consumed) >= 10)
		{
			int prev_status = cl_vote.status;
			int prev_my_vote = cl_vote.my_vote;

			cl_vote.server_kpx = true;
			cl_vote.legacy_vote = false;
			cl_vote.local_sim = false;
			cl_vote.status = st;
			cl_vote.yes_count = yes;
			cl_vote.no_count = no;
			cl_vote.abstain_count = abst;
			cl_vote.needed = need;
			cl_vote.score = sc;
			cl_vote.unvoted_count = unv;
			cl_vote.msec_left = ml;
			cl_vote.total_msec = tot > 0 ? tot : 30000;
			cl_vote.my_vote = myv;
			cl_vote.update_realtime = cls.realtime;
			if (st == KP_VSTAT_ACTIVE)
			{
				if (prev_status != KP_VSTAT_ACTIVE)
				{
					if (myv != KP_VOTE_NONE)
					{
						cl_vote.my_vote_realtime = cls.realtime;
						cl_vote.my_vote_hold_ms = CL_VOTE_CALLER_HOLD_MS;
					}
					else
					{
						cl_vote.my_vote_realtime = 0;
						cl_vote.my_vote_hold_ms = 0;
					}
				}
				else if (prev_my_vote == KP_VOTE_NONE && myv != KP_VOTE_NONE)
				{
					cl_vote.my_vote_realtime = cls.realtime;
					cl_vote.my_vote_hold_ms = CL_VOTE_POST_CAST_HOLD_MS;
				}
			}
			else
			{
				cl_vote.end_realtime = cls.realtime;
			}

			desc_p = w + 4 + consumed;
			while (*desc_p == ' ')
				desc_p++;
			while (*desc_p && *desc_p != '\n' && *desc_p != '\r' && dn + 1 < (int)sizeof(clean_desc))
				clean_desc[dn++] = *desc_p++;
			clean_desc[dn] = 0;
			VoteCopyStr (cl_vote.desc, clean_desc, sizeof(cl_vote.desc));
		}
		return true;
	}

	return false;
}

static void CL_Vote_ObservePrintLine (const char *line)
{
	char desc[KP_VOTE_DESC_LEN];
	int yes = 0, total = 0;
	int ev;
	kp_vote_bot_print_t bp;

	/* Track bot mode/skill/chat/target state from server broadcasts even on servers without vbots sync */
	if (KP_Vote_ParseBotPrint (line, &bp))
	{
		if (bp.has_mode)
		{
			cl_vote.bot_mode = bp.mode;
			cl_vote.bot_state_known = true;
		}
		if (bp.has_skill)
		{
			cl_vote.bot_skill = bp.skill;
			cl_vote.bot_skill_known = true;
			cl_vote.bot_state_known = true;
		}
		if (bp.has_chat)
		{
			cl_vote.bot_chat = bp.chat;
			cl_vote.bot_chat_known = true;
			cl_vote.bot_state_known = true;
		}
		if (bp.has_target)
		{
			cl_vote.bot_target_count = bp.target_count;
			cl_vote.bot_target_known = true;
			cl_vote.bot_state_known = true;
		}
	}

	if (cl_vote.local_sim)
		return;

	/* Unlock F1 immediately if server says we already voted or spectators are excluded */
	if (cl_vote.status == KP_VSTAT_ACTIVE && cl_vote.legacy_vote && cl_vote.my_vote == KP_VOTE_NONE
		&& (strstr (line, "You have already voted")
			|| strstr (line, "Spectators are excluded from active-game votes")))
	{
		cl_vote.my_vote = KP_VOTE_ABSTAIN;
		cl_vote.my_vote_realtime = cls.realtime;
		cl_vote.my_vote_hold_ms = CL_VOTE_POST_CAST_HOLD_MS;
	}

	/* Do not let MonkeyMod chat parsing clobber an active authoritative KPX server vote */
	if (cl_vote.status == KP_VSTAT_ACTIVE && !cl_vote.legacy_vote)
		return;

	ev = KP_Vote_ParseLegacyPrint (line, desc, sizeof(desc), &yes, &total);
	if (ev == KP_VLEG_NONE)
		return;

	if (ev == KP_VLEG_START_MAP || ev == KP_VLEG_START_ADMIN)
	{
		int players = 0, i, max_c = CL_MAX_CLIENTS ();
		qboolean is_caller = false;
		if (max_c > MAX_CLIENTS)
			max_c = MAX_CLIENTS;
		for (i = 0; i < max_c; i++)
			if (cl.clientinfo[i].name[0] && (cl.clientinfo[i].name[0] & 0x7f) != '+')
				players++;
		if (players < 2)
			players = 2;

		if (cl.playernum >= 0 && cl.playernum < MAX_CLIENTS && cl.clientinfo[cl.playernum].name[0])
			is_caller = KP_Vote_IsLegacyCaller (line, cl.clientinfo[cl.playernum].name) ? true : false;

		cl_vote.legacy_vote = true;
		cl_vote.server_legacy_vote = true;
		cl_vote.status = KP_VSTAT_ACTIVE;
		cl_vote.yes_count = 1;
		cl_vote.no_count = 0;
		cl_vote.abstain_count = 0;
		cl_vote.needed = (players / 2) + 1;
		cl_vote.score = 1;
		cl_vote.unvoted_count = players - 1;
		cl_vote.total_msec = 30000;
		cl_vote.msec_left = 30000;
		if (is_caller)
		{
			cl_vote.my_vote = KP_VOTE_YES;
			cl_vote.my_vote_realtime = cls.realtime;
			cl_vote.my_vote_hold_ms = CL_VOTE_CALLER_HOLD_MS;
		}
		else
		{
			cl_vote.my_vote = KP_VOTE_NONE;
			cl_vote.my_vote_realtime = 0;
			cl_vote.my_vote_hold_ms = 0;
		}
		cl_vote.update_realtime = cls.realtime;
		VoteCopyStr (cl_vote.desc, desc, sizeof(cl_vote.desc));
	}
	else if (ev == KP_VLEG_PROGRESS && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		cl_vote.yes_count = yes;
		cl_vote.needed = (total / 2) + 1;
		cl_vote.score = cl_vote.yes_count - cl_vote.no_count;
		cl_vote.unvoted_count = total - yes - cl_vote.no_count;
		if (cl_vote.unvoted_count < 0)
			cl_vote.unvoted_count = 0;
	}
	else if (ev == KP_VLEG_PASSED && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		cl_vote.status = KP_VSTAT_PASSED;
		cl_vote.msec_left = 0;
		cl_vote.end_realtime = cls.realtime;
	}
	else if (ev == KP_VLEG_FAILED && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		cl_vote.status = KP_VSTAT_FAILED;
		cl_vote.msec_left = 0;
		cl_vote.end_realtime = cls.realtime;
	}
}

qboolean CL_Vote_ObservePrint (int print_level, const char *msg)
{
	qboolean maplist_consume = false;
	const char *p;

	if (!msg)
		return false;
	if (cl_vote_menu && !cl_vote_menu->value)
		return false;

	/* Capture silent "cmd maplist" reply from legacy MonkeyMod / CompBots servers
	   (handles multi-line chunks and interleaved PRINT_HIGH deposits/kills cleanly) */
	if (!cl_vote.server_kpx && cl_vote.legacy_ml_state != 0 && print_level == PRINT_HIGH)
	{
		static char parsed[64][KP_VOTE_BSP_LEN];
		int saw_header = 0, saw_anymap = 0, consume = 0;
		int prev_state = cl_vote.legacy_ml_state;
		int n = KP_Vote_ParseLegacyMapChunk (msg, &cl_vote.legacy_ml_state,
			parsed, 64, &saw_header, &saw_anymap, &consume);

		if (saw_anymap)
		{
			CL_Vote_PopulateLocalFallbackMaps ();
			if (consume)
				maplist_consume = true;
		}
		else
		{
			if (saw_header)
			{
				cl_vote.map_count = 0;
				cl_vote.maps_ready = false;
				cl_vote.maps_from_fallback = false;
				cl_vote.legacy_ml_last_ms = cls.realtime;
			}
			if (n > 0)
			{
				int k;
				for (k = 0; k < n; k++)
					CL_Vote_AddLegacyMap (parsed[k]);
				cl_vote.legacy_ml_last_ms = cls.realtime;
				CL_Vote_RebuildFilteredMaps ();
			}
			if (consume || (prev_state == 1 && saw_header))
				maplist_consume = true;
		}
	}

	/* kpded2 coalesces consecutive non-chat svc_print calls within the same server frame
	   into a single multi-line string; observe every '\n'-separated line in order. */
	p = msg;
	while (*p)
	{
		char line[512];
		size_t ln = 0;

		while (*p && *p != '\n')
		{
			unsigned char c = (unsigned char)(*p++ & 0x7f);
			if (c != '\r' && ln + 1 < sizeof(line))
				line[ln++] = (char)c;
		}
		if (*p == '\n')
			p++;
		line[ln] = 0;
		if (ln > 0)
			CL_Vote_ObservePrintLine (line);
	}

	return maplist_consume;
}

/* ---- Rendering: Vote-O-Matic 3D Pawn-O-Matic Twin-Cabinet GUI & Active Vote HUD ---- */

static struct image_s	*s_vom_tex[VOM_TEX_COUNT];
static qboolean			s_vom_tex_attempted = false;

void CL_Vote_InvalidateTextures (void)
{
	memset (s_vom_tex, 0, sizeof(s_vom_tex));
	s_vom_tex_attempted = false;
	CL_Vote_ResetSfxCache ();
}

static void CL_Vote_EnsureTextures (void)
{
	int i;

	if (s_vom_tex_attempted)
		return;
	if (!re.RegisterRawRGBA || !re.DrawImageQuad)
		return;
	s_vom_tex_attempted = true;

	for (i = 0; i < VOM_TEX_COUNT; i++)
	{
		const vom_asset_def_t *a = &vom_assets[i];
		int raw_sz = a->width * a->height * a->channels;
		int rgba_sz = a->width * a->height * 4;
		byte *raw = (byte *)malloc ((size_t)raw_sz);
		int got, y, x;

		if (!raw)
			continue;
		got = Inf_Buffer (a->zdata, a->zlen, raw, raw_sz);
		if (got == raw_sz)
		{
			int stride = a->width * a->channels;
			for (y = 0; y < a->height; y++)
			{
				byte *row = raw + y * stride;
				for (x = a->channels; x < stride; x++)
					row[x] = (byte)((row[x] + row[x - a->channels]) & 0xFF);
			}
			if (a->channels == 4)
			{
				s_vom_tex[i] = re.RegisterRawRGBA (a->name, a->width, a->height, raw, a->repeat ? true : false);
			}
			else if (a->channels == 1)
			{
				/* Pure white RGB + crisp AA alpha (fonts & smooth radial glow sprites) */
				byte *rgba = (byte *)malloc ((size_t)rgba_sz);
				if (rgba)
				{
					int npix = a->width * a->height;
					int p;
					for (p = 0; p < npix; p++)
					{
						rgba[p * 4 + 0] = 255;
						rgba[p * 4 + 1] = 255;
						rgba[p * 4 + 2] = 255;
						rgba[p * 4 + 3] = raw[p];
					}
					s_vom_tex[i] = re.RegisterRawRGBA (a->name, a->width, a->height, rgba, a->repeat ? true : false);
					free (rgba);
				}
			}
			else
			{
				byte *rgba = (byte *)malloc ((size_t)rgba_sz);
				if (rgba)
				{
					int npix = a->width * a->height;
					int p;
					for (p = 0; p < npix; p++)
					{
						rgba[p * 4 + 0] = raw[p * 3 + 0];
						rgba[p * 4 + 1] = raw[p * 3 + 1];
						rgba[p * 4 + 2] = raw[p * 3 + 2];
						rgba[p * 4 + 3] = 255;
					}
					s_vom_tex[i] = re.RegisterRawRGBA (a->name, a->width, a->height, rgba, a->repeat ? true : false);
					free (rgba);
				}
			}
		}
		free (raw);
	}
}

static void VomDrawTexQuad (int tex_idx, const float *xy, const float *uv,
	float r, float g, float b, float a)
{
	float rgba[4];
	if (tex_idx < 0 || tex_idx >= VOM_TEX_COUNT || !s_vom_tex[tex_idx] || !re.DrawImageQuad)
		return;
	rgba[0] = r; rgba[1] = g; rgba[2] = b; rgba[3] = a;
	re.DrawImageQuad (s_vom_tex[tex_idx], xy, uv, rgba);
}

static void VomDrawTexRect (int tex_idx, float x, float y, float w, float h,
	float u0, float v0, float u1, float v1, float r, float g, float b, float a)
{
	float xy[8], uv[8];
	xy[0] = x;     xy[1] = y;
	xy[2] = x + w; xy[3] = y;
	xy[4] = x + w; xy[5] = y + h;
	xy[6] = x;     xy[7] = y + h;
	uv[0] = u0;    uv[1] = v0;
	uv[2] = u1;    uv[3] = v0;
	uv[4] = u1;    uv[5] = v1;
	uv[6] = u0;    uv[7] = v1;
	VomDrawTexQuad (tex_idx, xy, uv, r, g, b, a);
}

/* Fallback scalable text via DrawCharScoreboard / DrawCharColor when !re.DrawImageQuad */
static int VomTextPitch (float scale)
{
	int p = (int)(10.4f * scale + 0.5f);
	return (p < 4) ? 4 : p;
}

static int VomMeasureText (const char *s, float scale)
{
	int len;
	if (!s || !s[0])
		return 0;
	len = (int)strlen (s);
	if (!re.DrawCharScoreboard)
		return len * VoteCharStep ();
	return len * VomTextPitch (scale) + (int)(4.0f * scale + 0.5f);
}

static void VomDrawTextRaw (int x, int y, const char *s, float scale, const float *rgb,
	qboolean shadow, int max_px)
{
	static const float sh_col[3] = { 0.05f, 0.06f, 0.05f };
	char buf[256];
	int len, pitch, max_chars, i;

	if (!s || !s[0])
		return;

	if (!re.DrawCharScoreboard)
	{
		int mc = (max_px > 0) ? (max_px / VoteCharStep ()) : 0;
		if (mc > 0)
			VoteDrawTextEllipsis (x, y, s, mc, rgb);
		else
			VoteDrawText (x, y, s, 0, rgb);
		return;
	}

	pitch = VomTextPitch (scale);
	len = (int)strlen (s);
	if (max_px > 0)
	{
		max_chars = max_px / pitch;
		if (max_chars < 1)
			return;
		if (len > max_chars)
		{
			if (max_chars >= (int)sizeof(buf))
				max_chars = (int)sizeof(buf) - 1;
			if (max_chars <= 3)
			{
				memcpy (buf, s, (size_t)max_chars);
				buf[max_chars] = 0;
			}
			else
			{
				memcpy (buf, s, (size_t)(max_chars - 3));
				buf[max_chars - 3] = '.';
				buf[max_chars - 2] = '.';
				buf[max_chars - 1] = '.';
				buf[max_chars] = 0;
			}
			s = buf;
			len = max_chars;
		}
	}

	for (i = 0; i < len; i++)
	{
		int ch = (unsigned char)s[i] & 0x7f;
		if (ch <= 32)
			continue;
		if (shadow)
			re.DrawCharScoreboard (x + i * pitch + 1, y + 1, ch, sh_col, scale, 0.90f);
		re.DrawCharScoreboard (x + i * pitch, y, ch, rgb, scale, 1.0f);
	}
}

static int VomCenterTextY (int box_y, int box_h, float scale)
{
	if (!re.DrawCharScoreboard)
		return box_y + (box_h - 8) / 2;
	return box_y + (box_h / 2) - (int)(10.9f * scale + 0.5f);
}

/* Supersampled proportional bitmap font renderer (Perpetua Titling MT Bold + Consolas Bold)
   with split-flap vertical band clipping, hinge foreshortening, and 3D trapezoid flare! */
typedef enum
{
	VOM_FONT_TITLING = 0,
	VOM_FONT_UI      = 1
} vom_font_id_t;

typedef struct
{
	qboolean	active;		/* true during split-flap FOLD_TOP / UNFOLD_BOT passes */
	float		clip_y0;	/* top of active band in resting virtual coords */
	float		clip_y1;	/* bottom of active band in resting virtual coords */
	float		hinge_y;	/* vertical pivot line (card center seam) */
	float		y_scale;	/* 1.0 = flat top half, flap_scale = unfolding lower half */
	float		card_cx;	/* card horizontal center for 3D perspective flare */
	float		flare_k;	/* horizontal flare rate per px distance from hinge_y */
	float		shade;		/* angle lighting multiplier */
} vom_text_clip_t;

static vom_text_clip_t s_vom_text_clip;

static int VomFontTexId (vom_font_id_t font_id)
{
	return (font_id == VOM_FONT_TITLING) ? VOM_TEX_FONT_TITLING : VOM_TEX_FONT_UI;
}

static const unsigned char *VomFontAdvTable (vom_font_id_t font_id)
{
	return (font_id == VOM_FONT_TITLING) ? vom_font_titling_adv : vom_font_ui_adv;
}

static float VomFontCenterFrac (vom_font_id_t font_id)
{
	return (font_id == VOM_FONT_TITLING) ? VOM_FONT_TITLING_CY : VOM_FONT_UI_CY;
}

static float VomFontGlyphAdv (const unsigned char *adv_tbl, int ch, float cell_h)
{
	int idx = (ch >= 32 && ch <= 126) ? (ch - 32) : 0;
	return (float)adv_tbl[idx] * (cell_h / VOM_FONT_ADV_UNIT);
}

static float VomFontMeasure (vom_font_id_t font_id, const char *s, float cell_h)
{
	int tex_id = VomFontTexId (font_id);
	const unsigned char *adv_tbl;
	float w = 0.0f;

	if (!s || !s[0])
		return 0.0f;
	if (!s_vom_tex[tex_id] || !re.DrawImageQuad)
		return (float)VomMeasureText (s, cell_h * 0.030f);

	adv_tbl = VomFontAdvTable (font_id);
	while (*s)
	{
		w += VomFontGlyphAdv (adv_tbl, (unsigned char)*s & 0x7f, cell_h);
		s++;
	}
	return w;
}

static void VomDrawGlyphClipped (int tex_id, float gx0, float gy0, float gw, float gh,
	float u0, float v0, float u1, float v1, float r, float g, float b, float a)
{
	if (!s_vom_text_clip.active)
	{
		VomDrawTexRect (tex_id, gx0, gy0, gw, gh, u0, v0, u1, v1, r, g, b, a);
		return;
	}
	else
	{
		float gy1 = gy0 + gh;
		float cy0 = (gy0 > s_vom_text_clip.clip_y0) ? gy0 : s_vom_text_clip.clip_y0;
		float cy1 = (gy1 < s_vom_text_clip.clip_y1) ? gy1 : s_vom_text_clip.clip_y1;
		float tv0, tv1, dy0, dy1, sy0, sy1, gx1;
		float s0, s1, cx, fk, sh;
		float xy[8], uv[8];

		if (cy1 <= cy0 + 0.05f || gh <= 0.05f)
			return;
		tv0 = v0 + (v1 - v0) * ((cy0 - gy0) / gh);
		tv1 = v0 + (v1 - v0) * ((cy1 - gy0) / gh);

		dy0 = cy0 - s_vom_text_clip.hinge_y;
		dy1 = cy1 - s_vom_text_clip.hinge_y;
		sy0 = s_vom_text_clip.hinge_y + dy0 * s_vom_text_clip.y_scale;
		sy1 = s_vom_text_clip.hinge_y + dy1 * s_vom_text_clip.y_scale;

		cx = s_vom_text_clip.card_cx;
		fk = s_vom_text_clip.flare_k;
		gx1 = gx0 + gw;
		s0 = 1.0f + fabsf (dy0) * fk;
		s1 = 1.0f + fabsf (dy1) * fk;

		xy[0] = cx + (gx0 - cx) * s0; xy[1] = sy0;
		xy[2] = cx + (gx1 - cx) * s0; xy[3] = sy0;
		xy[4] = cx + (gx1 - cx) * s1; xy[5] = sy1;
		xy[6] = cx + (gx0 - cx) * s1; xy[7] = sy1;
		uv[0] = u0; uv[1] = tv0;
		uv[2] = u1; uv[3] = tv0;
		uv[4] = u1; uv[5] = tv1;
		uv[6] = u0; uv[7] = tv1;

		sh = s_vom_text_clip.shade;
		VomDrawTexQuad (tex_id, xy, uv, r * sh, g * sh, b * sh, a);
	}
}

static void VomFontDraw (vom_font_id_t font_id, float x, float cy, const char *s, float cell_h,
	const float *rgb, float alpha, qboolean shadow, float max_px)
{
	int tex_id = VomFontTexId (font_id);
	const unsigned char *adv_tbl;
	char buf[256];
	int len, i;
	float du, dv, cur_x, gy0;
	float r = rgb ? rgb[0] : 1.0f;
	float g = rgb ? rgb[1] : 1.0f;
	float b = rgb ? rgb[2] : 1.0f;

	if (!s || !s[0] || alpha <= 0.01f)
		return;

	if (!s_vom_tex[tex_id] || !re.DrawImageQuad)
	{
		float fb_scale = cell_h * 0.030f;
		if (s_vom_text_clip.active && s_vom_text_clip.y_scale < 0.5f)
			return;
		VomDrawTextRaw ((int)x, VomCenterTextY ((int)(cy - cell_h * 0.5f), (int)cell_h, fb_scale),
			s, fb_scale, rgb, shadow, (int)max_px);
		return;
	}

	adv_tbl = VomFontAdvTable (font_id);
	len = (int)strlen (s);

	if (max_px > 0.0f)
	{
		float full_w = VomFontMeasure (font_id, s, cell_h);
		if (full_w > max_px)
		{
			float ell_w = VomFontGlyphAdv (adv_tbl, '.', cell_h) * 3.0f;
			float budget = max_px - ell_w;
			float acc = 0.0f;
			int keep = 0;

			if (budget <= 0.0f)
				return;
			while (keep < len && keep < (int)sizeof(buf) - 4)
			{
				float cw = VomFontGlyphAdv (adv_tbl, (unsigned char)s[keep] & 0x7f, cell_h);
				if (acc + cw > budget)
					break;
				acc += cw;
				keep++;
			}
			memcpy (buf, s, (size_t)keep);
			buf[keep + 0] = '.';
			buf[keep + 1] = '.';
			buf[keep + 2] = '.';
			buf[keep + 3] = 0;
			s = buf;
			len = keep + 3;
		}
	}

	du = 1.0f / (float)VOM_FONT_COLS;
	dv = 1.0f / (float)VOM_FONT_ROWS;
	gy0 = cy - cell_h * VomFontCenterFrac (font_id);
	cur_x = x;

	for (i = 0; i < len; i++)
	{
		int ch = (unsigned char)s[i] & 0x7f;
		float adv = VomFontGlyphAdv (adv_tbl, ch, cell_h);
		if (ch > 32 && ch <= 126)
		{
			int idx = ch - 32;
			int col = idx % VOM_FONT_COLS;
			int row = idx / VOM_FONT_COLS;
			float u0 = (float)col * du;
			float v0 = (float)row * dv;
			float gx = cur_x + (adv - cell_h) * 0.5f;
			if (shadow)
			{
				VomDrawGlyphClipped (tex_id, gx + 0.8f, gy0 + 0.9f, cell_h, cell_h,
					u0, v0, u0 + du, v0 + dv, 0.04f, 0.05f, 0.04f, 0.85f * alpha);
			}
			VomDrawGlyphClipped (tex_id, gx, gy0, cell_h, cell_h,
				u0, v0, u0 + du, v0 + dv, r, g, b, alpha);
		}
		cur_x += adv;
	}
}

static void VomFontDrawCentered (vom_font_id_t font_id, int box_x, int box_y, int box_w, int box_h,
	const char *s, float cell_h, const float *rgb, float alpha, qboolean shadow)
{
	float tw = VomFontMeasure (font_id, s, cell_h);
	float max_w = (float)(box_w - 6);
	float tx = (float)box_x + ((float)box_w - tw) * 0.5f;
	float cy = (float)box_y + (float)box_h * 0.5f;

	if (max_w < 4.0f)
		max_w = 4.0f;
	if (tx < (float)box_x + 3.0f)
		tx = (float)box_x + 3.0f;
	VomFontDraw (font_id, tx, cy, s, cell_h, rgb, alpha, shadow, max_w);
}

/* Engraved antique brass-pewter Perpetua Titling cabinet label (catchlight + dark shadow) */
static void VomDrawEngravedText (int x, int cy, const char *s, float cell_h,
	qboolean center_on_x, int max_right_x)
{
	static const float col_sh[3]   = { 0.045f, 0.038f, 0.026f };
	static const float col_hi[3]   = { 0.84f,  0.79f,  0.65f  };
	static const float col_fill[3] = { 0.72f,  0.65f,  0.50f  };
	float tw = VomFontMeasure (VOM_FONT_TITLING, s, cell_h);
	float tx = center_on_x ? ((float)x - tw * 0.5f) : (float)x;

	if (max_right_x > 0 && tx + tw > (float)max_right_x)
		tx = (float)max_right_x - tw;

	VomFontDraw (VOM_FONT_TITLING, tx + 0.9f, (float)cy + 0.9f, s, cell_h, col_sh, 0.90f, false, 0.0f);
	VomFontDraw (VOM_FONT_TITLING, tx - 0.6f, (float)cy - 0.6f, s, cell_h, col_hi, 0.52f, false, 0.0f);
	VomFontDraw (VOM_FONT_TITLING, tx,        (float)cy,        s, cell_h, col_fill, 0.96f, false, 0.0f);
}

/* Textured 3D beveled weathered-iron plate (raised or recessed; ZERO flat cartoon 1px outlines!) */
static void VomDrawTexturedBevelPlate (int x, int y, int w, int h, int b,
	float tr, float tg, float tb, float alpha, qboolean recessed)
{
	float x0, y0, x1, y1, ix0, iy0, ix1, iy1;
	float u0, v0, u1, v1, iu0, iv0, iu1, iv1;
	float xy[8], uv[8];
	float top_m, bot_m, lft_m, rgt_m;

	if (w <= 2 || h <= 2 || alpha <= 0.01f)
		return;
	if (b < 1) b = 1;
	if (b * 2 >= w) b = (w > 2) ? (w / 2 - 1) : 1;
	if (b * 2 >= h) b = (h > 2) ? (h / 2 - 1) : 1;

	if (recessed)
	{
		top_m = 0.42f;
		lft_m = 0.64f;
		rgt_m = 0.96f;
		bot_m = 1.22f;
	}
	else
	{
		top_m = 1.32f;
		lft_m = 1.14f;
		rgt_m = 0.58f;
		bot_m = 0.44f;
	}

	if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
	{
		const float tex_scale = 1.0f / 136.0f;
		x0 = (float)x;         y0 = (float)y;
		x1 = (float)(x + w);   y1 = (float)(y + h);
		ix0 = (float)(x + b);  iy0 = (float)(y + b);
		ix1 = (float)(x + w - b); iy1 = (float)(y + h - b);

		u0 = x0 * tex_scale;   v0 = y0 * tex_scale;
		u1 = x1 * tex_scale;   v1 = y1 * tex_scale;
		iu0 = ix0 * tex_scale; iv0 = iy0 * tex_scale;
		iu1 = ix1 * tex_scale; iv1 = iy1 * tex_scale;

		/* Textured center face */
		VomDrawTexRect (VOM_TEX_METAL, ix0, iy0, ix1 - ix0, iy1 - iy0,
			iu0, iv0, iu1, iv1, tr, tg, tb, alpha);

		/* Top mitered chamfer */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = ix1; xy[5] = iy0; uv[4] = iu1; uv[5] = iv0;
		xy[6] = ix0; xy[7] = iy0; uv[6] = iu0; uv[7] = iv0;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, tr * top_m, tg * top_m, tb * top_m, alpha);

		/* Bottom mitered chamfer */
		xy[0] = ix0; xy[1] = iy1; uv[0] = iu0; uv[1] = iv1;
		xy[2] = ix1; xy[3] = iy1; uv[2] = iu1; uv[3] = iv1;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, tr * bot_m, tg * bot_m, tb * bot_m, alpha);

		/* Left mitered chamfer */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = ix0; xy[3] = iy0; uv[2] = iu0; uv[3] = iv0;
		xy[4] = ix0; xy[5] = iy1; uv[4] = iu0; uv[5] = iv1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, tr * lft_m, tg * lft_m, tb * lft_m, alpha);

		/* Right mitered chamfer */
		xy[0] = ix1; xy[1] = iy0; uv[0] = iu1; uv[1] = iv0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = ix1; xy[7] = iy1; uv[6] = iu1; uv[7] = iv1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, tr * rgt_m, tg * rgt_m, tb * rgt_m, alpha);

		/* Subtle directional shading across center face */
		if (recessed)
		{
			VoteDrawVertGradRect (x + b, y + b, w - b * 2, h - b * 2,
				0.02f, 0.02f, 0.015f, 0.34f * alpha,
				0.02f, 0.02f, 0.015f, 0.04f * alpha);
		}
		else
		{
			VoteDrawVertGradRect (x + b, y + b, w - b * 2, h - b * 2,
				1.0f, 0.94f, 0.80f, 0.08f * alpha,
				0.02f, 0.02f, 0.015f, 0.22f * alpha);
		}
	}
	else
	{
		re.DrawFillRGBAlpha (x, y, w, h, tr * 0.34f, tg * 0.32f, tb * 0.26f, 0.95f * alpha);
	}
}

/* Seamlessly tiled 3D Pawn-O-Matic cast weathered-iron cabinet slab:
   real 3D textured right/bottom side thickness + textured 4-quad outer chamfer bevel +
   soft feathered cast shadow (ZERO flat beige/black cartoon perimeter strokes!). */
static void VomDrawMetalCabinet (int x, int y, int w, int h, float u_off, float v_off)
{
	const int depth = 4;
	const int cb = 3;
	const float ts = 1.0f / 154.0f;

	/* Soft multi-pass ambient drop shadow behind the 3D steel chassis */
	re.DrawFillRGBAlpha (x + 4,  y + 5,  w + depth + 1, h + depth + 1, 0.0f, 0.0f, 0.0f, 0.32f);
	re.DrawFillRGBAlpha (x + 7,  y + 8,  w + depth + 2, h + depth + 2, 0.0f, 0.0f, 0.0f, 0.20f);
	re.DrawFillRGBAlpha (x + 11, y + 12, w + depth + 3, h + depth + 3, 0.0f, 0.0f, 0.0f, 0.11f);

	if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
	{
		float x0 = (float)x, y0 = (float)y;
		float x1 = (float)(x + w), y1 = (float)(y + h);
		float ix0 = (float)(x + cb), iy0 = (float)(y + cb);
		float ix1 = (float)(x + w - cb), iy1 = (float)(y + h - cb);
		float u0 = u_off, v0 = v_off;
		float u1 = u_off + (float)w * ts, v1 = v_off + (float)h * ts;
		float iu0 = u_off + (float)cb * ts, iv0 = v_off + (float)cb * ts;
		float iu1 = u1 - (float)cb * ts, iv1 = v1 - (float)cb * ts;
		float xy[8], uv[8];

		/* 3D extruded right side wall of steel cabinet (slanted perspective extrusion) */
		xy[0] = x1;          xy[1] = y0;          uv[0] = u1;              uv[1] = v0;
		xy[2] = x1 + depth;  xy[3] = y0 + depth;  uv[2] = u1 + depth * ts; uv[3] = v0 + depth * ts;
		xy[4] = x1 + depth;  xy[5] = y1 + depth;  uv[4] = u1 + depth * ts; uv[5] = v1 + depth * ts;
		xy[6] = x1;          xy[7] = y1;          uv[6] = u1;              uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.28f, 0.26f, 0.22f, 1.0f);

		/* 3D extruded bottom underside of steel cabinet */
		xy[0] = x0;          xy[1] = y1;          uv[0] = u0;              uv[1] = v1;
		xy[2] = x1;          xy[3] = y1;          uv[2] = u1;              uv[3] = v1;
		xy[4] = x1 + depth;  xy[5] = y1 + depth;  uv[4] = u1 + depth * ts; uv[5] = v1 + depth * ts;
		xy[6] = x0 + depth;  xy[7] = y1 + depth;  uv[6] = u0 + depth * ts; uv[7] = v1 + depth * ts;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.19f, 0.18f, 0.15f, 1.0f);

		/* Main front weathered-iron face */
		VomDrawTexRect (VOM_TEX_METAL, x0, y0, (float)w, (float)h,
			u0, v0, u1, v1, 1.0f, 1.0f, 1.0f, 1.0f);

		/* Authentic retail Pawn-O-Matic warm top-down lighting falloff across front plate */
		VoteDrawVertGradRect (x, y, w, h,
			1.0f, 0.94f, 0.82f, 0.06f,
			0.03f, 0.025f, 0.02f, 0.24f);

		/* Textured 4-quad outer 3D iron chamfer bevel (NO flat cartoon lines!) */
		/* Top chamfer catching warm overhead light */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = ix1; xy[5] = iy0; uv[4] = iu1; uv[5] = iv0;
		xy[6] = ix0; xy[7] = iy0; uv[6] = iu0; uv[7] = iv0;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 1.24f, 1.19f, 1.08f, 1.0f);

		/* Left chamfer catching soft side light */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = ix0; xy[3] = iy0; uv[2] = iu0; uv[3] = iv0;
		xy[4] = ix0; xy[5] = iy1; uv[4] = iu0; uv[5] = iv1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 1.05f, 1.02f, 0.95f, 1.0f);

		/* Right chamfer turning into shadow */
		xy[0] = ix1; xy[1] = iy0; uv[0] = iu1; uv[1] = iv0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = ix1; xy[7] = iy1; uv[6] = iu1; uv[7] = iv1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.56f, 0.53f, 0.47f, 1.0f);

		/* Bottom chamfer turning into underside shadow */
		xy[0] = ix0; xy[1] = iy1; uv[0] = iu0; uv[1] = iv1;
		xy[2] = ix1; xy[3] = iy1; uv[2] = iu1; uv[3] = iv1;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.44f, 0.41f, 0.36f, 1.0f);
	}
	else
	{
		re.DrawFillRGBAlpha (x + depth, y + depth, w, h, 0.10f, 0.09f, 0.07f, 0.96f);
		re.DrawFillRGBAlpha (x, y, w, h, 0.37f, 0.34f, 0.27f, 0.98f);
	}
}

/* Authentic forged corroded iron bolt/rivet with organic grime & rust AO halo */
static void VomDrawRivet (int cx, int cy, int sz)
{
	if (s_vom_tex[VOM_TEX_RIVET] && re.DrawImageQuad)
	{
		VomDrawTexRect (VOM_TEX_RIVET, (float)(cx - sz / 2), (float)(cy - sz / 2), (float)sz, (float)sz,
			0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
	}
	else
	{
		re.DrawFillRGBAlpha (cx - 3, cy - 3, 6, 6, 0.12f, 0.11f, 0.09f, 0.95f);
		re.DrawFillRGBAlpha (cx - 2, cy - 2, 4, 4, 0.28f, 0.26f, 0.22f, 0.95f);
	}
}

/* Authentic retail 3D 4-quad 45-degree mitered recessed weathered-iron bay:
   continuous world-mapped weathered iron bevels shaded strictly by 3D orientation
   (deeply shadowed top overhang, warm sunlit lower sill with depth falloff,
   medium/dark side walls) + soft translucent inner AO (ZERO cartoon 1px black/tan lines!). */
static void VomDrawRecessedTrough (int x, int y, int w, int h, int b)
{
	float x0, y0, x1, y1, ix0, iy0, ix1, iy1;
	float u0, v0, u1, v1, iu0, iv0, iu1, iv1;
	float xy[8], uv[8];

	if (b < 2) b = 2;
	if (b * 2 >= w) b = (w > 2) ? (w / 2 - 1) : 1;
	if (b * 2 >= h) b = (h > 2) ? (h / 2 - 1) : 1;

	/* Dark recessed interior cavity */
	re.DrawFillRGBAlpha (x, y, w, h, 0.040f, 0.042f, 0.036f, 0.98f);

	if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
	{
		const float tex_scale = 1.0f / 140.0f;
		x0 = (float)x;         y0 = (float)y;
		x1 = (float)(x + w);   y1 = (float)(y + h);
		ix0 = (float)(x + b);  iy0 = (float)(y + b);
		ix1 = (float)(x + w - b); iy1 = (float)(y + h - b);

		u0 = x0 * tex_scale;   v0 = y0 * tex_scale;
		u1 = x1 * tex_scale;   v1 = y1 * tex_scale;
		iu0 = ix0 * tex_scale; iv0 = iy0 * tex_scale;
		iu1 = ix1 * tex_scale; iv1 = iy1 * tex_scale;

		/* Top deeply-shadowed overhang bevel */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = ix1; xy[5] = iy0; uv[4] = iu1; uv[5] = iv0;
		xy[6] = ix0; xy[7] = iy0; uv[6] = iu0; uv[7] = iv0;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.27f, 0.24f, 0.20f, 1.0f);

		/* Bottom sunlit warm weathered-iron sill bevel (signature 3D Pawn-O-Matic catchlight!) */
		xy[0] = ix0; xy[1] = iy1; uv[0] = iu0; uv[1] = iv1;
		xy[2] = ix1; xy[3] = iy1; uv[2] = iu1; uv[3] = iv1;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 1.24f, 1.18f, 1.04f, 1.0f);

		/* Left medium-shaded mitered bevel */
		xy[0] = x0;  xy[1] = y0;  uv[0] = u0;  uv[1] = v0;
		xy[2] = ix0; xy[3] = iy0; uv[2] = iu0; uv[3] = iv0;
		xy[4] = ix0; xy[5] = iy1; uv[4] = iu0; uv[5] = iv1;
		xy[6] = x0;  xy[7] = y1;  uv[6] = u0;  uv[7] = v1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.65f, 0.61f, 0.52f, 1.0f);

		/* Right deeper-shaded mitered bevel */
		xy[0] = ix1; xy[1] = iy0; uv[0] = iu1; uv[1] = iv0;
		xy[2] = x1;  xy[3] = y0;  uv[2] = u1;  uv[3] = v0;
		xy[4] = x1;  xy[5] = y1;  uv[4] = u1;  uv[5] = v1;
		xy[6] = ix1; xy[7] = iy1; uv[6] = iu1; uv[7] = iv1;
		VomDrawTexQuad (VOM_TEX_METAL, xy, uv, 0.44f, 0.41f, 0.35f, 1.0f);

		/* Continuous depth ambient-occlusion shading inside top overhang & bottom sill */
		VoteDrawVertGradRect (x + 1, y, w - 2, b,
			0.02f, 0.02f, 0.015f, 0.06f,
			0.02f, 0.02f, 0.015f, 0.46f);
		VoteDrawVertGradRect (x + 1, y + h - b, w - 2, b,
			0.03f, 0.025f, 0.018f, 0.38f,
			0.03f, 0.025f, 0.018f, 0.00f);

		/* Soft translucent inner contact crevice where recessed plate meets mitered walls */
		re.DrawFillRGBAlpha (x + b - 1, y + b - 1, w - b * 2 + 2, 1, 0.03f, 0.03f, 0.02f, 0.46f);
		re.DrawFillRGBAlpha (x + b - 1, y + h - b, w - b * 2 + 2, 1, 0.03f, 0.03f, 0.02f, 0.38f);
		re.DrawFillRGBAlpha (x + b - 1, y + b, 1, h - b * 2, 0.03f, 0.03f, 0.02f, 0.42f);
		re.DrawFillRGBAlpha (x + w - b, y + b, 1, h - b * 2, 0.03f, 0.03f, 0.02f, 0.42f);
	}
	else
	{
		re.DrawFillRGBAlpha (x, y, w, b, 0.09f, 0.08f, 0.065f, 0.96f);
		re.DrawFillRGBAlpha (x, y + h - b, w, b, 0.44f, 0.40f, 0.32f, 0.94f);
		re.DrawFillRGBAlpha (x, y + b, b, h - b * 2, 0.24f, 0.22f, 0.18f, 0.92f);
		re.DrawFillRGBAlpha (x + w - b, y + b, b, h - b * 2, 0.17f, 0.16f, 0.13f, 0.92f);
	}
}

/* Realistic 3D recessed Pawn-O-Matic ruby cubby (photo-textured OFF/ON + soft radial crimson spill,
   ZERO square alpha boxes or cartoon 1px black/tan outlines!) */
static void VomDrawRubySocket (int x, int y, int sz, qboolean lit)
{
	if (lit)
	{
		if (s_vom_tex[VOM_TEX_SOFT_GLOW] && re.DrawImageQuad)
		{
			float gw = (float)sz * 2.35f;
			float gh = (float)sz * 2.35f;
			float cx = (float)x + (float)sz * 0.5f;
			float cy = (float)y + (float)sz * 0.5f;
			VomDrawTexRect (VOM_TEX_SOFT_GLOW, cx - gw * 0.5f, cy - gh * 0.5f, gw, gh,
				0.0f, 0.0f, 1.0f, 1.0f, 0.96f, 0.14f, 0.05f, 0.38f);
		}
		else
		{
			re.DrawFillRGBAlpha (x - 3, y - 3, sz + 6, sz + 6, 0.92f, 0.12f, 0.05f, 0.22f);
		}
	}

	if (s_vom_tex[lit ? VOM_TEX_RUBY_ON : VOM_TEX_RUBY_OFF] && re.DrawImageQuad)
	{
		VomDrawTexRect (lit ? VOM_TEX_RUBY_ON : VOM_TEX_RUBY_OFF,
			(float)x, (float)y, (float)sz, (float)sz,
			0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		/* Subtle organic recessed lip contact AO along top & left cut edges ONLY */
		re.DrawFillRGBAlpha (x, y, sz, 1, 0.03f, 0.025f, 0.02f, 0.40f);
		re.DrawFillRGBAlpha (x, y, 1, sz, 0.03f, 0.025f, 0.02f, 0.34f);
	}
	else
	{
		re.DrawFillRGBAlpha (x, y, sz, sz, lit ? 0.58f : 0.09f, lit ? 0.07f : 0.08f, lit ? 0.04f : 0.07f, 0.96f);
		re.DrawFillRGBAlpha (x + 4, y + 4, sz - 8, sz - 8, lit ? 0.98f : 0.38f, lit ? 0.18f : 0.04f, lit ? 0.10f : 0.04f, 0.98f);
	}
}

/* Authentic Pawn-O-Matic 2-flap split-text blank->revealed card pass state machine!
   Usage:
     vom_card_pass_t cp;
     for (pass = VomCardPassBegin (&cp, x, y, w, h, selected, &flap); pass > 0; pass = VomCardPassNext (&cp)) {
         ... draw row text using VomFontDraw (automatically clipped/foreshortened per flap half!) ...
     }
     if (cp.ctrl_alpha > 0.01f) {
         ... draw inline switches / value badges with cp.ctrl_alpha ...
     }
   CRITICAL INVARIANT: At rest (REST), top & bottom halves are 100% evenly lit!
   During WAIT, ONLY a blank 2-flap plate is drawn (ZERO text/controls).
   During FOLD_TOP (0->90 deg), the falling blank top flap peels downward revealing the top half of text behind it.
   During UNFOLD_BOT (90->180 deg), the top half of text is settled while the bottom half of text unfolds in 3D! */
typedef struct
{
	int				tex_id;
	int				phase;
	int				pass;
	float			fx, fy, fw, fh;
	float			mid_y, half_h;
	kp_vote_flap_t	flap;
	float			ctrl_alpha;
} vom_card_pass_t;

static int VomCardPassBegin (vom_card_pass_t *c, int x, int y, int w, int h,
	qboolean selected, const kp_vote_flap_t *flap)
{
	const int b = 5;
	int ix = x + b;
	int iy = y + b;
	int iw = w - b * 2;
	int ih = h - b * 2;

	memset (c, 0, sizeof(*c));
	s_vom_text_clip.active = false;

	VomDrawRecessedTrough (x, y, w, h, b);
	if (iw <= 4 || ih <= 4)
		return 0;

	c->tex_id = selected ? VOM_TEX_CARD_SEL : VOM_TEX_CARD_REST;
	c->fx = (float)ix;
	c->fy = (float)iy;
	c->fw = (float)iw;
	c->fh = (float)ih;
	c->half_h = c->fh * 0.5f;
	c->mid_y = c->fy + c->half_h;

	if (flap && flap->active)
	{
		c->flap = *flap;
		c->phase = flap->phase;
	}
	else
	{
		c->phase = KP_VOTE_FLAP_REST;
	}

	if (!s_vom_tex[c->tex_id] || !re.DrawImageQuad)
	{
		float br = selected ? 0.36f : 0.27f;
		float bg = selected ? 0.35f : 0.30f;
		float bb = selected ? 0.30f : 0.26f;
		if (c->phase == KP_VOTE_FLAP_WAIT)
		{
			re.DrawFillRGBAlpha (ix, iy, iw, ih, 0.27f, 0.30f, 0.26f, 0.96f);
			re.DrawFillRGBAlpha (ix, iy + ih / 2, iw, 1, 0.16f, 0.19f, 0.16f, 0.72f);
			c->ctrl_alpha = 0.0f;
			return 0;
		}
		re.DrawFillRGBAlpha (ix, iy, iw, ih, br, bg, bb, 0.96f);
		re.DrawFillRGBAlpha (ix, iy + ih / 2, iw, 1, 0.16f, 0.19f, 0.16f, 0.72f);
		c->phase = KP_VOTE_FLAP_REST;
		c->pass = 1;
		c->ctrl_alpha = 1.0f;
		return 1;
	}

	if (c->phase == KP_VOTE_FLAP_WAIT)
	{
		/* Blank 2-flap plate BEFORE flip starts: ZERO text, ZERO controls! */
		VomDrawTexRect (VOM_TEX_CARD_REST, c->fx, c->fy, c->fw, c->fh,
			0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		c->ctrl_alpha = 0.0f;
		return 0;
	}

	if (c->phase == KP_VOTE_FLAP_REST)
	{
		/* Settled flat state: 100% evenly lit top & bottom halves! */
		VomDrawTexRect (c->tex_id, c->fx, c->fy, c->fw, c->fh,
			0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		c->pass = 1;
		c->ctrl_alpha = 1.0f;
		return 1;
	}

	if (c->phase == KP_VOTE_FLAP_FOLD_TOP)
	{
		/* Pass 1: revealed target top half + top half of text (clipped to [fy, mid_y]).
		   VomCardPassNext will draw the blank bottom half & falling blank top flap ON TOP! */
		VomDrawTexRect (c->tex_id, c->fx, c->fy, c->fw, c->half_h,
			0.0f, 0.0f, 1.0f, 0.5f, c->flap.top_shade, c->flap.top_shade, c->flap.top_shade, 1.0f);

		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = c->fy;
		s_vom_text_clip.clip_y1 = c->mid_y;
		s_vom_text_clip.hinge_y = c->mid_y;
		s_vom_text_clip.y_scale = 1.0f;
		s_vom_text_clip.card_cx = c->fx + c->fw * 0.5f;
		s_vom_text_clip.flare_k = 0.0f;
		s_vom_text_clip.shade = c->flap.top_shade;

		c->pass = 1;
		c->ctrl_alpha = 0.0f;
		return 1;
	}

	/* KP_VOTE_FLAP_UNFOLD_BOT: Pass 1 = settled top half + full-bright top half of text */
	VomDrawTexRect (c->tex_id, c->fx, c->fy, c->fw, c->half_h,
		0.0f, 0.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f);

	s_vom_text_clip.active = true;
	s_vom_text_clip.clip_y0 = c->fy;
	s_vom_text_clip.clip_y1 = c->mid_y;
	s_vom_text_clip.hinge_y = c->mid_y;
	s_vom_text_clip.y_scale = 1.0f;
	s_vom_text_clip.card_cx = c->fx + c->fw * 0.5f;
	s_vom_text_clip.flare_k = 0.0f;
	s_vom_text_clip.shade = 1.0f;

	c->pass = 1;
	if (c->flap.local_t >= 0.72f)
	{
		c->ctrl_alpha = (c->flap.local_t - 0.72f) / 0.28f;
		if (c->ctrl_alpha > 1.0f) c->ctrl_alpha = 1.0f;
	}
	else
	{
		c->ctrl_alpha = 0.0f;
	}
	return 1;
}

static int VomCardPassNext (vom_card_pass_t *c)
{
	if (c->phase == KP_VOTE_FLAP_REST)
	{
		s_vom_text_clip.active = false;
		return 0;
	}

	if (c->phase == KP_VOTE_FLAP_FOLD_TOP)
	{
		float flare = c->flap.flap_flare * 5.0f;
		float top_y = c->mid_y - c->half_h * c->flap.flap_scale;
		float xy[8], uv[8];

		s_vom_text_clip.active = false;

		/* Blank lower half awaiting reveal (ZERO bottom-half text yet!) */
		VomDrawTexRect (VOM_TEX_CARD_REST, c->fx, c->mid_y, c->fw, c->half_h,
			0.0f, 0.5f, 1.0f, 1.0f, c->flap.bot_shade, c->flap.bot_shade, c->flap.bot_shade, 1.0f);

		/* Falling blank top flap swinging down toward center hinge over the revealed top half */
		xy[0] = c->fx - flare;         xy[1] = top_y;
		xy[2] = c->fx + c->fw + flare; xy[3] = top_y;
		xy[4] = c->fx + c->fw;         xy[5] = c->mid_y;
		xy[6] = c->fx;                 xy[7] = c->mid_y;
		uv[0] = 0.0f; uv[1] = 0.0f;
		uv[2] = 1.0f; uv[3] = 0.0f;
		uv[4] = 1.0f; uv[5] = 0.5f;
		uv[6] = 0.0f; uv[7] = 0.5f;
		VomDrawTexQuad (VOM_TEX_CARD_REST, xy, uv,
			c->flap.flap_shade, c->flap.flap_shade, c->flap.flap_shade, 1.0f);

		/* Mechanical center hinge crevice during motion */
		re.DrawFillRGBAlpha ((int)c->fx, (int)c->mid_y, (int)c->fw, 1, 0.04f, 0.05f, 0.04f, 0.52f);
		return 0;
	}

	if (c->phase == KP_VOTE_FLAP_UNFOLD_BOT && c->pass == 1)
	{
		float flare = c->flap.flap_flare * 5.0f;
		float bot_y = c->mid_y + c->half_h * c->flap.flap_scale;
		float xy[8], uv[8];

		/* Shadowed blank lower pocket underneath unfolding bottom flap */
		VomDrawTexRect (VOM_TEX_CARD_REST, c->fx, c->mid_y, c->fw, c->half_h,
			0.0f, 0.5f, 1.0f, 1.0f, c->flap.bot_shade, c->flap.bot_shade, c->flap.bot_shade, 1.0f);

		/* Unfolding lower half of target card swinging down from hinge to flat */
		xy[0] = c->fx;                 xy[1] = c->mid_y;
		xy[2] = c->fx + c->fw;         xy[3] = c->mid_y;
		xy[4] = c->fx + c->fw + flare; xy[5] = bot_y;
		xy[6] = c->fx - flare;         xy[7] = bot_y;
		uv[0] = 0.0f; uv[1] = 0.5f;
		uv[2] = 1.0f; uv[3] = 0.5f;
		uv[4] = 1.0f; uv[5] = 1.0f;
		uv[6] = 0.0f; uv[7] = 1.0f;
		VomDrawTexQuad (c->tex_id, xy, uv,
			c->flap.flap_shade, c->flap.flap_shade, c->flap.flap_shade, 1.0f);

		/* Pass 2: bottom half of row text clipped to [mid_y, fy+fh] and foreshortened onto unfolding flap! */
		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = c->mid_y;
		s_vom_text_clip.clip_y1 = c->fy + c->fh;
		s_vom_text_clip.hinge_y = c->mid_y;
		s_vom_text_clip.y_scale = c->flap.flap_scale;
		s_vom_text_clip.card_cx = c->fx + c->fw * 0.5f;
		s_vom_text_clip.flare_k = (c->fw > 2.0f && c->half_h > 0.5f)
			? (flare / (c->fw * 0.5f)) / c->half_h : 0.0f;
		s_vom_text_clip.shade = c->flap.flap_shade;

		c->pass = 2;
		return 2;
	}

	/* Pass 2 finished: restore clip state & draw subtle hinge crevice */
	s_vom_text_clip.active = false;
	re.DrawFillRGBAlpha ((int)c->fx, (int)c->mid_y, (int)c->fw, 1, 0.04f, 0.05f, 0.04f, 0.48f);
	return 0;
}

/* Convenience wrapper for a single centered text label inside a split-flap card (left tabs, header, empty notices) */
static void VomDrawCenteredTextCard (int x, int y, int w, int h, qboolean selected,
	const kp_vote_flap_t *flap, vom_font_id_t font_id, const char *label, float cell_h, const float *rgb)
{
	vom_card_pass_t cp;
	int pass;

	for (pass = VomCardPassBegin (&cp, x, y, w, h, selected, flap); pass > 0; pass = VomCardPassNext (&cp))
	{
		VomFontDrawCentered (font_id, x + 10, y + 4, w - 20, h - 8, label, cell_h, rgb, 1.0f, true);
	}
}

/* Deterministic non-zero FNV-1a key hash for tracking per-slot newly-scrolled-in rows */
static unsigned int VomHashRowKey (unsigned int salt, const char *s)
{
	unsigned int h = 2166136261u ^ salt;
	if (s)
	{
		while (*s)
		{
			h ^= (unsigned char)*s++;
			h *= 16777619u;
		}
	}
	return h ? h : 1u;
}

/* Resolves per-visible-row split-flap states:
   - Active cascade (menu open / tab switch / sort / filter / cl_vote_test flip): staggered 45ms/420ms cascade
   - Scroll brings a brand-new item key into view (not visible on previous frame, not dragging): smooth 300ms reveal
     for ONLY the newly appeared slot(s), keeping existing visible rows rock-steady!
   - Hover / selection changes: ZERO flip!
   - Plays authentic Pawn-O-Matic mechanical counter.wav clacks paced while any flap is mid-swing. */
static void VomResolveRowFlaps (int flip_elapsed, int vis_cnt, const unsigned int *cur_keys, kp_vote_flap_t *out_flaps)
{
	int i, j;
	qboolean any_moving = false;

	if (vis_cnt > VOM_MAX_VIS_ROWS)
		vis_cnt = VOM_MAX_VIS_ROWS;

	if (flip_elapsed >= 0)
	{
		for (i = 0; i < vis_cnt; i++)
		{
			KP_Vote_EvalSplitFlap (flip_elapsed, i, &out_flaps[i]);
			if (out_flaps[i].phase == KP_VOTE_FLAP_FOLD_TOP || out_flaps[i].phase == KP_VOTE_FLAP_UNFOLD_BOT)
				any_moving = true;
			cl_vote.row_prev_key[i] = cur_keys[i];
			cl_vote.row_flip_start_ms[i] = 0;
		}
		cl_vote.row_prev_count = vis_cnt;
		cl_vote.row_prev_screen = (int)cl_vote.screen;
		cl_vote.row_keys_valid = true;
		if (any_moving && cl_vote.flip_freeze_ms == 0)
			CL_Vote_PlayPawnSfx (VOM_SFX_COUNTER);
		return;
	}

	{
		int new_starts[VOM_MAX_VIS_ROWS];
		int now = (cls.realtime > 0) ? cls.realtime : 1;
		qboolean can_diff = cl_vote.row_keys_valid
			&& (cl_vote.row_prev_screen == (int)cl_vote.screen)
			&& !cl_vote.sb_dragging;

		memset (new_starts, 0, sizeof(new_starts));
		for (i = 0; i < vis_cnt; i++)
		{
			if (can_diff)
			{
				qboolean was_visible = false;
				for (j = 0; j < cl_vote.row_prev_count; j++)
				{
					if (cl_vote.row_prev_key[j] == cur_keys[i])
					{
						/* Carry over in-progress flip if this row shifted slots while flipping */
						new_starts[i] = cl_vote.row_flip_start_ms[j];
						was_visible = true;
						break;
					}
				}
				if (!was_visible)
					new_starts[i] = now;
			}
		}

		for (i = 0; i < vis_cnt; i++)
		{
			cl_vote.row_prev_key[i] = cur_keys[i];
			cl_vote.row_flip_start_ms[i] = new_starts[i];
			if (cl_vote.row_flip_start_ms[i] > 0)
			{
				int dt = now - cl_vote.row_flip_start_ms[i];
				if (dt < 0 || dt >= KP_VOTE_FLAP_SCROLL_MS)
				{
					cl_vote.row_flip_start_ms[i] = 0;
					KP_Vote_EvalSplitFlapEx (-1, 0, KP_VOTE_FLAP_SCROLL_MS, &out_flaps[i]);
				}
				else
				{
					KP_Vote_EvalSplitFlapEx (dt, 0, KP_VOTE_FLAP_SCROLL_MS, &out_flaps[i]);
					if (out_flaps[i].phase == KP_VOTE_FLAP_FOLD_TOP || out_flaps[i].phase == KP_VOTE_FLAP_UNFOLD_BOT)
						any_moving = true;
				}
			}
			else
			{
				KP_Vote_EvalSplitFlapEx (-1, 0, KP_VOTE_FLAP_SCROLL_MS, &out_flaps[i]);
			}
		}
		cl_vote.row_prev_count = vis_cnt;
		cl_vote.row_prev_screen = (int)cl_vote.screen;
		cl_vote.row_keys_valid = true;
		if (any_moving && cl_vote.flip_freeze_ms == 0)
			CL_Vote_PlayPawnSfx (VOM_SFX_COUNTER);
	}
}

/* Raised 3D beveled clickable weathered iron/bronze Pawn-O-Matic push plate (NO cartoon outline!) */
static void VomDrawRaisedButton (int x, int y, int w, int h, qboolean hover,
	const float *tint_rgb, const char *label, float cell_h)
{
	static const float col_ivory[3] = { 0.94f, 0.89f, 0.74f };
	static const float col_hov[3]   = { 1.00f, 0.95f, 0.82f };
	float tr = tint_rgb ? tint_rgb[0] : 1.0f;
	float tg = tint_rgb ? tint_rgb[1] : 1.0f;
	float tb = tint_rgb ? tint_rgb[2] : 1.0f;
	int tex_id = hover ? VOM_TEX_SORT_BTN_HOV : VOM_TEX_SORT_BTN;

	/* Soft protruding drop shadow cast onto weathered iron faceplate */
	re.DrawFillRGBAlpha (x + 2, y + 2, w, h, 0.0f, 0.0f, 0.0f, 0.36f);
	re.DrawFillRGBAlpha (x + 4, y + 4, w, h, 0.0f, 0.0f, 0.0f, 0.16f);

	if (s_vom_tex[tex_id] && re.DrawImageQuad)
	{
		VomDrawTexRect (tex_id, (float)x, (float)y, (float)w, (float)h,
			0.0f, 0.0f, 1.0f, 1.0f, tr, tg, tb, 1.0f);
	}
	else
	{
		VomDrawTexturedBevelPlate (x, y, w, h, 2,
			(hover ? 1.24f : 1.08f) * tr, (hover ? 1.14f : 1.00f) * tg, (hover ? 0.92f : 0.82f) * tb,
			1.0f, false);
	}

	if (label && label[0])
	{
		VomFontDrawCentered (VOM_FONT_TITLING, x + 10, y, w - 20, h, label, cell_h,
			hover ? col_hov : col_ivory, 1.0f, true);
	}
}

/* Recessed 3- or 4-digit hinged split-flap Pawn-O-Matic odometer (MAPS / SERVERS / PLAYERS / BOTS / TOTAL OPTIONS) */
static void VomDrawOdometer (int x, int y, int w, int h, int count)
{
	static const float col_dig[3] = { 0.92f, 0.94f, 0.86f };
	char digits[6];
	int ndig, i, b = 5, pad_x = 1, gap = 2, inner_w, inner_h, dw, start_x, used_w;

	ndig = KP_Vote_FormatOdometerEx (count, digits, (int)sizeof(digits));
	if (ndig < 3) ndig = 3;

	VomDrawRecessedTrough (x, y, w, h, b);

	inner_w = w - (b + pad_x) * 2;
	inner_h = h - b * 2;
	dw = (inner_w - gap * (ndig - 1)) / ndig;
	if (dw < 10) dw = 10;
	used_w = ndig * dw + gap * (ndig - 1);
	start_x = x + (w - used_w) / 2;

	for (i = 0; i < ndig; i++)
	{
		int dx = start_x + i * (dw + gap);
		int dy = y + b;
		char ch[2];
		ch[0] = digits[i];
		ch[1] = 0;
		if (s_vom_tex[VOM_TEX_ODOM_CELL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_ODOM_CELL, (float)dx, (float)dy, (float)dw, (float)inner_h,
				0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		}
		else
		{
			re.DrawFillRGBAlpha (dx, dy, dw, inner_h, 0.24f, 0.29f, 0.24f, 0.98f);
			re.DrawFillRGBAlpha (dx, dy + inner_h / 2, dw, 1, 0.14f, 0.17f, 0.14f, 0.78f);
		}
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, inner_h, ch, 19.5f, col_dig, 1.0f, true);
	}
}

/* Single Pawn-O-Matic split-flap odometer drum cell:
   When changing (old_ch -> new_ch), old top half folds down toward center hinge to reveal new top half,
   then new bottom half unfolds downward over old bottom half with 3D perspective flare & hinge shading. */
static void VomDrawOdometerDigitCell (int dx, int dy, int dw, int dh,
	char old_ch, char new_ch, float cell_h, const float *col_dig, const kp_vote_flap_t *flap)
{
	char s_new[2], s_old[2];
	float fx = (float)dx, fy = (float)dy, fw = (float)dw, fh = (float)dh;
	float half_h = fh * 0.5f;
	float mid_y = fy + half_h;
	float cx = fx + fw * 0.5f;

	s_new[0] = new_ch; s_new[1] = 0;
	s_old[0] = old_ch; s_old[1] = 0;
	s_vom_text_clip.active = false;

	if (!s_vom_tex[VOM_TEX_ODOM_CELL] || !re.DrawImageQuad || !flap || !flap->active
		|| flap->phase == KP_VOTE_FLAP_REST || old_ch == new_ch)
	{
		if (s_vom_tex[VOM_TEX_ODOM_CELL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_ODOM_CELL, fx, fy, fw, fh,
				0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		}
		else
		{
			re.DrawFillRGBAlpha (dx, dy, dw, dh, 0.24f, 0.29f, 0.24f, 0.98f);
			re.DrawFillRGBAlpha (dx, dy + dh / 2, dw, 1, 0.14f, 0.17f, 0.14f, 0.78f);
		}
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_new, cell_h, col_dig, 1.0f, true);
		return;
	}

	if (flap->phase == KP_VOTE_FLAP_FOLD_TOP)
	{
		float flare = flap->flap_flare * 2.4f;
		float top_y = mid_y - half_h * flap->flap_scale;
		float xy[8], uv[8];

		/* 1. Revealed NEW top half behind the falling flap */
		VomDrawTexRect (VOM_TEX_ODOM_CELL, fx, fy, fw, half_h,
			0.0f, 0.0f, 1.0f, 0.5f, flap->top_shade, flap->top_shade, flap->top_shade, 1.0f);
		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = fy;
		s_vom_text_clip.clip_y1 = mid_y;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = 1.0f;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = 0.0f;
		s_vom_text_clip.shade = flap->top_shade;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_new, cell_h, col_dig, 1.0f, true);

		/* 2. Static OLD bottom half waiting beneath hinge */
		s_vom_text_clip.active = false;
		VomDrawTexRect (VOM_TEX_ODOM_CELL, fx, mid_y, fw, half_h,
			0.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = mid_y;
		s_vom_text_clip.clip_y1 = fy + fh;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = 1.0f;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = 0.0f;
		s_vom_text_clip.shade = 1.0f;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_old, cell_h, col_dig, 1.0f, true);

		/* 3. Falling OLD top flap swinging down toward center hinge */
		s_vom_text_clip.active = false;
		xy[0] = fx - flare;      xy[1] = top_y;
		xy[2] = fx + fw + flare; xy[3] = top_y;
		xy[4] = fx + fw;         xy[5] = mid_y;
		xy[6] = fx;              xy[7] = mid_y;
		uv[0] = 0.0f; uv[1] = 0.0f;
		uv[2] = 1.0f; uv[3] = 0.0f;
		uv[4] = 1.0f; uv[5] = 0.5f;
		uv[6] = 0.0f; uv[7] = 0.5f;
		VomDrawTexQuad (VOM_TEX_ODOM_CELL, xy, uv,
			flap->flap_shade, flap->flap_shade, flap->flap_shade, 1.0f);

		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = fy;
		s_vom_text_clip.clip_y1 = mid_y;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = flap->flap_scale;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = (fw > 2.0f && half_h > 0.5f) ? (flare / (fw * 0.5f)) / half_h : 0.0f;
		s_vom_text_clip.shade = flap->flap_shade;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_old, cell_h, col_dig, 1.0f, true);

		s_vom_text_clip.active = false;
		re.DrawFillRGBAlpha (dx, (int)mid_y, dw, 1, 0.04f, 0.05f, 0.04f, 0.58f);
		return;
	}

	/* KP_VOTE_FLAP_UNFOLD_BOT: NEW top half settled, OLD bottom half shaded underneath,
	   NEW bottom half unfolding downward from center hinge to flat! */
	{
		float flare = flap->flap_flare * 2.4f;
		float bot_y = mid_y + half_h * flap->flap_scale;
		float xy[8], uv[8];

		/* 1. Settled NEW top half */
		VomDrawTexRect (VOM_TEX_ODOM_CELL, fx, fy, fw, half_h,
			0.0f, 0.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f);
		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = fy;
		s_vom_text_clip.clip_y1 = mid_y;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = 1.0f;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = 0.0f;
		s_vom_text_clip.shade = 1.0f;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_new, cell_h, col_dig, 1.0f, true);

		/* 2. Shadowed OLD bottom half underneath the unfolding new flap */
		s_vom_text_clip.active = false;
		VomDrawTexRect (VOM_TEX_ODOM_CELL, fx, mid_y, fw, half_h,
			0.0f, 0.5f, 1.0f, 1.0f, flap->bot_shade, flap->bot_shade, flap->bot_shade, 1.0f);
		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = mid_y;
		s_vom_text_clip.clip_y1 = fy + fh;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = 1.0f;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = 0.0f;
		s_vom_text_clip.shade = flap->bot_shade;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_old, cell_h, col_dig, 1.0f, true);

		/* 3. Unfolding NEW bottom flap swinging down from hinge */
		s_vom_text_clip.active = false;
		xy[0] = fx;              xy[1] = mid_y;
		xy[2] = fx + fw;         xy[3] = mid_y;
		xy[4] = fx + fw + flare; xy[5] = bot_y;
		xy[6] = fx - flare;      xy[7] = bot_y;
		uv[0] = 0.0f; uv[1] = 0.5f;
		uv[2] = 1.0f; uv[3] = 0.5f;
		uv[4] = 1.0f; uv[5] = 1.0f;
		uv[6] = 0.0f; uv[7] = 1.0f;
		VomDrawTexQuad (VOM_TEX_ODOM_CELL, xy, uv,
			flap->flap_shade, flap->flap_shade, flap->flap_shade, 1.0f);

		s_vom_text_clip.active = true;
		s_vom_text_clip.clip_y0 = mid_y;
		s_vom_text_clip.clip_y1 = fy + fh;
		s_vom_text_clip.hinge_y = mid_y;
		s_vom_text_clip.y_scale = flap->flap_scale;
		s_vom_text_clip.card_cx = cx;
		s_vom_text_clip.flare_k = (fw > 2.0f && half_h > 0.5f) ? (flare / (fw * 0.5f)) / half_h : 0.0f;
		s_vom_text_clip.shade = flap->flap_shade;
		VomFontDrawCentered (VOM_FONT_TITLING, dx, dy, dw, dh, s_new, cell_h, col_dig, 1.0f, true);

		s_vom_text_clip.active = false;
		re.DrawFillRGBAlpha (dx, (int)mid_y, dw, 1, 0.04f, 0.05f, 0.04f, 0.54f);
	}
}

/* Compact 2-digit (or 3-digit if >= 100) hinged Pawn-O-Matic countdown odometer for Active Vote HUD:
   animates ONLY the digit drum(s) that actually change on each second tick! */
static void VomDrawHudCountdownOdometer (int x, int y, int w, int h, int secs, const float *col_dig)
{
	const int odo_flip_dur_ms = 260;
	char digits[6];
	int ndig, i, b = 4, pad_x = 1, gap = 2, inner_w, inner_h, dw, start_x, used_w;
	float cell_h;

	if (secs < 0) secs = 0;
	if (secs > 999) secs = 999;
	if (secs >= 100)
	{
		Com_sprintf (digits, sizeof(digits), "%03d", secs);
		ndig = 3;
	}
	else
	{
		Com_sprintf (digits, sizeof(digits), "%02d", secs);
		ndig = 2;
	}

	if (cl_vote.hud_odo_freeze_ms > 0 && cl_vote.hud_odo_ndig >= 2 && cl_vote.hud_odo_ndig <= 3)
	{
		ndig = cl_vote.hud_odo_ndig;
	}
	else if (cl_vote.hud_odo_ndig != ndig)
	{
		for (i = 0; i < ndig; i++)
		{
			cl_vote.hud_odo_cur[i] = digits[i];
			cl_vote.hud_odo_old[i] = digits[i];
			cl_vote.hud_odo_flip_ms[i] = 0;
		}
		cl_vote.hud_odo_ndig = ndig;
	}
	else
	{
		int now = (cls.realtime > 0) ? cls.realtime : 1;
		for (i = 0; i < ndig; i++)
		{
			if (digits[i] != cl_vote.hud_odo_cur[i])
			{
				cl_vote.hud_odo_old[i] = cl_vote.hud_odo_cur[i];
				cl_vote.hud_odo_cur[i] = digits[i];
				cl_vote.hud_odo_flip_ms[i] = now;
			}
		}
	}

	VomDrawRecessedTrough (x, y, w, h, b);

	inner_w = w - (b + pad_x) * 2;
	inner_h = h - b * 2;
	dw = (inner_w - gap * (ndig - 1)) / ndig;
	if (dw < 10) dw = 10;
	used_w = ndig * dw + gap * (ndig - 1);
	start_x = x + (w - used_w) / 2;
	cell_h = (ndig == 2) ? 18.0f : 15.0f;

	for (i = 0; i < ndig; i++)
	{
		int dx = start_x + i * (dw + gap);
		int dy = y + b;
		kp_vote_flap_t dflap;

		if (cl_vote.hud_odo_freeze_ms > 0 && cl_vote.hud_odo_flip_ms[i] > 0)
		{
			KP_Vote_EvalSplitFlapEx (cl_vote.hud_odo_freeze_ms, 0, odo_flip_dur_ms, &dflap);
		}
		else if (cl_vote.hud_odo_flip_ms[i] > 0)
		{
			int dt_ms = cls.realtime - cl_vote.hud_odo_flip_ms[i];
			if (dt_ms < 0 || dt_ms >= odo_flip_dur_ms)
			{
				cl_vote.hud_odo_flip_ms[i] = 0;
				KP_Vote_EvalSplitFlapEx (-1, 0, odo_flip_dur_ms, &dflap);
			}
			else
			{
				KP_Vote_EvalSplitFlapEx (dt_ms, 0, odo_flip_dur_ms, &dflap);
			}
		}
		else
		{
			KP_Vote_EvalSplitFlapEx (-1, 0, odo_flip_dur_ms, &dflap);
		}

		VomDrawOdometerDigitCell (dx, dy, dw, inner_h,
			cl_vote.hud_odo_old[i], cl_vote.hud_odo_cur[i], cell_h, col_dig, &dflap);
	}
}

/* Textured 3D weathered-iron vertical scrollbar channel with beveled iron caps & slider thumb */
static void VomDrawMachinedScrollbar (const vote_layout_t *L, int total_items)
{
	int x = L->sb_x, y = L->sb_y, w = L->sb_w, h = L->sb_h;
	int ty, th, t, cx = x + w / 2;
	qboolean up_hov = cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, x, L->sb_up_y, w, L->sb_up_h);
	qboolean dn_hov = cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, x, L->sb_dn_y, w, L->sb_dn_h);
	qboolean th_hov;

	VomDrawRecessedTrough (x, y, w, h, 3);

	/* Dark recessed weathered-iron track channel with subtle central slot shadow */
	if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
	{
		const float ts = 1.0f / 140.0f;
		VomDrawTexRect (VOM_TEX_METAL, (float)(x + 3), (float)L->sb_track_y, (float)(w - 6), (float)L->sb_track_h,
			(float)(x + 3) * ts, (float)L->sb_track_y * ts,
			(float)(x + w - 3) * ts, (float)(L->sb_track_y + L->sb_track_h) * ts,
			0.22f, 0.21f, 0.18f, 1.0f);
	}
	else
	{
		re.DrawFillRGBAlpha (x + 3, L->sb_track_y, w - 6, L->sb_track_h, 0.06f, 0.06f, 0.05f, 0.96f);
	}
	/* Subtle recessed central steel track slot */
	re.DrawFillRGBAlpha (cx - 1, L->sb_track_y + 2, 2, L->sb_track_h - 4, 0.02f, 0.02f, 0.015f, 0.55f);
	for (t = L->sb_track_y + 8; t < L->sb_track_y + L->sb_track_h - 6; t += 12)
		re.DrawFillRGBAlpha (cx - 2, t, 4, 1, 0.03f, 0.03f, 0.02f, 0.42f);

	/* Top textured 3D beveled UP arrow iron cap */
	VomDrawTexturedBevelPlate (x + 2, L->sb_up_y, w - 4, L->sb_up_h, 2,
		up_hov ? 1.18f : 0.88f, up_hov ? 1.10f : 0.84f, up_hov ? 0.92f : 0.72f, 1.0f, false);
	{
		int ay = L->sb_up_y + L->sb_up_h / 2 - 2;
		re.DrawFillRGBAlpha (cx,     ay,     1, 1, 0.84f, 0.78f, 0.62f, 0.92f);
		re.DrawFillRGBAlpha (cx - 1, ay + 1, 3, 1, 0.80f, 0.74f, 0.58f, 0.92f);
		re.DrawFillRGBAlpha (cx - 2, ay + 2, 5, 1, 0.74f, 0.68f, 0.52f, 0.90f);
		re.DrawFillRGBAlpha (cx - 3, ay + 3, 7, 1, 0.68f, 0.62f, 0.46f, 0.88f);
	}

	/* Bottom textured 3D beveled DOWN arrow iron cap */
	VomDrawTexturedBevelPlate (x + 2, L->sb_dn_y, w - 4, L->sb_dn_h, 2,
		dn_hov ? 1.18f : 0.88f, dn_hov ? 1.10f : 0.84f, dn_hov ? 0.92f : 0.72f, 1.0f, false);
	{
		int ay = L->sb_dn_y + L->sb_dn_h / 2 - 2;
		re.DrawFillRGBAlpha (cx - 3, ay,     7, 1, 0.78f, 0.72f, 0.56f, 0.90f);
		re.DrawFillRGBAlpha (cx - 2, ay + 1, 5, 1, 0.74f, 0.68f, 0.52f, 0.90f);
		re.DrawFillRGBAlpha (cx - 1, ay + 2, 3, 1, 0.70f, 0.64f, 0.48f, 0.88f);
		re.DrawFillRGBAlpha (cx,     ay + 3, 1, 1, 0.66f, 0.60f, 0.44f, 0.86f);
	}

	/* Proportional textured 3D beveled weathered-iron/bronze slider thumb */
	CL_Vote_GetScrollThumbRect (L, total_items, &ty, &th);
	th_hov = cl_vote.sb_dragging || (cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, x, ty, w, th));
	re.DrawFillRGBAlpha (x + 3, ty + 2, w - 6, th, 0.0f, 0.0f, 0.0f, 0.48f);
	VomDrawTexturedBevelPlate (x + 2, ty, w - 4, th, 2,
		th_hov ? 1.28f : 1.04f, th_hov ? 1.16f : 0.96f, th_hov ? 0.90f : 0.76f, 1.0f, false);
	if (th >= 20)
	{
		int mid = ty + th / 2;
		int k;
		for (k = -1; k <= 1; k++)
		{
			re.DrawFillRGBAlpha (x + 4, mid + k * 4,     w - 8, 1, 0.05f, 0.04f, 0.03f, 0.62f);
			re.DrawFillRGBAlpha (x + 4, mid + k * 4 + 1, w - 8, 1, 0.78f, 0.72f, 0.56f, 0.34f);
		}
	}
}

/* Recessed 3D Pawn-O-Matic bottom hover-preview description strip (ZERO flat wireframe outlines!) */
static void VomDrawDetailStrip (int x, int y, int w, int h,
	const char *title_line, const char *info_line, const char *hint_line)
{
	static const float col_title[3] = { 0.95f, 0.90f, 0.75f };
	static const float col_info[3]  = { 0.80f, 0.85f, 0.76f };
	static const float col_hint[3]  = { 0.84f, 0.88f, 0.78f };
	const int b = 5;
	int ix = x + b, iy = y + b, iw = w - b * 2, ih = h - b * 2;
	int hint_w = 0, hint_h = 18, hint_x = ix + iw - 8, hint_y;
	qboolean has_title = (title_line && title_line[0]);
	qboolean has_info = (info_line && info_line[0]);
	float max_text_w;

	VomDrawRecessedTrough (x, y, w, h, b);

	/* Dark weathered olive-slate iron recessed plate (NO cartoon inner wireframe box!) */
	if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
	{
		VomDrawTexRect (VOM_TEX_METAL, (float)ix, (float)iy, (float)iw, (float)ih,
			0.15f, 0.35f, 0.15f + (float)iw / 140.0f, 0.35f + (float)ih / 140.0f,
			0.30f, 0.33f, 0.29f, 1.0f);
		VoteDrawVertGradRect (ix, iy, iw, ih,
			0.02f, 0.02f, 0.015f, 0.26f,
			0.02f, 0.02f, 0.015f, 0.04f);
	}
	else
	{
		re.DrawFillRGBAlpha (ix, iy, iw, ih, 0.10f, 0.12f, 0.10f, 0.98f);
	}

	/* Vertically centered right-side recessed iron hint stamp */
	if (hint_line && hint_line[0])
	{
		hint_w = (int)(VomFontMeasure (VOM_FONT_UI, hint_line, 12.0f) + 16.0f);
		if (hint_w > iw / 2)
			hint_w = iw / 2;
		hint_x = ix + iw - 7 - hint_w;
		hint_y = iy + (ih - hint_h) / 2;
		VomDrawTexturedBevelPlate (hint_x, hint_y, hint_w, hint_h, 2,
			0.44f, 0.46f, 0.40f, 0.96f, true);
		VomFontDrawCentered (VOM_FONT_UI, hint_x, hint_y, hint_w, hint_h, hint_line, 12.0f, col_hint, 1.0f, true);
	}

	/* Vertically centered 1- or 2-line description text */
	max_text_w = (float)((hint_w > 0 ? (hint_x - 10) : (ix + iw - 10)) - (ix + 10));
	if (max_text_w < 20.0f)
		max_text_w = 20.0f;

	if (has_title && has_info)
	{
		float mid_y = (float)iy + (float)ih * 0.5f;
		VomFontDraw (VOM_FONT_UI, (float)(ix + 10), mid_y - 6.8f, title_line, 14.2f, col_title, 1.0f, true, max_text_w);
		VomFontDraw (VOM_FONT_UI, (float)(ix + 10), mid_y + 6.8f, info_line,  12.8f, col_info,  1.0f, true, max_text_w);
	}
	else if (has_title)
	{
		float mid_y = (float)iy + (float)ih * 0.5f;
		VomFontDraw (VOM_FONT_UI, (float)(ix + 10), mid_y, title_line, 14.2f, col_title, 1.0f, true, max_text_w);
	}
	else if (has_info)
	{
		float mid_y = (float)iy + (float)ih * 0.5f;
		VomFontDraw (VOM_FONT_UI, (float)(ix + 10), mid_y, info_line, 13.2f, col_info, 1.0f, true, max_text_w);
	}
}

/* Glowing crimson-red script neon subtitle ('<KEY> OR ESC TO CLOSE') with subtle feathered dark outer glow */
static void VomDrawNeonSubtitle (float cx, float y, float cell_h, const char *text)
{
	int len, i;
	float scale, total_w = 0.0f, cur_x;

	if (!text || !text[0])
		return;
	len = (int)strlen (text);

	if (!s_vom_tex[VOM_TEX_NEON_FONT] || !re.DrawImageQuad)
	{
		static const float col_glow[3] = { 0.96f, 0.14f, 0.10f };
		static const float col_core[3] = { 1.00f, 0.78f, 0.72f };
		int tw = VomMeasureText (text, 0.62f);
		int tx = (int)(cx - tw * 0.5f);
		int ty = (int)y;
		VomDrawTextRaw (tx - 1, ty, text, 0.62f, col_glow, false, 0);
		VomDrawTextRaw (tx + 1, ty, text, 0.62f, col_glow, false, 0);
		VomDrawTextRaw (tx, ty - 1, text, 0.62f, col_glow, false, 0);
		VomDrawTextRaw (tx, ty + 1, text, 0.62f, col_glow, false, 0);
		VomDrawTextRaw (tx, ty, text, 0.62f, col_core, false, 0);
		return;
	}

	scale = cell_h / (float)VOM_NEON_FONT_CELL;
	for (i = 0; i < len; i++)
	{
		int c = toupper ((unsigned char)text[i]);
		int idx = (c >= 32 && c < 96) ? (c - 32) : 0;
		total_w += (float)vom_neon_font_adv[idx] * scale;
	}

	/* Subtle feathered dark noir radial outer glow behind crimson subtitle */
	if (s_vom_tex[VOM_TEX_SOFT_GLOW])
	{
		float gw = total_w + cell_h * 2.6f;
		float gh = cell_h * 2.3f;
		VomDrawTexRect (VOM_TEX_SOFT_GLOW, cx - gw * 0.5f, y + cell_h * 0.5f - gh * 0.5f, gw, gh,
			0.0f, 0.0f, 1.0f, 1.0f, 0.02f, 0.015f, 0.012f, 0.50f);
	}

	cur_x = cx - total_w * 0.5f;
	for (i = 0; i < len; i++)
	{
		int c = toupper ((unsigned char)text[i]);
		int idx = (c >= 32 && c < 96) ? (c - 32) : 0;
		float adv = (float)vom_neon_font_adv[idx] * scale;
		if (idx > 0)
		{
			int col = idx % VOM_NEON_FONT_COLS;
			int row = idx / VOM_NEON_FONT_COLS;
			float du = 1.0f / (float)VOM_NEON_FONT_COLS;
			float dv = 1.0f / (float)VOM_NEON_FONT_ROWS;
			float u0 = (float)col * du;
			float v0 = (float)row * dv;
			float gx = cur_x - (cell_h - adv) * 0.5f;
			VomDrawTexRect (VOM_TEX_NEON_FONT, gx, y, cell_h, cell_h,
				u0, v0, u0 + du, v0 + dv, 1.0f, 1.0f, 1.0f, 1.0f);
		}
		cur_x += adv;
	}
}

/* Overhead curved matte-black arch rail + vertical riser stems bolted to BOTH cabinets + neon sign */
static void VomDrawNeonSignAndStems (const vote_layout_t *L)
{
	char sub_buf[48];
	char klbl[16];
	int mk = CL_Vote_GetKey (CL_VKEY_MENU);
	int sx[2];
	int k;

	sx[0] = L->stem_lx;
	sx[1] = L->stem_rx;

	/* Cylindrical dark wrought-iron riser stems bolted cleanly onto both cabinet roofs */
	for (k = 0; k < 2; k++)
	{
		int px = sx[k];
		int y0 = L->stem_y0;
		int y1 = L->stem_y1;
		int sh = y1 - y0;
		if (sh > 0)
		{
			re.DrawFillRGBAlpha (px + 2, y0, 2, sh, 0.0f, 0.0f, 0.0f, 0.34f);
			re.DrawFillRGBAlpha (px - 2, y0, 5, sh, 0.07f, 0.065f, 0.06f, 0.96f);
			re.DrawFillRGBAlpha (px - 1, y0, 3, sh, 0.14f, 0.13f, 0.115f, 0.96f);
			re.DrawFillRGBAlpha (px - 1, y0, 1, sh, 0.25f, 0.23f, 0.20f, 0.72f);
		}
		/* Forged dark iron base flange bolted onto cabinet roof (soft 3D bevel, no crisp line!) */
		re.DrawFillRGBAlpha (px - 6, y1 - 2, 13, 4, 0.0f, 0.0f, 0.0f, 0.36f);
		VomDrawTexturedBevelPlate (px - 6, y1 - 4, 12, 4, 1, 0.42f, 0.40f, 0.36f, 1.0f, false);
	}

	/* Curved matte-black arch rail + subtle dark outer glow + arched amber 'Vote-O-Matic' neon sign */
	if (s_vom_tex[VOM_TEX_NEON_SIGN] && re.DrawImageQuad)
	{
		VomDrawTexRect (VOM_TEX_NEON_SIGN,
			(float)L->sign_x, (float)L->sign_y, (float)L->sign_w, (float)L->sign_h,
			0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
	}
	else
	{
		static const float col_amber[3] = { 1.00f, 0.78f, 0.34f };
		VomFontDrawCentered (VOM_FONT_TITLING, L->sign_x, L->sign_y + 20, L->sign_w, 28,
			"VOTE-O-MATIC", 26.0f, col_amber, 1.0f, true);
	}

	/* Glowing crimson-red '<KEY> OR ESC TO CLOSE' directly underneath */
	klbl[0] = 0;
	if (mk > 0)
		CL_VoteKey_FormatHudLabel (Key_KeynumToString (mk), klbl, (int)sizeof(klbl));
	if (klbl[0])
		Com_sprintf (sub_buf, sizeof(sub_buf), "%s OR ESC TO CLOSE", klbl);
	else
		Com_sprintf (sub_buf, sizeof(sub_buf), "ESC TO CLOSE");

	VomDrawNeonSubtitle ((float)(L->sign_x + L->sign_w / 2), (float)L->sub_y, (float)L->sub_h, sub_buf);
}

/* Inline recessed weathered-iron value stamp on right side of a split-flap card */
static void VomDrawValueBadge (int rx_right, int ry, int rh, const char *val, const float *col,
	qboolean lit_border, float alpha)
{
	int bw, bh, bx, by;
	if (alpha <= 0.01f)
		return;
	bw = (int)(VomFontMeasure (VOM_FONT_UI, val, 13.0f) + 14.0f);
	bh = rh - 14;
	if (bw < 36) bw = 36;
	if (bh < 14) bh = 14;
	bx = rx_right - bw;
	by = ry + (rh - bh) / 2;

	if (lit_border)
	{
		VomDrawTexturedBevelPlate (bx, by, bw, bh, 2,
			0.74f, 0.64f, 0.44f, 0.96f * alpha, true);
	}
	else
	{
		VomDrawTexturedBevelPlate (bx, by, bw, bh, 2,
			0.38f, 0.42f, 0.36f, 0.94f * alpha, true);
	}
	VomFontDrawCentered (VOM_FONT_UI, bx, by, bw, bh, val, 13.0f, col, alpha, true);
}

/* Inline compact textured 3D weathered-iron switch (BOT MODE, BOT SKILL, MORE/FEWER, SERVER CHOICES) */
static void VomDrawInlineSwitch (int bx, int by, int bw, int bh, const char *lbl,
	qboolean is_cur, qboolean is_hov, float alpha)
{
	static const float col_gold[3]  = { 0.99f, 0.89f, 0.58f };
	static const float col_white[3] = { 0.95f, 0.96f, 0.90f };
	static const float col_muted[3] = { 0.74f, 0.80f, 0.72f };
	float cell_h = 12.8f;

	if (alpha <= 0.01f)
		return;
	if (VomFontMeasure (VOM_FONT_UI, lbl, cell_h) > (float)(bw - 6))
		cell_h = 11.2f;

	if (is_cur)
	{
		VomDrawTexturedBevelPlate (bx, by, bw, bh, 2,
			1.24f, 0.96f, 0.52f, 0.98f * alpha, false);
	}
	else if (is_hov)
	{
		VomDrawTexturedBevelPlate (bx, by, bw, bh, 2,
			0.92f, 0.84f, 0.64f, 0.96f * alpha, false);
	}
	else
	{
		VomDrawTexturedBevelPlate (bx, by, bw, bh, 2,
			0.38f, 0.43f, 0.36f, 0.94f * alpha, true);
	}
	VomFontDrawCentered (VOM_FONT_UI, bx, by, bw, bh, lbl, cell_h,
		is_cur ? col_gold : (is_hov ? col_white : col_muted), alpha, true);
}

static void VoteDrawCursor (int cx, int cy)
{
	int i;
	for (i = 0; i < 10; i++)
	{
		int w = (i < 7) ? (i + 1) : (10 - i);
		re.DrawFillRGBAlpha (cx - 1, cy + i - 1, w + 2, 3, 0.0f, 0.0f, 0.0f, 0.92f);
	}
	for (i = 0; i < 9; i++)
	{
		int w = (i < 6) ? (i + 1) : (9 - i);
		re.DrawFillRGBAlpha (cx, cy + i, w, 1, 0.95f, 0.91f, 0.82f, 1.0f);
	}
}

void CL_Vote_DrawMenu (void)
{
	static const float col_ivory[3]  = { 0.95f, 0.96f, 0.90f };
	static const float col_sage[3]   = { 0.82f, 0.87f, 0.80f };
	static const float col_gold[3]   = { 0.99f, 0.89f, 0.62f };
	static const float col_amber[3]  = { 0.92f, 0.78f, 0.46f };
	static const float col_muted[3]  = { 0.68f, 0.74f, 0.66f };
	static const float col_dim[3]    = { 0.48f, 0.52f, 0.46f };
	static const float col_green[3]  = { 0.56f, 0.90f, 0.52f };
	static const float col_red[3]    = { 0.96f, 0.38f, 0.30f };
	static const float tint_yes[3]   = { 0.76f, 1.06f, 0.76f };
	static const float tint_no[3]    = { 1.12f, 0.66f, 0.62f };
	static const float tint_abs[3]   = { 1.06f, 0.92f, 0.70f };

	vote_layout_t L;
	float con_s;
	int i, active_cat, flip_elapsed, left_flip_elapsed;
	const char *tab_title = "CHANGE MAP";
	const char *odo_label = "MAPS";
	int odo_count = 0;
	char det_title[160], det_info[192], det_hint[48];

	if (!cl_vote.menu_open || cls.state != ca_active)
		return;

	/* Safety guard: release scrollbar drag immediately if primary mouse button is no longer held */
	if (cl_vote.sb_dragging && !IN_IsPrimaryMouseDown ())
		cl_vote.sb_dragging = false;

	CL_Vote_TickLegacyMapList ();
	CL_Vote_TickBotList ();
	CL_Vote_EnsureTextures ();
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	con_s = CL_Vote_MenuScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (con_s);

	if (cl_vote.screen == VMENU_REMOVEBOT && CL_Vote_HashActiveBots () != cl_vote.rem_bot_hash)
		CL_Vote_RebuildActiveBots ();

	CL_Vote_GetLayout (&L);
	CL_Vote_GetHeaderInfo (&tab_title, &odo_label, &odo_count);
	if (cl_vote.flip_freeze_ms == 0)
	{
		if (cl_vote.odo_count_valid && odo_count != cl_vote.last_odo_count)
			CL_Vote_PlayPawnSfx (VOM_SFX_COUNTER);
		cl_vote.last_odo_count = odo_count;
		cl_vote.odo_count_valid = true;
	}

	det_title[0] = 0;
	det_info[0] = 0;
	det_hint[0] = 0;

	if (cl_vote.flip_freeze_ms > 0)
	{
		flip_elapsed = cl_vote.flip_freeze_ms;
		left_flip_elapsed = -1;
	}
	else
	{
		flip_elapsed = (cl_vote.flip_start_ms > 0) ? (cls.realtime - cl_vote.flip_start_ms) : -1;
		if (flip_elapsed > KP_VOTE_FLAP_DURATION_MS + KP_VOTE_FLAP_STAGGER_MS * VOM_MAX_VIS_ROWS)
		{
			cl_vote.flip_start_ms = 0;
			flip_elapsed = -1;
		}
		left_flip_elapsed = (cl_vote.left_flip_start_ms > 0) ? (cls.realtime - cl_vote.left_flip_start_ms) : -1;
		if (left_flip_elapsed > KP_VOTE_FLAP_DURATION_MS + KP_VOTE_FLAP_STAGGER_MS * VOM_LEFT_TOTAL_ROWS)
		{
			cl_vote.left_flip_start_ms = 0;
			left_flip_elapsed = -1;
		}
	}

	/* Subtle full-screen noir vignette dim */
	re.DrawFillRGBAlpha (0, 0, L.vw, L.vh, 0.0f, 0.0f, 0.0f, 0.36f);

	/* =========================================================================
	   1. LEFT CATEGORIES CABINET (Solid cast-iron Pawn-O-Matic slab, NO wireframe grooves!)
	   ========================================================================= */
	VomDrawMetalCabinet (L.lx, L.ly, L.lw, L.lh, 0.0f, 0.0f);

	/* Heavy forged corroded iron corner bolts (matching real Pawn-O-Matic panel placement!) */
	VomDrawRivet (L.lx + 11, L.ly + 9, 15);
	VomDrawRivet (L.lx + L.lw - 11, L.ly + 9, 15);
	VomDrawRivet (L.lx + 11, L.ly + L.lh - 9, 15);
	VomDrawRivet (L.lx + L.lw - 11, L.ly + L.lh - 9, 15);

	active_cat = KP_Vote_LeftCategoryForScreen ((int)cl_vote.screen);
	{
		qboolean left_any_moving = false;
		for (i = 0; i < VOM_LEFT_TOTAL_ROWS; i++)
		{
			qboolean is_active = (i < VOM_LEFT_CAT_COUNT && i == active_cat);
			qboolean is_hov = (cl_vote.left_hover == i);
			qboolean lit = is_active || is_hov;
			int ry = L.l_row_y[i];
			kp_vote_flap_t lflap;

			KP_Vote_EvalSplitFlap (left_flip_elapsed, i, &lflap);
			if (lflap.phase == KP_VOTE_FLAP_FOLD_TOP || lflap.phase == KP_VOTE_FLAP_UNFOLD_BOT)
				left_any_moving = true;
			VomDrawRubySocket (L.l_ruby_x, ry + (L.l_row_h - L.l_ruby_sz) / 2, L.l_ruby_sz, lit);
			VomDrawCenteredTextCard (L.l_card_x, ry, L.l_card_w, L.l_row_h, lit, &lflap,
				VOM_FONT_TITLING, s_vom_left_labels[i], 15.8f,
				is_active ? col_ivory : (is_hov ? col_gold : col_sage));
		}
		if (left_any_moving && cl_vote.flip_freeze_ms == 0)
			CL_Vote_PlayPawnSfx (VOM_SFX_COUNTER);
	}

	/* =========================================================================
	   2. RIGHT CONTENT CABINET (Solid cast weathered-iron slab, NO wireframe grooves!)
	   ========================================================================= */
	VomDrawMetalCabinet (L.rx, L.ry, L.rw, L.rh, 0.37f, 0.19f);

	/* Heavy forged corroded iron corner & header-frame bolts (authentic Pawn-O-Matic layout) */
	VomDrawRivet (L.rx + 12, L.ry + 10, 15);
	VomDrawRivet (L.rx + L.rw - 12, L.ry + 10, 15);
	VomDrawRivet (L.rx + 12, L.ry + L.r_hdr_h - 6, 13);
	VomDrawRivet (L.rx + L.rw - 12, L.ry + L.r_hdr_h - 6, 13);
	VomDrawRivet (L.rx + 12, L.ry + L.rh - 10, 15);
	VomDrawRivet (L.rx + L.rw - 12, L.ry + L.rh - 10, 15);

	/* Context odometer engraved label ONLY (NO 'SELECTION' label; right-edge clamped clear of top-right bolt!) */
	VomDrawEngravedText (L.r_odo_x + L.r_odo_w / 2, L.ry + 10, odo_label, 14.5f, true, L.rx + L.rw - 26);

	/* Recessed sage split-flap header title slot + 3- or 4-digit hinged odometer */
	VomDrawCenteredTextCard (L.r_sel_x, L.r_sel_y, L.r_sel_w, L.r_sel_h, false, NULL,
		VOM_FONT_TITLING, tab_title, 18.5f, col_ivory);
	VomDrawOdometer (L.r_odo_x, L.r_odo_y, L.r_odo_w, L.r_odo_h, odo_count);

	/* Optional compact Active Vote strip (ONLY when a vote is running or voting disabled!) */
	if (!cl_vote.server_allow_vote)
	{
		VomDrawRecessedTrough (L.rx + 14, L.act_y + 2, L.rw - 28, L.act_h - 4, 3);
		re.DrawFillRGBAlpha (L.rx + 17, L.act_y + 5, L.rw - 34, L.act_h - 10, 0.24f, 0.08f, 0.06f, 0.95f);
		VomFontDrawCentered (VOM_FONT_TITLING, L.rx + 17, L.act_y + 5, L.rw - 34, L.act_h - 10,
			"VOTING IS DISABLED ON THIS SERVER", 13.5f, col_gold, 1.0f, true);
	}
	else if (cl_vote.status == KP_VSTAT_ACTIVE)
	{
		int rem_ms = cl_vote.msec_left - (cls.realtime - cl_vote.update_realtime);
		int rem_secs = KP_Vote_RemainingSeconds (cl_vote.msec_left, cls.realtime - cl_vote.update_realtime);
		char info_r[64], yes_lbl[28], no_lbl[28], abs_lbl[28];
		float rw_info, frac = 0.0f;
		int ax = L.rx + 12, ay = L.act_y + 2, aw = L.rw - 24, ah = L.act_h - 3;
		qboolean y_hov = cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_yes_x, L.act_yes_y, L.act_yes_w, L.act_yes_h);
		qboolean n_hov = cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_no_x, L.act_no_y, L.act_no_w, L.act_no_h);
		qboolean a_hov = cl_vote.cursor_valid && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.act_abs_x, L.act_abs_y, L.act_abs_w, L.act_abs_h);

		if (rem_ms < 0) rem_ms = 0;
		if (cl_vote.total_msec > 0)
		{
			frac = (float)rem_ms / (float)cl_vote.total_msec;
			if (frac < 0.0f) frac = 0.0f;
			if (frac > 1.0f) frac = 1.0f;
		}

		VomDrawRecessedTrough (ax, ay, aw, ah, 3);
		if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_METAL, (float)(ax + 3), (float)(ay + 3), (float)(aw - 6), (float)(ah - 6),
				0.10f, 0.25f, 0.10f + (float)(aw - 6) / 140.0f, 0.25f + (float)(ah - 6) / 140.0f,
				0.28f, 0.31f, 0.27f, 1.0f);
			VoteDrawVertGradRect (ax + 3, ay + 3, aw - 6, ah - 6,
				0.02f, 0.02f, 0.015f, 0.28f,
				0.02f, 0.02f, 0.015f, 0.04f);
		}
		else
		{
			re.DrawFillRGBAlpha (ax + 3, ay + 3, aw - 6, ah - 6, 0.10f, 0.11f, 0.095f, 0.96f);
		}

		/* Subtle recessed countdown bar along top inner edge of active strip */
		if (cl_vote.total_msec > 0)
		{
			int bx = ax + 5, by = ay + 4, bw = aw - 10;
			int fw = (int)((float)bw * frac);
			re.DrawFillRGBAlpha (bx, by, bw, 2, 0.03f, 0.03f, 0.025f, 0.82f);
			if (fw > 0)
			{
				if (rem_secs <= 5)
					re.DrawFillRGBAlpha (bx, by, fw, 2, 0.94f, 0.30f, 0.22f, 0.95f);
				else
					re.DrawFillRGBAlpha (bx, by, fw, 2, 0.92f, 0.72f, 0.30f, 0.92f);
			}
		}

		Com_sprintf (info_r, sizeof(info_r), "YES:%d  NO:%d  NEED:%d  (%ds)",
			cl_vote.yes_count, cl_vote.no_count, cl_vote.needed, rem_secs);
		rw_info = VomFontMeasure (VOM_FONT_UI, info_r, 12.6f);
		VomFontDraw (VOM_FONT_UI, (float)(L.rx + L.rw - 19) - rw_info, (float)(L.act_y + 13),
			info_r, 12.6f, rem_secs <= 5 ? col_red : col_gold, 1.0f, true, 0.0f);
		VomFontDraw (VOM_FONT_UI, (float)(L.rx + 19), (float)(L.act_y + 13),
			va ("ACTIVE VOTE: %s", cl_vote.desc), 13.0f, col_ivory, 1.0f, true, (float)(L.rw - 54) - rw_info);

		CL_Vote_FormatSlotHudButton (CL_VKEY_YES, "YES", yes_lbl, sizeof(yes_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_NO, "NO", no_lbl, sizeof(no_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_ABSTAIN, "ABSTAIN", abs_lbl, sizeof(abs_lbl));

		VomDrawRaisedButton (L.act_yes_x, L.act_yes_y, L.act_yes_w, L.act_yes_h,
			y_hov || cl_vote.my_vote == KP_VOTE_YES, tint_yes, yes_lbl, 13.0f);
		VomDrawRaisedButton (L.act_no_x, L.act_no_y, L.act_no_w, L.act_no_h,
			n_hov || cl_vote.my_vote == KP_VOTE_NO, tint_no, no_lbl, 13.0f);
		VomDrawRaisedButton (L.act_abs_x, L.act_abs_y, L.act_abs_w, L.act_abs_h,
			a_hov || cl_vote.my_vote == KP_VOTE_ABSTAIN, tint_abs, abs_lbl, 13.0f);
	}

	/* Optional Filter Bar + Standalone Raised SORT / REFRESH / BACK Button */
	if (L.has_filter)
	{
		qboolean blink = ((cls.realtime / 450) & 1) != 0;
		qboolean top_focused = !cl_vote.num_edit_active;
		const char *flbl = (cl_vote.screen == VMENU_SETTINGS) ? "SET:" : "FILTER:";
		const char *fhint = (cl_vote.screen == VMENU_MAP) ? "Type BSP name or map title..."
			: (cl_vote.screen == VMENU_SERVER) ? "Type server name, map, mode, or IP..."
			: (cl_vote.screen == VMENU_ADDBOT) ? "Type bot name or slug..."
			: (cl_vote.screen == VMENU_REMOVEBOT) ? "Type active bot name..."
			: "Filter settings or type '<cvar> <value>'...";
		float fx_text, right_edge, fcy = (float)L.filter_y + (float)L.filter_h * 0.5f;
		char cv[64], val[64];
		qboolean has_pair = false, pair_safe = false;
		int call_w = 56, call_x = L.clear_x - call_w - 4;

		if (cl_vote.screen == VMENU_SETTINGS)
		{
			has_pair = CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val));
			pair_safe = has_pair && (KP_Vote_IsSafeServerCvar (cv, val) != 0);
		}

		/* Deep mitered recessed dark filter input box (textured recessed iron, zero flat outlines!) */
		VomDrawRecessedTrough (L.filter_x, L.filter_y, L.filter_w, L.filter_h, 4);
		if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_METAL, (float)(L.filter_x + 4), (float)(L.filter_y + 4),
				(float)(L.filter_w - 8), (float)(L.filter_h - 8),
				0.2f, 0.2f, 0.2f + (float)(L.filter_w - 8) / 140.0f, 0.2f + (float)(L.filter_h - 8) / 140.0f,
				0.22f, 0.25f, 0.21f, 1.0f);
		}
		else
		{
			re.DrawFillRGBAlpha (L.filter_x + 4, L.filter_y + 4, L.filter_w - 8, L.filter_h - 8,
				0.070f, 0.085f, 0.070f, 0.98f);
		}
		VomFontDraw (VOM_FONT_UI, (float)(L.filter_x + 9), fcy, flbl, 13.5f, col_sage, 1.0f, true, 0.0f);

		fx_text = (float)(L.filter_x + 12) + VomFontMeasure (VOM_FONT_UI, flbl, 13.5f);
		right_edge = (float)((cl_vote.filter_len > 0)
			? (has_pair ? call_x - 4 : L.clear_x - 4)
			: (L.filter_x + L.filter_w - 8));

		if (cl_vote.filter_len > 0)
		{
			char shown[80];
			Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, (top_focused && blink) ? "_" : "");
			VomFontDraw (VOM_FONT_UI, fx_text, fcy, shown, 14.0f, col_ivory, 1.0f, true, right_edge - fx_text);

			if (has_pair)
			{
				re.DrawFillRGBAlpha (call_x, L.clear_y, call_w, L.clear_h,
					pair_safe ? 0.14f : 0.34f, pair_safe ? 0.30f : 0.11f, pair_safe ? 0.14f : 0.10f, 0.95f);
				VomFontDrawCentered (VOM_FONT_UI, call_x, L.clear_y, call_w, L.clear_h,
					pair_safe ? "VOTE" : "BLOCKED", 12.0f, pair_safe ? col_green : col_red, 1.0f, true);
			}
			re.DrawFillRGBAlpha (L.clear_x, L.clear_y, L.clear_w, L.clear_h, 0.28f, 0.12f, 0.10f, 0.95f);
			VomFontDrawCentered (VOM_FONT_UI, L.clear_x, L.clear_y, L.clear_w, L.clear_h, "CLR", 12.0f, col_ivory, 1.0f, true);
		}
		else
		{
			char ph[96];
			Com_sprintf (ph, sizeof(ph), "%s %s", (top_focused && blink) ? "_" : " ", fhint);
			VomFontDraw (VOM_FONT_UI, fx_text, fcy, ph, 13.0f, col_muted, 0.95f, false, right_edge - fx_text);
		}

		/* Standalone raised beveled clickable metal/brass button (NO chevron!) */
		if (L.has_action_btn)
		{
			qboolean act_hov = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.action_x, L.action_y, L.action_w, L.action_h);
			if (cl_vote.screen == VMENU_MAP)
			{
				char sbuf[32], up[16];
				const char *sl = KP_Vote_MapSortLabel (cl_vote.map_sort_mode);
				int k;
				for (k = 0; sl[k] && k < (int)sizeof(up) - 1; k++)
					up[k] = (char)toupper ((unsigned char)sl[k]);
				up[k] = 0;
				Com_sprintf (sbuf, sizeof(sbuf), "SORT: %s", up);
				VomDrawRaisedButton (L.action_x, L.action_y, L.action_w, L.action_h, act_hov, NULL, sbuf, 14.2f);
			}
			else if (cl_vote.screen == VMENU_SERVER)
			{
				VomDrawRaisedButton (L.action_x, L.action_y, L.action_w, L.action_h, act_hov, NULL, "REFRESH", 14.2f);
			}
			else if (cl_vote.screen == VMENU_ADDBOT || cl_vote.screen == VMENU_REMOVEBOT)
			{
				VomDrawRaisedButton (L.action_x, L.action_y, L.action_w, L.action_h, act_hov, NULL, "< BOTS", 14.2f);
			}
		}
	}

	/* =========================================================================
	   3. RIGHT CONTENT BODY PER ACTIVE SCREEN (2-Flap Split-Text Reveal!)
	   ========================================================================= */
	if (cl_vote.screen == VMENU_MAP)
	{
		if (cl_vote.filtered_count <= 0)
		{
			const char *emsg = (cl_vote.map_count == 0 && !cl_vote.maps_ready && (cl_vote.server_kpx || cl_vote.legacy_ml_state != 0))
				? "LOADING SERVER MAP LIST..." : "NO MAPS MATCH YOUR FILTER";
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, emsg, 15.0f, col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "CHANGE MAP", sizeof(det_title));
			VoteCopyStr (det_info, emsg, sizeof(det_info));
		}
		else
		{
			int col_bsp_x = L.card_x + 17;
			int col_title_x = L.card_x + (L.card_w * 36) / 100;
			int col_tag_right = L.card_x + L.card_w - 16;
			int tag_w = 48;
			float max_bsp_px = (float)(col_title_x - col_bsp_x - 8);
			float max_title_px = (float)((col_tag_right - tag_w - 6) - col_title_x);
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				if (idx >= cl_vote.filtered_count)
					break;
				row_keys[vis_cnt++] = VomHashRowKey (0x1001u, cl_vote.maps[cl_vote.filtered_idx[idx]].bsp);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				const kp_vote_map_t *m = &cl_vote.maps[cl_vote.filtered_idx[idx]];
				qboolean selected = (idx == cl_vote.sel);
				vom_card_pass_t cp;
				int pass;
				char tag_buf[20];
				float tw_tag, cy = (float)ry + (float)L.row_h * 0.5f;

				tag_buf[0] = 0;
				if (cl_vote.map_sort_mode == KP_MAPSORT_POPULAR && m->plays > 0)
				{
					Com_sprintf (tag_buf, sizeof(tag_buf), "%dx", m->plays);
				}
				else if (m->mtime > 950000000u)
				{
					char full_d[16];
					KP_Vote_FormatMapDate (m->mtime, full_d, sizeof(full_d));
					if (strlen (full_d) >= 7)
					{
						memcpy (tag_buf, full_d, 7); /* YYYY-MM */
						tag_buf[7] = 0;
					}
				}
				else
				{
					VoteCopyStr (tag_buf, "STOCK", sizeof(tag_buf));
				}
				tw_tag = VomFontMeasure (VOM_FONT_UI, tag_buf, 12.5f);

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					VomFontDraw (VOM_FONT_UI, (float)col_bsp_x, cy, m->bsp, 13.2f,
						selected ? col_gold : col_ivory, 1.0f, true, max_bsp_px);
					VomFontDraw (VOM_FONT_TITLING, (float)col_title_x, cy, m->title[0] ? m->title : "(untitled)",
						12.0f, selected ? col_ivory : col_sage, 1.0f, true, max_title_px);
					VomFontDraw (VOM_FONT_UI, (float)col_tag_right - tw_tag, cy, tag_buf, 12.5f,
						selected ? col_gold : col_muted, 1.0f, true, (float)tag_w);
				}

				if (selected)
				{
					char dstr[16], modes[48];
					KP_Vote_FormatMapDate (m->mtime, dstr, sizeof(dstr));
					modes[0] = 0;
					if (m->flags & KP_MAPFLAG_BAGMAN) VoteCopyStr (modes, "Bagman", sizeof(modes));
					if (m->flags & KP_MAPFLAG_CRASH)
					{
						if (modes[0]) strncat (modes, " / ", sizeof(modes) - strlen (modes) - 1);
						strncat (modes, "Crash", sizeof(modes) - strlen (modes) - 1);
					}
					if (m->flags & KP_MAPFLAG_DM)
					{
						if (modes[0]) strncat (modes, " / ", sizeof(modes) - strlen (modes) - 1);
						strncat (modes, "DM", sizeof(modes) - strlen (modes) - 1);
					}
					if (!modes[0]) VoteCopyStr (modes, "Multiplayer", sizeof(modes));

					Com_sprintf (det_title, sizeof(det_title), "%s  -  %s.bsp",
						m->title[0] ? m->title : m->bsp, m->bsp);
					Com_sprintf (det_info, sizeof(det_info), "Updated: %s   |   Plays: %d   |   Mode: %s",
						dstr[0] ? dstr : "Stock / Classic", m->plays, modes);
					VoteCopyStr (det_hint, "CLICK / ENTER: VOTE", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.filtered_count);
	}
	else if (cl_vote.screen == VMENU_SERVER)
	{
		qboolean refreshing = (Sys_Milliseconds () < vote_server_refresh_until_ms);
		if (cl_vote.server_kpx && !cl_vote.server_allow_vote_server)
		{
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, "SERVER-MOVE VOTING DISABLED BY ADMIN", 14.5f, col_amber);
			VoteCopyStr (det_title, "MOVE SERVER - DISABLED", sizeof(det_title));
			VoteCopyStr (det_info, "Server administrator set sv_allow_vote_server 0.", sizeof(det_info));
		}
		else if (cl_vote.srv_filtered_count <= 0)
		{
			const char *emsg = refreshing ? "QUERYING PUBLIC KINGPIN SERVERS..."
				: (vote_server_count == 0 ? "NO PUBLIC SERVERS RESPONDED - CLICK REFRESH" : "NO SERVERS MATCH YOUR FILTER");
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, emsg, 14.0f, col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "MOVE SERVER", sizeof(det_title));
			VoteCopyStr (det_info, emsg, sizeof(det_info));
		}
		else
		{
			int col_name_x = L.card_x + 17;
			int col_ping_x = L.card_x + L.card_w - 46;
			int col_plr_x = col_ping_x - 44;
			int col_map_x = col_plr_x - 86;
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				if (idx >= cl_vote.srv_filtered_count)
					break;
				row_keys[vis_cnt++] = VomHashRowKey (0x2002u, vote_servers[cl_vote.srv_filtered_idx[idx]].info.addr);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				const vote_server_entry_t *e = &vote_servers[cl_vote.srv_filtered_idx[idx]];
				qboolean selected = (idx == cl_vote.sel);
				qboolean is_here = CL_Vote_IsCurrentServer (&e->adr);
				char name_buf[96], plr_buf[16], ping_buf[16];
				vom_card_pass_t cp;
				int pass;
				float cy = (float)ry + (float)L.row_h * 0.5f;

				if (is_here)
					Com_sprintf (name_buf, sizeof(name_buf), "[HERE] %s", e->info.name);
				else
					VoteCopyStr (name_buf, e->info.name, sizeof(name_buf));
				if (e->info.players >= 0 && e->info.maxplayers > 0)
					Com_sprintf (plr_buf, sizeof(plr_buf), "%2d/%-2d", e->info.players, e->info.maxplayers);
				else
					Com_sprintf (plr_buf, sizeof(plr_buf), "--");
				if (e->info.ping >= 0)
					Com_sprintf (ping_buf, sizeof(ping_buf), "%dms", e->info.ping > 999 ? 999 : e->info.ping);
				else
					Com_sprintf (ping_buf, sizeof(ping_buf), "--");

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					VomFontDraw (VOM_FONT_UI, (float)col_name_x, cy, name_buf, 13.8f,
						is_here ? col_dim : (selected ? col_gold : col_ivory), 1.0f, true, (float)(col_map_x - col_name_x - 8));
					VomFontDraw (VOM_FONT_UI, (float)col_map_x, cy, e->info.map[0] ? e->info.map : "-", 13.0f,
						is_here ? col_dim : col_sage, 1.0f, true, (float)(col_plr_x - col_map_x - 6));
					VomFontDraw (VOM_FONT_UI, (float)col_plr_x, cy, plr_buf, 13.0f,
						is_here ? col_dim : (e->info.players > 0 ? col_green : col_muted), 1.0f, true, 40.0f);
					VomFontDraw (VOM_FONT_UI, (float)col_ping_x, cy, ping_buf, 13.0f,
						is_here ? col_dim : (e->info.ping >= 0 && e->info.ping < 80 ? col_amber : col_muted), 1.0f, true, 34.0f);
				}

				if (selected)
				{
					Com_sprintf (det_title, sizeof(det_title), "%s  -  %s", e->info.name, e->info.addr);
					Com_sprintf (det_info, sizeof(det_info), "Map: %s   |   Mode: %s   |   Players: %d/%d",
						e->info.map[0] ? e->info.map : "unknown",
						e->info.gametype[0] ? e->info.gametype : "Kingpin",
						e->info.players >= 0 ? e->info.players : 0,
						e->info.maxplayers > 0 ? e->info.maxplayers : 0);
					VoteCopyStr (det_hint, is_here ? "CURRENT SERVER" : "CLICK / ENTER: MOVE", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.srv_filtered_count);
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		if (cl_vote.kick_count <= 0)
		{
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, "NO OTHER PLAYERS CONNECTED TO KICK", 14.5f, col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "KICK PLAYER", sizeof(det_title));
			VoteCopyStr (det_info, "Other connected players appear here for kick voting.", sizeof(det_info));
		}
		else
		{
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				int slot;
				if (idx >= cl_vote.kick_count)
					break;
				slot = cl_vote.kick_slots[idx];
				row_keys[vis_cnt++] = VomHashRowKey (0x3003u ^ (unsigned int)slot, cl.clientinfo[slot].name);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				int slot = cl_vote.kick_slots[idx];
				qboolean selected = (idx == cl_vote.sel);
				vom_card_pass_t cp;
				int pass;
				float cy = (float)ry + (float)L.row_h * 0.5f;

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					VomFontDraw (VOM_FONT_UI, (float)(L.card_x + 17), cy,
						va ("#%d   %s", slot, cl.clientinfo[slot].name),
						14.5f, selected ? col_gold : col_ivory, 1.0f, true, (float)(L.card_w - 112));
				}
				if (cp.ctrl_alpha > 0.01f)
				{
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h, "VOTE KICK",
						selected ? col_red : col_muted, selected, cp.ctrl_alpha);
				}
				if (selected)
				{
					Com_sprintf (det_title, sizeof(det_title), "KICK PLAYER: %s  (SLOT #%d)", cl.clientinfo[slot].name, slot);
					VoteCopyStr (det_info, "Calls a server vote to remove this player from the match.", sizeof(det_info));
					VoteCopyStr (det_hint, "CLICK / ENTER: VOTE", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.kick_count);
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		int bcnt = CL_Vote_BotItemCount ();
		int cur_mode_btn = CL_Vote_BotModeWireToBtn (CL_Vote_GetBotMode ());
		int cur_skill_tier = CL_Vote_GetBotSkillTier ();
		int cur_chat_on = CL_Vote_GetLiveBool ("jb_chat", 1);
		qboolean has_bots = CL_Vote_ServerHasBots ();
		qboolean blink = ((cls.realtime / 450) & 1) != 0;
		static const char *const mode_lbls[3] = { "AUTO-FILL", "LEVEL", "OFF" };
		unsigned int row_keys[VOM_MAX_VIS_ROWS];
		kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
		int vis_cnt = 0;

		for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
		{
			int idx = cl_vote.scroll + i;
			if (idx >= bcnt)
				break;
			row_keys[vis_cnt++] = VomHashRowKey (0x4004u ^ (unsigned int)s_vote_bot_items[idx].kind, s_vote_bot_items[idx].label);
		}
		VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

		for (i = 0; i < vis_cnt; i++)
		{
			int idx = cl_vote.scroll + i;
			int ry = L.body_y + i * L.row_pitch;
			const vote_bot_item_t *bi = &s_vote_bot_items[idx];
			qboolean selected = (idx == cl_vote.sel);
			qboolean dim_row = (!has_bots && bi->kind != VBOT_DEBUG);
			vom_card_pass_t cp;
			int pass;
			float cy = (float)ry + (float)L.row_h * 0.5f;

			VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
			for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
				pass > 0; pass = VomCardPassNext (&cp))
			{
				float lbl_max_w = (bi->kind == VBOT_ADDBOT || bi->kind == VBOT_REMOVEBOT
					|| bi->kind == VBOT_CHAT_TOGGLE || bi->kind == VBOT_DEBUG) ? 230.0f : 150.0f;
				VomFontDraw (VOM_FONT_TITLING, (float)(L.card_x + 17), cy, bi->label, 15.2f,
					dim_row ? col_dim : (selected ? col_ivory : col_sage), 1.0f, true, lbl_max_w);
			}

			if (cp.ctrl_alpha > 0.01f)
			{
				float ca = cp.ctrl_alpha;
				if (bi->kind == VBOT_MODE_BTNS)
				{
					int m;
					for (m = 0; m < 3; m++)
					{
						int bx, by, bw, bh;
						qboolean is_cur = has_bots && (m == cur_mode_btn);
						qboolean is_hov = has_bots && ((m == cl_vote.bot_mode_hover) || (selected && m == cl_vote.bot_mode_sel));
						CL_Vote_GetBotModeBtnRect (&L, ry, m, &bx, &by, &bw, &bh);
						VomDrawInlineSwitch (bx, by, bw, bh, mode_lbls[m], is_cur, is_hov, ca);
					}
				}
				else if (bi->kind == VBOT_SKILL_BTNS)
				{
					int t;
					for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
					{
						int bx, by, bw, bh;
						qboolean is_cur = has_bots && (t == cur_skill_tier);
						qboolean is_hov = has_bots && ((t == cl_vote.bot_skill_hover) || (selected && t == cl_vote.bot_skill_sel));
						CL_Vote_GetBotSkillBtnRect (&L, ry, t, &bx, &by, &bw, &bh);
						VomDrawInlineSwitch (bx, by, bw, bh, KP_Vote_BotSkillTierLabel (t), is_cur, is_hov, ca);
					}
				}
				else if (bi->kind == VBOT_COUNT_NUM)
				{
					qboolean editing = has_bots && (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS);
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					char raw[32], cur_str[24], disp[24];
					int cur_cnt, parsed = 0;
					qboolean val_ok = editing && (KP_Vote_ValidateNumericInput (cl_vote.num_buf, 2, 24, 1, &parsed) != 0);

					if (has_bots)
					{
						CL_Vote_GetLiveCvarStr ("jb_min_players", "0", raw, sizeof(raw));
						cur_cnt = atoi (raw);
						if (cur_cnt <= 0)
							Com_sprintf (cur_str, sizeof(cur_str), "AUTO");
						else
							Com_sprintf (cur_str, sizeof(cur_str), "%d", cur_cnt);
					}
					else
					{
						VoteCopyStr (cur_str, "--", sizeof(cur_str));
					}

					CL_Vote_GetBotCountNumRects (&L, ry,
						&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);

					VomFontDraw (VOM_FONT_UI, (float)(in_x - 46), cy, cur_str, 13.5f,
						has_bots ? col_gold : col_dim, ca, true, 42.0f);

					VomDrawTexturedBevelPlate (in_x, in_y, in_w, in_h, 2,
						editing ? 0.56f : 0.26f, editing ? 0.48f : 0.30f, editing ? 0.30f : 0.26f, 0.98f * ca, true);
					if (editing)
						Com_sprintf (disp, sizeof(disp), "%s%s", cl_vote.num_buf, blink ? "_" : "");
					else
						VoteCopyStr (disp, "Type #", sizeof(disp));
					VomFontDraw (VOM_FONT_UI, (float)(in_x + 5), (float)in_y + (float)in_h * 0.5f, disp, 12.8f,
						editing ? col_ivory : col_dim, ca, false, (float)(in_w - 8));

					VomDrawInlineSwitch (btn_x, btn_y, btn_w, btn_h, "VOTE", editing && val_ok, has_bots && selected && !editing, ca);
				}
				else if (bi->kind == VBOT_STEP_BTNS)
				{
					int bx0, by0, bw0, bh0, bx1, by1, bw1, bh1;
					CL_Vote_GetBotStepBtnRect (&L, ry, 0, &bx0, &by0, &bw0, &bh0);
					CL_Vote_GetBotStepBtnRect (&L, ry, 1, &bx1, &by1, &bw1, &bh1);
					VomDrawInlineSwitch (bx0, by0, bw0, bh0, "+2 BOTS", false,
						has_bots && (cl_vote.bot_step_hover == 0 || (selected && cl_vote.bot_step_sel == 0)), ca);
					VomDrawInlineSwitch (bx1, by1, bw1, bh1, "-2 BOTS", false,
						has_bots && (cl_vote.bot_step_hover == 1 || (selected && cl_vote.bot_step_sel == 1)), ca);
				}
				else if (bi->kind == VBOT_ADDBOT)
				{
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h, "BROWSE >",
						has_bots ? (selected ? col_gold : col_ivory) : col_dim, has_bots && selected, ca);
				}
				else if (bi->kind == VBOT_REMOVEBOT)
				{
					int live_bots = CL_Vote_CountConnectedBots ();
					char rblbl[24];
					if (!has_bots)
						VoteCopyStr (rblbl, "--", sizeof(rblbl));
					else if (live_bots > 0)
						Com_sprintf (rblbl, sizeof(rblbl), "%d ACTIVE >", live_bots);
					else
						VoteCopyStr (rblbl, "NONE ACTIVE", sizeof(rblbl));
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h, rblbl,
						(has_bots && live_bots > 0) ? (selected ? col_gold : col_ivory) : col_dim,
						has_bots && live_bots > 0 && selected, ca);
				}
				else if (bi->kind == VBOT_CHAT_TOGGLE)
				{
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h,
						has_bots ? (cur_chat_on ? "ON" : "OFF") : "--",
						has_bots ? (cur_chat_on ? (selected ? col_gold : col_green) : col_muted) : col_dim,
						has_bots && selected, ca);
				}
				else if (bi->kind == VBOT_DEBUG)
				{
					const char *db_lbl = (cl_vote.botdbg_mask == 0x3FFFu) ? "ALL ENABLED >"
						: (cl_vote.botdbg_mask == 0u) ? "FROZEN >"
						: (cl_vote.botdbg_mask == 0x01EBu) ? "PACIFIST EXPLORE >"
						: "SANDBOX >";
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h, db_lbl,
						selected ? col_gold : col_green, selected, ca);
				}
			}

			if (selected)
			{
				if (cl_vote.num_err[0])
				{
					VoteCopyStr (det_title, "TARGET # PLAYERS  -  INVALID INPUT", sizeof(det_title));
					VoteCopyStr (det_info, cl_vote.num_err, sizeof(det_info));
					VoteCopyStr (det_hint, "TYPE 0 OR 2..24", sizeof(det_hint));
				}
				else if (!has_bots && bi->kind != VBOT_DEBUG)
				{
					Com_sprintf (det_title, sizeof(det_title), "%s  -  UNAVAILABLE", bi->label);
					VoteCopyStr (det_info, "This server does not have JoyBots installed.", sizeof(det_info));
					VoteCopyStr (det_hint, "NO JOYBOTS", sizeof(det_hint));
				}
				else if (bi->kind == VBOT_DEBUG)
				{
					Com_sprintf (det_title, sizeof(det_title), "BOT DEBUG  -  MASK: 0x%04X  (NESTED IN BOT OPTIONS)", cl_vote.botdbg_mask);
					VoteCopyStr (det_info, bi->sub, sizeof(det_info));
					VoteCopyStr (det_hint, "CLICK / ENTER: OPEN", sizeof(det_hint));
				}
				else if (bi->kind == VBOT_COUNT_NUM)
				{
					VoteCopyStr (det_title, "TARGET # PLAYERS  -  jb_min_players", sizeof(det_title));
					VoteCopyStr (det_info, cl_vote.num_edit_active
						? "Type 0 (Auto) or 2..24 players, then press Enter or click VOTE."
						: bi->sub, sizeof(det_info));
					VoteCopyStr (det_hint, "TYPE VALUE + ENTER", sizeof(det_hint));
				}
				else
				{
					Com_sprintf (det_title, sizeof(det_title), "%s", bi->label);
					VoteCopyStr (det_info, bi->sub, sizeof(det_info));
					VoteCopyStr (det_hint, (bi->kind == VBOT_ADDBOT || bi->kind == VBOT_REMOVEBOT) ? "CLICK / ENTER: BROWSE"
						: (bi->kind == VBOT_CHAT_TOGGLE) ? "CLICK / ENTER: TOGGLE"
						: "CLICK / ENTER: VOTE", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, bcnt);
	}
	else if (cl_vote.screen == VMENU_ADDBOT)
	{
		if (cl_vote.bot_filtered_count <= 0)
		{
			const char *emsg = (cl_vote.bot_count == 0 && !cl_vote.bots_ready && cl_vote.bots_requested)
				? "LOADING SERVER BOT ROSTER..." : "NO BOTS MATCH YOUR FILTER";
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, emsg, 14.5f, col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "ADD SPECIFIC BOT", sizeof(det_title));
			VoteCopyStr (det_info, emsg, sizeof(det_info));
		}
		else
		{
			int col_name_x = L.card_x + 17;
			int col_slug_x = L.card_x + (L.card_w * 42) / 100;
			int col_info_x = L.card_x + (L.card_w * 66) / 100;
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				if (idx >= cl_vote.bot_filtered_count)
					break;
				row_keys[vis_cnt++] = VomHashRowKey (0x5005u, cl_vote.bots[cl_vote.bot_filtered_idx[idx]].slug);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				const kp_vote_bot_t *b = &cl_vote.bots[cl_vote.bot_filtered_idx[idx]];
				qboolean selected = (idx == cl_vote.sel);
				vom_card_pass_t cp;
				int pass;
				float cy = (float)ry + (float)L.row_h * 0.5f;

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					VomFontDraw (VOM_FONT_UI, (float)col_name_x, cy, b->name, 14.0f,
						selected ? col_gold : col_ivory, 1.0f, true, (float)(col_slug_x - col_name_x - 8));
					VomFontDraw (VOM_FONT_UI, (float)col_slug_x, cy, b->slug, 13.2f,
						selected ? col_ivory : col_sage, 1.0f, true, (float)(col_info_x - col_slug_x - 6));
					if (b->info[0])
					{
						VomFontDraw (VOM_FONT_UI, (float)col_info_x, cy, b->info, 12.6f,
							strstr (b->info, "Manual") ? col_amber : col_muted, 1.0f, true,
							(float)((L.card_x + L.card_w - 14) - col_info_x));
					}
				}

				if (selected)
				{
					Com_sprintf (det_title, sizeof(det_title), "ADD BOT: %s  (slug: %s)", b->name, b->slug);
					VoteCopyStr (det_info, b->info[0] ? b->info : "Summon this JoyBot persona into the current match.", sizeof(det_info));
					VoteCopyStr (det_hint, "CLICK / ENTER: SUMMON", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.bot_filtered_count);
	}
	else if (cl_vote.screen == VMENU_REMOVEBOT)
	{
		if (cl_vote.rem_bot_filtered_count <= 0)
		{
			const char *emsg = (cl_vote.rem_bot_count == 0)
				? "NO ACTIVE BOTS IN THIS MATCH" : "NO ACTIVE BOTS MATCH YOUR FILTER";
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_TITLING, emsg, 14.5f, col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "REMOVE SPECIFIC BOT", sizeof(det_title));
			VoteCopyStr (det_info, emsg, sizeof(det_info));
		}
		else
		{
			int col_name_x = L.card_x + 17;
			int col_info_x = L.card_x + (L.card_w * 54) / 100;
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				if (idx >= cl_vote.rem_bot_filtered_count)
					break;
				row_keys[vis_cnt++] = VomHashRowKey (0x5055u, cl_vote.rem_bots[cl_vote.rem_bot_filtered_idx[idx]].slug);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				const kp_vote_bot_t *b = &cl_vote.rem_bots[cl_vote.rem_bot_filtered_idx[idx]];
				qboolean selected = (idx == cl_vote.sel);
				vom_card_pass_t cp;
				int pass;
				float cy = (float)ry + (float)L.row_h * 0.5f;

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					VomFontDraw (VOM_FONT_UI, (float)col_name_x, cy, b->name, 14.2f,
						selected ? col_gold : col_ivory, 1.0f, true, (float)(col_info_x - col_name_x - 8));
					if (b->info[0])
					{
						VomFontDraw (VOM_FONT_UI, (float)col_info_x, cy, b->info, 12.8f,
							selected ? col_ivory : col_muted, 1.0f, true, 76.0f);
					}
				}
				if (cp.ctrl_alpha > 0.01f)
				{
					VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h, "VOTE REMOVE",
						selected ? col_red : col_muted, selected, cp.ctrl_alpha);
				}

				if (selected)
				{
					Com_sprintf (det_title, sizeof(det_title), "REMOVE BOT: %s  (%s)", b->name, b->info[0] ? b->info : "Active");
					VoteCopyStr (det_info, "Calls a server vote to kick this specific bot from the match.", sizeof(det_info));
					VoteCopyStr (det_hint, "CLICK / ENTER: REMOVE", sizeof(det_hint));
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.rem_bot_filtered_count);
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		char cv[64], val[64];
		qboolean has_pair = CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val));
		qboolean pair_safe = has_pair && (KP_Vote_IsSafeServerCvar (cv, val) != 0);
		qboolean blink = ((cls.realtime / 450) & 1) != 0;

		if (cl_vote.set_filtered_count <= 0)
		{
			const char *emsg = has_pair
				? (pair_safe ? "PRESS ENTER OR CLICK VOTE ABOVE TO CALL CUSTOM CVAR VOTE"
					: "BLOCKED: SENSITIVE / ADMIN CVARS CANNOT BE VOTED")
				: "NO SETTINGS MATCH - TYPE '<cvar> <value>' (e.g. timelimit 25)";
			VomDrawCenteredTextCard (L.card_x, L.body_y, L.card_w, L.row_h, false, NULL,
				VOM_FONT_UI, emsg, 13.0f, has_pair ? (pair_safe ? col_green : col_red) : col_muted);
			cl_vote.row_prev_count = 0;
			cl_vote.row_prev_screen = (int)cl_vote.screen;
			cl_vote.row_keys_valid = true;
			VoteCopyStr (det_title, "SERVER OPTS", sizeof(det_title));
			VoteCopyStr (det_info, emsg, sizeof(det_info));
		}
		else
		{
			unsigned int row_keys[VOM_MAX_VIS_ROWS];
			kp_vote_flap_t row_flaps[VOM_MAX_VIS_ROWS];
			int vis_cnt = 0;

			for (i = 0; i < L.vis_rows && i < VOM_MAX_VIS_ROWS; i++)
			{
				int idx = cl_vote.scroll + i;
				int sidx;
				if (idx >= cl_vote.set_filtered_count)
					break;
				sidx = cl_vote.set_filtered_idx[idx];
				row_keys[vis_cnt++] = VomHashRowKey (0x6006u ^ (unsigned int)sidx, s_vote_settings[sidx].cvar);
			}
			VomResolveRowFlaps (flip_elapsed, vis_cnt, row_keys, row_flaps);

			for (i = 0; i < vis_cnt; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.body_y + i * L.row_pitch;
				int sidx = cl_vote.set_filtered_idx[idx];
				const vote_setting_def_t *s = &s_vote_settings[sidx];
				qboolean selected = (idx == cl_vote.sel);
				qboolean editing = (s->kind == VSET_NUMERIC && cl_vote.num_edit_active
					&& cl_vote.num_edit_screen == VMENU_SETTINGS && cl_vote.num_edit_idx == sidx);
				vom_card_pass_t cp;
				int pass;
				float cy = (float)ry + (float)L.row_h * 0.5f;
				char cur_str[32];

				cur_str[0] = 0;
				if (s->kind == VSET_NUMERIC)
					CL_Vote_FormatNumericCurrent (s, cur_str, sizeof(cur_str));

				VomDrawRubySocket (L.r_ruby_x, ry + (L.row_h - L.r_ruby_sz) / 2, L.r_ruby_sz, selected);
				for (pass = VomCardPassBegin (&cp, L.card_x, ry, L.card_w, L.row_h, selected, &row_flaps[i]);
					pass > 0; pass = VomCardPassNext (&cp))
				{
					if (s->kind == VSET_NUMERIC)
					{
						int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
						CL_Vote_GetSettingsNumRects (&L, ry,
							&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);
						VomFontDraw (VOM_FONT_UI, (float)(L.card_x + 17), cy, s->label, 14.2f,
							(editing || selected) ? col_gold : col_ivory, 1.0f, true, 140.0f);
						VomFontDraw (VOM_FONT_UI, (float)(L.card_x + 162), cy, cur_str, 13.2f,
							col_amber, 1.0f, true, (float)(in_x - (L.card_x + 168)));
					}
					else if (s->kind == VSET_CHOICES && s->choice_count > 0)
					{
						VomFontDraw (VOM_FONT_UI, (float)(L.card_x + 17), cy, s->label, 14.0f,
							selected ? col_gold : col_ivory, 1.0f, true, 142.0f);
					}
					else
					{
						VomFontDraw (VOM_FONT_UI, (float)(L.card_x + 17), cy, s->label, 14.2f,
							selected ? col_ivory : col_sage, 1.0f, true, (float)(L.card_w - 84));
					}
				}

				if (cp.ctrl_alpha > 0.01f)
				{
					float ca = cp.ctrl_alpha;
					if (s->kind == VSET_NUMERIC)
					{
						int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
						char disp[24];
						int parsed = 0;
						qboolean val_ok = editing && (KP_Vote_ValidateNumericInput (cl_vote.num_buf, s->min_val, s->max_val, s->allow_zero, &parsed) != 0);

						CL_Vote_GetSettingsNumRects (&L, ry,
							&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);

						VomDrawTexturedBevelPlate (in_x, in_y, in_w, in_h, 2,
							editing ? 0.56f : 0.26f, editing ? 0.48f : 0.30f, editing ? 0.30f : 0.26f, 0.98f * ca, true);
						if (editing)
							Com_sprintf (disp, sizeof(disp), "%s%s", cl_vote.num_buf, blink ? "_" : "");
						else
							VoteCopyStr (disp, (selected && s->allow_zero) ? (CL_Vote_SettingZeroIsOff (s) ? "0=Off" : "0=Unlim") : "Type #", sizeof(disp));
						VomFontDraw (VOM_FONT_UI, (float)(in_x + 5), (float)in_y + (float)in_h * 0.5f, disp, 12.6f,
							editing ? col_ivory : col_dim, ca, false, (float)(in_w - 8));

						VomDrawInlineSwitch (btn_x, btn_y, btn_w, btn_h, "VOTE", editing && val_ok, selected && !editing, ca);
					}
					else if (s->kind == VSET_CHOICES && s->choice_count > 0)
					{
						int cur_c = CL_Vote_GetSettingChoiceIdx (s);
						int c;
						for (c = 0; c < s->choice_count; c++)
						{
							int bx, by, bw, bh;
							const char *clbl = s->choice_labels[c] ? s->choice_labels[c] : "";
							qboolean is_cur = (c == cur_c);
							qboolean is_hov = selected && ((c == cl_vote.set_choice_hover) || (c == cl_vote.set_choice_sel));
							CL_Vote_GetSettingChoiceBtnRect (&L, ry, s, c, &bx, &by, &bw, &bh);
							VomDrawInlineSwitch (bx, by, bw, bh, clbl, is_cur, is_hov, ca);
						}
					}
					else
					{
						int cur_on = CL_Vote_GetLiveBool (s->cvar, atoi (s->fallback));
						VomDrawValueBadge (L.card_x + L.card_w - 16, ry, L.row_h,
							cur_on ? "ON" : "OFF",
							cur_on ? (selected ? col_gold : col_green) : col_muted, selected, ca);
					}
				}

				if (selected)
				{
					if (cl_vote.num_err[0])
					{
						Com_sprintf (det_title, sizeof(det_title), "%s  -  INVALID VALUE", s->label);
						VoteCopyStr (det_info, cl_vote.num_err, sizeof(det_info));
						VoteCopyStr (det_hint, "ENTER VALID NUMBER", sizeof(det_hint));
					}
					else
					{
						const char *hdesc = s->desc_on;
						if (s->kind == VSET_TOGGLE && CL_Vote_GetLiveBool (s->cvar, atoi (s->fallback)) && s->desc_off)
							hdesc = s->desc_off;
						Com_sprintf (det_title, sizeof(det_title), "%s  -  cvar: %s", s->label, s->cvar);
						VoteCopyStr (det_info, (hdesc && hdesc[0]) ? hdesc : "Click to call a vote to change this server setting.", sizeof(det_info));
						VoteCopyStr (det_hint,
							(s->kind == VSET_NUMERIC) ? "TYPE VALUE + ENTER"
							: (s->kind == VSET_CHOICES) ? "CLICK CHOICE: VOTE"
							: "CLICK / ENTER: TOGGLE", sizeof(det_hint));
					}
				}
			}
		}
		VomDrawMachinedScrollbar (&L, cl_vote.set_filtered_count);
	}
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int sec_y[4] = { 0, 0, 0, 0 };
		int n = 0;
		qboolean back_hov = cl_vote.cursor_valid
			&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.botdbg_back_x, L.botdbg_back_y, L.botdbg_back_w, L.botdbg_back_h);

		CL_Vote_BuildBotDbgLayout (&L, btns, &n, sec_y);

		VomDrawRaisedButton (L.botdbg_back_x, L.botdbg_back_y, L.botdbg_back_w, L.botdbg_back_h,
			back_hov, NULL, "< BACK", 12.5f);

		VomFontDraw (VOM_FONT_UI, (float)(L.rx + 14), (float)(sec_y[0] + 4),
			va ("BEHAVIOR FLAGS  (MASK: 0x%04X)", cl_vote.botdbg_mask), 12.5f, col_gold, 1.0f, true, 0.0f);
		VomFontDraw (VOM_FONT_UI, (float)(L.rx + 14), (float)(sec_y[1] + 4), "ANIMATIONS & COMBAT QA", 12.5f, col_gold, 1.0f, true, 0.0f);
		VomFontDraw (VOM_FONT_UI, (float)(L.rx + 14), (float)(sec_y[2] + 4), "BAGMAN / ECONOMY QA",    12.5f, col_gold, 1.0f, true, 0.0f);
		VomFontDraw (VOM_FONT_UI, (float)(L.rx + 14), (float)(sec_y[3] + 4), "RAGDOLL & PLACEMENT QA", 12.5f, col_gold, 1.0f, true, 0.0f);

		for (i = 0; i < n; i++)
		{
			const botdbg_btn_t *b = &btns[i];
			qboolean sel = (i == cl_vote.sel);
			qboolean active_on = (b->kind == BDBG_BIT && ((cl_vote.botdbg_mask & (1u << b->ival)) != 0))
				|| (b->kind == BDBG_HUD && cl_vote.botdbg_hud);
			const float *tcol = col_sage;

			if (sel)
			{
				VomDrawTexturedBevelPlate (b->x, b->y, b->w, b->h, 2, 1.20f, 0.92f, 0.48f, 0.98f, false);
				tcol = col_gold;
			}
			else if (active_on)
			{
				VomDrawTexturedBevelPlate (b->x, b->y, b->w, b->h, 2, 0.52f, 0.88f, 0.56f, 0.96f, false);
				tcol = col_green;
			}
			else if (b->kind == BDBG_TARGET || b->kind == BDBG_WEAP_CYCLE || b->kind == BDBG_PACE_CYCLE)
			{
				VomDrawTexturedBevelPlate (b->x, b->y, b->w, b->h, 2, 0.82f, 0.68f, 0.44f, 0.94f, false);
				tcol = col_amber;
			}
			else
			{
				VomDrawTexturedBevelPlate (b->x, b->y, b->w, b->h, 2, 0.40f, 0.45f, 0.38f, 0.94f, true);
				tcol = (b->kind == BDBG_BIT) ? col_muted : col_ivory;
			}
			VomFontDraw (VOM_FONT_UI, (float)(b->x + 4), (float)b->y + (float)b->h * 0.5f,
				b->label, 12.0f, tcol, 1.0f, true, (float)(b->w - 6));
		}

		Com_sprintf (det_title, sizeof(det_title), "BOT DEBUG SANDBOX  -  MASK: 0x%04X  (NESTED IN BOT OPTIONS)", cl_vote.botdbg_mask);
		VoteCopyStr (det_info, "Click any checkbox or QA trigger (menu stays open for rapid testing).", sizeof(det_info));
		VoteCopyStr (det_hint, "ESC: BACK TO BOTS", sizeof(det_hint));
	}

	/* One-click RESTART MAP hover preview: keeps active right cabinet intact while explaining action */
	if (cl_vote.left_hover == KP_VCAT_RESTART)
	{
		qboolean can_call = cl_vote.server_allow_vote && (cl_vote.status != KP_VSTAT_ACTIVE);
		VoteCopyStr (det_title, "RESTART MAP", sizeof(det_title));
		if (can_call)
		{
			VoteCopyStr (det_info, "Click to immediately call a vote to restart the current map.", sizeof(det_info));
			VoteCopyStr (det_hint, "CLICK: RESTART NOW", sizeof(det_hint));
		}
		else if (!cl_vote.server_allow_vote)
		{
			VoteCopyStr (det_info, "Voting is currently disabled on this server.", sizeof(det_info));
			VoteCopyStr (det_hint, "DISABLED", sizeof(det_hint));
		}
		else
		{
			VoteCopyStr (det_info, "A vote is already in progress. Cast your vote or wait for it to finish.", sizeof(det_info));
			VoteCopyStr (det_hint, "VOTE ACTIVE", sizeof(det_hint));
		}
	}

	/* =========================================================================
	   4. BOTTOM HOVER-PREVIEW DESCRIPTION STRIP (VERTICALLY CENTERED, ZERO ACCENT BARS!)
	   ========================================================================= */
	VomDrawDetailStrip (L.det_x, L.det_y, L.det_w, L.det_h, det_title, det_info, det_hint);

	/* =========================================================================
	   5. OVERHEAD CURVED ARCH NEON SIGN + RISER STEMS (DRAWN ON TOP SO FERRULES SEAT CLEANLY!)
	   ========================================================================= */
	VomDrawNeonSignAndStems (&L);

	/* Custom cursor when OS cursor is hidden (fullscreen) */
	if (cl_vote.cursor_draw_custom && cl_vote.cursor_valid)
		VoteDrawCursor ((int)cl_vote.cursor_x, (int)cl_vote.cursor_y);

	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (1.0f);
}

/* ---- Rendering: Lower-Left Slide-In 3D Pawn-O-Matic Active Vote HUD Panel ---- */

static void VomDrawHudVoteSwitch (int x, int y, int w, int h, const char *label,
	qboolean is_chosen, qboolean can_vote, const float *active_tint)
{
	static const float col_dim[3] = { 0.48f, 0.52f, 0.46f };
	float cell_h = 12.2f;

	if (VomFontMeasure (VOM_FONT_TITLING, label, cell_h) > (float)(w - 18))
		cell_h = 10.6f;

	if (is_chosen)
	{
		VomDrawRaisedButton (x, y, w, h, true, active_tint, label, cell_h);
	}
	else if (can_vote)
	{
		VomDrawRaisedButton (x, y, w, h, false, active_tint, label, cell_h);
	}
	else
	{
		/* Recessed dimmed iron switch once the player has voted or the vote has closed */
		VomDrawTexturedBevelPlate (x, y, w, h, 2, 0.34f, 0.37f, 0.33f, 0.94f, true);
		VomFontDrawCentered (VOM_FONT_TITLING, x + 6, y, w - 12, h, label, cell_h, col_dim, 0.92f, true);
	}
}

void CL_Vote_DrawHud (void)
{
	static const float col_ivory[3]  = { 0.95f, 0.96f, 0.90f };
	static const float col_sage[3]   = { 0.82f, 0.87f, 0.80f };
	static const float col_gold[3]   = { 0.99f, 0.89f, 0.62f };
	static const float col_muted[3]  = { 0.68f, 0.74f, 0.66f };
	static const float col_green[3]  = { 0.56f, 0.90f, 0.52f };
	static const float col_red[3]    = { 0.96f, 0.38f, 0.30f };
	static const float col_fail[3]   = { 1.00f, 0.56f, 0.46f };
	static const float tint_yes[3]   = { 0.76f, 1.06f, 0.76f };
	static const float tint_no[3]    = { 1.12f, 0.66f, 0.62f };
	static const float tint_abs[3]   = { 1.06f, 0.92f, 0.70f };

	qboolean want_visible = false;
	qboolean is_server_move_countdown = false;
	float dt;
	float con_s;
	int vw, vh, pw, ph, px, py;
	int chat_top_v, max_y, min_y;
	int rem_ms = 0, rem_secs = 0;
	float frac = 0.0f;
	const char *hdr_label;
	const char *odo_hdr;
	const float *subj_col;
	const float *odo_col;
	qboolean ruby_lit;
	kp_vote_flap_t subj_flap;

	if (cls.state != ca_active)
	{
		cl_vote.hud_slide = 0.0f;
		cl_vote.hud_last_status = KP_VSTAT_IDLE;
		cl_vote.hud_last_desc[0] = 0;
		cl_vote.hud_odo_ndig = 0;
		cl_vote.hud_odo_freeze_ms = 0;
		return;
	}
	if (cl_vote_menu && !cl_vote_menu->value)
	{
		cl_vote.hud_slide = 0.0f;
		return;
	}
	/* Hide lower-left HUD cabinet while the Vote-O-Matic twin-cabinet menu is open
	   (active vote & [F1] YES / [F2] NO / [F3] ABSTAIN switches render inside the right cabinet). */
	if (cl_vote.menu_open)
		return;

	CL_Vote_ObserveActiveMap ();
	CL_Vote_TickPrefetch ();
	CL_Vote_TickLegacyMapList ();
	CL_Vote_TickBotList ();

	/* Local sim / legacy timeout handling + post-vote auto-slide-out */
	{
		int result_hold_ms;

		is_server_move_countdown = (cl_vote.status == KP_VSTAT_PASSED
			&& cl_vote.msec_left > 0
			&& Q_strncasecmp (cl_vote.desc, "Move server", 11) == 0);

		result_hold_ms = is_server_move_countdown
			? (cl_vote.msec_left + 1200)
			: 2200;

		if (cl_vote.status == KP_VSTAT_ACTIVE)
		{
			rem_ms = cl_vote.msec_left - (cls.realtime - cl_vote.update_realtime);
			if (KP_Vote_ShouldExpireActive (cl_vote.status, rem_ms,
				cl_vote.local_sim ? 1 : 0, cl_vote.legacy_vote ? 1 : 0, cl_vote.server_kpx ? 1 : 0))
			{
				cl_vote.status = KP_VSTAT_TIMEOUT;
				cl_vote.msec_left = 0;
				cl_vote.end_realtime = cls.realtime;
			}
			if (rem_ms < 0)
				rem_ms = 0;
		}
		else if (is_server_move_countdown)
		{
			rem_ms = cl_vote.msec_left - (cls.realtime - cl_vote.end_realtime);
			if (rem_ms < 0)
				rem_ms = 0;
		}

		want_visible = KP_Vote_HudWantVisible (cl_vote.status, cl_vote.my_vote, cls.realtime,
			cl_vote.my_vote_realtime, cl_vote.my_vote_hold_ms, cl_vote.end_realtime, result_hold_ms) != 0;

		if (!want_visible && cl_vote.status != KP_VSTAT_ACTIVE && cl_vote.status != KP_VSTAT_IDLE
			&& cl_vote.hud_slide <= 0.001f)
		{
			cl_vote.status = KP_VSTAT_IDLE;
		}
	}

	/* Trigger authentic Pawn-O-Matic 2-flap reveal + mechanical clack on new vote or result change */
	if (cl_vote.status != cl_vote.hud_last_status || strcmp (cl_vote.desc, cl_vote.hud_last_desc) != 0)
	{
		if (cl_vote.status != KP_VSTAT_IDLE && want_visible)
		{
			cl_vote.hud_flap_start_ms = (cls.realtime > 0) ? cls.realtime : 1;
			CL_Vote_PlayPawnSfx (VOM_SFX_COUNTER);
		}
		cl_vote.hud_last_status = cl_vote.status;
		VoteCopyStr (cl_vote.hud_last_desc, cl_vote.desc, sizeof(cl_vote.hud_last_desc));
	}

	dt = cls.frametime;
	if (dt < 0.001f) dt = 0.001f;
	if (dt > 0.1f) dt = 0.1f;

	if (want_visible)
	{
		cl_vote.hud_slide += dt / 0.24f;
		if (cl_vote.hud_slide > 1.0f)
			cl_vote.hud_slide = 1.0f;
	}
	else
	{
		cl_vote.hud_slide -= dt / 0.24f;
		if (cl_vote.hud_slide < 0.0f)
			cl_vote.hud_slide = 0.0f;
	}

	if (cl_vote.hud_slide <= 0.001f)
	{
		cl_vote.hud_odo_ndig = 0;
		return;
	}

	CL_Vote_EnsureTextures ();

	pw = 376;
	ph = 128;

	con_s = CL_Vote_HudScale (pw, ph);
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (con_s);

	vw = (int)(viddef.width / con_s);
	vh = (int)(viddef.height / con_s);
	if (pw > (int)(vw * 0.46f))
	{
		pw = (int)(vw * 0.46f);
		if (pw < 292)
			pw = 292;
	}

	{
		int vr_ix = 0, vr_iy = 0;
		float ease = KP_Vote_SlideEase (cl_vote.hud_slide);
		float off_x, target_x;

		CL_VR_GetHudInset (vw, vh, &vr_ix, &vr_iy);

		/* Anchor in lower-left directly above the system messages / chat block */
		chat_top_v = (con_chat_top_y > 0) ? (int)(con_chat_top_y / con_s) : (int)(vh * 0.72f);
		max_y = (int)(vh * 0.72f) - vr_iy - ph;
		min_y = (int)(vh * 0.16f) + vr_iy;
		py = chat_top_v - ph - 10;
		if (py > max_y)
			py = max_y;
		if (py < min_y)
			py = min_y;

		off_x = (float)(-pw - 18);
		target_x = 12.0f + (float)vr_ix;
		px = (int)(off_x + (target_x - off_x) * ease);
	}

	if (cl_vote.status == KP_VSTAT_ACTIVE)
	{
		rem_secs = KP_Vote_RemainingSeconds (cl_vote.msec_left, cls.realtime - cl_vote.update_realtime);
		if (cl_vote.total_msec > 0)
		{
			frac = (float)rem_ms / (float)cl_vote.total_msec;
			if (frac < 0.0f) frac = 0.0f;
			if (frac > 1.0f) frac = 1.0f;
		}
		hdr_label = "ACTIVE VOTE";
		odo_hdr = "TIME";
		subj_col = col_ivory;
		odo_col = (rem_secs <= 5) ? col_red : ((rem_secs <= 10) ? col_gold : col_ivory);
		ruby_lit = true;
	}
	else if (cl_vote.status == KP_VSTAT_PASSED)
	{
		rem_secs = is_server_move_countdown ? ((rem_ms + 999) / 1000) : 0;
		if (is_server_move_countdown && cl_vote.total_msec > 0)
		{
			frac = (float)rem_ms / (float)cl_vote.total_msec;
			if (frac < 0.0f) frac = 0.0f;
			if (frac > 1.0f) frac = 1.0f;
		}
		else
		{
			frac = 1.0f;
		}
		hdr_label = "VOTE PASSED";
		odo_hdr = is_server_move_countdown ? "MOVE" : "TIME";
		subj_col = col_green;
		odo_col = is_server_move_countdown ? col_green : col_muted;
		ruby_lit = false;
	}
	else if (cl_vote.status == KP_VSTAT_FAILED)
	{
		rem_secs = 0;
		frac = 0.0f;
		hdr_label = "VOTE FAILED";
		odo_hdr = "TIME";
		subj_col = col_fail;
		odo_col = col_muted;
		ruby_lit = false;
	}
	else
	{
		rem_secs = 0;
		frac = 0.0f;
		hdr_label = "VOTE TIMED OUT";
		odo_hdr = "TIME";
		subj_col = col_fail;
		odo_col = col_muted;
		ruby_lit = false;
	}

	/* Evaluate 2-flap subject reveal state */
	{
		int flap_elapsed = -1;
		if (cl_vote.hud_flap_start_ms > 0)
		{
			int dt_ms = cls.realtime - cl_vote.hud_flap_start_ms;
			if (dt_ms < 0 || dt_ms >= KP_VOTE_FLAP_SCROLL_MS)
				cl_vote.hud_flap_start_ms = 0;
			else
				flap_elapsed = dt_ms;
		}
		KP_Vote_EvalSplitFlapEx (flap_elapsed, 0, KP_VOTE_FLAP_SCROLL_MS, &subj_flap);
	}

	/* =========================================================================
	   1. 3D CAST WEATHERED-IRON PAWN-O-MATIC MINI-CABINET + 4 FORGED RIVETS
	   ========================================================================= */
	VomDrawMetalCabinet (px, py, pw, ph, 0.14f, 0.28f);

	VomDrawRivet (px + 10,      py + 9,      12);
	VomDrawRivet (px + pw - 10, py + 9,      12);
	VomDrawRivet (px + 10,      py + ph - 8, 12);
	VomDrawRivet (px + pw - 10, py + ph - 8, 12);

	/* =========================================================================
	   2. TOP ROW: ENGRAVED HEADERS + RUBY LAMP + 2-FLAP SUBJECT CARD + ODOMETER
	   ========================================================================= */
	{
		int ruby_sz = 24;
		int ruby_x  = px + 12;
		int row1_y  = py + 21;
		int row1_h  = 32;
		int odo_w   = 56;
		int odo_x   = px + pw - 12 - odo_w;
		int card_x  = ruby_x + ruby_sz + 5;
		int card_w  = odo_x - card_x - 6;
		vom_card_pass_t cp;
		int pass;

		/* Engraved antique brass-pewter Perpetua Titling labels on upper iron rim */
		VomDrawEngravedText (card_x + card_w / 2, py + 11, hdr_label, 13.0f, true, odo_x - 6);
		VomDrawEngravedText (odo_x + odo_w / 2,   py + 11, odo_hdr,   12.0f, true, px + pw - 20);

		/* Recessed Pawn-O-Matic ruby indicator lamp (gentle crimson urgency pulse under 5s) */
		VomDrawRubySocket (ruby_x, row1_y + (row1_h - ruby_sz) / 2, ruby_sz, ruby_lit);
		if (ruby_lit && cl_vote.status == KP_VSTAT_ACTIVE && rem_secs <= 5
			&& s_vom_tex[VOM_TEX_SOFT_GLOW] && re.DrawImageQuad)
		{
			float pulse = 0.5f + 0.5f * sinf ((float)cls.realtime * 0.012f);
			float gw = (float)ruby_sz * (2.2f + 0.6f * pulse);
			float rcx = (float)ruby_x + (float)ruby_sz * 0.5f;
			float rcy = (float)row1_y + (float)row1_h * 0.5f;
			VomDrawTexRect (VOM_TEX_SOFT_GLOW, rcx - gw * 0.5f, rcy - gw * 0.5f, gw, gw,
				0.0f, 0.0f, 1.0f, 1.0f, 0.98f, 0.16f, 0.06f, 0.22f * pulse);
		}

		/* Authentic 2-flap enameled sage vote subject card (warm ruby spill when active) */
		for (pass = VomCardPassBegin (&cp, card_x, row1_y, card_w, row1_h,
			(cl_vote.status == KP_VSTAT_ACTIVE), &subj_flap);
			pass > 0; pass = VomCardPassNext (&cp))
		{
			VomFontDraw (VOM_FONT_UI, (float)(card_x + 15), (float)row1_y + (float)row1_h * 0.5f,
				cl_vote.desc[0] ? cl_vote.desc : "Server Vote", 13.6f, subj_col, 1.0f, true, (float)(card_w - 30));
		}

		/* 2-digit hinged split-flap countdown odometer */
		VomDrawHudCountdownOdometer (odo_x, row1_y, odo_w, row1_h, rem_secs, odo_col);
	}

	/* =========================================================================
	   3. MIDDLE ROW: RECESSED OLIVE-SLATE IRON TALLY WELL + COUNTDOWN BAR
	   ========================================================================= */
	{
		int tx = px + 12;
		int ty = py + 58;
		int tw = pw - 24;
		int th = 25;
		int ix = tx + 3, iy = ty + 3, iw = tw - 6, ih = th - 6;
		int more_yes = cl_vote.needed - cl_vote.score;
		int total_yes = cl_vote.needed + cl_vote.no_count;
		char yes_buf[24], no_buf[24], need_buf[64];
		float cy = (float)iy + (float)(ih - 3) * 0.5f;
		float lx = (float)(ix + 8);
		float need_w, max_need_w;

		if (more_yes < 0)
			more_yes = 0;

		VomDrawRecessedTrough (tx, ty, tw, th, 3);
		if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_METAL, (float)ix, (float)iy, (float)iw, (float)ih,
				0.18f, 0.34f, 0.18f + (float)iw / 140.0f, 0.34f + (float)ih / 140.0f,
				0.28f, 0.31f, 0.27f, 1.0f);
			VoteDrawVertGradRect (ix, iy, iw, ih,
				0.02f, 0.02f, 0.015f, 0.28f,
				0.02f, 0.02f, 0.015f, 0.04f);
		}
		else
		{
			re.DrawFillRGBAlpha (ix, iy, iw, ih, 0.09f, 0.11f, 0.09f, 0.96f);
		}

		Com_sprintf (yes_buf, sizeof(yes_buf), "YES: %d", cl_vote.yes_count);
		VomFontDraw (VOM_FONT_UI, lx, cy, yes_buf, 12.6f, col_green, 1.0f, true, 0.0f);
		lx += VomFontMeasure (VOM_FONT_UI, yes_buf, 12.6f) + 12.0f;

		Com_sprintf (no_buf, sizeof(no_buf), "NO: %d", cl_vote.no_count);
		VomFontDraw (VOM_FONT_UI, lx, cy, no_buf, 12.6f, col_red, 1.0f, true, 0.0f);
		lx += VomFontMeasure (VOM_FONT_UI, no_buf, 12.6f) + 10.0f;

		if (cl_vote.status == KP_VSTAT_ACTIVE)
		{
			if (cl_vote.no_count > 0)
				Com_sprintf (need_buf, sizeof(need_buf), "NEED: %d MORE (%d YES)", more_yes, total_yes);
			else
				Com_sprintf (need_buf, sizeof(need_buf), "NEED: %d YES", total_yes);
		}
		else
		{
			Com_sprintf (need_buf, sizeof(need_buf), "SCORE: %d / %d", cl_vote.score, cl_vote.needed);
		}

		max_need_w = (float)(ix + iw - 8) - lx;
		if (max_need_w > 16.0f)
		{
			need_w = VomFontMeasure (VOM_FONT_UI, need_buf, 12.4f);
			if (need_w > max_need_w)
				need_w = max_need_w;
			VomFontDraw (VOM_FONT_UI, (float)(ix + iw - 8) - need_w, cy, need_buf, 12.4f,
				(cl_vote.status == KP_VSTAT_ACTIVE) ? col_gold : col_sage, 1.0f, true, max_need_w);
		}

		/* Machined countdown track inset along bottom lip of tally trough */
		{
			int gx = ix + 2;
			int gy = iy + ih - 3;
			int gw = iw - 4;
			int fw = (int)((float)gw * frac + 0.5f);
			re.DrawFillRGBAlpha (gx, gy, gw, 3, 0.03f, 0.03f, 0.025f, 0.86f);
			if (fw > 0)
			{
				float br, bg, bb;
				if (cl_vote.status == KP_VSTAT_PASSED)
				{
					br = 0.42f; bg = 0.84f; bb = 0.38f;
				}
				else if (cl_vote.status == KP_VSTAT_ACTIVE && rem_secs <= 5)
				{
					br = 0.94f; bg = 0.28f; bb = 0.22f;
				}
				else
				{
					br = 0.92f; bg = 0.72f; bb = 0.30f;
				}
				re.DrawFillRGBAlpha (gx, gy, fw, 3, br, bg, bb, 0.94f);
				re.DrawFillRGBAlpha (gx, gy, fw, 1, 1.0f, 0.95f, 0.80f, 0.30f);
			}
		}
	}

	/* =========================================================================
	   4. BOTTOM ROW: SERVER-MOVE BANNER OR 3 RAISED BEVELED PAWN-O-MATIC SWITCHES
	   ========================================================================= */
	if (is_server_move_countdown)
	{
		int bx = px + 14;
		int by = py + 88;
		int bw = pw - 28;
		int bh = 24;
		char notice[96];

		if (rem_secs > 0)
			Com_sprintf (notice, sizeof(notice), "MOVING ALL PLAYERS IN %dS...", rem_secs);
		else
			Com_sprintf (notice, sizeof(notice), "CONNECTING TO NEW SERVER...");

		VomDrawRecessedTrough (bx, by, bw, bh, 3);
		if (s_vom_tex[VOM_TEX_METAL] && re.DrawImageQuad)
		{
			VomDrawTexRect (VOM_TEX_METAL, (float)(bx + 3), (float)(by + 3), (float)(bw - 6), (float)(bh - 6),
				0.22f, 0.12f, 0.22f + (float)(bw - 6) / 140.0f, 0.12f + (float)(bh - 6) / 140.0f,
				0.26f, 0.44f, 0.28f, 1.0f);
		}
		else
		{
			re.DrawFillRGBAlpha (bx + 3, by + 3, bw - 6, bh - 6, 0.11f, 0.24f, 0.12f, 0.96f);
		}
		VomFontDrawCentered (VOM_FONT_TITLING, bx + 8, by + 3, bw - 16, bh - 6, notice, 12.6f, col_green, 1.0f, true);
	}
	else
	{
		int by = py + 88;
		int bh = 24;
		int gap = 6;
		int total_w = pw - 28;
		int usable = total_w - gap * 2;
		int bw1 = (usable * 30) / 100;
		int bw2 = (usable * 29) / 100;
		int bw3 = usable - bw1 - bw2;
		int x1 = px + 14;
		int x2 = x1 + bw1 + gap;
		int x3 = x2 + bw2 + gap;
		qboolean can_vote = (cl_vote.status == KP_VSTAT_ACTIVE && cl_vote.my_vote == KP_VOTE_NONE);
		char yes_lbl[28], no_lbl[28], abs_lbl[28];

		CL_Vote_FormatSlotHudButton (CL_VKEY_YES,     "YES",     yes_lbl, sizeof(yes_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_NO,      "NO",      no_lbl,  sizeof(no_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_ABSTAIN, "ABSTAIN", abs_lbl, sizeof(abs_lbl));

		VomDrawHudVoteSwitch (x1, by, bw1, bh, yes_lbl,
			cl_vote.my_vote == KP_VOTE_YES,     can_vote, tint_yes);
		VomDrawHudVoteSwitch (x2, by, bw2, bh, no_lbl,
			cl_vote.my_vote == KP_VOTE_NO,      can_vote, tint_no);
		VomDrawHudVoteSwitch (x3, by, bw3, bh, abs_lbl,
			cl_vote.my_vote == KP_VOTE_ABSTAIN, can_vote, tint_abs);
	}

	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (1.0f);
}
