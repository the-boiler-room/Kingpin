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
 * cl_dlsched.c: download scheduling (see cl_dlsched.h).
 */
#include <string.h>
#include <stdio.h>
#include "../qcommon/q_platform.h"
#include "cl_dlsched.h"

int DLS_Window (int max_rate)
{
	int		w;

	if (max_rate <= 0)
		return DLS_MAX_WINDOW;
	w = max_rate / (4 * DLS_CHUNK);
	if (w < DLS_MIN_WINDOW)
		w = DLS_MIN_WINDOW;
	if (w > DLS_MAX_WINDOW)
		w = DLS_MAX_WINDOW;
	return w;
}

int DLS_StockWindow (float rate)
{
	return (int)(rate * 0.00125f) + 2;
}

int DLS_FindFreeSlot (int nblocks, const char *got, const int *reqtime, int now, int window, int timeout_ms)
{
	int		i, inflight = 0, last = 0;

	for (i = 0; i < nblocks; i++)
		if (!got[i] && reqtime[i] && reqtime[i] > now - timeout_ms)
			inflight++;
	if (inflight >= window)
		return -1;
	for (i = 0; i < nblocks; i++)
	{
		if (i == nblocks - 1 && last)
			return -1;
		if (!got[i])
		{
			if (i < nblocks - 1)
				last = 1;
			if (!reqtime[i] || reqtime[i] <= now - timeout_ms)
				return i;
		}
	}
	return last ? -1 : -2;
}

void DLS_BucketInit (dls_bucket_t *b, int rate, int now)
{
	b->rate = rate < 0 ? 0 : rate;
	b->last = now;
	b->tokens = b->rate / 4.0;
	if (b->tokens < 4096)
		b->tokens = 4096;
}

void DLS_BucketSetRate (dls_bucket_t *b, int rate, int now)
{
	if (rate < 0)
		rate = 0;
	if (rate == b->rate)
		return;
	DLS_BucketInit (b, rate, now);
}

int DLS_BucketTake (dls_bucket_t *b, int now, int bytes)
{
	double	cap;

	if (b->rate <= 0)
		return 1;
	if (now > b->last)
	{
		b->tokens += (now - b->last) * (b->rate / 1000.0);
		b->last = now;
	}
	else if (now < b->last)
		b->last = now;
	cap = b->rate / 4.0;
	if (cap < 4096)
		cap = 4096;
	if (b->tokens > cap)
		b->tokens = cap;
	if (b->tokens < bytes)
		return 0;
	b->tokens -= bytes;
	return 1;
}

void DLS_CtlInit (dls_ctl_t *c, int now)
{
	memset (c, 0, sizeof(*c));
	c->rate = DLS_START_KB;
	c->server_cap = DLS_SERVER_CAP_KB;
	c->phase = -1;
	c->last = now;
}

float DLS_CtlRate (dls_ctl_t *c)
{
	if (c->user_cap > 0 && c->rate > c->user_cap)
		c->rate = (float)c->user_cap;
	if (c->server_cap > 0 && c->rate > c->server_cap)
		c->rate = (float)c->server_cap;
	if (c->rate < 1)
		c->rate = 1;
	return c->rate;
}

int DLS_CtlDue (dls_ctl_t *c, int now)
{
	double	interval = 4000.0 / DLS_CtlRate (c);

	if (now > c->last)
		c->acc += now - c->last;
	c->last = now;
	if (c->acc < interval)
		return 0;
	c->acc -= interval;
	if (c->acc > interval)
		c->acc = interval;		// no bursts after a pause
	return 1;
}

