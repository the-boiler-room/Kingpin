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

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"
#include "sv_vote.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif

// As in Quake II 3.19: svs and sv live here (plus the *Index scratch name).
server_static_t	svs;				// persistant server info
server_t		sv;					// local server
char	index_name[MAX_QPATH];		// 64 bytes (written by the *Index functions)


/*
================
SV_AllocLevelBuffers / SV_FreeLevelBuffers
================
*/
void SV_FreeLevelBuffers (void)
{
	free (sv.models);
	sv.models = NULL;
	free (sv.configstrings);
	sv.configstrings = NULL;
	free (sv.baselines);
	sv.baselines = NULL;
	free (sv.multicast_buf);
	sv.multicast_buf = NULL;
	free (sv.objectbounds_names);
	sv.objectbounds_names = NULL;
	free (sv.objectbounds_index);
	sv.objectbounds_index = NULL;
	free (sv.objectbounds_refused);
	sv.objectbounds_refused = NULL;
	free (sv.dlnames);
	sv.dlnames = NULL;
	sv.num_dlnames = 0;
	free (sv.skins_full);
	sv.skins_full = NULL;
}

void SV_AllocLevelBuffers (qboolean kpx_active)
{
	kpx_caps_t	caps;
	int			cache_max;

	SV_FreeLevelBuffers ();
	if (kpx_active)
		KPX_CapsInitExtended (&caps);
	else
		KPX_CapsInitStock (&caps);

	sv.kpx_active = kpx_active;
	sv.kpx_caps = caps;

	sv.models = (struct cmodel_s **)calloc ((size_t)caps.max_models, sizeof(struct cmodel_s *));
	sv.configstrings = (char (*)[MAX_QPATH])calloc ((size_t)caps.max_configstrings, MAX_QPATH);
	sv.baselines = (entity_state_t *)calloc ((size_t)caps.max_edicts, sizeof(entity_state_t));
	sv.multicast_buf = (byte *)calloc ((size_t)caps.max_msglen, 1);
	cache_max = kpx_active ? (int)caps.max_models : 256;
	sv.objectbounds_names = (char (*)[MAX_QPATH])calloc ((size_t)cache_max, MAX_QPATH);
	sv.objectbounds_index = (int (*)[8])calloc ((size_t)cache_max, sizeof(int[8]));
	sv.objectbounds_refused = (qboolean *)calloc ((size_t)cache_max, sizeof(qboolean));
	sv.dlnames = (char (*)[MAX_QPATH])calloc ((size_t)caps.max_images, MAX_QPATH);
	sv.num_dlnames = 0;
	sv.skins_full = (qboolean *)calloc ((size_t)caps.max_models, sizeof(qboolean));

	if (!sv.models || !sv.configstrings || !sv.baselines || !sv.multicast_buf
		|| !sv.objectbounds_names || !sv.objectbounds_index || !sv.objectbounds_refused
		|| !sv.dlnames || !sv.skins_full)
	{
		Com_Error (ERR_FATAL, "SV_AllocLevelBuffers: out of memory");
	}
}

/*
================
SV_FindIndex

================
*/
static qboolean sv_kpx_load_overflow = false;

int SV_FindIndex (char *name, int start, int max, qboolean create)
{
	int		i;
	
	if (!name || !name[0])
		return 0;

	for (i=1 ; i<max && sv.configstrings[start+i][0] ; i++)
		if (!strcmp(sv.configstrings[start+i], name))
			return i;

	if (!create)
		return 0;

	if (i == max)
	{
		if (sv.state == ss_loading && !sv.kpx_active && svs.kpx_game_ex && svs.kpx_set_level_mode)
		{
			sv_kpx_load_overflow = true;
			return 0;
		}
		Com_Error (ERR_DROP, "*Index: overflow [%i]", start);
	}

	strncpy (sv.configstrings[start+i], name, MAX_QPATH - 1);
	sv.configstrings[start+i][MAX_QPATH - 1] = 0;

	if (sv.state != ss_loading)
	{	// send the update to everyone
		SZ_Clear (&sv.multicast);
		MSG_WriteChar (&sv.multicast, svc_configstring);
		MSG_WriteShort (&sv.multicast, start+i);
		MSG_WriteString (&sv.multicast, name);
		SV_Multicast (vec3_origin, MULTICAST_ALL_R);
	}

	return i;
}


