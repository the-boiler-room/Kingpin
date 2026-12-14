/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * sv_vote.c: Authoritative server-side voting engine.
 *
 * Rules:
 *   - Controlled by sv_allow_vote (default 1).
 *   - Only 1 vote may be active at a time.
 *   - Yes = +1, No = -1, Abstain = 0.
 *   - Threshold to pass = majority of active (non-spectator) players: floor(active/2) + 1.
 *   - Spectators may vote (affecting score), but are NOT counted in the majority threshold.
 *   - Vote ends immediately on pass (score >= needed) or mathematical impossibility
 *     (score + remaining_unvoted < needed), executing the voted action immediately on pass.
 */
#define KPLOG_AREA	LA_SERVER
#include "server.h"
#include "../qcommon/cl_votecore.h"
#include "sv_vote.h"

#include <ctype.h>

static cvar_t	*sv_allow_vote = NULL;
static cvar_t	*sv_allow_vote_server = NULL;
static cvar_t	*sv_vote_duration = NULL;
static cvar_t	*sv_vote_maplist = NULL;

typedef struct
{
	qboolean	active;
	int			kind;					/* KP_VKIND_* */
	char		arg[MAX_QPATH];			/* map bsp name, server addr, kick target, or cvar name */
	char		arg2[64];				/* cvar value for KP_VKIND_CVAR */
	int			kick_slot;
	char		desc[KP_VOTE_DESC_LEN];
	int			caller_slot;
	int			start_ms;
	int			duration_ms;
	int			choices[KP_VOTE_MAX_VOTERS];
	int			last_active_players;
	int			last_spec_players;
	qboolean	pending_move;
	int			pending_move_ms;
	char		pending_move_addr[KP_VOTE_ADDR_LEN];
	char		pending_move_desc[KP_VOTE_DESC_LEN];
} sv_vote_state_t;

static sv_vote_state_t	sv_vote;
static kp_vote_map_t	sv_vote_maps[KP_VOTE_MAX_MAPS];
static int				sv_vote_map_count = 0;
static int				sv_vote_cache_dm = -1;
static int				sv_vote_cache_tp = -1;
static char				sv_vote_cache_gamedir[MAX_OSPATH];
static char				sv_vote_cache_maplist[256];
static qboolean			sv_vote_cache_valid = false;
static kp_vote_map_t	sv_vote_scan_all[KP_VOTE_MAX_MAPS];
static int				sv_vote_scan_all_count = 0;
static char				**sv_vote_scan_files = NULL;
static int				sv_vote_scan_num = 0;
static int				sv_vote_scan_pos = 0;
static qboolean			sv_vote_scan_active = false;
static int				sv_vote_scan_dm = -1;
static int				sv_vote_scan_tp = -1;
static char				sv_vote_scan_gamedir[MAX_OSPATH];
static char				sv_vote_scan_maplist[256];

static void VoteStrCpy (char *dst, const char *src, size_t dst_size)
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

static void SV_Vote_Stuff (client_t *cl, const char *text)
{
	if (!cl || !cl->vote_proto || cl->state < cs_connected)
		return;
	if (cl->netchan.message.cursize + (int)strlen (text) + 16 >= cl->netchan.message.maxsize)
		return;
	MSG_WriteByte (&cl->netchan.message, svc_stufftext);
	MSG_WriteString (&cl->netchan.message, (char *)text);
}

static void SV_Vote_SendConfig (client_t *cl)
{
	int allow = (sv_allow_vote && sv_allow_vote->value != 0.0f) ? 1 : 0;
	int allow_srv = (allow && sv_allow_vote_server && sv_allow_vote_server->value != 0.0f) ? 1 : 0;
	SV_Vote_Stuff (cl, va ("\x7fp vcfg %d %d\n", allow, allow_srv));
}

static void SV_Vote_BroadcastConfig (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;
	max_ci = (int)maxclients->value;
	for (i = 0; i < max_ci; i++)
		SV_Vote_SendConfig (&svs.clients[i]);
}

static int SV_Vote_IsSpectator (const client_t *cl)
{
	const char *spec_val;
	int dm_on = (int)Cvar_VariableValue ("deathmatch");
	int tp_on = (int)Cvar_VariableValue ("teamplay");

	if (!cl || cl->state < cs_connected)
		return 0;

	spec_val = Info_ValueForKey ((char *)cl->userinfo, "spectator");
	if (spec_val && spec_val[0] && atoi (spec_val) != 0)
		return 1;

	if (cl->edict && cl->edict->client)
	{
		if (dm_on && cl->edict->client->ps.pmove.pm_type == PM_SPECTATOR)
			return 1;
		if (tp_on && (svs.game_features & GMF_CLIENTTEAM))
		{
			if (SV_GCLIENT_EXT (cl->edict)->team == 0)
				return 1;
		}
	}
	return 0;
}

static int SV_Vote_MapSortCmp (const void *a, const void *b)
{
	const kp_vote_map_t *ma = (const kp_vote_map_t *)a;
	const kp_vote_map_t *mb = (const kp_vote_map_t *)b;
	return Q_stricmp (ma->bsp, mb->bsp);
}

static qboolean SV_Vote_MapNameSafe (const char *name)
{
	const char *p;
	if (!name || !name[0] || strlen (name) >= KP_VOTE_BSP_LEN)
		return false;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == '/' || c == '\\' || c == ':' || c == '"' || c == ';' || c == '|' || c == '\t' || c <= ' ')
			return false;
	}
	if (strstr (name, ".."))
		return false;
	return true;
}

static void SV_Vote_SanitizeTitle (char *s)
{
	char *p;
	if (!s)
		return;
	for (p = s; *p; p++)
	{
		if (*p == '\t' || *p == '|' || *p == '\r' || *p == '\n')
			*p = ' ';
	}
}

