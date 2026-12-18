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
 * cl_srvlist.c: the parser of servers.txt (see cl_srvlist.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "../qcommon/q_platform.h"
#include "cl_srvlist.h"

#define SRVL_MAX_LINE	256

static void Say (srvl_report_t report, void *ctx, int line, const char *msg)
{
	if (report)
		report (ctx, line, msg);
}

// returns NULL when s ("host" or "host:port", already trimmed) is a valid entry, else the reason
static const char *CheckAddr (const char *s)
{
	const char	*colon, *p;
	int			hostlen, dots, alldigits, i;

	colon = strchr (s, ':');
	if (colon && strchr (colon + 1, ':'))
		return "more than one ':' (IPv6 is not supported)";
	hostlen = colon ? (int)(colon - s) : (int)strlen (s);
	if (hostlen < 1)
		return "no host before the ':'";

	dots = 0;
	alldigits = 1;
	for (i = 0; i < hostlen; i++)
	{
		unsigned char c = (unsigned char)s[i];

		if (c == '.')
			dots++;
		else if (!isdigit (c))
			alldigits = 0;
		if (!(isalnum (c) || c == '.' || c == '-' || c == '_'))
			return "not an address (allowed: letters, digits, '.', '-', '_', then an optional :port)";
	}
	if (s[0] == '.' || s[hostlen - 1] == '.')
		return "empty part in the host name";
	for (i = 0; i + 1 < hostlen; i++)
		if (s[i] == '.' && s[i + 1] == '.')
			return "empty part in the host name";
	if (alldigits)
	{
		// an IPv4 address: exactly four numbers 0..255 (digits and dots only)
		int	part = 0, val = 0, ndig = 0;

		for (i = 0; i <= hostlen; i++)
		{
			if (i == hostlen || s[i] == '.')
			{
				if (ndig == 0 || val > 255)
					return "not a valid IPv4 address (four numbers 0 to 255)";
				part++;
				val = ndig = 0;
			}
			else
			{
				val = val * 10 + (s[i] - '0');
				ndig++;
				if (ndig > 3)
					return "not a valid IPv4 address (four numbers 0 to 255)";
			}
		}
		if (part != 4)
			return "not a valid IPv4 address (four numbers 0 to 255)";
	}
	else if (dots == 0 && hostlen > 0 && !isalpha ((unsigned char)s[0]))
		return "not an address";

	if (colon)
	{
		int	port = 0, n = 0;

		for (p = colon + 1; *p; p++)
		{
			if (!isdigit ((unsigned char)*p))
				return "the port is not a number";
			port = port * 10 + (*p - '0');
			if (++n > 5)
				return "the port is out of range (1 to 65535)";
		}
		if (n == 0)
			return "empty port after the ':'";
		if (port < 1 || port > 65535)
			return "the port is out of range (1 to 65535)";
	}
	return NULL;
}

int SRVL_Parse (const char *text, int len, srvl_entry_t *out, int maxout, int *total, srvl_report_t report, void *ctx)
{
	int		pos = 0, line = 0, nstored = 0, nvalid = 0, i;
	char	buf[SRVL_MAX_LINE];

	if (total)
		*total = 0;
	if (!text || len <= 0)
		return 0;
	if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
		pos = 3;		// UTF-8 byte order mark

	while (pos < len)
	{
		int		start = pos, n, toolong = 0, hasnul = 0;
		char	*s, *e, *c;
		const char	*why;

		while (pos < len && text[pos] != '\n')
			pos++;
		line++;
		n = pos - start;
		if (pos < len)
			pos++;		// the '\n'

		if (n >= (int)sizeof(buf))
		{
			toolong = 1;
			n = (int)sizeof(buf) - 1;
		}
		memcpy (buf, text + start, n);
		buf[n] = 0;
		for (i = 0; i < n; i++)
			if (!buf[i])
				hasnul = 1;
		if (hasnul)
		{
			Say (report, ctx, line, "contains a NUL byte; the line is ignored");
			continue;
		}
		if ((c = strstr (buf, "//")) != NULL)
			*c = 0;
		if ((c = strchr (buf, '#')) != NULL)
			*c = 0;
		s = buf;
		while (*s == ' ' || *s == '\t' || *s == '\r')
			s++;
		e = s + strlen (s);
		while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
			e--;
		*e = 0;
		if (!*s)
		{
			if (toolong)
				Say (report, ctx, line, "line too long; ignored");
			continue;
		}
		if (strlen (s) >= SRVL_MAX_ADDR)
		{
			Say (report, ctx, line, "entry too long; ignored");
			continue;
		}
		if (strpbrk (s, " \t"))
		{
			Say (report, ctx, line, "more than one word on the line (expected ip:port); ignored");
			continue;
		}
		why = CheckAddr (s);
		if (why)
		{
			char	msg[160];

			strcpy (msg, why);
			strcat (msg, "; ignored");
			Say (report, ctx, line, msg);
			continue;
		}
		// a repeated entry
		for (i = 0; i < nstored; i++)
		{
			const char	*a = out[i].text, *b = s;

			while (*a && *b && tolower ((unsigned char)*a) == tolower ((unsigned char)*b))
				a++, b++;
			if (!*a && !*b)
				break;
		}
		if (i < nstored)
		{
			Say (report, ctx, line, "repeats an earlier line; ignored");
			continue;
		}
		nvalid++;
		if (nstored < maxout)
		{
			strcpy (out[nstored].text, s);
			out[nstored].line = line;
			nstored++;
		}
		else
		{
			// not stored, so the repeat check above only sees the stored ones: an over-cap repeat counts twice (harmless, the cap is the news)
		}
	}
	if (total)
		*total = nvalid;
	return nstored;
}

/* ------------------------------------------------------------------------------------------------------------------------------------ */

void SRVL_GSInit (srvl_gs_t *gs)
{
	memset (gs, 0, sizeof(*gs));
	gs->numplayers = -1;
	gs->numhumans = -1;
	gs->numbots = -1;
	gs->maxplayers = -1;
}

int SRVL_IsBotName (const char *name, int len)
{
	unsigned char c;

	if (!name || len <= 0)
		return 0;
	c = (unsigned char)name[0];
	return (c == '+' || c == 0xAB) ? 1 : 0;
}

int SRVL_GSHumanPlayers (const srvl_gs_t *gs)
{
	if (!gs)
		return -1;
	if (gs->numhumans >= 0)
		return gs->numhumans;
	if (gs->seen_players > 0)
	{
		if (gs->numplayers >= 0 && gs->numplayers > gs->seen_players)
		{
			int est = gs->numplayers - gs->bot_players;
			return est > 0 ? est : 0;
		}
		return gs->human_players;
	}
	return gs->numplayers;
}

static void GSCopy (char *dst, int dstsize, const char *v, int n)
{
	int		i, o = 0;

	for (i = 0; i < n && o < dstsize - 1; i++)
		dst[o++] = ((unsigned char)v[i] < 32 || v[i] == 127) ? '?' : v[i];
	dst[o] = 0;
}

static int GSInt (const char *v, int n)
{
	int		val = 0, i = 0, neg = 0;

	if (n > 0 && v[0] == '-')
		neg = i = 1;
	for (; i < n && v[i] >= '0' && v[i] <= '9'; i++)
	{
		val = val * 10 + (v[i] - '0');
		if (val > 1000000)
			break;
	}
	return neg ? -val : val;
}

#define GSKEY(s) ((int)strlen (s) == ke - ks && !_strnicmp (data + ks, s, ke - ks))

int SRVL_GSParse (srvl_gs_t *gs, const char *data, int len)
{
	int		pos = 1, known = 0;

	if (!data || len < 2 || len > SRVL_GS_MAXLEN || data[0] != '\\')
		return -1;

	while (pos < len)
	{
		int		ks = pos, ke, vs, ve;

		while (pos < len && data[pos] != '\\')
			pos++;
		ke = pos;
		if (pos >= len)
			break;				// a key without its closing backslash: cut off, ignored
		pos++;
		vs = pos;
		while (pos < len && data[pos] != '\\')
			pos++;
		ve = pos;
		if (pos < len)
			pos++;

		if (GSKEY ("hostname"))
			GSCopy (gs->hostname, sizeof(gs->hostname), data + vs, ve - vs), known++;
		else if (GSKEY ("mapname") || GSKEY ("map"))
			GSCopy (gs->mapname, sizeof(gs->mapname), data + vs, ve - vs), known++;
		else if (GSKEY ("gametype"))
			GSCopy (gs->gametype, sizeof(gs->gametype), data + vs, ve - vs), known++;
		else if (GSKEY ("numplayers"))
			gs->numplayers = GSInt (data + vs, ve - vs), known++;
		else if (GSKEY ("numhumans"))
			gs->numhumans = GSInt (data + vs, ve - vs), known++;
		else if (GSKEY ("numbots"))
			gs->numbots = GSInt (data + vs, ve - vs), known++;
		else if (GSKEY ("maxplayers"))
			gs->maxplayers = GSInt (data + vs, ve - vs), known++;
		else if (ke - ks > 7 && !_strnicmp (data + ks, "player_", 7))
		{
			int		pidx = GSInt (data + ks + 7, ke - (ks + 7));
			int		is_bot = SRVL_IsBotName (data + vs, ve - vs);

			if (pidx >= 0 && pidx < 64)
			{
				unsigned long long bit = (1ULL << (unsigned)pidx);
				if (!(gs->player_seen_mask & bit))
				{
					gs->player_seen_mask |= bit;
					gs->seen_players++;
					if (is_bot)
					{
						gs->player_bot_mask |= bit;
						gs->bot_players++;
					}
					else
					{
						gs->human_players++;
					}
				}
			}
			else
			{
				gs->seen_players++;
				if (is_bot)
					gs->bot_players++;
				else
					gs->human_players++;
			}
			known++;
		}
		else if (GSKEY ("hostport"))
		{
			int		port = GSInt (data + vs, ve - vs);

			if (port >= 1 && port <= 65535)
				gs->hostport = port;
			known++;
		}
		else if (GSKEY ("gamename") || GSKEY ("gamever") || GSKEY ("queryid"))
			known++;
		else if (GSKEY ("final"))
		{
			gs->final = 1;
			known++;
		}
	}
	if (known)
		gs->gotany = 1;
	return known;
}

int SRVL_GSGamePort (const srvl_gs_t *gs, int queryport)
{
	int		p;

	if (gs->hostport >= 1 && gs->hostport <= 65535)
		return gs->hostport;
	p = queryport + 10;
	return p > 65535 ? queryport : p;
}

/* ------------------------------------------------------------------------------------------------------------------------------------ */
/* Join Server rows */

int SRVL_FitText (char *dst, int dstsize, const char *src, int width, const char *ellipsis)
{
	int		len = (int)strlen (src), elen = ellipsis ? (int)strlen (ellipsis) : 0, n, i;

	if (dstsize < 1)
		return 0;
	if (width > dstsize - 1)
		width = dstsize - 1;
	if (width < 0)
		width = 0;
	if (len <= width)
		n = len;
	else if (elen > 0 && width > elen)
		n = width - elen;
	else
		n = width;
	for (i = 0; i < n; i++)
		dst[i] = ((unsigned char)src[i] < 32 || src[i] == 127) ? '?' : src[i];
	if (len > width && elen > 0 && width > elen)
	{
		memcpy (dst + n, ellipsis, elen);
		n += elen;
	}
	dst[n] = 0;
	return n;
}

void SRVL_Layout (srvl_layout_t *lay, int availcols)
{
	int		fixed = 1 + SRVL_MAP_W + 1 + SRVL_PLAYERS_W + 1 + SRVL_PING_W;

	if (availcols < SRVL_MIN_COLS)
		availcols = SRVL_MIN_COLS;
	if (availcols > SRVL_MAX_COLS)
		availcols = SRVL_MAX_COLS;
	lay->cols = availcols;
	lay->showtype = availcols - (fixed + 1 + SRVL_TYPE_W) >= 20;
	lay->namew = availcols - fixed - (lay->showtype ? 1 + SRVL_TYPE_W : 0);
	if (lay->namew < SRVL_MIN_NAME_W)
		lay->namew = SRVL_MIN_NAME_W;
}

int SRVL_SplitInfo (const char *info, char *name, int namesize, char *map, int mapsize, int *num, int *max)
{
	char	buf[160], *e, *slash, *p, *tok;
	int		a, b, found = 0, i;

	strncpy (buf, info, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	e = buf + strlen (buf);
	while (e > buf && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
		*--e = 0;
	if (map && mapsize > 0)
		map[0] = 0;
	*num = *max = -1;

	// the players token "n/m" ends the string; Quake II prints it as "%2i/%2i", so it may be "3/16", " 3/16" or "0/ 8"
	slash = strrchr (buf, '/');
	if (slash)
	{
		p = slash + 1;
		while (*p == ' ')
			p++;
		for (i = 0; p[i] >= '0' && p[i] <= '9'; i++)
			;
		if (i > 0 && i < 6 && !p[i])
		{
			tok = slash;
			while (tok > buf && tok[-1] >= '0' && tok[-1] <= '9')
				tok--;
			if (tok < slash && (tok == buf || tok[-1] == ' '))
			{
				a = atoi (tok);
				b = atoi (p);
				found = 1;
				*num = a;
				*max = b;
				*tok = 0;
				e = tok;
				while (e > buf && e[-1] == ' ')
					*--e = 0;
				p = strrchr (buf, ' ');
				if (p)
				{
					if (map && mapsize > 0)
					{
						strncpy (map, p + 1, mapsize - 1);
						map[mapsize - 1] = 0;
					}
					*p = 0;
				}
				else if (map && mapsize > 0)
				{
					strncpy (map, buf, mapsize - 1);		// "map n/m" without a name
					map[mapsize - 1] = 0;
					buf[0] = 0;
				}
			}
		}
	}
	p = buf;
	while (*p == ' ')
		p++;
	e = p + strlen (p);
	while (e > p && e[-1] == ' ')
		*--e = 0;
	strncpy (name, p, namesize - 1);
	name[namesize - 1] = 0;
	return found;
}

void SRVL_FormatRow (char *out, int outsize, const srvl_layout_t *lay, const char *name, const char *map, int num, int max,
	const char *gametype, int ping)
{
	char	n[SRVL_MAX_COLS + 1], m[SRVL_MAP_W + 1], t[SRVL_TYPE_W + 1], pl[16], pg[16], line[SRVL_ROW_SIZE + 16];

	SRVL_FitText (n, sizeof(n), name, lay->namew, "...");
	SRVL_FitText (m, sizeof(m), map, SRVL_MAP_W, NULL);
	SRVL_FitText (t, sizeof(t), gametype ? gametype : "", SRVL_TYPE_W, NULL);
	if (num >= 0 && max >= 0)
		sprintf (pl, "%2d/%-2d", num > 99 ? 99 : num, max > 99 ? 99 : max);
	else
		strcpy (pl, "  -  ");
	if (ping >= 0)
		sprintf (pg, "%4i", ping > 9999 ? 9999 : ping);
	else
		strcpy (pg, "  --");
	if (lay->showtype)
		sprintf (line, "%-*s %-*s %s %-*s %s", lay->namew, n, SRVL_MAP_W, m, pl, SRVL_TYPE_W, t, pg);
	else
		sprintf (line, "%-*s %-*s %s %s", lay->namew, n, SRVL_MAP_W, m, pl, pg);
	strncpy (out, line, outsize - 1);
	out[outsize - 1] = 0;
}

/* ------------------------------------------------------------------------------------------------------------------------------------ */
/* The master server */

static int GSVal (int r)
{
	if (r < 26)
		return r + 'A';
	if (r < 52)
		return r + 'G';
	if (r < 62)
		return r - 4;
	return r == 62 ? '+' : '/';
}

int SRVL_GSSecKey (char *dst, int dstsize, const char *challenge, const char *key)
{
	unsigned char	enc[256], tmp[72], x, y, z, a, b;
	int				i, size, o = 0, keylen = (int)strlen (key), len = (int)strlen (challenge);

	if (len < 1 || len > 65 || keylen < 1 || dstsize < 4 * ((len + 2) / 3) + 1)
	{
		if (dstsize > 0)
			dst[0] = 0;
		return 0;
	}
	for (i = 0; i < 256; i++)
		enc[i] = (unsigned char)i;
	a = 0;
	for (i = 0; i < 256; i++)
	{
		a = (unsigned char)(a + enc[i] + (unsigned char)key[i % keylen]);
		x = enc[a];
		enc[a] = enc[i];
		enc[i] = x;
	}
	a = b = 0;
	for (i = 0; i < len; i++)
	{
		a = (unsigned char)(a + (unsigned char)challenge[i] + 1);
		x = enc[a];
		b = (unsigned char)(b + x);
		y = enc[b];
		enc[b] = x;
		enc[a] = y;
		tmp[i] = (unsigned char)((unsigned char)challenge[i] ^ enc[(unsigned char)(x + y)]);
	}
	for (size = len; size % 3; size++)
		tmp[size] = 0;
	for (i = 0; i < size; i += 3)
	{
		x = tmp[i];
		y = tmp[i + 1];
		z = tmp[i + 2];
		dst[o++] = (char)GSVal (x >> 2);
		dst[o++] = (char)GSVal (((x & 3) << 4) | (y >> 4));
		dst[o++] = (char)GSVal (((y & 15) << 2) | (z >> 6));
		dst[o++] = (char)GSVal (z & 63);
	}
	dst[o] = 0;
	return o;
}

#define MASTER_CHALLENGE_LEN	6

int SRVL_MasterChallenge (const char *data, int len, char *out, int outsize)
{
	int		i, n = 0;

	if (!data || len < 9)
		return 0;
	for (i = 0; i + 8 <= len; i++)
		if (data[i] == '\\' && !_strnicmp (data + i + 1, "secure\\", 7))
		{
			i += 8;
			while (i + n < len && n < outsize - 1 && n < 65 && isalnum ((unsigned char)data[i + n]))
			{
				out[n] = data[i + n];
				n++;
			}
			out[n] = 0;
			return n >= MASTER_CHALLENGE_LEN || (n > 0 && i + n < len);
		}
	return 0;
}

static int AppendStr (char *out, int outsize, int pos, const char *s)
{
	int		n = (int)strlen (s);

	if (pos < 0 || pos + n >= outsize)
		return -1;
	memcpy (out + pos, s, n + 1);
	return pos + n;
}

int SRVL_MasterHello (char *out, int outsize, const char *gamename, const char *gamever, const char *validate)
{
	int		p = 0;

	p = AppendStr (out, outsize, p, "\\gamename\\");
	p = AppendStr (out, outsize, p, gamename);
	p = AppendStr (out, outsize, p, "\\gamever\\");
	p = AppendStr (out, outsize, p, gamever);
	p = AppendStr (out, outsize, p, "\\location\\0\\validate\\");
	p = AppendStr (out, outsize, p, validate);
	p = AppendStr (out, outsize, p, "\\final\\");
	return p;
}

int SRVL_MasterListQuery (char *out, int outsize, const char *gamename)
{
	int		p = 0;

	p = AppendStr (out, outsize, p, "\\list\\\\gamename\\");
	p = AppendStr (out, outsize, p, gamename);
	p = AppendStr (out, outsize, p, "\\final\\");
	return p;
}

int SRVL_MasterParseList (const char *data, int len, srvl_entry_t *out, int maxout, int *total, int *final, srvl_report_t report, void *ctx)
{
	int		pos = 0, nstored = 0, nvalid = 0, item = 0, i;

	if (total)
		*total = 0;
	if (final)
		*final = 0;
	if (!data || len < 2 || data[0] != '\\')
	{
		Say (report, ctx, 0, "the master's reply does not start with a backslash; no list");
		return 0;
	}
	pos = 1;
	while (pos < len)
	{
		char	key[24], val[SRVL_MAX_ADDR];
		int		ks = pos, ke, vs, ve;

		item++;
		while (pos < len && data[pos] != '\\')
			pos++;
		ke = pos;
		if (ke - ks >= (int)sizeof(key))
		{
			Say (report, ctx, item, "key too long; the rest of the reply is ignored");
			break;
		}
		memcpy (key, data + ks, ke - ks);
		key[ke - ks] = 0;
		if (pos < len)
			pos++;
		if (!_stricmp (key, "final"))
		{
			if (final)
				*final = 1;
			break;
		}
		vs = pos;
		while (pos < len && data[pos] != '\\')
			pos++;
		ve = pos;
		if (pos < len)
			pos++;
		if (_stricmp (key, "ip"))
			continue;			// queryid and other keys: not a server
		if (ve - vs >= (int)sizeof(val) || ve - vs < 1)
		{
			Say (report, ctx, item, "address missing or too long; ignored");
			continue;
		}
		memcpy (val, data + vs, ve - vs);
		val[ve - vs] = 0;
		{
			const char	*why = CheckAddr (val);
			const char	*colon = strchr (val, ':');

			if (!why && !colon)
				why = "no port";
			else if (!why && strspn (val, "0123456789.") != (size_t)(colon - val))
				why = "a host name, not an IPv4 address";
			if (why)
			{
				char	msg[200];

				sprintf (msg, "\"%.64s\": %s; ignored", val, why);
				Say (report, ctx, item, msg);
				continue;
			}
		}
		for (i = 0; i < nstored; i++)
			if (!_stricmp (out[i].text, val))
				break;
		if (i < nstored)
		{
			Say (report, ctx, item, "repeated address; ignored");
			continue;
		}
		nvalid++;
		if (nstored < maxout)
		{
			strcpy (out[nstored].text, val);
			out[nstored].line = item;
			nstored++;
		}
	}
	if (total)
		*total = nvalid;
	return nstored;
}

int SRVL_SplitHostPort (const char *spec, char *host, int hostsize, int *port, int defport)
{
	const char	*colon;
	int			n, p = 0;

	*port = defport;
	if (!spec || !spec[0])
		return 0;
	colon = strchr (spec, ':');
	n = colon ? (int)(colon - spec) : (int)strlen (spec);
	if (n < 1 || n >= hostsize)
		return 0;
	memcpy (host, spec, n);
	host[n] = 0;
	{
		int		i;

		for (i = 0; i < n; i++)
			if (!(isalnum ((unsigned char)host[i]) || host[i] == '.' || host[i] == '-' || host[i] == '_'))
				return 0;
	}
	if (colon)
	{
		const char	*c = colon + 1;

		if (!*c || strlen (c) > 5)
			return 0;
		for (; *c; c++)
		{
			if (!isdigit ((unsigned char)*c))
				return 0;
			p = p * 10 + (*c - '0');
		}
		if (p < 1 || p > 65535)
			return 0;
		*port = p;
	}
	return 1;
}

int SRVL_FormatList (char *out, int outsize, const srvl_entry_t *e, int n, const char *source)
{
	int		p = 0, i;

	p = AppendStr (out, outsize, p, "// kpx_servers.txt: the live server list from ");
	p = AppendStr (out, outsize, p, source);
	p = AppendStr (out, outsize, p, ", written by KPX at each refresh.\n// GameSpy query ports, one host:port per line. Used when the master server cannot be reached.\n// The previous copy is kept as kpx_servers.txt.bak.\n");
	for (i = 0; i < n; i++)
	{
		p = AppendStr (out, outsize, p, e[i].text);
		p = AppendStr (out, outsize, p, "\n");
	}
	return p;
}
