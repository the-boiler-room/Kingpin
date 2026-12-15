/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/
// sv_gamespy.c -- GameSpy server reporting for public dedicated servers
//
// A public dedicated server announces itself to the GameSpy master server and answers GameSpy status queries, so
// that server browsers can list it. Everything is plain text over UDP, as backslash-separated keys and values:
//
//   to the master (UDP port 27900), at start and every five minutes:
//       \heartbeat\<query port>\gamename\kingpin
//   queries arriving on the query port (the game port - 10), and what is sent back:
//       \basic\              \gamename\ \gamever\ \location\ (keys, each with its value)
//       \info\               \hostname\ \hostport\ \mapname\ \gametype\ \numplayers\ \maxplayers\ \gamemode\ (likewise)
//       \rules\              the server info string
//       \players\            \player_N\ \frags_N\ \ping_N\ \deaths_N\ for each player
//       \status\             basic, info, rules and players
//       \packets\            the same four, each in a datagram of its own
//       \echo\<text>         \echo\<text>
//       \secure\<challenge>  \validate\<response> (see SV_GameSpyResponse)
//   A reply is one or more datagrams of at most GS_PAYLOAD bytes of key/value text, split between pairs. Each one
//   ends with \queryid\<query number>.<datagram number>, and the last one of a reply also carries \final\.

#include "../qcommon/q_socket.h"
#include "server.h"

#define	GS_MASTER			"master.gamespy.com"
#define	GS_MASTER_PORT		27900
#define	GS_GAMENAME			"kingpin"
#define	GS_SECRET			"QFWxY2"		// the game's key for the \secure\ challenge
#define	GS_HEARTBEAT_MSEC	300000
#define	GS_PAYLOAD			1350			// key/value text per datagram
#define	GS_SECTION			32768			// room for one section (players of a full server)

static struct
{
	qboolean	active;
	SOCKET		query;				// bound to the query port
	SOCKET		master;				// connected to the master
	int			queryport;
	int			lastbeat;			// Sys_Milliseconds of the last heartbeat
	qboolean	beatdue;
	int			queries;			// queries answered so far (the queryid key)
} gs = {false, INVALID_SOCKET, INVALID_SOCKET};

// one reply being put together
typedef struct
{
	struct sockaddr	to;
	int				tolen;
	int				datagrams;
	int				len;
	char			text[GS_PAYLOAD + 64];
} gsreply_t;

/*
==================
SV_GameSpyAddress

host NULL means any address
==================
*/
static qboolean SV_GameSpyAddress (const char *host, int port, struct sockaddr_in *adr)
{
	struct hostent	*h;

	memset (adr, 0, sizeof(*adr));
	adr->sin_family = AF_INET;
	adr->sin_port = htons ((unsigned short)port);
	if (!host)
	{
		adr->sin_addr.s_addr = INADDR_ANY;
		return true;
	}
	adr->sin_addr.s_addr = inet_addr (host);
	if (adr->sin_addr.s_addr != INADDR_NONE || !strcmp (host, "255.255.255.255"))
		return true;
	h = gethostbyname (host);
	if (!h)
		return false;
	memcpy (&adr->sin_addr.s_addr, h->h_addr_list[0], sizeof(adr->sin_addr.s_addr));	// an IPv4 address: 4 bytes
	return true;
}

static void SV_GameSpyClose (void)
{
	if (gs.query != INVALID_SOCKET)
		closesocket (gs.query);
	if (gs.master != INVALID_SOCKET)
		closesocket (gs.master);
	gs.query = gs.master = INVALID_SOCKET;
#ifdef _WIN32
	if (gs.active)
		WSACleanup ();
#endif
	gs.active = false;
}