static void SV_Vote_AddMapEntry (const char *bsp)
{
	int i;
	kp_vote_map_t *m;

	if (sv_vote_map_count >= KP_VOTE_MAX_MAPS || !SV_Vote_MapNameSafe (bsp))
		return;
	for (i = 0; i < sv_vote_map_count; i++)
	{
		if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
			return;
	}

	m = &sv_vote_maps[sv_vote_map_count];
	memset (m, 0, sizeof(*m));
	VoteStrCpy (m->bsp, bsp, sizeof(m->bsp));
	if (!FS_ReadBspMeta (m->bsp, m->title, sizeof(m->title), &m->flags))
		return;
	SV_Vote_SanitizeTitle (m->title);
	sv_vote_map_count++;
}

static qboolean SV_Vote_LoadExplicitListText (const char *text)
{
	const char *p = text;
	char line[256];
	int added_before = sv_vote_map_count;

	while (p && *p)
	{
		int n = 0;
		char *s, *end;
		char tok[KP_VOTE_BSP_LEN];
		int tn = 0;

		while (*p && *p != '\n' && *p != '\r' && n + 1 < (int)sizeof(line))
			line[n++] = *p++;
		line[n] = 0;
		while (*p == '\n' || *p == '\r')
			p++;

		s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!*s || (s[0] == '/' && s[1] == '/') || s[0] == '#')
			continue;

		/* MonkeyMod maplist lines: optional rank/number or direct bsp name */
		end = s;
		while (*end && *end != ' ' && *end != '\t' && *end != ',' && *end != ';' && tn + 1 < (int)sizeof(tok))
			tok[tn++] = *end++;
		tok[tn] = 0;

		/* Strip optional .bsp suffix */
		if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
			tok[tn - 4] = 0;

		if (SV_Vote_MapNameSafe (tok))
			SV_Vote_AddMapEntry (tok);
	}

	return sv_vote_map_count > added_before;
}

static void SV_Vote_AbortScan (void)
{
	int i;

	if (sv_vote_scan_files)
	{
		for (i = 0; i < sv_vote_scan_num - 1; i++)
			free (sv_vote_scan_files[i]);
		free (sv_vote_scan_files);
		sv_vote_scan_files = NULL;
	}
	sv_vote_scan_num = 0;
	sv_vote_scan_pos = 0;
	sv_vote_scan_all_count = 0;
	sv_vote_scan_active = false;
}

static qboolean SV_Vote_CacheMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	return (sv_vote_cache_valid
		&& sv_vote_cache_dm == dm
		&& sv_vote_cache_tp == tp
		&& strcmp (sv_vote_cache_gamedir, gdir) == 0
		&& strcmp (sv_vote_cache_maplist, ml_cvar) == 0) ? true : false;
}

static qboolean SV_Vote_ScanMatches (int dm, int tp, const char *gdir, const char *ml_cvar)
{
	return (sv_vote_scan_active
		&& sv_vote_scan_dm == dm
		&& sv_vote_scan_tp == tp
		&& strcmp (sv_vote_scan_gamedir, gdir) == 0
		&& strcmp (sv_vote_scan_maplist, ml_cvar) == 0) ? true : false;
}

static qboolean SV_Vote_MapMatchesMode (const kp_vote_map_t *m, int dm, int tp)
{
	if (dm == 0)
		return true;
	if (tp == 1)
	{
		return ((m->flags & KP_MAPFLAG_BAGMAN)
			|| Q_strncasecmp (m->bsp, "team_", 5) == 0
			|| Q_strncasecmp (m->bsp, "bm_", 3) == 0) ? true : false;
	}
	return (m->flags & KP_MAPFLAG_DM) ? true : false;
}

static void SV_Vote_FinalizeAutoScan (void)
{
	int i;

	sv_vote_map_count = 0;
	for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
	{
		if (SV_Vote_MapMatchesMode (&sv_vote_scan_all[i], sv_vote_scan_dm, sv_vote_scan_tp))
			sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
	}

	/* Fallback if gamemode filter matched nothing (e.g. custom test install) */
	if (sv_vote_map_count == 0)
	{
		for (i = 0; i < sv_vote_scan_all_count && sv_vote_map_count < KP_VOTE_MAX_MAPS; i++)
			sv_vote_maps[sv_vote_map_count++] = sv_vote_scan_all[i];
	}

	if (sv_vote_map_count > 1)
		qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);

	sv_vote_cache_dm = sv_vote_scan_dm;
	sv_vote_cache_tp = sv_vote_scan_tp;
	VoteStrCpy (sv_vote_cache_gamedir, sv_vote_scan_gamedir, sizeof(sv_vote_cache_gamedir));
	VoteStrCpy (sv_vote_cache_maplist, sv_vote_scan_maplist, sizeof(sv_vote_cache_maplist));
	sv_vote_cache_valid = true;
	SV_Vote_AbortScan ();
}

