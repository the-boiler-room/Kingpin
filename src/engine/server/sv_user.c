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
// sv_user.c -- server code for moving users

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"
#include "sv_vote.h"
#include "../qcommon/kpx_version.h"

edict_t	*sv_player;
char	sv_demopath[MAX_OSPATH];

/*
============================================================

USER STRINGCMD EXECUTION

sv_client and sv_player will be valid.
============================================================
*/

/*
==================
SV_BeginDemoServer
==================
*/
void SV_BeginDemoserver (void)
{
	char		name[MAX_OSPATH];
	extern void	SV_DemoResetIndex (void);
	int			length = 0;

	if (sv.demofile)
		return;		// multi-map demo: keep streaming from the open demo file

	if (sv_demopath[0])
	{
		Com_sprintf (name, sizeof(name), "%s", sv_demopath);
		sv.demofile = FS_fopen (name, "rb");
		length = sv.demofile ? FS_filelength (sv.demofile) : 0;
	}
	else if (!Q_strncasecmp (sv.name, "kpx_demos/", 10) || !Q_strncasecmp (sv.name, "demos/", 6))
	{
		Com_sprintf (name, sizeof(name), "%s", sv.name);
		length = FS_FOpenFile (name, &sv.demofile, 1);
	}
	else
	{
		Com_sprintf (name, sizeof(name), "kpx_demos/%s", sv.name);
		length = FS_FOpenFile (name, &sv.demofile, 0);
		if (!sv.demofile)
		{
			Com_sprintf (name, sizeof(name), "demos/%s", sv.name);
			length = FS_FOpenFile (name, &sv.demofile, 1);
		}
	}
	if (!sv.demofile)
		Com_Error (ERR_DROP, "Couldn't open %s\n", name);
	SV_DemoResetIndex ();
	SV_DemoBegin (length);
}

/*
================
SV_New_f

Sends the first message from the server to a connected client.
This will be sent on the initial connection and upon each server load.
================
*/
void SV_New_f (void)
{
	char		*gamedir;
	int			playernum;
	edict_t		*ent;

	Com_DPrintf ("New() from %s\n", sv_client->name);

	if (sv_client->state != cs_connected)
	{
		Com_Printf ("New not valid -- already spawned\n");
		return;
	}

	// demo servers just dump the file message
	if (sv.state == ss_demo)
	{
		SV_BeginDemoserver ();
		return;
	}

	// Per-map protocol negotiation: legacy maps run Protocol 32 (all clients welcome),
	// while KPX-only maps upgrade KPX-capable clients to PROTOCOL_KPX and cleanly inform
	// legacy clients where to get KPX instead of crashing or hanging.
	if (sv.kpx_active && !sv_client->kpx_capable)
	{
		SV_ClientPrintf (sv_client, PRINT_HIGH,
			"This map (%s) requires KPX (Kingpin Extended Limits, Protocol %i).\n"
			"Get KPX at %s (or select Full KPX in the KPX launcher).\n",
			sv.name, PROTOCOL_KPX, KPX_UPDATE_SITE_URL);
		SV_DropClient (sv_client);
		Netchan_Transmit (&sv_client->netchan, 0, NULL);
		return;
	}
	{
		int want_proto = (sv.kpx_active && sv_client->kpx_capable) ? PROTOCOL_KPX : PROTOCOL_VERSION;
		if (sv_client->protocol != want_proto)
		{
			int dgram_sz = (want_proto == PROTOCOL_KPX) ? (int)sv.kpx_caps.max_msglen : MAX_MSGLEN;
			byte *new_buf = (byte *)calloc (1, (size_t)dgram_sz);
			if (!new_buf)
				Com_Error (ERR_FATAL, "SV_New_f: out of memory");
			free (sv_client->datagram_buf);
			sv_client->datagram_buf = new_buf;
			SZ_Init (&sv_client->datagram, sv_client->datagram_buf, dgram_sz);
			sv_client->datagram.allowoverflow = true;
			sv_client->protocol = want_proto;
			if (want_proto == PROTOCOL_KPX)
				Netchan_EnableKPX (&sv_client->netchan, (int)sv.kpx_caps.max_msglen);
			else
				Netchan_FreeKPX (&sv_client->netchan);
		}
	}

	//
	// serverdata needs to go over for all types of servers
	// to make sure the protocol is right, and to set the gamedir
	//
	gamedir = Cvar_VariableString ("gamedir");

	// send the serverdata
	MSG_WriteByte (&sv_client->netchan.message, svc_serverdata);
	MSG_WriteLong (&sv_client->netchan.message, sv_client->protocol ? sv_client->protocol : PROTOCOL_VERSION);
	if (sv_client->protocol == PROTOCOL_KPX)
		KPX_WriteCaps (&sv_client->netchan.message, &sv.kpx_caps);
	MSG_WriteLong (&sv_client->netchan.message, svs.spawncount);
	MSG_WriteByte (&sv_client->netchan.message, sv.attractloop);
	MSG_WriteString (&sv_client->netchan.message, gamedir);

	if (sv.state == ss_cinematic || sv.state == ss_pic)
		playernum = -1;
	else
		playernum = sv_client - svs.clients;
	MSG_WriteShort (&sv_client->netchan.message, playernum);

	// send full levelname
	MSG_WriteString (&sv_client->netchan.message, sv.configstrings[CS_NAME]);

	// a client that sent the connect word "snp" (kpded2) is told that its position is rounded to the nearest eighth
	if (sv_client->snapfix)
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, "\x7fp snp\n");
	}

	//
	// game server
	// 
	if (sv.state == ss_game)
	{
		// set up the entity for the client
		ent = EDICT_NUM(playernum+1);
		ent->s.number = playernum+1;
		sv_client->edict = ent;
		memset (&sv_client->lastcmd, 0, sizeof(sv_client->lastcmd));

		// begin fetching configstrings
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("cmd configstrings %i 0\n",svs.spawncount) );
	}

}

