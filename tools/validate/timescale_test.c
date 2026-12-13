/*
 * timescale_test.c: offline test of the timescale clock (src/engine/qcommon/kptimescale.c), the regression of 2026-12-05: slow motion
 * depended on the frame rate (Quake II's msec *= timescale dropped the fraction every frame, so 0.05 ran at 0.12 at 120 fps).
 * No game: build-opt.cmd timescaletest, then build-opt\timescaletest\timescale_test.exe. Exit 0 when every check passes.
 *
 * The main loop hands Qcommon_Frame whole milliseconds; at 120 fps they alternate 8 and 9 (8.33 on average), at 60 fps 16 and 17, at
 * 1000+ fps 0 and 1. For each frame rate and timescale the test runs 60 real seconds and checks that the game clock advanced by
 * timescale x 60 s within 1 ms, that no frame ran 0 ms, and that no frame was held back longer than TS_MAXWAIT.
 */
#include <math.h>
#include <stdio.h>
#include "../../src/engine/qcommon/kptimescale.h"

static int		checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

// real frame times of a loop paced at fps, in whole milliseconds, as the main loop sees them (timeGetTime differences)
static int FrameMs (double fps, int frame)
{
	double	period = 1000.0 / fps;

	return (int)floor ((frame + 1) * period) - (int)floor (frame * period);
}

static void Run (double fps, float scale, double want_rate, double tol_ms)
{
	ts_clock_t	c;
	int			f, real = 0, game = 0, ran = 0, zero = 0, held = 0, maxheld = 0;

	TS_Reset (&c);
	for (f = 0; real < 60000; f++)
	{
		int		m = FrameMs (fps, f), g;

		real += m;
		held += m;
		g = TS_Scale (&c, m, scale);
		if (g)
		{
			ran++;
			game += g;
			if (held > maxheld)
				maxheld = held;
			held = 0;
		}
		else if (g < 0)
			zero++;
	}
	CHECK (fabs (game - want_rate * real) <= tol_ms, "fps %g timescale %g: %d game ms in %d real ms (want %.1f)", fps, scale, game, real, want_rate * real);
	CHECK (zero == 0, "fps %g timescale %g: %d negative frames", fps, scale, zero);
	CHECK (maxheld <= TS_MAXWAIT + 17, "fps %g timescale %g: a frame held back %d ms", fps, scale, maxheld);
	CHECK (ran > 0, "fps %g timescale %g: no frame ran", fps, scale);
	printf ("fps %6g  timescale %-5g  %6d game ms in %d real ms (rate %.4f), %d frames ran of %d, longest hold %d ms\n", fps, scale, game, real,
		(double)game / real, ran, f, maxheld);
}

int main (void)
{
	static const double		rates[] = { 30, 60, 120, 144, 240, 1000, 1500 };
	static const float		scales[] = { 0.05f, 0.065f, 0.1f, 0.3f, 0.5f, 2.5f };
	int						i, k;

	for (i = 0; i < (int)(sizeof(rates) / sizeof(rates[0])); i++)
		for (k = 0; k < (int)(sizeof(scales) / sizeof(scales[0])); k++)
			Run (rates[i], scales[k], scales[k], 1.0);

	// the 2026-12-05 case: 120 fps, 0.05; Quake II's clock gave 0.12 (one ms per frame)
	{
		ts_clock_t	c;
		int			f, game = 0;

		TS_Reset (&c);
		for (f = 0; f < 1200; f++)		// 10 s at 120 fps
			game += TS_Scale (&c, FrameMs (120, f), 0.05f);
		CHECK (game >= 499 && game <= 501, "120 fps 0.05: %d game ms in 10 s (want 500; Quake II gave 1200)", game);
	}
	// below 1 / TS_MAXWAIT a frame still runs every TS_MAXWAIT real ms with 1 game ms (the floor), and nothing is owed afterwards
	Run (120, 0.001f, 1.0 / (TS_MAXWAIT + 4), 40.0);
	{
		ts_clock_t	c;
		int			f, game = 0;

		TS_Reset (&c);
		for (f = 0; f < 1200; f++)
			game += TS_Scale (&c, FrameMs (120, f), 0.001f);
		for (f = 0; f < 120; f++)
			game += TS_Scale (&c, FrameMs (120, f), 1.0f);
		CHECK (game >= 1000 + 90 && game <= 1000 + 110, "0.001 then 1: %d game ms (no debt carried into normal speed)", game);
	}
	// a 0 ms frame (more than 1000 fps) is never a 0 ms game frame
	{
		ts_clock_t	c;

		TS_Reset (&c);
		CHECK (TS_Scale (&c, 0, 0.5f) == 0, "0 ms real at 0.5 is held back");
		CHECK (TS_Scale (&c, 2, 0.5f) == 1, "then 2 ms real at 0.5 runs 1 ms");
	}
	printf ("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