/*
================
SV_IndexName

Copies the name the game library passes to a *Index function into index_name, lower case. A name that does not fit is
refused (NULL, which SV_FindIndex turns into index 0).
================
*/
static char *SV_IndexName (char *name)
{
	if (!name)
		return NULL;
	if (strlen (name) >= sizeof(index_name))
	{
		Com_Printf ("WARNING: name too long, no index: %.*s...\n", MAX_QPATH - 1, name);
		return NULL;
	}
	strcpy (index_name, name);
	kp_strlwr (index_name);
	return index_name;
}

int SV_ModelIndex (char *name)
{
	int		cs_base = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int		max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;
	char	*n = SV_IndexName (name);

	if (!n)
		return 0;
	if (sv.kpx_active && strcmp (n, KPX_RESERVED_PLAYER_MODEL_NAME) == 0)
		return KPX_RESERVED_PLAYER_MODEL_INDEX;
	return SV_FindIndex (n, cs_base, max_models, true);
}

int SV_SoundIndex (char *name)
{
	int		cs_base = sv.kpx_active ? sv.kpx_caps.cs_sounds : CS_SOUNDS;
	int		max_sounds = sv.kpx_active ? (int)sv.kpx_caps.max_sounds : MAX_SOUNDS;

	return SV_FindIndex (SV_IndexName (name), cs_base, max_sounds, true);
}

/*
================
SV_DownloadIndex

kpded2's download list (server.h, sv.dlnames): a file a game written for kpded2 names with imageindex while the level loads is offered
to connecting clients in the image configstrings, which every client downloads (SV_Configstrings_f; the image names follow at begin,
SV_Begin_f). Not: a type of file the game does not download (FS_DownloadAllowed: programs, scripts), files outside a directory, files in a PAK.
================
*/
static void SV_DownloadIndex (const char *name)
{
	int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	int		i;

	if (sv.state != ss_loading || !allow_download->value || !name[0] || !sv.dlnames)
		return;
	if (!FS_DownloadAllowed (name) || !strchr (name, '/'))
	{
		Com_Printf ("WARNING: %s will not be offered for download\n", name);
		return;
	}
	if (FS_LoadFile ((char *)name, NULL) > 0 && file_from_pak)
		return;		// every client has the PAKs it needs or downloads them first
	for (i = 0; i < sv.num_dlnames; i++)
		if (!strcmp (sv.dlnames[i], name))
			return;
	if (sv.num_dlnames == max_images)
	{
		Com_Printf ("WARNING: no room to offer %s for download\n", name);
		return;
	}
	strncpy (sv.dlnames[sv.num_dlnames], name, MAX_QPATH - 1);
	sv.dlnames[sv.num_dlnames][MAX_QPATH - 1] = 0;
	sv.num_dlnames++;
}

int SV_ImageIndex (char *name)
{
	int		cs_base = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	int		i;

	if (svs.game_features && name && name[0])
	{	// a game written for kpded2: imageindex makes an image only of "/pics/..." (every Kingpin image) and offers any file for
		// download
		if (!strchr (name + 1, '/') || !SV_IndexName (name))
			return 0;
		i = !strncmp (index_name, "/pics/", 6) ? SV_FindIndex (index_name, cs_base, max_images, true) : 0;
		SV_DownloadIndex (index_name[0] == '/' ? index_name + 1 : index_name);
		return i;
	}
	return SV_FindIndex (SV_IndexName (name), cs_base, max_images, true);
}