int DLS_CtlAvail (dls_ctl_t *c, int now, int chunk_bytes, int max_chunks)
{
	double	rate_bps, cap;
	int		avail;

	if (chunk_bytes <= 0 || max_chunks <= 0)
		return 0;
	rate_bps = DLS_CtlRate (c) * 1024.0;
	if (now > c->last)
		c->budget += (now - c->last) * (rate_bps / 1000.0);
	c->last = now;
	// cap stored credit at 50 ms of current rate (at least 3 chunks, at most max_chunks) so pauses never cause bursts
	cap = rate_bps * 0.05;
	if (cap < (double)chunk_bytes * 3.0)
		cap = (double)chunk_bytes * 3.0;
	if (cap > (double)chunk_bytes * max_chunks)
		cap = (double)chunk_bytes * max_chunks;
	if (c->budget > cap)
		c->budget = cap;
	avail = (int)(c->budget / chunk_bytes);
	if (avail > max_chunks)
		avail = max_chunks;
	return avail < 0 ? 0 : avail;
}

void DLS_CtlSpend (dls_ctl_t *c, int chunks, int chunk_bytes)
{
	if (chunks <= 0 || chunk_bytes <= 0)
		return;
	c->budget -= (double)chunks * chunk_bytes;
	if (c->budget < 0)
		c->budget = 0;
}

void DLS_CtlPrime (dls_ctl_t *c, int now, int chunk_bytes, int max_chunks)
{
	double	prime;

	if (chunk_bytes <= 0 || max_chunks <= 0)
		return;
	c->last = now;
	// prime 20 ms of current rate (3..max_chunks chunks) so chunk 1..N fire immediately when chunk 0 arrives
	prime = DLS_CtlRate (c) * 1024.0 * 0.02;
	if (prime < (double)chunk_bytes * 3.0)
		prime = (double)chunk_bytes * 3.0;
	if (prime > (double)chunk_bytes * max_chunks)
		prime = (double)chunk_bytes * max_chunks;
	if (c->budget < prime)
		c->budget = prime;
}

int DLS_CtlWindow (dls_ctl_t *c, int xdl)
{
	int		w = (int)(DLS_CtlRate (c) * (xdl ? 0.75f : 1.0f));

	if (w < 1)
		w = 1;
	if (w > DLS_MAX_CTL_WINDOW)
		w = DLS_MAX_CTL_WINDOW;
	return w;
}

int DLS_CtlTimeout (const dls_ctl_t *c)
{
	return c->rtt > 0 ? c->rtt : DLS_FIRST_TIMEOUT_MS;
}

static void CtlGrow (dls_ctl_t *c)
{
	if (c->rate < 400)
		c->rate += 15;
	else
		c->rate *= 1.05f;
}

void DLS_CtlCount (dls_ctl_t *c, int requested, int resent, int window)
{
	float	loss, cut;
	int		eval_n;

	c->sent += requested;
	c->resent += resent;
	// during slow-start (before first loss), evaluate every quarter-window (16..64 chunks) to find link capacity swiftly
	if (c->phase < 0)
	{
		eval_n = window / 4;
		if (eval_n < 16)
			eval_n = 16;
		if (eval_n > 64)
			eval_n = 64;
		if (eval_n > window)
			eval_n = window;
	}
	else
	{
		eval_n = window;
	}
	if (!(c->sent > eval_n || (c->resent >= 12 && c->resent > c->sent / 10)))
		return;
	loss = c->sent ? (float)c->resent / c->sent : 1.0f;
	if (loss >= 0.1f)
	{
		cut = c->phase > 0 ? 0.1f : 0.2f;
		if (loss < cut)
			cut = loss;
		c->rate *= 1.0f - cut;
		if (c->rate < DLS_MIN_KB)
			c->rate = DLS_MIN_KB;
		c->phase = 0;
	}
	else if (loss >= 0.05f)
	{
		if (c->phase < 0)
			c->phase = 0;		// exit slow-start smoothly right near the link limit
		else
			CtlGrow (c);
	}
	else if (c->phase < 0)
		c->rate *= (loss < 0.02f) ? 1.75f : 1.25f;
	else if (++c->phase >= 5)
		c->rate *= 1.35f;
	else
		CtlGrow (c);
	DLS_CtlRate (c);			// held to the caps
	c->sent = c->resent = 0;
}

