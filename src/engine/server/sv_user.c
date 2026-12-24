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

		sv_client->spawn_stage = spawn_configstrings;
		sv_client->spawn_next = 0;

		// Kingpin: single player hands the client in this process the configstring table by pointer (only in Protocol 32
		// fixed layout). The message carries 32 bits, so where a pointer is wider the configstrings are sent one by one.
#if UINTPTR_MAX == 0xffffffffu
		if (!deathmatch->value && !dedicated->value && sv_client->protocol != PROTOCOL_KPX
			&& NET_IsLocalAddress (sv_client->netchan.remote_address))
		{
			MSG_WriteByte (&sv_client->netchan.message, svc_configstring_pointer);
			MSG_WriteLong (&sv_client->netchan.message, (int)sv.configstrings);
			sv_client->spawn_stage = spawn_baselines;
		}
#endif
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

	start = atoi(Cmd_Argv(2));
	if (start < 0 || start > max_cs)
	{
		Com_Printf ("SV_Configstrings_f: bad start %i from %s\n", start, sv_client->name);
		return;
	}

	if (sv_client->spawn_stage == spawn_none)
	{
		sv_client->spawn_stage = spawn_configstrings;
		sv_client->spawn_next = start;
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

	if (sv_client->spawn_stage == spawn_none)
	{
		sv_client->spawn_stage = spawn_baselines;
		sv_client->spawn_next = start;
	}
}

/*
==================
SV_WriteSpawnItem

Appends item to dest if dest then holds at most end bytes, or if dest is empty. False when it does not fit.
==================
*/
static qboolean SV_WriteSpawnItem (sizebuf_t *dest, sizebuf_t *item, int end)
{
	if (dest->cursize && dest->cursize + item->cursize > end)
		return false;
	SZ_Write (dest, item->data, item->cursize);
	return true;
}

/*
==================
SV_WriteConfigstring

Appends configstring index with the text s to dest as SV_WriteSpawnItem does. False when it does not fit.
==================
*/
static qboolean SV_WriteConfigstring (sizebuf_t *dest, int index, char *s, int end)
{
	byte		buf[MAX_MSGLEN];
	sizebuf_t	item;

	SZ_Init (&item, buf, sizeof(buf));
	MSG_WriteByte (&item, svc_configstring);
	MSG_WriteShort (&item, index);
	MSG_WriteString (&item, s);
	return SV_WriteSpawnItem (dest, &item, end);
}

/*
==================
SV_WriteConfigstrings

Writes the configstrings from start on into dest while they fit in end bytes, and returns the
next one to write (max_cs: all are written). kpded2's download list (SV_DownloadIndex) takes the place of the
image names, which follow at begin (SV_Begin_f).
==================
*/
static int SV_WriteConfigstrings (sizebuf_t *dest, int start, int end)
{
	int			max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
	int			cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int			max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	char		*s;

	while (start < max_cs)
	{
		s = sv.configstrings[start];
		if (sv.num_dlnames && sv.dlnames && start >= cs_images && start < cs_images + max_images)
		{
			if (start - cs_images >= sv.num_dlnames)
			{
				start = cs_images + max_images;
				continue;
			}
			s = sv.dlnames[start - cs_images];
		}
		else if (!s[0])
		{
			start++;
			continue;
		}

		if (!SV_WriteConfigstring (dest, start, s, end))
			break;
		start++;
	}
	return start;
}

/*
==================
SV_WriteImageNames

As SV_WriteConfigstrings for the image names that kpded2's download list put off until begin (SV_Begin_f): the image
configstrings from start on, and the empty ones below the length of the list, which the list replaced. Returns the
next one to write (max_images: all are written).
==================
*/
static int SV_WriteImageNames (sizebuf_t *dest, int start, int end)
{
	int		cs_images = sv.kpx_active ? sv.kpx_caps.cs_images : CS_IMAGES;
	int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;

	for ( ; start < max_images; start++)
	{
		if (!sv.configstrings[cs_images + start][0] && start >= sv.num_dlnames)
			continue;
		if (!SV_WriteConfigstring (dest, cs_images + start, sv.configstrings[cs_images + start], end))
			break;
	}
	return start;
}

/*
==================
SV_WriteBaselines

As SV_WriteConfigstrings for the entity baselines.
==================
*/
static int SV_WriteBaselines (client_t *cl, sizebuf_t *dest, int start, int end)
{
	int				max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;
	int				prev_proto;
	byte			buf[MAX_MSGLEN];
	sizebuf_t		item;
	entity_state_t	nullstate;
	entity_state_t	*base;

	SZ_Init (&item, buf, sizeof(buf));
	memset (&nullstate, 0, sizeof(nullstate));
	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (cl->protocol);
	for ( ; start < max_edicts; start++)
	{
		base = &sv.baselines[start];
		if (!base->modelindex && !base->sound && !base->effects)
			continue;

		SZ_Clear (&item);
		MSG_WriteByte (&item, svc_spawnbaseline);
		MSG_WriteDeltaEntity (&nullstate, base, &item, true, true, 0, 100);
		if (!SV_WriteSpawnItem (dest, &item, end))
			break;
	}
	MSG_SetWriteProtocol (prev_proto);
	return start;
}