/*
==================
SV_Configstrings_f
==================
*/
void SV_Configstrings_f (void)
{
	int			start;
	int			max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
	int			cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int			max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	int			limit = (sv_client->protocol == PROTOCOL_KPX) ? (KPX_MAX_MSGLEN / 2) : (MAX_MSGLEN / 2);

	Com_DPrintf ("Configstrings() from %s\n", sv_client->name);

	if (sv_client->state != cs_connected)
	{
		Com_Printf ("configstrings not valid -- already spawned\n");
		return;
	}

	// handle the case of a level changing while a client was connecting
	if ( atoi(Cmd_Argv(1)) != svs.spawncount )
	{
		Com_Printf ("SV_Configstrings_f from different level\n");
		SV_New_f ();
		return;
	}

	// Kingpin: single player hands the client in this process the configstring table by pointer (only in Protocol 32
	// fixed layout). The message carries 32 bits, so where a pointer is wider the configstrings are sent one by one.
#if UINTPTR_MAX == 0xffffffffu
	if (!deathmatch->value && !dedicated->value && sv_client->protocol != PROTOCOL_KPX
		&& NET_IsLocalAddress (sv_client->netchan.remote_address))
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_configstring_pointer);
		MSG_WriteLong (&sv_client->netchan.message, (int)sv.configstrings);
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("cmd baselines %i 0\n",svs.spawncount) );
		return;
	}
#endif

	start = atoi(Cmd_Argv(2));
	if (start < 0 || start > max_cs)
	{
		Com_Printf ("SV_Configstrings_f: bad start %i from %s\n", start, sv_client->name);
		return;
	}

	// write a packet full of data

	while ( sv_client->netchan.message.cursize < limit 
		&& start < max_cs)
	{
		if (sv.num_dlnames && sv.dlnames && start >= cs_images && start < cs_images + max_images)
		{	// kpded2's download list (SV_DownloadIndex) in place of the image names, which follow at begin (SV_Begin_f)
			if (start - cs_images >= sv.num_dlnames)
			{
				start = cs_images + max_images;
				continue;
			}
			MSG_WriteByte (&sv_client->netchan.message, svc_configstring);
			MSG_WriteShort (&sv_client->netchan.message, start);
			MSG_WriteString (&sv_client->netchan.message, sv.dlnames[start - cs_images]);
			start++;
			continue;
		}
		if (sv.configstrings[start][0])
		{
			MSG_WriteByte (&sv_client->netchan.message, svc_configstring);
			MSG_WriteShort (&sv_client->netchan.message, start);
			MSG_WriteString (&sv_client->netchan.message, sv.configstrings[start]);
		}
		start++;
	}

	// send next command

	if (start == max_cs)
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("cmd baselines %i 0\n",svs.spawncount) );
	}
	else
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("cmd configstrings %i %i\n",svs.spawncount, start) );
	}
}

