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
#include "../qcommon/kpx_version.h"
#include <time.h>
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif

/* data defined in this file */
cvar_t	*g_vehicle_test;
cvar_t	*net_origin_offset;

netadr_t	master_adr[MAX_MASTERS];	// address of group servers

client_t	*sv_client;			// current client

cvar_t	*sv_paused;
cvar_t	*sv_timedemo;

cvar_t	*sv_enforcetime;

cvar_t	*timeout;				// seconds without any message
cvar_t	*zombietime;			// seconds to sink messages after disconnect

cvar_t	*rcon_password;			// password for remote server commands

cvar_t	*allow_download;
cvar_t *allow_download_players;
cvar_t *allow_download_models;
cvar_t *allow_download_sounds;
cvar_t *allow_download_maps;

cvar_t *sv_airaccelerate;

cvar_t	*sv_noreload;			// don't reload level state when reentering

cvar_t	*maxclients;			// FIXME: rename sv_maxclients
cvar_t	*sv_showclamp;

cvar_t	*hostname;
cvar_t	*public_server;			// should heartbeats be sent

cvar_t	*sv_reconnect_limit;	// minimum seconds between connect messages

cvar_t	*sv_features;			// kpded2's game-feature extensions (server.h)
cvar_t	*g_features;
cvar_t	*g_idle;
cvar_t	*sv_uptime;
cvar_t	*sv_compress;
cvar_t	*sv_snap_nearest;
cvar_t	*sv_kpx_force;
cvar_t	*sv_require_kpx;
cvar_t	*sv_kpx_advertise;
static time_t	sv_start_time;	// SV_Init, for sv_uptime
static unsigned int	sv_randseed;	// SV_Rand's generator: sv_seed, or from the system's random source (SV_Init)
void Master_Shutdown (void);


//============================================================================


/*
=====================
SV_FreeDownload

Frees the file the client is being sent, if there is one
=====================
*/
void SV_FreeDownload (client_t *cl)
{
	if (cl->download)
	{
		FS_FreeFile (cl->download);
		cl->download = NULL;
	}
}

/*
=====================
SV_DropClient

Called when the player is totally leaving the server, either willingly
or unwillingly.  This is NOT called if the entire server is quiting
or crashing.
=====================
*/
void SV_DropClient (client_t *drop)
{
	// add the disconnect
	MSG_WriteByte (&drop->netchan.message, svc_disconnect);

	if (drop->state == cs_spawned
		|| (drop->state == cs_connected && (svs.game_features & GMF_WANT_ALL_DISCONNECTS)))
	{
		// call the prog function for removing a client
		// this will remove the body, among other things. A game that asked for all disconnects (kpded2's
		// GMF_WANT_ALL_DISCONNECTS) also hears of clients that never entered the game or were between levels
		ge->ClientDisconnect (drop->edict);
	}

	SV_FreeDownload (drop);

	SV_Vote_ClientDrop (drop);
	drop->state = cs_zombie;		// become free in a few seconds
	drop->name[0] = 0;
	SV_AutoRecordCheckHumans ();
}



/*
==============================================================================

CONNECTIONLESS COMMANDS

==============================================================================
*/

/*
===============
SV_BrowserInfo

the server info for browsers (status replies, GameSpy rules): the serverinfo cvars, and with sv_uptime 1 the key "uptime" as kpded2
writes it ("3d 4h 12m", "4h 12m", "12m", "45s")
===============
*/
static char *SV_BrowserInfo (void)
{
	static char	info[MAX_INFO_STRING];
	int			secs, mins, hours, days;
	char		up[64];

	strncpy (info, Cvar_Serverinfo (), sizeof(info) - 1);
	info[sizeof(info) - 1] = 0;
	if (!sv_uptime || !sv_uptime->value)
		return info;
	secs = (int)(time (NULL) - sv_start_time);
	mins = secs / 60;
	hours = mins / 60;
	days = hours / 24;
	if (days)
		Com_sprintf (up, sizeof(up), "%dd %dh %dm", days, hours % 24, mins % 60);
	else if (hours)
		Com_sprintf (up, sizeof(up), "%dh %dm", hours, mins % 60);
	else if (mins)
		Com_sprintf (up, sizeof(up), "%dm", mins);
	else
		Com_sprintf (up, sizeof(up), "%ds", secs);
	Info_SetValueForKey (info, "uptime", up);
	return info;
}

/*
===============
SV_StatusString

Builds the string that is sent as heartbeats and status replies
===============
*/
char	*SV_StatusString (void)
{
	char	player[1024];
	static char	status[MAX_MSGLEN];
	int		i;
	client_t	*cl;
	int		statusLength;
	int		playerLength;

	strcpy (status, SV_BrowserInfo ());
	strcat (status, "\n");
	statusLength = strlen(status);

	for (i=0 ; i<maxclients->value ; i++)
	{
		cl = &svs.clients[i];
		if (cl->state == cs_connected || cl->state == cs_spawned )
		{
			Com_sprintf (player, sizeof(player), "%i %i \"%s\"\n", 
				cl->edict->client->ps.stats[STAT_FRAGS], cl->ping, cl->name);
			playerLength = strlen(player);
			if (statusLength + playerLength >= sizeof(status) )
				break;		// can't hold any more
			strcpy (status + statusLength, player);
			statusLength += playerLength;
		}
	}

	return status;
}

/*
================
SVC_Status

Responds with all the info that qplug or qspy can see
================
*/
void SVC_Status (void)
{
	Com_BeginRedirect (RD_PACKET, sv_outputbuf, SV_OUTPUTBUF_LENGTH, SV_FlushRedirect);
	Com_Printf ("%s", SV_StatusString());
	Com_EndRedirect ();
}

/*
================
SVC_Ack

================
*/
void SVC_Ack (void)
{
	Com_Printf ("Ping acknowledge from %s\n", NET_AdrToString(net_from));
}