// the most spawn data a compressed datagram is tried with (the compressed data must still fit the datagram). The
// community patch's client decompresses at most 8192 bytes from one svc_cpacket
#define SPAWN_RAW_MAX		8000
// the room the command that ends the last datagram of image names takes: its svc_stufftext and its longest text
#define SPAWN_CLOSE_BEGIN	(1 + (int)sizeof("cmd begin -2147483648 -2147483648\n"))

/*
==================
SV_WriteSpawnData

Writes the next configstrings, then baselines, into dest while they fit in end bytes, and moves the client's cursor. For
a client that sent begin to a server with a download list: the next image names, and spawn_begin after the last.
==================
*/
static void SV_WriteSpawnData (client_t *cl, sizebuf_t *dest, int end)
{
	int		max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
	int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
	int		max_edicts = sv.kpx_active ? (int)sv.kpx_caps.max_edicts : MAX_EDICTS;

	if (cl->spawn_stage == spawn_images)
	{
		cl->spawn_next = SV_WriteImageNames (dest, cl->spawn_next, end);
		if (cl->spawn_next == max_images)
			cl->spawn_stage = spawn_begin;
	}
	if (cl->spawn_stage == spawn_configstrings)
	{
		cl->spawn_next = SV_WriteConfigstrings (dest, cl->spawn_next, end);
		if (cl->spawn_next == max_cs)
		{
			cl->spawn_stage = spawn_baselines;
			cl->spawn_next = 0;
		}
	}
	if (cl->spawn_stage == spawn_baselines)
	{
		cl->spawn_next = SV_WriteBaselines (cl, dest, cl->spawn_next, end);
		if (cl->spawn_next == max_edicts)
			cl->spawn_stage = spawn_none;
	}
}

/*
==================
SV_WriteCompressedSpawnData

For a client that sent "cmp=1": the spawn data of a datagram as one svc_cpacket, a raw DEFLATE stream of the messages
(client/cl_xdl.h). The data is written for as many bytes as then compress to fit in end; a try that does not fit is
taken back and made smaller. False when nothing could be written that way (the data goes out as it is).
==================
*/
static qboolean SV_WriteCompressedSpawnData (client_t *cl, int end)
{
	byte			raw[SPAWN_RAW_MAX], packed[MAX_MSGLEN];
	sizebuf_t		buf;
	sizebuf_t		*message = &cl->netchan.message;
	spawn_stage_t	stage = cl->spawn_stage;
	int				next = cl->spawn_next;
	int				limit, room, max_room, n;

	room = end - message->cursize - 3;
	max_room = (int)sizeof(packed);
	// On PROTOCOL_KPX, keep each compressed spawn packet within a single unfragmented UDP packet (KPX_FRAG_MTU)
	if (cl->protocol == PROTOCOL_KPX)
	{
		int unfrag_room = KPX_FRAG_MTU - SPAWN_CLOSE_BEGIN - message->cursize - 3;
		if (max_room > unfrag_room)
			max_room = unfrag_room;
	}
	if (room > max_room)
		room = max_room;
	if (room < 1)
		return false;

	for (limit = SPAWN_RAW_MAX; limit >= 256; limit -= limit / 4)
	{
		SZ_Init (&buf, raw, sizeof(raw));
		cl->spawn_stage = stage;
		cl->spawn_next = next;
		SV_WriteSpawnData (cl, &buf, limit);
		n = SV_Deflate (raw, buf.cursize, packed, room);
		if (n >= 0 && n < buf.cursize)
		{
			MSG_WriteByte (message, svc_cpacket);
			MSG_WriteShort (message, n);
			SZ_Write (message, packed, n);
			return true;
		}
	}
	cl->spawn_stage = stage;
	cl->spawn_next = next;
	return false;
}

