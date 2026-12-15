/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_votecore.c: Pure core voting logic, map filtering, BSP entity parsing, and legacy fallback parsing.
 */
#include "cl_votecore.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#define _snprintf snprintf
#endif

void KP_Vote_ComputeTally (const kp_vote_voter_t *voters, int max_voters, kp_vote_tally_t *out)
{
	int i;

	if (!out)
		return;
	memset (out, 0, sizeof(*out));

	if (voters && max_voters > 0)
	{
		for (i = 0; i < max_voters; i++)
		{
			if (!voters[i].connected)
				continue;
			if (voters[i].is_spec)
				out->spec_players++;
			else
				out->active_players++;

			switch (voters[i].choice)
			{
			case KP_VOTE_YES:
				out->yes_count++;
				break;
			case KP_VOTE_NO:
				out->no_count++;
				break;
			case KP_VOTE_ABSTAIN:
				out->abstain_count++;
				break;
			default:
				out->unvoted_count++;
				break;
			}
		}
	}

	/* Majority of active (non-spectator) players currently in the game (minimum 1). */
	out->needed = (out->active_players > 0) ? ((out->active_players / 2) + 1) : 1;
	out->score = out->yes_count - out->no_count;
	out->yes_more_needed = (out->score < out->needed) ? (out->needed - out->score) : 0;
	out->yes_total_needed = out->needed + out->no_count;

	if (out->score >= out->needed)
		out->status = KP_VSTAT_PASSED;
	else if (out->score + out->unvoted_count < out->needed)
		out->status = KP_VSTAT_FAILED;
	else
		out->status = KP_VSTAT_ACTIVE;
}

static int StrContainsI (const char *hay, const char *needle)
{
	size_t nlen;
	const char *p;

	if (!needle || !needle[0])
		return 1;
	if (!hay || !hay[0])
		return 0;

	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k] && tolower ((unsigned char)p[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

int KP_Vote_MapMatchesFilter (const kp_vote_map_t *m, const char *filter)
{
	if (!m)
		return 0;
	if (!filter || !filter[0])
		return 1;
	return StrContainsI (m->bsp, filter) || StrContainsI (m->title, filter);
}

int KP_Vote_FilterMaps (const kp_vote_map_t *maps, int count, const char *filter, int *out_indices, int max_out)
{
	int i, n = 0;

	if (!maps || !out_indices || count <= 0 || max_out <= 0)
		return 0;

	for (i = 0; i < count && n < max_out; i++)
	{
		if (KP_Vote_MapMatchesFilter (&maps[i], filter))
			out_indices[n++] = i;
	}
	return n;
}

static int EqCI (const char *a, const char *b)
{
	while (*a && *b)
	{
		if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0);
}

int KP_Vote_ServerAddrSafe (const char *addr)
{
	size_t len;
	const char *colon = NULL;
	const char *p;
	size_t host_len;
	int has_dot = 0;
	int prev_dot = 0;

	if (!addr || !addr[0])
		return 0;

	len = strlen (addr);
	if (len == 0 || len > 60)
		return 0;

	for (p = addr; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == ':')
		{
			if (colon)
				return 0;	/* at most one :port separator */
			colon = p;
		}
		else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '-'))
		{
			return 0;
		}
	}

	host_len = colon ? (size_t)(colon - addr) : len;
	if (host_len == 0 || host_len >= KP_VOTE_ADDR_LEN)
		return 0;
	if (addr[0] == '.' || addr[0] == '-' || addr[host_len - 1] == '.' || addr[host_len - 1] == '-')
		return 0;

	for (p = addr; p < addr + host_len; p++)
	{
		if (*p == '.')
		{
			if (prev_dot)
				return 0;
			has_dot = 1;
			prev_dot = 1;
		}
		else
		{
			prev_dot = 0;
		}
	}

	if (!has_dot)
	{
		char host_buf[KP_VOTE_ADDR_LEN];
		memcpy (host_buf, addr, host_len);
		host_buf[host_len] = 0;
		if (!EqCI (host_buf, "localhost"))
			return 0;
	}

	if (colon)
	{
		const char *port_s = colon + 1;
		int port_val = 0;
		int digits = 0;

		if (!port_s[0])
			return 0;
		while (*port_s)
		{
			if (*port_s < '0' || *port_s > '9')
				return 0;
			digits++;
			if (digits > 5)
				return 0;
			port_val = port_val * 10 + (*port_s - '0');
			port_s++;
		}
		if (port_val < 1 || port_val > 65535)
			return 0;
	}

	return 1;
}

