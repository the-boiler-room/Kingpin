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
#include "cl_vote.h"

#include <ctype.h>

extern float	SCR_ConScale (void);
extern float	SCR_HudScale (void);
extern float	SCR_GuiScale (void);
extern qboolean	CL_KPX_IsCrashMode (void);
extern int		con_chat_top_y;		/* console.c: top pixel Y of active lower-left chat block */

static float CL_Vote_MenuScale (void)
{
	static cvar_t *cv_menusize = NULL;
	static cvar_t *cv_hudsize = NULL;

	if (!cv_menusize)
		cv_menusize = Cvar_Get ("menusize", "0", CVAR_ARCHIVE);
	if (!cv_hudsize)
		cv_hudsize = Cvar_Get ("hudsize", "5", CVAR_ARCHIVE);
	return KP_Vote_ComputeMenuScale (viddef.width, viddef.height,
		cv_menusize ? cv_menusize->value : 0.0f,
		cv_hudsize ? cv_hudsize->value : 5.0f,
		re.Set2DScale != NULL ? 1 : 0);
}

static float CL_Vote_HudScale (int panel_w, int panel_h)
{
	return KP_Vote_ComputeHudPanelScale (viddef.width, viddef.height,
		SCR_GuiScale (), panel_w, panel_h, re.Set2DScale != NULL ? 1 : 0);
}

typedef enum
{
	VMENU_MAIN = 0,
	VMENU_MAP = 1,
	VMENU_KICK = 2,
	VMENU_SERVER = 3,
	VMENU_BOTS = 4,
	VMENU_SETTINGS = 5,
	VMENU_BOTDBG = 6,
	VMENU_ADDBOT = 7
} vote_menu_screen_t;

#define KP_VOTE_MAX_SETTINGS	128
#define KP_VOTE_MAX_BOTDBG_BTNS	48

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

	/* Click debounce to prevent accidental double-clicks bleeding into submenus */
	int				last_click_ms;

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
		Com_sprintf (out, (int)out_sz, "%s %s", klbl, action_text);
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