static qboolean SV_Vote_TryLoadExplicitLists (int dm, const char *ml_cvar)
{
	qboolean used_explicit = false;

	/* 1. Explicit sv_vote_maplist cvar (file or inline list) */
	if (ml_cvar && ml_cvar[0])
	{
		char *buf = NULL;
		if (FS_LoadFile ((char *)ml_cvar, (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
		else
		{
			/* Inline space/comma separated map names */
			const char *p = ml_cvar;
			while (*p)
			{
				char tok[KP_VOTE_BSP_LEN];
				int tn = 0;
				while (*p && (*p == ' ' || *p == ',' || *p == ';'))
					p++;
				while (*p && *p != ' ' && *p != ',' && *p != ';' && tn + 1 < (int)sizeof(tok))
					tok[tn++] = *p++;
				tok[tn] = 0;
				if (tn > 4 && Q_stricmp (tok + tn - 4, ".bsp") == 0)
					tok[tn - 4] = 0;
				if (tok[0])
					SV_Vote_AddMapEntry (tok);
			}
			used_explicit = (sv_vote_map_count > 0);
		}
	}

	/* 2. Mod maplist files (MonkeyMod custom_map_file or maplist.txt) */
	if (!used_explicit && dm != 0)
	{
		const char *mod_file = Cvar_VariableString ("custom_map_file");
		char *buf = NULL;

		if (mod_file && mod_file[0] && FS_LoadFile ((char *)mod_file, (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
		else if (FS_LoadFile ("maplist.txt", (void **)&buf) > 0 && buf)
		{
			used_explicit = SV_Vote_LoadExplicitListText (buf);
			FS_FreeFile (buf);
		}
	}

	return used_explicit;
}

static void SV_Vote_StartMapCache (void)
{
	int dm = (int)Cvar_VariableValue ("deathmatch");
	int tp = (int)Cvar_VariableValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
		return;
	if (SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
		return;

	SV_Vote_AbortScan ();
	sv_vote_cache_valid = false;
	sv_vote_map_count = 0;

	if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar))
	{
		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);

		sv_vote_cache_dm = dm;
		sv_vote_cache_tp = tp;
		VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
		VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
		sv_vote_cache_valid = true;
		return;
	}

	/* 3. Auto-discover from maps/*.bsp incrementally in SV_Vote_StepMapScan so large map
	 * folders (thousands of loose .bsp files) never block the main loop or hang the window. */
	sv_vote_scan_dm = dm;
	sv_vote_scan_tp = tp;
	VoteStrCpy (sv_vote_scan_gamedir, gdir, sizeof(sv_vote_scan_gamedir));
	VoteStrCpy (sv_vote_scan_maplist, ml_cvar, sizeof(sv_vote_scan_maplist));
	sv_vote_scan_all_count = 0;
	sv_vote_scan_pos = 0;
	sv_vote_scan_files = FS_ListFilesAll ("maps", "", ".bsp", &sv_vote_scan_num);
	sv_vote_scan_active = true;

	if (!sv_vote_scan_files || sv_vote_scan_num <= 1)
		SV_Vote_FinalizeAutoScan ();
}

static void SV_Vote_StepMapScan (void)
{
	int dm, tp, t0, processed = 0;
	const char *gdir, *ml_cvar;

	if (!sv_vote_scan_active)
		return;

	dm = (int)Cvar_VariableValue ("deathmatch");
	tp = (int)Cvar_VariableValue ("teamplay");
	gdir = FS_Gamedir ();
	ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	if (!SV_Vote_ScanMatches (dm, tp, gdir, ml_cvar))
	{
		SV_Vote_StartMapCache ();
		return;
	}

	t0 = Sys_Milliseconds ();
	while (sv_vote_scan_pos < sv_vote_scan_num - 1 && sv_vote_scan_all_count < KP_VOTE_MAX_MAPS)
	{
		const char *fn = sv_vote_scan_files[sv_vote_scan_pos++];
		char bsp[KP_VOTE_BSP_LEN];
		size_t len;

		if (!fn)
			continue;
		VoteStrCpy (bsp, fn, sizeof(bsp));
		len = strlen (bsp);
		if (len > 4 && Q_stricmp (bsp + len - 4, ".bsp") == 0)
			bsp[len - 4] = 0;
		if (!SV_Vote_MapNameSafe (bsp))
			continue;

		memset (&sv_vote_scan_all[sv_vote_scan_all_count], 0, sizeof(sv_vote_scan_all[sv_vote_scan_all_count]));
		VoteStrCpy (sv_vote_scan_all[sv_vote_scan_all_count].bsp, bsp, sizeof(sv_vote_scan_all[sv_vote_scan_all_count].bsp));
		if (FS_ReadBspMeta (bsp, sv_vote_scan_all[sv_vote_scan_all_count].title,
			sizeof(sv_vote_scan_all[sv_vote_scan_all_count].title), &sv_vote_scan_all[sv_vote_scan_all_count].flags))
		{
			SV_Vote_SanitizeTitle (sv_vote_scan_all[sv_vote_scan_all_count].title);
			sv_vote_scan_all_count++;
		}

		processed++;
		if (processed >= 64 || (Sys_Milliseconds () - t0) >= 6)
			break;
	}

	if (sv_vote_scan_pos >= sv_vote_scan_num - 1 || sv_vote_scan_all_count >= KP_VOTE_MAX_MAPS)
		SV_Vote_FinalizeAutoScan ();
}

static const kp_vote_map_t *SV_Vote_FindAllowedMap (const char *bsp)
{
	static kp_vote_map_t direct_map;
	int dm = (int)Cvar_VariableValue ("deathmatch");
	int tp = (int)Cvar_VariableValue ("teamplay");
	const char *gdir = FS_Gamedir ();
	const char *ml_cvar = sv_vote_maplist ? sv_vote_maplist->string : "";
	int i;

	if (!SV_Vote_MapNameSafe (bsp))
		return NULL;

	if (SV_Vote_CacheMatches (dm, tp, gdir, ml_cvar))
	{
		for (i = 0; i < sv_vote_map_count; i++)
		{
			if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
				return &sv_vote_maps[i];
		}
		return NULL;
	}

	/* If an explicit list is configured, load it synchronously (small text file) and validate against it */
	sv_vote_cache_valid = false;
	sv_vote_map_count = 0;
	if (SV_Vote_TryLoadExplicitLists (dm, ml_cvar))
	{
		SV_Vote_AbortScan ();
		if (sv_vote_map_count > 1)
			qsort (sv_vote_maps, (size_t)sv_vote_map_count, sizeof(sv_vote_maps[0]), SV_Vote_MapSortCmp);
		sv_vote_cache_dm = dm;
		sv_vote_cache_tp = tp;
		VoteStrCpy (sv_vote_cache_gamedir, gdir, sizeof(sv_vote_cache_gamedir));
		VoteStrCpy (sv_vote_cache_maplist, ml_cvar, sizeof(sv_vote_cache_maplist));
		sv_vote_cache_valid = true;
		for (i = 0; i < sv_vote_map_count; i++)
		{
			if (Q_stricmp (sv_vote_maps[i].bsp, bsp) == 0)
				return &sv_vote_maps[i];
		}
		return NULL;
	}

	/* Auto-discovery mode before full scan: validate just this single BSP without scanning all maps */
	memset (&direct_map, 0, sizeof(direct_map));
	VoteStrCpy (direct_map.bsp, bsp, sizeof(direct_map.bsp));
	if (!FS_ReadBspMeta (bsp, direct_map.title, sizeof(direct_map.title), &direct_map.flags))
		return NULL;
	SV_Vote_SanitizeTitle (direct_map.title);
	if (!SV_Vote_MapMatchesMode (&direct_map, dm, tp))
		return NULL;
	return &direct_map;
}

static void SV_Vote_PumpMapList (client_t *cl)
{
	int	limit;
	int	batches = 0;

	if (!cl || !cl->vote_proto || cl->state < cs_spawned || cl->vote_map_cursor < 0)
		return;
	if (sv_allow_vote && sv_allow_vote->value == 0.0f)
	{
		cl->vote_map_cursor = -1;
		return;
	}
	/* Never starve uncompressed keyframes (spawn, resync, demo record) or stack reliable chunks */
	if (cl->lastframe <= 0 || cl->netchan.reliable_length > 0 || cl->netchan.message.cursize >= 128)
		return;

	SV_Vote_StartMapCache ();
	if (sv_vote_scan_active || !sv_vote_cache_valid)
		return;

	/* Keep generous packet headroom (>1000 bytes) so snapshots & demo keyframes always fit */
	limit = 320;
	if (limit > cl->netchan.message.maxsize / 3)
		limit = cl->netchan.message.maxsize / 3;

	if (cl->vote_map_cursor == 0)
		SV_Vote_Stuff (cl, "\x7fp vml0\n");

	while (cl->vote_map_cursor < sv_vote_map_count && batches < 1 && cl->netchan.message.cursize + 280 < limit)
	{
		char	batch[280];
		int		len;
		int		sent = 0;

		Com_sprintf (batch, sizeof(batch), "\x7fp vmlb ");
		len = (int)strlen (batch);
		while (cl->vote_map_cursor < sv_vote_map_count && sent < 16)
		{
			const kp_vote_map_t *m = &sv_vote_maps[cl->vote_map_cursor];
			char item[KP_VOTE_BSP_LEN + KP_VOTE_TITLE_LEN + 4];
			int ilen;

			Com_sprintf (item, sizeof(item), "%s%s\t%s", sent ? "|" : "", m->bsp, m->title);
			ilen = (int)strlen (item);

			if (len + ilen + 2 >= (int)sizeof(batch))
				break;
			memcpy (batch + len, item, (size_t)ilen);
			len += ilen;
			batch[len] = 0;
			cl->vote_map_cursor++;
			sent++;
		}

		if (sent > 0)
		{
			batch[len++] = '\n';
			batch[len] = 0;
			SV_Vote_Stuff (cl, batch);
			batches++;
		}
		else
			break;
	}

	if (cl->vote_map_cursor >= sv_vote_map_count)
	{
		SV_Vote_Stuff (cl, "\x7fp vml1\n");
		cl->vote_map_cursor = -1;
	}
}

static void SV_Vote_BroadcastState (int status_override, const kp_vote_tally_t *tally)
{
	int i, max_ci;
	int msec_left = 0;
	int status = status_override;

	if (!svs.clients || !maxclients || !tally)
		return;

	if (status == KP_VSTAT_ACTIVE)
	{
		msec_left = sv_vote.duration_ms - (svs.realtime - sv_vote.start_ms);
		if (msec_left < 0)
			msec_left = 0;
	}
	else if (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
	{
		msec_left = KP_VOTE_MOVE_DELAY_MS;
	}

	max_ci = (int)maxclients->value;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		int my_choice;
		int total_ms = (status == KP_VSTAT_PASSED && sv_vote.kind == KP_VKIND_SERVER)
			? KP_VOTE_MOVE_DELAY_MS
			: sv_vote.duration_ms;

		if (!cl->vote_proto || cl->state < cs_connected)
			continue;

		my_choice = (i < KP_VOTE_MAX_VOTERS) ? sv_vote.choices[i] : KP_VOTE_NONE;
		SV_Vote_Stuff (cl, va ("\x7fp vst %d %d %d %d %d %d %d %d %d %d %s\n",
			status,
			tally->yes_count,
			tally->no_count,
			tally->abstain_count,
			tally->needed,
			tally->score,
			tally->unvoted_count,
			msec_left,
			total_ms,
			my_choice,
			sv_vote.desc));
	}
}

static void SV_Vote_MoveAllClients (const char *addr)
{
	int i, max_ci;
	char stuff[128];

	if (!svs.clients || !maxclients || !KP_Vote_ServerAddrSafe (addr))
		return;

	Com_sprintf (stuff, sizeof(stuff), "connect %s\n", addr);
	max_ci = (int)maxclients->value;
	/* Send to remote clients first, then slot 0 (listen server host) last */
	for (i = max_ci - 1; i >= 0; i--)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (cl->netchan.message.cursize + (int)strlen (stuff) + 16 >= cl->netchan.message.maxsize)
			continue;
		MSG_WriteByte (&cl->netchan.message, svc_stufftext);
		MSG_WriteString (&cl->netchan.message, stuff);
	}
}

static void SV_Vote_ExecuteAction (void)
{
	char cmd[256];

	switch (sv_vote.kind)
	{
	case KP_VKIND_MAP:
		if (SV_Vote_MapNameSafe (sv_vote.arg))
		{
			if (Cvar_VariableValue ("deathmatch") != 0.0f)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv_vote.arg);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv_vote.arg);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_KICK:
		if (svs.clients && maxclients && sv_vote.kick_slot >= 0 && sv_vote.kick_slot < (int)maxclients->value)
		{
			client_t *target = &svs.clients[sv_vote.kick_slot];
			if (target->state >= cs_connected)
			{
				SV_BroadcastPrintf (PRINT_HIGH, "%s was kicked by vote.\n", target->name);
				SV_DropClient (target);
			}
		}
		break;

	case KP_VKIND_RESTART:
		if (sv.name[0])
		{
			if (Cvar_VariableValue ("deathmatch") != 0.0f)
				Com_sprintf (cmd, sizeof(cmd), "gamemap \"%s\"\n", sv.name);
			else
				Com_sprintf (cmd, sizeof(cmd), "map \"%s\"\n", sv.name);
			Cbuf_AddText (cmd);
		}
		break;

	case KP_VKIND_SERVER:
		if (KP_Vote_ServerAddrSafe (sv_vote.arg))
		{
			sv_vote.pending_move = true;
			sv_vote.pending_move_ms = svs.realtime + KP_VOTE_MOVE_DELAY_MS;
			VoteStrCpy (sv_vote.pending_move_addr, sv_vote.arg, sizeof(sv_vote.pending_move_addr));
			VoteStrCpy (sv_vote.pending_move_desc, sv_vote.desc, sizeof(sv_vote.pending_move_desc));
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s in %d seconds...\n",
				sv_vote.pending_move_addr, (KP_VOTE_MOVE_DELAY_MS + 999) / 1000);
		}
		break;

	case KP_VKIND_CVAR:
		if (KP_Vote_IsSafeServerCvar (sv_vote.arg, sv_vote.arg2))
		{
			cvar_t *cv = Cvar_FindVar (sv_vote.arg);
			if (cv && (cv->flags & (CVAR_NOSET | CVAR_LATCH)))
				break;
			Cvar_Set (sv_vote.arg, sv_vote.arg2);
			if (Q_stricmp (sv_vote.arg, "sv_reload_cancel") == 0)
				Cvar_Set ("g_weapon_cancel", sv_vote.arg2);
			else if (Q_stricmp (sv_vote.arg, "g_weapon_cancel") == 0)
				Cvar_Set ("sv_reload_cancel", sv_vote.arg2);
			SV_BroadcastPrintf (PRINT_HIGH, "Server setting updated by vote: %s = %s\n",
				sv_vote.arg, sv_vote.arg2);
		}
		break;
	}
}

static void SV_Vote_BuildVoters (kp_vote_voter_t *voters, int max_ci)
{
	int i;

	memset (voters, 0, sizeof(voters[0]) * (size_t)max_ci);
	if (!svs.clients)
		return;

	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state == cs_spawned || cl->state == cs_connected)
		{
			voters[i].connected = 1;
			voters[i].is_spec = SV_Vote_IsSpectator (cl);
			voters[i].choice = sv_vote.choices[i];
		}
	}
}

