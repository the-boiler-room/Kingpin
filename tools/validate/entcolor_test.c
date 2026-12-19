/*
 * entcolor_test.c: Offline unit tests for KPX map entity "_color" parsing & matching.
 */
#include "kp_entcolor.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;
static int g_checks = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static int nearf (float a, float b)
{
	return fabsf (a - b) < 1e-3f;
}

static void test_parse (void)
{
	float rgb[3];

	CHECK(KP_EntColor_Parse ("1 0.2 0.4", rgb) == 1, "parse 0..1 floats");
	CHECK(nearf (rgb[0], 1.0f) && nearf (rgb[1], 0.2f) && nearf (rgb[2], 0.4f), "exact 0..1 values");

	CHECK(KP_EntColor_Parse (".12 .10 .08", rgb) == 1, "parse leading-dot floats");
	CHECK(nearf (rgb[0], 0.12f) && nearf (rgb[1], 0.10f) && nearf (rgb[2], 0.08f), "exact leading-dot values");

	CHECK(KP_EntColor_Parse ("0 0 0", rgb) == 1, "pure black is valid tint");
	CHECK(nearf (rgb[0], 0.0f) && nearf (rgb[1], 0.0f) && nearf (rgb[2], 0.0f), "exact black values");

	CHECK(KP_EntColor_Parse ("255 128 0", rgb) == 1, "parse 0..255 auto-normalize");
	CHECK(nearf (rgb[0], 1.0f) && nearf (rgb[1], 128.0f / 255.0f) && nearf (rgb[2], 0.0f), "normalized 0..255 values");

	CHECK(KP_EntColor_Parse ("300 0 64", rgb) == 1, "clamp >255 after normalize");
	CHECK(nearf (rgb[0], 1.0f) && nearf (rgb[1], 0.0f) && nearf (rgb[2], 64.0f / 255.0f), "clamped >255 values");

	CHECK(KP_EntColor_Parse ("-0.5 0.5 1.0", rgb) == 1, "clamp negative channel to 0");
	CHECK(nearf (rgb[0], 0.0f) && nearf (rgb[1], 0.5f) && nearf (rgb[2], 1.0f), "clamped negative values");

	CHECK(KP_EntColor_Parse ("1 1 1", rgb) == 0, "pure white 0..1 is no-op");
	CHECK(KP_EntColor_Parse ("255 255 255", rgb) == 0, "pure white 0..255 is no-op");
	CHECK(KP_EntColor_Parse ("1.0000 1.0000 1.0000", rgb) == 0, "pure white decimal is no-op");

	CHECK(KP_EntColor_Parse ("", rgb) == 0, "empty string rejected");
	CHECK(KP_EntColor_Parse (NULL, rgb) == 0, "NULL rejected");
	CHECK(KP_EntColor_Parse ("1 0.5", rgb) == 0, "two components rejected");
	CHECK(KP_EntColor_Parse ("red green blue", rgb) == 0, "non-numeric rejected");
}