/*
================
SVC_Info

Responds with short info for broadcast scans
The second parameter should be the current protocol version number.
================
*/
void SVC_Info (void)
{
	char	string[64];
	int		i, count;
	int		version;

	if (maxclients->value == 1)
		return;		// ignore in single player

	version = atoi (Cmd_Argv(1));

	if (version != PROTOCOL_VERSION)
		Com_sprintf (string, sizeof(string), "%s: wrong version\n", hostname->string);
	else
	{
		count = 0;
		for (i=0 ; i<maxclients->value ; i++)
			if (svs.clients[i].state >= cs_connected)
			{
				unsigned char c0 = (unsigned char)svs.clients[i].name[0];
				if (c0 != '+' && c0 != 0xAB)
					count++;
			}

		Com_sprintf (string, sizeof(string), "%16s %8s %2i/%2i\n", hostname->string, sv.name, count, (int)maxclients->value);
	}

	Netchan_OutOfBandPrint (NS_SERVER, net_from, "info\n%s", string);
}

/*
================
SVC_Ping

Just responds with an acknowledgement
================
*/
void SVC_Ping (void)
{
	Netchan_OutOfBandPrint (NS_SERVER, net_from, "ack");
}


/*
=================
SV_Rand

The server's own random numbers, 0 to Q_RAND_MAX
=================
*/
int SV_Rand (void)
{
	return Q_rand_r (&sv_randseed);
}

/*
=================
SV_StepClientRand

Takes one number from Q_rand, which the client's effects draw from, when a client runs in
this process (a listen server, a demo). The server does so at every frame and at every new
game, as Kingpin 1.21 does, so the effects get the same numbers.
=================
*/
void SV_StepClientRand (void)
{
	if (!dedicated->value)
		Q_rand ();
}

/*
=================
SVC_GetChallenge

Returns a challenge number that can be used
in a subsequent client_connect command.
We do this to prevent denial of service attacks that
flood the server with invalid connection IPs.  With a
challenge, they must give a valid IP address.
=================
*/
void SVC_GetChallenge (void)
{
	int		i;
	int		oldest;
	int		oldestTime;

	oldest = 0;
	oldestTime = 0x7fffffff;

	// see if we already have a challenge for this ip
	for (i = 0 ; i < MAX_CHALLENGES ; i++)
	{
		if (NET_CompareBaseAdr (net_from, svs.challenges[i].adr))
			break;
		if (svs.challenges[i].time < oldestTime)
		{
			oldestTime = svs.challenges[i].time;
			oldest = i;
		}
	}

	if (i == MAX_CHALLENGES)
	{
		// overwrite the oldest
		Sys_RandomBytes (&svs.challenges[oldest].challenge, sizeof(svs.challenges[oldest].challenge));
		svs.challenges[oldest].challenge &= 0x7fffffff;
		svs.challenges[oldest].adr = net_from;
		svs.challenges[oldest].time = curtime;
		i = oldest;
	}

	// send it back
	Netchan_OutOfBandPrint (NS_SERVER, net_from, "challenge %i", svs.challenges[i].challenge);
}