static void SV_Vote_Evaluate (void)
{
	kp_vote_voter_t	voters[KP_VOTE_MAX_VOTERS];
	kp_vote_tally_t	tally;
	int max_ci;

	if (!sv_vote.active || !svs.clients || !maxclients)
		return;

	max_ci = (int)maxclients->value;
	if (max_ci > KP_VOTE_MAX_VOTERS)
		max_ci = KP_VOTE_MAX_VOTERS;

	SV_Vote_BuildVoters (voters, max_ci);
	KP_Vote_ComputeTally (voters, max_ci, &tally);

	sv_vote.last_active_players = tally.active_players;
	sv_vote.last_spec_players = tally.spec_players;

	if (tally.status == KP_VSTAT_PASSED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote PASSED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_PASSED, &tally);
		sv_vote.active = false;
		SV_Vote_ExecuteAction ();
		return;
	}

	if (tally.status == KP_VSTAT_FAILED)
	{
		SV_BroadcastPrintf (PRINT_HIGH, "Vote FAILED (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_FAILED, &tally);
		sv_vote.active = false;
		return;
	}

	SV_Vote_BroadcastState (KP_VSTAT_ACTIVE, &tally);
}

static void SV_Vote_BroadcastCall (const client_t *caller)
{
	int i, max_ci;

	if (!caller || !svs.clients || !maxclients)
		return;

	if (dedicated && dedicated->value)
		Com_Printf ("%s called a vote: %s\n", caller->name, sv_vote.desc);

	max_ci = (int)maxclients->value;
	for (i = 0; i < max_ci; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (cl->vote_proto)
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (F1 Yes / F2 No / F3 Abstain)\n",
				caller->name, sv_vote.desc);
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "%s called a vote: %s (console: yes / no / abstain)\n",
				caller->name, sv_vote.desc);
	}
}