static void VoteDrawBox (int x, int y, int w, int h,
	float r, float g, float b, float a,
	float br, float bg, float bb, float ba)
{
	re.DrawFillRGBAlpha (x, y, w, h, r, g, b, a);
	if (w >= 12 && h >= 10)
	{
		float lum = r * 0.30f + g * 0.59f + b * 0.11f;
		if (lum < 0.065f)
		{
			/* Recessed dark ink well: subtle top inner drop-shadow */
			re.DrawFillRGBAlpha (x + 1, y + 1, w - 2, 2, 0.0f, 0.0f, 0.0f, 0.48f);
		}
		else
		{
			/* Tactile Kingpin button/card: warm upper glint & dark letterpress lower edge */
			re.DrawFillRGBAlpha (x + 1, y + 1, w - 2, 1, 1.00f, 0.90f, 0.66f, 0.18f);
			re.DrawFillRGBAlpha (x + 1, y + h - 2, w - 2, 1, 0.0f, 0.0f, 0.0f, 0.36f);
		}
	}
	if (ba > 0.0f)
	{
		re.DrawFillRGBAlpha (x, y, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + h - 1, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + 1, 1, h - 2, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x + w - 1, y + 1, 1, h - 2, br, bg, bb, ba);
	}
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

/* Crisp 3x3 Art Deco diamond accent pip */
static void VoteDrawDiamondPip (int cx, int cy, float r, float g, float b, float a)
{
	re.DrawFillRGBAlpha (cx, cy - 1, 1, 3, r, g, b, a);
	re.DrawFillRGBAlpha (cx - 1, cy, 1, 1, r, g, b, a);
	re.DrawFillRGBAlpha (cx + 1, cy, 1, 1, r, g, b, a);
}

/* Non-overlapping 5-rect fill of Option 7's 3-tier Radio City stepped marquee crown + notched body */
static void VoteDrawMarqueeSilhouetteFill (int x, int y, int w, int h, int n,
	int crown_y, int step_y, int cw_top, int cw_mid,
	float r, float g, float b, float a)
{
	int cx = x + w / 2;

	if (w <= n * 2 || h <= n * 2)
		return;
	if (cw_top > 0 && step_y > crown_y)
		re.DrawFillRGBAlpha (cx - cw_top / 2, crown_y, cw_top, step_y - crown_y, r, g, b, a);
	if (cw_mid > 0 && y > step_y)
		re.DrawFillRGBAlpha (cx - cw_mid / 2, step_y, cw_mid, y - step_y, r, g, b, a);
	re.DrawFillRGBAlpha (x + n, y, w - n * 2, n, r, g, b, a);
	re.DrawFillRGBAlpha (x, y + n, w, h - n * 2, r, g, b, a);
	re.DrawFillRGBAlpha (x + n, y + h - n, w - n * 2, n, r, g, b, a);
}

/* Exact 20-vertex continuous stepped silhouette outline (zero corner gaps, zero double-blended pixels) */
static void VoteDrawMarqueeOutline (int x, int y, int w, int h, int n,
	int crown_y, int step_y, int cw_top, int cw_mid, int inset,
	float r, float g, float b, float a)
{
	int bx0 = x + inset;
	int bx1 = x + w - 1 - inset;
	int by0 = y + inset;
	int by1 = y + h - 1 - inset;
	int cx = x + w / 2;
	int t1x0 = cx - cw_top / 2 + inset;
	int t1x1 = cx + cw_top / 2 - 1 - inset;
	int t2x0 = cx - cw_mid / 2 + inset;
	int t2x1 = cx + cw_mid / 2 - 1 - inset;
	int cy0 = crown_y + inset;
	int sy0 = step_y + inset;

	if (bx1 - bx0 <= n * 2 + 2 || by1 - by0 <= n * 2 + 2)
		return;
	if (t1x1 <= t1x0 + 2 || t2x0 >= t1x0 || t2x1 <= t1x1)
		return;

	/* Tier 1 crown top & vertical drops */
	re.DrawFillRGBAlpha (t1x0, cy0, t1x1 - t1x0 + 1, 1, r, g, b, a);
	if (sy0 > cy0)
	{
		re.DrawFillRGBAlpha (t1x0, cy0 + 1, 1, sy0 - cy0, r, g, b, a);
		re.DrawFillRGBAlpha (t1x1, cy0 + 1, 1, sy0 - cy0, r, g, b, a);
	}
	/* Tier 2 crown shoulder ledges & vertical drops to main body */
	re.DrawFillRGBAlpha (t2x0, sy0, t1x0 - t2x0, 1, r, g, b, a);
	re.DrawFillRGBAlpha (t1x1 + 1, sy0, t2x1 - t1x1, 1, r, g, b, a);
	if (by0 > sy0)
	{
		re.DrawFillRGBAlpha (t2x0, sy0 + 1, 1, by0 - sy0, r, g, b, a);
		re.DrawFillRGBAlpha (t2x1, sy0 + 1, 1, by0 - sy0, r, g, b, a);
	}
	/* Main body left & right top shoulder rails */
	if (t2x0 > bx0 + n)
		re.DrawFillRGBAlpha (bx0 + n, by0, t2x0 - (bx0 + n), 1, r, g, b, a);
	if (bx1 - n > t2x1)
		re.DrawFillRGBAlpha (t2x1 + 1, by0, (bx1 - n) - t2x1, 1, r, g, b, a);

	/* 4 stepped corner notches */
	/* Top-left */
	re.DrawFillRGBAlpha (bx0 + n, by0 + 1, 1, n, r, g, b, a);
	re.DrawFillRGBAlpha (bx0, by0 + n, n, 1, r, g, b, a);
	/* Top-right */
	re.DrawFillRGBAlpha (bx1 - n, by0 + 1, 1, n, r, g, b, a);
	re.DrawFillRGBAlpha (bx1 - n + 1, by0 + n, n, 1, r, g, b, a);
	/* Left & right vertical body rails */
	re.DrawFillRGBAlpha (bx0, by0 + n + 1, 1, (by1 - n) - (by0 + n), r, g, b, a);
	re.DrawFillRGBAlpha (bx1, by0 + n + 1, 1, (by1 - n) - (by0 + n), r, g, b, a);
	/* Bottom-left */
	re.DrawFillRGBAlpha (bx0 + 1, by1 - n, n, 1, r, g, b, a);
	re.DrawFillRGBAlpha (bx0 + n, by1 - n + 1, 1, n, r, g, b, a);
	/* Bottom-right */
	re.DrawFillRGBAlpha (bx1 - n, by1 - n, n, 1, r, g, b, a);
	re.DrawFillRGBAlpha (bx1 - n, by1 - n + 1, 1, n, r, g, b, a);
	/* Bottom horizontal rail */
	re.DrawFillRGBAlpha (bx0 + n + 1, by1, (bx1 - n) - (bx0 + n) - 1, 1, r, g, b, a);
}

/* Option 7: Stepped Art Deco Marquee Crown panel (3-tier crown, smoked cardstock, oxblood inlay, double brass rails) */
static void VoteDrawMarqueePanel (int x, int y, int w, int h, int n,
	int crown_y, int step_y, int cw_top, int cw_mid, int header_h,
	qboolean full_crown_inlay, float alpha)
{
	int cx = x + w / 2;
	int pw = 0, ph = 0;

	/* Two-pass soft stepped outer drop shadow */
	VoteDrawMarqueeSilhouetteFill (x + 3, y + 4, w, h, n,
		crown_y + 4, step_y + 4, cw_top, cw_mid, 0.0f, 0.0f, 0.0f, 0.34f * alpha);
	VoteDrawMarqueeSilhouetteFill (x + 5, y + 7, w, h, n,
		crown_y + 7, step_y + 7, cw_top, cw_mid, 0.0f, 0.0f, 0.0f, 0.20f * alpha);

	/* Smoked obsidian/espresso cardstock outer silhouette flange */
	VoteDrawMarqueeSilhouetteFill (x, y, w, h, n,
		crown_y, step_y, cw_top, cw_mid, 0.058f, 0.044f, 0.033f, 0.97f * alpha);

	/* Weathered cardstock interior cleanly inset inside the stepped corner notches */
	if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
		re.DrawGetPicSize (&pw, &ph, "/pics/kpx_vote_paper.tga");
	if (pw > 0 && ph > 0)
		re.DrawStretchPicAlpha (x + n, y + n, w - n * 2, h - n * 2, "/pics/kpx_vote_paper.tga", alpha);
	else
		re.DrawFillRGBAlpha (x + n, y + n, w - n * 2, h - n * 2, 0.085f, 0.066f, 0.049f, 0.95f * alpha);

	/* Stepped weathered crimson-oxblood marquee crown inlay */
	if (full_crown_inlay)
	{
		int cw_p = 0, ch_p = 0;
		int cr_x = cx - cw_mid / 2 + 4;
		int cr_y = crown_y + 4;
		int cr_w = cw_mid - 8;
		int cr_h = (y + header_h) - cr_y;

		if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
			re.DrawGetPicSize (&cw_p, &ch_p, "/pics/kpx_vote_crown.tga");
		if (cw_p > 0 && ch_p > 0 && cr_w > 0 && cr_h > 0)
		{
			re.DrawStretchPicAlpha (cr_x, cr_y, cr_w, cr_h, "/pics/kpx_vote_crown.tga", 0.99f * alpha);
		}
		else if (cr_w > 0 && cr_h > 0)
		{
			int t1_h = (step_y + 4) - cr_y;
			if (t1_h > 0 && cw_top > 8)
				re.DrawFillRGBAlpha (cx - cw_top / 2 + 4, cr_y, cw_top - 8, t1_h, 0.40f, 0.084f, 0.060f, 0.96f * alpha);
			if (y + header_h > step_y + 4)
				VoteDrawVertGradRect (cr_x, step_y + 4, cr_w, (y + header_h) - (step_y + 4),
					0.46f, 0.098f, 0.070f, 0.97f * alpha,
					0.26f, 0.052f, 0.038f, 0.97f * alpha);
		}
	}
	else
	{
		/* Compact HUD toast crest: oxblood fill inside miniature stepped crown */
		int t1_h = (step_y + 2) - (crown_y + 2);
		int t2_h = (y + 3) - (step_y + 2);
		if (t1_h > 0 && cw_top > 6)
			re.DrawFillRGBAlpha (cx - cw_top / 2 + 3, crown_y + 2, cw_top - 6, t1_h, 0.42f, 0.088f, 0.062f, 0.96f * alpha);
		if (t2_h > 0 && cw_mid > 6)
			re.DrawFillRGBAlpha (cx - cw_mid / 2 + 3, step_y + 2, cw_mid - 6, t2_h, 0.36f, 0.074f, 0.054f, 0.96f * alpha);
	}

	/* Outer dark letterpress ink rim */
	VoteDrawMarqueeOutline (x, y, w, h, n, crown_y, step_y, cw_top, cw_mid, 0,
		0.055f, 0.035f, 0.024f, 0.98f * alpha);
	/* Primary antique-brass stepped Art Deco perimeter rail */
	VoteDrawMarqueeOutline (x, y, w, h, n, crown_y, step_y, cw_top, cw_mid, 2,
		0.91f, 0.71f, 0.32f, 0.96f * alpha);
	/* Recessed inner dark ink groove framing the crown & body */
	if (n >= 4)
	{
		VoteDrawMarqueeOutline (x, y, w, h, n, crown_y, step_y, cw_top, cw_mid, 3,
			0.07f, 0.043f, 0.027f, 0.78f * alpha);
		/* Double-line antique-brass inner Art Deco body rail below marquee header */
		{
			int ry0 = y + header_h + 4;
			int ry1 = y + h - 5;
			int rx0 = x + 4;
			int rx1 = x + w - 5;
			int in_n = n;
			if (ry1 - ry0 > in_n + 4 && rx1 - rx0 > in_n * 2 + 4)
			{
				re.DrawFillRGBAlpha (rx0, ry0, 1, (ry1 - in_n) - ry0 + 1, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx1, ry0, 1, (ry1 - in_n) - ry0 + 1, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx0 + 1, ry1 - in_n, in_n, 1, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx0 + in_n, ry1 - in_n + 1, 1, in_n, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx1 - in_n, ry1 - in_n, in_n, 1, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx1 - in_n, ry1 - in_n + 1, 1, in_n, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
				re.DrawFillRGBAlpha (rx0 + in_n + 1, ry1, (rx1 - in_n) - (rx0 + in_n) - 1, 1, 0.74f, 0.56f, 0.23f, 0.42f * alpha);
			}
		}
	}

	if (full_crown_inlay)
	{
		/* Signature Option 7 crown top marquee brass trim bar inside Tier 1 */
		int bar_w = (cw_top * 50) / 100;
		int line_y = y + header_h;

		if (bar_w > 16)
			re.DrawFillRGBAlpha (cx - bar_w / 2, crown_y + 6, bar_w, 2, 0.91f, 0.71f, 0.32f, 0.92f * alpha);

		/* Horizontal antique-brass marquee divider separating crown from panel body */
		re.DrawFillRGBAlpha (x + 10, line_y, w - 20, 1, 0.91f, 0.71f, 0.32f, 0.96f * alpha);
		re.DrawFillRGBAlpha (x + 14, line_y + 2, w - 28, 1, 0.07f, 0.043f, 0.027f, 0.86f * alpha);
	}
}

/* Option 7 Marquee selected row: vertical oxblood gradient + brass outline + left & right gold accent bars */
static void VoteDrawSelectedRow (int x, int y, int w, int h)
{
	VoteDrawVertGradRect (x, y, w, h,
		0.541f, 0.149f, 0.102f, 0.93f,
		0.416f, 0.102f, 0.071f, 0.95f);
	re.DrawFillRGBAlpha (x, y, w, 1, 0.886f, 0.675f, 0.275f, 0.95f);
	re.DrawFillRGBAlpha (x, y + h - 1, w, 1, 0.78f, 0.57f, 0.22f, 0.92f);
	re.DrawFillRGBAlpha (x, y + 1, 1, h - 2, 0.886f, 0.675f, 0.275f, 0.92f);
	re.DrawFillRGBAlpha (x + w - 1, y + 1, 1, h - 2, 0.886f, 0.675f, 0.275f, 0.92f);
	if (h >= 5)
		re.DrawFillRGBAlpha (x + 1, y + 1, w - 2, 1, 1.00f, 0.91f, 0.66f, 0.34f);
	/* Signature Option 7 double-end antique-gold marquee accent bars */
	re.DrawFillRGBAlpha (x, y, 3, h, 0.957f, 0.761f, 0.306f, 1.00f);
	if (w >= 16)
		re.DrawFillRGBAlpha (x + w - 3, y, 3, h, 0.957f, 0.761f, 0.306f, 1.00f);
}

/* Option 7 Stepped-brass footer / action button (standard dark bronze or accent oxblood lacquer) */
static void VoteDrawButton (int x, int y, int w, int h, qboolean accent, qboolean hover)
{
	if (accent)
	{
		VoteDrawVertGradRect (x, y, w, h,
			hover ? 0.56f : 0.45f, hover ? 0.18f : 0.14f, hover ? 0.12f : 0.098f, 0.96f,
			hover ? 0.42f : 0.34f, hover ? 0.12f : 0.095f, hover ? 0.085f : 0.070f, 0.97f);
		VoteDrawBox (x, y, w, h, 0.0f, 0.0f, 0.0f, 0.0f,
			hover ? 0.96f : 0.87f, hover ? 0.76f : 0.67f, hover ? 0.32f : 0.28f, 0.96f);
	}
	else
	{
		VoteDrawVertGradRect (x, y, w, h,
			hover ? 0.26f : 0.19f, hover ? 0.19f : 0.14f, hover ? 0.12f : 0.098f, 0.95f,
			hover ? 0.19f : 0.14f, hover ? 0.14f : 0.105f, hover ? 0.09f : 0.075f, 0.96f);
		VoteDrawBox (x, y, w, h, 0.0f, 0.0f, 0.0f, 0.0f,
			hover ? 0.92f : 0.64f, hover ? 0.71f : 0.48f, hover ? 0.30f : 0.23f, 0.92f);
	}
	/* Warm inner top catchlight & subtle brass stepped corner ticks */
	if (w >= 14 && h >= 10)
	{
		float tr = accent || hover ? 0.96f : 0.84f;
		float tg = accent || hover ? 0.78f : 0.64f;
		float tb = accent || hover ? 0.34f : 0.28f;
		re.DrawFillRGBAlpha (x + 2, y + 1, w - 4, 1, 1.00f, 0.90f, 0.66f, 0.28f);
		re.DrawFillRGBAlpha (x + 2, y + h - 2, w - 4, 1, 0.0f, 0.0f, 0.0f, 0.46f);
		re.DrawFillRGBAlpha (x + 1, y + 1, 2, 1, tr, tg, tb, 0.90f);
		re.DrawFillRGBAlpha (x + w - 3, y + 1, 2, 1, tr, tg, tb, 0.90f);
		re.DrawFillRGBAlpha (x + 1, y + h - 2, 2, 1, tr, tg, tb, 0.90f);
		re.DrawFillRGBAlpha (x + w - 3, y + h - 2, 2, 1, tr, tg, tb, 0.90f);
	}
}

/* Option 7 Recessed proportional antique-brass scrollbar */
static void VoteDrawScrollbar (int x, int y, int w, int h, int scroll, int vis_rows, int total_items)
{
	int max_scroll = total_items - vis_rows;
	int inner_h = h - 2;
	int thumb_h, thumb_y;

	if (total_items <= vis_rows || inner_h < 8)
		return;
	thumb_h = (inner_h * vis_rows) / total_items;
	if (thumb_h < 14)
		thumb_h = 14;
	if (thumb_h > inner_h)
		thumb_h = inner_h;
	thumb_y = y + 1 + (max_scroll > 0 ? ((inner_h - thumb_h) * scroll) / max_scroll : 0);

	/* Dark recessed track with antique-bronze border */
	VoteDrawBox (x, y, w, h, 0.071f, 0.055f, 0.043f, 0.88f, 0.243f, 0.188f, 0.118f, 0.70f);
	/* Beveled antique-brass thumb */
	re.DrawFillRGBAlpha (x + 1, thumb_y, w - 2, thumb_h, 0.729f, 0.541f, 0.227f, 0.95f);
	re.DrawFillRGBAlpha (x + 1, thumb_y, w - 2, 1, 0.949f, 0.800f, 0.463f, 0.94f);
	re.DrawFillRGBAlpha (x + 1, thumb_y, 1, thumb_h, 0.949f, 0.800f, 0.463f, 0.72f);
	re.DrawFillRGBAlpha (x + 1, thumb_y + thumb_h - 1, w - 2, 1, 0.08f, 0.05f, 0.02f, 0.82f);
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

static void CL_Vote_RebuildKickList (void)
{
	int max_c = CL_MAX_CLIENTS ();
	int i;

	if (max_c > MAX_CLIENTS)
		max_c = MAX_CLIENTS;
	cl_vote.kick_count = 0;

	for (i = 0; i < max_c; i++)
	{
		if (i == cl.playernum)
			continue;
		if (cl.clientinfo[i].name[0])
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

static void CL_Vote_CastChoice (int choice)
{
	if (cl_vote.status != KP_VSTAT_ACTIVE)
		return;
	if (cl_vote.my_vote != KP_VOTE_NONE)
		return;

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
	if (Com_ServerState () != 0 && Cvar_FindVar ("jb_min_players") != NULL)
	{
		cl_vote.bot_state_known = true;
		return true;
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
	VBOT_MODE = 0,
	VBOT_COUNT_NUM = 1,
	VBOT_CMD = 2,
	VBOT_SKILL_BTNS = 3,
	VBOT_CHAT_TOGGLE = 4,
	VBOT_ADDBOT = 5
} vote_bot_kind_t;

typedef struct
{
	const char		*label;
	const char		*sub;
	const char		*cmd;
	vote_bot_kind_t	kind;
	int				mode_wire;	/* 0/1/2 for VBOT_MODE, -1 otherwise */
} vote_bot_item_t;

static const vote_bot_item_t s_vote_bot_items[] = {
	{ "Bot Mode: Off",              "Remove all bots until all human players leave",                     "cmd vote nobots\n",   VBOT_MODE,        1 },
	{ "Bot Mode: On (Auto-Fill)",   "Auto-fill maps up to recommended player counts",                    "cmd vote bots\n",     VBOT_MODE,        0 },
	{ "Bot Mode: Level Teams",      "Only spawn bots to balance uneven teams (0 bots when even)",        "cmd vote levelbots\n",VBOT_MODE,        2 },
	{ "Bot Count",                  "Target players (0 = Auto)",                                         NULL,                  VBOT_COUNT_NUM,  -1 },
	{ "More Bots (+2)",             "Vote to increase target bot count on this server",                  "cmd vote morebots\n", VBOT_CMD,        -1 },
	{ "Fewer Bots (-2)",            "Vote to decrease target bot count on this server",                  "cmd vote lessbots\n", VBOT_CMD,        -1 },
	{ "Add Specific Bot",           "Search and summon any bot persona (incl. manual-only)",             NULL,                  VBOT_ADDBOT,     -1 },
	{ "Bot Skill",                  "Choose bot difficulty tier",                                        NULL,                  VBOT_SKILL_BTNS, -1 },
	{ "Bot Chat",                   "Toggle bot banter and team radio chatter",                          NULL,                  VBOT_CHAT_TOGGLE,-1 }
};
#define NUM_VOTE_BOT_ITEMS ((int)(sizeof(s_vote_bot_items) / sizeof(s_vote_bot_items[0])))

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
	/* Match limits & physics */
	{ "map_timelimit",         "Map Time Limit",           "Map minutes (0 = Unlimited)",                     NULL,                                           VSET_NUMERIC, "30",  "min", 1,   180,    1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "timelimit",             "Round Time Limit",         "Round minutes (0 = Unlimited)",                   NULL,                                           VSET_NUMERIC, "4",   "min", 1,   30,     1, 0, { NULL }, { NULL }, VMODE_CRASH },
	{ "timelimit",             "Time Limit",               "Minutes (0 = Unlimited)",                         NULL,                                           VSET_NUMERIC, "20",  "min", 1,   180,    1, 0, { NULL }, { NULL }, VMODE_NONCRASH },
	{ "cashlimit",             "Bagman Cash Limit",        "Dollars (0 = Unlimited)",                         NULL,                                           VSET_NUMERIC, "0",   "$",   100, 100000, 1, 0, { NULL }, { NULL }, VMODE_BM },
	{ "fraglimit",             "Frag Limit",               "Frags (0 = Unlimited)",                           NULL,                                           VSET_NUMERIC, "0",   "",    1,   500,    1, 0, { NULL }, { NULL }, VMODE_DM | VMODE_TDM },
	{ "sv_gravity",            "Gravity",                  "Gravity (50..2000, default 800)",                 NULL,                                           VSET_NUMERIC, "800", "",    50,  2000,   0, 0, { NULL }, { NULL }, VMODE_ALL },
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
	{ "g_unrestricted_keys",   "Unrestricted Mapper Keys", "Allow extended mapper key/values (e.g. heal triggers)","Enforce legacy mapper key clamps",        VSET_TOGGLE,  "1",   "",    0,   1,      1, 0, { NULL }, { NULL }, VMODE_ALL }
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
		return VMODE_CRASH;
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

static void CL_Vote_FormatNumericCurrent (const vote_setting_def_t *s, char *out, int out_sz)
{
	char raw[32];
	int val;

	CL_Vote_GetLiveCvarStr (s->cvar, s->fallback, raw, sizeof(raw));
	val = atoi (raw);
	if (s->allow_zero && val <= 0)
		Com_sprintf (out, out_sz, "Now: Unlim");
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
			if (s->allow_zero)
				Com_sprintf (cl_vote.num_err, sizeof(cl_vote.num_err), "Enter 0 (Unlimited) or %d..%d", s->min_val, s->max_val);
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

static int CL_Vote_MainItemCount (void)
{
	return cl_vote.botdbg_allowed ? 8 : 7;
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
	Com_Printf ("  vote botskill <easy|casual|normal|hard|brutal> | botcount <n|default>\n");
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
	const char *arg = (Cmd_Argc () >= 2) ? Cmd_Argv (1) : "start";
	int i;

	if (Q_stricmp (arg, "clear") == 0)
	{
		cl_vote.local_sim = false;
		cl_vote.status = KP_VSTAT_IDLE;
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
		cl_vote.botdbg_allowed = true;
		cl_vote.botdbg_mask = 0x0FFFu;
		cl_vote.botdbg_hud = true;
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_BOTDBG;
		cl_vote.sel = 0;
		return;
	}

	if (Q_stricmp (arg, "settings") == 0)
	{
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_SETTINGS;
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		CL_Vote_RebuildFilteredSettings ();
		return;
	}

	if (Q_stricmp (arg, "bots") == 0)
	{
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_BOTS;
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
		return;
	}

	if (Q_stricmp (arg, "maps") == 0)
	{
		CL_Vote_OpenMenu ();
		cl_vote.screen = VMENU_MAP;
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		cl_vote.maps_ready = true;
		cl_vote.maps_have_server_plays = true;
		if (cl_vote.map_count < 4)
		{
			static const struct { const char *bsp; const char *title; int plays; } sample_maps[] = {
				{ "team_arabian",     "Arabian Nights",     14 },
				{ "team_fucked_2018", "Team Fucked 2018",   47 },
				{ "team_pv",          "Poisonville",        29 },
				{ "team_rc",          "Radio City",         63 },
				{ "team_sr",          "Skid Row",           35 },
				{ "team_sy",          "Shipyard",           19 },
				{ "team_up",          "Uptown",              8 }
			};
			cl_vote.map_count = 0;
			for (i = 0; i < (int)(sizeof(sample_maps) / sizeof(sample_maps[0])); i++)
			{
				kp_vote_map_t *m = &cl_vote.maps[cl_vote.map_count++];
				memset (m, 0, sizeof(*m));
				VoteCopyStr (m->bsp, sample_maps[i].bsp, sizeof(m->bsp));
				VoteCopyStr (m->title, sample_maps[i].title, sizeof(m->title));
				m->plays = sample_maps[i].plays;
			}
		}
		CL_Vote_RebuildFilteredMaps ();
		return;
	}

	if (Q_stricmp (arg, "server") == 0)
	{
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
	cl_vote.bot_skill_sel = 2;					/* Normal */
	cl_vote.bot_skill_hover = -1;
	cl_vote.set_choice_sel = 1;					/* Per Map */
	cl_vote.set_choice_hover = -1;
	cl_vote.num_edit_idx = -1;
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
	cl_vote.screen = VMENU_MAIN;
	cl_vote.sel = 0;
	cl_vote.scroll = 0;
	cl_vote.filter[0] = 0;
	cl_vote.filter_len = 0;
	cl_vote.last_click_ms = 0;
	cl_vote.bot_skill_hover = -1;
	cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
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
	cl_vote.menu_open = false;
	cl_vote.cursor_draw_custom = false;
	cl_vote.bot_skill_hover = -1;
	cl_vote.set_choice_hover = -1;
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

/* ---- Geometry helper shared by drawing and mouse hit-testing ---- */

typedef struct
{
	int vw, vh;
	int mx, my, mw, mh;
	int crown_y, crown_step_y;
	int crown_top_w, crown_mid_w;
	int header_h;
	int list_x, list_y, list_w, list_h;
	int row_h;
	int vis_rows;
	int filter_x, filter_y, filter_w, filter_h;
	int clear_x, clear_y, clear_w, clear_h;
	int back_x, back_y, back_w, back_h;
	int refresh_x, refresh_y, refresh_w, refresh_h;
	int sort_x, sort_y, sort_w, sort_h;
} vote_layout_t;

static void CL_Vote_GetLayout (vote_layout_t *L)
{
	const int crown_rise = 18;
	const int tier1_h = 9;
	float ui_s = CL_Vote_MenuScale ();
	if (ui_s < 1.0f)
		ui_s = 1.0f;

	L->vw = (int)(viddef.width / ui_s);
	L->vh = (int)(viddef.height / ui_s);

	L->mw = (cl_vote.screen == VMENU_BOTDBG || cl_vote.screen == VMENU_SETTINGS) ? 484
		: (cl_vote.screen == VMENU_BOTS) ? 470
		: (cl_vote.screen == VMENU_SERVER) ? 460
		: (cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_ADDBOT) ? 440 : 420;
	if (L->mw > L->vw - 16)
		L->mw = L->vw - 16;
	L->mh = (cl_vote.screen == VMENU_BOTDBG) ? 336
		: ((cl_vote.screen == VMENU_SETTINGS || cl_vote.screen == VMENU_BOTS) ? 324 : 316);
	if (L->mh > L->vh - crown_rise - 16)
		L->mh = L->vh - crown_rise - 16;
	if (L->mh < 180)
		L->mh = 180;

	L->mx = (L->vw - L->mw) / 2;
	L->my = (L->vh - (L->mh + crown_rise)) / 2 + crown_rise;
	if (L->my < crown_rise + 6)
		L->my = crown_rise + 6;
	L->crown_y = L->my - crown_rise;
	L->crown_step_y = L->crown_y + tier1_h;
	L->crown_top_w = ((L->mw * 41) / 100) & ~1;
	L->crown_mid_w = ((L->mw * 53) / 100) & ~1;
	L->header_h = 22;

	L->filter_x = L->mx + 12;
	L->filter_y = L->my + L->header_h + 8;
	L->filter_w = L->mw - 24;
	L->filter_h = 18;

	L->clear_w = 34;
	L->clear_h = 14;
	L->clear_x = L->filter_x + L->filter_w - L->clear_w - 3;
	L->clear_y = L->filter_y + 2;

	L->back_w = 56;
	L->back_h = 16;
	L->back_x = L->mx + 12;
	L->back_y = L->my + L->mh - L->back_h - 7;

	L->refresh_w = 56;
	L->refresh_h = 16;
	L->refresh_x = L->back_x + L->back_w + 6;
	L->refresh_y = L->back_y;

	L->sort_w = 68;
	L->sort_h = 16;
	L->sort_x = L->mx + L->mw - 12 - L->sort_w;
	L->sort_y = L->back_y;

	L->list_x = L->mx + 12;
	L->list_w = L->mw - 24;
	if (cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS || cl_vote.screen == VMENU_ADDBOT)
	{
		L->list_y = L->filter_y + L->filter_h + 18;
		L->row_h = (cl_vote.screen == VMENU_SETTINGS) ? 18 : 15;
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		L->list_y = L->my + L->header_h + 14;
		L->row_h = 18;
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		L->list_y = L->my + L->header_h + 14;
		L->row_h = 24;
	}
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		L->list_y = L->my + L->header_h + 6;
		L->row_h = 16;
	}
	else
	{
		int nmain = CL_Vote_MainItemCount ();
		L->list_y = L->my + L->header_h
			+ (!cl_vote.server_allow_vote ? 26 : (cl_vote.status == KP_VSTAT_ACTIVE ? 64 : 12));
		L->row_h = (nmain >= 8 && cl_vote.status == KP_VSTAT_ACTIVE) ? 24 : 26;
	}
	L->list_h = (L->back_y - 8) - L->list_y;
	if (L->list_h < L->row_h)
		L->list_h = L->row_h;
	L->vis_rows = L->list_h / L->row_h;
	if (L->vis_rows < 1)
		L->vis_rows = 1;
}

static void CL_Vote_GetBotSkillBtnRect (const vote_layout_t *L, int list_inner_w, int ry, int tier,
	int *bx, int *by, int *bw, int *bh)
{
	int x0 = L->list_x + 90;
	int right = L->list_x + list_inner_w - 6;
	int gap = 4;
	int avail = right - x0;
	int w = (avail - gap * (KP_VOTE_BOTSKILL_COUNT - 1)) / KP_VOTE_BOTSKILL_COUNT;
	int h = L->row_h - 6;

	if (w < 24) w = 24;
	if (h < 12) h = 12;
	*bx = x0 + tier * (w + gap);
	*bw = (tier == KP_VOTE_BOTSKILL_COUNT - 1) ? (right - *bx) : w;
	if (*bw < 24) *bw = 24;
	*bh = h;
	*by = ry + (L->row_h - h) / 2;
}

static void CL_Vote_GetSettingChoiceBtnRect (const vote_layout_t *L, int list_inner_w, int ry,
	const vote_setting_def_t *s, int idx, int *bx, int *by, int *bw, int *bh)
{
	int x0 = L->list_x + 180;
	int right = L->list_x + list_inner_w - 4;
	int gap = 4;
	int avail = right - x0;
	int count = (s && s->choice_count > 0) ? s->choice_count : 1;
	int widths[4];
	int total_w = 0, i, cur_x;
	int h = L->row_h - 4;

	if (count > 4) count = 4;
	for (i = 0; i < count; i++)
	{
		const char *lbl = (s && s->choice_labels[i]) ? s->choice_labels[i] : "";
		int need = (int)strlen (lbl) * 7 + 12;
		if (need < 36) need = 36;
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

	if (h < 12) h = 12;
	cur_x = x0;
	for (i = 0; i < idx && i < count; i++)
		cur_x += widths[i] + gap;
	*bx = cur_x;
	*bw = (idx == count - 1) ? (right - cur_x) : widths[idx];
	if (*bw < 28) *bw = 28;
	*bh = h;
	*by = ry + (L->row_h - h) / 2;
}

static void CL_Vote_GetSettingsNumRects (const vote_layout_t *L, int list_inner_w, int ry,
	int *in_x, int *in_y, int *in_w, int *in_h,
	int *btn_x, int *btn_y, int *btn_w, int *btn_h)
{
	int right = L->list_x + list_inner_w - 4;
	int bw = 54;
	int iw = 92;
	int h = L->row_h - 4;

	if (h < 12) h = 12;
	*btn_w = bw;
	*btn_x = right - bw;
	*btn_y = ry + (L->row_h - h) / 2;
	*btn_h = h;

	*in_w = iw;
	*in_x = *btn_x - 4 - iw;
	*in_y = *btn_y;
	*in_h = h;
}

static void CL_Vote_GetBotCountNumRects (const vote_layout_t *L, int list_inner_w, int ry,
	int *in_x, int *in_y, int *in_w, int *in_h,
	int *btn_x, int *btn_y, int *btn_w, int *btn_h)
{
	int right = L->list_x + list_inner_w - 6;
	int bw = 54;
	int iw = 88;
	int h = L->row_h - 8;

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
	int x0 = L->mx + 10;
	int iw = L->mw - 20;
	int y = L->my + L->header_h + 6;
	int gap = 4;
	int i;

	/* Row 0: Presets + Target + Debug HUD */
	{
		int bw_all = 64, bw_none = 68, bw_show = 104, bw_hud = 82;
		int bw_tgt = iw - (bw_all + bw_none + bw_show + bw_hud + gap * 4);
		int cx = x0;
		if (bw_tgt < 92) bw_tgt = 92;
		BotDbgAddBtn (btns, &n, cx, y, bw_all, 16, BDBG_PRESET, 0, "all", "Enable All");
		cx += bw_all + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_none, 16, BDBG_PRESET, 0, "none", "Disable All");
		cx += bw_none + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_show, 16, BDBG_PRESET, 0, "showcase", "Peaceful Showcase");
		cx += bw_show + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw_tgt, 16, BDBG_TARGET, 0, NULL, s_botdbg_target_labels[cl_vote.botdbg_target & 3]);
		cx += bw_tgt + gap;
		BotDbgAddBtn (btns, &n, cx, y, iw - (cx - x0), 16, BDBG_HUD, 0, NULL,
			cl_vote.botdbg_hud ? "[x] Debug HUD" : "[ ] Debug HUD");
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
			int by = y + row * 14;
			qboolean on = ((cl_vote.botdbg_mask & (1u << i)) != 0);
			char lbl[44];
			Com_sprintf (lbl, sizeof(lbl), "[%c] %s", on ? 'x' : ' ', s_botdbg_bit_names[i]);
			BotDbgAddBtn (btns, &n, bx, by, cw, 13, BDBG_BIT, i, NULL, lbl);
		}
	}
	y += 7 * 14 + 4;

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
		BotDbgAddBtn (btns, &n, cx, y, bw6, 15, BDBG_DO, 0, "nextweap", "Next Weap"); cx += bw6 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 + 14, 15, BDBG_WEAP_CYCLE, 0, NULL, wlbl); cx += bw6 + 14 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 - 6, 15, BDBG_WEAP_GIVE, 0, NULL, "Give Weap"); cx += bw6 - 6 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw6 - 4, 15, BDBG_DO, 0, "crouch", "Crouch"); cx += bw6 - 4 + gap;
		BotDbgAddBtn (btns, &n, cx, y, iw - (cx - x0), 15, BDBG_DO, 0, "jump", "Jump");

		y += 17;
		{
			int bw4 = (iw - gap * 3) / 4;
			cx = x0;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "fire", "Fire Burst"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "grenade", "Throw Grenade"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, bw4, 15, BDBG_DO, 0, "taunt", "Voice Taunt"); cx += bw4 + gap;
			BotDbgAddBtn (btns, &n, cx, y, iw - (cx - x0), 15, BDBG_PACE_CYCLE, 0, NULL, plbl);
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
		BotDbgAddBtn (btns, &n, cx, y, iw - (cx - x0), 15, BDBG_DO, 0, "gotocash", "Go To Cash Drop");
	}
	y += 19;

	/* Section 4: Ragdoll & Placement QA */
	if (out_sec_y) out_sec_y[3] = y;
	y += 10;
	{
		int bw5 = (iw - gap * 4) / 5;
		int cx = x0;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill bullet", "Kill (Bullet)"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill shotgun", "Kill (Shotgun)"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "kill rocket", "Kill (Rocket)"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, bw5, 15, BDBG_DO, 0, "hurt 50", "Hurt -50 HP"); cx += bw5 + gap;
		BotDbgAddBtn (btns, &n, cx, y, iw - (cx - x0), 15, BDBG_DO, 0, "tphere", "Teleport Here");
	}

	*out_count = n;
}