/*
==================
SVC_DirectConnect

A connection request that did not come from the master
==================
*/
void SVC_DirectConnect (void)
{
	char		userinfo[MAX_INFO_STRING];
	netadr_t	adr;
	int			i;
	client_t	*cl, *newcl;
	client_t	temp;
	edict_t		*ent;
	int			edictnum;
	int			version;
	int			qport;
	int			challenge;
	int			rtt;
	int			kpx_req = 0;

	adr = net_from;

	Com_DPrintf ("SVC_DirectConnect ()\n");

	version = atoi(Cmd_Argv(1));
	for (i = 5; i < Cmd_Argc(); i++)
	{
		if (!strcmp (Cmd_Argv(i), "kpx=1"))
			kpx_req = 1;
	}
	if (version == PROTOCOL_KPX)
		kpx_req = 1;

	if (version != PROTOCOL_VERSION && version != PROTOCOL_KPX)
	{
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer is version %s.\n", Com_VersionString ());
		Com_DPrintf ("    rejected connect from version %i\n", version);
		return;
	}

	if (sv.kpx_active && !kpx_req)
	{
		int reject_qport = atoi(Cmd_Argv(2));
		if (svs.clients && maxclients)
		{
			for (i = 0, cl = svs.clients; i < maxclients->value; i++, cl++)
			{
				if (cl->state == cs_free)
					continue;
				if (NET_CompareBaseAdr (adr, cl->netchan.remote_address)
					&& (cl->netchan.qport == reject_qport || adr.port == cl->netchan.remote_address.port))
				{
					SV_DropClient (cl);
					break;
				}
			}
		}
		Netchan_OutOfBandPrint (NS_SERVER, adr,
			"print\nThis server/map requires KPX (Kingpin Extended Limits, Protocol %i).\nGet KPX at %s (or select Full KPX in the KPX launcher).\n",
			PROTOCOL_KPX, KPX_UPDATE_SITE_URL);
		Com_DPrintf ("    rejected protocol 32 client on KPX map '%s'\n", sv.name);
		return;
	}

	if (!sv.kpx_active && sv_require_kpx && sv_require_kpx->value != 0.0f && !kpx_req)
	{
		int reject_qport = atoi(Cmd_Argv(2));
		if (svs.clients && maxclients)
		{
			for (i = 0, cl = svs.clients; i < maxclients->value; i++, cl++)
			{
				if (cl->state == cs_free)
					continue;
				if (NET_CompareBaseAdr (adr, cl->netchan.remote_address)
					&& (cl->netchan.qport == reject_qport || adr.port == cl->netchan.remote_address.port))
				{
					SV_DropClient (cl);
					break;
				}
			}
		}
		Netchan_OutOfBandPrint (NS_SERVER, adr,
			"print\nThis server requires Full KPX to play.\nGet KPX at %s (or select the Full KPX preset in the KPX launcher).\n",
			KPX_UPDATE_SITE_URL);
		Com_DPrintf ("    rejected non-Full-KPX client (sv_require_kpx)\n");
		return;
	}

	qport = atoi(Cmd_Argv(2));

	challenge = atoi(Cmd_Argv(3));

	strncpy (userinfo, Cmd_Argv(4), sizeof(userinfo)-1);
	userinfo[sizeof(userinfo) - 1] = 0;

	// force the IP key/value pair so the game can filter based on ip
	Info_SetValueForKey (userinfo, "ip", NET_AdrToString(net_from));

	// attractloop servers are ONLY for local clients
	if (sv.attractloop)
	{
		if (!NET_IsLocalAddress (adr))
		{
			Com_Printf ("Remote connect in attract loop.  Ignored.\n");
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nConnection refused.\n");
			return;
		}
	}

	// see if the challenge is valid
	rtt = 0;
	if (!NET_IsLocalAddress (adr))
	{
		for (i=0 ; i<MAX_CHALLENGES ; i++)
		{
			if (NET_CompareBaseAdr (net_from, svs.challenges[i].adr))
			{
				if (challenge == svs.challenges[i].challenge)
					break;		// good
				Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nBad challenge.\n");
				return;
			}
		}
		if (i == MAX_CHALLENGES)
		{
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nNo challenge for address.\n");
			return;
		}
		rtt = curtime - svs.challenges[i].time;		// from the challenge to the connect: a first guess of the round trip
	}

	newcl = &temp;
	memset (newcl, 0, sizeof(client_t));

	// if there is already a slot for this ip, reuse it
	for (i=0,cl=svs.clients ; i<maxclients->value ; i++,cl++)
	{
		if (cl->state == cs_free)
			continue;
		if (NET_CompareBaseAdr (adr, cl->netchan.remote_address)
			&& ( cl->netchan.qport == qport 
			|| adr.port == cl->netchan.remote_address.port ) )
		{
			if (!NET_IsLocalAddress (adr) && (svs.realtime - cl->lastconnect) < ((int)sv_reconnect_limit->value * 1000))
			{
				Com_DPrintf ("%s:reconnect rejected : too soon\n", NET_AdrToString (adr));
				return;
			}
			Com_Printf ("%s:reconnect\n", NET_AdrToString (adr));
			if ((svs.game_features & GMF_WANT_ALL_DISCONNECTS) && (cl->state == cs_connected || cl->state == cs_spawned))
			{	// kpded2: the game hears that the old connection ends, with ping -1 for "reconnecting"
				if (cl->edict && cl->edict->client)
					cl->edict->client->ping = -1;
				ge->ClientDisconnect (cl->edict);
			}
			SV_FreeDownload (cl);
			newcl = cl;
			goto gotnewcl;
		}
	}

	// find a client slot
	newcl = NULL;
	for (i=0,cl=svs.clients ; i<maxclients->value ; i++,cl++)
	{
		if (cl->state == cs_free)
		{
			newcl = cl;
			break;
		}
	}
	if (!newcl)
	{
		Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nServer is full.\n");
		Com_DPrintf ("Rejected a connection.\n");
		return;
	}

gotnewcl:	
	// build a new connection
	// accept the new client
	// this is the only place a client_t is ever initialized
	SV_CleanupClientKPX (newcl);
	*newcl = temp;
	sv_client = newcl;
	edictnum = (newcl-svs.clients)+1;
	ent = EDICT_NUM(edictnum);
	newcl->edict = ent;
	newcl->challenge = challenge; // save challenge for checksumming
	if (rtt > 0 && rtt < RESEND_WAIT_MAX)
		newcl->spawn_rtt = rtt;

	// kpded2's connect words after the userinfo
	newcl->vote_map_cursor = -1;
	for (i = 5; i < Cmd_Argc (); i++)
	{
		if (!strcmp (Cmd_Argv (i), "snp") && sv_snap_nearest && sv_snap_nearest->value)
			newcl->snapfix = true;
		else if (!strncmp (Cmd_Argv (i), "cmp=", 4) && atoi (Cmd_Argv (i) + 4) > 0)
			newcl->compress = true;
		else if (!strcmp (Cmd_Argv (i), "vote=1"))
			newcl->vote_proto = true;
		else if (!strcmp (Cmd_Argv (i), "vmapcat=1"))
			newcl->vote_mapcat = true;
		else if (!strcmp (Cmd_Argv (i), "kpxopts=1"))
			newcl->kpx_opts_proto = true;
	}
	// get the game a chance to reject this connection or modify the userinfo
	if (!(ge->ClientConnect (ent, userinfo)))
	{
		// a game may say why in the userinfo key "rejmsg" (kpded2)
		if (Info_ValueForKey (userinfo, "rejmsg")[0])
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\n%s\nConnection refused.\n", Info_ValueForKey (userinfo, "rejmsg"));
		else
			Netchan_OutOfBandPrint (NS_SERVER, adr, "print\nConnection refused.\n" );
		Com_DPrintf ("Game rejected a connection.\n");
		return;
	}

	// parse some info from the info strings
	strncpy (newcl->userinfo, userinfo, sizeof(newcl->userinfo)-1);
	newcl->userinfo[sizeof(newcl->userinfo)-1] = 0;		// (already 0: newcl was cleared)
	SV_UserinfoChanged (newcl);

	// send the connect packet to the client
	Netchan_OutOfBandPrint (NS_SERVER, adr, "client_connect");

	Netchan_Setup (NS_SERVER, &newcl->netchan , adr, qport);

	newcl->kpx_capable = kpx_req ? true : false;
	newcl->protocol = (sv.kpx_active && kpx_req) ? PROTOCOL_KPX : PROTOCOL_VERSION;
	newcl->state = cs_connected;
	
	{
		int dgram_sz = (newcl->protocol == PROTOCOL_KPX) ? (int)sv.kpx_caps.max_msglen : MAX_MSGLEN;
		newcl->datagram_buf = (byte *)calloc (1, (size_t)dgram_sz);
		if (!newcl->datagram_buf)
			Com_Error (ERR_FATAL, "SVC_DirectConnect: out of memory");
		SZ_Init (&newcl->datagram, newcl->datagram_buf, dgram_sz);
		newcl->datagram.allowoverflow = true;
	}
	if (newcl->protocol == PROTOCOL_KPX)
		Netchan_EnableKPX (&newcl->netchan, (int)sv.kpx_caps.max_msglen);
	newcl->lastmessage = svs.realtime;	// don't timeout
	newcl->lastconnect = svs.realtime;
	if (g_idle && g_idle->value)
		Cvar_ForceSet ("g_idle", "0");		// a client wakes a game that suspended itself (SV_IdleFrame)
}