static int SV_Vote_ResolveKickTarget (const char *arg)
{
	int i, max_ci;
	int all_digits = 1;
	int sub_match = -1;
	int sub_count = 0;
	const char *p;

	if (!arg || !arg[0] || !svs.clients || !maxclients)
		return -1;

	max_ci = (int)maxclients->value;
	for (p = arg; *p; p++)
	{
		if (*p < '0' || *p > '9')
		{
			all_digits = 0;
			break;
		}
	}
	if (all_digits)
	{
		int slot = atoi (arg);
		if (slot >= 0 && slot < max_ci && svs.clients[slot].state >= cs_connected)
			return slot;
		return -1;
	}

	/* Exact case-insensitive name match first */
	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].state >= cs_connected && Q_stricmp (svs.clients[i].name, (char *)arg) == 0)
			return i;
	}

	/* Unique case-insensitive substring match */
	{
		size_t alen = strlen (arg);
		for (i = 0; i < max_ci; i++)
		{
			const char *n;
			if (svs.clients[i].state < cs_connected)
				continue;
			for (n = svs.clients[i].name; *n; n++)
			{
				size_t k = 0;
				while (k < alen && n[k] && tolower ((unsigned char)n[k]) == tolower ((unsigned char)arg[k]))
					k++;
				if (k == alen)
				{
					sub_match = i;
					sub_count++;
					break;
				}
			}
		}
	}
	return (sub_count == 1) ? sub_match : -1;
}