/*
==================
SV_PushSpawn

Sends the spawn data of a connecting client that sent new: whenever its last reliable message has been acknowledged, the
next configstrings, then baselines, that fit in a datagram, ending in cmd spawnack, and after the last of them precache.
A client that sent "cmp=1" gets them compressed (sv_compress). The same for the image names a client that sent begin to a
server with a download list is sent (SV_Begin_f), the last datagram ending in cmd begin instead of precache.
==================
*/
void SV_PushSpawn (client_t *cl)
{
	int		close_room = cl->spawn_stage == spawn_images ? SPAWN_CLOSE_BEGIN : SPAWN_CLOSE;
	int		max_end = cl->netchan.message.maxsize;
	int		end;

	if (cl->state != cs_connected || cl->spawn_stage == spawn_none || !Netchan_CanReliable (&cl->netchan))
		return;

	// On PROTOCOL_KPX, keep the initial packet carrying svc_serverdata unfragmented so the client parses PROTOCOL_KPX
	// and enables fragmentation before receiving any fragmented spawn packets.
	if (cl->protocol == PROTOCOL_KPX)
	{
		if (cl->netchan.message.cursize > 0)
			max_end = KPX_FRAG_MTU;
		else if (max_end > KPX_MAX_MSGLEN / 2)
			max_end = KPX_MAX_MSGLEN / 2;
	}
	end = max_end - close_room;

	// the acknowledgement of the last datagram, if it was not sent twice, tells the round trip
	if (cl->spawn_sent && curtime - cl->spawn_sent < RESEND_WAIT_MAX)
		cl->spawn_rtt = cl->spawn_rtt ? (3 * cl->spawn_rtt + curtime - cl->spawn_sent) / 4 : curtime - cl->spawn_sent;

	if (!(cl->compress && sv_compress && sv_compress->value && SV_WriteCompressedSpawnData (cl, end)))
		SV_WriteSpawnData (cl, &cl->netchan.message, end);

	MSG_WriteByte (&cl->netchan.message, svc_stufftext);
	if (cl->spawn_stage == spawn_none)
		MSG_WriteString (&cl->netchan.message, va("precache %i\n", svs.spawncount));
	else if (cl->spawn_stage == spawn_begin)
	{	// the client sends begin again, with the index past the images: ClientBegin then writes to an empty message
		int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
		MSG_WriteString (&cl->netchan.message, va("cmd begin %i %i\n", svs.spawncount, max_images));
		cl->spawn_stage = spawn_none;
	}
	else
		MSG_WriteString (&cl->netchan.message, "cmd spawnack\n");
	// the last datagram is not timed, so the next handshake (a new level) does not time its first one from it
	cl->spawn_sent = cl->spawn_stage == spawn_none ? 0 : curtime;
}

/*
==================
SV_ResendWait

How long a connecting client's datagram may stay unacknowledged before the server sends it again: the round trip the
spawn data has shown, and the margin the client takes to answer; at most RESEND_WAIT_MAX, which is also the wait where
the round trip is not known.
==================
*/
int SV_ResendWait (const client_t *cl)
{
	int		wait;

	if (cl->state != cs_connected || cl->spawn_stage == spawn_none || !cl->spawn_rtt)
		return RESEND_WAIT_MAX;
	wait = cl->spawn_rtt + SPAWN_RESEND_MARGIN;
	return wait < RESEND_WAIT_MAX ? wait : RESEND_WAIT_MAX;
}

/*
==================
SV_SpawnAck_f

The answer to the cmd spawnack that ends a datagram of spawn data: nothing to do.
==================
*/
static void SV_SpawnAck_f (void)
{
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

	// kpded2's download list took the place of the image names (SV_Configstrings_f): the real ones go out first, in full
	// datagrams (SV_PushSpawn), the last of which has the client send "cmd begin <spawncount> <max_images>" so that
	// ClientBegin writes to an empty message. While the names go out, a begin from the client is ignored.
	if (sv.num_dlnames && sv_client->state == cs_connected)
	{
		int		max_images = sv.kpx_active ? (int)sv.kpx_caps.max_images : MAX_IMAGES;
		int		start = Cmd_Argc () > 2 ? atoi (Cmd_Argv (2)) : 0;

		if (start < 0)
			start = 0;
		if (start < max_images)
		{
			if (sv_client->spawn_stage == spawn_none)
			{
				sv_client->spawn_stage = spawn_images;
				sv_client->spawn_next = start;
			}
			return;
		}
	}
	sv_client->state = cs_spawned;

	// the file of a finished download stays loaded until here, for a chunk the client asks for again
	SV_FreeDownload (sv_client);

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

	SV_FreeDownload (sv_client);

	sv_client->downloadsize = FS_LoadFile (name, (void **)&sv_client->download);
	sv_client->downloadid = kpval;

	if (!sv_client->download
		|| !sv_client->downloadsize
		|| offset < 0 || offset > sv_client->downloadsize / 1024
		|| (SV_NameInDir (name, "maps/") && file_from_pak))
	{
		Com_DPrintf ("Couldn't download %s to %s\n", name, sv_client->name);
		SV_FreeDownload (sv_client);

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

	SV_FreeDownload (sv_client);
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


	SV_FreeDownload (sv_client);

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
		SV_FreeDownload (sv_client);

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
	{"spawnack", SV_SpawnAck_f},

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
	// Drop -activate before ge->ClientCommand except for the "crash" mod or servers with sv_stealth_doors enabled.
	if (!strcmp (Cmd_Argv(0), "-activate")
		&& Q_strncasecmp (Cvar_VariableString ("game"), "crash", 5) != 0
		&& Q_strncasecmp (Cvar_VariableString ("gamedir"), "crash", 5) != 0)
	{
		if (Cvar_VariableValue ("sv_stealth_doors") == 0.0f)
			return;
	}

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

	{
		cvar_t *cv_pmr = Cvar_FindVar ("sv_pmove_rules");
		PM_SetRulesMask (cv_pmr && cv_pmr->string ? (uint32_t)strtoul (cv_pmr->string, NULL, 0) : PM_RULES_STOCK_121);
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

