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
 * cl_xdl.c: kpded2 compressed / chunked download reassembly (see cl_xdl.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cl_xdl.h"

static void Err (char *err, int errsize, const char *msg)
{
	if (err && errsize > 0)
	{
		strncpy (err, msg, errsize - 1);
		err[errsize - 1] = 0;
	}
}

void XDL_Free (xdl_t *x)
{
	free (x->data);
	free (x->got);
	free (x->reqtime);
	free (x->inf);
	memset (x, 0, sizeof(*x));
}

int XDL_Begin (xdl_t *x, int id, int blk, int size, int usize, char *err, int errsize)
{
	XDL_Free (x);
	if (blk > 0)
	{
		Err (err, errsize, "not a first packet");
		return XDL_ERROR;
	}
	if (size < 0 || usize < 0 || blk < -(XDL_MAX_STREAM / 1024))
	{
		Err (err, errsize, "bad sizes in the header");
		return XDL_ERROR;
	}
	x->id = id;
	x->offset = -blk * 1024;
	x->compressed = usize != 0;
	if (x->compressed)
	{
		x->file_size = usize;
		x->stream_len = size;
	}
	else
	{
		x->file_size = size;
		x->stream_len = size - x->offset;
	}
	if (x->offset > x->file_size || x->stream_len < 0)
	{
		Err (err, errsize, "the resume point is past the end of the file");
		return XDL_ERROR;
	}
	if (x->stream_len > XDL_MAX_STREAM || x->file_size > XDL_MAX_STREAM)
	{
		Err (err, errsize, "the file is too large");
		return XDL_ERROR;
	}
	if (x->compressed && x->stream_len == 0)
	{
		Err (err, errsize, "an empty compressed transfer");
		return XDL_ERROR;
	}
	x->nchunks = (x->stream_len + XDL_CHUNK - 1) / XDL_CHUNK;
	x->data = malloc (x->stream_len ? x->stream_len : 1);
	x->got = calloc (x->nchunks ? x->nchunks : 1, 1);
	x->reqtime = calloc (x->nchunks ? x->nchunks : 1, sizeof(int));
	if (x->compressed)
		x->inf = malloc (sizeof(inf_t));
	if (!x->data || !x->got || !x->reqtime || (x->compressed && !x->inf))
	{
		XDL_Free (x);
		Err (err, errsize, "out of memory for the transfer");
		return XDL_ERROR;
	}
	if (x->inf)
		Inf_Init (x->inf);
	x->active = 1;
	return 0;
}

static int ChunkLen (const xdl_t *x, int idx)
{
	if (idx < x->nchunks - 1)
		return XDL_CHUNK;
	return x->stream_len - idx * XDL_CHUNK;
}

int XDL_Chunk (xdl_t *x, int idx, const unsigned char *data, int len, int now, xdl_sink_t sink, void *ctx, char *err, int errsize)
{
	int		end, ret, used;

	if (!x->active)
		return XDL_IGNORED;
	if (x->nchunks == 0)
	{
		// an empty file (or nothing left after the resume point): done with the header
		if (len != 0)
		{
			Err (err, errsize, "data for an empty transfer");
			return XDL_ERROR;
		}
		x->active = 0;
		return XDL_DONE;
	}
	if (idx < 0 || idx >= x->nchunks)
	{
		Err (err, errsize, "chunk number out of range");
		return XDL_ERROR;
	}
	if (x->got[idx])
		return XDL_IGNORED;
	if (len != ChunkLen (x, idx))
	{
		char	m[96];

		sprintf (m, "chunk %d has %d bytes, expected %d", idx, len, ChunkLen (x, idx));
		Err (err, errsize, m);
		return XDL_ERROR;
	}
	if (x->reqtime[idx])
	{
		int		sample = now - x->reqtime[idx];

		if (sample < 0)
			sample = 0;
		if (!x->rtt)
			x->rtt = sample + 50;
		else
		{
			int		target = sample + 50 + sample / 4;

			if (target < 60)
				target = 60;
			x->rtt = (x->rtt * 3 + target) / 4;
		}
	}
	memcpy (x->data + idx * XDL_CHUNK, data, len);
	x->got[idx] = 1;
	x->recvd++;

	if (idx != x->next)
		return XDL_MORE;			// waits for the chunks before it
	while (x->next < x->nchunks && x->got[x->next])
		x->next++;
	end = x->next == x->nchunks ? x->stream_len : x->next * XDL_CHUNK;

	if (!x->compressed)
	{
		if (!sink (ctx, x->data + x->fed, end - x->fed))
		{
			Err (err, errsize, "write error");
			return XDL_ERROR;
		}
		x->out += end - x->fed;
		x->fed = end;
		if (x->fed < x->stream_len)
			return XDL_MORE;
		x->active = 0;
		return XDL_DONE;
	}

	{
		unsigned	before = x->inf->total;

		ret = Inf_Run (x->inf, x->data + x->fed, end - x->fed, &used, end == x->stream_len, sink, ctx);
		x->fed += used;
		x->out += x->inf->total - before;
	}
	if (ret < 0)
	{
		char	m[96];

		sprintf (m, "decompression error (%d: %s)", ret, Inf_ErrorString (ret));
		Err (err, errsize, m);
		return XDL_ERROR;
	}
	if (ret == INF_MORE)
		return XDL_MORE;
	// the stream ended: it must have given exactly the rest of the file
	if (x->out != (unsigned)(x->file_size - x->offset))
	{
		char	m[96];

		sprintf (m, "decompressed %u bytes, expected %d", x->out, x->file_size - x->offset);
		Err (err, errsize, m);
		return XDL_ERROR;
	}
	x->active = 0;
	return XDL_DONE;
}

int XDL_Percent (const xdl_t *x)
{
	double	have;

	if (x->file_size <= 0)
		return 0;
	if (x->compressed)
		have = x->offset + (double)x->recvd / (x->nchunks ? x->nchunks : 1) * (x->file_size - x->offset);
	else
		have = x->offset + (double)x->recvd * XDL_CHUNK;
	if (have > x->file_size)
		have = x->file_size;
	return (int)(have * 100.0 / x->file_size);
}

int XDL_FormatRequest (char *out, int outsize, const int *chunks, int n)
{
	int		i, len, l;
	char	num[16];

	if (outsize < 8)
	{
		if (outsize > 0)
			out[0] = 0;
		return 0;
	}
	strcpy (out, "nextdl2");
	len = 7;
	for (i = 0; i < n; i++)
	{
		l = sprintf (num, " %d", chunks[i]);
		if (len + l >= outsize)
			break;			// only whole numbers
		memcpy (out + len, num, l + 1);
		len += l;
	}
	return len;
}

int XDL_ParsePatchCmd (const char *s, xdl_pcmd_t *p)
{
	const char	*w;
	int			n;

	memset (p, 0, sizeof(*p));
	if (!s || (unsigned char)s[0] != 0x7f || s[1] != 'p' || s[2] != ' ')
		return p->kind = XDL_P_NONE;
	w = s + 3;
	while (*w == ' ')
		w++;
	if (!strncmp (w, "dlr", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n'))
	{
		p->kind = XDL_P_DLR;
		n = sscanf (w + 3, "%d %d", &p->a, &p->b);
		if (n < 1)
			p->a = 0;
		if (n < 2)
			p->b = 0;
		return p->kind;
	}
	if (!strncmp (w, "cmp", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n'))
		return p->kind = XDL_P_CMP;
	if (!strncmp (w, "fps", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n'))
	{
		if (sscanf (w + 3, "%d", &p->a) < 1)
			p->a = 0;
		return p->kind = XDL_P_FPS;
	}
	if (!strncmp (w, "upd", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n'))
	{
		n = sscanf (w + 3, "%d %d", &p->a, &p->b);
		if (n < 1)
			p->a = 0;
		if (n < 2)
			p->b = 0;
		return p->kind = XDL_P_UPD;
	}
	if (!strncmp (w, "snp", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n'))
		return p->kind = XDL_P_SNP;
	if (!strncmp (w, "error ", 6))
	{
		const char	*t = w + 6;
		char		*q;

		if (*t == '"')
			t++;
		strncpy (p->text, t, sizeof(p->text) - 1);
		if ((q = strchr (p->text, '"')) != NULL)
			*q = 0;
		n = (int)strlen (p->text);
		while (n > 0 && (p->text[n - 1] == '\n' || p->text[n - 1] == '\r'))
			p->text[--n] = 0;
		return p->kind = XDL_P_ERROR;
	}
	if (!strncmp (w, "modstack", 8) && (w[8] == ' ' || w[8] == 0 || w[8] == '\n' || w[8] == '\r'))
	{
		const char *t = w + 8;
		while (*t == ' ')
			t++;
		strncpy (p->text, t, sizeof(p->text) - 1);
		p->text[sizeof(p->text) - 1] = 0;
		n = (int)strlen (p->text);
		while (n > 0 && (p->text[n - 1] == '\n' || p->text[n - 1] == '\r' || p->text[n - 1] == ' '))
			p->text[--n] = 0;
		return p->kind = XDL_P_MODSTACK;
	}
	if (!strncmp (w, "rgt ", 4))
	{
		const char *t = w + 4;
		while (*t == ' ')
			t++;
		strncpy (p->text, t, sizeof(p->text) - 1);
		p->text[sizeof(p->text) - 1] = 0;
		n = (int)strlen (p->text);
		while (n > 0 && (p->text[n - 1] == '\n' || p->text[n - 1] == '\r' || p->text[n - 1] == ' '))
			p->text[--n] = 0;
		return p->kind = XDL_P_RGT;
	}
	if (!strncmp (w, "fps", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n' || w[3] == '\r'))
	{
		if (sscanf (w + 3, "%d", &p->a) < 1)
			p->a = 0;
		return p->kind = XDL_P_FPS;
	}
	if (!strncmp (w, "upd", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n' || w[3] == '\r'))
	{
		n = sscanf (w + 3, "%d %d", &p->a, &p->b);
		if (n < 1)
			p->a = 0;
		if (n < 2)
			p->b = 0;
		return p->kind = XDL_P_UPD;
	}
	if (!strncmp (w, "snp", 3) && (w[3] == ' ' || w[3] == 0 || w[3] == '\n' || w[3] == '\r'))
		return p->kind = XDL_P_SNP;
	// KPX sideband: synced server options and client visuals (the words are checked whole, "optsend" before "opts")
	{
		static const char	*fxwords[] = { "itmc", "itm", "escale", "vrfl", "vrapi", "bmwin", "cradar", "sndofs", "ckick", "ckickend", "ckicklock", "cround", "autobal", "chold", NULL };
		int					k;

		for (n = 0; w[n] && w[n] != ' ' && w[n] != '\n' && w[n] != '\r'; n++)
			;
		if (n == 7 && !strncmp (w, "optsend", 7))
		{
			strcpy (p->text, "optsend");
			p->args = w + 7;
			return p->kind = XDL_P_OPTSEND;
		}
		if (n == 4 && !strncmp (w, "opts", 4))
		{
			strcpy (p->text, "opts");
			p->args = w + 4;
			while (*p->args == ' ')
				p->args++;
			return p->kind = XDL_P_OPTS;
		}
		if (n == 6 && !strncmp (w, "httpdl", 6))
		{
			strcpy (p->text, "httpdl");
			p->args = w + 6;
			while (*p->args == ' ')
				p->args++;
			return p->kind = XDL_P_HTTPDL;
		}
		if (n == 6 && !strncmp (w, "kpxnet", 6))
		{
			unsigned int	um = 0;
			int				did = 0;
			int				got;
			strcpy (p->text, "kpxnet");
			p->args = w + 6;
			while (*p->args == ' ')
				p->args++;
			got = sscanf (p->args, "%x %d", &um, &did);
			p->a = (got >= 1) ? (int)um : 0;
			p->b = (got >= 2) ? did : 0;
			return p->kind = XDL_P_KPXNET;
		}
		if (n == 3 && !strncmp (w, "clk", 3))
		{
			strcpy (p->text, "clk");
			p->args = w + 3;
			while (*p->args == ' ')
				p->args++;
			if (sscanf (p->args, "%d", &p->a) < 1)
				p->a = 0;
			p->b = 0;
			return p->kind = XDL_P_CLK;
		}
		for (k = 0; fxwords[k]; k++)
		{
			if (n == (int)strlen (fxwords[k]) && !strncmp (w, fxwords[k], n))
			{
				strcpy (p->text, fxwords[k]);
				p->args = w + n;
				while (*p->args == ' ')
					p->args++;
				return p->kind = XDL_P_KPXFX;
			}
		}
	}
	// another word: keep it for a developer message
	for (n = 0; w[n] && w[n] != ' ' && w[n] != '\n' && n < (int)sizeof(p->text) - 1; n++)
		p->text[n] = w[n];
	p->text[n] = 0;
	return p->kind = XDL_P_OTHER;
}

int XDL_UpdateMsec (int sv_fps, int fps)
{
	if (fps < XDL_FPS_MIN || fps > XDL_FPS_MAX)
		return 0;
	if (sv_fps >= fps && sv_fps <= XDL_FPS_MAX && sv_fps % fps == 0)
		return (sv_fps / fps) * (1000 / sv_fps);	// whole server frames; the server's time step is 1000 / sv_fps, an integer division
	return 1000 / fps;
}
