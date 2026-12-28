/*
 * bspx_test.c: Offline unit tests for BSPX directory lookup, LIGHTGRID_OCTREE
 * validation/build/trilinear sampling, and DECOUPLED_LM fine lightmap checks.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q_shared.h"
#include "qfiles.h"
#include "gl_bspx.h"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf (stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static void PutU16 (byte *p, unsigned v)
{
	p[0] = (byte)(v & 0xffu);
	p[1] = (byte)((v >> 8) & 0xffu);
}

static void PutU32 (byte *p, unsigned v)
{
	p[0] = (byte)(v & 0xffu);
	p[1] = (byte)((v >> 8) & 0xffu);
	p[2] = (byte)((v >> 16) & 0xffu);
	p[3] = (byte)((v >> 24) & 0xffu);
}

static void PutI32 (byte *p, int v)
{
	PutU32 (p, (unsigned)v);
}

static void PutF32 (byte *p, float v)
{
	unsigned u;
	memcpy (&u, &v, sizeof(u));
	PutU32 (p, u);
}

static void test_bspx_directory (void)
{
	byte		buf[1024];
	dheader_t	hdr;
	const byte	*data = NULL;
	int			len = 0, r;
	char		reason[BSPX_REASONLEN];
	int			at;

	memset (buf, 0, sizeof(buf));
	memset (&hdr, 0, sizeof(hdr));
	hdr.ident = IDBSPHEADER;
	hdr.version = BSPVERSION;
	/* Standard lump ends at unaligned offset 201 (needs 3 bytes of 4-byte padding -> 204) */
	hdr.lumps[LUMP_ENTITIES].fileofs = (int)sizeof(dheader_t);
	hdr.lumps[LUMP_ENTITIES].filelen = 201 - (int)sizeof(dheader_t);
	memcpy (buf, &hdr, sizeof(hdr));

	/* No BSPX directory */
	r = BSPX_FindLump (buf, 300, &hdr, LGRID_NAME, &data, &len, reason, sizeof(reason));
	CHECK (r == 0, "no BSPX directory returns 0");

	/* Valid BSPX directory at aligned offset 204 with 2 entries */
	at = 204;
	memcpy (buf + at, "BSPX", 4);
	PutI32 (buf + at + 4, 2);
	/* Entry 0: LIGHTGRID_OCTREE at offset 400, len 48 */
	memcpy (buf + at + 8, LGRID_NAME, strlen (LGRID_NAME));
	PutI32 (buf + at + 8 + 24, 400);
	PutI32 (buf + at + 8 + 28, 48);
	/* Entry 1: DECOUPLED_LM out of bounds (past filelen 500) */
	memcpy (buf + at + 8 + 32, DLM_NAME, strlen (DLM_NAME));
	PutI32 (buf + at + 8 + 32 + 24, 480);
	PutI32 (buf + at + 8 + 32 + 28, 40);
	buf[400] = 0x5a;

	r = BSPX_FindLump (buf, 500, &hdr, LGRID_NAME, &data, &len, reason, sizeof(reason));
	CHECK (r == 1 && data == buf + 400 && len == 48 && data[0] == 0x5a, "valid BSPX entry found with padding");

	r = BSPX_FindLump (buf, 500, &hdr, "MISSING_LUMP", &data, &len, reason, sizeof(reason));
	CHECK (r == 0, "absent BSPX entry returns 0");

	r = BSPX_FindLump (buf, 500, &hdr, DLM_NAME, &data, &len, reason, sizeof(reason));
	CHECK (r == -1 && reason[0] != 0, "out-of-bounds BSPX entry rejected");

	/* Damaged directory count */
	PutI32 (buf + at + 4, 9999);
	r = BSPX_FindLump (buf, 500, &hdr, LGRID_NAME, &data, &len, reason, sizeof(reason));
	CHECK (r == -1 && reason[0] != 0, "damaged BSPX count rejected");

	/* Count overflow helper */
	CHECK (BSPX_CountFits (1000, 16), "small count fits");
	CHECK (!BSPX_CountFits (0x40000000, 16), "overflow count rejected");
}