void KP_Vote_SanitizeText (const char *src, char *dst, int dst_size)
{
	int out = 0;
	int prev_space = 1;

	if (!dst || dst_size <= 0)
		return;
	dst[0] = 0;
	if (!src)
		return;

	while (*src && out + 1 < dst_size)
	{
		unsigned char c = (unsigned char)(*src++ & 0x7f);
		if (c == '\r' || c == '\n' || c == '\t')
			c = ' ';
		if (c < 32 || c == '"' || c == ';' || c == '|' || c == '$')
			continue;
		if (c == ' ')
		{
			if (prev_space)
				continue;
			prev_space = 1;
		}
		else
		{
			prev_space = 0;
		}
		dst[out++] = (char)c;
	}
	while (out > 0 && dst[out - 1] == ' ')
		out--;
	dst[out] = 0;
}

int KP_Vote_ServerMatchesFilter (const kp_vote_server_t *s, const char *filter)
{
	if (!s)
		return 0;
	if (!filter || !filter[0])
		return 1;
	return StrContainsI (s->name, filter)
		|| StrContainsI (s->addr, filter)
		|| StrContainsI (s->map, filter)
		|| StrContainsI (s->gametype, filter);
}

int KP_Vote_FilterServers (const kp_vote_server_t *servers, int count, const char *filter, int *out_indices, int max_out)
{
	int i, n = 0;

	if (!servers || !out_indices || count <= 0 || max_out <= 0)
		return 0;

	for (i = 0; i < count && n < max_out; i++)
	{
		if (KP_Vote_ServerMatchesFilter (&servers[i], filter))
			out_indices[n++] = i;
	}
	return n;
}

static const char *ParseQuotedToken (const char *p, const char *end, char *out, int out_size)
{
	int n = 0;

	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
		p++;
	if (p >= end)
		return NULL;

	if (*p == '{' || *p == '}')
	{
		if (out && out_size >= 2)
		{
			out[0] = *p;
			out[1] = 0;
		}
		return p + 1;
	}

	if (*p == '"')
	{
		p++;
		while (p < end && *p != '"')
		{
			unsigned char c = (unsigned char)*p++;
			/* Kingpin BSP worldspawn "message" strings often contain literal \n line breaks */
			if (c == '\\' && p < end && (*p == 'n' || *p == 'r' || *p == 't'))
			{
				char esc = *p++;
				if (esc == 'n' || esc == 'r')
				{
					/* Collapse repeated \n into a clean " - " separator */
					while (p + 1 < end && p[0] == '\\' && (p[1] == 'n' || p[1] == 'r'))
						p += 2;
					if (out && n > 0 && n + 3 < out_size)
					{
						while (n > 0 && out[n - 1] == ' ')
							n--;
						if (n > 0 && n + 3 < out_size && out[n - 1] != '-')
						{
							out[n++] = ' ';
							out[n++] = '-';
							out[n++] = ' ';
						}
					}
					continue;
				}
				c = ' ';
			}
			if (c == '\r' || c == '\n' || c == '\t')
				c = ' ';
			if (out && n + 1 < out_size && c >= 32 && c < 127)
				out[n++] = (char)c;
		}
		if (p < end && *p == '"')
			p++;
		if (out && out_size > 0)
		{
			while (n > 0 && out[n - 1] == ' ')
				n--;
			if (n >= 3 && out[n - 3] == ' ' && out[n - 2] == '-' && out[n - 1] == ' ')
				n -= 3;
			else if (n >= 2 && out[n - 2] == ' ' && out[n - 1] == '-')
				n -= 2;
			out[n] = 0;
		}
		return p;
	}

	while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '{' && *p != '}')
	{
		unsigned char c = (unsigned char)*p++;
		if (out && n + 1 < out_size && c >= 32 && c < 127)
			out[n++] = (char)c;
	}
	if (out && out_size > 0)
		out[n] = 0;
	return p;
}