/*
==================
SV_Baselines_f
==================
*/
void SV_Baselines_f (void)
{
	int		start;
	int		max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	int		limit = (sv_client->protocol == PROTOCOL_KPX) ? (KPX_MAX_MSGLEN / 2) : (MAX_MSGLEN / 2);
	int		prev_proto;
	entity_state_t	nullstate;
	entity_state_t	*base;

	Com_DPrintf ("Baselines() from %s\n", sv_client->name);

	if (sv_client->state != cs_connected)
	{
		Com_Printf ("baselines not valid -- already spawned\n");
		return;
	}
	
	// handle the case of a level changing while a client was connecting
	if ( atoi(Cmd_Argv(1)) != svs.spawncount )
	{
		Com_Printf ("SV_Baselines_f from different level\n");
		SV_New_f ();
		return;
	}
	
	start = atoi(Cmd_Argv(2));
	if (start < 0 || start > max_edicts)
	{
		Com_Printf ("SV_Baselines_f: bad start %i from %s\n", start, sv_client->name);
		return;
	}

	memset (&nullstate, 0, sizeof(nullstate));

	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (sv_client->protocol);

	// write a packet full of data

	while ( sv_client->netchan.message.cursize < limit
		&& start < max_edicts)
	{
		base = &sv.baselines[start];
		if (base->modelindex || base->sound || base->effects)
		{
			MSG_WriteByte (&sv_client->netchan.message, svc_spawnbaseline);
			MSG_WriteDeltaEntity (&nullstate, base, &sv_client->netchan.message, true, true, 0, 100);
		}
		start++;
	}

	MSG_SetWriteProtocol (prev_proto);

	// send next command

	if (start == max_edicts)
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("precache %i\n", svs.spawncount) );
	}
	else
	{
		MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
		MSG_WriteString (&sv_client->netchan.message, va("cmd baselines %i %i\n",svs.spawncount, start) );
	}
}

/*
==================
SV_Begin_f
==================
*/
void SV_Begin_f (void)
{
	Com_DPrintf ("Begin() from %s\n", sv_client->name);

	// handle the case of a level changing while a client was connecting
	if ( atoi(Cmd_Argv(1)) != svs.spawncount )
	{
		if (sv.demofile)
			return;
		Com_Printf ("SV_Begin_f from different level\n");
		SV_New_f ();
		return;
	}

	// kpded2's download list took the place of the image names (SV_Configstrings_f): the real ones go out first, a packet at a
	// time ("cmd begin <spawncount> <next>")
	if (sv.num_dlnames && sv_client->state == cs_connected)
	{
		int		cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
		int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
		int		limit = (sv_client->protocol == PROTOCOL_KPX) ? (KPX_MAX_MSGLEN / 2) : (MAX_MSGLEN / 2);
		int		start = Cmd_Argc () > 2 ? atoi (Cmd_Argv (2)) : 0;
		int		size0 = sv_client->netchan.message.cursize;

		if (start < 0)
			start = 0;
		while (sv_client->netchan.message.cursize < limit && start < max_images)
		{
			if (sv.configstrings[cs_images + start][0] || start < sv.num_dlnames)
			{
				MSG_WriteByte (&sv_client->netchan.message, svc_configstring);
				MSG_WriteShort (&sv_client->netchan.message, cs_images + start);
				MSG_WriteString (&sv_client->netchan.message, sv.configstrings[cs_images + start]);
			}
			start++;
		}
		// another round trip also after the last batch, so that ClientBegin writes to an empty message
		if (start < max_images || sv_client->netchan.message.cursize != size0)
		{
			MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
			MSG_WriteString (&sv_client->netchan.message, va ("cmd begin %i %i\n", svs.spawncount, start));
			return;
		}
	}
	sv_client->state = cs_spawned;
	SV_AutoRecordCheckHumans ();

	// call the game begin function
	ge->ClientBegin (sv_player);
	SV_Vote_ClientBegin (sv_client);
	SV_SendKPXOptionsToClient (sv_client);
	SV_ItemTimers_SyncClient (sv_client);

	/* One-time tasteful KPX upgrade notice for legacy clients joining multiplayer KPX servers */
	if (sv_kpx_advertise && sv_kpx_advertise->value != 0.0f &&
		(dedicated->value || (maxclients && maxclients->value > 1)) &&
		!sv_client->kpx_capable && !sv_client->vote_proto && !sv_client->kpx_opts_proto && !sv_client->kpx_advertised)
	{
		sv_client->kpx_advertised = true;
		SV_ClientPrintf (sv_client, PRINT_HIGH,
			"\n[KPX] This server supports Kingpin Extended (KPX): dynamic shadow flashlight,\n"
			"[KPX] reload animations, GUI voting (F4), and extended maps.\n"
			"[KPX] Upgrade free at: %s\n\n",
			KPX_UPDATE_SITE_URL);
	}

	Cbuf_InsertFromDefer ();
}