void SV_CleanupClientKPX (client_t *cl)
{
	if (!cl)
		return;
	Netchan_FreeKPX (&cl->netchan);
	free (cl->datagram_buf);
	cl->datagram_buf = NULL;
}

int Rcon_Validate (void)
{
	if (!strlen (rcon_password->string))
		return 0;

	if (strcmp (Cmd_Argv(1), rcon_password->string) )
		return 0;

	return 1;
}

/*
===============
SVC_RemoteCommand

A client issued an rcon command.
Shift down the remaining args
Redirect all printfs
===============
*/
void SVC_RemoteCommand (char *line)
{
	int		i;
	char	remaining[1024];

	i = Rcon_Validate ();

	if (i == 0)
		Com_Printf ("Bad rcon from %s:\n%s\n", NET_AdrToString (net_from), line);
	else
		Com_Printf ("Rcon from %s:\n%s\n", NET_AdrToString (net_from), line);

	Com_BeginRedirect (RD_PACKET, sv_outputbuf, SV_OUTPUTBUF_LENGTH, SV_FlushRedirect);

	if (!Rcon_Validate ())
	{
		Com_Printf ("Bad rcon_password.\n");
	}
	else
	{
		remaining[0] = 0;

		for (i=2 ; i<Cmd_Argc() ; i++)
		{
			// the argument, a space and the terminator must fit
			if (strlen (remaining) + strlen (Cmd_Argv(i)) + 2 > sizeof(remaining))
				break;
			strcat (remaining, Cmd_Argv(i) );
			strcat (remaining, " ");
		}

		if (i < Cmd_Argc())
			Com_Printf ("Rcon command too long.\n");
		else
			Cmd_ExecuteString (remaining);
	}

	Com_EndRedirect ();
}

/*
=================
SV_ConnectionlessPacket

A connectionless packet has four leading 0xff
characters to distinguish it from a game channel.
Clients that are in the game can still send
connectionless packets.
=================
*/
void SV_ConnectionlessPacket (void)
{
	char	*s;
	char	*c;

	MSG_BeginReading (&net_message);
	MSG_ReadLong (&net_message);		// skip the -1 marker

	s = MSG_ReadStringLine (&net_message);

	Cmd_TokenizeString (s, false);

	c = Cmd_Argv(0);
	Com_DPrintf ("Packet %s : %s\n", NET_AdrToString(net_from), c);

	if (!strcmp(c, "ping"))
		SVC_Ping ();
	else if (!strcmp(c, "ack"))
		SVC_Ack ();
	else if (!strcmp(c,"status"))
		SVC_Status ();
	else if (!strcmp(c,"info"))
		SVC_Info ();
	else if (!strcmp(c,"getchallenge"))
		SVC_GetChallenge ();
	else if (!strcmp(c,"connect"))
		SVC_DirectConnect ();
	else if (!strcmp(c, "rcon"))
		SVC_RemoteCommand (s);
	else
		Com_Printf ("bad connectionless packet from %s:\n%s\n"
		, NET_AdrToString (net_from), s);
}


//============================================================================

/*
===================
SV_CalcPings

Updates the cl->ping variables
===================
*/
void SV_CalcPings (void)
{
	int			i, j;
	client_t	*cl;
	int			total, count;

	for (i=0 ; i<maxclients->value ; i++)
	{
		cl = &svs.clients[i];
		if (cl->state != cs_spawned )
			continue;

#if 0
		if (cl->lastframe > 0)
			cl->frame_latency[sv.framenum&(LATENCY_COUNTS-1)] = sv.framenum - cl->lastframe + 1;
		else
			cl->frame_latency[sv.framenum&(LATENCY_COUNTS-1)] = 0;
#endif

		total = 0;
		count = 0;
		for (j=0 ; j<LATENCY_COUNTS ; j++)
		{
			if (cl->frame_latency[j] > 0)
			{
				count++;
				total += cl->frame_latency[j];
			}
		}
		if (!count)
			cl->ping = 0;
		else
#if 0
			cl->ping = total*100/count - 100;
#else
			cl->ping = total / count;
#endif

		// let the game dll know about the ping
		cl->edict->client->ping = cl->ping;
	}
}


/*
===================
SV_GiveMsec

Every few frames, gives all clients an allotment of milliseconds
for their command moves.  If they exceed it, assume cheating.
===================
*/
void SV_GiveMsec (void)
{
	int			i;
	client_t	*cl;

	if (sv.framenum & 15)
		return;

	for (i=0 ; i<maxclients->value ; i++)
	{
		cl = &svs.clients[i];
		if (cl->state == cs_free )
			continue;
		
		cl->commandMsec = 1800;		// 1600 + some slop
	}
}


