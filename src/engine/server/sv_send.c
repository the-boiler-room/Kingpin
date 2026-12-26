/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// sv_main.c -- server main program

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"
#include "../qcommon/kp_features.h"

// As in Quake II 3.19 sv_outputbuf is defined here; voice_test is read here (SV_StartSound).
char sv_outputbuf[SV_OUTPUTBUF_LENGTH];
cvar_t	*voice_test;

/*
=============================================================================

Com_Printf redirection

=============================================================================
*/


void SV_FlushRedirect (int sv_redirected, char *outputbuf)
{
	if (sv_redirected == RD_PACKET)
	{
		Netchan_OutOfBandPrint (NS_SERVER, net_from, "print\n%s", outputbuf);
	}
	else if (sv_redirected == RD_CLIENT)
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_print);
		MSG_WriteByte (&sv_client->netchan.message, PRINT_HIGH);
		MSG_WriteString (&sv_client->netchan.message, outputbuf);
	}
}


/*
=============================================================================

EVENT MESSAGES

=============================================================================
*/


/*
=================
SV_ClientPrintf

Sends text across to be displayed if the level passes
=================
*/
void SV_ClientPrintf (client_t *cl, int level, char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];
	
	if ((level & PRINT_LEVEL_MASK) < cl->messagelevel)
		return;
	
	va_start (argptr,fmt);
	vsnprintf (string, sizeof(string), fmt, argptr);
	va_end (argptr);
	
	MSG_WriteByte (&cl->netchan.message, svc_print);
	MSG_WriteByte (&cl->netchan.message, level);
	MSG_WriteString (&cl->netchan.message, string);
}

/*
=================
SV_BroadcastPrintf

Sends text to all active clients
=================
*/
void SV_BroadcastPrintf (int level, char *fmt, ...)
{
	va_list		argptr;
	char		string[2048];
	client_t	*cl;
	int			i;

	va_start (argptr,fmt);
	vsnprintf (string, sizeof(string), fmt, argptr);
	va_end (argptr);
	
	// echo to console
	if (dedicated->value)
	{
		char	copy[1024];
		int		i;
		
		// mask off high bits
		for (i=0 ; i<1023 && string[i] ; i++)
			copy[i] = string[i]&127;
		copy[i] = 0;
		Com_Printf ("%s", copy);
	}

	for (i=0, cl = svs.clients ; i<maxclients->value; i++, cl++)
	{
		if ((level & PRINT_LEVEL_MASK) < cl->messagelevel)
			continue;
		if (cl->state != cs_spawned)
			continue;
		MSG_WriteByte (&cl->netchan.message, svc_print);
		MSG_WriteByte (&cl->netchan.message, level);
		MSG_WriteString (&cl->netchan.message, string);
	}
}

/*
=================
SV_BroadcastCommand

Sends text to all active clients
=================
*/
void SV_BroadcastCommand (char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];
	
	if (!sv.state)
		return;
	va_start (argptr,fmt);
	vsnprintf (string, sizeof(string), fmt, argptr);
	va_end (argptr);

	MSG_WriteByte (&sv.multicast, svc_stufftext);
	MSG_WriteString (&sv.multicast, string);
	SV_Multicast (NULL, MULTICAST_ALL_R);
}


/*
=================
SV_Multicast

Sends the contents of sv.multicast to a subset of the clients,
then clears sv.multicast.

MULTICAST_ALL	same as broadcast (origin can be NULL)
MULTICAST_PVS	send to clients potentially visible from org
MULTICAST_PHS	send to clients potentially hearable from org
=================
*/
void SV_Multicast (vec3_t origin, multicast_t to)
{
	client_t	*client;
	byte		*mask;
	int			leafnum, cluster;
	int			j;
	qboolean	reliable;
	int			area1, area2;
	qboolean	is_kpx_patch;

	reliable = false;
	is_kpx_patch = SV_IsKPXPatchMsg (sv.multicast.data, sv.multicast.cursize);

	if (to != MULTICAST_ALL_R && to != MULTICAST_ALL)
	{
		leafnum = CM_PointLeafnum (origin);
		area1 = CM_LeafArea (leafnum);
	}
	else
	{
		leafnum = 0;	// just to avoid compiler warnings
		area1 = 0;
	}

	// if doing a serverrecord, store everything
	if (svs.demofile)
		SZ_Write (&svs.demo_multicast, sv.multicast.data, sv.multicast.cursize);
	
	switch (to)
	{
	case MULTICAST_ALL_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_ALL:
		leafnum = 0;
		mask = NULL;
		break;

	case MULTICAST_PHS_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_PHS:
		leafnum = CM_PointLeafnum (origin);
		cluster = CM_LeafCluster (leafnum);
		mask = CM_ClusterPHS (cluster);
		break;

	case MULTICAST_PVS_R:
		reliable = true;	// intentional fallthrough
	case MULTICAST_PVS:
		leafnum = CM_PointLeafnum (origin);
		cluster = CM_LeafCluster (leafnum);
		mask = CM_ClusterPVS (cluster);
		break;

	default:
		mask = NULL;
		Com_Error (ERR_FATAL, "SV_Multicast: bad to:%i", to);
	}

	// send the data to all relevent clients
	for (j = 0, client = svs.clients; j < maxclients->value; j++, client++)
	{
		if (client->state == cs_free || client->state == cs_zombie)
			continue;
		if (client->state != cs_spawned && !reliable)
			continue;
		if (is_kpx_patch && !SV_ClientAcceptsKPXPatch (client))
			continue;

		if (mask)
		{
			// kpded2's GMF_CLIENTNOENTS: a client the game sends no entities gets no positioned effects or sounds either
			if ((svs.game_features & GMF_CLIENTNOENTS) && client->edict->client && SV_GCLIENT_EXT (client->edict)->noents)
				continue;
			leafnum = CM_PointLeafnum (client->edict->s.origin);
			cluster = CM_LeafCluster (leafnum);
			area2 = CM_LeafArea (leafnum);
			if (!CM_AreasConnected (area1, area2))
				continue;
			if ( mask && (cluster == -1 || !(mask[cluster>>3] & (1<<(cluster&7)) ) ) )
				continue;
		}

		if (reliable)
			SZ_Write (&client->netchan.message, sv.multicast.data, sv.multicast.cursize);
		else
			SZ_Write (&client->datagram, sv.multicast.data, sv.multicast.cursize);
	}

	SZ_Clear (&sv.multicast);
}

/*
=================
SV_IsKPXPatchMsg / SV_ClientAcceptsKPXPatch

KPX "\x7Fp ..." stufftext sideband messages (options, item timers, Protocol 32 entity scales, Bagman winner) are
dropped for legacy 1999 clients so game DLLs can safely multicast/unicast them using stock API v3 calls.
=================
*/
static void SV_ItemTimers_NoteDllNative (void);

qboolean SV_IsKPXPatchMsg (const byte *data, int len)
{
	if (!data || len < 4)
		return false;
	if (data[0] == svc_stufftext && data[1] == 0x7f && data[2] == 'p' && data[3] == ' ')
	{
		if (len >= 8 && data[4] == 'i' && data[5] == 't' && data[6] == 'm'
			&& (data[7] == ' ' || (len >= 9 && data[7] == 'c'
				&& (data[8] == ' ' || data[8] == '\n' || data[8] == 0))))
		{
			SV_ItemTimers_NoteDllNative ();
		}
		return true;
	}
	return false;
}

qboolean SV_ClientAcceptsKPXPatch (const client_t *cl)
{
	if (!cl)
		return false;
	return (cl->kpx_opts_proto || cl->vote_proto || cl->kpx_capable) ? true : false;
}

static const char *const s_extra_vote_sync_cvars[] = {
	"timelimit",
	"map_timelimit",
	"cashlimit",
	"fraglimit",
	"sv_gravity",
	"sv_pmove_rules",
	"sv_reload_cancel",
	"g_weapon_cancel",
	"crash_easy_bomb",
	"crash_extra_models",
	"crash_pointblank_2x",
	"crash_melee_50",
	"crash_backstab",
	"crash_radar_teammates",
	"crash_weap_order",
	"crash_round_hold",
	"jb_crash_bot_vip",
	"jb_crash_bot_bomb",
	"dm_ragdoll_corpses",
	"dm_gore",
	"dm_realmode",
	"dm_props",
	"dm_lightramp",
	"dm_cast_bum",
	"dm_jumppad_lock",
	"dm_modern_entities",
	"dm_cast",
	"bm_cash_models",
	"sv_antilag",
	"sv_dm_spawn_fix",
	"g_props_model",
	"g_entity_scale",
	"g_unrestricted_keys",
	"g_rat_no_damage",
	"antilag",
	"props",
	"bonus",
	"no_zoom",
	"anti_spawncamp",
	"jb_skill",
	"jb_chat",
	"jb_min_players"
};
#define KPX_EXTRA_SYNC_COUNT ((int)(sizeof(s_extra_vote_sync_cvars) / sizeof(s_extra_vote_sync_cvars[0])))