//=============================================================================

// Kingpin chunked download (1K blocks, optional reliable "nextdl2" path)
void SV_NextDownloadChunk_f (void)
{
	int		size;
	int		r;
	char	*s;
	int		chunk;
	sizebuf_t	*msgm;
	int		unreliable;

	if (!sv_client->download)
		return;

	if (!strcmp (Cmd_Argv(0), "nextdl2"))
	{
		s = Cmd_Argv(1);
		if (!s || !*s)
			return;
		chunk = atoi (s);
		if (chunk < 0 || chunk > sv_client->downloadsize / 1024)
			return;		// not a position in the file
		unreliable = 0;
		msgm = &sv_client->netchan.message2;
	}
	else
	{
		chunk = sv_client->downloadcount / 1024;
		unreliable = 1;
		msgm = &sv_client->netchan.message;
	}

	sv_client->downloadcount = chunk * 1024;

	r = sv_client->downloadsize - sv_client->downloadcount;
	if (r > 1024)
		r = 1024;

	MSG_WriteByte (msgm, svc_pushdownload);
	MSG_WriteShort (msgm, r);
	MSG_WriteLong (msgm, sv_client->downloadsize);
	MSG_WriteLong (msgm, sv_client->downloadid);
	MSG_WriteLong (msgm, chunk);

	sv_client->downloadcount += r;
	size = sv_client->downloadsize;
	if (!size)
		size = 1;
	SZ_Write (msgm, sv_client->download + sv_client->downloadcount - r, r);

	if (!unreliable)
	{
		Netchan_Transmit (&sv_client->netchan, sv_client->netchan.message2.cursize, sv_client->netchan.message2_buf);
		SZ_Clear (&sv_client->netchan.message2);
	}

	if (sv_client->downloadcount != sv_client->downloadsize)
		return;

	FS_FreeFile (sv_client->download);
	sv_client->download = NULL;
}

/*
==================
SV_NameInDir

True when the file name starts with the directory name (the whole of dir, "maps/" for instance).
==================
*/
static qboolean SV_NameInDir (const char *name, const char *dir)
{
	return strncmp (name, dir, strlen (dir)) == 0;
}

/*
==================
SV_BeginDownload5_f

Kingpin "download" variant with a third (resume offset in KB) argument; the
second argument is stored in the Kingpin client_t member.
==================
*/
void SV_BeginDownload5_f (void)
{
	char	*name;
	int		offset = 0;
	int		kpval;

	name = Cmd_Argv(1);
	kpval = atoi(Cmd_Argv(2));

	if (Cmd_Argc() > 3)
		offset = atoi(Cmd_Argv(3));		// in KB

	if (!FS_DownloadAllowed (name) || !allow_download->value
		|| *name == '.'
		|| *name == '/'
		|| name[strlen(name)-1] == '/'
		|| (SV_NameInDir (name, "players/") && !allow_download_players->value)
		|| (SV_NameInDir (name, "models/") && !allow_download_models->value)
		|| (SV_NameInDir (name, "sound/") && !allow_download_sounds->value)
		|| (SV_NameInDir (name, "music/") && !allow_download_sounds->value)
		|| (SV_NameInDir (name, "maps/") && !allow_download_maps->value)
		|| !strstr (name, "/") )
	{
		MSG_WriteByte (&sv_client->netchan.message, 24 /* Kingpin svc_download */);
		MSG_WriteShort (&sv_client->netchan.message, -1);
		MSG_WriteByte (&sv_client->netchan.message, 0);
		return;
	}

	if (sv_client->download)
		FS_FreeFile (sv_client->download);

	sv_client->downloadsize = FS_LoadFile (name, (void **)&sv_client->download);
	sv_client->downloadid = kpval;

	if (!sv_client->download
		|| !sv_client->downloadsize
		|| offset < 0 || offset > sv_client->downloadsize / 1024
		|| (SV_NameInDir (name, "maps/") && file_from_pak))
	{
		Com_DPrintf ("Couldn't download %s to %s\n", name, sv_client->name);
		if (sv_client->download) {
			FS_FreeFile (sv_client->download);
			sv_client->download = NULL;
		}

		MSG_WriteByte (&sv_client->netchan.message, 24 /* Kingpin svc_download */);
		MSG_WriteShort (&sv_client->netchan.message, -1);
		MSG_WriteByte (&sv_client->netchan.message, 0);
		return;
	}

	sv_client->downloadcount = offset << 10;
	SV_NextDownloadChunk_f ();
	Com_DPrintf ("Downloading %s to %s\n", name, sv_client->name);
}