/*
==================
SV_GameSpyInit

Opens the query socket on queryport (at the address of the "ip" cvar; "localhost" means every address) and the
socket to the master. Dedicated servers only. Returns false when GameSpy reporting is not available.
==================
*/
qboolean SV_GameSpyInit (int queryport, char *ip)
{
#ifdef _WIN32
	WSADATA				wsa;
#endif
	struct sockaddr_in	adr;
	kp_ioctlarg_t		nonblocking = 1;

	SV_GameSpyClose ();
	if (!dedicated->value)
		return false;
#ifdef _WIN32
	if (WSAStartup (MAKEWORD(1, 1), &wsa))
		return false;
#endif
	gs.active = true;

	gs.query = socket (AF_INET, SOCK_DGRAM, 0);
	gs.master = socket (AF_INET, SOCK_DGRAM, 0);
	if (gs.query == INVALID_SOCKET || gs.master == INVALID_SOCKET)
	{
		SV_GameSpyClose ();
		return false;
	}

	if (!SV_GameSpyAddress (ip, queryport, &adr))
		adr.sin_addr.s_addr = INADDR_ANY;
	if (adr.sin_addr.s_addr == htonl (INADDR_LOOPBACK))
		adr.sin_addr.s_addr = INADDR_ANY;
	if (bind (gs.query, (struct sockaddr *)&adr, sizeof(adr)) == SOCKET_ERROR
		|| ioctlsocket (gs.query, FIONBIO, &nonblocking) == SOCKET_ERROR)
	{
		Com_Printf ("GameSpy: cannot use query port %i\n", queryport);
		SV_GameSpyClose ();
		return false;
	}

	// without the master the server still answers queries (browsers that know its address)
	if (!SV_GameSpyAddress (GS_MASTER, GS_MASTER_PORT, &adr)
		|| connect (gs.master, (struct sockaddr *)&adr, sizeof(adr)) == SOCKET_ERROR)
	{
		Com_Printf ("GameSpy: cannot reach %s, no heartbeats\n", GS_MASTER);
		closesocket (gs.master);
		gs.master = INVALID_SOCKET;
	}

	gs.queryport = queryport;
	gs.beatdue = true;
	return true;
}

void SV_GameSpyShutdown (void)
{
	SV_GameSpyClose ();
}

static void SV_GameSpyHeartbeat (void)
{
	char	text[128];

	Com_sprintf (text, sizeof(text), "\\heartbeat\\%i\\gamename\\%s", gs.queryport, GS_GAMENAME);
	send (gs.master, text, strlen (text), 0);
	gs.lastbeat = Sys_Milliseconds ();
	gs.beatdue = false;
}

/*
==================
SV_GameSpySend

Sends what the reply holds (if anything) as one datagram
==================
*/
static void SV_GameSpySend (gsreply_t *r)
{
	if (!r->len)
		return;
	r->datagrams++;
	r->len += sprintf (r->text + r->len, "\\queryid\\%i.%i", gs.queries, r->datagrams);
	sendto (gs.query, r->text, r->len, 0, &r->to, r->tolen);
	r->len = 0;
	r->text[0] = 0;
}

/*
==================
SV_GameSpyAdd

Adds key/value text to the reply, one \key\value pair at a time, sending a datagram whenever the next pair would not
fit. A single pair longer than a datagram is left out.
==================
*/
static void SV_GameSpyAdd (gsreply_t *r, const char *text)
{
	const char	*pair, *end;
	int			len, fields;

	pair = text;
	while (*pair)
	{
		// a pair runs from its backslash to the backslash that starts the next pair
		for (end = pair, fields = 0; *end; end++)
			if (*end == '\\' && fields++ == 2)
				break;
		len = end - pair;
		if (len <= GS_PAYLOAD)
		{
			if (r->len + len > GS_PAYLOAD)
				SV_GameSpySend (r);
			memcpy (r->text + r->len, pair, len);
			r->len += len;
			r->text[r->len] = 0;
		}
		pair = end;
	}
}

static void SV_GameSpySection (gsreply_t *r, void (*build) (char *out))
{
	static char	section[GS_SECTION];

	section[0] = 0;
	build (section);
	SV_GameSpyAdd (r, section);
}

/*
==================
SV_GameSpyResponse

The answer to a \secure\ challenge: the challenge bytes are encrypted with the game's key by the GameSpy variant of
RC4 (the key schedule is RC4's; for each byte the first index also advances by the byte itself plus one), then
written in base64 (A-Z a-z 0-9 + /), four characters for every three bytes, the last group padded with zero bytes.
==================
*/
static qboolean SV_GameSpyResponse (const char *challenge, char *out)
{
	static const char	base64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const char			*key = GS_SECRET;
	byte				s[256], data[130], t;
	int					i, a, b, len, keylen;

	len = strlen (challenge);
	if (len > 128)
		return false;
	memset (data, 0, sizeof(data));
	memcpy (data, challenge, len);

	keylen = strlen (key);
	for (i = 0; i < 256; i++)
		s[i] = i;
	for (i = 0, b = 0; i < 256; i++)
	{
		b = (b + s[i] + (byte)key[i % keylen]) & 255;
		t = s[i]; s[i] = s[b]; s[b] = t;
	}
	for (i = 0, a = 0, b = 0; i < len; i++)
	{
		a = (a + data[i] + 1) & 255;
		b = (b + s[a]) & 255;
		t = s[a]; s[a] = s[b]; s[b] = t;
		data[i] ^= s[(s[a] + s[b]) & 255];
	}

	for (i = 0; i < len; i += 3)
	{
		*out++ = base64[data[i] >> 2];
		*out++ = base64[((data[i] & 3) << 4) | (data[i+1] >> 4)];
		*out++ = base64[((data[i+1] & 15) << 2) | (data[i+2] >> 6)];
		*out++ = base64[data[i+2] & 63];
	}
	*out = 0;
	return true;
}