static void SV_SanitizeKPXVal (const char *src, char *out, int out_size)
{
	int n = 0;
	if (!out || out_size <= 0)
		return;
	out[0] = 0;
	if (!src)
		return;
	while (*src && n < out_size - 1)
	{
		unsigned char c = (unsigned char)*src++;
		if (c == ';' || c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == '"')
			continue;
		out[n++] = (char)c;
	}
	out[n] = 0;
}

static void SV_GetKPXOptionValue (const kp_feature_t *f, cvar_t *v, char *out, int out_size)
{
	const char	*src;

	if (!out || out_size <= 0)
		return;
	if (v && v->string && v->string[0])
		src = v->string;
	else if (KP_FeatureIsNumeric (f))
		src = (f->val_default && f->val_default[0]) ? f->val_default : f->val_off;
	else
		src = f->val_off;
	if (!src)
		src = "0";
	SV_SanitizeKPXVal (src, out, out_size);
}

static void SV_WriteKPXOptsChunk (client_t *cl, const char *line)
{
	int	need;

	if (!cl || !line || !line[0])
		return;
	need = (int)strlen (line) + 2;
	if (cl->netchan.message.cursize + need >= cl->netchan.message.maxsize - 32)
		return;
	MSG_WriteByte (&cl->netchan.message, svc_stufftext);
	MSG_WriteString (&cl->netchan.message, (char *)line);
}

