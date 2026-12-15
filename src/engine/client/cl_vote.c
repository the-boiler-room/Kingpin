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
#include "cl_vote.h"

#include <ctype.h>

extern float	SCR_ConScale (void);
extern int		con_chat_top_y;		/* console.c: top pixel Y of active lower-left chat block */

typedef enum
{
	VMENU_MAIN = 0,
	VMENU_MAP = 1,
	VMENU_KICK = 2,
	VMENU_SERVER = 3,
	VMENU_BOTS = 4,
	VMENU_SETTINGS = 5,
	VMENU_BOTDBG = 6
} vote_menu_screen_t;

#define KP_VOTE_MAX_SETTINGS	32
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
	int				legacy_ml_state;	/* 0 = idle, 1 = waiting for header, 2 = collecting rows */
	int				legacy_ml_time;		/* realtime when cmd maplist was sent */
	int				legacy_ml_last_ms;	/* realtime of last received maplist row */
	int				legacy_ml_mode;		/* cached gamemode for local fallback (0=SP,1=DM,2=Bagman) */
	int				bot_mode;			/* 0 = On (auto-fill), 1 = Off, 2 = Level Teams only */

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
	int				srv_filtered_idx[KP_VOTE_MAX_SERVERS];
	int				srv_filtered_count;
	int				kick_slots[MAX_CLIENTS];
	int				kick_count;

	/* Mouse state in virtual ConScale coordinates */
	float			cursor_x;
	float			cursor_y;
	qboolean		cursor_valid;
	qboolean		cursor_draw_custom;
} cl_vote_state_t;

static cl_vote_state_t	cl_vote;
static cvar_t			*cl_vote_menu = NULL;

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
	vote_status_legacy = (VoteGametypeSupportsLegacyVote (gt) || VoteGametypeSupportsLegacyVote (mod)) ? true : false;
	if (vote_status_legacy)
		cl_vote.server_legacy_vote = true;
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
	if (ba > 0.0f)
	{
		re.DrawFillRGBAlpha (x, y, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + h - 1, w, 1, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x, y + 1, 1, h - 2, br, bg, bb, ba);
		re.DrawFillRGBAlpha (x + w - 1, y + 1, 1, h - 2, br, bg, bb, ba);
	}
}

static int VoteMapCmp (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	return Q_stricmp (ma->bsp, mb->bsp);
}