static qboolean PtInRect (float px, float py, int rx, int ry, int rw, int rh)
{
	return (px >= (float)rx && px < (float)(rx + rw) && py >= (float)ry && py < (float)(ry + rh));
}

static qboolean VotePtInPanel (const vote_layout_t *L, float px, float py)
{
	int cx = L->mx + L->mw / 2;
	if (PtInRect (px, py, L->mx, L->my, L->mw, L->mh))
		return true;
	if (PtInRect (px, py, cx - L->crown_top_w / 2, L->crown_y, L->crown_top_w, L->crown_step_y - L->crown_y))
		return true;
	if (PtInRect (px, py, cx - L->crown_mid_w / 2, L->crown_step_y, L->crown_mid_w, L->my - L->crown_step_y))
		return true;
	return false;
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

static void CL_Vote_UpdateHover (void)
{
	vote_layout_t L;
	int row;

	if (!cl_vote.menu_open || !cl_vote.cursor_valid)
		return;
	CL_Vote_GetLayout (&L);

	if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0, i;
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

	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h))
	{
		row = (int)((cl_vote.cursor_y - (float)L.list_y) / (float)L.row_h);
		if (cl_vote.screen == VMENU_MAIN)
		{
			if (row >= 0 && row < CL_Vote_MainItemCount ())
				cl_vote.sel = row;
		}
		else if (cl_vote.screen == VMENU_MAP)
		{
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.filtered_count)
				cl_vote.sel = idx;
		}
		else if (cl_vote.screen == VMENU_SERVER)
		{
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.srv_filtered_count)
				cl_vote.sel = idx;
		}
		else if (cl_vote.screen == VMENU_KICK)
		{
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.kick_count)
				cl_vote.sel = idx;
		}
		else if (cl_vote.screen == VMENU_BOTS)
		{
			int idx = cl_vote.scroll + row;
			cl_vote.bot_skill_hover = -1;
			if (idx >= 0 && idx < NUM_VOTE_BOT_ITEMS)
			{
				if (!cl_vote.num_edit_active)
					cl_vote.sel = idx;
				if (s_vote_bot_items[idx].kind == VBOT_SKILL_BTNS)
				{
					int list_inner_w = (NUM_VOTE_BOT_ITEMS > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
					int ry = L.list_y + row * L.row_h;
					int t;
					for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetBotSkillBtnRect (&L, list_inner_w, ry, t, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.bot_skill_hover = t;
							cl_vote.bot_skill_sel = t;
							break;
						}
					}
				}
			}
		}
		else if (cl_vote.screen == VMENU_SETTINGS)
		{
			int idx = cl_vote.scroll + row;
			cl_vote.set_choice_hover = -1;
			if (!cl_vote.num_edit_active && idx >= 0 && idx < cl_vote.set_filtered_count)
			{
				int sidx = cl_vote.set_filtered_idx[idx];
				const vote_setting_def_t *s = &s_vote_settings[sidx];
				if (cl_vote.sel != idx && s->kind == VSET_CHOICES)
					cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s);
				cl_vote.sel = idx;
				if (s->kind == VSET_CHOICES && s->choice_count > 0)
				{
					int list_inner_w = (cl_vote.set_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
					int ry = L.list_y + row * L.row_h;
					int c;
					for (c = 0; c < s->choice_count; c++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetSettingChoiceBtnRect (&L, list_inner_w, ry, s, c, &bx, &by, &bw, &bh);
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
		else if (cl_vote.screen == VMENU_ADDBOT)
		{
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.bot_filtered_count)
				cl_vote.sel = idx;
		}
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		cl_vote.bot_skill_hover = -1;
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		cl_vote.set_choice_hover = -1;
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
	if (cl_vote.screen == VMENU_MAIN)
	{
		int close_idx = CL_Vote_MainItemCount () - 1;
		if (cl_vote.sel == close_idx)
		{
			CL_Vote_CloseMenu ();
			return;
		}
		if (cl_vote.botdbg_allowed && cl_vote.sel == 6)
		{
			cl_vote.screen = VMENU_BOTDBG;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			return;
		}
		if (!cl_vote.server_allow_vote || cl_vote.status == KP_VSTAT_ACTIVE)
			return;
		if (cl_vote.sel == 0)
		{
			cl_vote.screen = VMENU_MAP;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			CL_Vote_RebuildFilteredMaps ();
		}
		else if (cl_vote.sel == 1)
		{
			if (cl_vote.server_kpx && !cl_vote.server_allow_vote_server)
				return;
			cl_vote.screen = VMENU_SERVER;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			CL_Vote_RebuildFilteredServers (false);
			CL_Vote_RefreshServers (false);
		}
		else if (cl_vote.sel == 2)
		{
			cl_vote.screen = VMENU_KICK;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			CL_Vote_RebuildKickList ();
		}
		else if (cl_vote.sel == 3)
		{
			CL_Vote_CallRestart ();
		}
		else if (cl_vote.sel == 4)
		{
			if (!CL_Vote_ServerHasBots ())
				return;
			cl_vote.screen = VMENU_BOTS;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			cl_vote.bot_skill_sel = CL_Vote_GetBotSkillTier ();
			cl_vote.bot_skill_hover = -1;
			CL_Vote_ClearNumEdit ();
		}
		else if (cl_vote.sel == 5)
		{
			cl_vote.screen = VMENU_SETTINGS;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			cl_vote.set_choice_hover = -1;
			CL_Vote_ClearNumEdit ();
			CL_Vote_RebuildFilteredSettings ();
			if (cl_vote.set_filtered_count > 0)
			{
				const vote_setting_def_t *s0 = &s_vote_settings[cl_vote.set_filtered_idx[0]];
				if (s0->kind == VSET_CHOICES)
					cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s0);
			}
		}
	}
	else if (cl_vote.screen == VMENU_MAP)
	{
		if (cl_vote.filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.filtered_count)
		{
			int midx = cl_vote.filtered_idx[cl_vote.sel];
			CL_Vote_CallMap (cl_vote.maps[midx].bsp);
		}
	}
	else if (cl_vote.screen == VMENU_SERVER)
	{
		if (cl_vote.srv_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.srv_filtered_count)
		{
			int sidx = cl_vote.srv_filtered_idx[cl_vote.sel];
			if (sidx >= 0 && sidx < vote_server_count)
				CL_Vote_CallServer (&vote_servers[sidx]);
		}
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		if (cl_vote.kick_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.kick_count)
			CL_Vote_CallKick (cl_vote.kick_slots[cl_vote.sel]);
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS)
		{
			CL_Vote_SubmitNumEdit ();
			return;
		}
		if (cl_vote.sel >= 0 && cl_vote.sel < NUM_VOTE_BOT_ITEMS)
		{
			const vote_bot_item_t *bi = &s_vote_bot_items[cl_vote.sel];
			if (bi->kind == VBOT_MODE)
			{
				if (bi->mode_wire != CL_Vote_GetBotMode ())
					CL_Vote_CallBotMode (bi->mode_wire);
			}
			else if (bi->kind == VBOT_COUNT_NUM)
			{
				CL_Vote_StartNumEdit (VMENU_BOTS, 0);
			}
			else if (bi->kind == VBOT_ADDBOT)
			{
				CL_Vote_OpenAddBotScreen ();
			}
			else if (bi->kind == VBOT_SKILL_BTNS)
			{
				CL_Vote_CallBotSkill (cl_vote.bot_skill_sel);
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
			else if (bi->cmd)
			{
				if (!cl_vote.server_kpx && !CL_Vote_ServerSupportsLegacyVote ())
					Com_Printf ("Bot voting is not supported on this server.\n");
				else
					Cbuf_AddText ((char *)bi->cmd);
				CL_Vote_CloseMenu ();
			}
		}
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		char cv[64], val[64];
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
		if (cl_vote.bot_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.bot_filtered_count)
		{
			int bidx = cl_vote.bot_filtered_idx[cl_vote.sel];
			if (bidx >= 0 && bidx < cl_vote.bot_count)
				CL_Vote_CallAddBot (&cl_vote.bots[bidx]);
		}
	}
}

static void CL_Vote_HandleClick (void)
{
	vote_layout_t L;

	if (KP_Vote_ShouldIgnoreClick (cls.realtime, cl_vote.last_click_ms, KP_VOTE_CLICK_DEBOUNCE_MS))
		return;
	cl_vote.last_click_ms = cls.realtime;

	CL_Vote_GetLayout (&L);

	/* Clicking outside the stepped marquee panel closes it */
	if (!VotePtInPanel (&L, cl_vote.cursor_x, cl_vote.cursor_y))
	{
		CL_Vote_CloseMenu ();
		return;
	}

	/* Active vote quick-vote buttons on Main Menu */
	if (cl_vote.screen == VMENU_MAIN && cl_vote.status == KP_VSTAT_ACTIVE)
	{
		int by = L.my + L.header_h + 36;
		int bw = (L.mw - 40) / 3;
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.mx + 12, by, bw, 18))
		{
			CL_Vote_CastChoice (KP_VOTE_YES);
			CL_Vote_CloseMenu ();
			return;
		}
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.mx + 20 + bw, by, bw, 18))
		{
			CL_Vote_CastChoice (KP_VOTE_NO);
			CL_Vote_CloseMenu ();
			return;
		}
		if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.mx + 28 + bw * 2, by, bw, 18))
		{
			CL_Vote_CastChoice (KP_VOTE_ABSTAIN);
			CL_Vote_CloseMenu ();
			return;
		}
	}

	/* Filter Clear / Call Vote button on Map / Server / Settings screen */
	if (cl_vote.screen == VMENU_SETTINGS && PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.filter_x, L.filter_y, L.filter_w, L.filter_h))
	{
		CL_Vote_ClearNumEdit ();
		if (cl_vote.filter_len > 0)
		{
			char cv[64], val[64];
			int call_w = 56;
			int call_x = L.clear_x - call_w - 4;
			if (CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val))
				&& KP_Vote_IsSafeServerCvar (cv, val)
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, call_x, L.clear_y, call_w, L.clear_h))
			{
				CL_Vote_CallCvar (cv, val);
				return;
			}
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.clear_x, L.clear_y, L.clear_w, L.clear_h))
			{
				cl_vote.filter[0] = 0;
				cl_vote.filter_len = 0;
				CL_Vote_RebuildFilteredSettings ();
				return;
			}
		}
		return;
	}
	else if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_ADDBOT) && cl_vote.filter_len > 0
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.clear_x, L.clear_y, L.clear_w, L.clear_h))
	{
		cl_vote.filter[0] = 0;
		cl_vote.filter_len = 0;
		if (cl_vote.screen == VMENU_MAP)
			CL_Vote_RebuildFilteredMaps ();
		else if (cl_vote.screen == VMENU_SERVER)
			CL_Vote_RebuildFilteredServers (false);
		else
			CL_Vote_RebuildFilteredBots ();
		return;
	}

	/* Refresh button on Server screen */
	if (cl_vote.screen == VMENU_SERVER
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.refresh_x, L.refresh_y, L.refresh_w, L.refresh_h))
	{
		CL_Vote_RefreshServers (true);
		return;
	}

	/* Lower-right A - Z / Popular / Date sort cycler on Map screen */
	if (cl_vote.screen == VMENU_MAP
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sort_x, L.sort_y, L.sort_w, L.sort_h))
	{
		cl_vote.map_sort_mode = KP_Vote_NextMapSortMode (cl_vote.map_sort_mode);
		if (cl_vote.map_sort_mode == KP_MAPSORT_DATE && cl_vote.maps_ready && !cl_vote.maps_have_server_dates)
			CL_Vote_ApplyLocalMapDatesFallback ();
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		CL_Vote_RebuildFilteredMaps ();
		return;
	}

	/* Back button on sub-screens */
	if (cl_vote.screen != VMENU_MAIN
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h))
	{
		CL_Vote_ClearNumEdit ();
		if (cl_vote.screen == VMENU_ADDBOT)
		{
			cl_vote.screen = VMENU_BOTS;
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
		}
		else
		{
			cl_vote.screen = VMENU_MAIN;
		}
		cl_vote.sel = 0;
		cl_vote.scroll = 0;
		return;
	}

	/* Bot Debug / Test direct button click */
	if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0, i;
		CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
		for (i = 0; i < n; i++)
		{
			if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btns[i].x, btns[i].y, btns[i].w, btns[i].h))
			{
				cl_vote.sel = i;
				CL_Vote_ExecuteBotDbgBtn (&btns[i]);
				return;
			}
		}
		return;
	}

	/* List item click */
	if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h))
	{
		if (cl_vote.screen == VMENU_SETTINGS)
		{
			int row = (int)((cl_vote.cursor_y - (float)L.list_y) / (float)L.row_h);
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.set_filtered_count)
			{
				int sidx = cl_vote.set_filtered_idx[idx];
				const vote_setting_def_t *s = &s_vote_settings[sidx];
				cl_vote.sel = idx;
				if (s->kind == VSET_NUMERIC)
				{
					int list_inner_w = (cl_vote.set_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
					int ry = L.list_y + row * L.row_h;
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					CL_Vote_GetSettingsNumRects (&L, list_inner_w, ry,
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
						CL_Vote_StartNumEdit (VMENU_SETTINGS, sidx);
					}
				}
				else if (s->kind == VSET_CHOICES && s->choice_count > 0)
				{
					int list_inner_w = (cl_vote.set_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
					int ry = L.list_y + row * L.row_h;
					int cur_c = CL_Vote_GetSettingChoiceIdx (s);
					int c;
					CL_Vote_ClearNumEdit ();
					for (c = 0; c < s->choice_count; c++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetSettingChoiceBtnRect (&L, list_inner_w, ry, s, c, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.set_choice_sel = c;
							if (c != cur_c && s->choice_vals[c])
								CL_Vote_CallCvar (s->cvar, s->choice_vals[c]);
							return;
						}
					}
					return;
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
			int row = (int)((cl_vote.cursor_y - (float)L.list_y) / (float)L.row_h);
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < NUM_VOTE_BOT_ITEMS)
			{
				const vote_bot_item_t *bi = &s_vote_bot_items[idx];
				int list_inner_w = (NUM_VOTE_BOT_ITEMS > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
				int ry = L.list_y + row * L.row_h;
				cl_vote.sel = idx;

				if (bi->kind == VBOT_SKILL_BTNS)
				{
					int t;
					CL_Vote_ClearNumEdit ();
					for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
					{
						int bx, by, bw, bh;
						CL_Vote_GetBotSkillBtnRect (&L, list_inner_w, ry, t, &bx, &by, &bw, &bh);
						if (PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, bx, by, bw, bh))
						{
							cl_vote.bot_skill_sel = t;
							CL_Vote_CallBotSkill (t);
							return;
						}
					}
					return;
				}
				else if (bi->kind == VBOT_COUNT_NUM)
				{
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					CL_Vote_GetBotCountNumRects (&L, list_inner_w, ry,
						&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);
					if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS
						&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, btn_x, btn_y, btn_w, btn_h))
					{
						CL_Vote_SubmitNumEdit ();
					}
					else if (!(cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS))
					{
						CL_Vote_StartNumEdit (VMENU_BOTS, 0);
					}
					return;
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

	/* Menu is open: let key-ups pass through so held game buttons can cleanly release */
	if (!down)
		return false;

	/* Always allow screenshot key (F11) while vote menu is open */
	if (key == K_F11)
		return false;

	{
		qboolean typing_text = (cl_vote.num_edit_active
			|| cl_vote.screen == VMENU_MAP
			|| cl_vote.screen == VMENU_SERVER
			|| cl_vote.screen == VMENU_SETTINGS
			|| cl_vote.screen == VMENU_ADDBOT) ? true : false;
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
			if (cl_vote.screen != VMENU_MAIN)
			{
				CL_Vote_ClearNumEdit ();
				if (cl_vote.screen == VMENU_ADDBOT)
				{
					cl_vote.screen = VMENU_BOTS;
					cl_vote.filter[0] = 0;
					cl_vote.filter_len = 0;
				}
				else
				{
					cl_vote.screen = VMENU_MAIN;
				}
				cl_vote.sel = 0;
				cl_vote.scroll = 0;
			}
			else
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
	if (cl_vote.screen == VMENU_MAIN)
		total_items = CL_Vote_MainItemCount ();
	else if (cl_vote.screen == VMENU_MAP)
		total_items = cl_vote.filtered_count;
	else if (cl_vote.screen == VMENU_SERVER)
		total_items = cl_vote.srv_filtered_count;
	else if (cl_vote.screen == VMENU_BOTS)
		total_items = NUM_VOTE_BOT_ITEMS;
	else if (cl_vote.screen == VMENU_SETTINGS)
		total_items = cl_vote.set_filtered_count;
	else if (cl_vote.screen == VMENU_ADDBOT)
		total_items = cl_vote.bot_filtered_count;
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int n = 0;
		CL_Vote_BuildBotDbgLayout (&L, btns, &n, NULL);
		total_items = n;
	}
	else
		total_items = cl_vote.kick_count;

	switch (key)
	{
	case K_UPARROW:
	case K_KP_UPARROW:
		CL_Vote_ClearNumEdit ();
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel - 1 + total_items) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
			{
				const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
				cl_vote.set_choice_hover = -1;
				if (s->kind == VSET_CHOICES)
					cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s);
			}
		}
		return true;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		CL_Vote_ClearNumEdit ();
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel + 1) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
			{
				const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
				cl_vote.set_choice_hover = -1;
				if (s->kind == VSET_CHOICES)
					cl_vote.set_choice_sel = CL_Vote_GetSettingChoiceIdx (s);
			}
		}
		return true;

	case K_LEFTARROW:
	case K_KP_LEFTARROW:
		if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < NUM_VOTE_BOT_ITEMS
			&& s_vote_bot_items[cl_vote.sel].kind == VBOT_SKILL_BTNS)
		{
			cl_vote.bot_skill_sel = (cl_vote.bot_skill_sel - 1 + KP_VOTE_BOTSKILL_COUNT) % KP_VOTE_BOTSKILL_COUNT;
		}
		else if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
			if (s->kind == VSET_CHOICES && s->choice_count > 0)
				cl_vote.set_choice_sel = (cl_vote.set_choice_sel - 1 + s->choice_count) % s->choice_count;
		}
		return true;

	case K_RIGHTARROW:
	case K_KP_RIGHTARROW:
		if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < NUM_VOTE_BOT_ITEMS
			&& s_vote_bot_items[cl_vote.sel].kind == VBOT_SKILL_BTNS)
		{
			cl_vote.bot_skill_sel = (cl_vote.bot_skill_sel + 1) % KP_VOTE_BOTSKILL_COUNT;
		}
		else if (cl_vote.screen == VMENU_SETTINGS && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			const vote_setting_def_t *s = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
			if (s->kind == VSET_CHOICES && s->choice_count > 0)
				cl_vote.set_choice_sel = (cl_vote.set_choice_sel + 1) % s->choice_count;
		}
		return true;

	case K_PGUP:
	case K_KP_PGUP:
		if (total_items > 0)
		{
			cl_vote.sel -= L.vis_rows;
			if (cl_vote.sel < 0)
				cl_vote.sel = 0;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
		}
		return true;

	case K_PGDN:
	case K_KP_PGDN:
		if (total_items > 0)
		{
			cl_vote.sel += L.vis_rows;
			if (cl_vote.sel >= total_items)
				cl_vote.sel = total_items - 1;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
			if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_SyncSelectedSettingChoice ();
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
		}
		return true;

	case K_MWHEELUP:
		if (cl_vote.screen != VMENU_MAIN && total_items > L.vis_rows)
		{
			cl_vote.scroll -= 3;
			if (cl_vote.scroll < 0)
				cl_vote.scroll = 0;
			CL_Vote_UpdateHover ();
		}
		return true;

	case K_MWHEELDOWN:
		if (cl_vote.screen != VMENU_MAIN && total_items > L.vis_rows)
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
		if (cl_vote.screen != VMENU_MAIN)
		{
			CL_Vote_ClearNumEdit ();
			if (cl_vote.screen == VMENU_ADDBOT)
			{
				cl_vote.screen = VMENU_BOTS;
				cl_vote.filter[0] = 0;
				cl_vote.filter_len = 0;
			}
			else
			{
				cl_vote.screen = VMENU_MAIN;
			}
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
		}
		else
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
		if (cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS || cl_vote.screen == VMENU_ADDBOT)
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
				else
					CL_Vote_RebuildFilteredBots ();
			}
		}
		else if (cl_vote.screen != VMENU_MAIN)
		{
			CL_Vote_ClearNumEdit ();
			cl_vote.screen = VMENU_MAIN;
			cl_vote.sel = 0;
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
		if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS || cl_vote.screen == VMENU_ADDBOT) && cl_vote.filter_len > 0)
		{
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			if (cl_vote.screen == VMENU_MAP)
				CL_Vote_RebuildFilteredMaps ();
			else if (cl_vote.screen == VMENU_SERVER)
				CL_Vote_RebuildFilteredServers (false);
			else if (cl_vote.screen == VMENU_SETTINGS)
				CL_Vote_RebuildFilteredSettings ();
			else
				CL_Vote_RebuildFilteredBots ();
		}
		return true;
	}

	/* Swallow all other keydowns while menu is open so gameplay binds don't fire while typing */
	return true;
}