int SV_SkinIndex (int modelindex, char *name)
{
	char	*skins;
	int		i, len, slen;
	int		cs_models = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;
	int		cs_skins = sv.kpx_active ? sv.kpx_caps.cs_modelskins : CS_MODELSKINS;
	int		max_models = sv.kpx_active ? (int)sv.kpx_caps.max_models : MAX_MODELS;

	if (modelindex < 0 || modelindex >= max_models)
		Com_Error (ERR_DROP, "SV_SkinIndex: bad modelindex %i", modelindex);
	if (!name || !name[0])
		return 0;

	kp_strlwr (name);
	len = strlen (name);
	skins = sv.configstrings[cs_skins+modelindex];
	slen = strlen (skins);

	for (i=0 ; i<slen ; i+=len)
		if (!strncmp (skins+i, name, len))
			return i;

	if (slen + len >= MAX_QPATH)
	{
		if (sv.skins_full && !sv.skins_full[modelindex])
			Com_Printf ("WARNING: no room for skin %s of %s\n", name, sv.configstrings[cs_models+modelindex]);
		if (sv.skins_full)
			sv.skins_full[modelindex] = true;
		return 0;
	}

	strcat (skins, name);

	if (sv.state != ss_loading)
	{	// send the update to everyone
		SZ_Clear (&sv.multicast);
		MSG_WriteChar (&sv.multicast, svc_configstring);
		MSG_WriteShort (&sv.multicast, cs_skins+modelindex);
		MSG_WriteString (&sv.multicast, skins);
		MSG_WriteByte (&sv.multicast, len);
		SV_Multicast (vec3_origin, MULTICAST_ALL_R);
	}

	return i;
}


/*
================
SV_CreateBaseline

Entity baselines are used to compress the update messages
to the clients -- only the fields that differ from the
baseline will be transmitted
================
*/
void SV_CreateBaseline (void)
{
	edict_t			*svent;
	int				entnum;	

	for (entnum = 1; entnum < ge->num_edicts ; entnum++)
	{
		svent = EDICT_NUM(entnum);
		if (!svent->inuse)
			continue;
		if (!svent->s.modelindex && !svent->s.sound && !svent->s.effects)
			continue;
		svent->s.number = entnum;

		//
		// take current state as baseline
		//
		VectorCopy (svent->s.origin, svent->s.old_origin);
		sv.baselines[entnum] = svent->s;
	}
}


/*
=================
SV_CheckForSavegame
=================
*/
void SV_CheckForSavegame (void)
{
	char		name[MAX_OSPATH];
	FILE		*f;
	int			i;

	if (sv_noreload->value)
		return;

	if (Cvar_VariableValue ("deathmatch"))
		return;

	Com_sprintf (name, sizeof(name), "%s/kpx_save/current/%s.sav", FS_Gamedir(), sv.name);
	f = FS_fopen (name, "rb");
	if (!f)
		return;		// no savegame

	fclose (f);

	SV_ClearWorld ();

	// get configstrings and areaportals
	SV_ReadLevelFile ();

	if (!sv.loadgame)
	{	// coming back to a level after being in a different
		// level, so run it for ten seconds
		for (i=0 ; i<100 ; i++)
			ge->RunFrame ();
	}
}


/*
================
SV_SpawnServer

Change the server to a new map, taking all connected
clients along with it.

================
*/
/*
================
SV_CheckGamePaths 

The game DLL (its NavLib and MapCycleNext, the original and SDK builds alike) builds file names as basedir + "/" + game directory + "/navdata/" + map + ".nav"
and basedir + "/" + game directory + "/teammaps.lst" (or g_mapcycle_file) with strcpy / strcat into 64-byte stack buffers. A longer basedir
overwrote the stack and crashed the server at map load (reproduced: a dedicated server with a 109-character basedir, an access violation in the
game DLL's strcat called from its navigation file code). The engine cannot change the game DLL, so it refuses the map with one message instead.
================
*/
static void SV_CheckGamePaths (const char *map)
{
	static char		*vars[2] = { "basedir", "cddir" };
	const char		*game = Cvar_VariableString ("game"), *cycle = Cvar_VariableString ("g_mapcycle_file");
	int				i, g = game[0] ? (int)strlen (game) : 4, m = (int)strlen (map), tail;

	// the longest name built under basedir "/" gamedir: "/navdata/" MAP ".nav" (13 + map), "/teammaps.lst" (13), "/" g_mapcycle_file
	tail = m + 13;
	if (tail < 13)
		tail = 13;
	if (cycle[0] && (int)strlen (cycle) + 1 > tail)
		tail = (int)strlen (cycle) + 1;
	for (i = 0; i < 2; i++)
	{
		const char	*b = Cvar_VariableString (vars[i]);

		if (!b[0])
			continue;
		if ((int)strlen (b) + 1 + g + tail > 63)
			Com_Error (ERR_DROP, "%s is too long for the game DLL: \"%s\" has %i characters. The game builds %s/%s/navdata/%s.nav (and other file names) "
				"in 64-character buffers, so with this game directory and map %s may have at most %i characters. Start the server from the game folder "
				"without +set %s, or move the game to a shorter folder.", vars[i], b, (int)strlen (b), vars[i], game[0] ? game : "main", map, vars[i],
				63 - 1 - g - tail, vars[i]);
	}
}