static void SV_Vote_JoinArgs (int start_arg, char *out, size_t out_size)
{
	int a;

	if (!out || out_size == 0)
		return;
	out[0] = 0;
	for (a = start_arg; a < Cmd_Argc (); a++)
	{
		const char *tok = Cmd_Argv (a);
		size_t cur = strlen (out);
		size_t tlen = strlen (tok);
		if (cur > 0 && cur + 2 < out_size)
		{
			out[cur++] = ' ';
			out[cur] = 0;
		}
		if (cur + tlen + 1 >= out_size)
			break;
		memcpy (out + cur, tok, tlen + 1);
	}
}

static void SV_Vote_Call (client_t *caller, int kind, const char *arg, const char *label)
{
	int caller_slot;
	int dur_sec;

	if (!caller || !svs.clients || !maxclients)
		return;

	if (!sv_allow_vote || !sv_allow_vote->value)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "Voting is disabled on this server.\n");
		return;
	}

	if (sv_vote.pending_move)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A server move is already in progress.\n");
		return;
	}

	if (sv_vote.active)
	{
		SV_ClientPrintf (caller, PRINT_HIGH, "A vote is already in progress.\n");
		return;
	}

	caller_slot = (int)(caller - svs.clients);
	if (caller_slot < 0 || caller_slot >= KP_VOTE_MAX_VOTERS)
		return;

	memset (&sv_vote, 0, sizeof(sv_vote));
	sv_vote.kind = kind;
	sv_vote.caller_slot = caller_slot;
	sv_vote.kick_slot = -1;

	if (kind == KP_VKIND_MAP)
	{
		const kp_vote_map_t *m = SV_Vote_FindAllowedMap (arg);
		if (!m)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Map '%s' is not allowed in this gamemode.\n", arg ? arg : "");
			return;
		}
		VoteStrCpy (sv_vote.arg, m->bsp, sizeof(sv_vote.arg));
		if (m->title[0])
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s (%s)", m->bsp, m->title);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Change map: %s", m->bsp);
	}
	else if (kind == KP_VKIND_KICK)
	{
		int slot = SV_Vote_ResolveKickTarget (arg);
		int max_ci = (int)maxclients->value;
		client_t *target;

		if (slot < 0 || slot >= max_ci || svs.clients[slot].state < cs_connected)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid player to kick.\n");
			return;
		}
		if (slot == 0 && !dedicated->value)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Cannot vote-kick the listen server host.\n");
			return;
		}
		target = &svs.clients[slot];
		sv_vote.kick_slot = slot;
		VoteStrCpy (sv_vote.arg, target->name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Kick player: %s", target->name);
	}
	else if (kind == KP_VKIND_RESTART)
	{
		VoteStrCpy (sv_vote.arg, sv.name, sizeof(sv_vote.arg));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Restart map: %s", sv.name[0] ? sv.name : "current");
	}
	else if (kind == KP_VKIND_SERVER)
	{
		netadr_t adr;
		char clean_label[KP_VOTE_SERVER_NAME_LEN];

		if (!sv_allow_vote_server || !sv_allow_vote_server->value)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server-move voting is disabled on this server.\n");
			return;
		}
		if (!KP_Vote_ServerAddrSafe (arg) || !NET_StringToAdr ((char *)arg, &adr)
			|| adr.type == NA_BROADCAST || adr.type == NA_BROADCAST_IPX)
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Invalid server address '%s'.\n", arg ? arg : "");
			return;
		}

		VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
		KP_Vote_SanitizeText (label, clean_label, sizeof(clean_label));
		if (clean_label[0] && Q_stricmp (clean_label, arg) != 0)
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s (%s)", clean_label, arg);
		else
			Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Move server: %s", arg);
	}
	else if (kind == KP_VKIND_CVAR)
	{
		cvar_t *cv;
		if (!KP_Vote_IsSafeServerCvar (arg, label))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' cannot be changed by vote.\n", arg ? arg : "");
			return;
		}
		cv = Cvar_FindVar ((char *)arg);
		if (cv && (cv->flags & (CVAR_NOSET | CVAR_LATCH)))
		{
			SV_ClientPrintf (caller, PRINT_HIGH, "Server setting '%s' is locked on this server.\n", arg);
			return;
		}
		VoteStrCpy (sv_vote.arg, arg, sizeof(sv_vote.arg));
		VoteStrCpy (sv_vote.arg2, label, sizeof(sv_vote.arg2));
		Com_sprintf (sv_vote.desc, sizeof(sv_vote.desc), "Set %s = %s", sv_vote.arg, sv_vote.arg2);
	}
	else
	{
		return;
	}

	dur_sec = sv_vote_duration ? (int)sv_vote_duration->value : 30;
	if (dur_sec < 10)
		dur_sec = 10;
	else if (dur_sec > 120)
		dur_sec = 120;

	sv_vote.active = true;
	sv_vote.start_ms = svs.realtime;
	sv_vote.duration_ms = dur_sec * 1000;
	sv_vote.choices[caller_slot] = KP_VOTE_YES;

	SV_Vote_BroadcastCall (caller);

	SV_Vote_Evaluate ();
}

static void SV_Vote_Cast (client_t *voter, int choice)
{
	int slot;

	if (!voter || !svs.clients)
		return;
	if (!sv_vote.active)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "No vote is currently active.\n");
		return;
	}
	if (choice != KP_VOTE_YES && choice != KP_VOTE_NO && choice != KP_VOTE_ABSTAIN)
		return;

	slot = (int)(voter - svs.clients);
	if (slot < 0 || slot >= KP_VOTE_MAX_VOTERS)
		return;
	if (sv_vote.choices[slot] != KP_VOTE_NONE)
	{
		SV_ClientPrintf (voter, PRINT_HIGH, "You have already voted.\n");
		return;
	}

	sv_vote.choices[slot] = choice;
	SV_Vote_Evaluate ();
}