int DLS_PickChunks (int n, const char *got, int *reqtime, int now, int timeout_ms, int window, int maxpick, int lastok, int *out, int *resent)
{
	int		i, picks = 0, inflight = 0;

	*resent = 0;
	for (i = 0; i < n && picks < maxpick; i++)
	{
		if (got[i])
			continue;
		if (reqtime[i] && now - reqtime[i] < timeout_ms)
		{
			if (++inflight > window)
				break;
			continue;
		}
		if (i == n - 1 && inflight && !lastok)
			break;
		if (reqtime[i])
			(*resent)++;
		reqtime[i] = now ? now : 1;
		out[picks++] = i;
		if (++inflight > window)
			break;
	}
	return picks;
}

int DLS_ClampPps (float v)
{
	if (v <= 0)
		return DLS_DEFAULT_PPS;
	if (v < DLS_MIN_PPS)
		return DLS_MIN_PPS;
	if (v > DLS_MAX_PPS)
		return DLS_MAX_PPS;
	return (int)v;
}

int DLS_PacketDue (int now, int last_sent, int pps)
{
	return now - last_sent >= (1000 + pps - 1) / pps;
}

int DLS_IsPakName (const char *name)
{
	int		n = (int)strlen (name);

	return n > 4 && !_stricmp (name + n - 4, ".pak");
}

int DLS_RootOnly (const char *name)
{
	return name[0] && !strchr (name, '/') && !strchr (name, '\\');
}

int DLS_ModDirSafe (const char *dir)
{
	const char	*p;
	int			len = 0, slashes = 0;

	if (!dir || !dir[0])
		return 0;
	for (p = dir; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		len++;
		if (len > 48)
			return 0;
		if (c == '/')
		{
			slashes++;
			if (slashes > 1 || p == dir || p[1] == 0)
				return 0;
			if (_strnicmp (dir, "packs/", 6) != 0)
				return 0;
			continue;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			  (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return 0;
	}
	if (strstr (dir, "..") != NULL)
		return 0;
	if (!_stricmp (dir, "main") || !_stricmp (dir, "packs"))
		return 0;
	return 1;
}

static int DLS_IsBlockedExt (const char *name)
{
	static const char *blocked[] = {
		"dll", "exe", "bat", "cmd", "com", "msi", "ps1", "vbs",
		"js", "scr", "pif", "reg", "sys", "ocx", "cpl", "lnk", "hta", NULL
	};
	const char *ext;
	int i;

	if (!name || !name[0])
		return 1;
	ext = strrchr (name, '.');
	if (!ext)
		return 0;
	ext++;
	for (i = 0; blocked[i]; i++)
	{
		if (!_stricmp (ext, blocked[i]))
			return 1;
	}
	return 0;
}

int DLS_SplitModPath (const char *name, char *moddir, int moddir_size, const char **relpath_out)
{
	const char	*p, *s1, *split;
	size_t		mlen;

	if (moddir && moddir_size > 0)
		moddir[0] = 0;
	if (relpath_out)
		*relpath_out = NULL;
	if (!name || name[0] != '@')
		return 0;

	p = name + 1;
	s1 = strchr (p, '/');
	if (!s1 || s1 == p)
		return 0;
	if (!_strnicmp (p, "packs/", 6))
	{
		split = strchr (s1 + 1, '/');
		if (!split || split == s1 + 1)
			return 0;
	}
	else
	{
		split = s1;
	}

	mlen = (size_t)(split - p);
	if (mlen == 0 || mlen >= (size_t)moddir_size || mlen > 48)
		return 0;

	if (moddir && moddir_size > 0)
	{
		memcpy (moddir, p, mlen);
		moddir[mlen] = 0;
		if (!DLS_ModDirSafe (moddir))
		{
			moddir[0] = 0;
			return 0;
		}
	}
	else
	{
		char tmp[64];
		memcpy (tmp, p, mlen);
		tmp[mlen] = 0;
		if (!DLS_ModDirSafe (tmp))
			return 0;
	}

	if (!split[1])
		return 0;
	if (relpath_out)
		*relpath_out = split + 1;
	return 1;
}

int DLS_DownloadPathSafe (const char *name)
{
	const char	*p;
	char		moddir[64];
	const char	*rel = NULL;

	if (!name || !name[0])
		return 0;
	if (strstr (name, "..") != NULL)
		return 0;
	if (strchr (name, '\\') || strchr (name, ':') || name[0] == '/')
		return 0;
	for (p = name; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c < 32)
			return 0;
	}
	if (DLS_IsBlockedExt (name))
		return 0;
	if (name[0] == '@')
	{
		if (!DLS_SplitModPath (name, moddir, sizeof(moddir), &rel))
			return 0;
		if (!rel || !rel[0] || rel[0] == '/' || DLS_IsBlockedExt (rel))
			return 0;
	}
	return 1;
}

int DLS_NormalizeSoundPath (const char *path, char *out, int outsize)
{
	const char	*slash, *base;
	size_t		len;

	if (!path || !out || outsize <= 0)
		return 0;
	out[0] = 0;
	if (!DLS_DownloadPathSafe (path))
		return 0;
	if (_strnicmp (path, "sound/", 6) != 0)
		return 0;
	slash = strrchr (path, '/');
	base = slash ? (slash + 1) : path;
	if (!base[0] || strchr (base, '.') != NULL)
		return 0;
	len = strlen (path);
	if (len + 4 >= (size_t)outsize)
		return 0;
	memcpy (out, path, len);
	memcpy (out + len, ".wav", 5);
	return 1;
}

static int DLS_ContainsCI (const char *hay, const char *needle)
{
	size_t	nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		if (!_strnicmp (hay, needle, nlen))
			return 1;
	}
	return 0;
}