void SV_SendKPXOptionsToClient (client_t *cl)
{
	int		i, count;
	char	line[280];
	int		len;

	if (!cl || !cl->kpx_opts_proto)
		return;

	count = KP_FeatureCount ();
	strcpy (line, "\x7fp opts ");
	len = (int)strlen (line);

	for (i = 0; i < count; i++)
	{
		const kp_feature_t	*f = KP_FeatureGet (i);
		cvar_t				*v;
		char				val[32], pair[96];
		int					plen;

		if (!f || !KP_FeatureIsServerOpt (f))
			continue;
		v = Cvar_FindVar ((char *)f->cvar);
		SV_GetKPXOptionValue (f, v, val, sizeof(val));
		Com_sprintf (pair, sizeof(pair), "%s=%s;", f->cvar, val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			SV_WriteKPXOptsChunk (cl, line);
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}
	for (i = 0; i < KPX_EXTRA_SYNC_COUNT; i++)
	{
		cvar_t	*v = Cvar_FindVar ((char *)s_extra_vote_sync_cvars[i]);
		char	val[32], pair[96];
		int		plen, fidx;

		if (!v || !v->string || !v->string[0])
			continue;
		fidx = KP_FeatureFind (s_extra_vote_sync_cvars[i]);
		if (fidx >= 0 && KP_FeatureIsServerOpt (KP_FeatureGet (fidx)))
			continue;
		SV_SanitizeKPXVal (v->string, val, sizeof(val));
		if (!val[0])
			continue;
		Com_sprintf (pair, sizeof(pair), "%s=%s;", s_extra_vote_sync_cvars[i], val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			SV_WriteKPXOptsChunk (cl, line);
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}
	if (len > 8)
	{
		line[len++] = '\n';
		line[len] = 0;
		SV_WriteKPXOptsChunk (cl, line);
	}
	SV_WriteKPXOptsChunk (cl, "\x7fp optsend\n");
}

void SV_CheckKPXOptionsSync (void)
{
	static char		s_last_vals[KP_MAX_FEATURES][32];
	static cvar_t	*s_opt_cvars[KP_MAX_FEATURES];
	static char		s_extra_last_vals[KPX_EXTRA_SYNC_COUNT][32];
	static cvar_t	*s_extra_cvars[KPX_EXTRA_SYNC_COUNT];
	static int		s_last_spawncount = -1;
	int				i, j, count;
	char			line[280];
	int				len;
	qboolean		any_changed = false;
	qboolean		have_kpx_client = false;

	if (sv.state != ss_game)
		return;

	count = KP_FeatureCount ();
	if (count > KP_MAX_FEATURES)
		count = KP_MAX_FEATURES;

	if (s_last_spawncount != svs.spawncount)
	{
		s_last_spawncount = svs.spawncount;
		for (i = 0; i < count; i++)
		{
			const kp_feature_t *f = KP_FeatureGet (i);
			if (!f || !KP_FeatureIsServerOpt (f))
			{
				s_last_vals[i][0] = 0;
				continue;
			}
			s_opt_cvars[i] = Cvar_FindVar ((char *)f->cvar);
			SV_GetKPXOptionValue (f, s_opt_cvars[i], s_last_vals[i], sizeof(s_last_vals[i]));
		}
		for (i = 0; i < KPX_EXTRA_SYNC_COUNT; i++)
		{
			s_extra_cvars[i] = Cvar_FindVar ((char *)s_extra_vote_sync_cvars[i]);
			if (s_extra_cvars[i] && s_extra_cvars[i]->string)
				SV_SanitizeKPXVal (s_extra_cvars[i]->string, s_extra_last_vals[i], sizeof(s_extra_last_vals[i]));
			else
				s_extra_last_vals[i][0] = 0;
		}
		return;
	}

	for (j = 0; j < maxclients->value; j++)
	{
		if (svs.clients[j].state == cs_spawned && svs.clients[j].kpx_opts_proto)
		{
			have_kpx_client = true;
			break;
		}
	}

	strcpy (line, "\x7fp opts ");
	len = (int)strlen (line);

	for (i = 0; i < count; i++)
	{
		const kp_feature_t	*f = KP_FeatureGet (i);
		char				val[32], pair[96];
		int					plen;

		if (!f || !KP_FeatureIsServerOpt (f))
			continue;
		if (!s_opt_cvars[i])
			s_opt_cvars[i] = Cvar_FindVar ((char *)f->cvar);
		SV_GetKPXOptionValue (f, s_opt_cvars[i], val, sizeof(val));
		if (strcmp (val, s_last_vals[i]) == 0)
			continue;

		strcpy (s_last_vals[i], val);
		any_changed = true;
		if (!have_kpx_client)
			continue;

		Com_sprintf (pair, sizeof(pair), "%s=%s;", f->cvar, val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			for (j = 0; j < maxclients->value; j++)
			{
				if (svs.clients[j].state == cs_spawned && svs.clients[j].kpx_opts_proto)
					SV_WriteKPXOptsChunk (&svs.clients[j], line);
			}
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}

	for (i = 0; i < KPX_EXTRA_SYNC_COUNT; i++)
	{
		char	val[32], pair[96];
		int		plen, fidx;

		fidx = KP_FeatureFind (s_extra_vote_sync_cvars[i]);
		if (fidx >= 0 && KP_FeatureIsServerOpt (KP_FeatureGet (fidx)))
			continue;
		if (!s_extra_cvars[i])
			s_extra_cvars[i] = Cvar_FindVar ((char *)s_extra_vote_sync_cvars[i]);
		if (s_extra_cvars[i] && s_extra_cvars[i]->string)
			SV_SanitizeKPXVal (s_extra_cvars[i]->string, val, sizeof(val));
		else
			val[0] = 0;
		if (strcmp (val, s_extra_last_vals[i]) == 0)
			continue;

		strcpy (s_extra_last_vals[i], val);
		if (!val[0])
			continue;
		any_changed = true;
		if (!have_kpx_client)
			continue;

		Com_sprintf (pair, sizeof(pair), "%s=%s;", s_extra_vote_sync_cvars[i], val);
		plen = (int)strlen (pair);
		if (len + plen + 2 >= (int)sizeof(line))
		{
			line[len++] = '\n';
			line[len] = 0;
			for (j = 0; j < maxclients->value; j++)
			{
				if (svs.clients[j].state == cs_spawned && svs.clients[j].kpx_opts_proto)
					SV_WriteKPXOptsChunk (&svs.clients[j], line);
			}
			strcpy (line, "\x7fp opts ");
			len = (int)strlen (line);
		}
		memcpy (line + len, pair, (size_t)plen + 1);
		len += plen;
	}

	if (any_changed && have_kpx_client)
	{
		if (len > 8)
		{
			line[len++] = '\n';
			line[len] = 0;
			for (j = 0; j < maxclients->value; j++)
			{
				if (svs.clients[j].state == cs_spawned && svs.clients[j].kpx_opts_proto)
					SV_WriteKPXOptsChunk (&svs.clients[j], line);
			}
		}
		for (j = 0; j < maxclients->value; j++)
		{
			if (svs.clients[j].state == cs_spawned && svs.clients[j].kpx_opts_proto)
				SV_WriteKPXOptsChunk (&svs.clients[j], "\x7fp optsend\n");
		}
	}
}

/*
=================
SV_ItemTimers_*

Automatic server-side pickup respawn cooldown tracking for third-party / Joybots
game DLLs that do not emit native "\x7Fp itm" / "\x7Fp itmc" sideband messages.
Native KPX DLLs (main / mmod) flip s_itimer_dll_native via SV_IsKPXPatchMsg on
their first itm/itmc send so they are never double-emitted.
=================
*/
#define SV_ITEM_TRACK_MAX 4096

typedef struct {
	short	modelindex;
	byte	state;		/* 0=untracked, 1=visible pickup, 2=active cooldown */
	byte	cat;		/* 0=armor, 1=health, 2=mods, 3=weapons, 4=ammo, 5=powerups */
	int		dur_ms;
	int		end_time_ms;
	vec3_t	origin;
	char	icon[32];
} sv_item_track_t;

static sv_item_track_t	s_itimer_slots[SV_ITEM_TRACK_MAX];
static int				s_itimer_hi = 0;
static int				s_itimer_spawncount = -1;
static qboolean			s_itimer_dll_native = false;
static qboolean			s_itimer_prev_on = false;

static void SV_ItemTimers_NoteDllNative (void)
{
	if (!s_itimer_dll_native)
	{
		s_itimer_dll_native = true;
		if (s_itimer_hi > 0)
		{
			memset (s_itimer_slots, 0, sizeof(s_itimer_slots[0]) * (size_t)(s_itimer_hi + 1));
			s_itimer_hi = 0;
		}
	}
}

static qboolean SV_HasPrefixCI (const char *s, const char *prefix)
{
	if (!s || !prefix)
		return false;
	while (*prefix)
	{
		unsigned char a = (unsigned char)*s++;
		unsigned char b = (unsigned char)*prefix++;
		if (a == '\\')
			a = '/';
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a - 'A' + 'a');
		if (a != b)
			return false;
	}
	return true;
}

static qboolean SV_ContainsCI (const char *s, const char *needle)
{
	size_t	nlen;

	if (!s || !needle || !needle[0])
		return false;
	nlen = strlen (needle);
	for (; *s; s++)
	{
		size_t	i;
		for (i = 0; i < nlen; i++)
		{
			unsigned char a = (unsigned char)s[i];
			unsigned char b = (unsigned char)needle[i];
			if (!a)
				return false;
			if (a == '\\') a = '/';
			if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
			if (a != b)
				break;
		}
		if (i == nlen)
			return true;
	}
	return false;
}

static qboolean SV_ClassifyPickupModel (const char *model, int *out_cat, int *out_delay_ms, const char **out_icon)
{
	if (!model || !model[0])
		return false;
	while (*model == '/' || *model == '\\')
		model++;

	/* 0: Armor (45s stock) */
	if (SV_HasPrefixCI (model, "models/pu_icon/armor"))
	{
		*out_cat = 0;
		*out_delay_ms = 45000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/armor_head"))
				*out_icon = SV_ContainsCI (model, "_hd") ? "h_helmet_hvy" : "h_helmet_lt";
			else if (SV_HasPrefixCI (model, "models/pu_icon/armor_lo"))
				*out_icon = SV_ContainsCI (model, "_hd") ? "h_pants_hvy" : "h_pants_lt";
			else
				*out_icon = SV_ContainsCI (model, "hd") ? "h_chest_hvy" : "h_chest_lt";
		}
		return true;
	}

	/* 1: Health (30s stock; megahealth 25s estimate, auto-clears on respawn) */
	if (SV_HasPrefixCI (model, "models/pu_icon/health")
		|| SV_HasPrefixCI (model, "models/items/healing/"))
	{
		*out_cat = 1;
		*out_delay_ms = 30000;
		if (out_icon)
			*out_icon = SV_HasPrefixCI (model, "models/pu_icon/health_s") ? "h_smed" : "h_lmed";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/items/mega_h/"))
	{
		*out_cat = 1;
		*out_delay_ms = 25000;
		if (out_icon)
			*out_icon = "h_lmed";
		return true;
	}

	/* 2: Weapon/Pistol Mods (30s stock) */
	if (SV_HasPrefixCI (model, "models/pu_icon/coolmod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/modcool/")
		|| SV_HasPrefixCI (model, "models/pu_icon/ro_fire_mod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/reload_mod/")
		|| SV_HasPrefixCI (model, "models/pu_icon/magmod/"))
	{
		*out_cat = 2;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/ro_fire_mod/"))
				*out_icon = "h_pistol_rof";
			else if (SV_HasPrefixCI (model, "models/pu_icon/reload_mod/"))
				*out_icon = "h_pistol_rl";
			else if (SV_HasPrefixCI (model, "models/pu_icon/magmod/"))
				*out_icon = "h_pistol_mag";
			else
				*out_icon = "h_heavymachinegun_cooling";
		}
		return true;
	}

	/* 3: Weapons (30s stock; excludes thrown grenades and v_* viewmodels) */
	if (SV_HasPrefixCI (model, "models/weapons/g_")
		|| SV_HasPrefixCI (model, "models/weapons/e_")
		|| SV_HasPrefixCI (model, "models/weapons/silencer_mdx/")
		|| SV_HasPrefixCI (model, "models/weapons/blakjak/")
		|| SV_HasPrefixCI (model, "models/pu_icon/flame_shell/")
		|| SV_HasPrefixCI (model, "models/pu_icon/crowbar/")
		|| SV_HasPrefixCI (model, "models/pu_icon/silencer/"))
	{
		*out_cat = 3;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_ContainsCI (model, "rocket") || SV_ContainsCI (model, "bazooka"))
				*out_icon = "h_bazooka";
			else if (SV_ContainsCI (model, "tomgun") || SV_ContainsCI (model, "tommy"))
				*out_icon = "h_tgun";
			else if (SV_ContainsCI (model, "shotgun"))
				*out_icon = "h_shotgun";
			else if (SV_ContainsCI (model, "hmg"))
				*out_icon = "h_hmg";
			else if (SV_ContainsCI (model, "grenade_launcher") || SV_ContainsCI (model, "glauncher"))
				*out_icon = "h_grenade_l";
			else if (SV_ContainsCI (model, "flame"))
				*out_icon = "h_flamethrower";
			else if (SV_ContainsCI (model, "silencer"))
				*out_icon = "h_silencer";
			else if (SV_ContainsCI (model, "pistol"))
				*out_icon = "h_pistol";
			else if (SV_ContainsCI (model, "crowbar") || SV_ContainsCI (model, "blakjak"))
				*out_icon = "h_cbar";
			else if (SV_ContainsCI (model, "sniper"))
				*out_icon = "h_sniper";
			else
				*out_icon = "h_tgun";
		}
		return true;
	}

	/* 4: Ammo (30s stock) */
	if (SV_HasPrefixCI (model, "models/pu_icon/grenade/")
		|| SV_HasPrefixCI (model, "models/pu_icon/shotgun_shell/")
		|| SV_HasPrefixCI (model, "models/pu_icon/pclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/rocket/")
		|| SV_HasPrefixCI (model, "models/pu_icon/hmgclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/tgclip/")
		|| SV_HasPrefixCI (model, "models/pu_icon/flametank/"))
	{
		*out_cat = 4;
		*out_delay_ms = 30000;
		if (out_icon)
		{
			if (SV_HasPrefixCI (model, "models/pu_icon/rocket/"))
				*out_icon = "h_missle";
			else if (SV_HasPrefixCI (model, "models/pu_icon/shotgun_shell/"))
				*out_icon = "h_shots";
			else if (SV_HasPrefixCI (model, "models/pu_icon/pclip/"))
				*out_icon = "h_bullet";
			else if (SV_HasPrefixCI (model, "models/pu_icon/hmgclip/"))
				*out_icon = "h_hmg_clip";
			else if (SV_HasPrefixCI (model, "models/pu_icon/tgclip/"))
				*out_icon = "h_tclip";
			else if (SV_HasPrefixCI (model, "models/pu_icon/flametank/"))
				*out_icon = "h_ftank";
			else
				*out_icon = "h_grenade";
		}
		return true;
	}

	/* 5: Powerups (stock quantity: adrenaline 60s, ammo pack 180s, flashlight 30s) */
	if (SV_HasPrefixCI (model, "models/pu_icon/adrenaline/")
		|| SV_HasPrefixCI (model, "models/pu_icon/head/"))
	{
		*out_cat = 5;
		*out_delay_ms = 60000;
		if (out_icon)
			*out_icon = "h_adrenaline";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/pu_icon/backpack/"))
	{
		*out_cat = 5;
		*out_delay_ms = 180000;
		if (out_icon)
			*out_icon = "h_backpack";
		return true;
	}
	if (SV_HasPrefixCI (model, "models/pu_icon/f_light/")
		|| SV_HasPrefixCI (model, "models/items/misc/jetpack/"))
	{
		*out_cat = 5;
		*out_delay_ms = 30000;
		if (out_icon)
			*out_icon = SV_HasPrefixCI (model, "models/items/misc/jetpack/") ? "h_jetpack" : "h_flashl";
		return true;
	}

	return false;
}