void KP_Vote_ParseEntLump (const char *ents, int len, char *out_title, int title_size, int *out_flags)
{
	const char *p, *end;
	char key[128], val[256];
	int in_ent = 0;
	int ent_index = -1;
	int is_worldspawn = 0;
	int flags = 0;
	char pending_msg[KP_VOTE_TITLE_LEN];

	if (out_title && title_size > 0)
		out_title[0] = 0;
	if (out_flags)
		*out_flags = 0;
	if (!ents || len <= 0)
		return;

	p = ents;
	end = ents + len;
	pending_msg[0] = 0;

	while (p && p < end)
	{
		p = ParseQuotedToken (p, end, key, sizeof(key));
		if (!p)
			break;
		if (key[0] == '{' && key[1] == 0)
		{
			in_ent = 1;
			ent_index++;
			is_worldspawn = 0;
			pending_msg[0] = 0;
			continue;
		}
		if (key[0] == '}' && key[1] == 0)
		{
			if (in_ent && is_worldspawn && pending_msg[0] && out_title && title_size > 0 && !out_title[0])
			{
				strncpy (out_title, pending_msg, (size_t)(title_size - 1));
				out_title[title_size - 1] = 0;
			}
			in_ent = 0;
			continue;
		}
		if (!in_ent)
			continue;

		p = ParseQuotedToken (p, end, val, sizeof(val));
		if (!p)
			break;

		if (strcmp (key, "classname") == 0)
		{
			if (strcmp (val, "worldspawn") == 0)
				is_worldspawn = 1;
			else if (strcmp (val, "info_player_deathmatch") == 0)
				flags |= KP_MAPFLAG_DM;
			else if (strcmp (val, "dm_safebag") == 0 || strcmp (val, "team_cash_spawner") == 0
				|| strcmp (val, "dm_cashspawn") == 0)
				flags |= KP_MAPFLAG_BAGMAN | KP_MAPFLAG_DM;
			else if (strcmp (val, "info_player_start") == 0)
				flags |= KP_MAPFLAG_SP;
		}
		else if (strcmp (key, "message") == 0 && (is_worldspawn || ent_index == 0))
		{
			strncpy (pending_msg, val, sizeof(pending_msg) - 1);
			pending_msg[sizeof(pending_msg) - 1] = 0;
		}
	}

	if (out_flags)
		*out_flags = flags;
}

