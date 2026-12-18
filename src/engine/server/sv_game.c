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
// sv_game.c -- interface to the game dll

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"

game_export_t	*ge;


void PF_ClearObjectBoundsCached (void)
{
  sv.num_objectbounds_cached = 0;
}

/*
================
SV_MDXObjectCount

Reads the MDX header of a file of len bytes into hdr and returns how many sub-objects PF_GetObjectBounds copies the
boxes of (the first MAX_MODELPART_OBJECTS), or -1 when the file does not hold the header or those boxes.
================
*/
static int SV_MDXObjectCount (const byte *buf, int len, dmdx_t *hdr)
{
	int		i, n;

	if (len < (int)sizeof(dmdx_t))
		return -1;
	for (i = 0; i < (int)(sizeof(dmdx_t) / 4); i++)
		((int *)hdr)[i] = LittleLong (((const int *)buf)[i]);

	n = hdr->num_subobjects < MAX_MODELPART_OBJECTS ? hdr->num_subobjects : MAX_MODELPART_OBJECTS;
	if (n < 0 || (n > 0 && (hdr->num_frames < 0 || hdr->ofs_bboxframes < 0
		|| hdr->ofs_bboxframes + (int64_t)n * hdr->num_frames * (int)sizeof(dmdxbbox_t) > len)))
		return -1;
	return n;
}

void __cdecl PF_GetObjectBounds (char *mdx_filename, model_part_t *model_part)
{
	byte	*srck;
	void	*buf;
	int		i8;
	byte	*datak;
	void	**bounds;
	int		*numbounds;
	dmdx_t	hdr;
	int		len, nobjects;
	void	*memj;

	for (i8 = 0; i8 < sv.num_objectbounds_cached; i8++)
	{
		if (!strcmp (mdx_filename, sv.objectbounds_names[i8]))
		{
			if (sv.objectbounds_refused[i8])
				return;
			memcpy (model_part->object_bounds, sv.objectbounds_index[i8], 0x20);
			model_part->objectbounds_filename = Z_TagMalloc (strlen (mdx_filename) + 1, 0x2fe);
			strcpy (model_part->objectbounds_filename, mdx_filename);
			return;
		}
	}

	int max_cache = sv.kpx_active ? (int)sv.kpx_caps.max_models : 256;
	int max_bounds = svs.kpx_game_ex ? KPX_DEFAULT_MAX_OBJECT_BOUNDS : 0x800;

	if (sv.num_objectbounds_cached >= max_cache)
	{
		Com_Printf ("MDX_GetObjectBounds: Reached MAX_MODELS limit, unable to load object-bounds\n\n");
		return;
	}

	if (strlen (mdx_filename) >= MAX_QPATH)
	{
		Com_Printf ("MDX_GetObjectBounds: MDX file name \"%s\" is too long\nUsing simple collision detection.\n\n", mdx_filename);
		return;
	}

	strcpy (sv.objectbounds_names[sv.num_objectbounds_cached], mdx_filename);
	len = FS_LoadFile (mdx_filename, &buf);
	if (!buf)
	{
		Com_Printf ("MDX_GetObjectBounds: Unable to find MDX file \"%s\"\nUsing simple collision detection.\n\n", mdx_filename);
		sv.objectbounds_refused[sv.num_objectbounds_cached++] = true;
		return;
	}

	numbounds = ge->GetNumObjectBounds ();
	bounds = ge->GetObjectBoundsPointer ();
	datak = buf;
	nobjects = SV_MDXObjectCount (buf, len, &hdr);
	if (nobjects < 0)
	{
		Com_Printf ("MDX_GetObjectBounds: MDX file \"%s\" is damaged\nUsing simple collision detection.\n\n", mdx_filename);
		FS_FreeFile (buf);
		sv.objectbounds_refused[sv.num_objectbounds_cached++] = true;
		return;
	}

	for (i8 = 0; i8 < 8; i8++)
		model_part->object_bounds[i8] = 0;

	if (*numbounds >= max_bounds)
	{
		Com_Printf ("MDX_GetObjectBounds: Out of ObjectBounds items\n\n");
		FS_FreeFile (buf);
		return;
	}

	sv.objectbounds_refused[sv.num_objectbounds_cached] = false;
	memset (sv.objectbounds_index[sv.num_objectbounds_cached], 0, 0x20);
	// the original game loops over every sub-object, but objectbounds_index and model_part->object_bounds hold
	// MAX_MODELPART_OBJECTS (8) entries and the game's bounds array max_bounds; models/props/truck/1st.mdx and last.mdx
	// have 25 sub-objects, which overflowed both. Keep the first 8 (the only ones the 8-bit part masks can address).
	if (hdr.num_subobjects > MAX_MODELPART_OBJECTS)
		Com_DPrintf ("MDX_GetObjectBounds: %s has %i sub-objects, using the first %i\n", mdx_filename, hdr.num_subobjects, MAX_MODELPART_OBJECTS);
	for (i8 = 0; i8 < nobjects && *numbounds < max_bounds; i8++)
	{
		memj = Z_TagMalloc (hdr.num_frames * (int)sizeof(dmdxbbox_t), 0x2fe);
		srck = datak + hdr.ofs_bboxframes + i8 * hdr.num_frames * sizeof(dmdxbbox_t);
		memcpy (memj, srck, hdr.num_frames * sizeof(dmdxbbox_t));
		bounds[*numbounds] = memj;
		model_part->object_bounds[i8] = *numbounds + 1;
		sv.objectbounds_index[sv.num_objectbounds_cached][i8] = model_part->object_bounds[i8];
		(*numbounds)++;
	}

	model_part->objectbounds_filename = Z_TagMalloc (strlen (mdx_filename) + 1, 0x2fe);
	strcpy (model_part->objectbounds_filename, mdx_filename);
	sv.num_objectbounds_cached++;
	FS_FreeFile (buf);
}

