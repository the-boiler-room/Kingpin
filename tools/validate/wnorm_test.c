/*
 * wnorm_test.c: Offline unit tests for BSP world normal-map math, entity light
 * extraction, per-surface visibility light selection, and 32-light frame
 * palette packing (links gl_wnormcore.c directly; no OpenGL required).
 */
#include "gl_wnormcore.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf (stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
		fprintf (stderr, __VA_ARGS__); \
		fprintf (stderr, "\n"); \
		g_fails++; \
	} \
} while (0)

#define NEAR(a, b, eps) (fabsf ((a) - (b)) <= (eps))

static float vdot (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float vlen (const float a[3])
{
	return sqrtf (vdot (a, a));
}

static void vcross (const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static void check_orthonormal (const char *tag, const float n[3], const float t[3], const float b[3], float w)
{
	float c[3];

	CHECK (NEAR (vlen (n), 1.0f, 1e-4f), "%s: |N|=%g", tag, vlen (n));
	CHECK (NEAR (vlen (t), 1.0f, 1e-4f), "%s: |T|=%g", tag, vlen (t));
	CHECK (NEAR (vlen (b), 1.0f, 1e-4f), "%s: |B|=%g", tag, vlen (b));
	CHECK (fabsf (vdot (n, t)) < 1e-4f, "%s: N.T=%g", tag, vdot (n, t));
	CHECK (fabsf (vdot (n, b)) < 1e-4f, "%s: N.B=%g", tag, vdot (n, b));
	CHECK (fabsf (vdot (t, b)) < 1e-4f, "%s: T.B=%g", tag, vdot (t, b));
	CHECK (w == 1.0f || w == -1.0f, "%s: w=%g", tag, w);
	vcross (n, t, c);
	CHECK (NEAR (c[0] * w, b[0], 1e-4f) && NEAR (c[1] * w, b[1], 1e-4f) && NEAR (c[2] * w, b[2], 1e-4f),
		"%s: cross(N,T)*w != B", tag);
}

static void test_face_frame (void)
{
	float n[3], t[3], b[3], w;
	int ok;

	/* Floor facing +Z: vec0 = +X (right), vec1 = -Y (down in texture -> +Y is up in world) */
	{
		float pn[3] = { 0, 0, 1 }, v0[3] = { 1, 0, 0 }, v1[3] = { 0, -1, 0 };
		ok = WN_ComputeFaceFrame (pn, 0, v0, v1, n, t, b, &w);
		CHECK (ok == 1, "floor ok");
		check_orthonormal ("floor", n, t, b, w);
		CHECK (NEAR (n[2], 1.0f, 1e-4f), "floor N=+Z");
		CHECK (NEAR (t[0], 1.0f, 1e-4f), "floor T=+X");
		CHECK (NEAR (b[1], 1.0f, 1e-4f), "floor B=+Y (aligned with -vec1)");
		CHECK (w == 1.0f, "floor right-handed w=+1");
	}

	/* Floor with plane_back = 1 (ceiling facing -Z) */
	{
		float pn[3] = { 0, 0, 1 }, v0[3] = { 1, 0, 0 }, v1[3] = { 0, -1, 0 };
		ok = WN_ComputeFaceFrame (pn, 1, v0, v1, n, t, b, &w);
		CHECK (ok == 1, "ceiling ok");
		check_orthonormal ("ceiling", n, t, b, w);
		CHECK (NEAR (n[2], -1.0f, 1e-4f), "ceiling N=-Z");
		CHECK (NEAR (t[0], 1.0f, 1e-4f), "ceiling T=+X");
		CHECK (NEAR (b[1], 1.0f, 1e-4f), "ceiling B=+Y (aligned with -vec1)");
		CHECK (w == -1.0f, "ceiling flipped handedness w=-1");
	}

	/* Wall facing +X: s runs along +Y, t runs downward along -Z -> +Y_tex = +Z world */
	{
		float pn[3] = { 1, 0, 0 }, v0[3] = { 0, 1, 0 }, v1[3] = { 0, 0, -1 };
		ok = WN_ComputeFaceFrame (pn, 0, v0, v1, n, t, b, &w);
		CHECK (ok == 1, "wall+X ok");
		check_orthonormal ("wall+X", n, t, b, w);
		CHECK (NEAR (t[1], 1.0f, 1e-4f), "wall+X T=+Y");
		CHECK (NEAR (b[2], 1.0f, 1e-4f), "wall+X B=+Z (+Y up)");
		CHECK (w == 1.0f, "wall+X w=+1");
	}

	/* Mirrored wall (negative S scale): vec0 = -Y, vec1 = -Z */
	{
		float pn[3] = { 1, 0, 0 }, v0[3] = { 0, -1, 0 }, v1[3] = { 0, 0, -1 };
		ok = WN_ComputeFaceFrame (pn, 0, v0, v1, n, t, b, &w);
		CHECK (ok == 1, "mirrored wall ok");
		check_orthonormal ("mirrored wall", n, t, b, w);
		CHECK (NEAR (t[1], -1.0f, 1e-4f), "mirrored T=-Y");
		CHECK (NEAR (b[2], 1.0f, 1e-4f), "mirrored B=+Z");
		CHECK (w == -1.0f, "mirrored wall w=-1");
	}

	/* 45-degree slope with Valve-220 rotated UVs */
	{
		float invs2 = 0.70710678f;
		float pn[3] = { invs2, 0, invs2 };
		float v0[3] = { -0.5f, 0.70710678f, 0.5f };
		float v1[3] = { 0.5f, 0.70710678f, -0.5f };
		ok = WN_ComputeFaceFrame (pn, 0, v0, v1, n, t, b, &w);
		CHECK (ok == 1, "slope rotated UV ok");
		check_orthonormal ("slope", n, t, b, w);
		CHECK (vdot (t, v0) > 0.5f, "slope T aligns with +v0");
		CHECK (vdot (b, v1) < -0.5f, "slope B aligns with -v1");
	}

	/* Degenerate UVs parallel to plane normal -> fallback basis, ok == 0 */
	{
		float pn[3] = { 0, 0, 1 }, v0[3] = { 0, 0, 1 }, v1[3] = { 0, 0, -1 };
		ok = WN_ComputeFaceFrame (pn, 0, v0, v1, n, t, b, &w);
		CHECK (ok == 0, "degenerate UV returns 0");
		check_orthonormal ("degenerate", n, t, b, w);
	}
}

static void test_mangle (void)
{
	float d[3];

	WN_MangleToDir (0.0f, -90.0f, d);
	CHECK (NEAR (d[0], 0.0f, 1e-5f) && NEAR (d[1], 0.0f, 1e-5f) && NEAR (d[2], -1.0f, 1e-5f),
		"mangle(0,-90) -> (0,0,-1), got (%g,%g,%g)", d[0], d[1], d[2]);

	WN_MangleToDir (90.0f, 0.0f, d);
	CHECK (NEAR (d[0], 0.0f, 1e-5f) && NEAR (d[1], 1.0f, 1e-5f) && NEAR (d[2], 0.0f, 1e-5f),
		"mangle(90,0) -> (0,1,0), got (%g,%g,%g)", d[0], d[1], d[2]);

	WN_MangleToDir (0.0f, 0.0f, d);
	CHECK (NEAR (d[0], 1.0f, 1e-5f) && NEAR (d[1], 0.0f, 1e-5f) && NEAR (d[2], 0.0f, 1e-5f),
		"mangle(0,0) -> (1,0,0), got (%g,%g,%g)", d[0], d[1], d[2]);

	WN_MangleToDir (45.0f, -45.0f, d);
	CHECK (NEAR (vlen (d), 1.0f, 1e-5f) && NEAR (d[0], 0.5f, 1e-4f) && NEAR (d[1], 0.5f, 1e-4f) && NEAR (d[2], -0.70710678f, 1e-4f),
		"mangle(45,-45) -> (0.5,0.5,-0.707), got (%g,%g,%g)", d[0], d[1], d[2]);
}

static void test_entity_parser (void)
{
	const char *ents =
		"{\n"
		"\"classname\" \"worldspawn\"\n"
		"\"_sunlight\" \"220\"\n"
		"\"_sunlight_mangle\" \"30 -60 0\"\n"
		"\"_sunlight_color\" \"255 230 180\"\n"
		"\"_sun2\" \"80\"\n"
		"\"_sun2_mangle\" \"210 -45 0\"\n"
		"\"_sun2_color\" \"0.5 0.7 1.0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"info_player_start\"\n"
		"\"origin\" \"0 0 24\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light\"\n"
		"\"origin\" \"100 200 300\"\n"
		"\"light\" \"400\"\n"
		"\"_color\" \"1 0.5 0.25\"\n"
		"\"style\" \"5\"\n"
		"\"wait\" \"0.5\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light_mine1\"\n"
		"\"origin\" \"0 0 128\"\n"
		"\"_light\" \"255 128 0 300\"\n"
		"\"target\" \"spot1\"\n"
		"\"_cone\" \"35\"\n"
		"\"_softangle\" \"20\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"info_null\"\n"
		"\"targetname\" \"spot1\"\n"
		"\"origin\" \"0 0 0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light\"\n"
		"\"origin\" \"10 20 30\"\n"
		"\"light\" \"150\"\n"
		"\"_sun\" \"1\"\n"
		"\"mangle\" \"0 -90 0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light_fluoro\"\n"
		"\"origin\" \"-50 0 64\"\n"
		"\"light\" \"250\"\n"
		"\"mangle\" \"90 0 0\"\n"
		"\"angle\" \"30\"\n"
		"}\n";
	wn_light_t lights[32];
	int n = WN_ParseEntityLights (ents, strlen (ents), lights, 32);
	int i, n_dir = 0, n_point = 0, n_spot = 0;

	CHECK (n == 6, "parsed 6 lights (2 worldspawn suns + 1 point + 2 spots + 1 _sun entity), got %d", n);
	for (i = 0; i < n; i++)
	{
		if (lights[i].kind == WN_LIGHT_DIR) n_dir++;
		else if (lights[i].kind == WN_LIGHT_POINT) n_point++;
		else if (lights[i].kind == WN_LIGHT_SPOT) n_spot++;
	}
	CHECK (n_dir == 3 && n_point == 1 && n_spot == 2,
		"light kinds dir=%d point=%d spot=%d", n_dir, n_point, n_spot);

	/* First worldspawn sun: color normalized from 0..255 */
	CHECK (lights[0].kind == WN_LIGHT_DIR && lights[0].rad[0] > lights[0].rad[1] && lights[0].rad[1] > lights[0].rad[2],
		"sun0 warm color normalized");
	/* Second worldspawn sun: 0..1 cool blue */
	CHECK (lights[1].kind == WN_LIGHT_DIR && lights[1].rad[2] > lights[1].rad[0],
		"sun2 cool color preserved");

	/* Point light: pos, style=5, warm red > green > blue */
	CHECK (lights[2].kind == WN_LIGHT_POINT && NEAR (lights[2].pos[0], 100.0f, 0.1f)
		&& lights[2].style == 5 && lights[2].rad[0] > lights[2].rad[1] && lights[2].rad[1] > lights[2].rad[2],
		"point light parsed");

	/* Target spotlight: (0,0,128) -> (0,0,0) shines straight down (0,0,-1) */
	CHECK (lights[3].kind == WN_LIGHT_SPOT && NEAR (lights[3].dir[2], -1.0f, 1e-4f)
		&& lights[3].spot_scale > 0.0f,
		"target spotlight aims (0,0,-1), got (%g,%g,%g)", lights[3].dir[0], lights[3].dir[1], lights[3].dir[2]);

	/* _sun 1 entity light -> directional straight down */
	CHECK (lights[4].kind == WN_LIGHT_DIR && NEAR (lights[4].dir[2], -1.0f, 1e-4f),
		"_sun entity parsed as WN_LIGHT_DIR");

	/* Mangle spotlight: yaw=90 pitch=0 -> (0,1,0) */
	CHECK (lights[5].kind == WN_LIGHT_SPOT && NEAR (lights[5].dir[1], 1.0f, 1e-4f),
		"mangle spotlight aims (0,1,0)");
}

typedef struct
{
	float	wall_x;			/* occluding wall plane at x = wall_x */
	int		allow_sky;
} mock_vis_t;

static int mock_ray_vis (void *ctx, const float p0[3], const float p1[3], float sunk_tol)
{
	const mock_vis_t *m = (const mock_vis_t *)ctx;
	float dx = p1[0] - p0[0];

	(void)sunk_tol;
	/* Blocked if segment crosses x = wall_x */
	if ((p0[0] < m->wall_x && p1[0] > m->wall_x) || (p0[0] > m->wall_x && p1[0] < m->wall_x))
	{
		/* Allow if light is within sunk_tol behind the wall */
		if (fabsf (p1[0] - m->wall_x) <= sunk_tol && fabsf (dx) > 1e-3f)
			return 1;
		return 0;
	}
	return 1;
}

static int mock_sky_vis (void *ctx, const float p0[3], const float to_sky_dir[3])
{
	const mock_vis_t *m = (const mock_vis_t *)ctx;
	(void)p0;
	(void)to_sky_dir;
	return m->allow_sky;
}

static void test_surface_light_selection (void)
{
	wn_light_t lights[6];
	float center[3] = { 0, 0, 0 };
	float normal[3] = { 0, 0, 1 };
	float verts[12] = { -16, -16, 0,  16, -16, 0,  16, 16, 0,  -16, 16, 0 };
	short out[WN_SURF_LIGHTS];
	mock_vis_t vis;
	int picked;

	memset (lights, 0, sizeof (lights));

	/* 0: Strong point light behind an occluding wall (x = 120, wall at x = 60) -> blocked */
	lights[0].kind = WN_LIGHT_POINT;
	lights[0].pos[0] = 120; lights[0].pos[1] = 0; lights[0].pos[2] = 64;
	lights[0].rad[0] = lights[0].rad[1] = lights[0].rad[2] = 50000.0f;
	lights[0].range = 1000.0f;

	/* 1: Visible medium point light overhead (x = 0, y = 0, z = 64) -> visible */
	lights[1].kind = WN_LIGHT_POINT;
	lights[1].pos[0] = 0; lights[1].pos[1] = 0; lights[1].pos[2] = 64;
	lights[1].rad[0] = lights[1].rad[1] = lights[1].rad[2] = 8000.0f;
	lights[1].range = 512.0f;

	/* 2: Back-facing light underneath floor (z = -32) -> culled */
	lights[2].kind = WN_LIGHT_POINT;
	lights[2].pos[0] = 0; lights[2].pos[1] = 0; lights[2].pos[2] = -32;
	lights[2].rad[0] = lights[2].rad[1] = lights[2].rad[2] = 90000.0f;
	lights[2].range = 1000.0f;

	/* 3: Directional sun shining downward (0, 0, -1) -> blocked indoors, visible outdoors */
	lights[3].kind = WN_LIGHT_DIR;
	lights[3].dir[0] = 0; lights[3].dir[1] = 0; lights[3].dir[2] = -1;
	lights[3].rad[0] = lights[3].rad[1] = lights[3].rad[2] = 2.0f;

	/* 4: Spotlight aimed AWAY (+X) -> culled by cone */
	lights[4].kind = WN_LIGHT_SPOT;
	lights[4].pos[0] = 0; lights[4].pos[1] = 0; lights[4].pos[2] = 64;
	lights[4].dir[0] = 1; lights[4].dir[1] = 0; lights[4].dir[2] = 0;
	lights[4].rad[0] = lights[4].rad[1] = lights[4].rad[2] = 60000.0f;
	lights[4].range = 512.0f;
	lights[4].spot_scale = 1.0f / (0.95f - 0.85f);
	lights[4].spot_offset = -0.85f * lights[4].spot_scale;

	/* 5: Visible spotlight aimed STRAIGHT DOWN onto floor -> stronger than light 1 */
	lights[5].kind = WN_LIGHT_SPOT;
	lights[5].pos[0] = 0; lights[5].pos[1] = 0; lights[5].pos[2] = 64;
	lights[5].dir[0] = 0; lights[5].dir[1] = 0; lights[5].dir[2] = -1;
	lights[5].rad[0] = lights[5].rad[1] = lights[5].rad[2] = 20000.0f;
	lights[5].range = 512.0f;
	lights[5].spot_scale = 1.0f / (0.95f - 0.85f);
	lights[5].spot_offset = -0.85f * lights[5].spot_scale;

	/* Indoors (sky blocked): should pick 5 (spot), then 1 (point), then -1, -1 */
	vis.wall_x = 60.0f;
	vis.allow_sky = 0;
	picked = WN_SelectSurfaceLights (center, normal, verts, 4, 3, lights, 6,
		mock_ray_vis, mock_sky_vis, &vis, WN_SURF_LIGHTS, out);
	CHECK (picked == 2 && out[0] == 5 && out[1] == 1 && out[2] == -1 && out[3] == -1,
		"indoors selection expected [5,1,-1,-1], got n=%d [%d,%d,%d,%d]",
		picked, out[0], out[1], out[2], out[3]);

	/* Outdoors (sky open): should include sun (3) too */
	vis.allow_sky = 1;
	picked = WN_SelectSurfaceLights (center, normal, verts, 4, 3, lights, 6,
		mock_ray_vis, mock_sky_vis, &vis, WN_SURF_LIGHTS, out);
	CHECK (picked == 3 && (out[0] == 3 || out[1] == 3 || out[2] == 3) && out[3] == -1,
		"outdoors selection includes sun 3, got n=%d [%d,%d,%d,%d]",
		picked, out[0], out[1], out[2], out[3]);
}

static void test_frame_palette (void)
{
	/* 65 unique lights across visible surfaces: lights 0..47 used multiple times, 48..64 used once */
	short surf_data[160][WN_SURF_LIGHTS];
	const short *ptrs[160];
	unsigned int weights[160];
	int palette[WN_FRAME_LIGHTS];
	signed char map_to_slot[80];
	int n_surfs = 0, i, s, count;

	/* 96 surfaces referencing lights 0..47 heavily (2..3 times each) */
	for (i = 0; i < WN_FRAME_LIGHTS; i++)
	{
		surf_data[n_surfs][0] = (short)i;
		surf_data[n_surfs][1] = (short)((i + 1) % WN_FRAME_LIGHTS);
		surf_data[n_surfs][2] = -1;
		surf_data[n_surfs][3] = -1;
		ptrs[n_surfs] = surf_data[n_surfs];
		weights[n_surfs] = 1u;
		n_surfs++;

		surf_data[n_surfs][0] = (short)i;
		surf_data[n_surfs][1] = -1;
		surf_data[n_surfs][2] = -1;
		surf_data[n_surfs][3] = -1;
		ptrs[n_surfs] = surf_data[n_surfs];
		weights[n_surfs] = 1u;
		n_surfs++;
	}
	/* 17 surfaces referencing lights 48..64 once each */
	for (i = WN_FRAME_LIGHTS; i < 65; i++)
	{
		surf_data[n_surfs][0] = (short)i;
		surf_data[n_surfs][1] = -1;
		surf_data[n_surfs][2] = -1;
		surf_data[n_surfs][3] = -1;
		ptrs[n_surfs] = surf_data[n_surfs];
		weights[n_surfs] = 1u;
		n_surfs++;
	}

	count = WN_BuildFrameLightPalette (ptrs, NULL, n_surfs, WN_SURF_LIGHTS, 80,
		palette, WN_FRAME_LIGHTS, map_to_slot);
	CHECK (count == WN_FRAME_LIGHTS, "palette filled to %d, got %d", WN_FRAME_LIGHTS, count);

	for (s = 0; s < count; s++)
	{
		int id = palette[s];
		CHECK (id >= 0 && id < WN_FRAME_LIGHTS, "palette slot %d picked high-frequency light %d (< %d)", s, id, WN_FRAME_LIGHTS);
		CHECK (map_to_slot[id] == (signed char)s, "map_to_slot[%d] == %d (got %d)", id, s, map_to_slot[id]);
	}
	for (i = WN_FRAME_LIGHTS; i < 80; i++)
		CHECK (map_to_slot[i] == -1, "evicted/unused light %d mapped to -1 (got %d)", i, map_to_slot[i]);

	/* Proximity weight test: give light 60's single nearby surface weight=64 -> must win slot 0! */
	weights[WN_FRAME_LIGHTS * 2 + (60 - WN_FRAME_LIGHTS)] = 64u;
	count = WN_BuildFrameLightPalette (ptrs, weights, n_surfs, WN_SURF_LIGHTS, 80,
		palette, WN_FRAME_LIGHTS, map_to_slot);
	CHECK (count == WN_FRAME_LIGHTS && palette[0] == 60 && map_to_slot[60] == 0,
		"high-weight nearby light 60 wins palette slot 0 (got palette[0]=%d slot=%d)", palette[0], map_to_slot[60]);

	/* Empty visible set */
	count = WN_BuildFrameLightPalette (NULL, NULL, 0, WN_SURF_LIGHTS, 80, palette, WN_FRAME_LIGHTS, map_to_slot);
	CHECK (count == 0 && map_to_slot[0] == -1, "empty visible set returns 0");
}

static void test_real_bsp_optional (void)
{
	/* Optional smoke check on dm_rama.bsp if installed locally */
	const char *path = "C:\\Games\\kingpin2\\main\\maps\\dm_rama.bsp";
	FILE *f = fopen (path, "rb");
	unsigned char hdr[16];
	int ident, ver, ent_ofs, ent_len;
	char *ent_buf;
	wn_light_t *lights;
	int n, i;

	if (!f)
		return;
	if (fread (hdr, 1, 16, f) != 16)
	{
		fclose (f);
		return;
	}
	memcpy (&ident, hdr + 0, 4);
	memcpy (&ver, hdr + 4, 4);
	memcpy (&ent_ofs, hdr + 8, 4);
	memcpy (&ent_len, hdr + 12, 4);
	if (ver != 38 || ent_len <= 0 || ent_len > 8 * 1024 * 1024)
	{
		fclose (f);
		return;
	}
	ent_buf = (char *)malloc ((size_t)ent_len + 1);
	lights = (wn_light_t *)calloc (WN_MAX_MAP_LIGHTS, sizeof (wn_light_t));
	if (!ent_buf || !lights)
	{
		free (ent_buf);
		free (lights);
		fclose (f);
		return;
	}
	fseek (f, ent_ofs, SEEK_SET);
	if ((int)fread (ent_buf, 1, (size_t)ent_len, f) == ent_len)
	{
		ent_buf[ent_len] = 0;
		n = WN_ParseEntityLights (ent_buf, (size_t)ent_len, lights, WN_MAX_MAP_LIGHTS);
		CHECK (n > 0, "dm_rama.bsp parsed %d entity lights", n);
		for (i = 0; i < n; i++)
		{
			CHECK (lights[i].kind >= WN_LIGHT_POINT && lights[i].kind <= WN_LIGHT_DIR,
				"dm_rama light %d valid kind %d", i, lights[i].kind);
			CHECK (lights[i].rad[0] >= 0.0f && lights[i].rad[1] >= 0.0f && lights[i].rad[2] >= 0.0f,
				"dm_rama light %d non-negative radiance", i);
			CHECK (lights[i].style >= 0 && lights[i].style < 256,
				"dm_rama light %d style %d in range", i, lights[i].style);
		}
		printf ("  dm_rama.bsp real-map check: %d entity lights parsed cleanly\n", n);
	}
	free (ent_buf);
	free (lights);
	fclose (f);
}

int main (void)
{
	test_face_frame ();
	test_mangle ();
	test_entity_parser ();
	test_surface_light_selection ();
	test_frame_palette ();
	test_real_bsp_optional ();

	printf ("wnorm_test: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails ? 1 : 0;
}