qboolean CL_Vote_CharEvent (int ch)
{
	if (!cl_vote.menu_open)
		return false;

	/* Inline numeric input mode (settings numeric rows or Bot Count row) */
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

	/* Typing digits while a numeric row is highlighted starts inline numeric editing immediately */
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
		else if (cl_vote.screen == VMENU_BOTS && cl_vote.sel >= 0 && cl_vote.sel < NUM_VOTE_BOT_ITEMS
			&& s_vote_bot_items[cl_vote.sel].kind == VBOT_COUNT_NUM)
		{
			CL_Vote_StartNumEdit (VMENU_BOTS, 0);
			cl_vote.num_buf[0] = (char)ch;
			cl_vote.num_buf[1] = 0;
			cl_vote.num_len = 1;
			return true;
		}
	}

	if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS || cl_vote.screen == VMENU_ADDBOT) && ch >= 32 && ch < 127)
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
			else
				CL_Vote_RebuildFilteredBots ();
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
				cl_vote.screen = VMENU_MAIN;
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

qboolean CL_Vote_ObservePrint (int print_level, const char *msg)
{
	char desc[KP_VOTE_DESC_LEN];
	int yes = 0, total = 0;
	int ev;

	if (!msg)
		return false;
	if (cl_vote_menu && !cl_vote_menu->value)
		return false;

	/* Track bot mode state from server broadcasts even on servers without vbots sync */
	if (strstr (msg, "All bots have been removed by vote")
		|| strstr (msg, "Bots have already been voted off"))
	{
		cl_vote.bot_mode = 1;
		cl_vote.bot_state_known = true;
	}
	else if (strstr (msg, "Bots set to level teams only by vote")
		|| strstr (msg, "Bots are already set to level teams only"))
	{
		cl_vote.bot_mode = 2;
		cl_vote.bot_state_known = true;
	}
	else if (strstr (msg, "Bots have been re-enabled by vote")
		|| strstr (msg, "Bots are already enabled")
		|| strstr (msg, "all human players left; re-enabling bots")
		|| strstr (msg, "all human players left; restoring default bot mode"))
	{
		cl_vote.bot_mode = 0;
		cl_vote.bot_state_known = true;
	}
	{
		const char *p;
		if ((p = strstr (msg, "The bot vote has passed (bot skill ")) != NULL)
		{
			float sk = 0.0f;
			if (sscanf (p + 35, "%f", &sk) == 1 && sk >= 0.1f && sk <= 5.0f)
			{
				cl_vote.bot_skill = sk;
				cl_vote.bot_skill_known = true;
				cl_vote.bot_state_known = true;
			}
		}
		else if (strstr (msg, "The bot vote has passed (bot chat OFF)"))
		{
			cl_vote.bot_chat = 0;
			cl_vote.bot_chat_known = true;
			cl_vote.bot_state_known = true;
		}
		else if (strstr (msg, "The bot vote has passed (bot chat ON)"))
		{
			cl_vote.bot_chat = 1;
			cl_vote.bot_chat_known = true;
			cl_vote.bot_state_known = true;
		}
		else if ((p = strstr (msg, "The bot vote has passed (target players = ")) != NULL)
		{
			int cnt = 0;
			if (sscanf (p + 42, "%d", &cnt) == 1 && cnt >= 0)
			{
				cl_vote.bot_target_count = cnt;
				cl_vote.bot_target_known = true;
				cl_vote.bot_state_known = true;
			}
		}
		else if (strstr (msg, "The bot vote has passed (bot count reset to auto)"))
		{
			cl_vote.bot_target_count = 0;
			cl_vote.bot_target_known = true;
			cl_vote.bot_state_known = true;
		}
	}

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
			return consume ? true : false;
		}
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
			return true;
	}

	if (cl_vote.local_sim)
		return false;

	/* Unlock F1 immediately if server says we already voted or spectators are excluded */
	if (cl_vote.status == KP_VSTAT_ACTIVE && cl_vote.legacy_vote && cl_vote.my_vote == KP_VOTE_NONE
		&& (strstr (msg, "You have already voted")
			|| strstr (msg, "Spectators are excluded from active-game votes")))
	{
		cl_vote.my_vote = KP_VOTE_ABSTAIN;
		cl_vote.my_vote_realtime = cls.realtime;
		cl_vote.my_vote_hold_ms = CL_VOTE_POST_CAST_HOLD_MS;
	}

	/* Do not let MonkeyMod chat parsing clobber an active authoritative KPX server vote */
	if (cl_vote.status == KP_VSTAT_ACTIVE && !cl_vote.legacy_vote)
		return false;

	ev = KP_Vote_ParseLegacyPrint (msg, desc, sizeof(desc), &yes, &total);
	if (ev == KP_VLEG_NONE)
		return false;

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
			is_caller = KP_Vote_IsLegacyCaller (msg, cl.clientinfo[cl.playernum].name) ? true : false;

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
	return false;
}

/* ---- Rendering: Lower-Left Slide-In Active Vote Panel ---- */