void PF_StopRender (void)
{
  scr_stoprender = 1;
}


/*
===============
PF_Unicast

Sends the contents of the mutlicast buffer to a single client
===============
*/
void PF_Unicast (edict_t *ent, qboolean reliable)
{
	int		p;
	client_t	*client;

	if (!ent)
		return;

	p = NUM_FOR_EDICT(ent);
	if (p < 1 || p > maxclients->value)
		return;

	client = svs.clients + (p-1);

	// KPX "\x7Fp ..." sideband stufftext: drop for legacy clients that cannot parse it
	if (SV_IsKPXPatchMsg (sv.multicast.data, sv.multicast.cursize) && !SV_ClientAcceptsKPXPatch (client))
	{
		SZ_Clear (&sv.multicast);
		return;
	}

	// Kingpin: a layout message that would overflow the reliable buffer is dropped
	if (reliable && sv.multicast.data[0] == svc_layout
		&& client->netchan.message.cursize + sv.multicast.cursize > client->netchan.message.maxsize - 100)
	{
		SZ_Clear (&sv.multicast);
		return;
	}

	if (reliable)
		SZ_Write (&client->netchan.message, sv.multicast.data, sv.multicast.cursize);
	else
		SZ_Write (&client->datagram, sv.multicast.data, sv.multicast.cursize);

	SZ_Clear (&sv.multicast);
}


/*
===============
PF_dprintf

Debug print to server console
===============
*/
void PF_dprintf (char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	
	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr);
	va_end (argptr);

	// the game's debug prints are the server's area. On a dedicated server they are what the admin reads
	// (info); in a game the player hosts ("0 entities inhibited", "X connected") they are debug detail. Warnings stay warnings.
	{
		int	level = Com_PrintLevel (msg);

		if (level == LL_INFO && !(dedicated && dedicated->value))
			level = LL_DEBUG;
		Com_PrintText (LA_SERVER, level, 0, msg);
	}
}