static void SV_ItemTimers_SendAll (const char *line)
{
	int	j, max_cl;

	if (!svs.clients || !maxclients || !line || !line[0])
		return;
	max_cl = (int)maxclients->value;
	for (j = 0; j < max_cl; j++)
	{
		if (svs.clients[j].state == cs_spawned && SV_ClientAcceptsKPXPatch (&svs.clients[j]))
			SV_WriteKPXOptsChunk (&svs.clients[j], line);
	}
}

void SV_ItemTimers_Reset (void)
{
	if (s_itimer_hi > 0)
	{
		memset (s_itimer_slots, 0, sizeof(s_itimer_slots[0]) * (size_t)(s_itimer_hi + 1));
		s_itimer_hi = 0;
	}
	else
		memset (s_itimer_slots, 0, sizeof(s_itimer_slots[0]));
	s_itimer_spawncount = svs.spawncount;
	s_itimer_dll_native = false;
	s_itimer_prev_on = false;
}

void SV_ItemTimers_SyncClient (client_t *cl)
{
	int		e, now_ms;
	char	cmd[128];

	if (!cl || !SV_ClientAcceptsKPXPatch (cl))
		return;
	if (sv.state != ss_game || s_itimer_dll_native)
		return;
	if (Cvar_VariableValue ("deathmatch") == 0.0f || Cvar_VariableValue ("sv_item_timers") == 0.0f)
		return;

	now_ms = (int)sv.time;
	for (e = 1; e <= s_itimer_hi; e++)
	{
		sv_item_track_t	*slot = &s_itimer_slots[e];
		int				rem_ms;

		if (slot->state != 2)
			continue;
		rem_ms = slot->end_time_ms - now_ms;
		if (rem_ms <= 50)
			continue;
		if (slot->icon[0])
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i %s\n",
				e, slot->origin[0], slot->origin[1], slot->origin[2], rem_ms, (int)slot->cat, slot->icon);
		else
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i\n",
				e, slot->origin[0], slot->origin[1], slot->origin[2], rem_ms, (int)slot->cat);
		SV_WriteKPXOptsChunk (cl, cmd);
	}
}

void SV_ItemTimers_RunFrame (void)
{
	int			e, max_cl, max_e, cs_models, max_models, now_ms, new_hi;
	qboolean	timers_on;
	char		cmd[128];

	if (sv.state != ss_game || !ge || !ge->edicts || !sv.configstrings || !maxclients)
		return;
	if (s_itimer_spawncount != svs.spawncount)
		SV_ItemTimers_Reset ();
	if (s_itimer_dll_native)
		return;
	if (Cvar_VariableValue ("deathmatch") == 0.0f)
		return;

	timers_on = (Cvar_VariableValue ("sv_item_timers") != 0.0f) ? true : false;
	if (timers_on != s_itimer_prev_on)
	{
		s_itimer_prev_on = timers_on;
		if (!timers_on)
		{
			SV_ItemTimers_SendAll ("\x7Fp itmc\n");
		}
		else if (svs.clients)
		{
			int j;
			max_cl = (int)maxclients->value;
			for (j = 0; j < max_cl; j++)
			{
				if (svs.clients[j].state == cs_spawned)
					SV_ItemTimers_SyncClient (&svs.clients[j]);
			}
		}
	}

	max_cl = (int)maxclients->value;
	if (max_cl < 0)
		max_cl = 0;
	max_e = ge->num_edicts;
	if (max_e > SV_ITEM_TRACK_MAX)
		max_e = SV_ITEM_TRACK_MAX;

	cs_models = sv.kpx_active ? (int)sv.kpx_caps.cs_models : CS_MODELS;
	max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
	now_ms = (int)sv.time;
	new_hi = 0;

	/* Cancel any tracked slots that fell beyond current ge->num_edicts */
	for (e = max_e; e <= s_itimer_hi; e++)
	{
		if (s_itimer_slots[e].state == 2 && timers_on)
		{
			Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
			SV_ItemTimers_SendAll (cmd);
		}
		s_itimer_slots[e].state = 0;
	}

	for (e = max_cl + 1; e < max_e; e++)
	{
		edict_t			*ent = EDICT_NUM (e);
		sv_item_track_t	*slot = &s_itimer_slots[e];
		int				m = ent->s.modelindex;
		int				cat, delay_ms;
		const char		*icon = NULL;

		if (ent->inuse && !(ent->svflags & SVF_NOCLIENT) && ent->solid == SOLID_TRIGGER
			&& m > 1 && m < max_models
			&& SV_ClassifyPickupModel (sv.configstrings[cs_models + m], &cat, &delay_ms, &icon))
		{
			if (slot->state == 2 && timers_on)
			{
				Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
				SV_ItemTimers_SendAll (cmd);
			}
			slot->state = 1;
			slot->modelindex = (short)m;
			slot->cat = (byte)cat;
			slot->dur_ms = delay_ms;
			if (icon && icon[0])
			{
				strncpy (slot->icon, icon, sizeof(slot->icon) - 1);
				slot->icon[sizeof(slot->icon) - 1] = 0;
			}
			else
				slot->icon[0] = 0;
			VectorCopy (ent->s.origin, slot->origin);
			new_hi = e;
			continue;
		}

		if (slot->state == 1)
		{
			/* Permanent world pickup picked up -> SetRespawn sets SVF_NOCLIENT + SOLID_NOT while staying inuse.
			 * Dropped items call G_FreeEdict (!ent->inuse) so they never trigger a cooldown wheel. */
			if (ent->inuse && (ent->svflags & SVF_NOCLIENT) && ent->solid == SOLID_NOT
				&& m == slot->modelindex)
			{
				slot->state = 2;
				slot->end_time_ms = now_ms + slot->dur_ms;
				VectorCopy (ent->s.origin, slot->origin);
				if (timers_on)
				{
					if (slot->icon[0])
						Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i %s\n",
							e, slot->origin[0], slot->origin[1], slot->origin[2],
							slot->dur_ms, (int)slot->cat, slot->icon);
					else
						Com_sprintf (cmd, sizeof(cmd), "\x7Fp itm %i %.1f %.1f %.1f %i %i\n",
							e, slot->origin[0], slot->origin[1], slot->origin[2],
							slot->dur_ms, (int)slot->cat);
					SV_ItemTimers_SendAll (cmd);
				}
				new_hi = e;
			}
			else
			{
				slot->state = 0;
			}
		}
		else if (slot->state == 2)
		{
			if (!ent->inuse || m != slot->modelindex || !(ent->svflags & SVF_NOCLIENT)
				|| (slot->end_time_ms - now_ms) <= 0)
			{
				if (timers_on)
				{
					Com_sprintf (cmd, sizeof(cmd), "\x7Fp itmc %i\n", e);
					SV_ItemTimers_SendAll (cmd);
				}
				slot->state = 0;
			}
			else
			{
				new_hi = e;
			}
		}
	}

	s_itimer_hi = new_hi;
}