void SV_Vote_Init (void)
{
	sv_allow_vote = Cvar_Get ("sv_allow_vote", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);
	sv_allow_vote_server = Cvar_Get ("sv_allow_vote_server", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);
	sv_vote_duration = Cvar_Get ("sv_vote_duration", "30", CVAR_ARCHIVE);
	sv_vote_maplist = Cvar_Get ("sv_vote_maplist", "", CVAR_ARCHIVE);
	SV_Vote_Reset ();
}

void SV_Vote_Reset (void)
{
	memset (&sv_vote, 0, sizeof(sv_vote));
	/* Abort any partial scan on map change/shutdown, but keep an already-built map cache
	 * intact across map changes (SV_Vote_CacheMatches invalidates automatically if dm/tp/gamedir/maplist changes). */
	if (sv_vote_scan_active)
		SV_Vote_AbortScan ();
}

void SV_Vote_ClientBegin (client_t *cl)
{
	if (!cl)
		return;

	cl->vote_map_cursor = -1;
	if (!cl->vote_proto)
		return;

	SV_Vote_SendConfig (cl);
	/* Stream the vote map list strictly on demand ("\x7fp vmaps" when the player opens F4)
	 * so joining/loading a map never scans large maps/*.bsp folders or floods reliable packets. */

	if (sv_vote.active)
		SV_Vote_Evaluate ();
}

void SV_Vote_ClientDrop (client_t *cl)
{
	int slot;

	if (!cl || !svs.clients)
		return;
	cl->vote_proto = false;
	cl->vote_map_cursor = -1;

	slot = (int)(cl - svs.clients);
	if (slot >= 0 && slot < KP_VOTE_MAX_VOTERS)
		sv_vote.choices[slot] = KP_VOTE_NONE;

	if (sv_vote.active)
		SV_Vote_Evaluate ();
}

void SV_Vote_Frame (void)
{
	int i, max_ci;

	if (!svs.clients || !maxclients)
		return;

	if ((sv_allow_vote && sv_allow_vote->modified)
		|| (sv_allow_vote_server && sv_allow_vote_server->modified))
	{
		if (sv_allow_vote)
			sv_allow_vote->modified = false;
		if (sv_allow_vote_server)
			sv_allow_vote_server->modified = false;
		SV_Vote_BroadcastConfig ();
	}

	SV_Vote_StepMapScan ();

	max_ci = (int)maxclients->value;
	for (i = 0; i < max_ci; i++)
	{
		if (svs.clients[i].vote_map_cursor >= 0)
			SV_Vote_PumpMapList (&svs.clients[i]);
	}

	if (sv_vote.pending_move)
	{
		if (svs.realtime >= sv_vote.pending_move_ms)
		{
			char addr[KP_VOTE_ADDR_LEN];
			VoteStrCpy (addr, sv_vote.pending_move_addr, sizeof(addr));
			sv_vote.pending_move = false;
			SV_BroadcastPrintf (PRINT_HIGH, "Moving all players to %s...\n", addr);
			SV_Vote_MoveAllClients (addr);
		}
		return;
	}

	if (!sv_vote.active)
		return;

	if (svs.realtime - sv_vote.start_ms >= sv_vote.duration_ms)
	{
		kp_vote_voter_t voters[KP_VOTE_MAX_VOTERS];
		kp_vote_tally_t tally;
		int mc = max_ci > KP_VOTE_MAX_VOTERS ? KP_VOTE_MAX_VOTERS : max_ci;

		SV_Vote_BuildVoters (voters, mc);
		KP_Vote_ComputeTally (voters, mc, &tally);
		SV_BroadcastPrintf (PRINT_HIGH, "Vote timed out (%d Yes, %d No): %s\n",
			tally.yes_count, tally.no_count, sv_vote.desc);
		SV_Vote_BroadcastState (KP_VSTAT_TIMEOUT, &tally);
		sv_vote.active = false;
		return;
	}

	/* Re-evaluate if someone changed spectator status mid-vote */
	{
		int act = 0, spec = 0;
		for (i = 0; i < max_ci; i++)
		{
			if (svs.clients[i].state == cs_spawned || svs.clients[i].state == cs_connected)
			{
				if (SV_Vote_IsSpectator (&svs.clients[i]))
					spec++;
				else
					act++;
			}
		}
		if (act != sv_vote.last_active_players || spec != sv_vote.last_spec_players)
			SV_Vote_Evaluate ();
	}
}