static void SV_DecodeArmorStat (int raw, const char *light_tag, const char *heavy_tag, const char **out_tag, int *out_val)
{
	*out_tag = NULL;
	*out_val = 0;
	if (raw > 0 && raw < 1024)
	{
		*out_tag = light_tag;
		*out_val = raw;
	}
	else if (raw > 1024 && raw < 2000)
	{
		/* Ignore >= 2000 (e.g. MonkeyMod/Joybots 2023 spawn-invincibility HUD flash) */
		*out_tag = heavy_tag;
		*out_val = raw - 1024;
	}
}

/*
 * Server-side killer armor enrichment for third-party / MonkeyMod / Joybots game DLLs
 * that only emit "<killer> had <hp> health\n". When sv_killer_armor is enabled and the
 * killer edict (human or fake-client bot) has non-zero armor in ps.stats[STAT_ARMOR1..3],
 * upgrades Format 1 into KPX Format 2 ("<killer> had + <hp>  HH <v>  HB <v>  HL <v>\n").
 * KPX main/mmod already emit Format 2 when killer has armor, so they are untouched.
 */
static void SV_EnrichKillerArmorMsg (client_t *cl, edict_t *victim, int level, char *msg, size_t msg_size)
{
	cvar_t		*ka;
	const char	*scan, *had = NULL, *p;
	char		killer_name[64];
	size_t		klen;
	int			hp = 0, neg = 0, digits = 0, had_nl = 0;
	int			i, mc, cs_ps;
	edict_t		*killer = NULL;
	const char	*htag, *btag, *ltag;
	int			hval, bval, lval;
	char		out[256];
	size_t		pos;

	if (!cl || !cl->kpx_opts_proto || !victim || !msg || !msg[0] || !ge || !ge->edicts || !maxclients)
		return;
	if ((level & 3) != PRINT_MEDIUM)
		return;

	ka = Cvar_FindVar ("sv_killer_armor");
	if (!ka || ka->value == 0.0f)
		return;

	scan = msg;
	while ((scan = strstr (scan, " had ")) != NULL)
	{
		had = scan;
		scan += 5;
	}
	if (!had || had == msg)
		return;

	p = had + 5;
	if (*p == '-')
	{
		neg = 1;
		p++;
	}
	while (*p >= '0' && *p <= '9')
	{
		hp = hp * 10 + (*p - '0');
		digits++;
		p++;
	}
	if (digits == 0)
		return;
	if (neg)
		hp = -hp;
	if (strncmp (p, " health", 7) != 0)
		return;
	p += 7;
	if (*p == '\n')
	{
		had_nl = 1;
		p++;
	}
	if (*p != '\0')
		return;

	klen = (size_t)(had - msg);
	if (klen == 0 || klen >= sizeof(killer_name))
		return;
	memcpy (killer_name, msg, klen);
	killer_name[klen] = 0;

	mc = (int)maxclients->value;
	if (mc <= 0)
		return;
	cs_ps = sv.kpx_active ? (int)sv.kpx_caps.cs_playerskins : CS_PLAYERSKINS;

	for (i = 0; i < mc && (i + 1) < ge->num_edicts; i++)
	{
		edict_t		*ke = EDICT_NUM (i + 1);
		const char	*ps;
		const char	*bs;
		size_t		plen;

		if (!ke->inuse || !ke->client || ke == victim)
			continue;

		if (sv.configstrings)
		{
			ps = sv.configstrings[cs_ps + i];
			if (ps && ps[0])
			{
				bs = strchr (ps, '\\');
				plen = bs ? (size_t)(bs - ps) : strlen (ps);
				if (plen == klen && memcmp (ps, killer_name, klen) == 0)
				{
					killer = ke;
					break;
				}
			}
		}
		if (svs.clients && svs.clients[i].state >= cs_connected
			&& strcmp (svs.clients[i].name, killer_name) == 0)
		{
			killer = ke;
			break;
		}
	}

	if (!killer || !killer->client)
		return;

	SV_DecodeArmorStat (killer->client->ps.stats[STAT_ARMOR1], "LH", "HH", &htag, &hval);
	SV_DecodeArmorStat (killer->client->ps.stats[STAT_ARMOR2], "LB", "HB", &btag, &bval);
	SV_DecodeArmorStat (killer->client->ps.stats[STAT_ARMOR3], "LL", "HL", &ltag, &lval);
	if (!htag && !btag && !ltag)
		return;

	Com_sprintf (out, sizeof(out), "%s had + %i", killer_name, hp);
	if (htag)
	{
		pos = strlen (out);
		Com_sprintf (out + pos, sizeof(out) - pos, "  %s %i", htag, hval);
	}
	if (btag)
	{
		pos = strlen (out);
		Com_sprintf (out + pos, sizeof(out) - pos, "  %s %i", btag, bval);
	}
	if (ltag)
	{
		pos = strlen (out);
		Com_sprintf (out + pos, sizeof(out) - pos, "  %s %i", ltag, lval);
	}
	if (had_nl)
	{
		pos = strlen (out);
		if (pos + 2 <= sizeof(out))
		{
			out[pos] = '\n';
			out[pos + 1] = 0;
		}
	}

	if (strlen (out) < msg_size)
		strcpy (msg, out);
}