sv_loadinfo_t	sv_loadinfo;		// the server half of a map load (qcommon.h)

/*
 * Check the first entity block (worldspawn) for an explicit mapper override:
 *   "kpx_only" "1"  (or "kpx_require" "1" / "kpx" "1")
 * Lets mappers mark maps whose dynamic target_spawners or scripted waves will
 * exceed stock Kingpin entity/resource limits at runtime even if the static BSP
 * fits inside stock bounds.
 */
static qboolean SV_EntityStringHasKPXFlag (const char *ents)
{
	char	*data = (char *)ents;
	char	*tok;
	char	key[256];

	if (!data || !data[0])
		return false;

	tok = COM_Parse (&data);
	if (!tok || tok[0] != '{')
		return false;

	while (data)
	{
		tok = COM_Parse (&data);
		if (!tok || !tok[0] || tok[0] == '}')
			break;
		strncpy (key, tok, sizeof(key) - 1);
		key[sizeof(key) - 1] = 0;

		tok = COM_Parse (&data);
		if (!tok || tok[0] == '}')
			break;

		if (!Q_stricmp (key, "kpx_only") || !Q_stricmp (key, "kpx_require") || !Q_stricmp (key, "kpx"))
		{
			if (atoi (tok) != 0)
				return true;
		}
	}
	return false;
}

static qboolean SV_MapRequiresKPX (server_state_t serverstate, const char **out_reason)
{
	if (out_reason)
		*out_reason = NULL;

	if (!svs.kpx_game_ex)
		return false;

	if (!svs.kpx_set_level_mode)
	{
		if (out_reason) *out_reason = "v4 game DLL without SetLevelMode";
		return true;
	}

	if (serverstate != ss_game)
		return false;

	if (sv_kpx_force && sv_kpx_force->value != 0.0f)
	{
		if (out_reason) *out_reason = "sv_kpx_force";
		return true;
	}

	if (maxclients && maxclients->value > MAX_CLIENTS)
	{
		if (out_reason) *out_reason = "maxclients > 256";
		return true;
	}

	if (CM_IsQBSP ())
	{
		if (out_reason) *out_reason = "QBSP extended map";
		return true;
	}

	/*
	 * Do NOT auto-promote on CM_WorldBounds() exceeding +-4095: CMod_LoadSubmodels
	 * pads bounds by +-1.0f and 160+ retail/community IBSP v38 maps (including 12
	 * live Crash maps such as bom_dukeburger_b56) have +-4096 skyboxes or sentinel
	 * dmodel[0] bounds while playing cleanly on Protocol 32. Genuine extended-world
	 * maps promote via CM_IsQBSP(), worldspawn kpx_only, inline/area limits, or
	 * runtime precache/edict overflow.
	 */

	if (CM_NumInlineModels () >= MAX_MODELS - 2)
	{
		if (out_reason) *out_reason = "inline brush models >= 254";
		return true;
	}

	if (CM_NumAreas () > MAX_MAP_AREAS)
	{
		if (out_reason) *out_reason = "BSP areas > 256";
		return true;
	}

	if (SV_EntityStringHasKPXFlag (CM_EntityString ()))
	{
		if (out_reason) *out_reason = "worldspawn kpx_only";
		return true;
	}

	return false;
}

