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
/*
 * cl_srvlist.h: the parser of servers.txt, the engine-independent part.
 *
 * servers.txt (in the game's base directory, the cvar cl_serverlist names it) lists public servers for the Join Server menu, one
 * "host[:port]" per line (an IPv4 address or a host name; the port defaults to the server port, 31510, when the caller resolves it).
 * Blank lines are ignored; "//" and "#" start a comment, whole-line or after the address; spaces and tabs around an entry are trimmed.
 * Every other line that is not an address is reported to the caller once with its line number, never dropped silently. A repeated
 * entry (same text, any case) is reported and ignored. No engine dependency: the engine (cl_main.c)
 * uses it.
 */
#ifndef CL_SRVLIST_H
#define CL_SRVLIST_H

#define SRVL_MAX_ADDR	64		// one entry's text, terminator included (host[:port])

typedef struct
{
	char	text[SRVL_MAX_ADDR];
	int		line;				// 1-based line number in the file
} srvl_entry_t;

// called for every line that is bad or ignored: its number and a reason
typedef void (*srvl_report_t) (void *ctx, int line, const char *msg);

/*
 * Parses len bytes of text. Stores up to maxout entries in out (in file order) and returns how many were stored;
 * *total (may be NULL) gets the number of valid, unique entries in the file, so a caller sees that maxout was exceeded.
 */
int SRVL_Parse (const char *text, int len, srvl_entry_t *out, int maxout, int *total, srvl_report_t report, void *ctx);

/*
 * GameSpy status replies. The servers of servers.txt are listed by their QUERY port (observed on the wire, 2026-12-03): they ignore the
 * Quake II "info" packet and answer a plain datagram "\status\" (no 0xffffffff header) with a key/value string such as
 * "\gamename\kingpin\hostname\Name\hostport\31510\mapname\kpdm2\gametype\...\numplayers\0\maxplayers\16\...\queryid\1.1\final\".
 * A reply may be split over several datagrams (queryid N.M, the last ends with \final\) and may carry player lists. Every datagram is parsed
 * into the same srvl_gs_t, which keeps what each one had, so the entry can be shown from the first datagram on.
 * The game port to connect to is hostport; only when it is absent is the query port plus 10 used (SRVL_GSGamePort).
 */
#define SRVL_GS_MAXLEN		4096		// a datagram longer than this is not parsed

typedef struct
{
	char	hostname[48];
	char	mapname[24];
	char	gametype[24];
	int		numplayers;				// -1 when not (yet) given
	int		numhumans;				// -1 when not directly provided by server
	int		numbots;				// -1 when not directly provided by server
	int		maxplayers;
	int		hostport;				// 0 when not given
	int		gotany;					// at least one known key seen
	int		final;					// the \final\ marker was seen
	int		seen_players;			// distinct player_N keys observed
	int		human_players;			// distinct non-bot player_N keys observed
	int		bot_players;			// distinct bot ('+' / 0xAB) player_N keys observed
	unsigned long long	player_seen_mask;	// indices 0..63 already seen
	unsigned long long	player_bot_mask;	// indices 0..63 classified as bot
} srvl_gs_t;

void SRVL_GSInit (srvl_gs_t *gs);

/* returns 1 when name begins with JoyBot prefix '+' or high-bit 0xAB */
int SRVL_IsBotName (const char *name, int len);

/* returns human-only player count (omitting bots), or -1 if unknown */
int SRVL_GSHumanPlayers (const srvl_gs_t *gs);

/* merges one datagram into gs. Returns the number of known keys it had, or -1 when it is not a key/value reply (not starting with a backslash, empty, too long). */
int SRVL_GSParse (srvl_gs_t *gs, const char *data, int len);

/* the port to connect to: hostport, else queryport + 10 */
int SRVL_GSGamePort (const srvl_gs_t *gs, int queryport);