int DLS_IsActorBodyPartMdx (const char *name)
{
	static const char *const parts[] = {
		"head.mdx", "legs.mdx", "body.mdx",
		"bald_head.mdx", "ski_head.mdx", "weld_head.mdx", "pony_head.mdx"
	};
	const char	*slash, *base;
	size_t		len;
	int			i;

	if (!name || !name[0])
		return 0;
	len = strlen (name);
	if (len < 5 || _stricmp (name + len - 4, ".mdx") != 0)
		return 0;
	if (!DLS_ContainsCI (name, "actors") && !DLS_ContainsCI (name, "players"))
		return 0;
	slash = strrchr (name, '/');
	base = slash ? (slash + 1) : name;
	for (i = 0; i < (int)(sizeof(parts) / sizeof(parts[0])); i++)
	{
		if (!_stricmp (base, parts[i]))
			return 1;
	}
	return 0;
}

int DLS_FormatModelSkinPath (const char *model_name, const char *skin_code, char *out, int outsize)
{
	static const struct {
		const char *dir;
		const char *need;
		const char *skindir;
	} skin_dirs[] = {
		{"/punk/",		NULL,		"/thug/"},
		{"/thug_sit/",	NULL,		"/thug/"},
		{"/bitch_sit/",	NULL,		"/bitch/"},
		{"/whore/",		NULL,		"/bitch/"},
		{"/shorty/",	"/legs",	"/thug/"},
		{"/shorty/",	NULL,		"/runt/"},
		{"/runt/",		"/legs",	"/thug/"},
		{"/bum_sit/",	NULL,		"/thug/"}
	};
	static const char *const skin_heads[] = {"/bald_", "/ski_", "/weld_", "/pony_"};
	char		skinPath[128], modelBase[128], scratch[128];
	const char	*p;
	char		*found;
	size_t		mlen, clen;
	int			i, n;

	if (!model_name || !skin_code || !out || outsize <= 0)
		return 0;
	out[0] = 0;
	if (model_name[0] == '*' || model_name[0] == '#' || !DLS_DownloadPathSafe (model_name))
		return 0;
	mlen = strlen (model_name);
	if (mlen < 5 || model_name[mlen - 4] != '.' || mlen - 4 >= sizeof(skinPath))
		return 0;
	clen = strlen (skin_code);
	if (clen == 0 || clen > 16)
		return 0;
	for (p = skin_code; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c < 33 || c == '/' || c == '\\' || c == ':' || c == '.')
			return 0;
	}

	memcpy (skinPath, model_name, mlen - 4);
	skinPath[mlen - 4] = 0;

	found = strrchr (skinPath, '/');
	strncpy (modelBase, found ? found + 1 : skinPath, sizeof(modelBase) - 1);
	modelBase[sizeof(modelBase) - 1] = 0;

	for (i = 0; i < (int)(sizeof(skin_dirs) / sizeof(skin_dirs[0])); i++)
	{
		found = strstr (skinPath, skin_dirs[i].dir);
		if (!found || (skin_dirs[i].need && !strstr (skinPath, skin_dirs[i].need)))
			continue;
		*found = 0;
		n = _snprintf (scratch, sizeof(scratch), "%s%s%s", skinPath, skin_dirs[i].skindir, modelBase);
		if (n < 0 || n >= (int)sizeof(scratch))
			return 0;
		memcpy (skinPath, scratch, (size_t)n + 1);
		break;
	}

	for (i = 0; i < (int)(sizeof(skin_heads) / sizeof(skin_heads[0])); i++)
	{
		found = strstr (skinPath, skin_heads[i]);
		if (!found)
			continue;
		*found = 0;
		n = _snprintf (scratch, sizeof(scratch), "%s/head", skinPath);
		if (n < 0 || n >= (int)sizeof(scratch))
			return 0;
		memcpy (skinPath, scratch, (size_t)n + 1);
		break;
	}

	n = _snprintf (out, outsize, "%s_%s.tga", skinPath, skin_code);
	if (n < 0 || n >= outsize)
	{
		out[0] = 0;
		return 0;
	}
	if (!DLS_DownloadPathSafe (out))
	{
		out[0] = 0;
		return 0;
	}
	return 1;
}