void SV_SpawnServer (char *server, char *spawnpoint, server_state_t serverstate, qboolean attractloop, qboolean loadgame)
{
	unsigned	checksum;
	int			airaccel;
	double		t1;
	cmodel_t	*world_cm;
	char		mapfile[MAX_QPATH];
	qboolean	level_kpx;
	const char	*kpx_reason = NULL;
	int			pass;
	static const char	*kinds[] = { "dead", "loading", "game", "cinematic", "demo", "pic" };

	// the server half of the map load, for the client's one map.load event (sv_loadinfo, qcommon.h); the
	// phases are debug progress markers (the crash report's ring shows how far a load got)
	SV_Vote_Reset ();
	memset (&sv_loadinfo, 0, sizeof(sv_loadinfo));
	Com_sprintf (sv_loadinfo.map, sizeof(sv_loadinfo.map), "%s", server);
	sv_loadinfo.kind = (unsigned)serverstate < 6 ? kinds[serverstate] : "?";
	sv_loadinfo.savegame = loadgame ? 1 : 0;
	sv_loadinfo.t_begin = KPLog_Time ();
	sv_loadinfo.warn0 = KPLog_Count (LL_WARN);
	sv_loadinfo.err0 = KPLog_Count (LL_ERROR);
	KPLOG (LA_MAP, LL_DEBUG, "map.begin", "map=%s kind=%s", KPLog_Q (server), sv_loadinfo.kind);

	if (serverstate == ss_game)
		SV_CheckGamePaths (server);
	if (attractloop)
		Cvar_Set ("paused", "0");

	Com_Printf ("------- Server Initialization -------\n");

	Com_DPrintf ("SpawnServer: %s\n",server);
	if (sv.demofile)
	{
		extern void SV_DemoFreeIndex (void);
		fclose (sv.demofile);
		sv.demofile = NULL;
		SV_DemoFreeIndex ();
	}

	svs.spawncount++;		// any partially connected client will be
							// restarted
	sv.state = ss_dead;
	Com_SetServerState (sv.state);

	// Load collision map first so we can auto-detect whether this level requires
	// PROTOCOL_KPX or can be served to both legacy and KPX clients over Protocol 32.
	if (serverstate != ss_game)
	{
		mapfile[0] = 0;
		world_cm = CM_LoadMap ("", false, &checksum);	// no real map
	}
	else
	{
		Com_sprintf (mapfile, sizeof(mapfile), "maps/%s.bsp", server);
		world_cm = CM_LoadMap (mapfile, false, &checksum);
	}

	t1 = KPLog_Time ();
	sv_loadinfo.collision_ms = (int)((t1 - sv_loadinfo.t_begin) * 1000.0 + 0.5);
	sv_loadinfo.brush_models = CM_NumInlineModels ();
	KPLOG (LA_MAP, LL_DEBUG, "map.collision", "ms=%d", sv_loadinfo.collision_ms);

	level_kpx = SV_MapRequiresKPX (serverstate, &kpx_reason);

	for (pass = 0; pass < 2; pass++)
	{
		int i;
		int cs_models_base;

		sv_kpx_load_overflow = false;

		if (svs.kpx_game_ex && svs.kpx_set_level_mode)
			svs.kpx_set_level_mode (level_kpx, level_kpx ? &svs.kpx_ext_limits : NULL);

		// wipe the entire per-level structure (freeing any previous dynamic buffers first)
		SV_FreeLevelBuffers ();
		memset (&sv, 0, sizeof(sv));
		SV_AllocLevelBuffers (level_kpx);
		svs.realtime = 0;
		sv.loadgame = loadgame;
		sv.attractloop = attractloop;

		// save name for levels that don't set message
		strcpy (sv.configstrings[CS_NAME], server);
		SZ_Init (&sv.multicast, sv.multicast_buf, (int)sv.kpx_caps.max_msglen);

		// Reserve slot 255 in CS_MODELS under KPX for custom player models
		if (sv.kpx_active && sv.kpx_caps.max_models > KPX_RESERVED_PLAYER_MODEL_INDEX)
			strcpy (sv.configstrings[sv.kpx_caps.cs_models + KPX_RESERVED_PLAYER_MODEL_INDEX], KPX_RESERVED_PLAYER_MODEL_NAME);

		strcpy (sv.name, server);
		cs_models_base = sv.kpx_active ? sv.kpx_caps.cs_models : CS_MODELS;

		// leave slots at start for clients only
		for (i=0 ; i<maxclients->value ; i++)
		{
			// needs to reconnect
			if (svs.clients[i].state > cs_connected)
				svs.clients[i].state = cs_connected;
			svs.clients[i].lastframe = -1;
			svs.clients[i].spawn_stage = spawn_none;
			svs.clients[i].spawn_sent = 0;
		}

		sv.time = 1000;

		strcpy (sv.name, server);
		strcpy (sv.configstrings[CS_NAME], server);

		if (serverstate == ss_game)
		{
			strncpy (sv.configstrings[cs_models_base+1], mapfile, MAX_QPATH - 1);
			sv.configstrings[cs_models_base+1][MAX_QPATH - 1] = 0;
		}
		sv.models[1] = world_cm;
#ifdef KP_OPTIONAL_RAGDOLL
		rd_joy_server_spawn (sv.configstrings[cs_models_base+1]);
#endif
		Com_sprintf (sv.configstrings[CS_MAPCHECKSUM], MAX_QPATH,
			"%i", checksum);

		airaccel = 121;

		Com_sprintf (sv.configstrings[CS_AIRACCEL], MAX_QPATH,
			"%i", airaccel);

		//
		// clear physics interaction links
		//
		SV_ClearWorld ();

		for (i=1 ; i< CM_NumInlineModels() ; i++)
		{
			int slot = (sv.kpx_active && (i + 1) >= KPX_RESERVED_PLAYER_MODEL_INDEX) ? (i + 2) : (i + 1);
			if (slot >= (int)sv.kpx_caps.max_models)
				Com_Error (ERR_DROP, "SV_SpawnServer: inline brush model %i exceeds max_models %u", i, sv.kpx_caps.max_models);
			Com_sprintf (sv.configstrings[cs_models_base+slot], MAX_QPATH,
				"*%i", i);
			sv.models[slot] = CM_InlineModel (sv.configstrings[cs_models_base+slot]);
		}

		//
		// spawn the rest of the entities on the map
		//

		// precache and static commands can be issued during
		// map initialization
		sv.state = ss_loading;
		Com_SetServerState (sv.state);

		// load and spawn all other entities
		SV_ItemTimers_Reset ();
		ge->SpawnEntities ( sv.name, CM_EntityString(), spawnpoint );

		// run two frames to allow everything to settle
		ge->RunFrame ();
		ge->RunFrame ();

		// If a map without kpx_only overflowed stock model/sound/image/edict limits
		// during SpawnEntities, automatically promote this map to PROTOCOL_KPX and retry once.
		if (!level_kpx && svs.kpx_game_ex && svs.kpx_set_level_mode
			&& (sv_kpx_load_overflow || ge->num_edicts > MAX_EDICTS))
		{
			Com_Printf ("SV_SpawnServer: '%s' exceeded stock limits during spawn (edicts=%i) - promoting to KPX Protocol %i.\n",
				server, ge->num_edicts, PROTOCOL_KPX);
			level_kpx = true;
			kpx_reason = "spawn limits exceeded";
			continue;
		}
		break;
	}

	if (sv.kpx_active)
		Com_Printf ("SV_SpawnServer: '%s' using KPX Protocol %i (%s)\n",
			server, PROTOCOL_KPX, kpx_reason ? kpx_reason : "extended limits");
	else if (svs.kpx_game_ex && serverstate == ss_game)
		Com_Printf ("SV_SpawnServer: '%s' using legacy-compatible Protocol %i (all clients welcome)\n",
			server, PROTOCOL_VERSION);

	// all precaches are complete
	sv.state = serverstate;
	Com_SetServerState (sv.state);
	if (sv.state == ss_game)
	{
		SV_ItemTimers_RunFrame ();
		SV_Vote_OnMapLoaded ();
	}
	
	// create a baseline for more efficient communications
	SV_CreateBaseline ();

	// check for a savegame
	SV_CheckForSavegame ();

#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_server_boundary (sv.framenum);
#endif

	// set serverinfo variable
	Cvar_FullSet ("mapname", sv.name, CVAR_SERVERINFO | CVAR_NOSET);
	Cvar_FullSet ("kpx", sv.kpx_active ? "1" : "0", CVAR_SERVERINFO | CVAR_NOSET);

	sv_loadinfo.t_end = KPLog_Time ();
	sv_loadinfo.entities_ms = (int)((sv_loadinfo.t_end - t1) * 1000.0 + 0.5);
	sv_loadinfo.edicts = ge->num_edicts;
	sv_loadinfo.valid = 1;
	KPLOG (LA_MAP, LL_DEBUG, "map.entities", "ms=%d", sv_loadinfo.entities_ms);

	{
		extern void SV_AutoRecordOnMapStart (void);
		SV_AutoRecordOnMapStart ();
	}

	Com_Printf ("-------------------------------------\n");
}