/*
=================
SV_ReadPackets
=================
*/
void SV_ReadPackets (void)
{
	int			i;
	client_t	*cl;
	int			qport;

	for (;;)
	{
		net_message.data = net_message_buffer;
		net_message.maxsize = sizeof(net_message_buffer);
		if (!NET_GetPacket (NS_SERVER, &net_from, &net_message))
			break;
		// check for connectionless packet (0xffffffff) first; a datagram shorter than the marker is neither
		if (net_message.cursize >= 4 && *(int *)net_message.data == -1)
		{
			if (!sv.demofile)
				SV_ConnectionlessPacket ();
			continue;
		}

		// a sequenced packet has two sequence numbers and the qport (4 + 4 + 2 bytes)
		if (net_message.cursize < 10)
			continue;

		// read the qport out of the message so we can fix up
		// stupid address translating routers
		MSG_BeginReading (&net_message);
		MSG_ReadLong (&net_message);		// sequence number
		MSG_ReadLong (&net_message);		// sequence number
		qport = MSG_ReadShort (&net_message) & 0xffff;

		// check for packets from connected clients
		for (i=0, cl=svs.clients ; i<maxclients->value ; i++,cl++)
		{
			if (cl->state == cs_free)
				continue;
			if (!NET_CompareBaseAdr (net_from, cl->netchan.remote_address))
				continue;
			if (cl->netchan.qport != qport)
				continue;
			if (cl->netchan.remote_address.port != net_from.port)
			{
				Com_Printf ("SV_ReadPackets: fixing up a translated port\n");
				cl->netchan.remote_address.port = net_from.port;
			}

			if (Netchan_Process(&cl->netchan, &net_message))
			{	// this is a valid, sequenced packet, so process it
				if (cl->state != cs_zombie)
				{
					cl->lastmessage = svs.realtime;	// don't timeout
					SV_ExecuteClientMessage (cl);
					SV_PushSpawn (cl);

					if (cl->state == cs_connected && cl->netchan.message.cursize)
						Netchan_Transmit (&cl->netchan, 0, NULL);
				}
			}
			break;
		}
		
		if (i != maxclients->value)
			continue;
	}
}

/*
==================
SV_CheckTimeouts

If a packet has not been received from a client for timeout->value
seconds, drop the conneciton.  Server frames are used instead of
realtime to avoid dropping the local client while debugging.

When a client is normally dropped, the client_t goes into a zombie state
for a few seconds to make sure any final reliable message gets resent
if necessary
==================
*/
void SV_CheckTimeouts (void)
{
	int		i;
	client_t	*cl;
	int			droppoint;
	int			zombiepoint;

	droppoint = svs.realtime - 1000*timeout->value;
	zombiepoint = svs.realtime - 1000*zombietime->value;

	for (i=0,cl=svs.clients ; i<maxclients->value ; i++,cl++)
	{
		// message times may be wrong across a changelevel
		if (cl->lastmessage > svs.realtime)
			cl->lastmessage = svs.realtime;

		if (cl->state == cs_zombie
		&& cl->lastmessage < zombiepoint)
		{
			SV_CleanupClientKPX (cl);
			cl->state = cs_free;	// can now be reused
			continue;
		}
		if ( (cl->state == cs_connected || cl->state == cs_spawned) 
			&& cl->lastmessage < droppoint)
		{
			SV_BroadcastPrintf (PRINT_HIGH, "%s timed out\n", cl->name);
			SV_DropClient (cl); 
			SV_CleanupClientKPX (cl);
			cl->state = cs_free;	// don't bother with zombie state
		}
	}
}

/*
================
SV_PrepWorldFrame

This has to be done before the world logic, because
player processing happens outside RunWorldFrame
================
*/
void SV_PrepWorldFrame (void)
{
	edict_t	*ent;
	int		i;

	for (i=0 ; i<ge->num_edicts ; i++, ent++)
	{
		ent = EDICT_NUM(i);
		// events only last for a single message
		ent->s.event = 0;
	}

}


/*
=================
SV_RunGameFrame
=================
*/
void SV_RunGameFrame (void)
{
	if (host_speeds->value)
		time_before_game = Sys_Milliseconds ();

	// we always need to bump framenum, even if we
	// don't run the world, otherwise the delta
	// compression can get confused when a client
	// has the "current" frame
	sv.framenum++;
	sv.time = sv.framenum*SV_DemoFrameMsec ();

	// don't run if paused
	if (!sv_paused->value || maxclients->value > 1)
	{
		{
			double lag_t0 = cl_lag_on ? CL_LagMs () : 0;
			double perf_t = perf_on ? KPLog_Time () : 0;	// the perf window's game share (kpperf.c)

#ifdef KP_OPTIONAL_RAGDOLL
			rd_joy_server_frame_begin (sv.framenum);
#endif
			ge->RunFrame ();
			if (cl_lag_on)
				cl_lag_game_ms += CL_LagMs () - lag_t0;
			if (perf_on)
				perf_game_s += KPLog_Time () - perf_t;
			SV_ItemTimers_RunFrame ();
		}

		// never get more than one tic behind
		if (sv.time < svs.realtime)
		{
			if (sv_showclamp->value)
				Com_Printf ("sv highclamp\n");
			svs.realtime = sv.time;
		}
	}

	if (host_speeds->value)
		time_after_game = Sys_Milliseconds ();

}

/*
==================
SV_IdleFrame

kpded2's g_idle: a game DLL sets it to 1 on an empty server to have the game suspended (no game frames, no CPU) until a client
connects (SVC_DirectConnect clears it). The server keeps answering queries and sending heartbeats. Its clock runs on while the game's
stands, so on waking the clock is put back to the game's time, and everything timed by it with it. Returns true while idle.
==================
*/
static qboolean SV_IdleFrame (void)
{
	static qboolean	idle;
	int				i, shift;

	if (g_idle && g_idle->value)
	{
		for (i = 0; i < maxclients->value; i++)
			if (svs.clients[i].state == cs_connected || svs.clients[i].state == cs_spawned)
				break;		// (a client that just left stays cs_zombie for a few seconds: the server is empty)
		if (i < maxclients->value)
			Cvar_ForceSet ("g_idle", "0");	// only an empty server is suspended
	}
	if (g_idle && g_idle->value)
	{
		if (!idle)
			Com_Printf ("Game suspended until a client connects (g_idle)\n");
		idle = true;
		SV_GameSpyFrame ();
		Master_Heartbeat ();
		if (dedicated->value)
			NET_Sleep (100);
		return true;
	}
	if (idle)
	{
		idle = false;
		shift = svs.realtime - (int)sv.time;
		if (shift > 0)
		{
			svs.realtime -= shift;
			svs.last_heartbeat -= shift;
			for (i = 0; i < maxclients->value; i++)
			{
				svs.clients[i].lastmessage -= shift;
				svs.clients[i].lastconnect -= shift;
			}
		}
	}
	return false;
}