int DLS_CollectPaks (const char strs[][64], int n, char out[][64], int maxout)
{
	int		i, k, o = 0;

	for (i = 0; i < n && o < maxout; i++)
	{
		if (!strs[i][0] || !DLS_IsPakName (strs[i]) || !DLS_DownloadPathSafe (strs[i]))
			continue;
		for (k = 0; k < o; k++)
			if (!_stricmp (out[k], strs[i]))
				break;
		if (k < o)
			continue;
		strncpy (out[o], strs[i], 63);
		out[o][63] = 0;
		o++;
	}
	return o;
}

int DLS_CollectModFiles (const char strs[][64], int n, char out[][64], int maxout)
{
	int		i, k, o = 0;

	for (i = 0; i < n && o < maxout; i++)
	{
		if (strs[i][0] != '@' || DLS_IsPakName (strs[i]) || !DLS_DownloadPathSafe (strs[i]))
			continue;
		for (k = 0; k < o; k++)
			if (!_stricmp (out[k], strs[i]))
				break;
		if (k < o)
			continue;
		strncpy (out[o], strs[i], 63);
		out[o][63] = 0;
		o++;
	}
	return o;
}

int DLS_BackupName (char *out, int outsize, const char *path, dls_exists_t exists, void *ctx)
{
	int		i;

	_snprintf (out, outsize, "%s.bak", path);
	out[outsize - 1] = 0;
	if (!exists (ctx, out))
		return 1;
	for (i = 1; i < 100; i++)
	{
		_snprintf (out, outsize, "%s.bak%d", path, i);
		out[outsize - 1] = 0;
		if (!exists (ctx, out))
			return 1;
	}
	return 0;
}