/*
==================
SV_GameSpyValue

The value after \key\ in a query, or NULL when the key is not there
==================
*/
static char *SV_GameSpyValue (const char *query, const char *key)
{
	static char	value[256];
	char		pattern[64];
	const char	*p;
	int			i;

	Com_sprintf (pattern, sizeof(pattern), "\\%s\\", key);
	p = strstr (query, pattern);
	if (!p)
		return NULL;
	p += strlen (pattern);
	for (i = 0; *p && *p != '\\' && i < sizeof(value) - 1; i++)
		value[i] = *p++;
	value[i] = 0;
	return value;
}

static void SV_GameSpyAnswer (const char *query, struct sockaddr *from, int fromlen)
{
	gsreply_t	r;
	char		challenge[256], text[512];
	char		*v;

	memset (&r, 0, sizeof(r));
	r.to = *from;
	r.tolen = fromlen;
	gs.queries++;

	if (SV_GameSpyValue (query, "basic"))
		SV_GameSpySection (&r, SV_GameSpyBasic);
	if (SV_GameSpyValue (query, "info"))
		SV_GameSpySection (&r, SV_GameSpyInfo);
	if (SV_GameSpyValue (query, "rules"))
		SV_GameSpySection (&r, SV_GameSpyRules);
	if (SV_GameSpyValue (query, "players"))
		SV_GameSpySection (&r, SV_GameSpyPlayers);
	if (SV_GameSpyValue (query, "status"))
	{
		SV_GameSpySection (&r, SV_GameSpyBasic);
		SV_GameSpySection (&r, SV_GameSpyInfo);
		SV_GameSpySection (&r, SV_GameSpyRules);
		SV_GameSpySection (&r, SV_GameSpyPlayers);
	}
	if (SV_GameSpyValue (query, "packets"))
	{
		SV_GameSpySection (&r, SV_GameSpyBasic);
		SV_GameSpySend (&r);
		SV_GameSpySection (&r, SV_GameSpyInfo);
		SV_GameSpySend (&r);
		SV_GameSpySection (&r, SV_GameSpyRules);
		SV_GameSpySend (&r);
		SV_GameSpySection (&r, SV_GameSpyPlayers);
	}
	v = SV_GameSpyValue (query, "echo");
	if (v)
	{
		Com_sprintf (text, sizeof(text), "\\echo\\%s", v);
		SV_GameSpyAdd (&r, text);
	}

	challenge[0] = 0;
	v = SV_GameSpyValue (query, "secure");
	if (v)
		strcpy (challenge, v);
	if (challenge[0])
	{
		strcpy (text, "\\validate\\");
		if (SV_GameSpyResponse (challenge, text + strlen (text)))
			SV_GameSpyAdd (&r, text);
	}

	SV_GameSpyAdd (&r, "\\final\\");
	SV_GameSpySend (&r);
}

/*
==================
SV_GameSpyFrame

Called every server frame: sends the heartbeat when it is due and answers the queries that have arrived
==================
*/
void SV_GameSpyFrame (void)
{
	struct sockaddr	from;
	kp_socklen_t	fromlen;
	int				len;
	char			query[1024];

	if (!gs.active || !public_server->value)
		return;

	if (gs.master != INVALID_SOCKET && (gs.beatdue || Sys_Milliseconds () - gs.lastbeat > GS_HEARTBEAT_MSEC))
		SV_GameSpyHeartbeat ();

	while (1)
	{
		fromlen = sizeof(from);
#ifdef _WIN32
		len = recvfrom (gs.query, query, sizeof(query) - 1, 0, &from, &fromlen);
#else
		// a longer datagram is cut to the buffer without an error here; MSG_TRUNC returns its full length instead
		len = recvfrom (gs.query, query, sizeof(query) - 1, MSG_TRUNC, &from, &fromlen);
		if (len >= (int)sizeof(query))
			continue;		// longer than any query: dropped, as Winsock does
#endif
		if (len == SOCKET_ERROR)
		{
			if (WSAGetLastError () == WSAEMSGSIZE)
				continue;		// longer than any query: dropped
			return;				// nothing more to read
		}
		query[len] = 0;
		SV_GameSpyAnswer (query, &from, fromlen);
	}
}