/*
==================
SV_Frame

==================
*/
void SV_Frame (int msec)
{
	int		i, due, realtime;

	time_before_game = time_after_game = 0;

	// if server is not active, do nothing
	if (!svs.initialized)
		return;

    svs.realtime += msec;

	SV_StepClientRand ();

	// check timeouts
	SV_CheckTimeouts ();

	// get packets from clients
	SV_ReadPackets ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_server_packets_done ();
#endif

	if (SV_IdleFrame ())
		return;

	// move autonomous things around if enough time has passed
	if (!sv_timedemo->value && svs.realtime < sv.time)
	{
		// Flush pending reliable handshake packets (new/configstrings/baselines/begin) for
		// connecting clients right away instead of sleeping 100ms per 700-byte chunk.
		if (sv.state == ss_game && svs.clients && maxclients)
		{
			int ci;
			for (ci = 0; ci < (int)maxclients->value; ci++)
			{
				client_t *cl = &svs.clients[ci];
				if (cl->state == cs_connected && !cl->netchan.reliable_length
					&& (cl->netchan.message.cursize || cl->netchan.message2.cursize))
				{
					if (cl->netchan.message.overflowed)
					{
						SZ_Clear (&cl->netchan.message);
						SZ_Clear (&cl->datagram);
						SV_BroadcastPrintf (PRINT_HIGH, "%s overflowed\n", cl->name);
						SV_DropClient (cl);
						continue;
					}
					Netchan_Transmit (&cl->netchan, cl->netchan.message2.cursize, cl->netchan.message2_buf);
					SZ_Clear (&cl->netchan.message2);
				}
			}
		}

		// never let the time get too far off
		if (sv.time - svs.realtime > 100)
		{
			if (sv_showclamp->value)
				Com_Printf ("sv lowclamp\n");
			svs.realtime = sv.time - 100;
		}
		NET_Sleep(sv.time - svs.realtime);
		return;
	}

	// update ping based on the last known frame from all clients
	SV_CalcPings ();

	// give the clients some timeslices
	SV_GiveMsec ();

	// High-speed demo playback (>16x, e.g. 32x / 64x): pump extra demo packets when svs.realtime
	// is well ahead of sv.time instead of clamping them away in SV_RunGameFrame.
	if (sv.state == ss_demo && sv.demofile && !sv_paused->value && !SV_DemoStopped ())
	{
		extern int SV_DemoFastForwardStep (int max_packets);
		extern int SV_DemoClientActive (void);
		int frame_ms = SV_DemoFrameMsec ();
		int extra = (frame_ms > 0) ? (int)((svs.realtime - sv.time) / frame_ms) : 0;
		if (extra > 16 && SV_DemoClientActive ())
		{
			int to_skip = extra - 1;
			int skipped;
			if (to_skip > 16)
				to_skip = 16;
			skipped = SV_DemoFastForwardStep (to_skip);
			sv.framenum += skipped;
			sv.time = sv.framenum * frame_ms;
		}
	}

	// a demo that plays faster than a message a frame has several frames due: each is run and its message sent, with the
	// client taking it in before the next goes (the loopback queue holds a few packets). The time not yet played stays.
	due = SV_DemoFramesDue ();
	realtime = svs.realtime;
	for (i = 0; i < due; i++)
	{
		if (due > 1)
			CL_ReadPackets ();

		// let everything in the world think and move
		SV_RunGameFrame ();
#ifdef KP_OPTIONAL_RAGDOLL
		rd_joy_server_frame_end ();
#endif

		SV_GameSpyFrame ();
		SV_Vote_Frame ();
		SV_CheckKPXOptionsSync ();

		// send messages back to the clients that had packets read this frame
		SV_SendClientMessages ();

		if (!SV_DemoPlaying () || SV_DemoStopped ())
			break;		// the demo has ended (or waits at its end)
	}
	if (due > 1)
		svs.realtime = realtime < sv.time ? realtime : (int)sv.time;

	// save the entire world state if recording a serverdemo
	SV_RecordDemoMessage ();

	// send a heartbeat to the master if needed
	Master_Heartbeat ();

	// clear teleport flags, etc for next frame
	SV_PrepWorldFrame ();

}

//============================================================================

/*
================
Master_Heartbeat

Send a message to the master every few minutes to
let it know we are alive, and log information
================
*/
#define	HEARTBEAT_SECONDS	300
void Master_Heartbeat (void)
{
	char		*string;
	int			i;

	
	if (!dedicated || !dedicated->value)
		return;		// only dedicated servers send heartbeats

	if (!public_server || !public_server->value)
		return;		// a private dedicated game

	// check for time wraparound
	if (svs.last_heartbeat > svs.realtime)
		svs.last_heartbeat = svs.realtime;

	if (svs.realtime - svs.last_heartbeat < HEARTBEAT_SECONDS*1000)
		return;		// not time to send yet

	svs.last_heartbeat = svs.realtime;

	// send the same string that we would give for a status OOB command
	string = SV_StatusString();

	// send to group master
	for (i=0 ; i<MAX_MASTERS ; i++)
		if (master_adr[i].port)
		{
			Com_Printf ("Sending heartbeat to %s\n", NET_AdrToString (master_adr[i]));
			Netchan_OutOfBandPrint (NS_SERVER, master_adr[i], "heartbeat\n%s", string);
		}
}

/*
=================
Master_Shutdown

Informs all masters that this server is going down
=================
*/
void Master_Shutdown (void)
{
	int			i;

	if (!dedicated || !dedicated->value)
		return;		// only dedicated servers send heartbeats

	if (!public_server || !public_server->value)
		return;		// a private dedicated game

	// send to group master
	for (i=0 ; i<MAX_MASTERS ; i++)
		if (master_adr[i].port)
		{
			if (i > 0)
				Com_Printf ("Sending heartbeat to %s\n", NET_AdrToString (master_adr[i]));
			Netchan_OutOfBandPrint (NS_SERVER, master_adr[i], "shutdown");
		}
}

//============================================================================


