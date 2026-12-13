/*
 * sndset_test.c: offline test of the sound-set parser, picker and gain arithmetic (src/engine/client/snd_set.c; design log section 21).
 * No game, no file system: build-opt.cmd sndsettest, then build-opt\sndsettest\sndset_test.exe. Exit 0 when every check passes.
 *
 *   sndset_test                      every check
 *   sndset_test order NAME N K [MODE] the first K picks of a set of sound NAME with N files (MODE shuffle | random | sequence), one per line:
 *                                    what the game plays for the fixed seed (design log 21.2, the in-game variation check)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/engine/client/snd_set.h"

static int		checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

static char		last_msgs[4096];

static void Report (void *ctx, int warn, const char *file, int line, const char *text)
{
	char	b[400];

	(void)ctx;
	_snprintf (b, sizeof(b), "%s:%i:%s:%s\n", file, line, warn ? "warning" : "error", text);
	b[sizeof(b) - 1] = 0;
	if (strlen (last_msgs) + strlen (b) < sizeof(last_msgs))
		strcat (last_msgs, b);
}

static int Parse (const char *text, ss_set_t *set)
{
	last_msgs[0] = 0;
	return SS_Parse (text, (int)strlen (text), "t.wav.props", "a/t.wav", set, Report, NULL);
}

// a text that must fail with a message containing frag (and only errors of that count)
static void Bad (const char *text, const char *frag, int line)
{
	static ss_set_t	set;
	int				e = Parse (text, &set);
	char			want[64];

	_snprintf (want, sizeof(want), ":%i:error:", line);
	CHECK (e >= 1 && strstr (last_msgs, frag) && strstr (last_msgs, want), "expected an error with '%s' at line %i for:\n%s\n got: %s", frag, line, text, last_msgs);
}

static void Warn (const char *text, const char *frag)
{
	static ss_set_t	set;
	int				e = Parse (text, &set);

	CHECK (e == 0 && set.warnings >= 1 && strstr (last_msgs, frag), "expected a warning with '%s' for:\n%s\n got: %s", frag, text, last_msgs);
}

static void TestParser (void)
{
	static ss_set_t	s;
	const ss_layer_t	*L;
	int				e;

	// the simplest set: one layer, defaults
	e = Parse ("files = a/x1.wav, a/x2.wav,a/x3.ogg\n", &s);
	CHECK (!e && s.nlayers == 1 && s.layers[0].nfiles == 3 && !strcmp (s.layers[0].files[2], "a/x3.ogg"), "simple set: %s", last_msgs);
	L = &s.layers[0];
	CHECK (L->vol[0] == 0 && L->vol[1] == 0 && L->cents[0] == 0 && L->listener == SS_ANY && L->channel == SS_ORIGINAL && L->voices == 2
		&& L->cut_fade_ms == 5 && L->delay_ms == 0 && !L->has_fade_in && !L->has_fade_out && L->env == SS_ENV_ANY && L->pick == SS_TOGETHER
		&& s.variation == SS_SHUFFLE, "defaults");
	CHECK (s.keys == SSK_FILES, "keys %x", s.keys);

	// every key, comments, case, spacing, byte order mark, tabs, CRLF
	e = Parse ("\xEF\xBB\xBF# a set\r\nVariation =  Sequence\r\nvolume = -3   # all layers\r\n\r\nlayer body:\r\n\tfiles = a/b1.wav, a/b2.wav\r\n"
		"  Pick = own\r\nlayer tail:\r\nfiles = a/t1.wav\r\npitch = -50, 50\r\nlistener = other\r\nchannel = free\r\nvoices = 3\r\nCUT   FADE = 40\r\n"
		"delay = 12.5\r\nfade in = 100, 400\r\nfade out = 1000, 1500\r\nenvironment = outdoor\r\nvolume = -6, -2\r\n", &s);
	CHECK (!e && s.nlayers == 2 && s.variation == SS_SEQUENCE, "full set: %s", last_msgs);
	CHECK (s.layers[0].vol[0] == -3 && s.layers[0].pick == SS_OWNPICK && s.layers[0].nfiles == 2 && !strcmp (s.layers[0].name, "body"), "layer body");
	L = &s.layers[1];
	CHECK (L->vol[0] == -6 && L->vol[1] == -2 && L->cents[0] == -50 && L->cents[1] == 50 && L->listener == SS_OTHER && L->channel == SS_FREE
		&& L->voices == 3 && L->cut_fade_ms == 40 && L->delay_ms == 12.5f && L->has_fade_in && L->fade_in[0] == 100 && L->fade_in[1] == 400
		&& L->has_fade_out && L->fade_out[0] == 1000 && L->env == SS_OUTDOOR && L->pick == SS_TOGETHER, "layer tail");
	CHECK ((s.keys & (SSK_LAYERBLOCK | SSK_PITCH | SSK_FADEIN | SSK_ENVIRONMENT | SSK_VARIATION)) == (SSK_LAYERBLOCK | SSK_PITCH | SSK_FADEIN | SSK_ENVIRONMENT | SSK_VARIATION), "keys");

	// use
	e = Parse ("use = weapons/machinegun/machgf1b.wav\n", &s);
	CHECK (!e && !strcmp (s.use, "weapons/machinegun/machgf1b.wav") && s.nlayers == 0, "use: %s", last_msgs);
	Bad ("use = a/x.wav\nvolume = -3\n", "'use' must be the only key", 1);
	Bad ("use = a/t.wav\n", "names this sound itself", 1);
	Bad ("use = a/x.wav\nuse = a/y.wav\n", "written twice", 2);
	Bad ("use = a/../x.wav\n", "is not a sound name", 1);

	// syntax and values
	Bad ("files = a/x.wav\nbogus = 1\n", "unknown key 'bogus'", 2);
	Bad ("files = a/x.wav\nvolume\n", "expected 'key = value'", 2);
	Bad ("files = a/x.wav\nvolume =\n", "no value", 2);
	Bad ("files = a/x.wav\nvolume = 7\n", "out of range", 2);
	Bad ("files = a/x.wav\nvolume = -61\n", "out of range", 2);
	Bad ("files = a/x.wav\nvolume = -3, -6\n", "must not be smaller", 2);
	Bad ("files = a/x.wav\nvolume = loud\n", "not a number", 2);
	Bad ("files = a/x.wav\nvolume = 1, 2, 3\n", "one or two numbers", 2);
	Bad ("files = a/x.wav\npitch = 1300\n", "out of range", 2);
	Bad ("files = a/x.wav\nvoices = 9\n", "1 to 8", 2);
	Bad ("files = a/x.wav\nvoices = 1.5\n", "1 to 8", 2);
	Bad ("files = a/x.wav\ncut fade = 501\n", "0 to 500", 2);
	Bad ("files = a/x.wav\ndelay = 2001\n", "0 to 2000", 2);
	Bad ("files = a/x.wav\nfade in = 100\n", "expected two numbers", 2);
	Bad ("files = a/x.wav\nfade in = 400, 100\n", "larger than the first", 2);
	Bad ("files = a/x.wav\nfade out = 100, 100\n", "larger than the first", 2);
	Bad ("files = a/x.wav\nlistener = me\n", "any, own or other", 2);
	Bad ("files = a/x.wav\nchannel = 3\n", "original or free", 2);
	Bad ("files = a/x.wav\npick = all\n", "together or own", 2);
	Bad ("files = a/x.wav\nenvironment = cave\n", "any, indoor or outdoor", 2);
	Bad ("files = a/x.wav\nvariation = cycle\n", "shuffle, random or sequence", 2);
	Bad ("files = a/x.wav\nvolume = 1\nvolume = 2\n", "written twice", 3);
	Bad ("files = /a/x.wav\n", "is not a sound name", 1);
	Bad ("files = c:/a/x.wav\n", "is not a sound name", 1);
	Bad ("files = a/x.mp3\n", "is not a sound name", 1);
	Bad ("files = *x.wav\n", "is not a sound name", 1);
	Bad ("files = a/x.wav, , a/y.wav\n", "an empty name", 1);
	Bad ("files = a1.wav,a2.wav,a3.wav,a4.wav,a5.wav,a6.wav,a7.wav,a8.wav,a9.wav,a10.wav,a11.wav,a12.wav,a13.wav,a14.wav,a15.wav,a16.wav,a17.wav\n", "more than 16", 1);
	Bad ("layer a:\nfiles = a/x.wav\nvariation = random\n", "key of the whole set", 3);
	Bad ("layer a:\nfiles = a/x.wav\nlayer a:\nfiles = a/y.wav\n", "declared twice", 3);
	Bad ("layer a b:\nfiles = a/x.wav\n", "expected 'layer NAME:'", 1);
	Bad ("layer a:\nfiles = a/x.wav\nlayer b:\nfiles = a/y.wav\n\nlayer c:\nfiles = a/x.wav\nlayer d:\nfiles = a/x.wav\nlayer e:\nfiles = a/x.wav\nlayer f:\nfiles = a/x.wav\n"
		"layer g:\nfiles = a/x.wav\nlayer h:\nfiles = a/x.wav\nlayer i:\nfiles = a/x.wav\n", "more than 8 layers", 18);
	Bad ("volume = -3\n", "has no 'files'", 0);
	Bad ("layer a:\nvolume = -3\n", "layer 'a' has no 'files'", 1);
	Bad ("layer a:\nfiles = a/x.wav, a/y.wav\nlayer b:\nfiles = a/z.wav\n", "same number of files", 3);
	Bad ("files = a/x.wav\nfade in = 500, 600\nfade out = 100, 500\n", "silent at every distance", 0);
	Bad ("layer a:\nfiles = a/x.wav\nvolume = -3\nfiles = a/y.wav\n", "written twice in this block", 4);
	e = Parse ("volume = -2\nlayer a:\nfiles = a/x.wav\nlayer b:\nfiles = a/y.wav\nvolume = -1\n", &s);
	CHECK (!e && s.nlayers == 2 && s.layers[0].vol[0] == -2 && s.layers[1].vol[0] == -1, "defaults under blocks: %s", last_msgs);
	{
		// a zero byte
		static ss_set_t	t;
		const char		txt[] = "files = a/x.wav\n\0\nvolume = 1\n";
		int				k;

		last_msgs[0] = 0;
		k = SS_Parse (txt, (int)sizeof(txt) - 1, "t.wav.props", "a/t.wav", &t, Report, NULL);
		CHECK (k >= 1 && strstr (last_msgs, "zero byte"), "zero byte: %s", last_msgs);
	}
	{
		// 257 lines; 64 KB
		static char		big[70000];
		static ss_set_t	t;
		int				i, k, n = 0;

		n += sprintf (big + n, "files = a/x.wav\n");
		for (i = 0; i < 256; i++)
			n += sprintf (big + n, "# comment\n");
		k = Parse (big, &t);
		CHECK (k >= 1 && strstr (last_msgs, "more than 256 lines"), "257 lines: %s", last_msgs);
		memset (big, '#', sizeof(big));
		big[0] = 'x';
		last_msgs[0] = 0;
		k = SS_Parse (big, 65537, "t.wav.props", "a/t.wav", &t, Report, NULL);
		CHECK (k >= 1 && strstr (last_msgs, "larger than 64 KB"), "64 KB: %s", last_msgs);
	}
	// warnings
	Warn ("files = a/x.wav\nlistener = other\n", "no layer plays for the listener's own sound");
	Warn ("files = a/x.wav\nlistener = own\n", "no layer plays for another entity's sound");
	Warn ("files = a/x.wav\nfade in = 0, 100\n", "no layer plays for the listener's own sound");
	e = Parse ("layer a:\nfiles = a/x.wav\nlistener = own\nlayer b:\nfiles = a/y.wav\nlistener = other\n", &s);
	CHECK (!e && !s.warnings, "own + other: no warning: %s", last_msgs);
}

typedef struct { const char *name; ss_file_t f; } fakefile_t;
static fakefile_t	fake[] =
{
	{ "a/ok.wav",		{ 1, NULL, 22050, 22050, 1, -1 } },
	{ "a/st.wav",		{ 1, NULL, 22050, 22050, 2, -1 } },
	{ "a/loop.wav",		{ 1, NULL, 22050, 22050, 1, 100 } },
	{ "a/long.wav",		{ 1, NULL, 22050 * 31, 22050, 1, -1 } },
	{ "a/bad.wav",		{ 1, "unsupported codec", 0, 0, 0, -1 } },
};

static int FakeInfo (void *ctx, const char *name, ss_file_t *out)
{
	int		i;

	(void)ctx;
	for (i = 0; i < (int)(sizeof(fake) / sizeof(fake[0])); i++)
		if (!strcmp (fake[i].name, name))
		{
			*out = fake[i].f;
			return 1;
		}
	out->found = 0;
	return 0;
}

static void FileCase (const char *text, int strict, int errs, int warns, const char *frag)
{
	static ss_set_t	s;
	int				e = Parse (text, &s), w0 = s.warnings;

	CHECK (!e, "parse: %s", last_msgs);
	e = SS_CheckFiles (&s, "t.wav.props", FakeInfo, NULL, strict, Report, NULL);
	CHECK (e == errs && s.warnings - w0 == warns && (!frag || strstr (last_msgs, frag)), "files '%s': %i errors %i warnings, expected %i / %i with '%s'; %s",
		text, e, s.warnings - w0, errs, warns, frag ? frag : "", last_msgs);
}

static void TestFiles (void)
{
	FileCase ("files = a/ok.wav, a/st.wav\n", 0, 0, 0, NULL);
	FileCase ("files = a/none.wav\n", 0, 1, 0, "does not exist");
	FileCase ("files = a/bad.wav\n", 0, 1, 0, "refused by the sound loader: unsupported codec");
	FileCase ("files = a/loop.wav\n", 0, 1, 0, "loop point");
	FileCase ("files = a/long.wav\n", 0, 1, 0, "31.0 s long");
	FileCase ("layer a:\nfiles = a/ok.wav\nlayer b:\nfiles = a/st.wav\nlistener = other\n", 0, 0, 1, "stereo in a 'listener = other' layer");
	FileCase ("layer a:\nfiles = a/ok.wav\nlayer b:\nfiles = a/st.wav\nlistener = other\n", 1, 1, 0, "stereo in a 'listener = other' layer");
	FileCase ("files = a/ok.wav, a/ok.wav\n", 0, 0, 0, NULL);
}

static void TestPicker (void)
{
	ss_rng_t	r;
	ss_picker_t	p;
	int			n, i, k, counts[SS_MAX_FILES], last, round[SS_MAX_FILES], repeats;

	// xorshift32 never reaches 0 from a non-zero seed; the seed is never 0
	CHECK (SS_Seed ("") != 0 && SS_Seed ("a") != SS_Seed ("b") && SS_Seed ("A/B.WAV") == SS_Seed ("a/b.wav"), "seed");
	r.s = 1;
	for (i = 0; i < 100000; i++)
		if (!SS_Rand (&r))
			break;
	CHECK (i == 100000, "xorshift reached 0");
	for (n = 1; n <= SS_MAX_FILES; n++)
	{
		// shuffle: every file once per round, never the same file twice in a row (across rounds too)
		r.s = SS_Seed ("weapons/machinegun/machgf1b.wav");
		SS_PickerInit (&p, n, SS_SHUFFLE);
		memset (counts, 0, sizeof(counts));
		last = -1;
		repeats = 0;
		for (i = 0; i < 100000; i++)
		{
			if (i % n == 0)
				memset (round, 0, sizeof(round));
			k = SS_Pick (&p, &r);
			CHECK (k >= 0 && k < n, "shuffle range");
			if (k == last && n > 1)
				repeats++;
			round[k]++;
			if (i % n == n - 1)
			{
				int	j, ok = 1;

				for (j = 0; j < n; j++)
					ok &= round[j] == 1;
				CHECK (ok, "shuffle n=%i: a round that is not a permutation at pick %i", n, i);
				if (!ok)
					break;
			}
			counts[k]++;
			last = k;
		}
		CHECK (!repeats, "shuffle n=%i: %i immediate repeats", n, repeats);
		// random: uniform (every count within 5 % of the mean for n <= 16 at 100 000 picks: 7 sigma at n = 16)
		SS_PickerInit (&p, n, SS_RANDOM);
		memset (counts, 0, sizeof(counts));
		for (i = 0; i < 100000; i++)
			counts[SS_Pick (&p, &r)]++;
		for (i = 0; i < n; i++)
			CHECK (fabs (counts[i] - 100000.0 / n) < 0.05 * 100000.0 / n + 1, "random n=%i: file %i picked %i times", n, i, counts[i]);
		// sequence: 0 1 2 ... n-1 0 1 ...
		SS_PickerInit (&p, n, SS_SEQUENCE);
		for (i = 0; i < 100000; i++)
		{
			k = SS_Pick (&p, &r);
			if (k != i % n)
			{
				CHECK (0, "sequence n=%i at %i: %i", n, i, k);
				break;
			}
		}
	}
	// uniformity of RandInt and Rand01
	{
		double	sum = 0;

		r.s = 12345;
		for (i = 0; i < 100000; i++)
		{
			float	f = SS_Rand01 (&r);

			CHECK (f >= 0 && f < 1, "rand01 range");
			sum += f;
		}
		CHECK (fabs (sum / 100000 - 0.5) < 0.005, "rand01 mean %f", sum / 100000);
	}
}

static void TestGain (void)
{
	ss_layer_t	L;
	int			i;

	CHECK (SS_DbToGain (0) == 1.0f && SS_GainQ16 (SS_DbToGain (0)) == 65536, "unity");
	CHECK (fabs (SS_DbToGain (-6.0206f) - 0.5f) < 1e-4, "-6 dB");
	CHECK (fabs (SS_DbToGain (6) - 1.99526f) < 1e-4, "+6 dB");
	CHECK (fabs (SS_DbToGain (-60) - 0.001f) < 1e-7, "-60 dB");
	CHECK (SS_GainQ16 (0.5f) == 32768 && SS_GainQ16 (0) == 0, "Q16");
	CHECK (SS_CentsToRatio (0) == 1.0f && fabs (SS_CentsToRatio (1200) - 2.0f) < 1e-6 && fabs (SS_CentsToRatio (-1200) - 0.5f) < 1e-6
		&& fabs (SS_CentsToRatio (100) - 1.0594631f) < 1e-6, "cents");
	memset (&L, 0, sizeof(L));
	L.nfiles = 1;
	CHECK (SS_FadeGain (&L, 0) == 1 && SS_FadeGain (&L, 5000) == 1, "no fades");
	L.has_fade_in = 1;
	L.fade_in[0] = 100;
	L.fade_in[1] = 300;
	CHECK (SS_FadeGain (&L, 0) == 0 && SS_FadeGain (&L, 100) == 0 && SS_FadeGain (&L, 300) == 1 && SS_FadeGain (&L, 1000) == 1, "fade in ends");
	CHECK (fabs (SS_FadeGain (&L, 200) - 0.70710678f) < 1e-6, "fade in middle (equal power)");
	{
		ss_layer_t	O = L;

		O.has_fade_in = 0;
		O.has_fade_out = 1;
		O.fade_out[0] = 100;
		O.fade_out[1] = 300;
		CHECK (SS_FadeGain (&O, 100) == 1 && SS_FadeGain (&O, 300) == 0 && SS_FadeGain (&O, 0) == 1, "fade out ends");
		// complementary fades keep the summed power
		for (i = 100; i <= 300; i += 7)
		{
			float	a = SS_FadeGain (&L, (float)i), b = SS_FadeGain (&O, (float)i);

			CHECK (fabs (a * a + b * b - 1.0f) < 1e-5, "equal power at %i: %f", i, a * a + b * b);
		}
		for (i = 100; i < 300; i += 3)
			CHECK (SS_FadeGain (&L, (float)i + 1) >= SS_FadeGain (&L, (float)i) && SS_FadeGain (&O, (float)i + 1) <= SS_FadeGain (&O, (float)i), "monotonic at %i", i);
	}
	L.has_fade_out = 1;
	L.fade_out[0] = 1000;
	L.fade_out[1] = 2000;
	CHECK (SS_FadeGain (&L, 500) == 1 && SS_FadeGain (&L, 2000) == 0 && fabs (SS_FadeGain (&L, 1500) - 0.70710678f) < 1e-6, "in and out");
	CHECK (SS_LayerCanPlay (&L, 0) && !SS_LayerCanPlay (&L, 1), "can play");
}

static void Order (const char *name, int n, int k, const char *mode)
{
	ss_rng_t	r;
	ss_picker_t	p;
	int			i, m = !strcmp (mode, "random") ? SS_RANDOM : !strcmp (mode, "sequence") ? SS_SEQUENCE : SS_SHUFFLE;

	r.s = SS_Seed (name);
	SS_PickerInit (&p, n, m);
	for (i = 0; i < k; i++)
		printf ("%i\n", SS_Pick (&p, &r));
}

int main (int argc, char **argv)
{
	if (argc >= 5 && !strcmp (argv[1], "order"))
	{
		Order (argv[2], atoi (argv[3]), atoi (argv[4]), argc > 5 ? argv[5] : "shuffle");
		return 0;
	}
	TestParser ();
	TestFiles ();
	TestPicker ();
	TestGain ();
	printf ("sndset_test: %i checks, %i failures\n", checks, failures);
	return failures ? 1 : 0;
}