void CL_Vote_DrawHud (void)
{
	/* Kingpin noir charcoal & weathered brass/gold HUD palette */
	static const float col_white[3]   = { 0.94f, 0.90f, 0.82f };
	static const float col_muted[3]   = { 0.66f, 0.60f, 0.52f };
	static const float col_dim[3]     = { 0.44f, 0.39f, 0.34f };
	static const float col_green[3]   = { 0.42f, 0.84f, 0.38f };
	static const float col_red[3]     = { 0.92f, 0.28f, 0.22f };
	static const float col_gold[3]    = { 0.96f, 0.76f, 0.30f };
	static const float col_amber[3]   = { 0.88f, 0.64f, 0.30f };

	qboolean want_visible = false;
	qboolean is_server_move_countdown = false;
	float dt;
	float con_s;
	int vw, vh, pw, ph, px, py;
	int chat_top_v, max_y, min_y;
	int rem_ms = 0;
	float frac = 0.0f;
	float ar, ag, ab;
	int step;
	char line1[160], line2[128];

	if (cls.state != ca_active)
	{
		cl_vote.hud_slide = 0.0f;
		return;
	}
	if (cl_vote_menu && !cl_vote_menu->value)
	{
		cl_vote.hud_slide = 0.0f;
		return;
	}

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
			if (rem_ms <= 0)
			{
				rem_ms = 0;
				if (cl_vote.local_sim || !cl_vote.server_kpx)
				{
					cl_vote.status = KP_VSTAT_TIMEOUT;
					cl_vote.msec_left = 0;
					cl_vote.end_realtime = cls.realtime;
				}
			}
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
		return;

	step = VoteCharStep ();
	pw = (step <= 5) ? 236 : 284;
	ph = 54;

	con_s = CL_Vote_HudScale (pw, ph);
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (con_s);

	vw = (int)(viddef.width / con_s);
	vh = (int)(viddef.height / con_s);
	if (pw > (int)(vw * 0.44f))
		pw = (int)(vw * 0.44f);

	/* Anchor in lower-left directly above the system messages / chat area */
	chat_top_v = (con_chat_top_y > 0) ? (int)(con_chat_top_y / con_s) : (int)(vh * 0.72f);
	max_y = (int)(vh * 0.68f) - ph;
	min_y = (int)(vh * 0.18f);
	py = chat_top_v - ph - 8;
	if (py > max_y)
		py = max_y;
	if (py < min_y)
		py = min_y;

	{
		float ease = KP_Vote_SlideEase (cl_vote.hud_slide);
		float off_x = (float)(-pw - 10);
		float target_x = 8.0f;
		px = (int)(off_x + (target_x - off_x) * ease);
	}

	if (cl_vote.status == KP_VSTAT_PASSED)
	{
		ar = 0.32f; ag = 0.78f; ab = 0.32f;
	}
	else if (cl_vote.status == KP_VSTAT_FAILED || cl_vote.status == KP_VSTAT_TIMEOUT)
	{
		ar = 0.86f; ag = 0.22f; ab = 0.18f;
	}
	else
	{
		ar = 0.90f; ag = 0.66f; ab = 0.20f;
	}

	/* Option 7: Miniature Stepped Art Deco Marquee Crown Active Vote HUD Toast */
	{
		int hud_crown_y = py - 7;
		int hud_step_y = py - 4;
		int hud_cw_top = ((pw * 34) / 100) & ~1;
		int hud_cw_mid = ((pw * 52) / 100) & ~1;
		int hcx = px + pw / 2;
		int hpw = 0, hph = 0;

		VoteDrawMarqueePanel (px, py, pw, ph, 3,
			hud_crown_y, hud_step_y, hud_cw_top, hud_cw_mid, 17, false, 0.96f);

		/* Crown crest brass flank bars & status diamond pip */
		if (hud_cw_top >= 36)
		{
			int tw_bar = (hud_cw_top - 22) / 2;
			if (tw_bar > 16) tw_bar = 16;
			if (tw_bar >= 4)
			{
				re.DrawFillRGBAlpha (hcx - 6 - tw_bar, py - 2, tw_bar, 1, 0.91f, 0.71f, 0.32f, 0.92f);
				re.DrawFillRGBAlpha (hcx + 7, py - 2, tw_bar, 1, 0.91f, 0.71f, 0.32f, 0.92f);
			}
		}
		VoteDrawDiamondPip (hcx, py - 2, ar, ag, ab, 0.98f);

		if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
			re.DrawGetPicSize (&hpw, &hph, "/pics/kpx_vote_hdrbg.tga");
		if (hpw > 0 && hph > 0)
			re.DrawStretchPicAlpha (px + 4, py + 3, pw - 8, 14, "/pics/kpx_vote_hdrbg.tga", 0.95f);
		else
			VoteDrawVertGradRect (px + 4, py + 3, pw - 8, 14,
				0.42f, 0.088f, 0.062f, 0.94f, 0.25f, 0.052f, 0.038f, 0.94f);
	}
	re.DrawFillRGBAlpha (px + 4, py + 17, pw - 8, 1, 0.91f, 0.71f, 0.32f, 0.94f);
	re.DrawFillRGBAlpha (px + 6, py + 18, pw - 12, 1, 0.07f, 0.043f, 0.027f, 0.80f);
	re.DrawFillRGBAlpha (px + 4, py + 3, 3, ph - 6, ar, ag, ab, 0.96f);

	/* Top countdown timer bar inside recessed dark groove */
	if ((cl_vote.status == KP_VSTAT_ACTIVE || is_server_move_countdown)
		&& cl_vote.total_msec > 0)
	{
		frac = (float)rem_ms / (float)cl_vote.total_msec;
		if (frac < 0.0f) frac = 0.0f;
		if (frac > 1.0f) frac = 1.0f;
		re.DrawFillRGBAlpha (px + 7, py + 3, pw - 11, 2, 0.04f, 0.02f, 0.01f, 0.80f);
		re.DrawFillRGBAlpha (px + 7, py + 3, (int)((pw - 11) * frac), 2, ar, ag, ab, 0.96f);
	}

	/* Line 1: Vote subject or result (+ right-aligned time remaining while active) */
	if (cl_vote.status == KP_VSTAT_PASSED)
		Com_sprintf (line1, sizeof(line1), "VOTE PASSED: %s", cl_vote.desc);
	else if (cl_vote.status == KP_VSTAT_FAILED)
		Com_sprintf (line1, sizeof(line1), "VOTE FAILED: %s", cl_vote.desc);
	else if (cl_vote.status == KP_VSTAT_TIMEOUT)
		Com_sprintf (line1, sizeof(line1), "VOTE TIMED OUT: %s", cl_vote.desc);
	else
		Com_sprintf (line1, sizeof(line1), "VOTE: %s", cl_vote.desc);

	{
		int title_max_chars = (pw - 14) / step;
		if (cl_vote.status == KP_VSTAT_ACTIVE)
		{
			int rem_secs = KP_Vote_RemainingSeconds (cl_vote.msec_left, cls.realtime - cl_vote.update_realtime);
			char time_buf[16];
			int tw;

			Com_sprintf (time_buf, sizeof(time_buf), "%ds", rem_secs);
			tw = (int)strlen (time_buf) * step;
			VoteDrawText (px + pw - tw - 6, py + 6, time_buf, 0, rem_secs <= 5 ? col_red : col_gold);
			title_max_chars = (pw - tw - 18) / step;
			if (title_max_chars < 6)
				title_max_chars = 6;
		}
		VoteDrawTextEllipsis (px + 8, py + 6, line1, title_max_chars,
			cl_vote.status == KP_VSTAT_PASSED ? col_green :
			(cl_vote.status == KP_VSTAT_FAILED || cl_vote.status == KP_VSTAT_TIMEOUT) ? col_red : col_white);
	}

	/* Line 2: Yes / No counts and exact Yes votes needed */
	{
		int more_yes = cl_vote.needed - cl_vote.score;
		int total_yes = cl_vote.needed + cl_vote.no_count;
		int cx = px + 8;
		int ly = py + 20;

		if (more_yes < 0)
			more_yes = 0;

		Com_sprintf (line2, sizeof(line2), "Yes:%d", cl_vote.yes_count);
		VoteDrawText (cx, ly, line2, 0, col_green);
		cx += ((int)strlen (line2) + 2) * step;

		Com_sprintf (line2, sizeof(line2), "No:%d", cl_vote.no_count);
		VoteDrawText (cx, ly, line2, 0, col_red);
		cx += ((int)strlen (line2) + 2) * step;

		if (cl_vote.status == KP_VSTAT_ACTIVE)
		{
			if (cl_vote.no_count > 0)
				Com_sprintf (line2, sizeof(line2), "Need:%d more (%d Yes)", more_yes, total_yes);
			else
				Com_sprintf (line2, sizeof(line2), "Need:%d Yes", total_yes);
			VoteDrawTextEllipsis (cx, ly, line2, (px + pw - 6 - cx) / step, col_gold);
		}
		else
		{
			Com_sprintf (line2, sizeof(line2), "Score:%d/%d", cl_vote.score, cl_vote.needed);
			VoteDrawTextEllipsis (cx, ly, line2, (px + pw - 6 - cx) / step, col_muted);
		}
	}

	/* Line 3: Transfer countdown banner (on passed server-move) or F1 Yes / F2 No / F3 Abstain pills */
	if (is_server_move_countdown)
	{
		int by = py + 35;
		int bh = 13;
		int secs = (rem_ms + 999) / 1000;
		char notice[96];

		if (secs > 0)
			Com_sprintf (notice, sizeof(notice), "Moving all players in %ds...", secs);
		else
			Com_sprintf (notice, sizeof(notice), "Connecting to new server...");

		VoteDrawBox (px + 8, by, pw - 16, bh, 0.11f, 0.26f, 0.12f, 0.90f, 0.38f, 0.80f, 0.38f, 0.92f);
		VoteDrawTextEllipsis (px + 14, by + 2, notice, (pw - 26) / step, col_green);
	}
	else
	{
		int by = py + 35;
		int bh = 13;
		int gap = 4;
		int usable = pw - 16 - gap * 2;
		int bw1 = usable / 3;
		int bw2 = usable / 3;
		int bw3 = usable - bw1 - bw2;
		int x1 = px + 8;
		int x2 = x1 + bw1 + gap;
		int x3 = x2 + bw2 + gap;

		char yes_lbl[24], no_lbl[24], abs_lbl[24];
		CL_Vote_FormatSlotHudButton (CL_VKEY_YES, "Yes", yes_lbl, sizeof(yes_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_NO, "No", no_lbl, sizeof(no_lbl));
		CL_Vote_FormatSlotHudButton (CL_VKEY_ABSTAIN, "Abstain", abs_lbl, sizeof(abs_lbl));

		/* Vote Yes */
		if (cl_vote.my_vote == KP_VOTE_YES)
		{
			VoteDrawBox (x1, by, bw1, bh, 0.14f, 0.34f, 0.14f, 0.92f, 0.42f, 0.86f, 0.40f, 0.96f);
			re.DrawFillRGBAlpha (x1, by, 2, bh, 0.54f, 0.94f, 0.50f, 0.98f);
			re.DrawFillRGBAlpha (x1 + bw1 - 2, by, 2, bh, 0.54f, 0.94f, 0.50f, 0.98f);
		}
		else
			VoteDrawBox (x1, by, bw1, bh, 0.11f, 0.09f, 0.072f, 0.82f, 0.48f, 0.36f, 0.20f, 0.78f);
		VoteDrawText (x1 + 4, by + 2, yes_lbl, (bw1 - 6) / step,
			cl_vote.my_vote == KP_VOTE_YES ? col_green : (cl_vote.my_vote ? col_dim : col_white));

		/* Vote No */
		if (cl_vote.my_vote == KP_VOTE_NO)
		{
			VoteDrawBox (x2, by, bw2, bh, 0.44f, 0.12f, 0.095f, 0.92f, 0.90f, 0.66f, 0.26f, 0.96f);
			re.DrawFillRGBAlpha (x2, by, 2, bh, 0.95f, 0.44f, 0.34f, 0.98f);
			re.DrawFillRGBAlpha (x2 + bw2 - 2, by, 2, bh, 0.95f, 0.44f, 0.34f, 0.98f);
		}
		else
			VoteDrawBox (x2, by, bw2, bh, 0.11f, 0.09f, 0.072f, 0.82f, 0.48f, 0.36f, 0.20f, 0.78f);
		VoteDrawText (x2 + 4, by + 2, no_lbl, (bw2 - 6) / step,
			cl_vote.my_vote == KP_VOTE_NO ? col_red : (cl_vote.my_vote ? col_dim : col_white));

		/* Vote Abstain */
		if (cl_vote.my_vote == KP_VOTE_ABSTAIN)
		{
			VoteDrawBox (x3, by, bw3, bh, 0.36f, 0.24f, 0.10f, 0.92f, 0.90f, 0.68f, 0.28f, 0.96f);
			re.DrawFillRGBAlpha (x3, by, 2, bh, 0.96f, 0.76f, 0.30f, 0.98f);
			re.DrawFillRGBAlpha (x3 + bw3 - 2, by, 2, bh, 0.96f, 0.76f, 0.30f, 0.98f);
		}
		else
			VoteDrawBox (x3, by, bw3, bh, 0.11f, 0.09f, 0.072f, 0.82f, 0.48f, 0.36f, 0.20f, 0.78f);
		VoteDrawText (x3 + 4, by + 2, abs_lbl, (bw3 - 6) / step,
			cl_vote.my_vote == KP_VOTE_ABSTAIN ? col_amber : (cl_vote.my_vote ? col_dim : col_white));
	}

	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (1.0f);
}

/* ---- Rendering: F4 On-Demand Voting GUI ---- */

static void VoteDrawCursor (int cx, int cy)
{
	/* Crisp 2D arrow cursor for fullscreen mode when OS cursor is hidden */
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
	/* Option 7: Stepped Art Deco Marquee Crown palette (warm ivory, antique brass, oxblood & gold) */
	static const float col_white[3]   = { 0.94f, 0.90f, 0.82f };
	static const float col_gold[3]    = { 0.96f, 0.78f, 0.34f };
	static const float col_brass[3]   = { 0.84f, 0.64f, 0.30f };
	static const float col_muted[3]   = { 0.72f, 0.65f, 0.55f };
	static const float col_dim[3]     = { 0.46f, 0.41f, 0.35f };
	static const float col_green[3]   = { 0.42f, 0.84f, 0.38f };
	static const float col_red[3]     = { 0.92f, 0.28f, 0.22f };
	static const float col_amber[3]   = { 0.88f, 0.66f, 0.32f };

	vote_layout_t L;
	float con_s;
	int step, i;
	const char *title;

	if (!cl_vote.menu_open || cls.state != ca_active)
		return;

	CL_Vote_TickLegacyMapList ();
	CL_Vote_TickBotList ();
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	con_s = CL_Vote_MenuScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (con_s);

	CL_Vote_GetLayout (&L);
	step = VoteCharStep ();

	/* Subtle full-screen noir dim */
	re.DrawFillRGBAlpha (0, 0, L.vw, L.vh, 0.0f, 0.0f, 0.0f, 0.42f);

	/* Main modal panel: Option 7 3-tier Radio City Stepped Art Deco Marquee Crown */
	VoteDrawMarqueePanel (L.mx, L.my, L.mw, L.mh, 5,
		L.crown_y, L.crown_step_y, L.crown_top_w, L.crown_mid_w, L.header_h, true, 0.98f);

	/* Centered Art Deco Marquee Title, Crown Flank Ticks, Left Shoulder Speed-Lines & Right Close Hint */
	{
		char title_buf[64];
		char sub_buf[48];
		const char *title_pic;
		float title_ink_frac;
		int tpw = 0, tph = 0;
		int cx = L.mx + L.mw / 2;
		int cr_inner_top = L.crown_step_y + 4;
		int cr_inner_bot = L.my + L.header_h;
		int crown_cy = cr_inner_top + (cr_inner_bot - cr_inner_top) / 2;
		int sh_cy = L.my + (L.header_h + 2) / 2;
		int left_sh_x0 = L.mx + 12;
		int left_sh_x1 = cx - L.crown_mid_w / 2 - 6;
		int right_sh_x0 = cx + L.crown_mid_w / 2 + 6;
		int right_sh_x1 = L.mx + L.mw - 12;
		int ink_half = 48;

		sub_buf[0] = '\0';
		switch (cl_vote.screen)
		{
		case VMENU_MAP:      title_pic = "/pics/kpx_vote_title_map.tga";    title_ink_frac = 0.639f; break;
		case VMENU_SERVER:   title_pic = "/pics/kpx_vote_title_srv.tga";    title_ink_frac = 0.739f; break;
		case VMENU_KICK:     title_pic = "/pics/kpx_vote_title_kick.tga";   title_ink_frac = 0.600f; break;
		case VMENU_BOTS:     title_pic = "/pics/kpx_vote_title_bots.tga";   title_ink_frac = 0.628f; break;
		case VMENU_ADDBOT:   title_pic = "/pics/kpx_vote_title_addbot.tga"; title_ink_frac = 0.706f; break;
		case VMENU_SETTINGS: title_pic = "/pics/kpx_vote_title_opts.tga";   title_ink_frac = 0.697f; break;
		case VMENU_BOTDBG:   title_pic = "/pics/kpx_vote_title_dbg.tga";    title_ink_frac = 0.533f; break;
		default:             title_pic = "/pics/kpx_vote_title_main.tga";   title_ink_frac = 0.617f; break;
		}

		if (cl_vote.screen == VMENU_SERVER)
		{
			qboolean refreshing = (Sys_Milliseconds () < vote_server_refresh_until_ms);
			if (refreshing && vote_server_count == 0)
			{
				Com_sprintf (title_buf, sizeof(title_buf), "MOVE TO SERVER");
				Com_sprintf (sub_buf, sizeof(sub_buf), "Searching...");
			}
			else
			{
				Com_sprintf (title_buf, sizeof(title_buf), "MOVE TO SERVER");
				Com_sprintf (sub_buf, sizeof(sub_buf), "%d / %d srv", cl_vote.srv_filtered_count, vote_server_count);
			}
			title = title_buf;
		}
		else
		{
			if (cl_vote.screen == VMENU_BOTDBG)
				Com_sprintf (sub_buf, sizeof(sub_buf), "ADMIN SANDBOX");
			title = (cl_vote.screen == VMENU_MAP) ? "CHANGE MAP"
				: (cl_vote.screen == VMENU_KICK) ? "KICK PLAYER"
				: (cl_vote.screen == VMENU_BOTS) ? "BOT SETTINGS"
				: (cl_vote.screen == VMENU_ADDBOT) ? "ADD SPECIFIC BOT"
				: (cl_vote.screen == VMENU_SETTINGS) ? "SERVER SETTINGS"
				: (cl_vote.screen == VMENU_BOTDBG) ? "BOT DEBUG"
				: "CALL A VOTE";
		}

		if (re.DrawGetPicSize && re.DrawStretchPicAlpha)
			re.DrawGetPicSize (&tpw, &tph, (char *)title_pic);
		if (tpw > 0 && tph > 0)
		{
			int th = 20;
			int tw = 160;
			if (tw > L.crown_mid_w - 20)
			{
				tw = L.crown_mid_w - 20;
				th = (tw * 40) / 320;
			}
			re.DrawStretchPicAlpha (cx - tw / 2, crown_cy - th / 2, tw, th, (char *)title_pic, 0.99f);
			ink_half = (int)((float)tw * title_ink_frac * 0.5f + 0.5f);
		}
		else
		{
			int tw = (int)strlen (title) * step;
			VoteDrawText (cx - tw / 2, crown_cy - 4, title, 0, col_gold);
			ink_half = tw / 2;
		}

		/* Flanking triple antique-brass speed-ticks & micro diamond pips inside marquee crown */
		{
			int avail = (L.crown_mid_w / 2 - 6) - (ink_half + 6);
			if (avail >= 10)
			{
				int bw_mid = avail - 4;
				int bw_top, side;
				if (bw_mid > 22) bw_mid = 22;
				bw_top = (bw_mid * 3) / 4;
				if (bw_top < 6) bw_top = 6;
				for (side = -1; side <= 1; side += 2)
				{
					int bx_c = cx + side * (ink_half + 6 + bw_mid / 2);
					re.DrawFillRGBAlpha (bx_c - bw_top / 2, crown_cy - 3, bw_top, 1, 0.91f, 0.71f, 0.32f, 0.95f);
					re.DrawFillRGBAlpha (bx_c - bw_mid / 2, crown_cy,     bw_mid, 1, 0.95f, 0.76f, 0.34f, 0.98f);
					re.DrawFillRGBAlpha (bx_c - bw_top / 2, crown_cy + 3, bw_top, 1, 0.91f, 0.71f, 0.32f, 0.95f);
					if (avail >= 22)
						VoteDrawDiamondPip (cx + side * (ink_half + 6 + bw_mid + 3), crown_cy, 0.95f, 0.76f, 0.34f, 0.92f);
				}
			}
		}

		/* Left shoulder: Option 7 triple Art Deco speed-lines (or subtle badge on Server / Bot Debug) */
		if (sub_buf[0])
		{
			int sh_avail = (left_sh_x1 - left_sh_x0) / step;
			if (sh_avail >= 4)
				VoteDrawTextEllipsis (left_sh_x0, sh_cy - 4, sub_buf, sh_avail, col_gold);
		}
		else if (left_sh_x1 - left_sh_x0 >= 24)
		{
			int sh_span = left_sh_x1 - left_sh_x0;
			int len_mid = (sh_span * 82) / 100;
			int len_out = (sh_span * 64) / 100;
			re.DrawFillRGBAlpha (left_sh_x0, sh_cy - 3, len_out, 1, 0.75f, 0.56f, 0.23f, 0.90f);
			re.DrawFillRGBAlpha (left_sh_x0, sh_cy,     len_mid, 1, 0.84f, 0.64f, 0.28f, 0.94f);
			re.DrawFillRGBAlpha (left_sh_x0, sh_cy + 3, len_out, 1, 0.75f, 0.56f, 0.23f, 0.90f);
		}

		/* Right shoulder: <MenuKey> / Esc: Close (gracefully compact on classic 8px font if narrow) */
		{
			char hint_buf[32];
			char klbl[16];
			const char *close_hint;
			int mk = CL_Vote_GetKey (CL_VKEY_MENU);
			int hw;

			klbl[0] = 0;
			if (mk > 0)
				CL_VoteKey_FormatHudLabel (Key_KeynumToString (mk), klbl, (int)sizeof(klbl));
			if (klbl[0])
			{
				Com_sprintf (hint_buf, sizeof(hint_buf), "%s / Esc: Close", klbl);
				close_hint = hint_buf;
			}
			else
			{
				close_hint = "Esc: Close";
			}
			hw = (int)strlen (close_hint) * step;
			if (hw + 4 > (right_sh_x1 - right_sh_x0))
			{
				close_hint = "Esc: Close";
				hw = (int)strlen (close_hint) * step;
			}
			VoteDrawText (right_sh_x1 - hw, sh_cy - 4, close_hint, 0, col_white);
		}
	}

	if (cl_vote.screen == VMENU_MAIN)
	{
		qboolean has_bots = CL_Vote_ServerHasBots ();
		int nmain = CL_Vote_MainItemCount ();
		int close_idx = nmain - 1;
		const char *labels[8];
		const char *subs[8];
		qboolean can_call = cl_vote.server_allow_vote && (cl_vote.status != KP_VSTAT_ACTIVE);

		labels[0] = "Change Map";
		labels[1] = "Move to Server";
		labels[2] = "Kick Player";
		labels[3] = "Restart Map";
		labels[4] = !has_bots ? "Bot Settings  [Unavailable]" : "Bot Settings";
		labels[5] = "Server Settings";
		if (cl_vote.botdbg_allowed)
		{
			labels[6] = "Bot Debug / Test  [Sandbox]";
			labels[7] = "Close";
		}
		else
		{
			labels[6] = "Close";
		}

		subs[0] = "Search and vote for a map allowed in this gamemode";
		subs[1] = (cl_vote.server_kpx && !cl_vote.server_allow_vote_server)
			? "Disabled by server administrator (sv_allow_vote_server 0)"
			: (!cl_vote.server_kpx
				? "Search live servers (requires a KPX server)"
				: "Search live public servers and vote to move everyone");
		subs[2] = "Vote to remove a disruptive player from the server";
		subs[3] = "Restart the current map immediately";
		subs[4] = has_bots
			? "Vote bot mode, count, add specific bot, skill, and chat"
			: "This server does not have JoyBots installed";
		subs[5] = "Vote to change gameplay server settings (timelimit, gravity, etc.)";
		if (cl_vote.botdbg_allowed)
		{
			subs[6] = "Admin/local sandbox: toggle bot behaviors & trigger QA actions";
			subs[7] = "Return to game";
		}
		else
		{
			subs[6] = "Return to game";
		}

		if (!cl_vote.server_allow_vote)
		{
			VoteDrawBox (L.mx + 12, L.my + L.header_h + 6, L.mw - 24, 16,
				0.30f, 0.11f, 0.08f, 0.88f, 0.84f, 0.34f, 0.22f, 0.88f);
			VoteDrawText (L.mx + 18, L.my + L.header_h + 10, "Voting is disabled on this server.", 0, col_gold);
		}
		else if (cl_vote.status == KP_VSTAT_ACTIVE)
		{
			int bx = L.mx + 12;
			int by = L.my + L.header_h + 8;
			int bw = (L.mw - 40) / 3;
			VoteDrawBox (bx, by, L.mw - 24, 52, 0.115f, 0.092f, 0.072f, 0.92f, 0.70f, 0.52f, 0.24f, 0.90f);
			VoteDrawTextEllipsis (bx + 8, by + 6, va ("Active vote: %s", cl_vote.desc), (L.mw - 40) / step, col_white);
			{
				int rem_secs = KP_Vote_RemainingSeconds (cl_vote.msec_left, cls.realtime - cl_vote.update_realtime);
				VoteDrawText (bx + 8, by + 17, va ("Yes: %d   No: %d   Score: %d / %d   (%ds left)",
					cl_vote.yes_count, cl_vote.no_count, cl_vote.score, cl_vote.needed, rem_secs), 0, col_gold);
			}

			VoteDrawBox (bx, by + 28, bw, 18, 0.12f, 0.30f, 0.13f, 0.90f, 0.38f, 0.78f, 0.36f, 0.90f);
			VoteDrawText (bx + 8, by + 33, "[F1] Vote Yes", (bw - 10) / step, col_green);

			VoteDrawBox (bx + 8 + bw, by + 28, bw, 18, 0.36f, 0.11f, 0.10f, 0.90f, 0.86f, 0.28f, 0.22f, 0.90f);
			VoteDrawText (bx + 16 + bw, by + 33, "[F2] Vote No", (bw - 10) / step, col_red);

			VoteDrawBox (bx + 16 + bw * 2, by + 28, bw, 18, 0.28f, 0.20f, 0.10f, 0.90f, 0.82f, 0.60f, 0.26f, 0.90f);
			VoteDrawText (bx + 24 + bw * 2, by + 33, "[F3] Abstain", (bw - 10) / step, col_amber);
		}

		for (i = 0; i < nmain; i++)
		{
			int ry = L.list_y + i * L.row_h;
			qboolean selected = (cl_vote.sel == i);
			qboolean is_dbg = (cl_vote.botdbg_allowed && i == 6);
			qboolean enabled = (i == close_idx) || is_dbg
				|| (can_call
					&& (i != 1 || !cl_vote.server_kpx || cl_vote.server_allow_vote_server)
					&& (i != 4 || has_bots));

			if (selected)
			{
				if (is_dbg)
				{
					VoteDrawVertGradRect (L.list_x, ry, L.list_w, L.row_h - 3,
						0.46f, 0.22f, 0.085f, 0.94f,
						0.32f, 0.14f, 0.060f, 0.96f);
					VoteDrawBox (L.list_x, ry, L.list_w, L.row_h - 3,
						0.0f, 0.0f, 0.0f, 0.0f, 0.94f, 0.70f, 0.28f, 0.96f);
					re.DrawFillRGBAlpha (L.list_x, ry, 3, L.row_h - 3, 0.96f, 0.76f, 0.30f, 1.00f);
					re.DrawFillRGBAlpha (L.list_x + L.list_w - 3, ry, 3, L.row_h - 3, 0.96f, 0.76f, 0.30f, 1.00f);
				}
				else
				{
					VoteDrawSelectedRow (L.list_x, ry, L.list_w, L.row_h - 3);
				}
			}
			else
				VoteDrawBox (L.list_x, ry, L.list_w, L.row_h - 3,
					is_dbg ? 0.14f : 0.082f, is_dbg ? 0.095f : 0.064f, is_dbg ? 0.065f : 0.049f, 0.86f,
					is_dbg ? 0.54f : 0.38f, is_dbg ? 0.36f : 0.28f, is_dbg ? 0.16f : 0.16f, 0.80f);

			VoteDrawText (L.list_x + 10, ry + 3, labels[i], 0,
				!enabled ? col_dim : (selected ? col_gold : (is_dbg ? col_amber : col_white)));
			VoteDrawTextEllipsis (L.list_x + 10, ry + 13, subs[i], (L.list_w - (i == 4 ? 28 : 18)) / step,
				!enabled ? col_dim : col_muted);
			if (i == 4)
			{
				VoteDrawText (L.list_x + L.list_w - step - 10, ry + (L.row_h - 11) / 2, ">", 0,
					!enabled ? col_dim : (selected ? col_gold : col_amber));
			}
		}

		VoteDrawText (L.mx + 12, L.back_y + 4, "Up/Down or Mouse to select   Enter/Click to choose", 0, col_muted);
	}
	else if (cl_vote.screen == VMENU_MAP)
	{
		int col_title_x = L.list_x + 124;
		int max_bsp_chars = 114 / step;
		int meta_col_w = (cl_vote.map_sort_mode == KP_MAPSORT_DATE) ? (10 * step + 10)
			: (cl_vote.map_sort_mode == KP_MAPSORT_POPULAR) ? (5 * step + 8) : 0;
		int max_title_chars = (L.list_w - 140 - meta_col_w) / step;
		if (max_title_chars < 8)
			max_title_chars = 8;

		/* Search / Filter box */
		VoteDrawBox (L.filter_x, L.filter_y, L.filter_w, L.filter_h,
			0.042f, 0.035f, 0.028f, 0.96f, 0.76f, 0.56f, 0.24f, 0.94f);
		VoteDrawText (L.filter_x + 6, L.filter_y + 5, "Filter:", 0, col_amber);
		{
			int fx = L.filter_x + 6 + 8 * step;
			int avail = (L.clear_x - fx - 6) / step;
			if (cl_vote.filter_len > 0)
			{
				char shown[80];
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, blink ? "_" : "");
				VoteDrawTextEllipsis (fx, L.filter_y + 5, shown, avail, col_white);

				/* Clear button */
				VoteDrawBox (L.clear_x, L.clear_y, L.clear_w, L.clear_h,
					0.28f, 0.11f, 0.10f, 0.92f, 0.78f, 0.30f, 0.24f, 0.88f);
				VoteDrawText (L.clear_x + 4, L.clear_y + 3, "Clear", 0, col_white);
			}
			else
			{
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				VoteDrawTextEllipsis (fx, L.filter_y + 5,
					blink ? "_ Type BSP name or map title..." : "  Type BSP name or map title...",
					avail, col_dim);
			}
		}

		/* Column header & match count */
		VoteDrawText (L.list_x + 6, L.list_y - 13, "BSP NAME", 0, col_brass);
		VoteDrawText (col_title_x, L.list_y - 13, "MAP TITLE", 0, col_brass);
		{
			char cnt_str[48];
			int cw;
			if (!cl_vote.maps_ready && (cl_vote.server_kpx || cl_vote.legacy_ml_state != 0))
				Com_sprintf (cnt_str, sizeof(cnt_str), "Loading... %d maps", cl_vote.map_count);
			else
				Com_sprintf (cnt_str, sizeof(cnt_str), "%d / %d maps", cl_vote.filtered_count, cl_vote.map_count);
			cw = (int)strlen (cnt_str) * step;
			VoteDrawText (L.list_x + L.list_w - cw - 4, L.list_y - 13, cnt_str, 0, col_gold);
		}

		/* Map list container */
		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.filtered_count <= 0)
		{
			const char *empty_msg = (cl_vote.map_count == 0 && !cl_vote.maps_ready && (cl_vote.server_kpx || cl_vote.legacy_ml_state != 0))
				? "Loading server map list..."
				: "No maps match your filter.";
			VoteDrawText (L.list_x + 12, L.list_y + 12, empty_msg, 0, col_muted);
		}
		else
		{
			int list_inner_w = (cl_vote.filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				const kp_vote_map_t *m;
				qboolean selected;

				if (idx >= cl_vote.filtered_count)
					break;
				m = &cl_vote.maps[cl_vote.filtered_idx[idx]];
				selected = (idx == cl_vote.sel);

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 6, ry + 3, m->bsp, max_bsp_chars, selected ? col_gold : col_white);
				if (m->title[0])
					VoteDrawTextEllipsis (col_title_x, ry + 3, m->title, max_title_chars, selected ? col_white : col_muted);
				else
					VoteDrawText (col_title_x, ry + 3, "(untitled)", max_title_chars, col_dim);
				if (cl_vote.map_sort_mode == KP_MAPSORT_POPULAR && m->plays > 0)
				{
					char pstr[16];
					int pw;
					Com_sprintf (pstr, sizeof(pstr), "%dx", m->plays);
					pw = (int)strlen (pstr) * step;
					VoteDrawText (L.list_x + list_inner_w - pw - 4, ry + 3, pstr, 0,
						selected ? col_gold : col_amber);
				}
				else if (cl_vote.map_sort_mode == KP_MAPSORT_DATE && m->mtime > 0u)
				{
					char dstr[16];
					int dw;
					KP_Vote_FormatMapDate (m->mtime, dstr, sizeof(dstr));
					if (dstr[0])
					{
						dw = (int)strlen (dstr) * step;
						VoteDrawText (L.list_x + list_inner_w - dw - 4, ry + 3, dstr, 0,
							selected ? col_gold : col_amber);
					}
				}
			}

			/* Proportional scrollbar */
			if (cl_vote.filtered_count > L.vis_rows)
				VoteDrawScrollbar (L.list_x + L.list_w - 6, L.list_y + 1, 5, L.vis_rows * L.row_h - 2,
					cl_vote.scroll, L.vis_rows, cl_vote.filtered_count);
		}

		/* Back button + footer hint + lower-right A - Z / Popular / Date sort cycler */
		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		{
			int hx = L.back_x + L.back_w + 10;
			int havail = (L.sort_x - 8 - hx) / step;
			if (havail > 0)
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Type to filter   Enter/Click: Start Map Vote", havail, col_muted);
		}
		{
			const char *sort_lbl = KP_Vote_MapSortLabel (cl_vote.map_sort_mode);
			qboolean sort_active = (cl_vote.map_sort_mode != KP_MAPSORT_ALPHA);
			qboolean sort_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.sort_x, L.sort_y, L.sort_w, L.sort_h);
			int slx = L.sort_x + (L.sort_w - (int)strlen (sort_lbl) * step) / 2;
			if (slx < L.sort_x + 3) slx = L.sort_x + 3;
			VoteDrawButton (L.sort_x, L.sort_y, L.sort_w, L.sort_h, true, sort_hover);
			VoteDrawText (slx, L.sort_y + 4, sort_lbl, 0,
				(sort_hover || sort_active) ? col_gold : col_white);
		}
	}
	else if (cl_vote.screen == VMENU_SERVER)
	{
		int list_inner_w = (cl_vote.srv_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
		int col_ping_x = L.list_x + list_inner_w - 4 * step - 4;
		int col_plr_x = col_ping_x - 6 * step - 6;
		int col_map_x = col_plr_x - 13 * step - 6;
		int max_name_chars = (col_map_x - (L.list_x + 6) - 6) / step;
		int max_map_chars = (col_plr_x - col_map_x - 6) / step;
		qboolean refreshing = (Sys_Milliseconds () < vote_server_refresh_until_ms);

		if (max_name_chars < 10) max_name_chars = 10;
		if (max_map_chars < 6) max_map_chars = 6;

		/* Search / Filter box */
		VoteDrawBox (L.filter_x, L.filter_y, L.filter_w, L.filter_h,
			0.042f, 0.035f, 0.028f, 0.96f, 0.76f, 0.56f, 0.24f, 0.94f);
		VoteDrawText (L.filter_x + 6, L.filter_y + 5, "Filter:", 0, col_amber);
		{
			int fx = L.filter_x + 6 + 8 * step;
			int avail = (L.clear_x - fx - 6) / step;
			if (cl_vote.filter_len > 0)
			{
				char shown[80];
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, blink ? "_" : "");
				VoteDrawTextEllipsis (fx, L.filter_y + 5, shown, avail, col_white);

				VoteDrawBox (L.clear_x, L.clear_y, L.clear_w, L.clear_h,
					0.28f, 0.11f, 0.10f, 0.92f, 0.78f, 0.30f, 0.24f, 0.88f);
				VoteDrawText (L.clear_x + 4, L.clear_y + 3, "Clear", 0, col_white);
			}
			else
			{
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				VoteDrawTextEllipsis (fx, L.filter_y + 5,
					blink ? "_ Type server name, map, mode, or IP..." : "  Type server name, map, mode, or IP...",
					avail, col_dim);
			}
		}

		/* Column headers */
		VoteDrawText (L.list_x + 6, L.list_y - 13, "SERVER", 0, col_brass);
		VoteDrawText (col_map_x, L.list_y - 13, "MAP", 0, col_brass);
		VoteDrawText (col_plr_x, L.list_y - 13, "PLR", 0, col_brass);
		VoteDrawText (col_ping_x, L.list_y - 13, "PING", 0, col_brass);

		/* Server list container */
		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.srv_filtered_count <= 0)
		{
			const char *empty_msg = refreshing
				? "Querying public Kingpin servers..."
				: (vote_server_count == 0
					? "No public servers responded. Click Refresh to retry."
					: "No servers match your filter.");
			VoteDrawText (L.list_x + 12, L.list_y + 12, empty_msg, 0, col_muted);
		}
		else
		{
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				const vote_server_entry_t *e;
				qboolean selected, is_here;
				char name_buf[96], plr_buf[16], ping_buf[16];

				if (idx >= cl_vote.srv_filtered_count)
					break;
				e = &vote_servers[cl_vote.srv_filtered_idx[idx]];
				selected = (idx == cl_vote.sel);
				is_here = CL_Vote_IsCurrentServer (&e->adr);

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				if (is_here)
					Com_sprintf (name_buf, sizeof(name_buf), "[HERE] %s", e->info.name);
				else
					VoteCopyStr (name_buf, e->info.name, sizeof(name_buf));

				if (e->info.players >= 0 && e->info.maxplayers > 0)
					Com_sprintf (plr_buf, sizeof(plr_buf), "%2d/%-2d", e->info.players, e->info.maxplayers);
				else
					Com_sprintf (plr_buf, sizeof(plr_buf), " -- ");

				if (e->info.ping >= 0)
					Com_sprintf (ping_buf, sizeof(ping_buf), "%3d", e->info.ping > 999 ? 999 : e->info.ping);
				else
					Com_sprintf (ping_buf, sizeof(ping_buf), " --");

				VoteDrawTextEllipsis (L.list_x + 6, ry + 3, name_buf, max_name_chars,
					is_here ? col_dim : (selected ? col_gold : col_white));
				VoteDrawTextEllipsis (col_map_x, ry + 3, e->info.map[0] ? e->info.map : "-", max_map_chars,
					is_here ? col_dim : (selected ? col_white : col_muted));
				VoteDrawText (col_plr_x, ry + 3, plr_buf, 0,
					is_here ? col_dim : (e->info.players > 0 ? col_green : col_muted));
				VoteDrawText (col_ping_x, ry + 3, ping_buf, 0,
					is_here ? col_dim : (e->info.ping >= 0 && e->info.ping < 80 ? col_amber : col_muted));
			}

			/* Proportional scrollbar */
			if (cl_vote.srv_filtered_count > L.vis_rows)
				VoteDrawScrollbar (L.list_x + L.list_w - 6, L.list_y + 1, 5, L.vis_rows * L.row_h - 2,
					cl_vote.scroll, L.vis_rows, cl_vote.srv_filtered_count);
		}

		/* Back + Refresh buttons + footer hint */
		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			qboolean ref_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.refresh_x, L.refresh_y, L.refresh_w, L.refresh_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);

			VoteDrawButton (L.refresh_x, L.refresh_y, L.refresh_w, L.refresh_h, true, ref_hover);
			VoteDrawText (L.refresh_x + 7, L.refresh_y + 4, "Refresh", 0, ref_hover ? col_gold : col_white);
		}

		{
			int hx = L.refresh_x + L.refresh_w + 10;
			int havail = (L.mx + L.mw - 10 - hx) / step;
			const char *hint = cl_vote.server_kpx
				? "Enter/Click: Vote to Move Everyone"
				: "Requires a KPX server";
			VoteDrawTextEllipsis (hx, L.back_y + 4, hint, havail, cl_vote.server_kpx ? col_muted : col_gold);
		}
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.kick_count <= 0)
		{
			VoteDrawText (L.list_x + 12, L.list_y + 14, "No other players connected to kick.", 0, col_muted);
		}
		else
		{
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				int slot;
				qboolean selected;

				if (idx >= cl_vote.kick_count)
					break;
				slot = cl_vote.kick_slots[idx];
				selected = (idx == cl_vote.sel);

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, L.list_w - 2, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_w - 2, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 10, ry + 5,
					va ("#%d  %s", slot, cl.clientinfo[slot].name),
					(L.list_w - 20) / step, selected ? col_gold : col_white);
			}
		}

		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		VoteDrawText (L.back_x + L.back_w + 10, L.back_y + 4, "Enter/Click: Start Kick Vote", 0, col_muted);
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		int cur_mode = CL_Vote_GetBotMode ();
		int cur_skill_tier = CL_Vote_GetBotSkillTier ();
		int cur_chat_on = CL_Vote_GetLiveBool ("jb_chat", 1);
		int list_inner_w = (NUM_VOTE_BOT_ITEMS > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
		qboolean blink = ((cls.realtime / 450) & 1) != 0;

		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		for (i = 0; i < L.vis_rows; i++)
		{
			int idx = cl_vote.scroll + i;
			int ry = L.list_y + i * L.row_h;
			const vote_bot_item_t *bi;
			qboolean selected;

			if (idx >= NUM_VOTE_BOT_ITEMS)
				break;
			bi = &s_vote_bot_items[idx];
			selected = (idx == cl_vote.sel);

			if (bi->kind == VBOT_SKILL_BTNS)
			{
				int t;
				if (selected)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.16f, 0.12f, 0.07f, 0.86f);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawText (L.list_x + 8, ry + (L.row_h - 8) / 2, bi->label, 0, selected ? col_gold : col_white);

				for (t = 0; t < KP_VOTE_BOTSKILL_COUNT; t++)
				{
					int bx, by, bw, bh, tx, ty;
					const char *tlbl = KP_Vote_BotSkillTierLabel (t);
					int lw = (int)strlen (tlbl) * step;
					qboolean is_cur_tier = (t == cur_skill_tier);
					qboolean is_hov = (t == cl_vote.bot_skill_hover) || (selected && t == cl_vote.bot_skill_sel);

					CL_Vote_GetBotSkillBtnRect (&L, list_inner_w, ry, t, &bx, &by, &bw, &bh);
					if (is_cur_tier)
					{
						/* Currently active difficulty: lit in the exact menu gold palette */
						VoteDrawBox (bx, by, bw, bh, 0.32f, 0.22f, 0.09f, 0.94f, 0.90f, 0.67f, 0.26f, 0.96f);
					}
					else if (is_hov)
					{
						VoteDrawBox (bx, by, bw, bh, 0.21f, 0.15f, 0.085f, 0.92f, 0.78f, 0.58f, 0.25f, 0.92f);
					}
					else
					{
						VoteDrawBox (bx, by, bw, bh, 0.105f, 0.088f, 0.072f, 0.86f, 0.36f, 0.28f, 0.18f, 0.76f);
					}
					tx = bx + (bw - lw) / 2;
					if (tx < bx + 2) tx = bx + 2;
					ty = by + (bh - 8) / 2;
					VoteDrawText (tx, ty, tlbl, (bw - 4) / step,
						is_cur_tier ? col_gold : (is_hov ? col_white : col_muted));
				}
			}
			else if (bi->kind == VBOT_COUNT_NUM)
			{
				qboolean editing = (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS);
				int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
				char raw[32], cur_str[32], disp[24];
				int cur_cnt, parsed = 0;
				qboolean val_ok = editing && (KP_Vote_ValidateNumericInput (cl_vote.num_buf, 2, 24, 1, &parsed) != 0);

				if (selected || editing)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.24f, 0.17f, 0.08f, 0.90f);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				CL_Vote_GetLiveCvarStr ("jb_min_players", "0", raw, sizeof(raw));
				cur_cnt = atoi (raw);
				if (cur_cnt <= 0)
					Com_sprintf (cur_str, sizeof(cur_str), "Now: Auto");
				else
					Com_sprintf (cur_str, sizeof(cur_str), "Now: %d", cur_cnt);

				CL_Vote_GetBotCountNumRects (&L, list_inner_w, ry,
					&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);

				VoteDrawText (L.list_x + 8, ry + 3, bi->label, 0, (selected || editing) ? col_gold : col_white);
				VoteDrawTextEllipsis (L.list_x + 8, ry + 13, bi->sub, (170) / step, col_muted);
				VoteDrawText (L.list_x + 186, ry + (L.row_h - 8) / 2, cur_str, (in_x - (L.list_x + 190)) / step, col_amber);

				if (editing)
				{
					VoteDrawBox (in_x, in_y, in_w, in_h, 0.035f, 0.028f, 0.022f, 0.98f, 0.96f, 0.76f, 0.30f, 0.98f);
					Com_sprintf (disp, sizeof(disp), "%s%s", cl_vote.num_buf, blink ? "_" : "");
					VoteDrawTextEllipsis (in_x + 5, in_y + (in_h - 8) / 2, disp, (in_w - 8) / step, col_white);
				}
				else
				{
					VoteDrawBox (in_x, in_y, in_w, in_h, 0.055f, 0.045f, 0.036f, 0.92f, 0.44f, 0.34f, 0.20f, 0.84f);
					VoteDrawTextEllipsis (in_x + 5, in_y + (in_h - 8) / 2, "Type #", (in_w - 8) / step, col_dim);
				}

				if (editing && val_ok)
					VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.12f, 0.30f, 0.13f, 0.94f, 0.40f, 0.82f, 0.38f, 0.95f);
				else if (editing && cl_vote.num_len > 0)
					VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.34f, 0.11f, 0.10f, 0.92f, 0.86f, 0.28f, 0.22f, 0.90f);
				else
					VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.15f, 0.115f, 0.082f, 0.90f, 0.56f, 0.42f, 0.21f, 0.86f);
				{
					int vtx = btn_x + (btn_w - 4 * step) / 2;
					if (vtx < btn_x + 2) vtx = btn_x + 2;
					VoteDrawText (vtx, btn_y + (btn_h - 8) / 2, "Vote", 4,
						(editing && val_ok) ? col_green : ((editing && cl_vote.num_len > 0) ? col_red : (selected ? col_white : col_muted)));
				}
			}
			else if (bi->kind == VBOT_CHAT_TOGGLE)
			{
				/* Toggle option: ONLY show the option that isn't currently on */
				const char *lbl = cur_chat_on ? "Bot Chat: Turn Off" : "Bot Chat: Turn On";
				const char *sub = cur_chat_on
					? "Currently ON - vote to mute bot chat messages"
					: "Currently OFF - vote to enable bot banter and team radio";

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 8, ry + 3, lbl, (list_inner_w - 14) / step, selected ? col_gold : col_white);
				VoteDrawTextEllipsis (L.list_x + 8, ry + 13, sub, (list_inner_w - 14) / step, col_muted);
			}
			else
			{
				qboolean is_cur = (bi->kind == VBOT_MODE && bi->mode_wire == cur_mode);
				char lbuf[80];

				if (is_cur)
					Com_sprintf (lbuf, sizeof(lbuf), "%s  (Current)", bi->label);
				else
					VoteCopyStr (lbuf, bi->label, sizeof(lbuf));

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 8, ry + 3, lbuf, (list_inner_w - (bi->kind == VBOT_ADDBOT ? 26 : 14)) / step,
					is_cur ? col_gold : (selected ? col_gold : col_white));
				VoteDrawTextEllipsis (L.list_x + 8, ry + 13, bi->sub, (list_inner_w - (bi->kind == VBOT_ADDBOT ? 26 : 14)) / step,
					is_cur ? col_dim : col_muted);
				if (bi->kind == VBOT_ADDBOT)
				{
					VoteDrawText (L.list_x + list_inner_w - step - 8, ry + (L.row_h - 8) / 2, ">", 0,
						selected ? col_gold : col_amber);
				}
			}
		}

		if (NUM_VOTE_BOT_ITEMS > L.vis_rows)
			VoteDrawScrollbar (L.list_x + L.list_w - 6, L.list_y + 1, 5, L.vis_rows * L.row_h - 2,
				cl_vote.scroll, L.vis_rows, NUM_VOTE_BOT_ITEMS);

		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		{
			int hx = L.back_x + L.back_w + 10;
			int havail = (L.mx + L.mw - 10 - hx) / step;
			if (cl_vote.num_err[0])
				VoteDrawTextEllipsis (hx, L.back_y + 4, cl_vote.num_err, havail, col_red);
			else if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_BOTS)
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Type 0 (Auto) or 2..24   Enter/Vote: Submit   Esc: Cancel", havail, col_gold);
			else
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Click/Enter: Vote   Left/Right: Pick Bot Skill", havail, col_muted);
		}
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		char cv[64], val[64];
		qboolean has_pair = CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val));
		qboolean pair_safe = has_pair && (KP_Vote_IsSafeServerCvar (cv, val) != 0);
		int list_inner_w = (cl_vote.set_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
		int col_cur_x = L.list_x + 180;
		int col_act_x = L.list_x + list_inner_w - 154;
		int max_lbl_chars = (col_cur_x - (L.list_x + 6) - 6) / step;
		int max_cur_chars = (col_act_x - col_cur_x - 6) / step;
		int call_w = 56;
		int call_x = L.clear_x - call_w - 4;
		qboolean top_focused = !cl_vote.num_edit_active;
		qboolean blink = ((cls.realtime / 450) & 1) != 0;

		if (max_lbl_chars < 10) max_lbl_chars = 10;
		if (max_cur_chars < 8) max_cur_chars = 8;

		/* Custom "<cvar> <value>" input + preset filter box */
		VoteDrawBox (L.filter_x, L.filter_y, L.filter_w, L.filter_h,
			0.042f, 0.035f, 0.028f, 0.96f,
			has_pair ? (pair_safe ? 0.38f : 0.88f) : (top_focused ? 0.76f : 0.42f),
			has_pair ? (pair_safe ? 0.80f : 0.28f) : (top_focused ? 0.56f : 0.32f),
			has_pair ? (pair_safe ? 0.38f : 0.22f) : (top_focused ? 0.24f : 0.18f), 0.95f);
		VoteDrawText (L.filter_x + 6, L.filter_y + 5, "Set:", 0, col_amber);
		{
			int fx = L.filter_x + 6 + 5 * step;
			int right_edge = cl_vote.filter_len > 0 ? (has_pair ? call_x - 4 : L.clear_x - 4) : (L.filter_x + L.filter_w - 6);
			int avail = (right_edge - fx) / step;
			if (cl_vote.filter_len > 0)
			{
				char shown[80];
				Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, (top_focused && blink) ? "_" : "");
				VoteDrawTextEllipsis (fx, L.filter_y + 5, shown, avail, col_white);

				if (has_pair)
				{
					if (pair_safe)
					{
						VoteDrawBox (call_x, L.clear_y, call_w, L.clear_h,
							0.12f, 0.30f, 0.13f, 0.92f, 0.40f, 0.82f, 0.38f, 0.95f);
						VoteDrawText (call_x + 5, L.clear_y + 3, "Call Vote", 0, col_green);
					}
					else
					{
						VoteDrawBox (call_x, L.clear_y, call_w, L.clear_h,
							0.36f, 0.11f, 0.10f, 0.90f, 0.86f, 0.28f, 0.22f, 0.88f);
						VoteDrawText (call_x + 7, L.clear_y + 3, "Blocked", 0, col_red);
					}
				}
				VoteDrawBox (L.clear_x, L.clear_y, L.clear_w, L.clear_h,
					0.28f, 0.11f, 0.10f, 0.92f, 0.78f, 0.30f, 0.24f, 0.88f);
				VoteDrawText (L.clear_x + 4, L.clear_y + 3, "Clear", 0, col_white);
			}
			else
			{
				VoteDrawTextEllipsis (fx, L.filter_y + 5,
					(top_focused && blink) ? "_ Filter settings or type '<cvar> <value>'..." : "  Filter settings or type '<cvar> <value>'...",
					avail, col_dim);
			}
		}

		VoteDrawText (L.list_x + 6, L.list_y - 13, "SETTING", 0, col_brass);
		VoteDrawText (col_cur_x, L.list_y - 13, "CURRENT", 0, col_brass);
		VoteDrawText (col_act_x, L.list_y - 13, "VOTE VALUE / ACTION", 0, col_brass);

		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.set_filtered_count <= 0)
		{
			const char *emsg = has_pair
				? (pair_safe ? "Press Enter or click 'Call Vote' above to vote this setting."
					: "Blocked: sensitive/admin server cvars cannot be voted.")
				: "No settings match. Type '<cvar> <value>' (e.g. timelimit 25).";
			VoteDrawTextEllipsis (L.list_x + 10, L.list_y + 12, emsg, (L.list_w - 20) / step,
				has_pair ? (pair_safe ? col_green : col_red) : col_muted);
		}
		else
		{
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				int sidx;
				const vote_setting_def_t *s;
				qboolean selected;

				if (idx >= cl_vote.set_filtered_count)
					break;
				sidx = cl_vote.set_filtered_idx[idx];
				s = &s_vote_settings[sidx];
				selected = (idx == cl_vote.sel);

				if (s->kind == VSET_NUMERIC)
				{
					qboolean editing = (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_SETTINGS && cl_vote.num_edit_idx == sidx);
					int in_x, in_y, in_w, in_h, btn_x, btn_y, btn_w, btn_h;
					char cur_str[32], disp[24];
					int parsed = 0;
					qboolean val_ok = editing && (KP_Vote_ValidateNumericInput (cl_vote.num_buf, s->min_val, s->max_val, s->allow_zero, &parsed) != 0);

					if (editing || selected)
						re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.24f, 0.17f, 0.08f, 0.90f);
					else if (i & 1)
						re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

					CL_Vote_FormatNumericCurrent (s, cur_str, sizeof(cur_str));
					CL_Vote_GetSettingsNumRects (&L, list_inner_w, ry,
						&in_x, &in_y, &in_w, &in_h, &btn_x, &btn_y, &btn_w, &btn_h);

					VoteDrawTextEllipsis (L.list_x + 6, ry + (L.row_h - 8) / 2, s->label, max_lbl_chars,
						(editing || selected) ? col_gold : col_white);
					VoteDrawTextEllipsis (col_cur_x, ry + (L.row_h - 8) / 2, cur_str, max_cur_chars, col_amber);

					if (editing)
					{
						VoteDrawBox (in_x, in_y, in_w, in_h, 0.035f, 0.028f, 0.022f, 0.98f, 0.96f, 0.76f, 0.30f, 0.98f);
						Com_sprintf (disp, sizeof(disp), "%s%s", cl_vote.num_buf, blink ? "_" : "");
						VoteDrawTextEllipsis (in_x + 4, in_y + (in_h - 8) / 2, disp, (in_w - 6) / step, col_white);
					}
					else
					{
						VoteDrawBox (in_x, in_y, in_w, in_h, 0.055f, 0.045f, 0.036f, 0.92f, 0.44f, 0.34f, 0.20f, 0.84f);
						VoteDrawTextEllipsis (in_x + 4, in_y + (in_h - 8) / 2,
							(selected && s->allow_zero) ? "0=Unlim" : "Type #", (in_w - 6) / step, col_dim);
					}

					if (editing && val_ok)
						VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.12f, 0.30f, 0.13f, 0.94f, 0.40f, 0.82f, 0.38f, 0.95f);
					else if (editing && cl_vote.num_len > 0)
						VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.34f, 0.11f, 0.10f, 0.92f, 0.86f, 0.28f, 0.22f, 0.90f);
					else
						VoteDrawBox (btn_x, btn_y, btn_w, btn_h, 0.15f, 0.115f, 0.082f, 0.90f, 0.56f, 0.42f, 0.21f, 0.86f);
					{
						int vtx = btn_x + (btn_w - 4 * step) / 2;
						if (vtx < btn_x + 2) vtx = btn_x + 2;
						VoteDrawText (vtx, btn_y + (btn_h - 8) / 2, "Vote", 4,
							(editing && val_ok) ? col_green : ((editing && cl_vote.num_len > 0) ? col_red : (selected ? col_white : col_muted)));
					}
				}
				else if (s->kind == VSET_CHOICES && s->choice_count > 0)
				{
					int cur_c = CL_Vote_GetSettingChoiceIdx (s);
					int c;

					if (selected)
						re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.16f, 0.12f, 0.07f, 0.86f);
					else if (i & 1)
						re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

					VoteDrawTextEllipsis (L.list_x + 6, ry + (L.row_h - 8) / 2, s->label, max_lbl_chars,
						selected ? col_gold : col_white);

					for (c = 0; c < s->choice_count; c++)
					{
						int bx, by, bw, bh, tx, ty;
						const char *clbl = s->choice_labels[c] ? s->choice_labels[c] : "";
						int lw = (int)strlen (clbl) * step;
						qboolean is_cur = (c == cur_c);
						qboolean is_hov = selected && ((c == cl_vote.set_choice_hover) || (c == cl_vote.set_choice_sel));

						CL_Vote_GetSettingChoiceBtnRect (&L, list_inner_w, ry, s, c, &bx, &by, &bw, &bh);
						if (is_cur)
						{
							/* Active mode lit in the exact menu gold palette matching Bot Skill */
							VoteDrawBox (bx, by, bw, bh, 0.32f, 0.22f, 0.09f, 0.94f, 0.90f, 0.67f, 0.26f, 0.96f);
						}
						else if (is_hov)
						{
							VoteDrawBox (bx, by, bw, bh, 0.21f, 0.15f, 0.085f, 0.92f, 0.78f, 0.58f, 0.25f, 0.92f);
						}
						else
						{
							VoteDrawBox (bx, by, bw, bh, 0.105f, 0.088f, 0.072f, 0.86f, 0.36f, 0.28f, 0.18f, 0.76f);
						}
						tx = bx + (bw - lw) / 2;
						if (tx < bx + 2) tx = bx + 2;
						ty = by + (bh - 8) / 2;
						VoteDrawText (tx, ty, clbl, (bw - 4) / step,
							is_cur ? col_gold : (is_hov ? col_white : col_muted));
					}
				}
				else
				{
					/* Toggle option: ONLY show the option that isn't currently on */
					int cur_on = CL_Vote_GetLiveBool (s->cvar, atoi (s->fallback));
					const char *act_lbl = cur_on ? "Vote: Turn OFF" : "Vote: Turn ON";
					int pill_x = L.list_x + list_inner_w - 154;
					int pill_w = 150;
					int pill_h = L.row_h - 4;
					int pill_y = ry + (L.row_h - pill_h) / 2;
					int ptx = pill_x + (pill_w - (int)strlen (act_lbl) * step) / 2;

					if (ptx < pill_x + 4) ptx = pill_x + 4;

					if (selected)
						VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
					else if (i & 1)
						re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

					VoteDrawTextEllipsis (L.list_x + 6, ry + (L.row_h - 8) / 2, s->label, max_lbl_chars,
						selected ? col_gold : col_white);
					VoteDrawTextEllipsis (col_cur_x, ry + (L.row_h - 8) / 2,
						cur_on ? "Now: ON" : "Now: OFF", max_cur_chars,
						cur_on ? col_green : col_muted);

					if (selected)
					{
						if (cur_on)
							VoteDrawBox (pill_x, pill_y, pill_w, pill_h, 0.34f, 0.12f, 0.10f, 0.94f, 0.88f, 0.32f, 0.24f, 0.95f);
						else
							VoteDrawBox (pill_x, pill_y, pill_w, pill_h, 0.12f, 0.28f, 0.13f, 0.94f, 0.40f, 0.82f, 0.38f, 0.95f);
					}
					else
					{
						VoteDrawBox (pill_x, pill_y, pill_w, pill_h, 0.12f, 0.098f, 0.078f, 0.88f, 0.42f, 0.33f, 0.20f, 0.82f);
					}
					VoteDrawText (ptx, pill_y + (pill_h - 8) / 2, act_lbl, (pill_w - 6) / step,
						selected ? (cur_on ? col_white : col_green) : col_white);
				}
			}

			if (cl_vote.set_filtered_count > L.vis_rows)
				VoteDrawScrollbar (L.list_x + L.list_w - 6, L.list_y + 1, 5, L.vis_rows * L.row_h - 2,
					cl_vote.scroll, L.vis_rows, cl_vote.set_filtered_count);
		}

		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		{
			int hx = L.back_x + L.back_w + 10;
			int havail = (L.mx + L.mw - 10 - hx) / step;
			if (cl_vote.num_err[0])
				VoteDrawTextEllipsis (hx, L.back_y + 4, cl_vote.num_err, havail, col_red);
			else if (cl_vote.num_edit_active && cl_vote.num_edit_screen == VMENU_SETTINGS)
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Type a number and press Enter or click Vote   Esc: Cancel", havail, col_gold);
			else if (!cl_vote.server_kpx)
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Requires a KPX server (updated kpded2 or KPX host)", havail, col_amber);
			else if (cl_vote.set_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
			{
				const vote_setting_def_t *hs = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
				const char *hdesc = hs->desc_on;
				if (hs->kind == VSET_TOGGLE && CL_Vote_GetLiveBool (hs->cvar, atoi (hs->fallback)) && hs->desc_off)
					hdesc = hs->desc_off;
				VoteDrawTextEllipsis (hx, L.back_y + 4,
					(hdesc && hdesc[0]) ? hdesc : "Click a toggle, or click a number row & type a value to vote",
					havail, col_muted);
			}
			else
				VoteDrawTextEllipsis (hx, L.back_y + 4, "Click a toggle, or click a number row & type a value to vote", havail, col_muted);
		}
	}
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		botdbg_btn_t btns[KP_VOTE_MAX_BOTDBG_BTNS];
		int sec_y[4] = { 0, 0, 0, 0 };
		int n = 0;

		CL_Vote_BuildBotDbgLayout (&L, btns, &n, sec_y);

		VoteDrawText (L.mx + 10, sec_y[0], va ("BEHAVIOR FLAGS  (Mask: 0x%04X)", cl_vote.botdbg_mask), 0, col_amber);
		VoteDrawText (L.mx + 10, sec_y[1], "ANIMATIONS & COMBAT QA", 0, col_amber);
		VoteDrawText (L.mx + 10, sec_y[2], "BAGMAN / ECONOMY QA", 0, col_amber);
		VoteDrawText (L.mx + 10, sec_y[3], "RAGDOLL & PLACEMENT QA", 0, col_amber);

		for (i = 0; i < n; i++)
		{
			const botdbg_btn_t *b = &btns[i];
			qboolean sel = (i == cl_vote.sel);
			qboolean active_on = (b->kind == BDBG_BIT && ((cl_vote.botdbg_mask & (1u << b->ival)) != 0))
				|| (b->kind == BDBG_HUD && cl_vote.botdbg_hud);
			const float *tcol = col_white;

			if (sel)
			{
				VoteDrawBox (b->x, b->y, b->w, b->h, 0.34f, 0.23f, 0.09f, 0.95f, 0.94f, 0.70f, 0.28f, 0.98f);
				tcol = col_gold;
			}
			else if (active_on)
			{
				VoteDrawBox (b->x, b->y, b->w, b->h, 0.11f, 0.24f, 0.12f, 0.88f, 0.36f, 0.76f, 0.38f, 0.88f);
				tcol = col_green;
			}
			else if (b->kind == BDBG_TARGET || b->kind == BDBG_WEAP_CYCLE || b->kind == BDBG_PACE_CYCLE)
			{
				VoteDrawBox (b->x, b->y, b->w, b->h, 0.20f, 0.14f, 0.085f, 0.88f, 0.70f, 0.48f, 0.22f, 0.86f);
				tcol = col_amber;
			}
			else
			{
				VoteDrawBox (b->x, b->y, b->w, b->h, 0.11f, 0.092f, 0.075f, 0.84f, 0.30f, 0.24f, 0.16f, 0.78f);
				tcol = (b->kind == BDBG_BIT) ? col_muted : col_white;
			}

			VoteDrawTextEllipsis (b->x + 4, b->y + (b->h - 8) / 2, b->label, (b->w - 6) / step, tcol);
		}

		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		VoteDrawTextEllipsis (L.back_x + L.back_w + 10, L.back_y + 4,
			"Click any checkbox or action (stays open for rapid QA; sends jb_test)",
			(L.mx + L.mw - 10 - (L.back_x + L.back_w + 10)) / step, col_muted);
	}
	else if (cl_vote.screen == VMENU_ADDBOT)
	{
		int list_inner_w = (cl_vote.bot_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
		int col_slug_x = L.list_x + 158;
		int col_info_x = L.list_x + 266;
		int max_name_chars = (col_slug_x - (L.list_x + 6) - 6) / step;
		int max_slug_chars = (col_info_x - col_slug_x - 6) / step;
		int max_info_chars = (L.list_x + list_inner_w - col_info_x - 4) / step;

		if (max_name_chars < 8) max_name_chars = 8;
		if (max_slug_chars < 6) max_slug_chars = 6;
		if (max_info_chars < 6) max_info_chars = 6;

		/* Search / Filter box (matches VMENU_MAP) */
		VoteDrawBox (L.filter_x, L.filter_y, L.filter_w, L.filter_h,
			0.042f, 0.035f, 0.028f, 0.96f, 0.76f, 0.56f, 0.24f, 0.94f);
		VoteDrawText (L.filter_x + 6, L.filter_y + 5, "Filter:", 0, col_amber);
		{
			int fx = L.filter_x + 6 + 8 * step;
			int avail = (L.clear_x - fx - 6) / step;
			if (cl_vote.filter_len > 0)
			{
				char shown[80];
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, blink ? "_" : "");
				VoteDrawTextEllipsis (fx, L.filter_y + 5, shown, avail, col_white);

				VoteDrawBox (L.clear_x, L.clear_y, L.clear_w, L.clear_h,
					0.28f, 0.11f, 0.10f, 0.92f, 0.78f, 0.30f, 0.24f, 0.88f);
				VoteDrawText (L.clear_x + 4, L.clear_y + 3, "Clear", 0, col_white);
			}
			else
			{
				qboolean blink = ((cls.realtime / 450) & 1) != 0;
				VoteDrawTextEllipsis (fx, L.filter_y + 5,
					blink ? "_ Type bot name or slug..." : "  Type bot name or slug...",
					avail, col_dim);
			}
		}

		/* Column headers & match count */
		VoteDrawText (L.list_x + 6, L.list_y - 13, "BOT NAME", 0, col_brass);
		VoteDrawText (col_slug_x, L.list_y - 13, "SLUG", 0, col_brass);
		VoteDrawText (col_info_x, L.list_y - 13, "DETAILS", 0, col_brass);
		{
			char cnt_str[48];
			int cw;
			if (!cl_vote.bots_ready && cl_vote.bots_requested)
				Com_sprintf (cnt_str, sizeof(cnt_str), "Loading... %d bots", cl_vote.bot_count);
			else
				Com_sprintf (cnt_str, sizeof(cnt_str), "%d / %d bots", cl_vote.bot_filtered_count, cl_vote.bot_count);
			cw = (int)strlen (cnt_str) * step;
			VoteDrawText (L.list_x + L.list_w - cw - 4, L.list_y - 13, cnt_str, 0, col_gold);
		}

		/* Bot list container */
		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.bot_filtered_count <= 0)
		{
			const char *empty_msg = (cl_vote.bot_count == 0 && !cl_vote.bots_ready && cl_vote.bots_requested)
				? "Loading server bot roster..."
				: "No bots match your filter.";
			VoteDrawText (L.list_x + 12, L.list_y + 12, empty_msg, 0, col_muted);
		}
		else
		{
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				const kp_vote_bot_t *b;
				qboolean selected;

				if (idx >= cl_vote.bot_filtered_count)
					break;
				b = &cl_vote.bots[cl_vote.bot_filtered_idx[idx]];
				selected = (idx == cl_vote.sel);

				if (selected)
					VoteDrawSelectedRow (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 6, ry + 3, b->name, max_name_chars, selected ? col_gold : col_white);
				VoteDrawTextEllipsis (col_slug_x, ry + 3, b->slug, max_slug_chars, selected ? col_white : col_muted);
				if (b->info[0])
					VoteDrawTextEllipsis (col_info_x, ry + 3, b->info, max_info_chars,
						strstr (b->info, "Manual") ? col_amber : (selected ? col_white : col_muted));
			}

			/* Proportional scrollbar */
			if (cl_vote.bot_filtered_count > L.vis_rows)
				VoteDrawScrollbar (L.list_x + L.list_w - 6, L.list_y + 1, 5, L.vis_rows * L.row_h - 2,
					cl_vote.scroll, L.vis_rows, cl_vote.bot_filtered_count);
		}

		{
			qboolean back_hover = cl_vote.cursor_valid
				&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h);
			VoteDrawButton (L.back_x, L.back_y, L.back_w, L.back_h, false, back_hover);
			VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, back_hover ? col_gold : col_white);
		}
		VoteDrawTextEllipsis (L.back_x + L.back_w + 10, L.back_y + 4,
			"Type to filter   Enter/Click: Vote to Add Bot",
			(L.mx + L.mw - 10 - (L.back_x + L.back_w + 10)) / step, col_muted);
	}

	/* Draw custom cursor when OS cursor is hidden (fullscreen) */
	if (cl_vote.cursor_draw_custom && cl_vote.cursor_valid)
		VoteDrawCursor ((int)cl_vote.cursor_x, (int)cl_vote.cursor_y);

	if (con_s > 1.0f && re.Set2DScale)
		re.Set2DScale (1.0f);
}