/*
=================
SV_UserinfoChanged

Pull specific info from a newly changed userinfo string
into a more C freindly form.
=================
*/
void SV_UserinfoChanged (client_t *cl)
{
	char	*val;
	int		i;

	// call prog code to allow overrides
	ge->ClientUserinfoChanged (cl->edict, cl->userinfo);
	
	// name for C code
	strncpy (cl->name, Info_ValueForKey (cl->userinfo, "name"), sizeof(cl->name)-1);
	// mask off high bit
	for (i=0 ; i<sizeof(cl->name) ; i++)
		cl->name[i] &= 127;

	// rate command
	val = Info_ValueForKey (cl->userinfo, "rate");
	if (strlen(val))
	{
		i = atoi(val);
		cl->rate = i;
		if (cl->rate < 100)
			cl->rate = 100;
		if (cl->rate > 15000)
			cl->rate = 15000;
	}
	else
		cl->rate = 5000;

	// msg command
	// ver command (Kingpin addition: client_version)
	val = Info_ValueForKey (cl->userinfo, "ver");
	if (val && strlen(val))
	{
		i = atoi(val);
		cl->client_version = i;
		if (cl->client_version < 100)
			cl->client_version = 100;
	}
	else
		cl->client_version = 100;

	// msg command
	val = Info_ValueForKey (cl->userinfo, "msg");
	if (strlen(val))
	{
		cl->messagelevel = atoi(val);
	}

}


//============================================================================

/*
===============
SV_Init

Only called at quake2.exe startup, not for each game
===============
*/
void SV_Init (void)
{
	SV_InitOperatorCommands	();
	SV_Vote_Init ();

	rcon_password = Cvar_Get ("rcon_password", "", 0);
	Cvar_Get ("skill", "1", 0);
	Cvar_Get ("deathmatch", "0", CVAR_LATCH);
	Cvar_Get ("coop", "0", CVAR_LATCH);
	Cvar_Get ("dmflags", "784", CVAR_SERVERINFO|CVAR_ARCHIVE);
	Cvar_Get ("g_weapon_cancel", "1", CVAR_SERVERINFO|CVAR_ARCHIVE);
	Cvar_Get ("g_select_empty", "0", CVAR_ARCHIVE);
	Cvar_Get ("g_cashspawndelay", "5", CVAR_ARCHIVE);
	Cvar_Get ("fraglimit", "0", CVAR_SERVERINFO);
	Cvar_Get ("timelimit", "0", CVAR_SERVERINFO);
	Cvar_Get ("cashlimit", "0", CVAR_SERVERINFO);
	Cvar_Get ("cheats", "0", CVAR_SERVERINFO|CVAR_LATCH);
	Cvar_Get ("protocol", va("%i", PROTOCOL_VERSION), CVAR_SERVERINFO|CVAR_NOSET);;
	maxclients = Cvar_Get ("maxclients", "1", CVAR_SERVERINFO | CVAR_LATCH);
	hostname = Cvar_Get ("hostname", "noname", CVAR_SERVERINFO | CVAR_ARCHIVE);
	timeout = Cvar_Get ("timeout", "125", 0);
	zombietime = Cvar_Get ("zombietime", "2", 0);
	sv_showclamp = Cvar_Get ("showclamp", "0", 0);
	sv_paused = Cvar_Get ("paused", "0", 0);
	sv_timedemo = Cvar_Get ("timedemo", "0", 0);
	SV_DemoInit ();
	sv_enforcetime = Cvar_Get ("sv_enforcetime", "0", 0);
	allow_download = Cvar_Get ("allow_download", "1", 0);
	allow_download_players  = Cvar_Get ("allow_download_players", "1", CVAR_ARCHIVE);
	allow_download_models = Cvar_Get ("allow_download_models", "1", 0);
	allow_download_sounds = Cvar_Get ("allow_download_sounds", "1", 0);
	allow_download_maps	  = Cvar_Get ("allow_download_maps", "1", 0);
	g_vehicle_test = Cvar_Get ("g_vehicle_test", "0", 0);
	net_origin_offset = Cvar_Get ("net_origin_offset", "1", 0);
	voice_test = Cvar_Get ("voice_test", "1.0", 0);

	// kpded2's game-feature extensions (server.h): what this server has, what the game DLL uses, the game's idle switch
	sv_features = Cvar_Get ("sv_features", va ("%i", SV_FEATURES), CVAR_NOSET);
	g_features = Cvar_Get ("g_features", "0", CVAR_NOSET);
	g_idle = Cvar_Get ("g_idle", "0", CVAR_NOSET);
	sv_uptime = Cvar_Get ("sv_uptime", "0", 0);
	sv_compress = Cvar_Get ("sv_compress", "1", 0);			// 1: compressed spawn data for clients that sent "cmp=1" (kpded2)
	sv_snap_nearest = Cvar_Get ("sv_snap_nearest", "0", 0);	// 1: round the positions of clients that sent "snp" (as kpded2)
	Cvar_Get ("sv_pmove_rules", "0", 0);					// Step 5a 1.2: pmove rules bitmask (0 = stock 1.21, 15 = kpded2, 31 = kpx 5a)
	sv_kpx_force = Cvar_Get ("sv_kpx_force", "0", CVAR_SERVERINFO | CVAR_ARCHIVE);	// 1: force KPX-only protocol even on standard IBSP maps
	sv_require_kpx = Cvar_Get ("sv_require_kpx", "0", CVAR_SERVERINFO | CVAR_ARCHIVE);	// 1: require Full KPX clients without forcing Protocol 33
	sv_kpx_advertise = Cvar_Get ("sv_kpx_advertise", "1", CVAR_ARCHIVE);	// 1: notify legacy clients about KPX once per connection
	sv_start_time = time (NULL);
	sv_randseed = (unsigned int)strtoul (Cvar_Get ("sv_seed", "0", CVAR_NOSET)->string, NULL, 10);
	if (!sv_randseed)
		Sys_RandomBytes (&sv_randseed, sizeof(sv_randseed));
	sv_noreload = Cvar_Get ("sv_noreload", "0", 0);

	if (!dedicated->value)
		public_server = Cvar_Get ("public", "0", 0);
	else
		public_server = Cvar_Get ("public", "1", 0);

	sv_reconnect_limit = Cvar_Get ("sv_reconnect_limit", "3", CVAR_ARCHIVE);
	Cvar_Get ("sv_autorecord", "50", CVAR_ARCHIVE);

	SZ_Init (&net_message, net_message_buffer, sizeof(net_message_buffer));
}