//=============================================================================

/*
==================
SV_NextDownload_f
==================
*/
void SV_NextDownload_f (void)
{
	int		r;
	int		percent;
	int		size;

	if (!sv_client->download)
		return;

	r = sv_client->downloadsize - sv_client->downloadcount;
	if (r > 1024)
		r = 1024;

	MSG_WriteByte (&sv_client->netchan.message, svc_download);
	MSG_WriteShort (&sv_client->netchan.message, r);

	sv_client->downloadcount += r;
	size = sv_client->downloadsize;
	if (!size)
		size = 1;
	percent = sv_client->downloadcount*100/size;
	MSG_WriteByte (&sv_client->netchan.message, percent);
	SZ_Write (&sv_client->netchan.message,
		sv_client->download + sv_client->downloadcount - r, r);

	if (sv_client->downloadcount != sv_client->downloadsize)
		return;

	FS_FreeFile (sv_client->download);
	sv_client->download = NULL;
}

/*
==================
SV_BeginDownload_f
==================
*/
void SV_BeginDownload_f(void)
{
	char	*name;
	int offset = 0;

	name = Cmd_Argv(1);

	if (Cmd_Argc() > 2)
		offset = atoi(Cmd_Argv(2)); // downloaded offset

	// hacked by zoid to allow more conrol over download
	// first off, a name and type of file the game downloads (FS_DownloadAllowed), or global allow check
	if (!FS_DownloadAllowed (name) || !allow_download->value
		// leading dot is no good
		|| *name == '.' 
		// leading slash bad as well, must be in subdir
		|| *name == '/'
		|| name[strlen(name)-1] == '/'
		// next up, skin check
		|| (SV_NameInDir (name, "players/") && !allow_download_players->value)
		// now models
		|| (SV_NameInDir (name, "models/") && !allow_download_models->value)
		// now sounds & level music (.wav / .ogg / .mp3)
		|| (SV_NameInDir (name, "sound/") && !allow_download_sounds->value)
		|| (SV_NameInDir (name, "music/") && !allow_download_sounds->value)
		// now maps (note special case for maps, must not be in pak)
		|| (SV_NameInDir (name, "maps/") && !allow_download_maps->value)
		// MUST be in a subdirectory	
		|| !strstr (name, "/") )	
	{	// don't allow anything with .. path
		MSG_WriteByte (&sv_client->netchan.message, svc_download);
		MSG_WriteShort (&sv_client->netchan.message, -1);
		MSG_WriteByte (&sv_client->netchan.message, 0);
		return;
	}


	if (sv_client->download)
		FS_FreeFile (sv_client->download);

	sv_client->downloadsize = FS_LoadFile (name, (void **)&sv_client->download);
	sv_client->downloadcount = offset;

	if (!sv_client->download
		// special check for maps, if it came from a pak file, don't allow
		// download  ZOID
		|| (SV_NameInDir (name, "maps/") && file_from_pak)
		// the resume offset must be inside the file
		|| offset < 0 || offset > sv_client->downloadsize)
	{
		Com_DPrintf ("Couldn't download %s to %s\n", name, sv_client->name);
		if (sv_client->download) {
			FS_FreeFile (sv_client->download);
			sv_client->download = NULL;
		}

		MSG_WriteByte (&sv_client->netchan.message, svc_download);
		MSG_WriteShort (&sv_client->netchan.message, -1);
		MSG_WriteByte (&sv_client->netchan.message, 0);
		return;
	}

	SV_NextDownload_f ();
	Com_DPrintf ("Downloading %s to %s\n", name, sv_client->name);
}



//============================================================================