static void CL_Vote_RebuildFilteredMaps (void)
{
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
			|| !Q_stricmp (cl.gamedir, "crash")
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

static void CL_Vote_AddLegacyMap (const char *bsp)
{
	int i;
	kp_vote_map_t *m;

	if (!bsp || !bsp[0] || cl_vote.map_count >= KP_VOTE_MAX_MAPS)
		return;
	for (i = 0; i < cl_vote.map_count; i++)
	{
		if (Q_stricmp (cl_vote.maps[i].bsp, bsp) == 0)
			return;
	}

	m = &cl_vote.maps[cl_vote.map_count++];
	memset (m, 0, sizeof(*m));
	VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
	/* Enrich with local BSP title if installed, but keep map even if server-only (auto-downloadable) */
	FS_ReadBspMeta (bsp, m->title, sizeof(m->title), &m->flags);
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

			m = &all_maps[all_count++];
			memset (m, 0, sizeof(*m));
			VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
			FS_ReadBspMeta (bsp, m->title, sizeof(m->title), &m->flags);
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

	if (cl_vote.map_count > 1)
		qsort (cl_vote.maps, (size_t)cl_vote.map_count, sizeof(cl_vote.maps[0]), VoteMapCmp);
	cl_vote.maps_ready = true;
	cl_vote.maps_requested = false;
	cl_vote.maps_from_fallback = true;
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
			if (cl_vote.map_count > 1)
				qsort (cl_vote.maps, (size_t)cl_vote.map_count, sizeof(cl_vote.maps[0]), VoteMapCmp);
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

typedef struct
{
	const char	*label;
	const char	*sub;
	const char	*cmd;
	int			mode_wire;	/* >=0 for bot mode rows (0/1/2), -1 for direct bot vote cmds */
} vote_bot_item_t;

static const vote_bot_item_t s_vote_bot_items[] = {
	{ "Bot Mode: Off",              "Remove all bots until all human players leave",                     "cmd vote nobots\n",           1 },
	{ "Bot Mode: On (Auto-Fill)",   "Auto-fill maps up to minimum-viable player counts",                 "cmd vote bots\n",             0 },
	{ "Bot Mode: Level Teams",      "Only spawn bots to balance uneven teams (0 bots when even)",        "cmd vote levelbots\n",        2 },
	{ "More Bots (+2)",             "Vote to increase target bot count on this server",                  "cmd vote morebots\n",        -1 },
	{ "Fewer Bots (-2)",            "Vote to decrease target bot count on this server",                  "cmd vote lessbots\n",        -1 },
	{ "Reset Bot Count (Default)",  "Restore the server's default map bot count",                        "cmd vote botcount default\n",-1 },
	{ "Bot Skill: Easy (1)",        "Vote for easier bot aim and reaction speed",                        "cmd vote botskill 1\n",      -1 },
	{ "Bot Skill: Normal (2)",      "Vote for balanced standard bot difficulty",                         "cmd vote botskill 2\n",      -1 },
	{ "Bot Skill: Hard (3)",        "Vote for aggressive high-accuracy bots",                            "cmd vote botskill 3\n",      -1 },
	{ "Bot Skill: Nightmare (4)",   "Vote for maximum bot difficulty",                                   "cmd vote botskill 4\n",      -1 },
	{ "Bot Chat: On",               "Enable bot banter and team radio chatter",                          "cmd vote botchat on\n",      -1 },
	{ "Bot Chat: Off",              "Mute bot chat messages",                                            "cmd vote botchat off\n",     -1 }
};
#define NUM_VOTE_BOT_ITEMS ((int)(sizeof(s_vote_bot_items) / sizeof(s_vote_bot_items[0])))

typedef struct
{
	const char	*cvar;
	const char	*val;
	const char	*label;
	const char	*desc;
} vote_setting_preset_t;

static const vote_setting_preset_t s_vote_settings[] = {
	{ "timelimit",        "15",   "Time Limit: 15 min",          "Set match timelimit to 15 minutes" },
	{ "timelimit",        "20",   "Time Limit: 20 min",          "Set match timelimit to 20 minutes" },
	{ "timelimit",        "30",   "Time Limit: 30 min",          "Set match timelimit to 30 minutes" },
	{ "timelimit",        "0",    "Time Limit: Unlimited",       "Remove match timelimit (timelimit 0)" },
	{ "cashlimit",        "3000", "Bagman Cash Limit: $3000",    "Set Bagman cashlimit to $3000" },
	{ "cashlimit",        "5000", "Bagman Cash Limit: $5000",    "Set Bagman cashlimit to $5000" },
	{ "cashlimit",        "0",    "Bagman Cash Limit: Unlimited","Remove Bagman cashlimit (cashlimit 0)" },
	{ "fraglimit",        "30",   "Frag Limit: 30",              "Set fraglimit to 30" },
	{ "fraglimit",        "50",   "Frag Limit: 50",              "Set fraglimit to 50" },
	{ "fraglimit",        "0",    "Frag Limit: Unlimited",       "Remove fraglimit (fraglimit 0)" },
	{ "sv_reload_cancel", "1",    "Reload Cancel: ON",           "Allow switching weapons to cancel reloads" },
	{ "sv_reload_cancel", "0",    "Reload Cancel: OFF (Stock)",  "Require reloads to finish before switching" },
	{ "sv_gravity",       "800",  "Gravity: Normal (800)",       "Standard Kingpin gravity" },
	{ "sv_gravity",       "400",  "Gravity: Low (400)",          "Half gravity low-G match" },
	{ "sv_easy_ladders",  "1",    "Easy Ladders: ON",            "Allow detaching smoothly from ladders" },
	{ "sv_easy_ladders",  "0",    "Easy Ladders: OFF (Stock)",   "Classic sticky Kingpin ladders" },
	{ "sv_auto_balance",  "1",    "Auto-Balance Teams: ON",      "Rebalance teams between rounds by skill" },
	{ "sv_auto_balance",  "0",    "Auto-Balance Teams: OFF",     "Keep teams fixed between rounds" },
	{ "sv_stealth_doors", "1",    "Stealth Doors: ON",           "Hold +activate to open doors silently" },
	{ "sv_stealth_doors", "0",    "Stealth Doors: OFF",          "Always open doors at full speed" },
	{ "sv_pull_doors",    "1",    "Pull-Open Doors: ON",         "Hold +activate + back to pull doors open" },
	{ "sv_pull_doors",    "0",    "Pull-Open Doors: OFF",        "Doors only open away from player" },
	{ "dm_realmode",      "1",    "Realmode Damage: ON",         "High-lethality Realmode rules" },
	{ "dm_realmode",      "0",    "Realmode Damage: OFF",        "Standard multiplayer damage" },
	{ "dm_props",         "1",    "Map Props: ON",               "Enable decorative/destructible map props" },
	{ "dm_props",         "0",    "Map Props: OFF",              "Disable map props" },
	{ "anti_spawncamp",   "1",    "Anti-Spawncamp: ON",          "Enable spawn protection" },
	{ "anti_spawncamp",   "0",    "Anti-Spawncamp: OFF",         "Disable spawn protection" }
};
#define NUM_VOTE_SETTINGS ((int)(sizeof(s_vote_settings) / sizeof(s_vote_settings[0])))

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

static void CL_Vote_RebuildFilteredSettings (void)
{
	int i;
	cl_vote.set_filtered_count = 0;
	for (i = 0; i < NUM_VOTE_SETTINGS && cl_vote.set_filtered_count < KP_VOTE_MAX_SETTINGS; i++)
	{
		const vote_setting_preset_t *p = &s_vote_settings[i];
		if (!cl_vote.filter[0]
			|| VoteStrContainsCI (p->cvar, cl_vote.filter)
			|| VoteStrContainsCI (p->val, cl_vote.filter)
			|| VoteStrContainsCI (p->label, cl_vote.filter)
			|| VoteStrContainsCI (p->desc, cl_vote.filter))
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
	else if (CL_Vote_ServerSupportsLegacyVote ())
		Cbuf_AddText (va ("cmd vote set %s %s\n", cvar, val));
	else
		Com_Printf ("Server-setting voting requires a KPX or JoyBots server.\n");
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

static void CL_Vote_Menu_f (void)
{
	CL_Vote_ToggleMenu ();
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
	cl_vote.server_allow_vote = true;			/* default ON */
	cl_vote.server_allow_vote_server = true;	/* default ON */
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
	float con_s;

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

	/* Immediately sync Win32 mouse capture state (releases cursor in windowed mode)
	   and flush any pending raw deltas so the cursor never jumps or fights on open. */
	IN_Frame ();
	IN_ClearStates ();

	con_s = SCR_ConScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	{
		float vw = (float)viddef.width / con_s;
		float vh = (float)viddef.height / con_s;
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
		{
			cl_vote.maps_requested = true;
			CL_Vote_SendStringCmd ("\x7fp vmaps");
		}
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
	int header_h;
	int list_x, list_y, list_w, list_h;
	int row_h;
	int vis_rows;
	int filter_x, filter_y, filter_w, filter_h;
	int clear_x, clear_y, clear_w, clear_h;
	int back_x, back_y, back_w, back_h;
	int refresh_x, refresh_y, refresh_w, refresh_h;
} vote_layout_t;

static void CL_Vote_GetLayout (vote_layout_t *L)
{
	float con_s = SCR_ConScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;

	L->vw = (int)(viddef.width / con_s);
	L->vh = (int)(viddef.height / con_s);

	L->mw = (cl_vote.screen == VMENU_BOTDBG) ? 484 : ((cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS) ? 440 : 390);
	if (L->mw > L->vw - 16)
		L->mw = L->vw - 16;
	L->mh = (cl_vote.screen == VMENU_BOTDBG) ? 336 : 316;
	if (L->mh > L->vh - 16)
		L->mh = L->vh - 16;

	L->mx = (L->vw - L->mw) / 2;
	L->my = (L->vh - L->mh) / 2;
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

	L->list_x = L->mx + 12;
	L->list_w = L->mw - 24;
	if (cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS)
	{
		L->list_y = L->filter_y + L->filter_h + 18;
		L->row_h = (cl_vote.screen == VMENU_SETTINGS) ? 16 : 15;
	}
	else if (cl_vote.screen == VMENU_KICK)
	{
		L->list_y = L->my + L->header_h + 14;
		L->row_h = 18;
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		L->list_y = L->my + L->header_h + 14;
		L->row_h = 22;
	}
	else if (cl_vote.screen == VMENU_BOTDBG)
	{
		L->list_y = L->my + L->header_h + 6;
		L->row_h = 16;
	}
	else
	{
		int nmain = CL_Vote_MainItemCount ();
		L->list_y = L->my + L->header_h + (cl_vote.status == KP_VSTAT_ACTIVE ? 64 : 12);
		L->row_h = (nmain >= 8 && cl_vote.status == KP_VSTAT_ACTIVE) ? 24 : 26;
	}
	L->list_h = (L->back_y - 8) - L->list_y;
	if (L->list_h < L->row_h)
		L->list_h = L->row_h;
	L->vis_rows = L->list_h / L->row_h;
	if (L->vis_rows < 1)
		L->vis_rows = 1;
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
			if (idx >= 0 && idx < NUM_VOTE_BOT_ITEMS)
				cl_vote.sel = idx;
		}
		else if (cl_vote.screen == VMENU_SETTINGS)
		{
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.set_filtered_count)
				cl_vote.sel = idx;
		}
	}
}

void CL_Vote_MousePos (int win_x, int win_y)
{
	float con_s;

	if (!cl_vote.menu_open || IN_IsMouseCaptured ())
		return;
	con_s = SCR_ConScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	cl_vote.cursor_x = (float)win_x / con_s;
	cl_vote.cursor_y = (float)win_y / con_s;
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
			cl_vote.screen = VMENU_BOTS;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
		}
		else if (cl_vote.sel == 5)
		{
			cl_vote.screen = VMENU_SETTINGS;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			CL_Vote_RebuildFilteredSettings ();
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
		if (cl_vote.sel >= 0 && cl_vote.sel < NUM_VOTE_BOT_ITEMS)
		{
			const vote_bot_item_t *bi = &s_vote_bot_items[cl_vote.sel];
			if (bi->mode_wire >= 0)
			{
				if (bi->mode_wire != CL_Vote_GetBotMode ())
					CL_Vote_CallBotMode (bi->mode_wire);
			}
			else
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
		if (CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val)))
		{
			CL_Vote_CallCvar (cv, val);
		}
		else if (cl_vote.set_filtered_count > 0 && cl_vote.sel >= 0 && cl_vote.sel < cl_vote.set_filtered_count)
		{
			const vote_setting_preset_t *p = &s_vote_settings[cl_vote.set_filtered_idx[cl_vote.sel]];
			CL_Vote_CallCvar (p->cvar, p->val);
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
}

static void CL_Vote_HandleClick (void)
{
	vote_layout_t L;
	CL_Vote_GetLayout (&L);

	/* Clicking outside the panel closes it */
	if (!PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.mx, L.my, L.mw, L.mh))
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
	if (cl_vote.screen == VMENU_SETTINGS && cl_vote.filter_len > 0)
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
	else if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER) && cl_vote.filter_len > 0
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.clear_x, L.clear_y, L.clear_w, L.clear_h))
	{
		cl_vote.filter[0] = 0;
		cl_vote.filter_len = 0;
		if (cl_vote.screen == VMENU_MAP)
			CL_Vote_RebuildFilteredMaps ();
		else
			CL_Vote_RebuildFilteredServers (false);
		return;
	}

	/* Refresh button on Server screen */
	if (cl_vote.screen == VMENU_SERVER
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.refresh_x, L.refresh_y, L.refresh_w, L.refresh_h))
	{
		CL_Vote_RefreshServers (true);
		return;
	}

	/* Back button on sub-screens */
	if (cl_vote.screen != VMENU_MAIN
		&& PtInRect (cl_vote.cursor_x, cl_vote.cursor_y, L.back_x, L.back_y, L.back_w, L.back_h))
	{
		cl_vote.screen = VMENU_MAIN;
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
		CL_Vote_UpdateHover ();
		if (cl_vote.screen == VMENU_SETTINGS)
		{
			int row = (int)((cl_vote.cursor_y - (float)L.list_y) / (float)L.row_h);
			int idx = cl_vote.scroll + row;
			if (idx >= 0 && idx < cl_vote.set_filtered_count)
			{
				const vote_setting_preset_t *p = &s_vote_settings[cl_vote.set_filtered_idx[idx]];
				CL_Vote_CallCvar (p->cvar, p->val);
			}
		}
		else
		{
			CL_Vote_ActivateCurrent ();
		}
	}
}