/*
===============
PF_cprintf

Print to a single client
===============
*/
void PF_cprintf (edict_t *ent, int level, char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	int			n;

	if (ent)
	{
		n = NUM_FOR_EDICT(ent);
		if (n < 1 || n > maxclients->value)
			Com_Error (ERR_DROP, "cprintf to a non-client");
	}

	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr);
	va_end (argptr);

	if (ent)
	{
		client_t	*cl = svs.clients + (n - 1);
		if (cl->kpx_opts_proto)
			SV_EnrichKillerArmorMsg (cl, ent, level, msg, sizeof(msg));
		SV_ClientPrintf (cl, level, "%s", msg);
	}
	else
		Com_PrintText (LA_SERVER, Com_PrintLevel (msg), 0, msg);
}


/*
===============
PF_centerprintf

centerprint to a single client
===============
*/
void PF_centerprintf (edict_t *ent, char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	int			n;
	
	n = NUM_FOR_EDICT(ent);
	if (n < 1 || n > maxclients->value)
		return;	// Com_Error (ERR_DROP, "centerprintf to a non-client");

	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr);
	va_end (argptr);

	MSG_WriteByte (&sv.multicast,svc_centerprint);
	MSG_WriteString (&sv.multicast,msg);
	PF_Unicast (ent, true);
}


/*
===============
PF_error

Abort the server with a game error
===============
*/
void PF_error (char *fmt, ...)
{
	char		msg[1024];
	va_list		argptr;
	
	va_start (argptr,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr);
	va_end (argptr);

	Com_Error (ERR_DROP, "Game Error: %s", msg);
}


/*
=================
PF_setmodel

Also sets mins and maxs for inline bmodels
=================
*/
void PF_setmodel (edict_t *ent, char *name)
{
	int		i;
	cmodel_t	*mod;

	if (!name)
		Com_Error (ERR_DROP, "PF_setmodel: NULL");

	i = SV_ModelIndex (name);
		
//	ent->model = name;
	ent->s.modelindex = i;

// if it is an inline model, get the size information for it
	if (name[0] == '*')
	{
		mod = CM_InlineModel (name);
		VectorCopy (mod->mins, ent->mins);
		VectorCopy (mod->maxs, ent->maxs);
		SV_LinkEdict (ent);
	}

}

/*
===============
PF_Configstring

===============
*/
void PF_Configstring (int index, char *val)
{
	int		max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
	int		max;
	int		len;

	if (index < 0 || index >= max_cs)
		Com_Error (ERR_DROP, "configstring: bad index %i\n", index);

	if (!val)
		val = "";
	len = (int)strlen (val);

	// a string fits its own slot; the status bar may run on through the slots up to CS_AIRACCEL / CS_SERVER_VERSION
	max = MAX_QPATH;
	if (index == CS_STATUSBAR)
	{
		max = (CS_AIRACCEL - CS_STATUSBAR) * MAX_QPATH;
		if (len > SV_MAX_CONFIGSTRING)
		{
			Com_Printf ("WARNING: configstring %i of %i characters not set: a message holds at most %i\n", index, len,
				SV_MAX_CONFIGSTRING);
			return;
		}
	}

	if (len >= max)
	{
		Com_Printf ("WARNING: configstring %i cut to %i characters\n", index, max - 1);
		memcpy (sv.configstrings[index], val, max - 1);
		sv.configstrings[index][max - 1] = 0;
		val = sv.configstrings[index];
	}
	else
		strcpy (sv.configstrings[index], val);
	if (sv.state != ss_loading)
	{	// send the update to everyone
		SZ_Clear (&sv.multicast);
		MSG_WriteChar (&sv.multicast, svc_configstring);
		MSG_WriteShort (&sv.multicast, index);
		MSG_WriteString (&sv.multicast, val);

		SV_Multicast (vec3_origin, MULTICAST_ALL_R);
	}
}