/*
=================
SV_Disconnect_f

The client is going to disconnect, so remove the connection immediately
=================
*/
void SV_Disconnect_f (void)
{
//	SV_EndRedirect ();
	SV_DropClient (sv_client);	
}


/*
==================
SV_ShowServerinfo_f

Dumps the serverinfo info string
==================
*/
void SV_ShowServerinfo_f (void)
{
	Info_Print (Cvar_Serverinfo());
}


void SV_Nextserver (void)
{
	char	*v;

	//ZOID, ss_pic can be nextserver'd in coop mode
	if (sv.state == ss_game || sv.state == ss_pic)
		return;		// can't nextserver while playing a normal game

	svs.spawncount++;	// make sure another doesn't sneak in
	v = Cvar_VariableString ("nextserver");
	if (!v[0])
		Cbuf_AddText ("killserver\n");
	else
	{
		Cbuf_AddText (v);
		Cbuf_AddText ("\n");
	}
	Cvar_Set ("nextserver","");
}

// Kingpin addition: tells the client to upgrade, then refuses the (pushed) download
void SV_UpgradeRequired (void)
{
	MSG_WriteByte (&sv_client->netchan.message, svc_stufftext);
	MSG_WriteString (&sv_client->netchan.message, va("echo You must upgrade before you can download from this server.\n") );
	MSG_WriteByte (&sv_client->netchan.message, svc_pushdownload);
	MSG_WriteShort (&sv_client->netchan.message, -1);
	MSG_WriteByte (&sv_client->netchan.message, 0);
}

/*
==================
SV_Nextserver_f

A cinematic has completed or been aborted by a client, so move
to the next server,
==================
*/
void SV_Nextserver_f (void)
{
	if ( atoi(Cmd_Argv(1)) != svs.spawncount ) {
		return;		// leftover from last server
	}

	SV_Nextserver ();
}

typedef struct
{
	char	*name;
	void	(*func) (void);
} ucmd_t;

static void SV_Null_f (void)
{
}

static void SV_PatchCmd_f (void)
{
	SV_Vote_HandlePatchCmd (sv_client);
}
ucmd_t ucmds[] =
{
	// auto issued
	{"new", SV_New_f},
	{"configstrings", SV_Configstrings_f},
	{"baselines", SV_Baselines_f},
	{"begin", SV_Begin_f},

	{"nextserver", SV_Nextserver_f},

	{"disconnect", SV_Disconnect_f},

	// issued by hand at client consoles	
	{"info", SV_ShowServerinfo_f},

	// Kingpin chunked-download commands first, then the Quake II pair
	{"download5", SV_BeginDownload5_f},
	{"nextdl2", SV_NextDownloadChunk_f},
	{"download2", SV_UpgradeRequired},
	{"download3", SV_UpgradeRequired},
	{"download4", SV_UpgradeRequired},
	{"download", SV_BeginDownload_f},
	{"nextdl", SV_NextDownload_f},

	// kpded2's client commands ("\x7Fp cmp / upd" from patched clients, "\x7Fc" / "\x7Fn" cvar answers): nothing to do here, and
	// they are not handed to the game, which would take them for chat
	{"\x7fp", SV_PatchCmd_f},
	{"\x7f" "c", SV_Null_f},
	{"\x7fn", SV_Null_f},
	{NULL, NULL}
};

/*
==================
SV_ExecuteUserCommand
==================
*/
void SV_ExecuteUserCommand (char *s)
{
	ucmd_t	*u;
	
	Cmd_TokenizeString (s, false);
	sv_player = sv_client->edict;

//	SV_BeginRedirect (RD_CLIENT);

	for (u=ucmds ; u->name ; u++)
		if (!strcmp (Cmd_Argv(0), u->name) )
		{
			u->func ();
			break;
		}

	// Client handles +activate / -activate locally via IN_ActivateDown/Up (cl_input.c).
	// Drop -activate before ge->ClientCommand except for the "crash" mod which uses it server-side.
	if (!strcmp (Cmd_Argv(0), "-activate")
		&& Q_strncasecmp (Cvar_VariableString ("game"), "crash", 5) != 0
		&& Q_strncasecmp (Cvar_VariableString ("gamedir"), "crash", 5) != 0)
		return;

	if (!u->name && sv.state == ss_game)
	{
		if (!SV_Vote_HandleClientCmd (sv_client))
			ge->ClientCommand (sv_player);
	}

//	SV_EndRedirect ();
}

/*
===========================================================================

USER CMD EXECUTION

===========================================================================
*/



