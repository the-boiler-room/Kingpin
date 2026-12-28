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
// gl_bspx.h: the BSPX lighting lumps a map compiler writes after the standard BSP lumps (IBSP or QBSP), checked and
// decoded from the lump's bytes alone. No GL, no host calls, no allocation (memory comes from the caller), no prints: a
// function that finds a lump not sound returns false with the reason, and the caller ignores the lump. Every field is
// little-endian and read byte by byte. Needs q_shared.h and qfiles.h first.
#ifndef GL_BSPX_H
#define GL_BSPX_H

#define BSPX_REASONLEN			256			// room for a reason, with its zero
#define BSPX_NAMELEN			24			// BSPX directory entry name length (fixed 24 bytes, zero-padded)
#define BSPX_ENTRY_SIZE			32			// 24-byte name + int32 fileofs + int32 filelen

// ---- BSPX directory lookup (IBSP and QBSP) ----
// Finds the first entry named `name` (at most BSPX_NAMELEN chars, zero-padded) in the BSPX directory after the standard
// lumps of `header` (already in native byte order):
//   1  with *data and *length set to the lump bytes inside `bsp`
//   0  when the file has no BSPX directory or no such entry
//  -1  when the BSPX directory is damaged or the entry does not lie in `bsp` (`reason` explains why)
int			BSPX_FindLump (const byte *bsp, int bsplen, const dheader_t *header, const char *name,
				const byte **data, int *length, char *reason, int reasonsize);

// whether count * itemsize fits in a signed 32-bit int
qboolean	BSPX_CountFits (int count, int itemsize);

// ---- LIGHTGRID_OCTREE: the map's light at the points of a 3D grid ----
// The header: float dist[3], int32 size[3], float mins[3], uint8 num_styles (not read), uint32 root. Then uint32 num_nodes
// and the nodes (int32 division[3], uint32 children[8]); then uint32 num_leafs and the leaves (int32 mins[3], int32
// size[3], then size[0] * size[1] * size[2] points, x fastest, then y, then z). A point is a count byte:
// LGRID_POINT_OCCLUDED, or 0 to LGRID_PAIRS pairs of (style, r, g, b) after it. A child, and the root, is LGRID_OCCLUDED
// (tested first), or LGRID_LEAF and a leaf's index, or a node's index.
#define LGRID_NAME				"LIGHTGRID_OCTREE"
#define LGRID_HEADER_SIZE		41
#define LGRID_NODE_SIZE			44
#define LGRID_LEAF_SIZE			24			// before its points
#define LGRID_OCCLUDED			0x40000000u
#define LGRID_LEAF				0x80000000u
#define LGRID_POINT_OCCLUDED	0xff
#define LGRID_PAIRS				4			// the most pairs a point holds
#define LGRID_CORNERS			8			// the grid points a lookup interpolates between

// what LGrid_Check counted, which LGrid_Bytes sizes the grid from
typedef struct
{
	int			numnodes, numleafs, numpoints;
} lgridfacts_t;

typedef struct
{
	int			division[3];
	unsigned	children[8];			// as the lump has them
} lgridnode_t;

typedef struct
{
	int			mins[3], size[3];		// in grid points
	int			firstpoint;				// its first point in lightgrid_t.points
} lgridleaf_t;

// a checked grid, laid out by LGrid_Build in the block it was given
typedef struct lightgrid_s
{
	float		dist[3], mins[3];		// grid point (x, y, z) is at mins + (x, y, z) * dist
	int			size[3];
	unsigned	root;
	int			numnodes, numleafs, numpoints;
	lgridnode_t	*nodes;
	lgridleaf_t	*leafs;
	int			*points;				// each point's offset in data
	byte		*data;					// the lump's bytes: a point is its count byte and the pairs after it
} lightgrid_t;

// the grid's light at a point: each light style's colour (0 to 255, the scale of lightmap bytes), interpolated over the
// grid points around it that hold samples
typedef struct
{
	int			count;
	byte		style[LGRID_CORNERS * LGRID_PAIRS];
	float		rgb[LGRID_CORNERS * LGRID_PAIRS][3];
} lgridlight_t;

// Whether the length bytes of a lump are a sound grid: the header inside it, dist finite and above 0, mins finite, size
// at least 1 on each axis; every count checked against the bytes left before it is used; every leaf at least 1 on each
// axis and inside the grid, its points inside the lump, no count byte between LGRID_PAIRS and LGRID_POINT_OCCLUDED;
// every child and the root an occluded block, a leaf below num_leafs or a node below num_nodes. Bytes after the last
// leaf are allowed. The counts go into *facts.
qboolean	LGrid_Check (const byte *lump, int length, lgridfacts_t *facts, char *reason, int reasonsize);
qboolean	LGrid_IsTreeRaw (const byte *lump, const lgridfacts_t *facts);

// the bytes of the one block LGrid_Build lays out a grid of these facts and this lump length in
long long	LGrid_Bytes (const lgridfacts_t *facts, int length);

// The grid of a lump LGrid_Check passed, laid out in mem (LGrid_Bytes bytes) and described by *out. False, its one
// refusal, when the octree is not a tree: among all the lump's nodes, one that is the child of two nodes (or twice the
// child of one), or a root node that is a child. A walk from the root of a grid it passed ends without a cap.
qboolean	LGrid_Build (const byte *lump, int length, const lgridfacts_t *facts, void *mem, lightgrid_t *out);

// The grid's light at p into *out: the eight grid points around p, each weighted by its nearness on the three axes,
// leaving out those outside the grid, occluded, or in no leaf that holds them, and pairs of style 255; the weights of
// the rest are scaled to sum to 1. False when none is left or their weights sum below 1e-6 (then *out is not set).
qboolean	LGrid_Sample (const lightgrid_t *grid, const vec3_t p, lgridlight_t *out);

// ---- DECOUPLED_LM: a second, finer lightmap for each face ----
// One record of DLM_RECORD_SIZE bytes for each face, in face order: uint16 width, uint16 height (luxels), int32 offset
// into the lighting lump (DLM_NONE: no fine lightmap), float rows[2][4]. A world point p is at lightmap position
// (rows[0] . (p, 1), rows[1] . (p, 1)), and luxel (i, j) is lit at (i, j). At offset, for each of the face's light
// styles in the order of its 16-unit lightmap, width * height RGB luxels, row by row.
#define DLM_NAME				"DECOUPLED_LM"
#define DLM_RECORD_SIZE			40
#define DLM_NONE				(-1)

typedef struct
{
	int			width, height;
	int			offset;
	float		rows[2][4];
} dlmface_t;

// whether a lump of length bytes holds one record for each of numfaces faces
qboolean	DLM_Check (int length, int numfaces, char *reason, int reasonsize);

// record i of a lump DLM_Check passed (0 <= i < numfaces)
void		DLM_Face (const byte *lump, int i, dlmface_t *out);

// Whether a record whose offset is not DLM_NONE fits: width and height at least 1, the eight numbers finite, neither
// row's direction zero, and nummaps lightmaps of width * height luxels inside the lighting's lightsize bytes from
// offset (the products checked so they cannot overflow). Whether a lightmap page holds it is the caller's question.
qboolean	DLM_RecordFits (const dlmface_t *rec, int nummaps, int lightsize, char *reason, int reasonsize);

// whether the point p of the face lies on the record's lightmap: its position within [-1, width] x [-1, height]
qboolean	DLM_PointFits (const dlmface_t *rec, const vec3_t p);

#endif