void PF_WriteChar (int c) {MSG_WriteChar (&sv.multicast, c);}
void PF_WriteByte (int c) {MSG_WriteByte (&sv.multicast, c);}
void PF_WriteShort (int c) {MSG_WriteShort (&sv.multicast, c);}
void PF_WriteLong (int c) {MSG_WriteLong (&sv.multicast, c);}
void PF_WriteFloat (float f) {MSG_WriteFloat (&sv.multicast, f);}
void PF_WriteString (char *s) {MSG_WriteString (&sv.multicast, s);}
void PF_WritePos (vec3_t pos)
{
	int prev = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_VERSION);
	MSG_WritePos (&sv.multicast, pos);
	MSG_SetWriteProtocol (prev);
}
void PF_WriteDir (vec3_t dir) {MSG_WriteDir (&sv.multicast, dir);}
void PF_WriteAngle (float f) {MSG_WriteAngle (&sv.multicast, f);}


/*
=================
PF_inPVS

Also checks portalareas so that doors block sight
=================
*/
qboolean PF_inPVS (vec3_t p1, vec3_t p2)
{
	int		leafnum;
	int		cluster;
	int		area1, area2;
	byte	*mask;

	leafnum = CM_PointLeafnum (p1);
	cluster = CM_LeafCluster (leafnum);
	area1 = CM_LeafArea (leafnum);
	mask = CM_ClusterPVS (cluster);

	leafnum = CM_PointLeafnum (p2);
	cluster = CM_LeafCluster (leafnum);
	area2 = CM_LeafArea (leafnum);
	if ( mask && (cluster == -1 || !(mask[cluster>>3] & (1<<(cluster&7)) ) ) )
		return false;
	if (!CM_AreasConnected (area1, area2))
		return false;		// a door blocks sight
	return true;
}


/*
=================
PF_inPHS

Also checks portalareas so that doors block sound
=================
*/
qboolean PF_inPHS (vec3_t p1, vec3_t p2)
{
	int		leafnum;
	int		cluster;
	int		area1, area2;
	byte	*mask;

	leafnum = CM_PointLeafnum (p1);
	cluster = CM_LeafCluster (leafnum);
	area1 = CM_LeafArea (leafnum);
	mask = CM_ClusterPHS (cluster);

	leafnum = CM_PointLeafnum (p2);
	cluster = CM_LeafCluster (leafnum);
	area2 = CM_LeafArea (leafnum);
	if ( mask && (cluster == -1 || !(mask[cluster>>3] & (1<<(cluster&7)) ) ) )
		return false;		// more than one bounce away
	if (!CM_AreasConnected (area1, area2))
		return false;		// a door blocks hearing

	return true;
}

void PF_StartSound (edict_t *entity, int channel, int sound_num, float volume,
    float attenuation, float timeofs)
{
	if (!entity)
		return;
	SV_StartSound (NULL, entity, channel, sound_num, volume, attenuation, timeofs);
}

//==============================================

/*
===============================================================================

NO GAME

A cinematic, a demo or a picture runs without the game library. The server then uses no_game: a game with no entities
whose slots do nothing. Its edicts are the clients' (with a zeroed client structure each, which is what a status reply
reads of a player). The three Kingpin slots stay empty: only the game's own calls into the server use them.

===============================================================================
*/
static void NoGame_Nothing (void)
{
}