void SV_ClientThink (client_t *cl, usercmd_t *cmd)

{
	cl->commandMsec -= cmd->msec;

	if (cl->commandMsec < 0 && sv_enforcetime->value )
	{
		Com_DPrintf ("commandMsec underflow from %s\n", cl->name);
		return;
	}

	pm_snap_nearest = cl->snapfix;
	ge->ClientThink (cl->edict, cmd);
	pm_snap_nearest = false;
}



#define	MAX_STRINGCMDS	8
/*
===================
SV_ExecuteClientMessage

The current net_message is parsed for the given client
===================
*/
void SV_ExecuteClientMessage (client_t *cl)
{
	int		c;
	char	*s;

	usercmd_t	nullcmd;
	usercmd_t	oldest, oldcmd, newcmd;
	int		net_drop;
	int		stringCmdCount;
	int		checksum, calculatedChecksum;
	int		checksumIndex;
	qboolean	move_issued;
	int		lastframe;

	sv_client = cl;
	sv_player = sv_client->edict;

	// only allow one move command
	move_issued = false;
	stringCmdCount = 0;

	while (1)
	{
		if (net_message.readcount > net_message.cursize)
		{
			Com_Printf ("SV_ReadClientMessage: badread\n");
			SV_DropClient (cl);
			return;
		}	

		c = MSG_ReadByte (&net_message);
		if (c == -1)
			break;
				
		switch (c)
		{
		default:
			Com_Printf ("SV_ReadClientMessage: unknown command char\n");
			SV_DropClient (cl);
			return;
						
		case clc_nop:
			break;

		case clc_userinfo:
			strncpy (cl->userinfo, MSG_ReadString (&net_message), sizeof(cl->userinfo)-1);
			SV_UserinfoChanged (cl);
			break;

		case clc_move:
			if (move_issued)
				return;		// someone is trying to cheat...

			move_issued = true;
			checksumIndex = net_message.readcount;
			checksum = MSG_ReadByte (&net_message);
			lastframe = MSG_ReadLong (&net_message);
			if (lastframe != cl->lastframe) {
				cl->lastframe = lastframe;
				if (cl->lastframe > 0) {
					cl->frame_latency[cl->lastframe&(LATENCY_COUNTS-1)] = 
						svs.realtime - cl->frames[cl->lastframe & UPDATE_MASK].senttime;
				}
			}

			memset (&nullcmd, 0, sizeof(nullcmd));
			MSG_ReadDeltaUsercmd (&net_message, &nullcmd, &oldest);
			MSG_ReadDeltaUsercmd (&net_message, &oldest, &oldcmd);
			MSG_ReadDeltaUsercmd (&net_message, &oldcmd, &newcmd);

			// a move that ends before its last field has no checksummed bytes to read
			if (net_message.readcount > net_message.cursize)
			{
				Com_Printf ("SV_ReadClientMessage: badread\n");
				SV_DropClient (cl);
				return;
			}

			if ( cl->state != cs_spawned )
			{
				cl->lastframe = -1;
				break;
			}

			// if the checksum fails, ignore the rest of the packet
			calculatedChecksum = COM_BlockSequenceCRCByte (
				net_message.data + checksumIndex + 1,
				net_message.readcount - checksumIndex - 1,
				cl->netchan.incoming_sequence, cl->challenge);

			if (calculatedChecksum != checksum)
			{
				Com_DPrintf ("Failed command checksum for %s\n", 
					cl->name);
				return;
			}

			if (!sv_paused->value)
			{
				net_drop = cl->netchan.dropped;
				if (net_drop < 20)
				{

//if (net_drop > 2)

//	Com_Printf ("drop %i\n", net_drop);
					while (net_drop > 2)
					{
						SV_ClientThink (cl, &cl->lastcmd);

						net_drop--;
					}
					if (net_drop > 1)
						SV_ClientThink (cl, &oldest);

					if (net_drop > 0)
						SV_ClientThink (cl, &oldcmd);

				}
				SV_ClientThink (cl, &newcmd);
			}

			cl->lastcmd = newcmd;
			break;

		case clc_stringcmd:	
			s = MSG_ReadString (&net_message);

			// malicious users may try using too many string commands
			if (++stringCmdCount < MAX_STRINGCMDS)
				SV_ExecuteUserCommand (s);

			if (cl->state == cs_zombie)
				return;	// disconnect command
			break;
		}
	}
}