static void test_lightgrid_octree (void)
{
	/* Build a 2x2x2 grid with 1 node at division (1,1,1) and 8 one-point leaves verifying 4*x + 2*y + z child order */
	byte			lump[4096];
	int				at = 0, i;
	lgridfacts_t	facts;
	char			reason[BSPX_REASONLEN];
	long long		bytes;
	void			*mem;
	lightgrid_t		grid;
	lgridlight_t	sample;
	vec3_t			p;

	/* Header: dist=(32,32,32), size=(2,2,2), mins=(10,20,30), num_styles=1, root=node 0 */
	PutF32 (lump + at, 32.0f); at += 4;
	PutF32 (lump + at, 32.0f); at += 4;
	PutF32 (lump + at, 32.0f); at += 4;
	PutI32 (lump + at, 2); at += 4;
	PutI32 (lump + at, 2); at += 4;
	PutI32 (lump + at, 2); at += 4;
	PutF32 (lump + at, 10.0f); at += 4;
	PutF32 (lump + at, 20.0f); at += 4;
	PutF32 (lump + at, 30.0f); at += 4;
	lump[at++] = 1;
	PutU32 (lump + at, 0u); at += 4;		/* root = node 0 */

	/* 1 node: division (1,1,1), children 0..7 -> leaves 0..7 (leaf 7 occluded) */
	PutU32 (lump + at, 1u); at += 4;
	PutI32 (lump + at, 1); at += 4;
	PutI32 (lump + at, 1); at += 4;
	PutI32 (lump + at, 1); at += 4;
	for (i = 0; i < 8; i++)
	{
		unsigned child = (i == 7) ? LGRID_OCCLUDED : (LGRID_LEAF | (unsigned)i);
		PutU32 (lump + at, child); at += 4;
	}

	/* 7 leaves (indices 0..6, corresponding to bits (x<<2)|(y<<1)|z) */
	PutU32 (lump + at, 7u); at += 4;
	for (i = 0; i < 7; i++)
	{
		int gx = (i >> 2) & 1;
		int gy = (i >> 1) & 1;
		int gz = i & 1;

		PutI32 (lump + at, gx); at += 4;
		PutI32 (lump + at, gy); at += 4;
		PutI32 (lump + at, gz); at += 4;
		PutI32 (lump + at, 1); at += 4;
		PutI32 (lump + at, 1); at += 4;
		PutI32 (lump + at, 1); at += 4;

		/* Leaf 0 has 2 pairs (style 0 + style 255 skipped); leaf 1..6 have 1 pair (style 0) */
		if (i == 0)
		{
			lump[at++] = 2;
			lump[at++] = 0;   lump[at++] = 100; lump[at++] = 10; lump[at++] = 20;
			lump[at++] = 255; lump[at++] = 250; lump[at++] = 250; lump[at++] = 250;
		}
		else
		{
			lump[at++] = 1;
			lump[at++] = 0;
			lump[at++] = (byte)(gx ? 200 : 100);
			lump[at++] = (byte)(gy ? 120 : 10);
			lump[at++] = (byte)(gz ? 80 : 20);
		}
	}

	CHECK (LGrid_Check (lump, at, &facts, reason, sizeof(reason)), "valid octree lightgrid passes check");
	CHECK (facts.numnodes == 1 && facts.numleafs == 7 && facts.numpoints == 7, "lightgrid counts exact");

	bytes = LGrid_Bytes (&facts, at);
	CHECK (bytes > at, "LGrid_Bytes accounts for structures + data");
	mem = malloc ((size_t)bytes);
	CHECK (mem != NULL, "malloc lightgrid mem");
	CHECK (LGrid_Build (lump, at, &facts, mem, &grid), "valid octree builds cleanly");

	/* Sample exact corner (0,0,0) -> (10,20,30) */
	VectorSet (p, 10.0f, 20.0f, 30.0f);
	CHECK (LGrid_Sample (&grid, p, &sample) && sample.count == 1 && sample.style[0] == 0, "corner (0,0,0) sampled, style 255 skipped");
	CHECK (fabsf (sample.rgb[0][0] - 100.0f) < 1e-3f && fabsf (sample.rgb[0][1] - 10.0f) < 1e-3f && fabsf (sample.rgb[0][2] - 20.0f) < 1e-3f,
		"corner (0,0,0) RGB exact");

	/* Sample midpoint between (0,0,0) and (1,0,0) -> (26,20,30) */
	VectorSet (p, 26.0f, 20.0f, 30.0f);
	CHECK (LGrid_Sample (&grid, p, &sample) && sample.count == 1, "midpoint (0.5,0,0) sampled");
	CHECK (fabsf (sample.rgb[0][0] - 150.0f) < 1e-3f && fabsf (sample.rgb[0][1] - 10.0f) < 1e-3f, "midpoint RGB linearly interpolated");

	/* Sample exact corner (1,1,1) which is occluded -> returns false */
	VectorSet (p, 42.0f, 52.0f, 62.0f);
	CHECK (!LGrid_Sample (&grid, p, &sample), "occluded corner returns false");

	/* Sample near center: 7 valid corners contribute, occluded corner excluded and weights renormalized */
	VectorSet (p, 26.0f, 36.0f, 46.0f);
	CHECK (LGrid_Sample (&grid, p, &sample) && sample.count == 1, "center with 1 occluded corner renormalizes cleanly");
	CHECK (fabsf (sample.rgb[0][0] - (4.0f * 100.0f + 3.0f * 200.0f) / 7.0f) < 1e-2f, "renormalized red channel exact");

	/* Outside grid and NaN */
	VectorSet (p, -100.0f, 20.0f, 30.0f);
	CHECK (!LGrid_Sample (&grid, p, &sample), "outside grid returns false");
	p[0] = (float)NAN;
	CHECK (!LGrid_Sample (&grid, p, &sample), "NaN point returns false");

	/* Reject cyclic/non-tree octree (child 0 points back to root node 0) */
	PutU32 (lump + LGRID_HEADER_SIZE + 4 + 12, 0u);
	CHECK (LGrid_Check (lump, at, &facts, reason, sizeof(reason)), "cyclic node index passes syntactic check");
	CHECK (!LGrid_Build (lump, at, &facts, mem, &grid), "cyclic octree rejected by LGrid_Build");

	/* Reject truncated header and bad spacing */
	CHECK (!LGrid_Check (lump, 20, &facts, reason, sizeof(reason)), "truncated header rejected");
	PutF32 (lump, 0.0f);
	CHECK (!LGrid_Check (lump, at, &facts, reason, sizeof(reason)), "zero spacing rejected");

	free (mem);
}