/*  
==================
SV_StartSound

Each entity can have eight independant sound sources, like voice,
weapon, feet, etc.

If cahnnel & 8, the sound will be sent to everyone, not just
things in the PHS.

FIXME: if entity isn't in PHS, they must be forced to be sent or
have the origin explicitly sent.

Channel 0 is an auto-allocate channel, the others override anything
already running on that entity/channel pair.

An attenuation of 0 will play full volume everywhere in the level.
Larger attenuations will drop off.  (max 4 attenuation)

Timeofs can range from 0.0 to 0.1 to cause sounds to be started
later in the frame than they normally would.

If origin is NULL, the origin is determined from the entity origin
or the midpoint of the entity box for bmodels.
==================
*/  
/*
===============================================================================

FRAME UPDATES

===============================================================================
*/
void SV_StartSound (vec3_t origin, edict_t *entity, int channel,
					int soundindex, float volume,
					float attenuation, float timeofs)
{       
	int			sendchan;
    int			flags;
    int			i;
	int			ent;
	vec3_t		origin_v;
	qboolean	use_phs;

	if (volume < 0 || volume > 1.0)
		Com_Error (ERR_FATAL, "SV_StartSound: volume = %f", volume);

	if (attenuation < 0 || attenuation > 4)
		Com_Error (ERR_FATAL, "SV_StartSound: attenuation = %f", attenuation);

//	if (channel < 0 || channel > 15)
//		Com_Error (ERR_FATAL, "SV_StartSound: channel = %i", channel);

	if (timeofs < -3.5 || timeofs > 0.255)
		Com_Error (ERR_FATAL, "SV_StartSound: timeofs = %f", timeofs);

	// Kingpin: voices are pitched by a negative time offset
	if ((channel & 7) == 2 && entity->voice_pitch && entity->voice_pitch != 1.0)
		timeofs = -entity->voice_pitch;
	if ((channel & 7) == 2 && voice_test->value != 1.0)
		timeofs = -voice_test->value;

	ent = NUM_FOR_EDICT(entity);

	if (channel & 8)	// no PHS flag
	{
		use_phs = false;
		channel &= 7;
	}
	else
		use_phs = true;

	sendchan = (ent<<3) | (channel&7);

	flags = 0;
	if (volume != DEFAULT_SOUND_PACKET_VOLUME)
		flags |= SND_VOLUME;
	if (attenuation != DEFAULT_SOUND_PACKET_ATTENUATION)
		flags |= SND_ATTENUATION;

	// the client doesn't know that bmodels have weird origins
	// the origin can also be explicitly set
	if ( (entity->svflags & SVF_NOCLIENT)
		|| (entity->solid == SOLID_BSP) 
		|| origin )
		flags |= SND_POS;

	// always send the entity number for channel overrides
	flags |= SND_ENT;

	if (sv.kpx_active)
	{
		if (soundindex >= 256)
			flags |= SND_INDEX16;
		if (ent >= 2048 || ent < 0)
			flags |= SND_ENT32;
	}

	if (timeofs > 0)
		flags |= SND_OFFSET;
	else if (timeofs < 0)
		flags |= SND_OFFSET_NEG;

	// use the entity origin unless it is a bmodel or explicitly specified
	if (!origin)
	{
		origin = origin_v;
		if (entity->solid == SOLID_BSP)
		{
			for (i=0 ; i<3 ; i++)
				origin_v[i] = entity->s.origin[i]+0.5*(entity->mins[i]+entity->maxs[i]);
		}
		else
		{
			VectorCopy (entity->s.origin, origin_v);
		}
	}

	MSG_WriteByte (&sv.multicast, svc_sound);
	MSG_WriteByte (&sv.multicast, flags);
	if (flags & SND_INDEX16)
		MSG_WriteShort (&sv.multicast, soundindex);
	else
		MSG_WriteByte (&sv.multicast, soundindex);

	if (flags & SND_VOLUME)
		MSG_WriteByte (&sv.multicast, volume*255);
	if (flags & SND_ATTENUATION)
		MSG_WriteByte (&sv.multicast, attenuation*64);
	if (flags & SND_OFFSET)
		MSG_WriteByte (&sv.multicast, timeofs*1000);

	if (flags & SND_OFFSET_NEG)
		MSG_WriteByte (&sv.multicast, -timeofs*64);

	if (flags & SND_ENT)
	{
		if (flags & SND_ENT32)
			MSG_WriteLong (&sv.multicast, sendchan);
		else
			MSG_WriteShort (&sv.multicast, sendchan);
	}

	if (flags & SND_POS)
	{
		int prev_proto = MSG_GetWriteProtocol ();
		MSG_SetWriteProtocol (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_VERSION);
		MSG_WritePos (&sv.multicast, origin);
		MSG_SetWriteProtocol (prev_proto);
	}

	// if the sound doesn't attenuate,send it to everyone
	// (global radio chatter, voiceovers, etc)
	if (attenuation == ATTN_NONE)
		use_phs = false;

	if (channel & CHAN_RELIABLE)
	{
		if (use_phs)
			SV_Multicast (origin, MULTICAST_PHS_R);
		else
			SV_Multicast (origin, MULTICAST_ALL_R);
	}
	else
	{
		if (use_phs)
			SV_Multicast (origin, MULTICAST_PHS);
		else
			SV_Multicast (origin, MULTICAST_ALL);
	}
}           


/*
===============================================================================

FRAME UPDATES

===============================================================================
*/



/*
=======================
SV_SendClientDatagram
=======================
*/
qboolean SV_SendClientDatagram (client_t *client)
{
	static byte	kpx_msg_buf[KPX_MAX_MSGLEN];
	byte		msg_buf[MAX_MSGLEN];
	byte		*use_buf;
	int			use_size;
	sizebuf_t	msg;

	SV_BuildClientFrame (client);

	if (client->protocol == PROTOCOL_KPX)
	{
		use_buf = kpx_msg_buf;
		use_size = (int)sizeof(kpx_msg_buf);
	}
	else
	{
		use_buf = msg_buf;
		use_size = (int)sizeof(msg_buf);
	}
	SZ_Init (&msg, use_buf, use_size);
	msg.allowoverflow = true;

	// send over all the relevant entity_state_t
	// and the player_state_t
	SV_WriteFrameToClient (client, &msg);

	// copy the accumulated multicast datagram
	// for this client out to the message
	// it is necessary for this to be after the WriteEntities
	// so that entity references will be current
	if (client->datagram.overflowed)
		Com_Printf ("WARNING: datagram overflowed for %s\n", client->name);
	else
		SZ_Write (&msg, client->datagram.data, client->datagram.cursize);
	SZ_Clear (&client->datagram);

	if (msg.overflowed)
	{	// must have room left for the packet header
		Com_Printf ("WARNING: msg overflowed for %s\n", client->name);
		SZ_Clear (&msg);
	}

	// send the datagram
	Netchan_Transmit (&client->netchan, msg.cursize, msg.data);

	// record the size for rate estimation
	client->message_size[sv.framenum % RATE_MESSAGES] = msg.cursize;

	return true;
}


#define SV_DEMO_MAX_SEGMENTS 64

typedef struct sv_demo_segment_s
{
	int			packet_index;
	long		file_offset;
	int			first_frame_pkt;	/* first frame packet >= packet_index, or -1 */
	int			cs_models_base;
	char		mapname[64];
	char		levelname[64];
	qboolean	is_kpx;
} sv_demo_segment_t;

static long		*sv_demo_offsets = NULL;
static int		sv_demo_cap = 0;
static int		sv_demo_count = 0;
static int		sv_demo_pos = 0;
static int		sv_demo_first_frame = -1;
static qboolean	sv_demo_is_kpx = false;
static qboolean	sv_demo_scanned = false;
static sv_demo_segment_t sv_demo_segments[SV_DEMO_MAX_SEGMENTS];
static int		sv_demo_num_segments = 0;
static int		sv_demo_cur_segment = 0;
static int		sv_demo_initial_segment = -1;
qboolean		sv_demo_eof = false;
int				sv_demo_step = 0;
qboolean		cl_demo_seeking = false;
int				sv_demo_hud_until = 0;

void SV_DemoSetInitialSegment (int seg_idx)
{
	sv_demo_initial_segment = seg_idx;
}