/*
==============
SV_InitGame

A brand new game has been started; nogame is for a cinematic, a demo or a picture (SV_InitGameProgs)
==============
*/
void SV_InitGame (qboolean nogame)
{
	edict_t	*ent;
	int		i;
	cvar_t	*ip;
	char	idmaster[32];
	cvar_t	*port;

	if (svs.initialized)
	{
		// cause any connected clients to reconnect
		SV_Shutdown ("Server restarted\n", true);
	}
	else
	{
		// make sure the client is down
		CL_Drop ();
		SCR_BeginLoadingPlaque ();
	}

	// get any latched variable changes (maxclients, etc)
	Cvar_GetLatchedVars ();

	svs.initialized = true;

	if (Cvar_VariableValue ("coop") && Cvar_VariableValue ("deathmatch"))
	{
		Com_Printf("Deathmatch and Coop both set, disabling Coop\n");
		Cvar_FullSet ("coop", "0",  CVAR_SERVERINFO | CVAR_LATCH);
	}

	// dedicated servers are can't be single player and are usually DM
	// so unless they explicity set coop, force it to deathmatch
	if (dedicated->value)
	{
		if (!Cvar_VariableValue ("coop"))
			Cvar_FullSet ("deathmatch", "1",  CVAR_SERVERINFO | CVAR_LATCH);
	}

	// init clients
	{
		int ext_on = (kp_extlimits_game && kp_extlimits_game->value != 0) ? 1 : 0;
		int cap_clients = ext_on ? KPX_DEFAULT_MAX_CLIENTS : MAX_CLIENTS;
		int ents_per_frame;
		int mc;

		if (Cvar_VariableValue ("deathmatch"))
		{
			if (maxclients->value <= 1)
				Cvar_FullSet ("maxclients", "8", CVAR_SERVERINFO | CVAR_LATCH);
			else if (maxclients->value > cap_clients)
				Cvar_FullSet ("maxclients", va("%i", cap_clients), CVAR_SERVERINFO | CVAR_LATCH);
		}
		else if (Cvar_VariableValue ("coop"))
		{
			if (maxclients->value <= 1 || maxclients->value > cap_clients)
				Cvar_FullSet ("maxclients", "4", CVAR_SERVERINFO | CVAR_LATCH);
			if (!sv.attractloop && !dedicated->value)
				Sys_CopyProtect ();
		}
		else	// non-deathmatch, non-coop is one player
		{
			Cvar_FullSet ("maxclients", "1", CVAR_SERVERINFO | CVAR_LATCH);
			if (!sv.attractloop)
				Sys_CopyProtect ();
		}

		mc = (int)maxclients->value;
		if (mc < 1)
			mc = 1;
		ents_per_frame = ext_on ? ((mc > 64) ? 128 : 256) : 64;

		SV_StepClientRand ();
		svs.spawncount = SV_Rand ();
		svs.clients = Z_Malloc (sizeof(client_t)*mc);
		svs.num_client_entities = mc * UPDATE_BACKUP * ents_per_frame;
		/* E-10: In SP/small-coop with kp_extlimits_game 1, match client cl_parse_entities (32768)
		 * so dense 16K QBSP levels do not wrap snapshot entity storage within UPDATE_BACKUP frames. */
		if (ext_on && svs.num_client_entities < 32768)
			svs.num_client_entities = 32768;
		svs.client_entities = Z_Malloc (sizeof(entity_state_t)*svs.num_client_entities);
	}

	// init network stuff
	NET_Config ( (maxclients->value > 1) );

	if (maxclients->value > 1)
	{
		ip = Cvar_Get ("ip", "localhost", CVAR_NOSET);
		port = Cvar_Get ("port", va("%i", 31510), CVAR_NOSET);
		if (public_server->value)
		{
			if (SV_GameSpyInit ((int)port->value - 10, ip->string))
			{

	// heartbeats will always be sent to the id master
	svs.last_heartbeat = -99999;		// send immediately
	Com_sprintf(idmaster, sizeof(idmaster), "master.gamespy.com:%i", PORT_MASTER);
	NET_StringToAdr (idmaster, &master_adr[0]);
			}
		}
	}

	// init game
	SV_InitGameProgs (nogame);
	for (i=0 ; i<maxclients->value ; i++)
	{
		ent = EDICT_NUM(i+1);
		ent->s.number = i+1;
		svs.clients[i].edict = ent;
		memset (&svs.clients[i].lastcmd, 0, sizeof(svs.clients[i].lastcmd));
	}
}