/*
 * Join Server rows. The list shares the screen with the main-menu plaque on the left, so its width depends on the
 * screen: SRVL_Layout picks the columns that fit (the game type only when there is room), SRVL_FitText cuts a text to its column with an ellipsis
 * (never longer than the column), SRVL_SplitInfo takes a Quake II style info string "name map n/m" apart (the name may contain spaces; a string
 * without an "n/m" last word is all name), and SRVL_FormatRow builds a row of exactly layout.cols characters.
 */
#define SRVL_MAP_W			8
#define SRVL_PLAYERS_W		5
#define SRVL_TYPE_W			10
#define SRVL_PING_W			4		// "%4i", milliseconds
#define SRVL_MIN_COLS		30
#define SRVL_MAX_COLS		64
#define SRVL_MIN_NAME_W		8
#define SRVL_ROW_SIZE		(SRVL_MAX_COLS + 8)

typedef struct
{
	int		cols;			// characters of one row
	int		namew;			// the name column
	int		showtype;		// the game type column is shown
} srvl_layout_t;

/* copies src to dst (dstsize >= width + 1), control characters become '?'; a text longer than width ends with the ellipsis, the whole still width long.
   Returns the length written. */
int SRVL_FitText (char *dst, int dstsize, const char *src, int width, const char *ellipsis);

void SRVL_Layout (srvl_layout_t *lay, int availcols);

/* returns 1 when info ended with "n/m" (*num, *max set); name and map are always set (map may be empty) */
int SRVL_SplitInfo (const char *info, char *name, int namesize, char *map, int mapsize, int *num, int *max);

/* out must hold SRVL_ROW_SIZE. num/max < 0: unknown. ping < 0: unknown. */
void SRVL_FormatRow (char *out, int outsize, const srvl_layout_t *lay, const char *name, const char *map, int num, int max,
	const char *gametype, int ping);

/*
 * The master server (observed on the wire 2026-12-03, see the "Online play" page of kp-docs): GameSpy list protocol over TCP, port 28900. The master speaks first
 * ("\basic\secure\<6 letters>"); the client answers with its game name and a validate string made from the challenge and the game's key
 * (SRVL_GSSecKey, the public "gsmsalg" algorithm, enctype 0), then asks for the list; the reply is "\ip\a.b.c.d:port" repeated, ended by "\final\".
 * The addresses are the servers' QUERY ports, the same as servers.txt.
 */
#define SRVL_MASTER_PORT		28900
#define SRVL_MASTER_MAXREPLY	(64 * 1024)

/* the validate string for a challenge; dstsize >= 4 * ((strlen(challenge) + 2) / 3) + 1. Returns the length, 0 on a bad challenge (empty or over 65). */
int SRVL_GSSecKey (char *dst, int dstsize, const char *challenge, const char *key);

/* the 6 letters after "\secure\" in the master's first message; returns 1 and fills out with 1 to outsize - 1 letters (at most 65), or 0 when the greeting has no challenge yet:
   letters that run to the end of the data are taken only once there are 6 */
int SRVL_MasterChallenge (const char *data, int len, char *out, int outsize);

/* "\gamename\<g>\gamever\<v>\location\0\validate\<val>\final\" and "\list\gamename\<g>\final\"; return the length, -1 when it does not fit */
int SRVL_MasterHello (char *out, int outsize, const char *gamename, const char *gamever, const char *validate);
int SRVL_MasterListQuery (char *out, int outsize, const char *gamename);

/* the list reply (all of it, in one buffer). Entries are "a.b.c.d:port", an IPv4 address and a port; anything
   else, a repeat included, is reported and skipped. *final tells that "\final\" was seen: a reply without it was cut off. Returns the stored count. */
int SRVL_MasterParseList (const char *data, int len, srvl_entry_t *out, int maxout, int *total, int *final, srvl_report_t report, void *ctx);

/* "host[:port]" -> host and port (defport when none); returns 0 when it is not valid */
int SRVL_SplitHostPort (const char *spec, char *host, int hostsize, int *port, int defport);

/* the text of servers.txt for these entries (a header comment first); returns its length, -1 when it does not fit */
int SRVL_FormatList (char *out, int outsize, const srvl_entry_t *e, int n, const char *source);

#endif