/*
==================
SV_FinalMessage

Used by SV_Shutdown to send a final message to all
connected clients before the server goes down.  The messages are sent immediately,
not just stuck on the outgoing message list, because the server is going
to totally exit after returning from this function.
==================
*/
void SV_FinalMessage (char *message, qboolean reconnect)
{
	int			i;
	client_t	*cl;
	
	SZ_Init (&net_message, net_message_buffer, sizeof(net_message_buffer));
	MSG_WriteByte (&net_message, svc_print);
	MSG_WriteByte (&net_message, PRINT_HIGH);
	MSG_WriteString (&net_message, message);

	if (reconnect)
		MSG_WriteByte (&net_message, svc_reconnect);
	else
		MSG_WriteByte (&net_message, svc_disconnect);

	// send it twice
	// stagger the packets to crutch operating system limited buffers

	for (i=0, cl = svs.clients ; i<maxclients->value ; i++, cl++)
		if (cl->state >= cs_connected)
			Netchan_Transmit (&cl->netchan, net_message.cursize
			, net_message.data);

	for (i=0, cl = svs.clients ; i<maxclients->value ; i++, cl++)
		if (cl->state >= cs_connected)
			Netchan_Transmit (&cl->netchan, net_message.cursize
			, net_message.data);
}



/*
================
SV_Shutdown

Called when each game quits,
before Sys_Quit or Sys_Error
================
*/
void SV_Shutdown (char *finalmsg, qboolean reconnect)
{
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_server_shutdown ();
#endif
	SV_GameSpyShutdown ();
	SV_Vote_Reset ();

	if (svs.clients)
		SV_FinalMessage (finalmsg, reconnect);

	Master_Shutdown ();
	SV_ShutdownGameProgs ();

	// free current level
	if (sv.demofile)
		fclose (sv.demofile);
	SV_FreeLevelBuffers ();
	memset (&sv, 0, sizeof(sv));
	Com_SetServerState (sv.state);

	// free server static data
	if (svs.clients)
	{
		int ci;
		int max_ci = maxclients ? (int)maxclients->value : 0;
		for (ci = 0; ci < max_ci; ci++)
		{
			SV_FreeDownload (&svs.clients[ci]);
			SV_CleanupClientKPX (&svs.clients[ci]);
		}
		Z_Free (svs.clients);
	}
	if (svs.client_entities)
		Z_Free (svs.client_entities);
	if (svs.demofile)
		fclose (svs.demofile);
	memset (&svs, 0, sizeof(svs));
}

/*
==================
SV_GameSpyBasic, SV_GameSpyInfo, SV_GameSpyRules, SV_GameSpyPlayers

The sections of a GameSpy query reply (sv_gamespy.c), as backslash-separated keys and values
==================
*/
void SV_GameSpyBasic (char *out)
{
	cvar_t	*location;

	/* The default is "0", as in the original game. */
	location = Cvar_Get ("location", "0", 0);
	sprintf (out, "\\gamename\\%s\\gamever\\%s\\location\\%s", "kingpin", Com_VersionString (), location->string);
}

void SV_GameSpyInfo (char *out)
{
	int		i;
	cvar_t	*cv;
	int		numplayers;

	{
	client_t	*cl;
	char	buf[200];

		numplayers = 0;
		cv = Cvar_Get ("hostname", "0", 0);
		sprintf (buf, "\\hostname\\%s", cv->string);
		strcat (out, buf);
		cv = Cvar_Get ("port", "0", 0);
		sprintf (buf, "\\hostport\\%d", atoi (cv->string));
		strcat (out, buf);
		cv = Cvar_Get ("mapname", "0", 0);
		sprintf (buf, "\\mapname\\%s", cv->string);
		strcat (out, buf);
		cv = Cvar_Get ("gamename", "0", 0);
		sprintf (buf, "\\gametype\\%s", cv->string);
		strcat (out, buf);
		{
			int numbots = 0;
			for (i=0 ; i<maxclients->value ; i++)
			{
				cl = &svs.clients[i];
				if (cl->state == cs_connected || cl->state == cs_spawned)
				{
					unsigned char c0 = (unsigned char)cl->name[0];
					if (c0 == '+' || c0 == 0xAB)
						numbots++;
					else
						numplayers++;
				}
			}
			sprintf (buf, "\\numplayers\\%d\\numhumans\\%d\\numbots\\%d", numplayers, numplayers, numbots);
			strcat (out, buf);
		}
		sprintf (buf, "\\maxplayers\\%d", (int)maxclients->value);
		strcat (out, buf);
		sprintf (buf, "\\gamemode\\%s", "openplaying");
		strcat (out, buf);
	}
}

void SV_GameSpyRules (char *out)
{
	strcpy (out, SV_BrowserInfo ());
}

void SV_GameSpyPlayers (char *out)
{
	int			count;
	int			i;

	count = 0;
	for (i=0 ; i<maxclients->value ; i++)
	{
		client_t	*cl;
		char		player[192];

		cl = &svs.clients[i];
		if (cl->state == cs_connected || cl->state == cs_spawned)
		{
			Com_sprintf (player, sizeof(player), "\\player_%d\\%s\\frags_%d\\%d\\ping_%d\\%d\\deaths_%d\\%d",
				count, cl->name, count, cl->edict->client->ps.stats[STAT_FRAGS], count, cl->ping, count, cl->edict->client->ps.stats[22]);
			if (svs.game_features & GMF_CLIENTTEAM)		// kpded2: the game keeps the player's team in gclient_s (server.h)
				Com_sprintf (player + strlen (player), sizeof(player) - (int)strlen (player), "\\team_%d\\%d",
					count, SV_GCLIENT_EXT (cl->edict)->team);
			strcat (out, player);
			count++;
		}
	}
}
