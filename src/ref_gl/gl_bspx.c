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
// gl_bspx.c: BSPX directory lookup and lighting lumps (gl_bspx.h)
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "q_shared.h"
#include "qfiles.h"
#include "gl_bspx.h"

/*
==============================================================================

Little-endian readers and BSPX directory lookup

==============================================================================
*/

static unsigned short BSPX_UShort (const byte *p)
{
	return (unsigned short)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static unsigned BSPX_UInt (const byte *p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static int BSPX_Int (const byte *p)
{
	return (int)BSPX_UInt (p);
}

static float BSPX_Float (const byte *p)
{
	unsigned	u = BSPX_UInt (p);
	float		f;

	memcpy (&f, &u, sizeof(f));
	return f;
}

static qboolean BSPX_Inside (int fileofs, int filelen, int length)
{
	return fileofs >= 0 && filelen >= 0 && fileofs <= length - filelen;
}

qboolean BSPX_CountFits (int count, int itemsize)
{
	return count >= 0 && itemsize > 0 && count <= INT_MAX / itemsize;
}

static int BSPX_Start (const dheader_t *header, int bsplen)
{
	int		i, end = (int)sizeof(dheader_t);

	for (i = 0; i < HEADER_LUMPS; i++)
	{
		const lump_t	*l = &header->lumps[i];

		if (i == LUMP_POP || l->filelen == 0)
			continue;
		if (BSPX_Inside (l->fileofs, l->filelen, bsplen) && l->fileofs > end - l->filelen)
			end = l->fileofs + l->filelen;
	}
	return end;
}

int BSPX_FindLump (const byte *bsp, int bsplen, const dheader_t *header, const char *name,
	const byte **data, int *length, char *reason, int reasonsize)
{
	byte	key[BSPX_NAMELEN];
	int		at, pad, count, i;

	if (reason && reasonsize > 0)
		reason[0] = 0;
	if (!bsp || !header || !name || !data || !length || bsplen < (int)sizeof(dheader_t))
		return 0;

	memset (key, 0, sizeof(key));
	for (i = 0; i < BSPX_NAMELEN && name[i]; i++)
		key[i] = (byte)name[i];
	if (name[i])
		return 0;

	at = BSPX_Start (header, bsplen);
	pad = -at & 3;
	if (bsplen - at < pad + 4 || memcmp (bsp + at + pad, "BSPX", 4) != 0)
		return 0;

	at += pad + 4;
	if (bsplen - at < 4)
	{
		if (reason && reasonsize > 0)
			snprintf (reason, reasonsize, "the BSPX directory is damaged");
		return -1;
	}
	count = BSPX_Int (bsp + at);
	at += 4;
	if (count < 0 || count > (bsplen - at) / BSPX_ENTRY_SIZE)
	{
		if (reason && reasonsize > 0)
			snprintf (reason, reasonsize, "the BSPX directory is damaged");
		return -1;
	}

	for (i = 0; i < count; i++, at += BSPX_ENTRY_SIZE)
	{
		if (memcmp (bsp + at, key, BSPX_NAMELEN) == 0)
		{
			int		fileofs = BSPX_Int (bsp + at + BSPX_NAMELEN);
			int		filelen = BSPX_Int (bsp + at + BSPX_NAMELEN + 4);

			if (!BSPX_Inside (fileofs, filelen, bsplen))
			{
				if (reason && reasonsize > 0)
					snprintf (reason, reasonsize, "the BSPX lump %s does not lie in the file", name);
				return -1;
			}
			*data = bsp + fileofs;
			*length = filelen;
			return 1;
		}
	}
	return 0;
}

/*
==============================================================================

LIGHTGRID_OCTREE: the check

==============================================================================
*/

#define LGRID_COUNT_SIZE	4		// num_nodes and num_leafs
#define LGRID_NODES			(LGRID_HEADER_SIZE + LGRID_COUNT_SIZE)		// where the nodes start
#define LGRID_CHILDREN		12		// where a node's children start in it

// where LGrid_Check is in a lump, the grid's size, and why it stopped
typedef struct
{
	const byte	*lump;
	int			length;
	int			at;					// the next byte to read
	int			size[3];			// the grid's, in points
	const char	*fault;				// why the lump is not a sound grid
} lgridscan_t;

static qboolean LGrid_Fault (lgridscan_t *s, const char *fault)
{
	s->fault = fault;
	return false;
}

// the header's fields (the lump holds the header)
static void LGrid_ReadHeader (const byte *lump, lightgrid_t *g)
{
	int		j;

	for (j = 0; j < 3; j++)
	{
		g->dist[j] = BSPX_Float (lump + 4 * j);
		g->size[j] = BSPX_Int (lump + 12 + 4 * j);
		g->mins[j] = BSPX_Float (lump + 24 + 4 * j);
	}
	g->root = BSPX_UInt (lump + LGRID_HEADER_SIZE - 4);
}

// a leaf's mins and size (its LGRID_LEAF_SIZE bytes at p)
static void LGrid_ReadLeaf (const byte *p, lgridleaf_t *out)
{
	int		j;

	for (j = 0; j < 3; j++)
	{
		out->mins[j] = BSPX_Int (p + 4 * j);
		out->size[j] = BSPX_Int (p + 12 + 4 * j);
	}
}

// the bytes of the point whose count byte is count
static int LGrid_PointBytes (int count)
{
	return count == LGRID_POINT_OCCLUDED ? 1 : 1 + 4 * count;
}

// the header and the node count: the nodes inside the lump
static qboolean LGrid_CheckHeader (lgridscan_t *s, lightgrid_t *g, lgridfacts_t *facts)
{
	unsigned	numnodes;
	int			j;

	if (s->length < LGRID_NODES)
		return LGrid_Fault (s, "the header is cut short");
	LGrid_ReadHeader (s->lump, g);
	for (j = 0; j < 3; j++)
	{
		if (!(isfinite (g->dist[j]) && g->dist[j] > 0))
			return LGrid_Fault (s, "a grid spacing that is not above 0");
		if (!isfinite (g->mins[j]))
			return LGrid_Fault (s, "a grid origin that is not a number");
		if (g->size[j] < 1)
			return LGrid_Fault (s, "a grid size below 1");
		s->size[j] = g->size[j];
	}
	numnodes = BSPX_UInt (s->lump + LGRID_HEADER_SIZE);
	s->at = LGRID_NODES;
	if ((long long)numnodes * LGRID_NODE_SIZE > s->length - s->at)
		return LGrid_Fault (s, "more nodes than the lump holds");
	facts->numnodes = (int)numnodes;
	s->at += facts->numnodes * LGRID_NODE_SIZE;
	return true;
}

// the points of a leaf, count of them from s->at: each inside the lump, its count byte a pair count or occluded
static qboolean LGrid_CheckPoints (lgridscan_t *s, int count)
{
	int		i, pairs;

	for (i = 0; i < count; i++)
	{
		if (s->at >= s->length)
			return LGrid_Fault (s, "a leaf's points run past the lump");
		pairs = s->lump[s->at];
		if (pairs > LGRID_PAIRS && pairs != LGRID_POINT_OCCLUDED)
			return LGrid_Fault (s, "a point with a bad pair count");
		if (LGrid_PointBytes (pairs) > s->length - s->at)
			return LGrid_Fault (s, "a leaf's points run past the lump");
		s->at += LGrid_PointBytes (pairs);
	}
	return true;
}

// the leaf at s->at, inside the grid, and its points; their count into *points
static qboolean LGrid_CheckLeaf (lgridscan_t *s, int *points)
{
	lgridleaf_t	leaf;
	long long	count = 1;
	int			j;

	if (s->length - s->at < LGRID_LEAF_SIZE)
		return LGrid_Fault (s, "a leaf is cut short");
	LGrid_ReadLeaf (s->lump + s->at, &leaf);
	s->at += LGRID_LEAF_SIZE;
	for (j = 0; j < 3; j++)
	{
		if (leaf.size[j] < 1 || leaf.mins[j] < 0 || (long long)leaf.mins[j] + leaf.size[j] > s->size[j])
			return LGrid_Fault (s, "a leaf outside the grid");
		count *= leaf.size[j];		// below 2^31 before, so no overflow
		if (count > s->length - s->at)
			return LGrid_Fault (s, "a leaf with more points than the lump holds");
	}
	*points = (int)count;
	return LGrid_CheckPoints (s, *points);
}

// the leaf count and every leaf (a leaf takes its LGRID_LEAF_SIZE bytes and at least one point)
static qboolean LGrid_CheckLeafs (lgridscan_t *s, lgridfacts_t *facts)
{
	unsigned	numleafs;
	int			i, points;

	if (s->length - s->at < LGRID_COUNT_SIZE)
		return LGrid_Fault (s, "the leaf count is cut short");
	numleafs = BSPX_UInt (s->lump + s->at);
	s->at += LGRID_COUNT_SIZE;
	if (numleafs > (unsigned)((s->length - s->at) / (LGRID_LEAF_SIZE + 1)))
		return LGrid_Fault (s, "more leaves than the lump holds");
	facts->numleafs = (int)numleafs;
	for (i = 0; i < facts->numleafs; i++)
	{
		if (!LGrid_CheckLeaf (s, &points))
			return false;
		facts->numpoints += points;		// below the lump's length: a point takes a byte
	}
	return true;
}

// why a child (or the root) names nothing in the grid; NULL when it is an occluded block, a leaf or a node
static const char *LGrid_ChildFault (unsigned child, const lgridfacts_t *facts)
{
	if (child & LGRID_OCCLUDED)
		return NULL;
	if (child & LGRID_LEAF)
		return (child & ~LGRID_LEAF) < (unsigned)facts->numleafs ? NULL : "a leaf index past the leaves";
	return child < (unsigned)facts->numnodes ? NULL : "a node index past the nodes";
}

// every child of every node, and the root
static qboolean LGrid_CheckChildren (lgridscan_t *s, unsigned root, const lgridfacts_t *facts)
{
	const byte	*node = s->lump + LGRID_NODES;
	int			i, k;

	for (i = 0; i < facts->numnodes; i++, node += LGRID_NODE_SIZE)
	{
		for (k = 0; k < 8; k++)
		{
			s->fault = LGrid_ChildFault (BSPX_UInt (node + LGRID_CHILDREN + 4 * k), facts);
			if (s->fault)
				return false;
		}
	}
	s->fault = LGrid_ChildFault (root, facts);
	return !s->fault;
}

qboolean LGrid_Check (const byte *lump, int length, lgridfacts_t *facts, char *reason, int reasonsize)
{
	lgridscan_t	s = { lump, length, 0, { 0, 0, 0 }, NULL };
	lightgrid_t	g;

	memset (facts, 0, sizeof(*facts));
	if (LGrid_CheckHeader (&s, &g, facts) && LGrid_CheckLeafs (&s, facts) && LGrid_CheckChildren (&s, g.root, facts))
		return true;
	snprintf (reason, reasonsize, "%s", s.fault);
	return false;
}

/*
==============================================================================

LIGHTGRID_OCTREE: the layout

==============================================================================
*/

// where each part of a grid lies in its block, in bytes from the block's start
typedef struct
{
	long long	nodes, leafs, points, data, marks, end;
} lgridlayout_t;

// at, rounded up to a multiple of align
static long long LGrid_Align (long long at, long long align)
{
	return (at + align - 1) / align * align;
}

// the nodes, the leaves and the point offsets, each aligned for its type; then the lump's copy and a mark byte a node
static void LGrid_Layout (const lgridfacts_t *facts, int length, lgridlayout_t *l)
{
	l->nodes = 0;
	l->leafs = LGrid_Align (l->nodes + facts->numnodes * (long long)sizeof(lgridnode_t),
		(long long)_Alignof (lgridleaf_t));
	l->points = LGrid_Align (l->leafs + facts->numleafs * (long long)sizeof(lgridleaf_t), (long long)_Alignof (int));
	l->data = l->points + facts->numpoints * (long long)sizeof(int);
	l->marks = l->data + length;
	l->end = l->marks + facts->numnodes;
}

long long LGrid_Bytes (const lgridfacts_t *facts, int length)
{
	lgridlayout_t	l;

	LGrid_Layout (facts, length, &l);
	return l.end;
}

// the node at p
static void LGrid_ReadNode (const byte *p, lgridnode_t *out)
{
	int		k;

	for (k = 0; k < 3; k++)
		out->division[k] = BSPX_Int (p + 4 * k);
	for (k = 0; k < 8; k++)
		out->children[k] = BSPX_UInt (p + LGRID_CHILDREN + 4 * k);
}

// the leaves from at in the grid's copy of the lump, and the offset of each of their points
static void LGrid_BuildLeafs (lightgrid_t *g, int at)
{
	lgridleaf_t	*leaf = g->leafs;
	int			i, j, count, point = 0;

	for (i = 0; i < g->numleafs; i++, leaf++)
	{
		LGrid_ReadLeaf (g->data + at, leaf);
		at += LGRID_LEAF_SIZE;
		leaf->firstpoint = point;
		count = leaf->size[0] * leaf->size[1] * leaf->size[2];
		for (j = 0; j < count; j++, point++)
		{
			g->points[point] = at;
			at += LGrid_PointBytes (g->data[at]);
		}
	}
}

// Whether the nodes are a tree: no node is a child twice (of two nodes, or twice of one), and the root node never is
// (marks: a byte a node). Every node's children count, whether the root reaches it or not.
static qboolean LGrid_IsTree (const lightgrid_t *g, byte *marks)
{
	const lgridnode_t	*node = g->nodes;
	unsigned			child;
	int					i, k;

	memset (marks, 0, g->numnodes);
	if (!(g->root & (LGRID_OCCLUDED | LGRID_LEAF)))
		marks[g->root] = 1;
	for (i = 0; i < g->numnodes; i++, node++)
	{
		for (k = 0; k < 8; k++)
		{
			child = node->children[k];
			if (child & (LGRID_OCCLUDED | LGRID_LEAF))
				continue;
			if (marks[child])
				return false;
			marks[child] = 1;
		}
	}
	return true;
}

qboolean LGrid_IsTreeRaw (const byte *lump, const lgridfacts_t *facts)
{
	byte		*marks;
	const byte	*node = lump + LGRID_NODES;
	unsigned	root = BSPX_UInt (lump + LGRID_HEADER_SIZE - 4);
	unsigned	child;
	int			i, k;

	if (facts->numnodes <= 0)
		return true;
	marks = (byte *)calloc ((size_t)facts->numnodes, 1);
	if (!marks)
		return true;	// fall back to LGrid_Build's check on OOM
	if (!(root & (LGRID_OCCLUDED | LGRID_LEAF)))
		marks[root] = 1;
	for (i = 0; i < facts->numnodes; i++, node += LGRID_NODE_SIZE)
	{
		for (k = 0; k < 8; k++)
		{
			child = BSPX_UInt (node + LGRID_CHILDREN + 4 * k);
			if (child & (LGRID_OCCLUDED | LGRID_LEAF))
				continue;
			if (marks[child])
			{
				free (marks);
				return false;
			}
			marks[child] = 1;
		}
	}
	free (marks);
	return true;
}

qboolean LGrid_Build (const byte *lump, int length, const lgridfacts_t *facts, void *mem, lightgrid_t *out)
{
	byte			*block = (byte *)mem;
	lgridlayout_t	l;
	int				i, at = LGRID_NODES;

	LGrid_Layout (facts, length, &l);
	LGrid_ReadHeader (lump, out);
	out->numnodes = facts->numnodes;
	out->numleafs = facts->numleafs;
	out->numpoints = facts->numpoints;
	out->nodes = (lgridnode_t *)(block + l.nodes);
	out->leafs = (lgridleaf_t *)(block + l.leafs);
	out->points = (int *)(block + l.points);
	out->data = block + l.data;
	memcpy (out->data, lump, length);
	for (i = 0; i < out->numnodes; i++, at += LGRID_NODE_SIZE)
		LGrid_ReadNode (lump + at, &out->nodes[i]);
	LGrid_BuildLeafs (out, at + LGRID_COUNT_SIZE);
	return LGrid_IsTree (out, block + l.marks);
}

/*
==============================================================================

LIGHTGRID_OCTREE: the lookup. Its helpers are named LGrid_Sample... and call nothing else in this file.

==============================================================================
*/

// the leaf grid point g is in, -1 in an occluded block (a walk from the root of a tree ends)
static int LGrid_SampleWalk (const lightgrid_t *grid, const int g[3])
{
	const int	*d;
	unsigned	child = grid->root;

	while (!(child & (LGRID_OCCLUDED | LGRID_LEAF)))
	{
		d = grid->nodes[child].division;
		child = grid->nodes[child].children[4 * (g[0] >= d[0]) + 2 * (g[1] >= d[1]) + (g[2] >= d[2])];
	}
	if (child & LGRID_OCCLUDED)
		return -1;
	return (int)(child & ~LGRID_LEAF);
}

// weight times a pair's colour added to its style's entry
static void LGrid_SampleAdd (lgridlight_t *light, int style, const byte *rgb, float weight)
{
	int		i, c;

	for (i = 0; i < light->count; i++)
		if (light->style[i] == style)
			break;
	if (i == light->count)
	{
		light->style[i] = (byte)style;
		VectorClear (light->rgb[i]);
		light->count++;
	}
	for (c = 0; c < 3; c++)
		light->rgb[i][c] += rgb[c] * weight;
}

// grid point g's pairs, weighted, added to light: false when it is outside the grid, occluded, or in no leaf that
// holds it
static qboolean LGrid_SampleCorner (const lightgrid_t *grid, const int g[3], float weight, lgridlight_t *light)
{
	const lgridleaf_t	*leaf;
	const byte			*point;
	int					j, l[3], at, pairs;

	for (j = 0; j < 3; j++)
		if (g[j] < 0 || g[j] >= grid->size[j])
			return false;
	at = LGrid_SampleWalk (grid, g);
	if (at < 0)
		return false;
	leaf = &grid->leafs[at];
	for (j = 0; j < 3; j++)
	{
		l[j] = g[j] - leaf->mins[j];
		if (l[j] < 0 || l[j] >= leaf->size[j])
			return false;
	}
	point = grid->data + grid->points[leaf->firstpoint + (l[2] * leaf->size[1] + l[1]) * leaf->size[0] + l[0]];
	if (*point == LGRID_POINT_OCCLUDED)
		return false;
	for (pairs = *point++; pairs; pairs--, point += 4)
		if (point[0] != 255)
			LGrid_SampleAdd (light, point[0], point + 1, weight);
	return true;
}

qboolean LGrid_Sample (const lightgrid_t *grid, const vec3_t p, lgridlight_t *out)
{
	lgridlight_t	light;
	double			f[3], t[3], weight, total = 0;
	int				g0[3], g[3], c, j, up;

	for (j = 0; j < 3; j++)
	{
		f[j] = ((double)p[j] - grid->mins[j]) / grid->dist[j];
		if (!(f[j] > -1 && f[j] < grid->size[j]))
			return false;
		g0[j] = (int)floor (f[j]);
		t[j] = f[j] - g0[j];
	}
	light.count = 0;
	for (c = 0; c < LGRID_CORNERS; c++)
	{
		weight = 1;
		for (j = 0; j < 3; j++)
		{
			up = (c >> (2 - j)) & 1;		// corner c: bit 2 the x axis, bit 1 y, bit 0 z
			g[j] = g0[j] + up;
			weight *= up ? t[j] : 1 - t[j];
		}
		if (weight > 0 && LGrid_SampleCorner (grid, g, (float)weight, &light))
			total += weight;
	}
	if (total < 1e-6)
		return false;
	for (c = 0; c < light.count; c++)
		for (j = 0; j < 3; j++)
			light.rgb[c][j] = (float)(light.rgb[c][j] / total);
	*out = light;
	return true;
}

/*
==============================================================================

DECOUPLED_LM

==============================================================================
*/

#define DLM_ROWS			8			// where a record's rows start in it

qboolean DLM_Check (int length, int numfaces, char *reason, int reasonsize)
{
	if ((long long)numfaces * DLM_RECORD_SIZE == length)
		return true;
	snprintf (reason, reasonsize, "%d bytes, not %d for each of %d faces", length, DLM_RECORD_SIZE, numfaces);
	return false;
}

void DLM_Face (const byte *lump, int i, dlmface_t *out)
{
	const byte	*p = lump + (size_t)i * DLM_RECORD_SIZE;
	int			j, k;

	out->width = (int)BSPX_UShort (p);
	out->height = (int)BSPX_UShort (p + 2);
	out->offset = BSPX_Int (p + 4);
	for (j = 0; j < 2; j++)
		for (k = 0; k < 4; k++)
			out->rows[j][k] = BSPX_Float (p + DLM_ROWS + 16 * j + 4 * k);
}

// why a record whose offset is not DLM_NONE does not fit (DLM_RecordFits); NULL when it does
static const char *DLM_RecordFault (const dlmface_t *rec, int nummaps, int lightsize)
{
	long long	luxels;		// below 2^62: no overflow
	int			j, k;

	if (rec->width < 1 || rec->height < 1)
		return "a size below 1";
	for (j = 0; j < 2; j++)
	{
		for (k = 0; k < 4; k++)
			if (!isfinite (rec->rows[j][k]))
				return "a number in its rows that is not finite";
		if (rec->rows[j][0] == 0 && rec->rows[j][1] == 0 && rec->rows[j][2] == 0)
			return "a row with no direction";
	}
	luxels = (long long)rec->width * rec->height;
	if (rec->offset < 0 || rec->offset > lightsize || (nummaps > 0 && luxels > (lightsize - rec->offset) / (3LL * nummaps)))
		return "its samples are not inside the lighting";
	return NULL;
}

qboolean DLM_RecordFits (const dlmface_t *rec, int nummaps, int lightsize, char *reason, int reasonsize)
{
	const char	*fault = DLM_RecordFault (rec, nummaps, lightsize);

	if (!fault)
		return true;
	snprintf (reason, reasonsize, "%s", fault);
	return false;
}

// a point's position on one of a record's rows
static double DLM_RowAt (const float row[4], const vec3_t p)
{
	return (double)row[0] * p[0] + (double)row[1] * p[1] + (double)row[2] * p[2] + row[3];
}

qboolean DLM_PointFits (const dlmface_t *rec, const vec3_t p)
{
	double	s = DLM_RowAt (rec->rows[0], p), t = DLM_RowAt (rec->rows[1], p);

	return s >= -1 && s <= rec->width && t >= -1 && t <= rec->height;		// false for a NaN
}