static void NoGame_Shutdown (void)
{
	Z_Free (ge->edicts->client);
	Z_Free (ge->edicts);
}

static void NoGame_SpawnEntities (char *mapname, char *entstring, char *spawnpoint)
{
}

static void NoGame_WriteGame (char *filename, qboolean autosave)
{
}

static void NoGame_File (char *filename)
{
}

static qboolean NoGame_ClientConnect (edict_t *ent, char *userinfo)
{
	return true;
}

static void NoGame_Client (edict_t *ent)
{
}

static void NoGame_ClientUserinfoChanged (edict_t *ent, char *userinfo)
{
}

static void NoGame_ClientThink (edict_t *ent, usercmd_t *cmd)
{
}

static game_export_t	no_game =
{
	.apiversion = GAME_API_VERSION,
	.Init = NoGame_Nothing,
	.Shutdown = NoGame_Shutdown,
	.SpawnEntities = NoGame_SpawnEntities,
	.WriteGame = NoGame_WriteGame,
	.ReadGame = NoGame_File,
	.WriteLevel = NoGame_File,
	.ReadLevel = NoGame_File,
	.ClientConnect = NoGame_ClientConnect,
	.ClientBegin = NoGame_Client,
	.ClientUserinfoChanged = NoGame_ClientUserinfoChanged,
	.ClientDisconnect = NoGame_Client,
	.ClientCommand = NoGame_Client,
	.ClientThink = NoGame_ClientThink,
	.RunFrame = NoGame_Nothing,
	.ServerCommand = NoGame_Nothing,
	.edict_size = sizeof(edict_t)
};

static void SV_InitNoGame (void)
{
	int			i, n = (int)maxclients->value + 1;		// the world, then one edict for each client
	gclient_t	*clients = Z_Malloc (n * sizeof(gclient_t));

	no_game.num_edicts = no_game.max_edicts = n;
	no_game.edicts = Z_Malloc (n * sizeof(edict_t));
	ge = &no_game;
	for (i = 0; i < n; i++)
		EDICT_NUM(i)->client = &clients[i];
}

/*
===============
SV_GameLoaded

True when the game library is running (not the no_game of a cinematic, a demo or a picture).
===============
*/
qboolean SV_GameLoaded (void)
{
	return ge && ge != &no_game;
}

/*
===============
SV_ShutdownGameProgs

Called when either the entire server is being killed, or
it is changing to a different game directory.
===============
*/
void SV_GetClientPmoveEx (const edict_t *ent, int out_origin[3], int out_velocity[3])
{
	if (!ent || !ent->client)
	{
		out_origin[0] = out_origin[1] = out_origin[2] = 0;
		out_velocity[0] = out_velocity[1] = out_velocity[2] = 0;
		return;
	}
	if (sv.kpx_active && svs.kpx_game_ex && svs.kpx_client_pmove_ex_offset > 0)
	{
		const kpx_pmove_coords_t *coords = (const kpx_pmove_coords_t *)((const byte *)ent->client + svs.kpx_client_pmove_ex_offset);
		out_origin[0] = coords->origin[0];
		out_origin[1] = coords->origin[1];
		out_origin[2] = coords->origin[2];
		out_velocity[0] = coords->velocity[0];
		out_velocity[1] = coords->velocity[1];
		out_velocity[2] = coords->velocity[2];
		return;
	}
	out_origin[0] = ent->client->ps.pmove.origin[0];
	out_origin[1] = ent->client->ps.pmove.origin[1];
	out_origin[2] = ent->client->ps.pmove.origin[2];
	out_velocity[0] = ent->client->ps.pmove.velocity[0];
	out_velocity[1] = ent->client->ps.pmove.velocity[1];
	out_velocity[2] = ent->client->ps.pmove.velocity[2];
}

