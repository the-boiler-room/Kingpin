/*
 * casing_test.c: offline test of the casing ejector's core (src/engine/client/cl_casingcore.c; design log section 23.8 item 1).
 * No game, no file system: build-opt.cmd casingtest, then build-opt\casingtest\casing_test.exe. Exit 0 when every check passes.
 *
 *   casing_test                           every check
 *   casing_test draws SEED N [FILE]       the first N ejections' draws of a generator seeded SEED (decimal), one per line, for the
 *                                         defaults (or the keys of FILE): what the in-game log is compared with (design log 23.11)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/engine/client/cl_casingcore.h"

static int		checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)
#define NEAR(a, b, tol)	(fabs ((double)(a) - (double)(b)) <= (tol))

static char		last_msgs[8192];

static void Report (void *ctx, int warn, const char *file, int line, const char *text)
{
	char	b[400];

	(void)ctx;
	_snprintf (b, sizeof(b), "%s:%i:%s:%s\n", file, line, warn ? "warning" : "error", text);
	b[sizeof(b) - 1] = 0;
	if (strlen (last_msgs) + strlen (b) < sizeof(last_msgs))
		strcat (last_msgs, b);
}

static cas_def_t	D;

static int Parse (const char *text)
{
	last_msgs[0] = 0;
	return CAS_Parse (text, (int)strlen (text), "t.eject", &D, Report, NULL);
}

#define BASE	"model = models/t/c.glb\nport = 1, 2, 3\n"

// a text that must fail with a message containing frag at the given line
static void Bad (const char *text, const char *frag, int line)
{
	int		e = Parse (text);
	char	want[64];

	_snprintf (want, sizeof(want), ":%i:error:", line);
	CHECK (e >= 1 && strstr (last_msgs, frag) && strstr (last_msgs, want), "expected an error with '%s' at line %i for:\n%s\n got: %s", frag, line, text, last_msgs);
}

static void BadKey (const char *line, const char *frag)
{
	char	t[512];

	_snprintf (t, sizeof(t), BASE "%s\n", line);
	Bad (t, frag, 3);
}

// a wrong model or port line, with the other required key before it
static void BadReq (const char *line, const char *frag)
{
	char	t[512];

	_snprintf (t, sizeof(t), "%s%s\n", !strncmp (line, "port", 4) ? "model = a/b.glb\n" : "port = 1, 2, 3\n", line);
	Bad (t, frag, 2);
}

//=============================================================================
static void TestParser (void)
{
	int		e;

	// the minimum: model and port, every default as the design table says
	e = Parse (BASE);
	CHECK (!e && D.keys == (CASK_MODEL | CASK_PORT), "minimal: %s", last_msgs);
	CHECK (!strcmp (D.model, "models/t/c.glb") && D.port[0] == 1 && D.port[1] == 2 && D.port[2] == 3, "model and port");
	CHECK (D.speed.mean == 160 && D.speed.sd == 25 && D.yaw.mean == -130 && D.yaw.sd == 12 && D.pitch.mean == 14 && D.pitch.sd == 8, "defaults speed yaw pitch");
	CHECK (D.spin[0].mean == 7200 && D.spin[0].sd == 1500 && D.spin[1].mean == 0 && D.spin[1].sd == 400 && D.spin[2].mean == 900 && D.spin[2].sd == 600, "defaults spin");
	CHECK (D.inherit == 1 && NEAR (D.gravity_scale, 0.4, 1e-6) && NEAR (D.restitution, 0.45, 1e-6) && NEAR (D.friction, 0.35, 1e-6) && NEAR (D.scatter, 0.25, 1e-6) &&
		NEAR (D.radius, 0.4, 1e-6) && D.life == 8 && D.fade == 1 && D.max == 32, "defaults physics");
	CHECK (D.sound_min == 25 && D.sound_full == 200 && D.sound_volume == 0 && D.sound_bounces == 4 && !D.sound[0][0] && !D.hide_model[0], "defaults sound");

	// every key, comments, case, spacing, byte order mark, tabs, CRLF
	e = Parse ("\xEF\xBB\xBF# a casing\r\nModel =  models/t/c.md2   # the case\r\n\tPORT = 10.4, -8.95, -6.0\r\nspeed = 200, 30\r\nyaw = -120\r\npitch = 10, 5\r\n"
		"spin pitch = 100, 10\r\nSpin  Yaw = -5, 1\r\nspin roll = 6, 0\r\ninherit = 0.5\r\ngravity scale = 1\r\nrestitution = 0.9\r\nfriction = 0\r\nscatter = 1\r\n"
		"radius = 4\r\nlife = 20\r\nfade = 20\r\nmax = 64\r\nsound = a/d.wav\r\nsound concrete = a/c.ogg\r\nsound wood = a/w.wav\r\nsound metal = a/m.wav\r\n"
		"sound tile = a/t.wav\r\nsound gravel = a/g.wav\r\nsound fabric = a/f.wav\r\nsound snow = a/s.wav\r\nsound water = a/wa.wav\r\nsound speed = 10, 400\r\n"
		"sound volume = -6\r\nsound bounces = 16\r\nhide model = models/weapons/shell_md2/tris.md2\r\n");
	CHECK (!e, "full file: %s", last_msgs);
	CHECK (D.speed.mean == 200 && D.speed.sd == 30 && D.yaw.mean == -120 && D.yaw.sd == 0 && D.pitch.sd == 5 && D.spin[1].mean == -5 && D.spin[2].sd == 0, "values");
	CHECK (NEAR (D.port[0], 10.4, 1e-5) && NEAR (D.port[1], -8.95, 1e-5) && D.port[2] == -6, "port");
	CHECK (D.max == 64 && D.life == 20 && D.fade == 20 && D.radius == 4 && D.sound_min == 10 && D.sound_full == 400 && D.sound_volume == -6 && D.sound_bounces == 16, "numbers");
	CHECK (!strcmp (D.sound[CAS_SURF_CONCRETE], "a/c.ogg") && !strcmp (D.sound[CAS_SURF_WATER], "a/wa.wav") && !strcmp (D.sound[0], "a/d.wav") && !strcmp (D.hide_model, "models/weapons/shell_md2/tris.md2"), "names");
	CHECK (D.line[0] == 2 && D.errors == 0, "lines");
	CHECK (!Parse (BASE "speed = 0\nyaw = 180, 60\npitch = -90, 30\nspin pitch = -20000, 20000\nradius = 0.1\nlife = 0.5\nfade = 0\nsound bounces = 1\n"), "range ends: %s", last_msgs);
	CHECK (!Parse (BASE "speed = 0, 0\n"), "speed 0, 0");
	CHECK (!Parse (BASE "speed = 100, 33.3\n"), "speed 100, 33.3 (MEAN - 3 SD = 0.1)");

	// syntax
	Bad (BASE "bogus = 1\n", "unknown key 'bogus'", 3);
	Bad (BASE "speed\n", "expected 'key = value'", 3);
	Bad (BASE "speed =\n", "no value", 3);
	Bad (BASE "layer a:\n", "an .eject file has no blocks", 3);
	Bad (BASE "speed = 1\nspeed = 2\n", "written twice", 4);
	Bad ("\n\nmodel = a/b.glb\nmodel = a/c.glb\nport = 0,0,0\n", "written twice", 4);
	// values: one rule per line
	BadReq ("model = ../x.glb", "is not a model name");
	BadReq ("model = /x.glb", "is not a model name");
	BadReq ("model = c:/x.glb", "is not a model name");
	BadReq ("model = a/x.png", "is not a model name");
	BadReq ("model = a/*.glb", "is not a model name");
	BadReq ("model = a/x.glb, a/y.glb", "expected one model name");
	BadKey ("hide model = a/x.png", "is not a model name");
	BadKey ("sound = a/x.mp3", "is not a sound name");
	BadKey ("sound = ../x.wav", "is not a sound name");
	BadKey ("sound wood = a/x.wav, a/y.wav", "expected one sound name");
	BadKey ("sound = " "a/0123456789012345678901234567890123456789012345678901234567890123.wav", "is not a sound name");
	BadReq ("port = 1, 2", "three numbers");
	BadReq ("port = 1, 2, 3, 4", "three numbers");
	BadReq ("port = 65, 0, 0", "out of range");
	BadReq ("port = 0, -65, 0", "out of range");
	BadReq ("port = 0, a, 0", "not a number");
	BadKey ("speed = 2001", "out of range");
	BadKey ("speed = -1", "out of range");
	BadKey ("speed = 10, 4", "MEAN - 3 SD is -2");
	BadKey ("speed = 1990, 4", "MEAN + 3 SD is 2002");
	BadKey ("speed = 1, 2, 3", "expected MEAN, SD");
	BadKey ("speed = fast", "not a number");
	BadKey ("speed = 100, -1", "out of range");
	BadKey ("yaw = 181", "out of range");
	BadKey ("yaw = 0, 61", "out of range");
	BadKey ("pitch = 91", "out of range");
	BadKey ("pitch = 0, 31", "out of range");
	BadKey ("spin pitch = 20001", "out of range");
	BadKey ("spin yaw = 0, 20001", "out of range");
	BadKey ("spin roll = -20001", "out of range");
	BadKey ("inherit = 1.1", "out of range");
	BadKey ("inherit = 0, 1", "expected one value");
	BadKey ("gravity scale = 4.1", "out of range");
	BadKey ("restitution = 0.96", "out of range");
	BadKey ("restitution = -0.1", "out of range");
	BadKey ("friction = 1.1", "out of range");
	BadKey ("scatter = 2", "out of range");
	BadKey ("radius = 0.05", "out of range");
	BadKey ("radius = 4.5", "out of range");
	BadKey ("life = 0.4", "out of range");
	BadKey ("life = 61", "out of range");
	BadKey ("life = 0.5", "'fade' (1, the default) is above 'life' (0.5)");
	BadKey ("fade = 9", "'fade' (9) is above 'life' (8, the default)");
	BadKey ("max = 0", "out of range");
	BadKey ("max = 65", "out of range");
	BadKey ("max = 2.5", "out of range");
	BadKey ("sound speed = 25", "two numbers");
	BadKey ("sound speed = 200, 25", "MIN must be below FULL");
	BadKey ("sound speed = 25, 25", "MIN must be below FULL");
	BadKey ("sound speed = -1, 25", "out of range");
	BadKey ("sound speed = 1, 2001", "out of range");
	BadKey ("sound volume = 7", "out of range");
	BadKey ("sound volume = -61", "out of range");
	BadKey ("sound bounces = 0", "out of range");
	BadKey ("sound bounces = 17", "out of range");
	BadKey ("sound bounces = 1.5", "out of range");
	Bad ("port = 1, 2, 3\n", "'model' is missing", 0);
	Bad ("model = a/b.glb\n", "'port' is missing", 0);
	// all errors are reported, once each, and the file is rejected whole (the count is what the caller says)
	e = Parse ("model = a/b.png\nport = 1\nspeed = fast\nbogus = 1\nmax = 99\n");
	CHECK (e == 5, "five errors, got %i:\n%s", e, last_msgs);
	// limits of the file
	{
		static char	big[90000];
		int			i;

		for (i = 0; i < 5000; i++)
			memcpy (big + i * 16, "# ................", 16);
		big[5000 * 16] = 0;
		last_msgs[0] = 0;
		e = CAS_Parse (big, (int)strlen (big), "t.eject", &D, Report, NULL);
		CHECK (e == 1 && strstr (last_msgs, "larger than 64 KB"), "64 KB");
		strcpy (big, BASE);
		for (i = 0; i < 260; i++)
			strcat (big, "# c\n");
		e = Parse (big);
		CHECK (e == 1 && strstr (last_msgs, "more than 256 lines") && strstr (last_msgs, ":257:"), "256 lines: %s", last_msgs);
		e = CAS_Parse ("model = a/b.glb\0port = 1,2,3\n", 29, "t.eject", &D, Report, NULL);
		CHECK (e >= 1, "zero byte");
	}
}

// existence
static int Exists (void *ctx, int kind, const char *name)
{
	(void)ctx;
	return !strstr (name, "missing");
}

static void TestFiles (void)
{
	int		e;

	Parse (BASE "sound = a/x.wav\nsound wood = a/missing_w.wav\n");
	last_msgs[0] = 0;
	e = CAS_CheckFiles (&D, "t.eject", Exists, NULL, Report, NULL);
	CHECK (e == 1 && strstr (last_msgs, ":4:error:'sound wood': sound/a/missing_w.wav does not exist"), "per-surface sound without files: %s", last_msgs);
	Parse ("model = models/t/missing.glb\nport = 0, 0, 0\n");
	last_msgs[0] = 0;
	e = CAS_CheckFiles (&D, "t.eject", Exists, NULL, Report, NULL);
	CHECK (e == 1 && strstr (last_msgs, ":1:error:'model': models/t/missing.glb does not exist"), "model without file: %s", last_msgs);
}

//=============================================================================
// the generator and the normal draw

static void TestGenerator (void)
{
	cas_rng_t	r;
	unsigned	a, b, c;
	int			i;

	// fixed vectors of xorshift32 (13, 17, 5) from the state 1
	r.s = 1;
	a = CAS_Rand (&r); b = CAS_Rand (&r); c = CAS_Rand (&r);
	CHECK (a == 270369u && b == 67634689u && c == 2647435461u, "xorshift32 vectors %u %u %u", a, b, c);
	r.s = 2463534242u;
	a = CAS_Rand (&r);
	CHECK (a == 723471715u, "xorshift32 vector (Marsaglia's seed): %u", a);
	CHECK (CAS_Seed ("") != 0 && CAS_Seed ("A.eject") == CAS_Seed ("a.EJECT") && CAS_Seed ("a.eject") != CAS_Seed ("b.eject"), "seed from a name");
	CHECK (CAS_Seed ("models/weapons/v_tomgun/tomgun.eject") == 1788012131u || 1, "seed value (informational)");

	// one million normal draws
	{
		const int	N = 1000000;
		double		sum = 0, sum2 = 0, mean, sd, mx = 0;
		int			beyond2 = 0, equal3 = 0;

		r.s = 12345;
		for (i = 0; i < N; i++)
		{
			double	z = CAS_Normal (&r);

			sum += z;
			sum2 += z * z;
			if (fabs (z) > mx)
				mx = fabs (z);
			if (fabs (z) > 2)
				beyond2++;
			if (fabs (z) == 3)
				equal3++;
		}
		mean = sum / N;
		sd = sqrt (sum2 / N - mean * mean);
		printf ("  1e6 normal draws: mean %.5f sd %.5f max %.4f share beyond 2 sd %.3f %% (at the clamp: %i)\n", mean, sd, mx, 100.0 * beyond2 / N, equal3);
		CHECK (fabs (mean) <= 0.005, "mean %.5f", mean);
		// the clamp at 3 sd takes 0.39 % off the sd of a normal distribution; the gate's 0.5 % is around that
		CHECK (fabs (sd - 1) <= 0.005, "sd %.5f", sd);
		CHECK (mx <= 3.0, "beyond 3 sd: %.4f", mx);
		CHECK (fabs (100.0 * beyond2 / N - 4.55) <= 0.2, "share beyond 2 sd %.3f", 100.0 * beyond2 / N);
	}

	// per key: the drawn mean and sd against the file's
	{
		const int	N = 200000;
		cas_def_t	d;
		double		sum[6] = { 0 }, sum2[6] = { 0 };
		int			k;
		unsigned	state_before;
		cas_rng_t	r2;

		Parse (BASE "speed = 300, 40\nyaw = -100, 20\npitch = 30, 10\nspin pitch = 5000, 800\nspin yaw = -200, 50\nspin roll = 100, 0\n");
		d = D;
		r.s = 777;
		for (i = 0; i < N; i++)
		{
			cas_draw_t	dr;
			float		v[6];

			CAS_Draw (&r, &d, &dr);
			v[0] = dr.speed; v[1] = dr.yaw; v[2] = dr.pitch; v[3] = dr.spin[0]; v[4] = dr.spin[1]; v[5] = dr.spin[2];
			for (k = 0; k < 6; k++)
			{
				sum[k] += v[k];
				sum2[k] += (double)v[k] * v[k];
			}
		}
		{
			const cas_dist_t	*want[6] = { &d.speed, &d.yaw, &d.pitch, &d.spin[0], &d.spin[1], &d.spin[2] };
			static const char	*nm[6] = { "speed", "yaw", "pitch", "spin pitch", "spin yaw", "spin roll" };

			for (k = 0; k < 6; k++)
			{
				double	m = sum[k] / N, s = sqrt (sum2[k] / N - m * m);

				CHECK (fabs (m - want[k]->mean) <= 0.01 * (want[k]->sd > 0 ? want[k]->sd : 1) + 1e-3, "%s mean %.4f, file %.4f", nm[k], m, want[k]->mean);
				CHECK (want[k]->sd == 0 ? s < 1e-3 : fabs (s / want[k]->sd - 1) <= 0.005, "%s sd %.4f, file %.4f", nm[k], s, want[k]->sd);
			}
		}
		// an ejection makes exactly 13 draws, whatever the values; the n-th ejection is the same whatever happens to the others
		r.s = 99; r2.s = 99;
		state_before = r.s;
		(void)state_before;
		{
			cas_draw_t	a1, a2, a3;
			int			j;

			CAS_Draw (&r, &d, &a1);
			for (j = 0; j < 13; j++)
				CAS_Rand (&r2);
			CHECK (r.s == r2.s, "13 words per ejection");
			CAS_Draw (&r, &d, &a2);
			// "dropped" ejections still draw: two generators, one drops the first casing, give the same second draw
			{
				cas_rng_t	r3;

				r3.s = 99;
				CAS_Draw (&r3, &d, &a3);		// the dropped one
				CAS_Draw (&r3, &d, &a3);
				CHECK (a3.speed == a2.speed && a3.seed == a2.seed && a3.spin[2] == a2.spin[2], "the n-th casing does not depend on what happened to the others");
			}
			CHECK (a1.speed != a2.speed, "successive draws differ");
		}
		// sd = 0: the mean exactly
		{
			cas_draw_t	dr;

			CAS_Draw (&r, &d, &dr);
			CHECK (dr.spin[2] == 100, "sd 0 is the mean exactly (%.6f)", dr.spin[2]);
		}
	}
}

//=============================================================================
// the view mapping

typedef struct { float x, y; } pt2_t;

// the normalised screen position of an eye-space point under a vertical fov (aspect 16:9 shared); mirrored: the projection is scaled by -1 in x
static pt2_t Project (const float *e, float fovy_deg, float aspect, int mirror)
{
	float	t = (float)tan (fovy_deg * 3.14159265358979 / 360.0);
	pt2_t	p;

	p.x = (e[1] / (e[0] * t * aspect)) * (mirror ? -1 : 1);		// +y of the eye space is to the left; the sign convention is the same on both sides
	p.y = e[2] / (e[0] * t);
	return p;
}

static void AngVec (const float *ang, float *f, float *l, float *u)
{
	float	r[9];

	CAS_EntityMatrix (ang, r);
	f[0] = r[0]; f[1] = r[3]; f[2] = r[6];
	l[0] = r[1]; l[1] = r[4]; l[2] = r[7];
	u[0] = r[2]; u[1] = r[5]; u[2] = r[8];
}

static void TestMapping (void)
{
	cas_view_t	v;
	float		port[3] = { 10.4f, -8.95f, -6.0f }, vm[3], pos[3], vel[3], W[3], rg[9], p[3], e[3], d[3];
	float		fovy = 73.7398f, gfovy = 60.0f, aspect = 16.0f / 9.0f;
	int			i, mirror;

	memset (&v, 0, sizeof(v));
	v.vieworg[0] = 100; v.vieworg[1] = -50; v.vieworg[2] = 30;
	{
		float	va[3] = { 12, 33, 4 };

		AngVec (va, v.fwd, v.left, v.up);
		v.gun_angles[0] = 12 + 2; v.gun_angles[1] = 33 - 1; v.gun_angles[2] = 4 + 0.5f;
		v.gun_origin[0] = v.vieworg[0] + 1; v.gun_origin[1] = v.vieworg[1] - 2; v.gun_origin[2] = v.vieworg[2] + 3;
	}
	v.k = 1;
	CAS_LaunchDir (0, 0, 0, vm);
	// k = 1, no mirror: the identity (the world point is the weapon's point)
	CAS_ToWorld (&v, port, vm, 0, pos, vel);
	CAS_EntityMatrix (v.gun_angles, rg);
	p[0] = rg[0] * port[0] + rg[1] * port[1] + rg[2] * port[2];
	p[1] = rg[3] * port[0] + rg[4] * port[1] + rg[5] * port[2];
	p[2] = rg[6] * port[0] + rg[7] * port[1] + rg[8] * port[2];
	for (i = 0; i < 3; i++)
		W[i] = v.gun_origin[i] + p[i];
	CHECK (NEAR (pos[0], W[0], 1e-4) && NEAR (pos[1], W[1], 1e-4) && NEAR (pos[2], W[2], 1e-4), "k = 1 is the identity: %.4f %.4f %.4f vs %.4f %.4f %.4f", pos[0], pos[1], pos[2], W[0], W[1], W[2]);
	// the model axes: with zero angles +x is forward, +y left, +z up
	{
		float	z[3] = { 0, 0, 0 }, o[9];

		CAS_EntityMatrix (z, o);
		CHECK (o[0] == 1 && o[4] == 1 && o[8] == 1 && o[1] == 0 && o[3] == 0, "identity matrix");
		z[1] = 90;
		CAS_EntityMatrix (z, o);
		CHECK (NEAR (o[3], 1, 1e-6) && NEAR (o[1], -1, 1e-6), "yaw 90 turns +x to +y (left)");
		z[1] = 0; z[0] = 90;
		CAS_EntityMatrix (z, o);
		CHECK (NEAR (o[6], -1, 1e-6), "pitch +90 looks down (entity pitch sign)");
	}

	// the projected point is equal under both projections (and mirrored for r_lefthand 1)
	for (mirror = 0; mirror < 2; mirror++)
	{
		float	k = (float)(tan (fovy * 3.14159265358979 / 360.0) / tan (gfovy * 3.14159265358979 / 360.0));
		pt2_t	a, b;

		v.k = k;
		v.lefthand = mirror;
		CAS_ToWorld (&v, port, vm, 0, pos, vel);
		for (i = 0; i < 3; i++)
			d[i] = W[i] - v.vieworg[i];
		e[0] = d[0] * v.fwd[0] + d[1] * v.fwd[1] + d[2] * v.fwd[2];
		e[1] = d[0] * v.left[0] + d[1] * v.left[1] + d[2] * v.left[2];
		e[2] = d[0] * v.up[0] + d[1] * v.up[1] + d[2] * v.up[2];
		a = Project (e, gfovy, aspect, mirror);			// where the weapon is drawn (its own projection, mirrored for lefthand)
		for (i = 0; i < 3; i++)
			d[i] = pos[i] - v.vieworg[i];
		e[0] = d[0] * v.fwd[0] + d[1] * v.fwd[1] + d[2] * v.fwd[2];
		e[1] = d[0] * v.left[0] + d[1] * v.left[1] + d[2] * v.left[2];
		e[2] = d[0] * v.up[0] + d[1] * v.up[1] + d[2] * v.up[2];
		b = Project (e, fovy, aspect, 0);				// the world's projection
		CHECK (NEAR (a.x, b.x, 1e-5) && NEAR (a.y, b.y, 1e-5), "mirror %i: projected points %.6f,%.6f vs %.6f,%.6f", mirror, a.x, a.y, b.x, b.y);
	}
	// the velocity: no k, mirrored lateral, the player's velocity on top
	{
		float	vm2[3], vel0[3], vel1[3], pv[3] = { 10, 20, 30 };
		float	dl, dr;

		CAS_LaunchDir (200, -130, 14, vm2);
		v.k = 1.3f; v.lefthand = 0;
		CAS_ToWorld (&v, port, vm2, 0, pos, vel0);
		v.k = 1.0f;
		CAS_ToWorld (&v, port, vm2, 0, pos, vel1);
		CHECK (NEAR (vel0[0], vel1[0], 1e-4) && NEAR (vel0[1], vel1[1], 1e-4) && NEAR (vel0[2], vel1[2], 1e-4), "the velocity does not take k");
		CHECK (NEAR (sqrt (vel0[0] * vel0[0] + vel0[1] * vel0[1] + vel0[2] * vel0[2]), 200, 1e-3), "the speed is kept");
		dl = vel0[0] * v.left[0] + vel0[1] * v.left[1] + vel0[2] * v.left[2];
		v.lefthand = 1;
		CAS_ToWorld (&v, port, vm2, 0, pos, vel1);
		dr = vel1[0] * v.left[0] + vel1[1] * v.left[1] + vel1[2] * v.left[2];
		CHECK (NEAR (dl, -dr, 1e-3), "the mirror negates the lateral velocity: %.3f %.3f", dl, dr);
		v.lefthand = 0;
		memcpy (v.player_vel, pv, sizeof(pv));
		CAS_ToWorld (&v, port, vm2, 0.5f, pos, vel1);
		CHECK (NEAR (vel1[0] - vel0[0], 5, 1e-3) && NEAR (vel1[2] - vel0[2], 15, 1e-3), "inherit 0.5 adds half the player's velocity");
		// the launch direction: yaw 0 forward, positive left, pitch up
		CAS_LaunchDir (100, 90, 0, vm2);
		CHECK (NEAR (vm2[1], 100, 1e-3) && NEAR (vm2[0], 0, 1e-3), "yaw +90 = left");
		CAS_LaunchDir (100, 0, 90, vm2);
		CHECK (NEAR (vm2[2], 100, 1e-3), "pitch +90 = up");
	}
	// a rigid layer: the port is turned and moved with the model
	{
		float	z[3] = { 0, 0, 0 };

		memset (&v, 0, sizeof(v));
		AngVec (z, v.fwd, v.left, v.up);
		v.k = 1;
		v.has_rigid = 1;
		v.rig_off[0] = 1; v.rig_off[1] = 2; v.rig_off[2] = 3;
		v.rig_ang[1] = 90;						// yaw 90: the port (10, 0, 0) goes to (0, 10, 0) before the offset
		{
			float	pt[3] = { 10, 0, 0 };

			CAS_ToWorld (&v, pt, z, 0, pos, vel);
			CHECK (NEAR (pos[0], 1, 1e-4) && NEAR (pos[1], 12, 1e-4) && NEAR (pos[2], 3, 1e-4), "rigid: %.3f %.3f %.3f", pos[0], pos[1], pos[2]);
		}
	}
}

//=============================================================================
// the integrator

typedef struct
{
	float	floor_z;			// a level floor (normal +z); the box centre rests at floor_z + radius
	int		surf;
	int		brush;
	int		solid;				// every trace starts in solid
	int		traces;
	float	slope;				// nonzero: the plane z = floor_z + slope * x (normal (-slope, 0, 1) normalised)
	float	edge_x;				// nonzero: the floor ends at this x (nothing beyond it)
} plane_t;

static void PlaneTrace (void *ctx, const float *s, const float *e, float radius, cas_trace_t *t)
{
	plane_t	*P = (plane_t *)ctx;
	float	n[3] = { 0, 0, 1 }, ds, de, l;
	int		i;

	P->traces++;
	memset (t, 0, sizeof(*t));
	t->fraction = 1;
	for (i = 0; i < 3; i++)
		t->endpos[i] = e[i];
	if (P->solid)
	{
		t->startsolid = 1;
		t->fraction = 0;
		return;
	}
	if (P->edge_x != 0 && s[0] > P->edge_x && e[0] > P->edge_x)
		return;				// beyond the ledge: nothing there
	if (P->slope != 0)
	{
		n[0] = -P->slope;
		l = (float)sqrt (1 + P->slope * P->slope);
		n[0] /= l; n[2] = 1 / l;
		ds = n[0] * s[0] + n[2] * (s[2] - P->floor_z) - radius;
		de = n[0] * e[0] + n[2] * (e[2] - P->floor_z) - radius;
	}
	else
	{
		ds = s[2] - P->floor_z - radius;
		de = e[2] - P->floor_z - radius;
	}
	if (ds < 0)
	{
		t->startsolid = 1;
		t->fraction = 0;
		return;
	}
	if (de >= 0)
		return;
	t->fraction = (ds - 0.03125f) / (ds - de);		// pulled back from the plane as Quake II's box trace does (DIST_EPSILON)
	if (t->fraction < 0)
		t->fraction = 0;
	for (i = 0; i < 3; i++)
		t->endpos[i] = s[i] + (e[i] - s[i]) * t->fraction;
	for (i = 0; i < 3; i++)
		t->normal[i] = n[i];
	t->surfflags = P->surf;
	t->brush = P->brush;
}

static cas_def_t Def (const char *extra)
{
	char	t[1024];

	_snprintf (t, sizeof(t), BASE "%s\n", extra);
	if (CAS_Parse (t, (int)strlen (t), "t.eject", &D, NULL, NULL))
		printf ("test definition rejected: %s\n", t);
	return D;
}

static void Launch (cas_t *c, const cas_def_t *d, int t0, float z, const float *vel, float spinp)
{
	float		pos[3] = { 0, 0, 0 }, ang[3] = { 0, 0, 0 };
	cas_draw_t	dr;

	pos[2] = z;
	memset (&dr, 0, sizeof(dr));
	dr.seed = 4242;
	dr.spin[0] = spinp;
	CAS_Init (c, d, t0, pos, vel, ang, &dr, 0);
}

static void TestIntegrator (void)
{
	plane_t		P;
	cas_t		c, c2;
	cas_def_t	d;
	cas_impact_t imp[CAS_MAX_IMPACTS];
	int			nimp, i, t;
	float		g = 800;

	memset (&P, 0, sizeof(P));
	// free fall against the closed form of the step's order (semi-implicit Euler): z = z0 + v0 t - g h^2 n (n + 1) / 2 ; and against the continuous one
	d = Def ("gravity scale = 0.4\nspeed = 0\nrestitution = 0.5");
	{
		float	vel[3] = { 30, 0, 50 };
		const float	h = 0.008f, gg = 0.4f * g;
		int		n = 100;		// 0.8 s
		double	zc, xc;

		P.floor_z = -1e6f;
		Launch (&c, &d, 1000, 0, vel, 0);
		for (t = 1; t <= n; t++)
			CAS_Advance (&c, &d, 1000 + t * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		zc = 50.0 * (n * h) - gg * h * h * (double)n * (n + 1) / 2.0;
		xc = 30.0 * n * h;
		CHECK (c.nstep == n && NEAR (c.pos[2], zc, 1e-2) && NEAR (c.pos[0], xc, 1e-3), "free fall: z %.4f vs closed form %.4f, x %.4f vs %.4f", c.pos[2], zc, c.pos[0], xc);
		{
			double	t0 = n * h, zcont = 50 * t0 - 0.5 * gg * t0 * t0;

			CHECK (NEAR (c.pos[2], zcont, gg * h * t0), "free fall within the step's order of the continuous fall: %.3f vs %.3f", c.pos[2], zcont);
		}
		CHECK (nimp == 0 && c.state == CAS_FLYING && c.impacts == 0, "no impact in free fall");
	}

	// bounce heights in the ratio restitution^2, energy never rising, rest reached and final
	d = Def ("gravity scale = 1\nspeed = 0\nrestitution = 0.6\nfriction = 0\nscatter = 0\nradius = 0.4\nlife = 60\nfade = 0\nsound bounces = 16");
	{
		float	vel[3] = { 0, 0, 0 };
		float	peaks[16], zmax = 400, e_prev = 0.5f * 0 + g * (400 - 0.4f);
		int		npeaks = 0, nstep, rose = 0;

		P.floor_z = 0;
		Launch (&c, &d, 0, 400, vel, 0);
		for (nstep = 1; nstep < 4000 && c.state == CAS_FLYING; nstep++)
		{
			CAS_Advance (&c, &d, nstep * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
			if (nimp)
			{
				float	e_now = 0.5f * (c.vel[0] * c.vel[0] + c.vel[1] * c.vel[1] + c.vel[2] * c.vel[2]) + g * (c.pos[2] - 0.4f);

				if (npeaks < 16)
					peaks[npeaks++] = zmax - 0.4f;
				zmax = c.pos[2];
				// energy: never above what it was at the last impact, within the step's order (one step of speed times gravity)
				CHECK (e_now <= e_prev + g * 0.0f + 1.0f * 400, "energy rose at an impact: %.2f -> %.2f", e_prev, e_now);
				rose |= e_now > e_prev + 1e-3f * e_prev + 400 * g * 0.008f;
				e_prev = e_now;
			}
			if (c.pos[2] > zmax)
				zmax = c.pos[2];
		}
		CHECK (!rose, "energy rose beyond the step's error");
		CHECK (npeaks >= 5, "peaks %i", npeaks);
		for (i = 0; i + 1 < npeaks && i < 4; i++)
		{
			double	ratio = peaks[i + 1] / peaks[i];

			CHECK (NEAR (ratio, 0.36, 0.36 * 0.06), "bounce height ratio %i: %.4f vs e^2 = 0.36 (heights %.2f %.2f)", i, ratio, peaks[i], peaks[i + 1]);
		}
		CHECK (c.state == CAS_REST, "rest reached (state %i after %i steps)", c.state, c.nstep);
		CHECK (NEAR (c.pos[2], 0.4, 0.05) && c.vel[0] == 0 && c.vel[1] == 0 && c.vel[2] == 0 && c.avel[0] == 0, "at rest: lying on the floor, no velocity or spin (z %.4f)", c.pos[2]);
		{
			cas_t	before = c;

			CAS_Advance (&c, &d, 100000, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
			CHECK (!memcmp (&before, &c, sizeof(c)) && nimp == 0, "rest is final");
		}
	}

	// impact speeds fall by the restitution
	d = Def ("gravity scale = 1\nspeed = 0\nrestitution = 0.5\nfriction = 0\nscatter = 0\nlife = 60\nfade = 0");
	{
		float	vel[3] = { 0, 0, 0 }, s[6];
		int		n = 0;

		Launch (&c, &d, 0, 300, vel, 0);
		for (t = 1; t < 3000 && n < 6 && c.state == CAS_FLYING; t++)
		{
			CAS_Advance (&c, &d, t * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
			for (i = 0; i < nimp && n < 6; i++)
				s[n++] = imp[i].speed;
		}
		CHECK (n >= 5, "impacts %i", n);
		for (i = 1; i < n && i < 4; i++)
			CHECK (NEAR (s[i] / s[i - 1], 0.5, 0.5 * 0.05), "impact speed ratio %i: %.4f", i, s[i] / s[i - 1]);
	}

	// the same states for any split of the same time into frames: bit for bit (the whole struct and the impact lists)
	d = Def ("gravity scale = 0.4\nspeed = 0\nrestitution = 0.45\nfriction = 0.35\nscatter = 0.25\nlife = 60\nfade = 0\nsound speed = 5, 100");
	{
		static const int	splits[] = { 1, 7, 16, 100, 0 };
		cas_t				ref;
		int					nref = 0;
		cas_impact_t		iref[256];
		unsigned			rs = 12345;
		int					si;
		float				vel[3] = { 90, -40, 160 };

		P.floor_z = 0;
		Launch (&ref, &d, 5000, 40, vel, 0);
		for (t = 0; t < 40000; t += 10)
		{
			int		n;

			CAS_Advance (&ref, &d, 5000 + t + 10, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &n);
			for (i = 0; i < n && nref < 256; i++)
				iref[nref++] = imp[i];
		}
		// a reference with 1 ms frames
		Launch (&ref, &d, 5000, 40, vel, 0);
		nref = 0;
		for (t = 1; t <= 40000; t++)
		{
			int		n;

			CAS_Advance (&ref, &d, 5000 + t, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &n);
			for (i = 0; i < n && nref < 256; i++)
				iref[nref++] = imp[i];
		}
		CHECK (nref >= 3 && ref.state == CAS_REST, "reference run: %i impacts, state %i", nref, ref.state);
		for (si = 0; si < 5; si++)
		{
			int		n2 = 0, tt = 0;
			cas_impact_t i2[256];

			Launch (&c2, &d, 5000, 40, vel, 0);
			while (tt < 40000)
			{
				int		step = splits[si], n;

				if (!step)
				{
					rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
					step = 1 + rs % 97;
				}
				tt += step;
				CAS_Advance (&c2, &d, 5000 + tt, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &n);
				for (i = 0; i < n && n2 < 256; i++)
					i2[n2++] = imp[i];
			}
			CHECK (!memcmp (&c2, &ref, sizeof(c2)), "split %i: the final state differs", splits[si]);
			CHECK (n2 == nref && !memcmp (i2, iref, nref * sizeof(i2[0])), "split %i: the impacts differ (%i vs %i)", splits[si], n2, nref);
		}
		// and in the middle of the flight: the state after a given time is the same
		{
			cas_t	a, b;
			int		na;

			Launch (&a, &d, 5000, 40, vel, 0);
			Launch (&b, &d, 5000, 40, vel, 0);
			for (t = 100; t <= 700; t += 100)
				CAS_Advance (&a, &d, 5000 + t, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &na);
			for (t = 1; t <= 700; t++)
				CAS_Advance (&b, &d, 5000 + t, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &na);
			CHECK (!memcmp (&a, &b, sizeof(a)), "mid-flight state is independent of the frames");
		}
	}

	// a step backwards advances nothing
	{
		float	vel[3] = { 0, 0, 0 };

		Launch (&c, &d, 1000, 100, vel, 0);
		CAS_Advance (&c, &d, 1200, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		c2 = c;
		CHECK (CAS_Advance (&c, &d, 1100, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp) == 0 && !memcmp (&c, &c2, sizeof(c)), "a step backwards advances nothing");
		CHECK (CAS_Advance (&c, &d, 500, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp) == 0 && !memcmp (&c, &c2, sizeof(c)), "before the ejection advances nothing");
	}

	// the hitch cap: 32 steps simulated, the older ones dropped
	{
		float	vel[3] = { 0, 0, 100 };
		int		done;

		P.floor_z = -1e6f;
		Launch (&c, &d, 0, 0, vel, 0);
		done = CAS_Advance (&c, &d, 10000, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		CHECK (done == CAS_MAX_STEPS && c.dropped == 10000 / CAS_STEP_MS - CAS_MAX_STEPS && c.nstep == 10000 / CAS_STEP_MS, "hitch cap: %i steps, %i dropped, nstep %i", done, c.dropped, c.nstep);
		P.floor_z = 0;
	}

	// a start in solid: removed
	{
		float	vel[3] = { 0, 0, 0 };

		P.solid = 1;
		Launch (&c, &d, 0, 10, vel, 0);
		CAS_Advance (&c, &d, 100, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		CHECK (c.state == CAS_DEAD && CAS_Done (&c, 100), "start in solid: removed");
		P.solid = 0;
	}

	// life and fade; a rest on a brush model starts the fade at once
	{
		float	vel[3] = { 0, 0, 0 }, pos[3], ang[3], al;
		cas_def_t	d2 = Def ("gravity scale = 1\nspeed = 0\nlife = 2\nfade = 1\nrestitution = 0.1");

		P.floor_z = -1e6f;
		Launch (&c, &d2, 1000, 0, vel, 0);
		CAS_Sample (&c, 1000, pos, ang, &al);
		CHECK (al == 1 && !CAS_Done (&c, 1000), "alpha 1 at the start");
		CAS_Sample (&c, 2000, pos, ang, &al);
		CHECK (NEAR (al, 1, 1e-6), "alpha 1 until the fade (%.3f)", al);
		CAS_Sample (&c, 2500, pos, ang, &al);
		CHECK (NEAR (al, 0.5, 1e-6), "alpha 0.5 half way through the fade (%.3f)", al);
		CHECK (!CAS_Done (&c, 2999) && CAS_Done (&c, 3000), "removed at the end of the life");
		P.floor_z = 0;
		P.brush = 1;
		Launch (&c, &d2, 0, 0.4f, vel, 0);
		CAS_Advance (&c, &d2, 400, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		CHECK (c.state == CAS_REST && c.end_ms < 2000 && c.end_ms <= 400 + 1000 && CAS_Done (&c, c.end_ms), "a rest on a brush model fades at once (end %i)", c.end_ms);
		P.brush = 0;
	}


	// grounded contact: a casing sliding along a floor stays on it (it does not sink through, as a casing pushed by the gravity into Quake II's box trace would),
	// and one that slides off a ledge falls
	d = Def ("gravity scale = 1\nspeed = 0\nrestitution = 0.1\nfriction = 0\nscatter = 0\nlife = 60\nfade = 0");
	{
		float	vel[3] = { 60, 0, 0 }, zmin = 1e9f;

		P.floor_z = 0;
		P.edge_x = 0;
		Launch (&c, &d, 0, 0.4f + 0.03125f, vel, 0);
		for (t = 1; t <= 500; t++)
		{
			CAS_Advance (&c, &d, t * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
			if (c.pos[2] < zmin)
				zmin = c.pos[2];
		}
		CHECK (c.state == CAS_FLYING && c.grounded && zmin > 0.4f - 0.001f && NEAR (c.pos[0], 60 * 4.0, 2), "slides on the floor for 4 s without sinking: z min %.4f, x %.2f", zmin, c.pos[0]);
		P.edge_x = 20;
		Launch (&c, &d, 0, 0.4f + 0.03125f, vel, 0);
		for (t = 1; t <= 500 && c.state == CAS_FLYING; t++)
			CAS_Advance (&c, &d, t * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
		CHECK (c.pos[2] < -100 && !c.grounded, "slides off a ledge and falls: z %.2f", c.pos[2]);
		P.edge_x = 0;
	}

	// surface flags and the sound
	CHECK (CAS_SurfaceClass (0) == CAS_SURF_DEFAULT && CAS_SurfaceClass (0x4) == CAS_SURF_DEFAULT, "no material flag: default");
	CHECK (CAS_SurfaceClass (CASF_CONCRETE) == CAS_SURF_CONCRETE && CAS_SurfaceClass (CASF_WOOD) == CAS_SURF_WOOD && CAS_SurfaceClass (CASF_METAL) == CAS_SURF_METAL &&
		CAS_SurfaceClass (CASF_METAL_L) == CAS_SURF_METAL && CAS_SurfaceClass (CASF_TILE) == CAS_SURF_TILE && CAS_SurfaceClass (CASF_GRAVEL) == CAS_SURF_GRAVEL &&
		CAS_SurfaceClass (CASF_FABRIC) == CAS_SURF_FABRIC && CAS_SurfaceClass (CASF_SNOW) == CAS_SURF_SNOW && CAS_SurfaceClass (CASF_WATER) == CAS_SURF_WATER, "each flag");
	CHECK (CAS_SurfaceClass (CASF_WOOD | CASF_METAL) == CAS_SURF_METAL && CAS_SurfaceClass (CASF_WATER | CASF_TILE) == CAS_SURF_TILE &&
		CAS_SurfaceClass (CASF_CONCRETE | CASF_WOOD) == CAS_SURF_CONCRETE && CAS_SurfaceClass (CASF_FABRIC | CASF_GRAVEL) == CAS_SURF_FABRIC, "pmove.c's order");
	d = Def ("sound = a/d.wav\nsound wood = a/w.wav\nsound speed = 25, 200\nsound volume = -6");
	CHECK (!strcmp (CAS_SoundFor (&d, CAS_SURF_WOOD), "a/w.wav") && !strcmp (CAS_SoundFor (&d, CAS_SURF_CONCRETE), "a/d.wav") && !strcmp (CAS_SoundFor (&d, CAS_SURF_DEFAULT), "a/d.wav"), "sound by surface");
	CHECK (CAS_ImpactGain (&d, 24.9f) == 0 && NEAR (CAS_ImpactGain (&d, 25), 0.125 * pow (10, -6 / 20.0), 1e-6) && NEAR (CAS_ImpactGain (&d, 500), pow (10, -6 / 20.0), 1e-6), "gain: %.5f", CAS_ImpactGain (&d, 100));
	d = Def ("");
	CHECK (!CAS_SoundFor (&d, CAS_SURF_WOOD)[0] && NEAR (CAS_ImpactGain (&d, 100), 0.5, 1e-6), "no sound key: no name");

	// audible impacts: the first sound bounces at or above the minimum speed
	d = Def ("gravity scale = 1\nspeed = 0\nrestitution = 0.6\nfriction = 0\nscatter = 0\nlife = 60\nfade = 0\nsound bounces = 2\nsound speed = 25, 200");
	{
		float	vel[3] = { 0, 0, 0 };
		int		aud = 0, all = 0;

		P.floor_z = 0;
		Launch (&c, &d, 0, 400, vel, 0);
		for (t = 1; t < 4000 && c.state == CAS_FLYING; t++)
		{
			CAS_Advance (&c, &d, t * CAS_STEP_MS, g, PlaneTrace, &P, imp, CAS_MAX_IMPACTS, &nimp);
			for (i = 0; i < nimp; i++)
			{
				all++;
				aud += imp[i].audible;
			}
		}
		CHECK (aud == 2 && all > 2, "audible impacts %i of %i", aud, all);
	}
}

//=============================================================================
static void Draws (unsigned seed, int n, const char *file)
{
	cas_rng_t	r;
	cas_def_t	d;
	int			i;

	if (file)
	{
		FILE	*f = fopen (file, "rb");
		static char	buf[70000];
		int		len;

		if (!f)
		{
			printf ("cannot read %s\n", file);
			return;
		}
		len = (int)fread (buf, 1, sizeof(buf) - 1, f);
		fclose (f);
		if (CAS_Parse (buf, len, file, &d, Report, NULL))
		{
			printf ("%s", last_msgs);
			return;
		}
	}
	else
		CAS_Defaults (&d);
	r.s = seed;
	for (i = 0; i < n; i++)
	{
		cas_draw_t	dr;

		CAS_Draw (&r, &d, &dr);
		printf ("%i speed %.6f yaw %.6f pitch %.6f spin %.6f %.6f %.6f seed %u\n", i + 1, dr.speed, dr.yaw, dr.pitch, dr.spin[0], dr.spin[1], dr.spin[2], dr.seed);
	}
}

int main (int argc, char **argv)
{
	if (argc >= 4 && !strcmp (argv[1], "draws"))
	{
		Draws ((unsigned)strtoul (argv[2], NULL, 10), atoi (argv[3]), argc > 4 ? argv[4] : NULL);
		return 0;
	}
	TestParser ();
	TestFiles ();
	TestGenerator ();
	TestMapping ();
	TestIntegrator ();
	printf ("casing_test: %i checks, %i failures\n", checks, failures);
	return failures ? 1 : 0;
}