static void test_decoupled_lm (void)
{
	byte		lump[DLM_RECORD_SIZE * 2];
	dlmface_t	rec;
	char		reason[BSPX_REASONLEN];
	vec3_t		p;

	memset (lump, 0, sizeof(lump));
	CHECK (DLM_Check (DLM_RECORD_SIZE * 2, 2, reason, sizeof(reason)), "exact DLM length passes");
	CHECK (!DLM_Check (DLM_RECORD_SIZE * 2 - 1, 2, reason, sizeof(reason)), "wrong DLM length rejected");

	/* Face 0: 32x16 luxels, offset 128, 4-unit luxels along X/Y */
	PutU16 (lump + 0, 32);
	PutU16 (lump + 2, 16);
	PutI32 (lump + 4, 128);
	PutF32 (lump + 8,  0.25f); PutF32 (lump + 12, 0.0f); PutF32 (lump + 16, 0.0f); PutF32 (lump + 20, 0.0f);
	PutF32 (lump + 24, 0.0f);  PutF32 (lump + 28, 0.25f); PutF32 (lump + 32, 0.0f); PutF32 (lump + 36, 0.0f);

	/* Face 1: DLM_NONE */
	PutI32 (lump + DLM_RECORD_SIZE + 4, DLM_NONE);

	DLM_Face (lump, 0, &rec);
	CHECK (rec.width == 32 && rec.height == 16 && rec.offset == 128 && fabsf (rec.rows[0][0] - 0.25f) < 1e-6f, "DLM_Face decoded");
	CHECK (DLM_RecordFits (&rec, 2, 128 + 2 * 32 * 16 * 3, reason, sizeof(reason)), "record fits exact lighting size");
	CHECK (!DLM_RecordFits (&rec, 2, 128 + 2 * 32 * 16 * 3 - 1, reason, sizeof(reason)), "record past lighting rejected");

	VectorSet (p, 64.0f, 32.0f, 0.0f);
	CHECK (DLM_PointFits (&rec, p), "vertex inside fine lightmap passes");
	VectorSet (p, 200.0f, 32.0f, 0.0f);
	CHECK (!DLM_PointFits (&rec, p), "vertex outside fine lightmap rejected");
	p[0] = (float)NAN;
	CHECK (!DLM_PointFits (&rec, p), "NaN vertex rejected");

	/* Zero direction row rejected */
	rec.rows[0][0] = 0.0f;
	CHECK (!DLM_RecordFits (&rec, 1, 100000, reason, sizeof(reason)), "zero-direction row rejected");

	/* Face 1 DLM_NONE */
	DLM_Face (lump, 1, &rec);
	CHECK (rec.offset == DLM_NONE, "DLM_NONE offset preserved");
}

int main (void)
{
	test_bspx_directory ();
	test_lightgrid_octree ();
	test_decoupled_lm ();
	printf ("bspx_test: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