/*
======================
SV_MapState

The server state a map name asks for: a cinematic, demo or picture by its extension (in any case), else a game
======================
*/
static server_state_t SV_MapState (char *level)
{
	int		l = strlen (level);

	if (l > 4)
	{
		char	*ext = level + l - 4;

		if (!Q_stricmp (ext, ".cin"))
			return ss_cinematic;
		if (!Q_stricmp (ext, ".dm2"))
			return ss_demo;
		if (!Q_stricmp (ext, ".pcx") || !Q_stricmp (ext, ".tga"))
			return ss_pic;
	}
	return ss_game;
}

/*
======================
SV_Map

  the full syntax is:

  map [*]<map>$<startspot>+<nextserver>

command from the console or progs.
Map can also be a.cin, .pcx, or .dm2 file
Nextserver is used to allow a cinematic to play, then proceed to
another level:

	map tram.cin+jail_e3

A cinematic, a demo or a picture runs without the game library, so the game is started again (SV_InitGame) when
the new map is of the other kind than the one the server is running.
======================
*/
void SV_Map (qboolean attractloop, char *levelstring, qboolean loadgame)
{
	char	level[MAX_QPATH];
	char	*ch;
	char	spawnpoint[MAX_QPATH];
	server_state_t	state;

	sv.loadgame = loadgame;
	sv.attractloop = attractloop;

	Com_sprintf (level, sizeof(level), "%s", levelstring);

	// if there is a + in the map, set nextserver to the remainder
	ch = strstr(level, "+");
	if (ch)
	{
		*ch = 0;
			Cvar_Set ("nextserver", va("gamemap \"%s\"", ch+1));
	}
	else
		Cvar_Set ("nextserver", "");

	// if there is a $, use the remainder as a spawnpoint
	ch = strstr(level, "$");
	if (ch)
	{
		*ch = 0;
		strcpy (spawnpoint, ch+1);
	}
	else
		spawnpoint[0] = 0;

	// skip the end-of-unit flag if necessary
	if (level[0] == '*')
		memmove (level, level + 1, strlen (level + 1) + 1);	// the strings overlap

	state = SV_MapState (level);

	if (!sv.loadgame && (sv.state == ss_dead || SV_GameLoaded () != (state == ss_game)))
		SV_InitGame (state != ss_game);

	SCR_BeginLoadingPlaque ();			// for local system
	SV_BroadcastCommand ("changing\n");
	if (state == ss_game)
		SV_SendClientMessages ();
	SV_SpawnServer (level, spawnpoint, state, attractloop, loadgame);
	if (state == ss_game)
		Cbuf_CopyToDefer ();

	SV_BroadcastCommand ("reconnect\n");
}


/*
================
SV_CopyConfigstrings

Copies the configstring table of the server running in this process into dest: what the client playing on it (single
player) takes in place of the configstrings one by one. False when no server runs.
================
*/
qboolean SV_CopyConfigstrings (char dest[MAX_CONFIGSTRINGS][MAX_QPATH])
{
	if (sv.state == ss_dead || !sv.configstrings || sv.kpx_active)
		return false;
	memcpy (dest, sv.configstrings, MAX_CONFIGSTRINGS * MAX_QPATH);
	return true;
}