static void test_lump_matching (void)
{
	static const char sample_lump[] =
		"{\n"
		"\"classname\" \"worldspawn\"\n"
		"\"_color\" \"0.1 0.2 0.3\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"dm_safebag\"\n"
		"\"origin\" \"100 200 32\"\n"
		"\"style\" \"1\"\n"
		"\"_color\" \"1 0.15 0.15\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"dm_safebag\"\n"
		"\"origin\" \"-100 -200 32\"\n"
		"\"style\" \"2\"\n"
		"\"_color\" \"255 215 0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"dm_cashspawn\"\n"
		"\"origin\" \"0 0 96\"\n"
		"\"type\" \"cashroll\"\n"
		"\"_color\" \"0.2 1.0 0.3\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"props2_chair_push\"\n"
		"\"origin\" \"300 400 64\"\n"
		"\"_color\" \"0.3 0.5 1.0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"misc_model\"\n"
		"\"origin\" \"500 500 80\"\n"
		"\"model\" \"models/custom/tree.md2\"\n"
		"\"_color\" \"0.4 0.9 0.4\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"func_wall\"\n"
		"\"model\" \"*1\"\n"
		"\"_color\" \"0.9 0.4 0.1\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"func_door_rotating\"\n"
		"\"model\" \"*2\"\n"
		"\"_color\" \"1 0 0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"trigger_multiple\"\n"
		"\"model\" \"*3\"\n"
		"\"_color\" \"0 1 0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"elements_snowcloud\"\n"
		"\"model\" \"*4\"\n"
		"\"_color\" \"0.5 0.8 1.0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light_sconce\"\n"
		"\"origin\" \"600 600 100\"\n"
		"\"light\" \"600\"\n"
		"\"_color\" \".05 .06 .07\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"target_speaker\"\n"
		"\"origin\" \"700 700 100\"\n"
		"\"_color\" \".12 .10 .10\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"lightflare\"\n"
		"\"origin\" \"800 800 120\"\n"
		"\"spawnflags\" \"2\"\n"
		"\"_color\" \"0.2 0.9 1.0\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light\"\n"
		"\"origin\" \"0.5 0.5 0.707\"\n"
		"\"spawnflags\" \"2\"\n"
		"\"dmg\" \"1\"\n"
		"\"_color\" \"1.0 0.7 0.3\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"light_fire_med\"\n"
		"\"origin\" \"900 100 40\"\n"
		"\"_color\" \"0.2 1.0 0.4\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"smoke_lg\"\n"
		"\"origin\" \"900 100 40\"\n"
		"\"_color\" \"0.6 0.2 0.9\"\n"
		"}\n"
		"{\n"
		"\"classname\" \"target_laser\"\n"
		"\"origin\" \"1000 0 50\"\n"
		"\"_color\" \"1.0 0.0 0.8\"\n"
		"}\n";

	kp_entcolor_table_t tbl;
	float rgb[3];
	const int chair_tag = 42;
	float org[3], oldorg[3];

	KP_EntColor_Init (&tbl);
	KP_EntColor_Load (&tbl, sample_lump, sizeof (sample_lump) - 1);

	/* 1. Safebags */
	org[0] = 100; org[1] = 200; org[2] = 32;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/pu_icon/money/money_lg.md2", NULL, 1, rgb) == 1,
		"team 1 safebag matches");
	CHECK(nearf (rgb[0], 1.0f) && nearf (rgb[1], 0.15f) && nearf (rgb[2], 0.15f), "team 1 safebag RGB");

	/* Player or dropped weapon sitting on safebag must NOT steal its tint */
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "players/male_thug/body.mdx", NULL, 1, rgb) == 0,
		"player on safebag excluded");
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/weapons/g_shotg/tris.md2", NULL, 1, rgb) == 0,
		"dropped weapon on safebag excluded");

	/* Team 2 safebag (255-scale color) */
	org[0] = -100; org[1] = -200; org[2] = 32;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/pu_icon/money/money_lg.md2", NULL, 1, rgb) == 1,
		"team 2 safebag matches");
	CHECK(nearf (rgb[0], 1.0f) && nearf (rgb[1], 215.0f / 255.0f) && nearf (rgb[2], 0.0f), "team 2 safebag gold RGB");

	/* 2. dm_cashspawn dropped cash */
	org[0] = 20; org[1] = -15; org[2] = 48;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/pu_icon/money/money_sm.md2", NULL, 1, rgb) == 1,
		"cashspawn dropped cash matches");
	CHECK(nearf (rgb[0], 0.2f) && nearf (rgb[1], 1.0f) && nearf (rgb[2], 0.3f), "cashspawn green RGB");
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/props/crate/tris.md2", NULL, 1, rgb) == 0,
		"non-cash model does not match cashspawn");

	/* 3. misc_model droptofloor + model_hint */
	org[0] = 500; org[1] = 500; org[2] = 32;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/custom/tree.md2", NULL, 1, rgb) == 1,
		"misc_model droptofloor matches with model_hint");
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/custom/rock.md2", NULL, 1, rgb) == 0,
		"misc_model model_hint rejects mismatched model");

	/* 4. Moving prop tracking across frames */
	org[0] = 300; org[1] = 400; org[2] = 64;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/props/chair.mdx", &chair_tag, 10, rgb) == 1,
		"chair matches at spawn");
	oldorg[0] = 300; oldorg[1] = 400; oldorg[2] = 64;
	org[0] = 310; org[1] = 405; org[2] = 64;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, oldorg, "models/props/chair.mdx", &chair_tag, 11, rgb) == 1,
		"chair keeps tint as it moves frame 11");
	oldorg[0] = 310; oldorg[1] = 405; oldorg[2] = 64;
	org[0] = 320; org[1] = 412; org[2] = 64;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, oldorg, "models/props/chair.mdx", &chair_tag, 12, rgb) == 1,
		"chair keeps tint well away from spawn");
	CHECK(nearf (rgb[0], 0.3f) && nearf (rgb[1], 0.5f) && nearf (rgb[2], 1.0f), "tracked chair RGB preserved");

	/* 5. Brush models */
	CHECK(KP_EntColor_MatchSubmodel (&tbl, 1, rgb) == 1 && nearf (rgb[0], 0.9f), "func_wall *1 matches");
	CHECK(KP_EntColor_MatchBrush (&tbl, "*2", rgb) == 1 && nearf (rgb[0], 1.0f) && nearf (rgb[1], 0.0f),
		"func_door_rotating *2 matches");
	CHECK(KP_EntColor_MatchSubmodel (&tbl, 3, rgb) == 0, "trigger_multiple *3 excluded from bmodels");
	CHECK(KP_EntColor_MatchSubmodel (&tbl, 4, rgb) == 0, "elements_snowcloud *4 excluded from bmodels");

	/* 6. Excluded light fixtures and logic entities */
	org[0] = 600; org[1] = 600; org[2] = 100;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/props/sconce/tris.md2", NULL, 1, rgb) == 0,
		"light_sconce excluded from point tinting");
	org[0] = 700; org[1] = 700; org[2] = 100;
	CHECK(KP_EntColor_MatchPoint (&tbl, org, org, "models/pu_icon/health/tris.md2", NULL, 1, rgb) == 0,
		"target_speaker excluded from point tinting");

	/* 7. Flares (point + sun) */
	org[0] = 800; org[1] = 800; org[2] = 120;
	CHECK(KP_EntColor_MatchFlare (&tbl, org, 0, rgb) == 1 && nearf (rgb[1], 0.9f) && nearf (rgb[2], 1.0f),
		"lightflare point matches");
	org[0] = 0.5f; org[1] = 0.5f; org[2] = 0.707f;
	CHECK(KP_EntColor_MatchFlare (&tbl, org, 1, rgb) == 1 && nearf (rgb[0], 1.0f) && nearf (rgb[1], 0.7f),
		"sun flare direction matches");

	/* 8. Fire vs Smoke emitters at same origin */
	org[0] = 900; org[1] = 100; org[2] = 40;
	CHECK(KP_EntColor_MatchEmitter (&tbl, org, 1, rgb) == 1 && nearf (rgb[1], 1.0f),
		"fire emitter matches green fire");
	CHECK(KP_EntColor_MatchEmitter (&tbl, org, 0, rgb) == 1 && nearf (rgb[2], 0.9f),
		"smoke emitter matches purple smoke");

	/* 9. Laser beam */
	org[0] = 1000; org[1] = 0; org[2] = 50;
	CHECK(KP_EntColor_MatchBeam (&tbl, org, rgb) == 1 && nearf (rgb[0], 1.0f) && nearf (rgb[2], 0.8f),
		"target_laser matches magenta");

	/* 10. Weather cloud bounds */
	{
		float wmin[3] = { -256, -256, 200 };
		float wmax[3] = { 256, 256, 256 };
		KP_EntColor_SetWeatherBounds (&tbl, 4, wmin, wmax);

		org[0] = 10; org[1] = -20; org[2] = 50;
		CHECK(KP_EntColor_MatchWeather (&tbl, org, rgb) == 1 && nearf (rgb[0], 0.5f) && nearf (rgb[2], 1.0f),
			"snow particle under cloud matches");
		org[0] = 500; org[1] = 0; org[2] = 50;
		CHECK(KP_EntColor_MatchWeather (&tbl, org, rgb) == 0, "particle outside cloud XY does not match");
		org[0] = 0; org[1] = 0; org[2] = 400;
		CHECK(KP_EntColor_MatchWeather (&tbl, org, rgb) == 0, "particle above cloud does not match");
	}

	/* 11. Reload clears old state cleanly */
	KP_EntColor_Load (&tbl, "{ \"classname\" \"worldspawn\" }\n", 0);
	CHECK(tbl.num_bmodels == 0 && tbl.num_points == 0 && tbl.num_flares == 0 && tbl.num_weather == 0,
		"reload clears all tables");

	KP_EntColor_Free (&tbl);
}

int main (void)
{
	test_parse ();
	test_lump_matching ();

	if (g_fails == 0)
	{
		printf ("entcolor_test: ALL PASSED (%d checks)\n", g_checks);
		return 0;
	}
	fprintf (stderr, "entcolor_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
	return 1;
}