/* Handles "\x7fp ..." client commands routed from sv_user.c */
qboolean SV_Vote_HandlePatchCmd (client_t *cl)
{
	const char *sub;

	if (!cl || Cmd_Argc () < 2)
		return false;

	sub = Cmd_Argv (1);
	if (strcmp (sub, "vmaps") == 0)
	{
		cl->vote_proto = true;
		SV_Vote_SendConfig (cl);
		cl->vote_map_cursor = 0;
		return true;
	}
	if (strcmp (sub, "vcall") == 0 && Cmd_Argc () >= 3)
	{
		const char *kind = Cmd_Argv (2);
		const char *arg = (Cmd_Argc () >= 4) ? Cmd_Argv (3) : "";

		cl->vote_proto = true;
		if (Q_stricmp (kind, "map") == 0)
			SV_Vote_Call (cl, KP_VKIND_MAP, arg, NULL);
		else if (Q_stricmp (kind, "kick") == 0)
			SV_Vote_Call (cl, KP_VKIND_KICK, arg, NULL);
		else if (Q_stricmp (kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if (Q_stricmp (kind, "server") == 0)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (4, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, arg, label);
		}
		else if ((Q_stricmp (kind, "cvar") == 0 || Q_stricmp (kind, "set") == 0) && Cmd_Argc () >= 5)
		{
			char val[64];
			SV_Vote_JoinArgs (4, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, arg, val);
		}
		return true;
	}
	if (strcmp (sub, "vcast") == 0 && Cmd_Argc () >= 3)
	{
		const char *val = Cmd_Argv (2);
		if (Q_stricmp (val, "yes") == 0)
			SV_Vote_Cast (cl, KP_VOTE_YES);
		else if (Q_stricmp (val, "no") == 0)
			SV_Vote_Cast (cl, KP_VOTE_NO);
		else if (Q_stricmp (val, "abstain") == 0)
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
		return true;
	}
	return false;
}

/*
 * Backwards-compatible console voting for vanilla 1.21, Community Patch, and KPX clients:
 *   - While a KPX server vote is active: "yes", "no", "abstain", and "vote yes|no|abstain"
 *     cast into the unified vote (when no KPX vote is active, "yes"/"no"/"vote" fall through
 *     to the game DLL so MonkeyMod votes keep working untouched).
 *   - Calling votes from console: "votemap <map>", "voteserver <addr[:port]> [name]",
 *     "votemove <addr[:port]> [name]", "votekick <slot|name>", "voterestart", and
 *     "callvote <map|server|kick|restart> [args]".
 */
qboolean SV_Vote_HandleClientCmd (client_t *cl)
{
	const char *cmd;

	if (!cl || Cmd_Argc () < 1)
		return false;

	cmd = Cmd_Argv (0);

	/* Casting into an active KPX server vote */
	if (sv_vote.active)
	{
		if (Q_stricmp ((char *)cmd, "yes") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_YES);
			return true;
		}
		if (Q_stricmp ((char *)cmd, "no") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_NO);
			return true;
		}
		if (Q_stricmp ((char *)cmd, "abstain") == 0)
		{
			SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
			return true;
		}
		if (Q_stricmp ((char *)cmd, "vote") == 0 && Cmd_Argc () >= 2)
		{
			const char *v = Cmd_Argv (1);
			if (Q_stricmp ((char *)v, "yes") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_YES);
				return true;
			}
			if (Q_stricmp ((char *)v, "no") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_NO);
				return true;
			}
			if (Q_stricmp ((char *)v, "abstain") == 0)
			{
				SV_Vote_Cast (cl, KP_VOTE_ABSTAIN);
				return true;
			}
		}
	}

	/* Console vote initiation (leaves MonkeyMod "changemap" & "elect" untouched for admins/mods) */
	if (Q_stricmp ((char *)cmd, "votemap") == 0)
	{
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votemap <mapname>\n");
			return true;
		}
		SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (1), NULL);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "voteserver") == 0 || Q_stricmp ((char *)cmd, "votemove") == 0)
	{
		char label[KP_VOTE_SERVER_NAME_LEN];
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: voteserver <address:port> [name]\n");
			return true;
		}
		SV_Vote_JoinArgs (2, label, sizeof(label));
		SV_Vote_Call (cl, KP_VKIND_SERVER, Cmd_Argv (1), label);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "votekick") == 0)
	{
		char target[64];
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: votekick <slot or player name>\n");
			return true;
		}
		SV_Vote_JoinArgs (1, target, sizeof(target));
		SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "voterestart") == 0)
	{
		SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "voteset") == 0 || Q_stricmp ((char *)cmd, "votecvar") == 0)
	{
		char val[64];
		if (Cmd_Argc () < 3)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: voteset <cvar> <value>\n");
			return true;
		}
		SV_Vote_JoinArgs (2, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (1), val);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "vote") == 0 && Cmd_Argc () >= 4
		&& (Q_stricmp (Cmd_Argv (1), "set") == 0 || Q_stricmp (Cmd_Argv (1), "cvar") == 0))
	{
		char val[64];
		SV_Vote_JoinArgs (3, val, sizeof(val));
		SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		return true;
	}
	if (Q_stricmp ((char *)cmd, "callvote") == 0)
	{
		const char *kind;
		if (Cmd_Argc () < 2)
		{
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
			return true;
		}
		kind = Cmd_Argv (1);
		if (Q_stricmp ((char *)kind, "map") == 0 && Cmd_Argc () >= 3)
			SV_Vote_Call (cl, KP_VKIND_MAP, Cmd_Argv (2), NULL);
		else if ((Q_stricmp ((char *)kind, "server") == 0 || Q_stricmp ((char *)kind, "move") == 0) && Cmd_Argc () >= 3)
		{
			char label[KP_VOTE_SERVER_NAME_LEN];
			SV_Vote_JoinArgs (3, label, sizeof(label));
			SV_Vote_Call (cl, KP_VKIND_SERVER, Cmd_Argv (2), label);
		}
		else if (Q_stricmp ((char *)kind, "kick") == 0 && Cmd_Argc () >= 3)
		{
			char target[64];
			SV_Vote_JoinArgs (2, target, sizeof(target));
			SV_Vote_Call (cl, KP_VKIND_KICK, target, NULL);
		}
		else if (Q_stricmp ((char *)kind, "restart") == 0)
			SV_Vote_Call (cl, KP_VKIND_RESTART, "", NULL);
		else if ((Q_stricmp ((char *)kind, "set") == 0 || Q_stricmp ((char *)kind, "cvar") == 0) && Cmd_Argc () >= 4)
		{
			char val[64];
			SV_Vote_JoinArgs (3, val, sizeof(val));
			SV_Vote_Call (cl, KP_VKIND_CVAR, Cmd_Argv (2), val);
		}
		else
			SV_ClientPrintf (cl, PRINT_HIGH, "Usage: callvote <map <name> | server <addr:port> [name] | kick <player> | restart | set <cvar> <value>>\n");
		return true;
	}

	return false;
}