int KP_Vote_ParseLegacyPrint (const char *msg, char *out_desc, int desc_size, int *out_yes, int *out_total)
{
	char clean[512];
	const char *p;
	size_t n = 0;
	int y = 0, tot = 0;

	if (out_desc && desc_size > 0)
		out_desc[0] = 0;
	if (out_yes)
		*out_yes = 0;
	if (out_total)
		*out_total = 0;
	if (!msg)
		return KP_VLEG_NONE;

	while (*msg && n + 1 < sizeof(clean))
	{
		unsigned char c = (unsigned char)(*msg++ & 0x7f);
		if (c == '\r' || c == '\n')
			break;
		if (c >= 32)
			clean[n++] = (char)c;
	}
	clean[n] = 0;

	/* "<player> has requested a map change to <map>. Please vote YES or NO" */
	p = strstr (clean, " has requested a map change to ");
	if (p)
	{
		char mapname[KP_VOTE_BSP_LEN];
		const char *mstart = p + strlen (" has requested a map change to ");
		size_t mlen = 0;
		while (mstart[mlen] && mstart[mlen] != '.' && mstart[mlen] != ' ' && mlen + 1 < sizeof(mapname))
			mapname[mlen++] = mstart[mlen];
		mapname[mlen] = 0;
		if (out_desc && desc_size > 0)
		{
			_snprintf (out_desc, (size_t)desc_size, "Change map: %s", mapname);
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has requested admin privil"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Elect admin", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_ADMIN;
	}

	if (strstr (clean, " has called a vote to remove all bots"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Remove all bots", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has called a vote to re-enable bots"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Re-enable bots", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	if (strstr (clean, " has called a vote to set bots to level teams"))
	{
		if (out_desc && desc_size > 0)
		{
			strncpy (out_desc, "Bots: Level Teams", (size_t)(desc_size - 1));
			out_desc[desc_size - 1] = 0;
		}
		return KP_VLEG_START_MAP;
	}

	/* General MonkeyMod / JoyBots vote announcement: "<player> has called a vote to <action>." */
	p = strstr (clean, " has called a vote to ");
	if (p)
	{
		const char *astart = p + strlen (" has called a vote to ");
		char act[KP_VOTE_DESC_LEN];
		size_t alen = 0;
		while (astart[alen] && astart[alen] != '.' && alen + 1 < sizeof(act))
			act[alen++] = astart[alen];
		while (alen > 0 && act[alen - 1] == ' ')
			alen--;
		act[alen] = 0;
		if (act[0])
		{
			if (out_desc && desc_size > 0)
			{
				act[0] = (char)toupper ((unsigned char)act[0]);
				strncpy (out_desc, act, (size_t)(desc_size - 1));
				out_desc[desc_size - 1] = 0;
			}
			return KP_VLEG_START_MAP;
		}
	}

	/* "%d out of %d have voted YES" */
	if (sscanf (clean, "%d out of %d have voted YES", &y, &tot) == 2 && tot > 0)
	{
		if (out_yes)
			*out_yes = y;
		if (out_total)
			*out_total = tot;
		return KP_VLEG_PROGRESS;
	}

	if (strstr (clean, "vote has passed") || strstr (clean, "has been elected admin")
		|| strstr (clean, "removed by vote") || strstr (clean, "re-enabled by vote")
		|| strstr (clean, "level teams only by vote"))
		return KP_VLEG_PASSED;

	if (strstr (clean, "has been voted down") || strstr (clean, "vote failed")
		|| strstr (clean, "vote timed out") || strstr (clean, "has failed"))
		return KP_VLEG_FAILED;

	return KP_VLEG_NONE;
}

static int LegacyMapTokenChar (unsigned char c)
{
	return (isalnum (c) || c == '_' || c == '-' || c == '.');
}

int KP_Vote_ParseLegacyMapLine (const char *line, char out_maps[4][KP_VOTE_BSP_LEN])
{
	const unsigned char *p;
	int lead_spaces = 0;
	int count = 0;

	if (!line || !out_maps)
		return 0;

	p = (const unsigned char *)line;
	while (*p == ' ' || *p == '\t')
	{
		lead_spaces += (*p == '\t') ? 4 : 1;
		p++;
	}
	/* MonkeyMod Cmd_MapList_f always indents map rows by 3 spaces ("   %-17s   %s\n") */
	if (lead_spaces < 2 || *p == 0 || *p == '\r' || *p == '\n')
		return 0;

	while (*p && *p != '\r' && *p != '\n')
	{
		char tok[KP_VOTE_BSP_LEN];
		int tn = 0;

		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '\r' || *p == '\n')
			break;

		if (count >= 4)
			return 0;	/* too many words on one line -> prose sentence, not a maplist row */

		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		{
			unsigned char c = (unsigned char)(*p & 0x7f);
			if (!LegacyMapTokenChar (c))
				return 0;
			if (tn + 1 >= KP_VOTE_BSP_LEN)
				return 0;
			tok[tn++] = (char)c;
			p++;
		}
		tok[tn] = 0;

		/* Strip optional .bsp suffix */
		if (tn > 4 && tolower ((unsigned char)tok[tn - 4]) == '.'
			&& tolower ((unsigned char)tok[tn - 3]) == 'b'
			&& tolower ((unsigned char)tok[tn - 2]) == 's'
			&& tolower ((unsigned char)tok[tn - 1]) == 'p')
		{
			tok[tn - 4] = 0;
			tn -= 4;
		}
		if (tn < 2 || strstr (tok, ".."))
			return 0;

		strncpy (out_maps[count], tok, KP_VOTE_BSP_LEN - 1);
		out_maps[count][KP_VOTE_BSP_LEN - 1] = 0;
		count++;
	}

	return count;
}

int KP_Vote_ParseLegacyMapChunk (const char *msg, int *in_out_state,
	char (*out_maps)[KP_VOTE_BSP_LEN], int max_out,
	int *out_saw_header, int *out_saw_anymap, int *out_consume)
{
	const char *p;
	int total_added = 0;
	int saw_header = 0;
	int saw_anymap = 0;
	int matched_lines = 0;
	int nonblank_lines = 0;
	int state;

	if (out_saw_header) *out_saw_header = 0;
	if (out_saw_anymap) *out_saw_anymap = 0;
	if (out_consume) *out_consume = 0;
	if (!msg || !in_out_state)
		return 0;

	state = *in_out_state;
	if (state != 1 && state != 2)
		return 0;

	p = msg;
	while (*p)
	{
		char line[256];
		int ln = 0;
		const char *nl = p;

		while (*nl && *nl != '\n')
		{
			unsigned char c = (unsigned char)(*nl & 0x7f);
			if (c != '\r' && ln + 1 < (int)sizeof(line))
				line[ln++] = (char)c;
			nl++;
		}
		line[ln] = 0;
		p = (*nl == '\n') ? (nl + 1) : nl;

		{
			const char *t = line;
			while (*t == ' ' || *t == '\t')
				t++;
			if (!*t)
				continue;
		}
		nonblank_lines++;

		if (state == 1)
		{
			if (strstr (line, "Valid maps for this server") || strstr (line, "valid maps for this server"))
			{
				state = 2;
				saw_header = 1;
				matched_lines++;
				continue;
			}
			if (strstr (line, "Any map on this server may be loaded") || strstr (line, "Unknown command"))
			{
				saw_anymap = 1;
				matched_lines++;
				break;
			}
		}
		else if (state == 2)
		{
			char toks[4][KP_VOTE_BSP_LEN];
			int n = KP_Vote_ParseLegacyMapLine (line, toks);
			if (n > 0)
			{
				int k;
				matched_lines++;
				for (k = 0; k < n && total_added < max_out; k++)
				{
					if (out_maps)
					{
						strncpy (out_maps[total_added], toks[k], KP_VOTE_BSP_LEN - 1);
						out_maps[total_added][KP_VOTE_BSP_LEN - 1] = 0;
					}
					total_added++;
				}
			}
			/* Interleaved non-maplist lines (deposits, kills, team joins) do NOT abort capture */
		}
	}

	*in_out_state = state;
	if (out_saw_header) *out_saw_header = saw_header;
	if (out_saw_anymap) *out_saw_anymap = saw_anymap;
	if (out_consume) *out_consume = (matched_lines > 0 && matched_lines == nonblank_lines) ? 1 : 0;
	return total_added;
}

int KP_Vote_IsLegacyCaller (const char *msg, const char *local_name)
{
	char clean[256];
	char loc[64];
	const char *p;
	size_t n = 0, ln = 0, prefix_len;

	if (!msg || !local_name || !local_name[0])
		return 0;

	while (*msg && n + 1 < sizeof(clean))
	{
		unsigned char c = (unsigned char)(*msg++ & 0x7f);
		if (c == '\r' || c == '\n')
			break;
		if (c >= 32)
			clean[n++] = (char)c;
	}
	clean[n] = 0;

	while (*local_name && ln + 1 < sizeof(loc))
	{
		unsigned char c = (unsigned char)(*local_name++ & 0x7f);
		if (c >= 32)
			loc[ln++] = (char)c;
	}
	loc[ln] = 0;
	if (ln == 0)
		return 0;

	p = strstr (clean, " has requested ");
	if (!p)
		p = strstr (clean, " has called a vote ");
	if (!p)
		return 0;

	prefix_len = (size_t)(p - clean);
	if (prefix_len != ln)
		return 0;
	{
		size_t i;
		for (i = 0; i < ln; i++)
		{
			if (tolower ((unsigned char)clean[i]) != tolower ((unsigned char)loc[i]))
				return 0;
		}
	}
	return 1;
}

int KP_Vote_ShouldInterceptVoteKey (int status, int my_vote)
{
	return (status == KP_VSTAT_ACTIVE && my_vote == KP_VOTE_NONE) ? 1 : 0;
}

float KP_Vote_SlideEase (float t)
{
	float inv;
	if (t <= 0.0f)
		return 0.0f;
	if (t >= 1.0f)
		return 1.0f;
	inv = 1.0f - t;
	return 1.0f - inv * inv * inv;
}

float KP_Vote_MouseSpeedScale (float sensitivity)
{
	if (!(sensitivity > 0.0f))
		sensitivity = 3.0f;
	if (sensitivity < 0.005f)
		sensitivity = 0.005f;
	if (sensitivity > 100.0f)
		sensitivity = 100.0f;
	/* 0.25 virtual px per (raw count * sensitivity): resolution-independent across
	   480p..4K and tracks the player's effective DPI (DPI * sensitivity) directly,
	   including high-DPI mice with very low sensitivity (e.g. 0.085). */
	return sensitivity * 0.25f;
}

int KP_Vote_RemainingSeconds (int msec_left, int elapsed_ms)
{
	int rem = msec_left - (elapsed_ms > 0 ? elapsed_ms : 0);
	if (rem <= 0)
		return 0;
	return (rem + 999) / 1000;
}

int KP_Vote_HudWantVisible (int status, int my_vote, int now_ms, int cast_ms, int cast_hold_ms,
	int end_ms, int result_hold_ms)
{
	if (status == KP_VSTAT_ACTIVE)
	{
		if (my_vote == KP_VOTE_NONE)
			return 1;
		if (cast_hold_ms > 0 && now_ms - cast_ms >= 0 && now_ms - cast_ms < cast_hold_ms)
			return 1;
		return 0;
	}
	if (status == KP_VSTAT_PASSED || status == KP_VSTAT_FAILED || status == KP_VSTAT_TIMEOUT)
	{
		if (result_hold_ms > 0 && now_ms - end_ms >= 0 && now_ms - end_ms < result_hold_ms)
			return 1;
		return 0;
	}
	return 0;
}

static int VoteSubstrCI (const char *hay, const char *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		size_t k = 0;
		while (k < nlen && hay[k] && tolower ((unsigned char)hay[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int VoteEqCI (const char *a, const char *b)
{
	while (*a && *b)
	{
		if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return (*a == 0 && *b == 0) ? 1 : 0;
}

static int VotePrefixCI (const char *s, const char *prefix)
{
	while (*prefix)
	{
		if (!*s || tolower ((unsigned char)*s) != tolower ((unsigned char)*prefix))
			return 0;
		s++;
		prefix++;
	}
	return 1;
}

int KP_Vote_IsSafeServerCvar (const char *name, const char *value)
{
	static const char *const blocked_substrings[] = {
		"password", "pass", "rcon", "admin", "secret", "token", "auth", "key",
		"ban", "kick", "master", "download", "log", "file", "path", "dir",
		"cmd", "exec", "alias", "plugin", "hook", "script", "sql", "http",
		"url", "proxy", "addr", "port", "host", "bind", "cheat", "debug",
		"developer", "dedicat", "maxclient", "reserved", "recycle", "quit",
		"exit", "kill", "maplist", "mapcycle", "autorecord", "demo",
		"version", "protocol", "require_kpx", "kpx_force", "extlimits",
		"gamedir", "basedir", "cddir", "writedir", "flood", "rate",
		"uptime", "public", "sv_allow_vote", "sv_vote_", "jb_test",
		"ip", "ver",
		NULL
	};
	static const char *const allowed_exact[] = {
		"timelimit", "cashlimit", "fraglimit", "dmflags",
		"sv_gravity", "sv_maxvelocity", "sv_airaccelerate",
		"sv_reload_cancel", "g_weapon_cancel",
		"sv_easy_ladders", "sv_stealth_doors", "sv_pull_doors",
		"sv_auto_balance", "sv_no_weapon_rng", "sv_melee_balance",
		"sv_activate_range", "sv_fast_respawn",
		"g_cashspawndelay", "g_select_empty",
		"teamplay", "anti_spawncamp", "no_spec", "realmode",
		"idle_client", "antilag", "weapon_spawn_delay",
		"sv_killer_health", "sv_killer_armor",
		"sv_ragdoll_corpses", "sv_gore",
		NULL
	};
	static const char *const allowed_prefixes[] = {
		"dm_", "bm_", "jb_", "g_dm_", "crash_", "bot_", "sv_bot_",
		NULL
	};
	const char *p;
	size_t nlen, vlen;
	int i, allowed = 0;

	if (!name || !name[0] || !value || !value[0])
		return 0;

	nlen = strlen (name);
	if (nlen < 2 || nlen >= 64)
		return 0;
	if (!(isalpha ((unsigned char)name[0]) || name[0] == '_'))
		return 0;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (!(isalnum (c) || c == '_'))
			return 0;
	}

	vlen = strlen (value);
	if (vlen == 0 || vlen >= 64)
		return 0;
	for (p = value; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c < 32 || c > 126)
			return 0;
		if (c == ';' || c == '"' || c == '$' || c == '\\' || c == '`' || c == '|' || c == '&')
			return 0;
	}

	/* Block exact sensitive names that are short enough to avoid overly broad substrings */
	if (VoteEqCI (name, "game") || VoteEqCI (name, "ip") || VoteEqCI (name, "ver")
		|| VoteEqCI (name, "lan") || VoteEqCI (name, "fps") || VoteEqCI (name, "sv_fps"))
		return 0;

	/* Strict security blocklist (checked before allowlist; skips "ip"/"ver" substring on safe exacts like sv_killer_*, jb_botskill) */
	for (i = 0; blocked_substrings[i]; i++)
	{
		const char *blk = blocked_substrings[i];
		/* Allow known safe exact gameplay names containing "kill" (sv_killer_*, botskill) or "ver" */
		if (strcmp (blk, "kill") == 0)
		{
			if (VoteEqCI (name, "sv_killer_health") || VoteEqCI (name, "sv_killer_armor")
				|| VotePrefixCI (name, "jb_") || VotePrefixCI (name, "bot_"))
				continue;
		}
		if (strcmp (blk, "ip") == 0)
		{
			/* Only block standalone ip or *_ip / ip_* / net_ip, not words like clip/flip/vip */
			if (VoteEqCI (name, "ip") || VotePrefixCI (name, "ip_") || VoteSubstrCI (name, "_ip"))
				return 0;
			continue;
		}
		if (strcmp (blk, "ver") == 0)
		{
			if (VoteEqCI (name, "ver") || VotePrefixCI (name, "ver_") || VoteSubstrCI (name, "_ver")
				|| VoteSubstrCI (name, "server"))
				return 0;
			continue;
		}
		if (VoteSubstrCI (name, blk))
			return 0;
	}

	for (i = 0; allowed_exact[i]; i++)
	{
		if (VoteEqCI (name, allowed_exact[i]))
		{
			allowed = 1;
			break;
		}
	}
	if (!allowed)
	{
		for (i = 0; allowed_prefixes[i]; i++)
		{
			if (VotePrefixCI (name, allowed_prefixes[i]))
			{
				allowed = 1;
				break;
			}
		}
	}

	return allowed;
}

int KP_Vote_ParseBotDbgCmd (const char *s, int *out_allowed, unsigned int *out_mask, int *out_hud)
{
	const char *w;
	int allowed = 0, hud = 0;
	unsigned int mask = 0;
	int n;

	if (!s || (unsigned char)s[0] != 0x7f || s[1] != 'p' || s[2] != ' ')
		return 0;
	w = s + 3;
	while (*w == ' ')
		w++;
	if (strncmp (w, "vbotdbg", 7) != 0 || (w[7] != ' ' && w[7] != '\t' && w[7] != '\n' && w[7] != '\r' && w[7] != 0))
		return 0;
	w += 7;
	n = sscanf (w, "%d %x %d", &allowed, &mask, &hud);
	if (n < 1)
		return 0;
	if (out_allowed)
		*out_allowed = (allowed == 1) ? 1 : 0;
	if (out_mask)
		*out_mask = (n >= 2) ? mask : 0u;
	if (out_hud)
		*out_hud = (n >= 3 && hud != 0) ? 1 : 0;
	return 1;
}