qboolean CL_Vote_KeyEvent (int key, qboolean down)
{
	vote_layout_t L;
	int total_items;

	/* Outside the menu: intercept F4 (open menu) and F1/F2/F3 (when a vote is active) */
	if (!cl_vote.menu_open)
	{
		if (!down || cls.state != ca_active || cls.key_dest != key_game)
			return false;
		if (cl_vote_menu && !cl_vote_menu->value)
			return false;

		if (key == K_F4)
		{
			if (CL_Vote_IsSingleplayer ())
				return false;
			CL_Vote_OpenMenu ();
			return true;
		}
		if (KP_Vote_ShouldInterceptVoteKey (cl_vote.status, cl_vote.my_vote))
		{
			if (key == K_F1)
			{
				CL_Vote_CastChoice (KP_VOTE_YES);
				return true;
			}
			if (key == K_F2)
			{
				CL_Vote_CastChoice (KP_VOTE_NO);
				return true;
			}
			if (key == K_F3)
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

	if (key == K_F4)
	{
		CL_Vote_CloseMenu ();
		return true;
	}
	if (key == K_ESCAPE)
	{
		if (cl_vote.screen != VMENU_MAIN)
		{
			cl_vote.screen = VMENU_MAIN;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
		}
		else
			CL_Vote_CloseMenu ();
		return true;
	}

	if (KP_Vote_ShouldInterceptVoteKey (cl_vote.status, cl_vote.my_vote)
		&& (key == K_F1 || key == K_F2 || key == K_F3))
	{
		CL_Vote_CastChoice (key == K_F1 ? KP_VOTE_YES : (key == K_F2 ? KP_VOTE_NO : KP_VOTE_ABSTAIN));
		CL_Vote_CloseMenu ();
		return true;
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
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel - 1 + total_items) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
		}
		return true;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		if (total_items > 0)
		{
			cl_vote.sel = (cl_vote.sel + 1) % total_items;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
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
		}
		return true;

	case K_HOME:
	case K_KP_HOME:
		if (total_items > 0)
		{
			cl_vote.sel = 0;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
		}
		return true;

	case K_END:
	case K_KP_END:
		if (total_items > 0)
		{
			cl_vote.sel = total_items - 1;
			CL_Vote_EnsureSelVisible (L.vis_rows, total_items);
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
		if (cl_vote.screen != VMENU_MAIN)
		{
			cl_vote.screen = VMENU_MAIN;
			cl_vote.sel = 0;
			cl_vote.scroll = 0;
		}
		else
			CL_Vote_CloseMenu ();
		return true;

	case K_BACKSPACE:
		if (cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS)
		{
			if (cl_vote.filter_len > 0)
			{
				cl_vote.filter[--cl_vote.filter_len] = 0;
				if (cl_vote.screen == VMENU_MAP)
					CL_Vote_RebuildFilteredMaps ();
				else if (cl_vote.screen == VMENU_SERVER)
					CL_Vote_RebuildFilteredServers (false);
				else
					CL_Vote_RebuildFilteredSettings ();
			}
		}
		else if (cl_vote.screen != VMENU_MAIN)
		{
			cl_vote.screen = VMENU_MAIN;
			cl_vote.sel = 0;
		}
		return true;

	case K_DEL:
	case K_KP_DEL:
		if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS) && cl_vote.filter_len > 0)
		{
			cl_vote.filter[0] = 0;
			cl_vote.filter_len = 0;
			if (cl_vote.screen == VMENU_MAP)
				CL_Vote_RebuildFilteredMaps ();
			else if (cl_vote.screen == VMENU_SERVER)
				CL_Vote_RebuildFilteredServers (false);
			else
				CL_Vote_RebuildFilteredSettings ();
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

	if ((cl_vote.screen == VMENU_MAP || cl_vote.screen == VMENU_SERVER || cl_vote.screen == VMENU_SETTINGS) && ch >= 32 && ch < 127)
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
			else
				CL_Vote_RebuildFilteredSettings ();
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

		while (*p && *p != '\t' && *p != '|' && *p != '\n' && *p != '\r')
		{
			if (bn + 1 < (int)sizeof(bsp))
				bsp[bn++] = *p;
			p++;
		}
		bsp[bn] = 0;
		if (*p == '\t')
		{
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

		if (bsp[0])
		{
			kp_vote_map_t *m = &cl_vote.maps[cl_vote.map_count++];
			memset (m, 0, sizeof(*m));
			VoteCopyStr (m->bsp, bsp, sizeof(m->bsp));
			VoteCopyStr (m->title, title, sizeof(m->title));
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

	if (strncmp (w, "vbots ", 6) == 0)
	{
		int m = atoi (w + 6);
		cl_vote.bot_mode = (m == 1 || m == 2) ? m : 0;
		return true;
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
		int n = sscanf (w + 4, "%d %d", &allow, &allow_srv);
		cl_vote.server_kpx = true;
		cl_vote.server_allow_vote = (allow != 0);
		cl_vote.server_allow_vote_server = (n >= 2) ? (allow != 0 && allow_srv != 0) : (allow != 0);
		return true;
	}

	if (strncmp (w, "vml0", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		cl_vote.server_kpx = true;
		cl_vote.map_count = 0;
		cl_vote.maps_ready = false;
		return true;
	}

	if (strncmp (w, "vmlb ", 5) == 0)
	{
		cl_vote.server_kpx = true;
		CL_Vote_ParseMapBatch (w + 5);
		return true;
	}

	if (strncmp (w, "vml1", 4) == 0 && (w[4] == ' ' || w[4] == 0 || w[4] == '\n'))
	{
		cl_vote.server_kpx = true;
		cl_vote.maps_ready = true;
		cl_vote.maps_requested = false;
		CL_Vote_RebuildFilteredMaps ();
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

	/* Track bot mode state from server broadcasts even on servers without vbots sync */
	if (strstr (msg, "All bots have been removed by vote")
		|| strstr (msg, "Bots have already been voted off"))
	{
		cl_vote.bot_mode = 1;
	}
	else if (strstr (msg, "Bots set to level teams only by vote")
		|| strstr (msg, "Bots are already set to level teams only"))
	{
		cl_vote.bot_mode = 2;
	}
	else if (strstr (msg, "Bots have been re-enabled by vote")
		|| strstr (msg, "Bots are already enabled")
		|| strstr (msg, "all human players left; re-enabling bots")
		|| strstr (msg, "all human players left; restoring default bot mode"))
	{
		cl_vote.bot_mode = 0;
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

	CL_Vote_TickLegacyMapList ();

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

	con_s = SCR_ConScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f)
		re.Set2DScale (con_s);

	vw = (int)(viddef.width / con_s);
	vh = (int)(viddef.height / con_s);
	step = VoteCharStep ();

	pw = (step <= 5) ? 236 : 284;
	if (pw > (int)(vw * 0.44f))
		pw = (int)(vw * 0.44f);
	ph = 54;

	/* Anchor in lower-left directly above the chat area */
	chat_top_v = (con_chat_top_y > 0) ? (int)(con_chat_top_y / con_s) : (int)(vh * 0.72f);
	max_y = (int)(vh * 0.65f) - ph;
	min_y = (int)(vh * 0.20f);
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

	/* Small semi-transparent Kingpin charcoal & antique brass card */
	VoteDrawBox (px, py, pw, ph, 0.07f, 0.055f, 0.045f, 0.84f, 0.58f, 0.43f, 0.21f, 0.82f);
	re.DrawFillRGBAlpha (px + 1, py + 1, 3, ph - 2, ar, ag, ab, 0.94f);

	/* Top countdown timer bar */
	if ((cl_vote.status == KP_VSTAT_ACTIVE || is_server_move_countdown)
		&& cl_vote.total_msec > 0)
	{
		frac = (float)rem_ms / (float)cl_vote.total_msec;
		if (frac < 0.0f) frac = 0.0f;
		if (frac > 1.0f) frac = 1.0f;
		re.DrawFillRGBAlpha (px + 4, py + 1, (int)((pw - 5) * frac), 2, ar, ag, ab, 0.85f);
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

		/* F1 Yes */
		if (cl_vote.my_vote == KP_VOTE_YES)
			VoteDrawBox (x1, by, bw1, bh, 0.14f, 0.34f, 0.14f, 0.90f, 0.40f, 0.84f, 0.38f, 0.95f);
		else
			VoteDrawBox (x1, by, bw1, bh, 0.11f, 0.09f, 0.075f, 0.76f, 0.36f, 0.28f, 0.18f, 0.68f);
		VoteDrawText (x1 + 4, by + 2, "F1 Yes", (bw1 - 6) / step,
			cl_vote.my_vote == KP_VOTE_YES ? col_green : (cl_vote.my_vote ? col_dim : col_white));

		/* F2 No */
		if (cl_vote.my_vote == KP_VOTE_NO)
			VoteDrawBox (x2, by, bw2, bh, 0.40f, 0.11f, 0.10f, 0.90f, 0.90f, 0.28f, 0.22f, 0.95f);
		else
			VoteDrawBox (x2, by, bw2, bh, 0.11f, 0.09f, 0.075f, 0.76f, 0.36f, 0.28f, 0.18f, 0.68f);
		VoteDrawText (x2 + 4, by + 2, "F2 No", (bw2 - 6) / step,
			cl_vote.my_vote == KP_VOTE_NO ? col_red : (cl_vote.my_vote ? col_dim : col_white));

		/* F3 Abstain */
		if (cl_vote.my_vote == KP_VOTE_ABSTAIN)
			VoteDrawBox (x3, by, bw3, bh, 0.34f, 0.23f, 0.10f, 0.90f, 0.88f, 0.64f, 0.28f, 0.95f);
		else
			VoteDrawBox (x3, by, bw3, bh, 0.11f, 0.09f, 0.075f, 0.76f, 0.36f, 0.28f, 0.18f, 0.68f);
		VoteDrawText (x3 + 4, by + 2, "F3 Abstain", (bw3 - 6) / step,
			cl_vote.my_vote == KP_VOTE_ABSTAIN ? col_amber : (cl_vote.my_vote ? col_dim : col_white));
	}

	if (con_s > 1.0f)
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
	/* Kingpin noir charcoal, weathered brass/gold, bankroll green & crimson palette */
	static const float col_white[3]   = { 0.94f, 0.90f, 0.82f };
	static const float col_gold[3]    = { 0.96f, 0.76f, 0.30f };
	static const float col_muted[3]   = { 0.66f, 0.60f, 0.52f };
	static const float col_dim[3]     = { 0.44f, 0.39f, 0.34f };
	static const float col_green[3]   = { 0.42f, 0.84f, 0.38f };
	static const float col_red[3]     = { 0.92f, 0.28f, 0.22f };
	static const float col_amber[3]   = { 0.88f, 0.64f, 0.30f };

	vote_layout_t L;
	float con_s;
	int step, i;
	const char *title;

	if (!cl_vote.menu_open || cls.state != ca_active)
		return;

	CL_Vote_TickLegacyMapList ();
	cl_vote.cursor_draw_custom = IN_ShouldDrawCustomUICursor ();

	con_s = SCR_ConScale ();
	if (con_s < 1.0f)
		con_s = 1.0f;
	if (con_s > 1.0f)
		re.Set2DScale (con_s);

	CL_Vote_GetLayout (&L);
	step = VoteCharStep ();

	/* Subtle full-screen noir dim */
	re.DrawFillRGBAlpha (0, 0, L.vw, L.vh, 0.0f, 0.0f, 0.0f, 0.42f);

	/* Main modal panel (smoked Kingpin charcoal with weathered antique brass frame) */
	VoteDrawBox (L.mx, L.my, L.mw, L.mh, 0.075f, 0.062f, 0.050f, 0.94f, 0.64f, 0.47f, 0.22f, 0.92f);

	/* Header bar with warm espresso fill and Kingpin antique gold divider */
	re.DrawFillRGBAlpha (L.mx + 1, L.my + 1, L.mw - 2, L.header_h, 0.135f, 0.105f, 0.075f, 0.98f);
	re.DrawFillRGBAlpha (L.mx + 1, L.my + L.header_h, L.mw - 2, 1, 0.86f, 0.63f, 0.24f, 0.92f);

	{
		char title_buf[64];
		if (cl_vote.screen == VMENU_SERVER)
		{
			qboolean refreshing = (Sys_Milliseconds () < vote_server_refresh_until_ms);
			if (refreshing && vote_server_count == 0)
				Com_sprintf (title_buf, sizeof(title_buf), "VOTE: MOVE TO SERVER  (Searching...)");
			else
				Com_sprintf (title_buf, sizeof(title_buf), "VOTE: MOVE TO SERVER  (%d/%d)", cl_vote.srv_filtered_count, vote_server_count);
			title = title_buf;
		}
		else
		{
			title = (cl_vote.screen == VMENU_MAP) ? "VOTE: CHANGE MAP"
				: (cl_vote.screen == VMENU_KICK) ? "VOTE: KICK PLAYER"
				: (cl_vote.screen == VMENU_BOTS) ? "VOTE: BOTS & DIFFICULTY"
				: (cl_vote.screen == VMENU_SETTINGS) ? "VOTE: SERVER SETTINGS"
				: (cl_vote.screen == VMENU_BOTDBG) ? "BOT DEBUG / TEST SANDBOX  [ADMIN]"
				: "CALL A VOTE";
		}
		VoteDrawText (L.mx + 10, L.my + 7, title, 0, col_gold);
	}
	{
		const char *close_hint = "F4 / Esc: Close";
		int hw = (int)strlen (close_hint) * step;
		VoteDrawText (L.mx + L.mw - hw - 10, L.my + 7, close_hint, 0, col_muted);
	}

	if (cl_vote.screen == VMENU_MAIN)
	{
		int bmode = CL_Vote_GetBotMode ();
		int nmain = CL_Vote_MainItemCount ();
		int close_idx = nmain - 1;
		const char *labels[8];
		const char *subs[8];
		qboolean can_call = cl_vote.server_allow_vote && (cl_vote.status != KP_VSTAT_ACTIVE);

		labels[0] = "Change Map";
		labels[1] = "Move to Server";
		labels[2] = "Kick Player";
		labels[3] = "Restart Map";
		labels[4] = (bmode == 1) ? "Bots & Mode  [Off]"
			: ((bmode == 2) ? "Bots & Mode  [Level Teams]" : "Bots & Mode  [On]");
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
		subs[4] = "Vote bot mode (Off/On/Level), count, skill, and chat";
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
				|| (can_call && (i != 1 || !cl_vote.server_kpx || cl_vote.server_allow_vote_server));

			if (selected)
				VoteDrawBox (L.list_x, ry, L.list_w, L.row_h - 3,
					is_dbg ? 0.34f : 0.30f, is_dbg ? 0.21f : 0.20f, is_dbg ? 0.09f : 0.085f, 0.94f,
					is_dbg ? 0.94f : 0.90f, is_dbg ? 0.66f : 0.67f, 0.26f, 0.96f);
			else
				VoteDrawBox (L.list_x, ry, L.list_w, L.row_h - 3,
					is_dbg ? 0.15f : 0.11f, is_dbg ? 0.105f : 0.090f, is_dbg ? 0.072f : 0.074f, 0.82f,
					is_dbg ? 0.52f : 0.30f, is_dbg ? 0.34f : 0.23f, is_dbg ? 0.16f : 0.15f, 0.76f);

			VoteDrawText (L.list_x + 10, ry + 3, labels[i], 0,
				!enabled ? col_dim : (selected ? col_gold : (is_dbg ? col_amber : col_white)));
			VoteDrawTextEllipsis (L.list_x + 10, ry + 13, subs[i], (L.list_w - 18) / step,
				!enabled ? col_dim : col_muted);
		}

		VoteDrawText (L.mx + 12, L.back_y + 4, "Up/Down or Mouse to select   Enter/Click to choose", 0, col_muted);
	}
	else if (cl_vote.screen == VMENU_MAP)
	{
		int col_title_x = L.list_x + 124;
		int max_bsp_chars = 114 / step;
		int max_title_chars = (L.list_w - 140) / step;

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
		VoteDrawText (L.list_x + 6, L.list_y - 13, "BSP NAME", 0, col_muted);
		VoteDrawText (col_title_x, L.list_y - 13, "MAP TITLE", 0, col_muted);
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
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.32f, 0.22f, 0.09f, 0.92f);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 6, ry + 3, m->bsp, max_bsp_chars, selected ? col_gold : col_white);
				if (m->title[0])
					VoteDrawTextEllipsis (col_title_x, ry + 3, m->title, max_title_chars, selected ? col_white : col_muted);
				else
					VoteDrawText (col_title_x, ry + 3, "(untitled)", max_title_chars, col_dim);
			}

			/* Proportional scrollbar */
			if (cl_vote.filtered_count > L.vis_rows)
			{
				int sb_x = L.list_x + L.list_w - 6;
				int sb_h = L.vis_rows * L.row_h - 2;
				int thumb_h = (sb_h * L.vis_rows) / cl_vote.filtered_count;
				int max_scroll = cl_vote.filtered_count - L.vis_rows;
				int thumb_y;
				if (thumb_h < 14) thumb_h = 14;
				thumb_y = L.list_y + 1 + (max_scroll > 0 ? ((sb_h - thumb_h) * cl_vote.scroll) / max_scroll : 0);
				re.DrawFillRGBAlpha (sb_x, L.list_y + 1, 4, sb_h, 0.13f, 0.105f, 0.082f, 0.88f);
				re.DrawFillRGBAlpha (sb_x, thumb_y, 4, thumb_h, 0.78f, 0.58f, 0.25f, 0.94f);
			}
		}

		/* Back button + footer hint */
		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);
		VoteDrawText (L.back_x + L.back_w + 10, L.back_y + 4, "Type to filter   Enter/Click: Start Map Vote", 0, col_muted);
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
		VoteDrawText (L.list_x + 6, L.list_y - 13, "SERVER", 0, col_muted);
		VoteDrawText (col_map_x, L.list_y - 13, "MAP", 0, col_muted);
		VoteDrawText (col_plr_x, L.list_y - 13, "PLR", 0, col_muted);
		VoteDrawText (col_ping_x, L.list_y - 13, "PING", 0, col_muted);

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
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.32f, 0.22f, 0.09f, 0.92f);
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
			{
				int sb_x = L.list_x + L.list_w - 6;
				int sb_h = L.vis_rows * L.row_h - 2;
				int thumb_h = (sb_h * L.vis_rows) / cl_vote.srv_filtered_count;
				int max_scroll = cl_vote.srv_filtered_count - L.vis_rows;
				int thumb_y;
				if (thumb_h < 14) thumb_h = 14;
				thumb_y = L.list_y + 1 + (max_scroll > 0 ? ((sb_h - thumb_h) * cl_vote.scroll) / max_scroll : 0);
				re.DrawFillRGBAlpha (sb_x, L.list_y + 1, 4, sb_h, 0.13f, 0.105f, 0.082f, 0.88f);
				re.DrawFillRGBAlpha (sb_x, thumb_y, 4, thumb_h, 0.78f, 0.58f, 0.25f, 0.94f);
			}
		}

		/* Back + Refresh buttons + footer hint */
		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);

		VoteDrawBox (L.refresh_x, L.refresh_y, L.refresh_w, L.refresh_h,
			0.12f, 0.22f, 0.12f, 0.92f, 0.40f, 0.74f, 0.38f, 0.88f);
		VoteDrawText (L.refresh_x + 7, L.refresh_y + 4, "Refresh", 0, col_white);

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
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_w - 2, L.row_h - 1, 0.38f, 0.12f, 0.11f, 0.92f);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, L.list_w - 2, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 10, ry + 5,
					va ("#%d  %s", slot, cl.clientinfo[slot].name),
					(L.list_w - 20) / step, selected ? col_gold : col_white);
			}
		}

		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);
		VoteDrawText (L.back_x + L.back_w + 10, L.back_y + 4, "Enter/Click: Start Kick Vote", 0, col_muted);
	}
	else if (cl_vote.screen == VMENU_BOTS)
	{
		int cur_mode = CL_Vote_GetBotMode ();
		int list_inner_w = (NUM_VOTE_BOT_ITEMS > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);

		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		for (i = 0; i < L.vis_rows; i++)
		{
			int idx = cl_vote.scroll + i;
			int ry = L.list_y + i * L.row_h;
			const vote_bot_item_t *bi;
			qboolean selected, is_cur;
			char lbuf[80];

			if (idx >= NUM_VOTE_BOT_ITEMS)
				break;
			bi = &s_vote_bot_items[idx];
			selected = (idx == cl_vote.sel);
			is_cur = (bi->mode_wire >= 0 && bi->mode_wire == cur_mode);

			if (is_cur)
				Com_sprintf (lbuf, sizeof(lbuf), "%s  (Current)", bi->label);
			else
				VoteCopyStr (lbuf, bi->label, sizeof(lbuf));

			if (selected)
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.32f, 0.22f, 0.09f, 0.92f);
			else if (i & 1)
				re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

			VoteDrawTextEllipsis (L.list_x + 8, ry + 2, lbuf, (list_inner_w - 14) / step,
				is_cur ? col_dim : (selected ? col_gold : col_white));
			VoteDrawTextEllipsis (L.list_x + 8, ry + 12, bi->sub, (list_inner_w - 14) / step,
				is_cur ? col_dim : col_muted);
		}

		if (NUM_VOTE_BOT_ITEMS > L.vis_rows)
		{
			int sb_x = L.list_x + L.list_w - 6;
			int sb_h = L.vis_rows * L.row_h - 2;
			int thumb_h = (sb_h * L.vis_rows) / NUM_VOTE_BOT_ITEMS;
			int max_scroll = NUM_VOTE_BOT_ITEMS - L.vis_rows;
			int thumb_y;
			if (thumb_h < 14) thumb_h = 14;
			thumb_y = L.list_y + 1 + (max_scroll > 0 ? ((sb_h - thumb_h) * cl_vote.scroll) / max_scroll : 0);
			re.DrawFillRGBAlpha (sb_x, L.list_y + 1, 4, sb_h, 0.13f, 0.105f, 0.082f, 0.88f);
			re.DrawFillRGBAlpha (sb_x, thumb_y, 4, thumb_h, 0.78f, 0.58f, 0.25f, 0.94f);
		}

		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);
		VoteDrawText (L.back_x + L.back_w + 10, L.back_y + 4, "Enter/Click: Call Bot Vote", 0, col_muted);
	}
	else if (cl_vote.screen == VMENU_SETTINGS)
	{
		char cv[64], val[64];
		qboolean has_pair = CL_Vote_ParseCustomCvarInput (cl_vote.filter, cv, sizeof(cv), val, sizeof(val));
		qboolean pair_safe = has_pair && (KP_Vote_IsSafeServerCvar (cv, val) != 0);
		int list_inner_w = (cl_vote.set_filtered_count > L.vis_rows) ? (L.list_w - 8) : (L.list_w - 2);
		int col_cvar_x = L.list_x + 178;
		int max_lbl_chars = 166 / step;
		int max_cvar_chars = (list_inner_w - 184) / step;
		int call_w = 56;
		int call_x = L.clear_x - call_w - 4;

		/* Custom "<cvar> <value>" input + preset filter box */
		VoteDrawBox (L.filter_x, L.filter_y, L.filter_w, L.filter_h,
			0.042f, 0.035f, 0.028f, 0.96f,
			has_pair ? (pair_safe ? 0.38f : 0.88f) : 0.76f,
			has_pair ? (pair_safe ? 0.80f : 0.28f) : 0.56f,
			has_pair ? (pair_safe ? 0.38f : 0.22f) : 0.24f, 0.95f);
		VoteDrawText (L.filter_x + 6, L.filter_y + 5, "Set:", 0, col_amber);
		{
			int fx = L.filter_x + 6 + 5 * step;
			int right_edge = cl_vote.filter_len > 0 ? (has_pair ? call_x - 4 : L.clear_x - 4) : (L.filter_x + L.filter_w - 6);
			int avail = (right_edge - fx) / step;
			qboolean blink = ((cls.realtime / 450) & 1) != 0;
			if (cl_vote.filter_len > 0)
			{
				char shown[80];
				Com_sprintf (shown, sizeof(shown), "%s%s", cl_vote.filter, blink ? "_" : "");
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
					blink ? "_ Type '<cvar> <value>' or filter presets..." : "  Type '<cvar> <value>' or filter presets...",
					avail, col_dim);
			}
		}

		VoteDrawText (L.list_x + 6, L.list_y - 13, "QUICK SETTING PRESET", 0, col_muted);
		VoteDrawText (col_cvar_x, L.list_y - 13, "CVAR & VALUE", 0, col_muted);

		VoteDrawBox (L.list_x, L.list_y, L.list_w, L.vis_rows * L.row_h,
			0.045f, 0.038f, 0.031f, 0.88f, 0.36f, 0.28f, 0.17f, 0.84f);

		if (cl_vote.set_filtered_count <= 0)
		{
			const char *emsg = has_pair
				? (pair_safe ? "Press Enter or click 'Call Vote' above to vote this setting."
					: "Blocked: sensitive/admin server cvars cannot be voted.")
				: "No presets match. Type '<cvar> <value>' (e.g. timelimit 25).";
			VoteDrawTextEllipsis (L.list_x + 10, L.list_y + 12, emsg, (L.list_w - 20) / step,
				has_pair ? (pair_safe ? col_green : col_red) : col_muted);
		}
		else
		{
			for (i = 0; i < L.vis_rows; i++)
			{
				int idx = cl_vote.scroll + i;
				int ry = L.list_y + i * L.row_h;
				const vote_setting_preset_t *p;
				qboolean selected;
				char cvstr[80];

				if (idx >= cl_vote.set_filtered_count)
					break;
				p = &s_vote_settings[cl_vote.set_filtered_idx[idx]];
				selected = (idx == cl_vote.sel);
				Com_sprintf (cvstr, sizeof(cvstr), "%s %s", p->cvar, p->val);

				if (selected)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.32f, 0.22f, 0.09f, 0.92f);
				else if (i & 1)
					re.DrawFillRGBAlpha (L.list_x + 1, ry + 1, list_inner_w, L.row_h - 1, 0.095f, 0.080f, 0.065f, 0.60f);

				VoteDrawTextEllipsis (L.list_x + 6, ry + 3, p->label, max_lbl_chars, selected ? col_gold : col_white);
				VoteDrawTextEllipsis (col_cvar_x, ry + 3, cvstr, max_cvar_chars, selected ? col_amber : col_muted);
			}

			if (cl_vote.set_filtered_count > L.vis_rows)
			{
				int sb_x = L.list_x + L.list_w - 6;
				int sb_h = L.vis_rows * L.row_h - 2;
				int thumb_h = (sb_h * L.vis_rows) / cl_vote.set_filtered_count;
				int max_scroll = cl_vote.set_filtered_count - L.vis_rows;
				int thumb_y;
				if (thumb_h < 14) thumb_h = 14;
				thumb_y = L.list_y + 1 + (max_scroll > 0 ? ((sb_h - thumb_h) * cl_vote.scroll) / max_scroll : 0);
				re.DrawFillRGBAlpha (sb_x, L.list_y + 1, 4, sb_h, 0.13f, 0.105f, 0.082f, 0.88f);
				re.DrawFillRGBAlpha (sb_x, thumb_y, 4, thumb_h, 0.78f, 0.58f, 0.25f, 0.94f);
			}
		}

		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);
		VoteDrawTextEllipsis (L.back_x + L.back_w + 10, L.back_y + 4,
			"Enter/Click: Call Setting Vote (sensitive cvars blocked)", (L.mx + L.mw - 10 - (L.back_x + L.back_w + 10)) / step, col_muted);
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

		VoteDrawBox (L.back_x, L.back_y, L.back_w, L.back_h,
			0.17f, 0.13f, 0.09f, 0.92f, 0.62f, 0.46f, 0.22f, 0.88f);
		VoteDrawText (L.back_x + 8, L.back_y + 4, "< Back", 0, col_white);
		VoteDrawTextEllipsis (L.back_x + L.back_w + 10, L.back_y + 4,
			"Click any checkbox or action (stays open for rapid QA; sends jb_test)",
			(L.mx + L.mw - 10 - (L.back_x + L.back_w + 10)) / step, col_muted);
	}

	/* Draw custom cursor when OS cursor is hidden (fullscreen) */
	if (cl_vote.cursor_draw_custom && cl_vote.cursor_valid)
		VoteDrawCursor ((int)cl_vote.cursor_x, (int)cl_vote.cursor_y);

	if (con_s > 1.0f)
		re.Set2DScale (1.0f);
}