void SV_DemoFreeIndex (void)
{
	free (sv_demo_offsets);
	sv_demo_offsets = NULL;
	sv_demo_cap = 0;
	sv_demo_count = 0;
	sv_demo_pos = 0;
	sv_demo_first_frame = -1;
	sv_demo_is_kpx = false;
	sv_demo_scanned = false;
	sv_demo_num_segments = 0;
	sv_demo_cur_segment = 0;
	sv_demo_eof = false;
	sv_demo_step = 0;
	cl_demo_seeking = false;
}

void SV_DemoResetIndex (void)
{
	SV_DemoFreeIndex ();
}

int SV_DemoGetPos (void)
{
	return sv_demo_pos;
}

int SV_DemoGetCount (void)
{
	return sv_demo_count;
}

qboolean SV_DemoIsEOF (void)
{
	return sv_demo_eof;
}

int SV_DemoGetSegmentCount (void)
{
	return sv_demo_num_segments;
}

int SV_DemoGetCurrentSegment (void)
{
	return sv_demo_cur_segment;
}

qboolean SV_DemoGetSegmentInfo (int idx, char *map_out, int map_sz, char *title_out, int title_sz, int *pkt_out)
{
	if (idx < 0 || idx >= sv_demo_num_segments)
		return false;
	if (map_out && map_sz > 0)
	{
		const char *m = sv_demo_segments[idx].mapname[0] ? sv_demo_segments[idx].mapname : sv_demo_segments[idx].levelname;
		strncpy (map_out, m[0] ? m : "unknown", (size_t)map_sz - 1);
		map_out[map_sz - 1] = 0;
	}
	if (title_out && title_sz > 0)
	{
		strncpy (title_out, sv_demo_segments[idx].levelname, (size_t)title_sz - 1);
		title_out[title_sz - 1] = 0;
	}
	if (pkt_out)
		*pkt_out = sv_demo_segments[idx].packet_index;
	return true;
}

static void SV_DemoRecordOffset (int idx, long ofs)
{
	if (idx >= sv_demo_cap)
	{
		int ncap = sv_demo_cap ? sv_demo_cap * 2 : 4096;
		while (ncap <= idx)
			ncap *= 2;
		sv_demo_offsets = realloc (sv_demo_offsets, (size_t)ncap * sizeof (long));
		sv_demo_cap = ncap;
	}
	sv_demo_offsets[idx] = ofs;
	if (idx + 1 > sv_demo_count)
		sv_demo_count = idx + 1;
}

static void SV_DemoExtractMapBasename (const char *model_path, char *out, int out_sz)
{
	const char *p = model_path;
	const char *dot;
	int n;

	if (!out || out_sz <= 0)
		return;
	out[0] = 0;
	if (!p || !p[0])
		return;
	if (!Q_strncasecmp (p, "maps/", 5) || !Q_strncasecmp (p, "maps\\", 5))
		p += 5;
	dot = strrchr (p, '.');
	n = dot ? (int)(dot - p) : (int)strlen (p);
	if (n >= out_sz)
		n = out_sz - 1;
	if (n > 0)
		memcpy (out, p, (size_t)n);
	out[n > 0 ? n : 0] = 0;
}

static void SV_DemoScanPacketInto (const byte *msgbuf, int msglen, int pkt_idx, long ofs,
	sv_demo_segment_t *segs, int *num_segs, int max_segs)
{
	sizebuf_t sb;
	int cmd;

	if (!msgbuf || msglen <= 0 || !segs || !num_segs || max_segs <= 0)
		return;

	memset (&sb, 0, sizeof(sb));
	sb.data = (byte *)msgbuf;
	sb.maxsize = msglen;
	sb.cursize = msglen;
	sb.readcount = 0;

	/* Fast scan of packet header commands: svc_serverdata and svc_configstring (CS_MODELS+1) */
	while (sb.readcount < sb.cursize)
	{
		cmd = MSG_ReadByte (&sb);
		if (cmd == svc_nop)
			continue;
		if (cmd == svc_serverdata)
		{
			int proto = MSG_ReadLong (&sb);
			qboolean is_kpx = (proto == PROTOCOL_KPX) ? true : false;
			int cs_models_base = CS_MODELS;
			char *gd, *lvl;

			if (is_kpx)
			{
				kpx_caps_t caps;
				if (sb.cursize - sb.readcount < 40)
					break;
				KPX_ReadCaps (&sb, &caps);
				cs_models_base = caps.cs_models > 0 ? caps.cs_models : CS_MODELS;
			}
			MSG_ReadLong (&sb);		/* servercount */
			MSG_ReadByte (&sb);		/* attractloop */
			gd = MSG_ReadString (&sb);
			(void)gd;
			MSG_ReadShort (&sb);	/* playernum */
			lvl = MSG_ReadString (&sb);

			if (*num_segs < max_segs)
			{
				sv_demo_segment_t *seg = &segs[(*num_segs)++];
				memset (seg, 0, sizeof(*seg));
				seg->packet_index = pkt_idx;
				seg->file_offset = ofs;
				seg->first_frame_pkt = -1;
				seg->cs_models_base = cs_models_base;
				seg->is_kpx = is_kpx;
				if (lvl && lvl[0])
				{
					strncpy (seg->levelname, lvl, sizeof(seg->levelname) - 1);
					seg->levelname[sizeof(seg->levelname) - 1] = 0;
				}
			}
			continue;
		}
		if (cmd == svc_configstring)
		{
			int cs_idx = MSG_ReadShort (&sb);
			char *cs_val = MSG_ReadString (&sb);
			if (*num_segs > 0)
			{
				sv_demo_segment_t *seg = &segs[*num_segs - 1];
				int cs_models_idx = (seg->cs_models_base > 0 ? seg->cs_models_base : CS_MODELS) + 1;
				if (cs_idx == cs_models_idx && cs_val && cs_val[0] && !seg->mapname[0])
					SV_DemoExtractMapBasename (cs_val, seg->mapname, sizeof(seg->mapname));
				else if (cs_idx == CS_NAME && cs_val && cs_val[0] && !seg->levelname[0])
				{
					strncpy (seg->levelname, cs_val, sizeof(seg->levelname) - 1);
					seg->levelname[sizeof(seg->levelname) - 1] = 0;
				}
			}
			continue;
		}
		if (cmd == svc_stufftext)
		{
			MSG_ReadString (&sb);
			continue;
		}
		if (cmd == svc_frame && *num_segs > 0)
		{
			sv_demo_segment_t *seg = &segs[*num_segs - 1];
			if (seg->first_frame_pkt < 0)
				seg->first_frame_pkt = pkt_idx;
		}
		/* Stop scanning remaining variable-length gameplay commands in this packet */
		break;
	}
}

void SV_DemoScanSegments (void)
{
	static byte scanbuf[KPX_MAX_MSGLEN];
	long saved_pos;
	int pkt = 0, msglen, r;
	int init_seg = sv_demo_initial_segment;

	sv_demo_initial_segment = -1;
	if (sv_demo_scanned || sv.state != ss_demo || !sv.demofile)
		return;
	sv_demo_scanned = true;
	saved_pos = ftell (sv.demofile);
	fseek (sv.demofile, 0, SEEK_SET);

	sv_demo_num_segments = 0;
	sv_demo_cur_segment = 0;

	for (;;)
	{
		long ofs = ftell (sv.demofile);
		r = (int)fread (&msglen, 4, 1, sv.demofile);
		if (r != 1)
			break;
		msglen = LittleLong (msglen);
		if (msglen == -1)
			break;
		SV_DemoRecordOffset (pkt, ofs);
		if (msglen == 0)
		{
			pkt++;
			continue;
		}
		if (msglen < 0 || msglen > KPX_MAX_MSGLEN)
			break;
		r = (int)fread (scanbuf, msglen, 1, sv.demofile);
		if (r != 1)
			break;
		SV_DemoScanPacketInto (scanbuf, msglen, pkt, ofs, sv_demo_segments, &sv_demo_num_segments, SV_DEMO_MAX_SEGMENTS);
		pkt++;
	}

	if (init_seg > 0 && init_seg < sv_demo_num_segments)
	{
		sv_demo_segment_t *seg = &sv_demo_segments[init_seg];
		fseek (sv.demofile, seg->file_offset, SEEK_SET);
		sv_demo_pos = seg->packet_index;
		sv_demo_first_frame = seg->first_frame_pkt;
		sv_demo_cur_segment = init_seg;
		sv_demo_is_kpx = seg->is_kpx;
		Com_Printf ("Demo starting at map %d/%d: %s\n", init_seg + 1, sv_demo_num_segments,
			seg->mapname[0] ? seg->mapname : (seg->levelname[0] ? seg->levelname : "unknown"));
	}
	else
	{
		fseek (sv.demofile, saved_pos, SEEK_SET);
	}
	Com_DPrintf ("Demo indexed: %d packets, %d map segment(s).\n", sv_demo_count, sv_demo_num_segments);
}