void SV_ShutdownGameProgs (void)
{
	if (!ge)
		return;
	ge->Shutdown ();
	if (ge != &no_game)
		Sys_UnloadGame ();
	ge = NULL;
	svs.kpx_game_ex = false;
	svs.kpx_client_pmove_ex_offset = 0;
	svs.kpx_set_level_mode = NULL;
	memset (&svs.kpx_ext_limits, 0, sizeof(svs.kpx_ext_limits));
	svs.game_features = 0;
	Cvar_ForceSet ("g_features", "0");
	Cvar_ForceSet ("g_idle", "0");
}

/*
===============
SV_InitGameProgs

Init the game subsystem for a new map; nogame is for a cinematic, a demo or a picture, which need no game library
===============
*/
void SV_InitGameProgs (qboolean nogame)
{
	game_import_t	import;
	qboolean		use_kpx;

	// unload anything we have now
	if (ge)
		SV_ShutdownGameProgs ();

	if (nogame)
	{
		SV_InitNoGame ();
		return;
	}

	use_kpx = (kp_extlimits_game && kp_extlimits_game->value != 0) ? true : false;

	// load a new game dll
	import.multicast = SV_Multicast;
	import.unicast = PF_Unicast;
	import.bprintf = SV_BroadcastPrintf;
	import.dprintf = PF_dprintf;
	import.cprintf = PF_cprintf;
	import.centerprintf = PF_centerprintf;
	import.error = PF_error;

	import.linkentity = SV_LinkEdict;
	import.unlinkentity = SV_UnlinkEdict;
	import.BoxEdicts = SV_AreaEdicts;
	import.trace = SV_Trace;
	import.pointcontents = SV_PointContents;
	import.setmodel = PF_setmodel;
	import.inPVS = PF_inPVS;
	import.inPHS = PF_inPHS;
	import.Pmove = Pmove;

	import.modelindex = SV_ModelIndex;
	import.soundindex = SV_SoundIndex;
	import.imageindex = SV_ImageIndex;
	import.skinindex = SV_SkinIndex;

	import.configstring = PF_Configstring;
	import.sound = PF_StartSound;
	import.positioned_sound = SV_StartSound;

	import.WriteChar = PF_WriteChar;
	import.WriteByte = PF_WriteByte;
	import.WriteShort = PF_WriteShort;
	import.WriteLong = PF_WriteLong;
	import.WriteFloat = PF_WriteFloat;
	import.WriteString = PF_WriteString;
	import.WritePosition = PF_WritePos;
	import.WriteDir = PF_WriteDir;
	import.WriteAngle = PF_WriteAngle;

	import.TagMalloc = Z_TagMalloc;
	import.TagFree = Z_Free;
	import.FreeTags = Z_FreeTags;

	import.cvar = Cvar_Get;
	import.cvar_set = Cvar_Set;
	import.cvar_forceset = Cvar_ForceSet;

	import.argc = Cmd_Argc;
	import.argv = Cmd_Argv;
	import.args = Cmd_Args;
	import.AddCommandString = Cbuf_AddText;

	import.DebugGraph = SCR_DebugGraph;
	import.SetAreaPortalState = CM_SetAreaPortalState;
	import.AreasConnected = CM_AreasConnected;

	import.GetObjectBounds = PF_GetObjectBounds;
	import.ClearObjectBoundsCached = PF_ClearObjectBoundsCached;
	import.StopRender = PF_StopRender;
	import.SaveCurrentGame = PF_SaveCurrentGame;

	if (use_kpx)
	{
		game_import_ex_t	import_ex;
		game_export_ex_t	*ge_ex;
		qboolean			found_ex = false;
		kpx_caps_t			caps;

		KPX_CapsInitExtended (&caps);
		svs.kpx_caps = caps;

		memset (&import_ex, 0, sizeof(import_ex));
		import_ex.apiversion = GAME_API_VERSION_KPX;
		import_ex.struct_size = (int)sizeof(import_ex);
		import_ex.base = import;
		import_ex.limits.max_edicts = (int)caps.max_edicts;
		import_ex.limits.max_models = (int)caps.max_models;
		import_ex.limits.max_sounds = (int)caps.max_sounds;
		import_ex.limits.max_images = (int)caps.max_images;
		import_ex.limits.max_lightflares = (int)caps.max_lightflares;
		import_ex.limits.max_juniors = (int)caps.max_juniors;
		import_ex.limits.max_clients = (int)caps.max_clients;
		import_ex.limits.max_object_bounds = KPX_DEFAULT_MAX_OBJECT_BOUNDS;
		import_ex.limits.coord_bits = (int)caps.coord_bits;
		import_ex.limits.cs_models = caps.cs_models;
		import_ex.limits.cs_sounds = caps.cs_sounds;
		import_ex.limits.cs_images = caps.cs_images;
		import_ex.limits.cs_modelskins = caps.cs_modelskins;
		import_ex.limits.cs_lights = caps.cs_lights;
		import_ex.limits.cs_items = caps.cs_items;
		import_ex.limits.cs_playerskins = caps.cs_playerskins;
		import_ex.limits.cs_lightflares = caps.cs_lightflares;
		import_ex.limits.cs_juniors = caps.cs_juniors;
		import_ex.limits.cs_general = caps.cs_general;
		import_ex.limits.max_configstrings = caps.max_configstrings;
		import_ex.PmoveEx = PmoveEx;

		ge_ex = (game_export_ex_t *)Sys_GetGameAPIEx (&import_ex, &found_ex);
		if (!found_ex)
		{
			Com_Printf ("kp_extlimits_game: game DLL does not export GetGameAPIEx (classic mod) - falling back to standard protocol %i.\n",
				PROTOCOL_VERSION);
			use_kpx = false;
		}
		else
		{
			int min_v4_size = (int)offsetof(game_export_ex_t, SetLevelMode);
			if (!ge_ex)
				Com_Error (ERR_DROP, "failed to load KPX game DLL");
			if (ge_ex->apiversion != GAME_API_VERSION_KPX || ge_ex->struct_size < min_v4_size)
			{
				Sys_UnloadGame ();
				Com_Error (ERR_DROP, "KPX game DLL is version %i (size %i), expected %i",
					ge_ex->apiversion, ge_ex->struct_size, GAME_API_VERSION_KPX);
			}
			svs.kpx_game_ex = true;
			svs.kpx_client_pmove_ex_offset = ge_ex->client_pmove_ex_offset;
			svs.kpx_ext_limits = import_ex.limits;
			svs.kpx_set_level_mode = (ge_ex->struct_size >= (int)sizeof(game_export_ex_t)) ? ge_ex->SetLevelMode : NULL;
			ge = &ge_ex->base;
		}
	}
	if (!use_kpx)
	{
		KPX_CapsInitStock (&svs.kpx_caps);
		svs.kpx_game_ex = false;
		svs.kpx_client_pmove_ex_offset = 0;
		svs.kpx_set_level_mode = NULL;
		memset (&svs.kpx_ext_limits, 0, sizeof(svs.kpx_ext_limits));

		ge = Sys_GetGameAPI (&import);
		if (!ge)
			Com_Error (ERR_DROP, "failed to load game DLL");
		if (ge->apiversion != GAME_API_VERSION)
			Com_Error (ERR_DROP, "game is version %i, not %i", ge->apiversion,
			GAME_API_VERSION);
	}

	Cvar_ForceSet ("g_features", "0");
	ge->Init ();

	// kpded2's game-feature extensions (server.h): the game sets g_features in its Init to the bits it uses
	svs.game_features = g_features ? ((int)g_features->value & SV_FEATURES) : 0;
	if (svs.game_features)
		Com_Printf ("Game features:%s%s%s%s\n",
			svs.game_features & GMF_CLIENTPOV ? " pov" : "", svs.game_features & GMF_WANT_ALL_DISCONNECTS ? " all-disconnects" : "",
			svs.game_features & GMF_CLIENTTEAM ? " team" : "", svs.game_features & GMF_CLIENTNOENTS ? " no-entities" : "");
	if (g_features && ((int)g_features->value & ~SV_FEATURES))
		Com_Printf ("Game features not supported by this server: %i\n", (int)g_features->value & ~SV_FEATURES);
}

