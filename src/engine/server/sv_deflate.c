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
sv_deflate.c: raw DEFLATE (RFC 1951) of a short message run, for the spawn data a server sends to a client that
announced "cmp=1" (svc_cpacket). One block with the fixed Huffman codes, and LZ77 matches found through hash chains:
the configstrings are paths that repeat their folders and prefixes, which the matches take out, and a dynamic table
would add little to input of a few kilobytes.
*/
#include "server.h"

#define	DEF_MAXIN		16384		// the longest input
#define	DEF_HASHBITS	12
#define	DEF_CHAIN		32			// candidates looked at for a match
#define	DEF_MINMATCH	3
#define	DEF_MAXMATCH	258

static const unsigned short	len_base[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const byte			len_extra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short	dist_base[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
	1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const byte			dist_extra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

typedef struct
{
	byte		*out;
	int			max, len;
	unsigned	acc;			// bits not yet written, the first one lowest
	int			nacc;
	qboolean	over;
} defbits_t;

static void Def_Bits (defbits_t *b, unsigned value, int n)
{
	b->acc |= value << b->nacc;
	b->nacc += n;
	while (b->nacc >= 8)
	{
		if (b->len < b->max)
			b->out[b->len++] = (byte)b->acc;
		else
			b->over = true;
		b->acc >>= 8;
		b->nacc -= 8;
	}
}

// a Huffman code goes out from its first bit, which is its highest
static void Def_Code (defbits_t *b, unsigned code, int n)
{
	unsigned	r = 0;
	int			i;

	for (i = 0; i < n; i++)
		r |= ((code >> i) & 1) << (n - 1 - i);
	Def_Bits (b, r, n);
}

// a symbol of the literal/length alphabet, with the fixed codes
static void Def_Symbol (defbits_t *b, int sym)
{
	if (sym < 144)
		Def_Code (b, 0x30 + sym, 8);
	else if (sym < 256)
		Def_Code (b, 0x190 + sym - 144, 9);
	else if (sym < 280)
		Def_Code (b, sym - 256, 7);
	else
		Def_Code (b, 0xC0 + sym - 280, 8);
}

static void Def_Match (defbits_t *b, int length, int dist)
{
	int		i;

	for (i = 28; length < len_base[i]; i--)
		;
	Def_Symbol (b, 257 + i);
	Def_Bits (b, length - len_base[i], len_extra[i]);
	for (i = 29; dist < dist_base[i]; i--)
		;
	Def_Code (b, i, 5);
	Def_Bits (b, dist - dist_base[i], dist_extra[i]);
}

static int	def_head[1 << DEF_HASHBITS];
static int	def_prev[DEF_MAXIN];

static int Def_Hash (const byte *p)
{
	return ((p[0] << 8) ^ (p[1] << 4) ^ p[2]) & ((1 << DEF_HASHBITS) - 1);
}

/*
==================
SV_Deflate

Compresses in[0 .. inlen) into out as a raw DEFLATE stream and returns its length, or -1 when the input is longer than
DEF_MAXIN or the stream does not fit in outmax bytes.
==================
*/
int SV_Deflate (const byte *in, int inlen, byte *out, int outmax)
{
	defbits_t	b;
	int			i, k, n, cand, chain, best, bestdist, len, h;

	if (inlen < 0 || inlen > DEF_MAXIN)
		return -1;

	memset (&b, 0, sizeof(b));
	b.out = out;
	b.max = outmax;
	memset (def_head, -1, sizeof(def_head));

	Def_Bits (&b, 1, 1);		// the last block
	Def_Bits (&b, 1, 2);		// with the fixed codes

	for (i = 0; i < inlen; )
	{
		best = 0;
		bestdist = 0;
		if (i + DEF_MINMATCH <= inlen)
		{
			h = Def_Hash (in + i);
			for (cand = def_head[h], chain = DEF_CHAIN; cand >= 0 && chain > 0; cand = def_prev[cand], chain--)
			{
				n = inlen - i < DEF_MAXMATCH ? inlen - i : DEF_MAXMATCH;
				for (len = 0; len < n && in[cand + len] == in[i + len]; len++)
					;
				if (len > best)
				{
					best = len;
					bestdist = i - cand;
					if (len == n)
						break;
				}
			}
		}

		if (best >= DEF_MINMATCH)
		{
			Def_Match (&b, best, bestdist);
			n = best;
		}
		else
		{
			Def_Symbol (&b, in[i]);
			n = 1;
		}

		// the positions the symbol covers go into the hash chains
		for (k = 0; k < n; k++, i++)
		{
			if (i + DEF_MINMATCH <= inlen)
			{
				h = Def_Hash (in + i);
				def_prev[i] = def_head[h];
				def_head[h] = i;
			}
		}
		if (b.over)
			return -1;
	}

	Def_Symbol (&b, 256);		// the end of the block
	if (b.nacc)
		Def_Bits (&b, 0, 8 - b.nacc);
	return b.over ? -1 : b.len;
}