int SV_DemoScanFileSegments (const char *relpath, char maps_out[][64], int max_maps)
{
	static byte scanbuf[KPX_MAX_MSGLEN];
	sv_demo_segment_t segs[SV_DEMO_MAX_SEGMENTS];
	int num_segs = 0;
	int pkt = 0, msglen, r, i;
	FILE *f = NULL;
	char tryname[MAX_OSPATH];

	if (!relpath || !relpath[0] || !maps_out || max_maps <= 0)
		return 0;

	if (!Q_strncasecmp (relpath, "kpx_demos/", 10) || !Q_strncasecmp (relpath, "demos/", 6))
	{
		FS_FOpenFile ((char *)relpath, &f, 0);
	}
	else
	{
		Com_sprintf (tryname, sizeof(tryname), "kpx_demos/%s", relpath);
		FS_FOpenFile (tryname, &f, 0);
		if (!f)
		{
			Com_sprintf (tryname, sizeof(tryname), "demos/%s", relpath);
			FS_FOpenFile (tryname, &f, 0);
		}
	}
	if (!f)
		return 0;

	for (;;)
	{
		long ofs = ftell (f);
		r = (int)fread (&msglen, 4, 1, f);
		if (r != 1)
			break;
		msglen = LittleLong (msglen);
		if (msglen == -1)
			break;
		if (msglen == 0)
		{
			pkt++;
			continue;
		}
		if (msglen < 0 || msglen > KPX_MAX_MSGLEN)
			break;
		r = (int)fread (scanbuf, msglen, 1, f);
		if (r != 1)
			break;
		SV_DemoScanPacketInto (scanbuf, msglen, pkt, ofs, segs, &num_segs, SV_DEMO_MAX_SEGMENTS);
		pkt++;
	}
	fclose (f);

	if (num_segs > max_maps)
		num_segs = max_maps;
	for (i = 0; i < num_segs; i++)
	{
		const char *m = segs[i].mapname[0] ? segs[i].mapname : segs[i].levelname;
		strncpy (maps_out[i], m[0] ? m : "unknown", 63);
		maps_out[i][63] = 0;
	}
	return num_segs;
}

static void SV_DemoUpdateCurrentSegment (int pkt)
{
	int i;
	for (i = sv_demo_num_segments - 1; i >= 0; i--)
	{
		if (pkt >= sv_demo_segments[i].packet_index)
		{
			sv_demo_cur_segment = i;
			return;
		}
	}
	sv_demo_cur_segment = 0;
}

qboolean SV_DemoJumpToSegment (int seg_idx)
{
	extern void S_StopAllSounds (void);
	extern void CL_ClearEffects (void);
	extern void CL_FreeFlameChains (void);
	sv_demo_segment_t *seg;

	if (sv.state != ss_demo || !sv.demofile)
		return false;
	if (!sv_demo_scanned)
		SV_DemoScanSegments ();
	if (seg_idx < 0 || seg_idx >= sv_demo_num_segments)
		return false;

	seg = &sv_demo_segments[seg_idx];
	S_StopAllSounds ();
	CL_ClearEffects ();
	CL_FreeFlameChains ();

	sv_demo_eof = false;
	fseek (sv.demofile, seg->file_offset, SEEK_SET);
	sv_demo_pos = seg->packet_index;
	sv_demo_first_frame = seg->first_frame_pkt;
	sv_demo_cur_segment = seg_idx;
	sv_demo_is_kpx = seg->is_kpx;
	sv_demo_step = 1;
	if (Cvar_VariableValue ("paused") != 0.0f)
		Cvar_SetValue ("paused", 0);
	Com_Printf ("Demo jump -> map %d/%d: %s\n", seg_idx + 1, sv_demo_num_segments,
		seg->mapname[0] ? seg->mapname : (seg->levelname[0] ? seg->levelname : "unknown"));
	return true;
}

qboolean SV_DemoNextMap (int delta)
{
	int target;

	if (sv.state != ss_demo || !sv.demofile)
		return false;
	if (!sv_demo_scanned)
		SV_DemoScanSegments ();
	if (sv_demo_num_segments <= 1)
	{
		Com_Printf ("Demo has only %d map segment.\n", sv_demo_num_segments);
		return false;
	}
	target = sv_demo_cur_segment + delta;
	if (target < 0)
		target = 0;
	if (target >= sv_demo_num_segments)
	{
		Com_Printf ("Already on the last map segment (%d/%d).\n", sv_demo_num_segments, sv_demo_num_segments);
		return false;
	}
	return SV_DemoJumpToSegment (target);
}

void SV_DemoCompleted (void)
{
	SV_DemoFreeIndex ();
	if (sv.demofile)
	{
		fclose (sv.demofile);
		sv.demofile = NULL;
	}
	SV_Nextserver ();
}

void SV_DemoSeekPackets (int delta_packets, qboolean restart)
{
	extern void S_StopAllSounds (void);
	extern void CL_ClearEffects (void);
	extern void CL_FreeFlameChains (void);
	extern void CL_ParseServerMessage (void);
	extern sizebuf_t net_message;
	static byte msgbuf[KPX_MAX_MSGLEN];
	int target, seg_first, seg_end;
	int msglen, r;

	if (sv.state != ss_demo || !sv.demofile || !sv_demo_offsets)
		return;
	if (!sv_demo_scanned)
		SV_DemoScanSegments ();

	seg_first = sv_demo_first_frame;
	seg_end = sv_demo_count;
	if (sv_demo_num_segments > 0)
	{
		SV_DemoUpdateCurrentSegment (sv_demo_pos > 0 ? sv_demo_pos - 1 : 0);
		if (sv_demo_segments[sv_demo_cur_segment].first_frame_pkt >= 0)
			seg_first = sv_demo_segments[sv_demo_cur_segment].first_frame_pkt;
		if (sv_demo_cur_segment + 1 < sv_demo_num_segments)
			seg_end = sv_demo_segments[sv_demo_cur_segment + 1].packet_index;
	}
	if (seg_first < 0)
		return;

	if (restart)
		target = seg_first;
	else
		target = sv_demo_pos + delta_packets;

	if (target < seg_first)
		target = seg_first;
	if (target >= seg_end)
		target = seg_end - 1;
	if (target < seg_first)
		target = seg_first;

	if (target == sv_demo_pos && !sv_demo_eof)
		return;

	S_StopAllSounds ();
	CL_ClearEffects ();
	CL_FreeFlameChains ();

	sv_demo_eof = false;
	if (target < sv_demo_pos)
	{
		fseek (sv.demofile, sv_demo_offsets[seg_first], SEEK_SET);
		sv_demo_pos = seg_first;
	}

	cl_demo_seeking = true;
	while (sv_demo_pos < target)
	{
		long ofs = ftell (sv.demofile);
		r = (int)fread (&msglen, 4, 1, sv.demofile);
		if (r != 1)
			break;
		msglen = LittleLong (msglen);
		if (msglen == -1)
			break;
		if (msglen == 0)
		{
			SV_DemoRecordOffset (sv_demo_pos, ofs);
			sv_demo_pos++;
			continue;
		}
		if (msglen < 0 || msglen > KPX_MAX_MSGLEN)
			break;
		r = (int)fread (msgbuf, msglen, 1, sv.demofile);
		if (r != 1)
			break;
		if (msgbuf[0] == svc_serverdata)
		{
			/* Reached next map segment boundary; leave file positioned at it */
			fseek (sv.demofile, ofs, SEEK_SET);
			break;
		}
		SV_DemoRecordOffset (sv_demo_pos, ofs);
		sv_demo_pos++;
		{
			sizebuf_t saved_msg = net_message;
			net_message.allowoverflow = false;
			net_message.overflowed = false;
			net_message.data = msgbuf;
			net_message.maxsize = KPX_MAX_MSGLEN;
			net_message.cursize = msglen;
			net_message.readcount = 0;
			CL_ParseServerMessage ();
			net_message = saved_msg;
		}
	}
	cl_demo_seeking = false;
	sv_demo_step = 1;
}

int SV_DemoFastForwardStep (int max_packets)
{
	extern void CL_ParseServerMessage (void);
	extern sizebuf_t net_message;
	static byte msgbuf[KPX_MAX_MSGLEN];
	int done = 0, msglen, r;

	if (sv.state != ss_demo || !sv.demofile || sv_demo_eof || max_packets <= 0)
		return 0;
	if (!sv_demo_scanned)
		SV_DemoScanSegments ();

	cl_demo_seeking = true;
	while (done < max_packets)
	{
		long ofs = ftell (sv.demofile);
		r = (int)fread (&msglen, 4, 1, sv.demofile);
		if (r != 1)
			break;
		msglen = LittleLong (msglen);
		if (msglen == -1)
		{
			fseek (sv.demofile, ofs, SEEK_SET);
			break;
		}
		if (msglen == 0)
		{
			SV_DemoRecordOffset (sv_demo_pos, ofs);
			sv_demo_pos++;
			continue;
		}
		if (msglen < 0 || msglen > KPX_MAX_MSGLEN)
		{
			fseek (sv.demofile, ofs, SEEK_SET);
			break;
		}
		r = (int)fread (msgbuf, msglen, 1, sv.demofile);
		if (r != 1)
		{
			fseek (sv.demofile, ofs, SEEK_SET);
			break;
		}
		if (msgbuf[0] == svc_serverdata)
		{
			/* Let normal SV_SendClientMessages deliver map transitions cleanly */
			fseek (sv.demofile, ofs, SEEK_SET);
			break;
		}
		SV_DemoRecordOffset (sv_demo_pos, ofs);
		sv_demo_pos++;
		{
			sizebuf_t saved_msg = net_message;
			net_message.allowoverflow = false;
			net_message.overflowed = false;
			net_message.data = msgbuf;
			net_message.maxsize = KPX_MAX_MSGLEN;
			net_message.cursize = msglen;
			net_message.readcount = 0;
			CL_ParseServerMessage ();
			net_message = saved_msg;
		}
		done++;
	}
	cl_demo_seeking = false;
	return done;
}

void SV_DemoStepFrame (void)
{
	if (sv.state != ss_demo || !sv.demofile || sv_demo_eof)
		return;
	sv_demo_step = 1;
}


/*
=======================
SV_RateDrop
=======================
*/
qboolean SV_RateDrop (client_t *c)
{
	int		total;
	int		i;

	// never drop over the loopback
	if (c->netchan.remote_address.type == NA_LOOPBACK)
		return false;

	total = 0;

	for (i = 0 ; i < RATE_MESSAGES ; i++)
	{
		total += c->message_size[i];
	}

	if (total > c->rate)
	{
		c->surpressCount++;
		c->message_size[sv.framenum % RATE_MESSAGES] = 0;
		return true;
	}

	return false;
}

/*
=======================
SV_SendClientMessages
=======================
*/
void SV_SendClientMessages (void)
{
	static byte	msgbuf[KPX_MAX_MSGLEN];
	int			i;
	client_t	*c;
	int			msglen;
	int			r;

	msglen = 0;

	// read the next demo message if needed
	if (sv.state == ss_demo && sv.demofile)
	{
		extern int SV_DemoClientActive (void);
		cvar_t *timedemo = Cvar_Get ("timedemo", "0", 0);
		cvar_t *demowait = Cvar_Get ("cl_demowait", "1", CVAR_ARCHIVE);

		if (!sv_demo_scanned)
			SV_DemoScanSegments ();

		if (sv_demo_eof || (SV_DemoHold () && sv_demo_step <= 0))
			msglen = 0;
		else
		{
			int zero_guard = 0;
			if (sv_demo_step > 0)
				sv_demo_step--;

			for (;;)
			{
				long ofs = ftell (sv.demofile);
				r = (int)fread (&msglen, 4, 1, sv.demofile);
				if (r != 1)
				{
					msglen = -1;
					break;
				}
				msglen = LittleLong (msglen);
				if (msglen == -1)
					break;
				SV_DemoRecordOffset (sv_demo_pos, ofs);
				if (sv_demo_first_frame < 0 && SV_DemoClientActive ())
					sv_demo_first_frame = sv_demo_pos;
				sv_demo_pos++;
				if (msglen == 0)
				{
					if (++zero_guard >= 64)
						break;
					continue;
				}
				if (msglen < 0 || msglen > KPX_MAX_MSGLEN)
					Com_Error (ERR_DROP, "SV_SendClientMessages: msglen %i > KPX_MAX_MSGLEN", msglen);
				r = (int)fread (msgbuf, msglen, 1, sv.demofile);
				if (r != 1)
					msglen = -1;
				else if (msglen >= 5 && msgbuf[0] == svc_serverdata)
				{
					int demo_proto;
					memcpy (&demo_proto, msgbuf + 1, sizeof(demo_proto));
					sv_demo_is_kpx = (LittleLong (demo_proto) == PROTOCOL_KPX) ? true : false;
					SV_DemoUpdateCurrentSegment (sv_demo_pos - 1);
					sv_demo_first_frame = (sv_demo_cur_segment < sv_demo_num_segments)
						? sv_demo_segments[sv_demo_cur_segment].first_frame_pkt : -1;
				}
				break;
			}

			if (msglen == -1)
			{
				if (!timedemo->value && demowait->value)
				{
					sv_demo_eof = true;
					SV_DemoWait ();
					Cvar_SetValue ("paused", 1);
					msglen = 0;
				}
				else if (!SV_DemoWait ())
				{
					SV_DemoCompleted ();
					return;
				}
				else
				{
					sv_demo_eof = true;
					msglen = 0;
				}
			}
			else
			{
				SV_DemoCount ();
			}
		}
	}

	// send a message to each connected client
	for (i=0, c = svs.clients ; i<maxclients->value; i++, c++)
	{
		if (!c->state)
			continue;
		// if the reliable message overflowed,
		// drop the client
		if (c->netchan.message.overflowed)
		{
			SZ_Clear (&c->netchan.message);
			SZ_Clear (&c->datagram);
			SV_BroadcastPrintf (PRINT_HIGH, "%s overflowed\n", c->name);
			SV_DropClient (c);
		}

		if (sv.state == ss_cinematic 
			|| sv.state == ss_demo 
			|| sv.state == ss_pic
			)
		{
			if (sv.state == ss_demo)
			{
				if (sv_demo_is_kpx)
				{
					if (!c->kpx_capable)
						Com_Error (ERR_DROP, "Protocol %i demo requires Full KPX (set kp_extlimits_game 1 or choose Full KPX in the KPX launcher)", PROTOCOL_KPX);
					if (!c->netchan.kpx_frag_enabled || c->netchan.kpx_max_msglen < KPX_MAX_MSGLEN)
						Netchan_EnableKPX (&c->netchan, KPX_MAX_MSGLEN);
				}
				else if (msglen > MAX_MSGLEN)
				{
					/* Oversized Protocol-32 loopback demo packets (e.g. svauto_*.dm2 server demos)
					 * use local loopback fragmentation so they play in Vanilla/Patched/Full KPX. */
					if (!c->kpx_capable && c->netchan.remote_address.type != NA_LOOPBACK)
						Com_Error (ERR_DROP, "Protocol %i demo requires Full KPX (set kp_extlimits_game 1 or choose Full KPX in the KPX launcher)", PROTOCOL_KPX);
					if (!c->netchan.kpx_frag_enabled || c->netchan.kpx_max_msglen < KPX_MAX_MSGLEN)
						Netchan_EnableKPX (&c->netchan, KPX_MAX_MSGLEN);
				}
				else if (c->netchan.kpx_frag_enabled)
				{
					Netchan_FreeKPX (&c->netchan);
				}
			}
			Netchan_Transmit (&c->netchan, msglen, msgbuf);
		}
		else if (c->state == cs_spawned)
		{
			// don't overrun bandwidth
			if (SV_RateDrop (c))
				continue;

			SV_SendClientDatagram (c);
		}
		else
		{
	// just update reliable	if needed
			if (c->netchan.message2.cursize || c->netchan.message.cursize	|| curtime - c->netchan.last_sent > SV_ResendWait (c))
			{
				if (!Netchan_CanReliable (&c->netchan))
					c->spawn_sent = 0;		// the acknowledgement may answer this datagram: not timed
				Netchan_Transmit (&c->netchan, c->netchan.message2.cursize, c->netchan.message2_buf);
				SZ_Clear (&c->netchan.message2);
		}
	}
}
}
