/*
 * dlsched_test.c: offline test of the download scheduler (src/engine/client/cl_dlsched.c). No game, no network: the link and the server are
 * simulated in this file (a loopback in memory), the client side uses the engine's own DLS_ functions.
 * build-opt.cmd dlschedtest, then build-opt\dlschedtest\dlsched_test.exe. Exit 0 when every check passes.
 *
 * The simulation compares the 1999 client loop (one "nextdl2" per rendered frame, a window of rate * 0.00125 chunks, frames paced by vsync or
 * cl_maxfps) with the engine's loop (fast-downloads: the pump reads every millisecond and sends at most download_pps packets a second, each
 * with up to DLS_NATIVE_PER_PACKET requests when the KB/s pacing allows; DLS_Ctl*, DLS_PickChunks). The kpded2 form is in xdl_test.c.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../../src/engine/client/cl_dlsched.h"

static int	checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

/* ------------------------------------------------------------------------------------------------------------------------------------ */
/* the simulated link: a request takes owd ms to reach the server, the server sends the chunk at once, the chunk waits its turn on a link that
   carries link_kbps KB per second and then takes owd ms to arrive. loss_every: every Nth chunk is lost (0 = none). */

#define NBLOCKS		2048			// a 2 MB file
#define QMAX		8192

typedef struct { int t, chunk; } ev_t;

typedef struct
{
	int		owd, link_kbps, loss_every;
	ev_t	req[QMAX], data[QMAX];
	int		nreq, ndata, rhead, dhead;
	double	link_free;				// ms when the link is free
	int		sent_total;
} sim_t;

static void Push (ev_t *q, int *n, int t, int chunk)
{
	if (*n < QMAX)
	{
		q[*n].t = t;
		q[*n].chunk = chunk;
		(*n)++;
	}
}

/* the server: serve the requests that have arrived */
static void ServerStep (sim_t *s, int now)
{
	while (s->rhead < s->nreq && s->req[s->rhead].t <= now)
	{
		int		chunk = s->req[s->rhead++].chunk;
		double	start = s->link_free > now ? s->link_free : now;

		s->link_free = start + 1000.0 / s->link_kbps;		// one KB takes 1000/kbps ms
		s->sent_total++;
		if (s->loss_every && s->sent_total % s->loss_every == 0)
			continue;
		Push (s->data, &s->ndata, (int)(s->link_free + s->owd), chunk);
	}
}

typedef struct
{
	char	got[NBLOCKS];
	int		reqtime[NBLOCKS];
	int		recvd, requests, finished_at;
} client_t;

static void ClientRead (client_t *c, sim_t *s, int now)
{
	while (s->dhead < s->ndata && s->data[s->dhead].t <= now)
	{
		int		chunk = s->data[s->dhead++].chunk;

		if (!c->got[chunk] && c->reqtime[chunk])
		{
			c->got[chunk] = 1;
			c->recvd++;
			if (c->recvd == NBLOCKS && !c->finished_at)
				c->finished_at = now;
		}
	}
}

static void ClientRequest (client_t *c, sim_t *s, int now, int window, int burst, dls_bucket_t *b)
{
	int		n = 0;

	while (n < burst)
	{
		int		slot = DLS_FindFreeSlot (NBLOCKS, c->got, c->reqtime, now, window, DLS_REREQUEST_MS);

		if (slot < 0)
			break;
		if (b && !DLS_BucketTake (b, now, DLS_CHUNK))
			break;
		c->reqtime[slot] = now ? now : 1;
		Push (s->req, &s->nreq, now + s->owd, slot);
		c->requests++;
		n++;
	}
}

static int	sim_maxpps;		// the engine loop's most packets in one second of the last Run

/* the engine's loop: a packet at most every 1000 / pps ms, up to DLS_NATIVE_PER_PACKET requests in it when the byte-budget pacing allows */
static void ClientPaced (client_t *c, sim_t *s, int now, int pps, dls_ctl_t *ctl, int *last_sent, int *sec, int *insec)
{
	int		picks[DLS_NATIVE_PER_PACKET], resent, n, i, w, avail;

	if (!DLS_PacketDue (now, *last_sent, pps))
		return;
	avail = DLS_CtlAvail (ctl, now, DLS_CHUNK, DLS_NATIVE_PER_PACKET);
	if (avail <= 0)
		return;
	w = DLS_CtlWindow (ctl, 0);
	n = DLS_PickChunks (NBLOCKS, c->got, c->reqtime, now, DLS_CtlTimeout (ctl), w, avail, 0, picks, &resent);
	DLS_CtlSpend (ctl, n, DLS_CHUNK);
	DLS_CtlCount (ctl, n, resent, w);
	if (!n)
		return;
	for (i = 0; i < n; i++)
		Push (s->req, &s->nreq, now + s->owd, picks[i]);
	c->requests += n;
	*last_sent = now;
	if (now / 1000 != *sec)
	{
		*sec = now / 1000;
		*insec = 0;
	}
	if (++*insec > sim_maxpps)
		sim_maxpps = *insec;
}

/* returns the ms the download took (or -1 when it did not finish within limit_ms); frame_ms 0 = the engine's loop (every ms, paced packets) */
static int Run (int owd, int link_kbps, int loss_every, int old_frame_ms, int old_window, int max_rate, int limit_ms, int *requests)
{
	static sim_t	s;
	static client_t	c;
	dls_ctl_t		ctl;
	int				now, last_sent = -100000, sec = 0, insec = 0;

	memset (&s, 0, sizeof(s));
	memset (&c, 0, sizeof(c));
	s.owd = owd;
	s.link_kbps = link_kbps;
	s.loss_every = loss_every;
	DLS_CtlInit (&ctl, 0);
	ctl.user_cap = max_rate / 1024;
	sim_maxpps = 0;
	for (now = 1; now < limit_ms; now++)
	{
		ServerStep (&s, now);
		if (old_frame_ms)
		{
			if (now % old_frame_ms)
				continue;						// the 1999 loop: the network is served only on a rendered frame
			ClientRead (&c, &s, now);
			ClientRequest (&c, &s, now, old_window, 1, NULL);	// one request per frame
		}
		else
		{
			ClientRead (&c, &s, now);
			ClientPaced (&c, &s, now, DLS_DEFAULT_PPS, &ctl, &last_sent, &sec, &insec);
		}
		if (c.finished_at)
			break;
	}
	if (requests)
		*requests = c.requests;
	return c.finished_at ? c.finished_at : -1;
}

static void TestSim (void)
{
	int		t_old_vsync, t_old_cap, t_new, t_lim, t_loss, req;
	int		stock_window = DLS_StockWindow (25000);

	// 2 MB over a 4 MB/s link with 20 ms each way (40 ms round trip), the default rate 25000
	t_old_vsync = Run (20, 4096, 0, 17, stock_window, 0, 600000, &req);		// vsync 60 Hz
	t_old_cap = Run (20, 4096, 0, 11, stock_window, 0, 600000, &req);		// cl_maxfps 90
	t_new = Run (20, 4096, 0, 0, 0, 0, 600000, &req);
	printf ("2 MB, 40 ms round trip, 4 MB/s link: 1999 loop at 60 fps %i ms (%.0f KB/s), at 90 fps %i ms (%.0f KB/s); engine loop %i ms (%.0f KB/s, at most %i packets a second)\n",
		t_old_vsync, t_old_vsync > 0 ? 2048000.0 / t_old_vsync : 0, t_old_cap, t_old_cap > 0 ? 2048000.0 / t_old_cap : 0,
		t_new, t_new > 0 ? 2048000.0 / t_new : 0, sim_maxpps);
	CHECK (t_old_vsync > 0 && t_old_cap > 0 && t_new > 0, "all runs finish");
	CHECK (t_old_vsync > 3 * t_new, "the engine loop is more than 3x faster than the 1999 loop at 60 fps (%i vs %i ms)", t_old_vsync, t_new);
	CHECK (t_old_cap > 2 * t_new, "and more than 2x faster at 90 fps (%i vs %i ms)", t_old_cap, t_new);
	CHECK (sim_maxpps <= DLS_DEFAULT_PPS, "and sends at most %i packets a second (%i)", DLS_DEFAULT_PPS, sim_maxpps);
	CHECK (2048000.0 / t_new > 180, "above 180 KB/s (%.0f KB/s)", 2048000.0 / t_new);
	CHECK (req >= NBLOCKS && req < NBLOCKS + 300, "without loss almost no chunk is asked for twice (%i requests)", req);

	// the same file with a limit of 100 KB/s: never faster than the limit
	t_lim = Run (20, 4096, 0, 0, 0, 100 * 1024, 600000, &req);
	printf ("max_download_rate 102400: %i ms (%.0f KB/s)\n", t_lim, 2048000.0 / t_lim);
	CHECK (t_lim > 0 && 2048000.0 / t_lim <= 102400.0 / 1000 * 1.06, "the limit holds (%.0f KB/s)", 2048000.0 / t_lim);
	CHECK (t_lim > 0 && 2048000.0 / t_lim >= 102400.0 / 1000 * 0.80, "and is nearly reached (%.0f KB/s)", 2048000.0 / t_lim);

	// 2% loss: the download still completes (chunks not answered in time are asked for again)
	t_loss = Run (20, 4096, 50, 0, 0, 0, 600000, &req);
	printf ("2%% loss: %i ms, %i requests for %i chunks\n", t_loss, req, NBLOCKS);
	CHECK (t_loss > 0 && req > NBLOCKS, "lost chunks are asked for again and the file completes (%i ms, %i requests)", t_loss, req);
	CHECK (sim_maxpps <= DLS_DEFAULT_PPS, "still at most %i packets a second", DLS_DEFAULT_PPS);

	// a slow, far server (300 ms round trip): the window covers it
	t_new = Run (150, 4096, 0, 0, 0, 0, 600000, &req);
	printf ("300 ms round trip: %i ms (%.0f KB/s)\n", t_new, t_new > 0 ? 2048000.0 / t_new : 0);
	CHECK (t_new > 0 && t_new < 16000, "300 ms round trip: %i ms", t_new);
}

/* ------------------------------------------------------------------------------------------------------------------------------------ */

static void TestWindow (void)
{
	CHECK (DLS_Window (0) == DLS_MAX_WINDOW, "unlimited: %i", DLS_Window (0));
	CHECK (DLS_Window (-5) == DLS_MAX_WINDOW, "negative is unlimited");
	CHECK (DLS_Window (1000) == DLS_MIN_WINDOW, "a tiny limit still keeps %i chunks: %i", DLS_MIN_WINDOW, DLS_Window (1000));
	CHECK (DLS_Window (200 * 1024) == 50, "200 KB/s: a quarter second = 50 chunks: %i", DLS_Window (200 * 1024));
	CHECK (DLS_Window (100 * 1024 * 1024) == DLS_MAX_WINDOW, "huge: capped");
	CHECK (DLS_StockWindow (25000) == 33 && DLS_StockWindow (4000) == 7, "the 1999 window: %i, %i", DLS_StockWindow (25000), DLS_StockWindow (4000));
}

static void TestBucket (void)
{
	dls_bucket_t	b;
	int				now, taken = 0;

	DLS_BucketInit (&b, 0, 0);
	CHECK (DLS_BucketTake (&b, 0, 1 << 30), "unlimited always takes");

	DLS_BucketInit (&b, 100000, 1000);			// 100 KB/s; starts with a quarter second (25 KB)
	for (now = 1000; now < 11000; now++)		// 10 seconds, asking for 1 KB every ms
		if (DLS_BucketTake (&b, now, 1024))
			taken += 1024;
	CHECK (taken > 1000000 && taken < 1000000 + 40000, "10 s at 100 KB/s moved %i bytes (about 1.0 MB plus the first burst)", taken);

	DLS_BucketInit (&b, 100000, 0);
	CHECK (DLS_BucketTake (&b, 0, 4096) && DLS_BucketTake (&b, 0, 4096), "the initial burst");
	DLS_BucketInit (&b, 8000, 0);					// cap is 4096 at least
	CHECK (!DLS_BucketTake (&b, 0, 5000), "more than the burst cap is refused");
	CHECK (DLS_BucketTake (&b, 0, 4096), "up to the burst is taken");
	CHECK (!DLS_BucketTake (&b, 0, 1024), "then nothing until time passes");
	CHECK (DLS_BucketTake (&b, 200, 1024), "200 ms at 8 KB/s is 1.6 KB");
	DLS_BucketTake (&b, 100000, 1);				// a long pause: the bucket does not grow past its cap
	CHECK (!DLS_BucketTake (&b, 100000, 8192), "a long pause does not store more than the cap");
	CHECK (DLS_BucketTake (&b, 50, 1), "a clock that went back does not break it");
}

static void TestSlots (void)
{
	char	got[8] = {0};
	int		rt[8] = {0};

	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == 0, "first free chunk is 0");
	rt[0] = 9000;
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == 1, "chunk 0 was asked for 1 s ago: next is 1");
	rt[0] = 6000;
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == 0, "chunk 0 was asked for 4 s ago: asked again");
	rt[0] = rt[1] = rt[2] = rt[3] = 9900;
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == -1, "window of 4 full");
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 5, 3000) == 4, "window of 5: chunk 4");
	got[0] = got[1] = got[2] = got[3] = 1;
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == 4, "received chunks leave the window");
	memset (got, 1, 7);
	memset (rt, 0, sizeof(rt));
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == 7, "only the last chunk left: asked for");
	got[3] = 0;
	rt[3] = 9900;
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == -1, "the last chunk waits while an earlier one is outstanding");
	memset (got, 1, 8);
	CHECK (DLS_FindFreeSlot (8, got, rt, 10000, 4, 3000) == -2, "all received: -2");
	CHECK (DLS_FindFreeSlot (0, got, rt, 10000, 4, 3000) == -2, "no chunks: -2");
}

static void TestPaks (void)
{
	char	strs[10][64], out[16][64];
	int		n;

	memset (strs, 0, sizeof(strs));
	strcpy (strs[0], "maps/kpdm2.bsp");
	strcpy (strs[1], "kpmod1.pak");
	strcpy (strs[2], "players/male/w_pistol.mdx");
	strcpy (strs[3], "KPMOD1.PAK");			// a repeat in another case
	strcpy (strs[4], "pak5.pak");
	strcpy (strs[5], ".pak");				// not a name
	strcpy (strs[6], "sound/x.wav");
	strcpy (strs[7], "mod/x.PaK");
	n = DLS_CollectPaks (strs, 10, out, 16);
	CHECK (n == 3, "three .pak names: %i", n);
	CHECK (!strcmp (out[0], "kpmod1.pak") && !strcmp (out[1], "pak5.pak") && !strcmp (out[2], "mod/x.PaK"), "in list order, repeats dropped: %s %s %s", out[0], out[1], out[2]);
	CHECK (DLS_CollectPaks (strs, 10, out, 2) == 2, "capped at maxout");
	CHECK (DLS_CollectPaks (strs, 0, out, 16) == 0, "empty list");

	CHECK (DLS_IsPakName ("pak0.pak") && DLS_IsPakName ("A.PAK") && !DLS_IsPakName ("pak0.pak.new") && !DLS_IsPakName ("pak") && !DLS_IsPakName (""), "IsPakName");
	CHECK (DLS_RootOnly ("pak1.pak") && DLS_RootOnly ("server.cfg") && !DLS_RootOnly ("maps/a.bsp") && !DLS_RootOnly ("a\\b") && !DLS_RootOnly (""), "RootOnly");
}

typedef struct { const char *taken[8]; int n; } taken_t;

static int Exists (void *ctx, const char *name)
{
	taken_t	*t = ctx;
	int		i;

	for (i = 0; i < t->n; i++)
		if (!strcmp (t->taken[i], name))
			return 1;
	return 0;
}

static void TestBackup (void)
{
	taken_t	t = { { "x.bak", "x.bak1", "x.bak2" }, 3 };
	char	out[64];

	t.n = 0;
	CHECK (DLS_BackupName (out, sizeof(out), "x", Exists, &t) && !strcmp (out, "x.bak"), "first backup is .bak: %s", out);
	t.n = 1;
	CHECK (DLS_BackupName (out, sizeof(out), "x", Exists, &t) && !strcmp (out, "x.bak1"), ".bak taken: .bak1: %s", out);
	t.n = 3;
	CHECK (DLS_BackupName (out, sizeof(out), "x", Exists, &t) && !strcmp (out, "x.bak3"), "three taken: .bak3: %s", out);
}

/* the order of a whole connection: PAKs, then the other files; a PAK already present (in the mod directory) is skipped, one that is only in main is not */
static void TestOrder (void)
{
	char	strs[6][64], paks[4][64];
	int		n, i, have_in_mod[4] = { 1, 0 }, requested = 0;

	memset (strs, 0, sizeof(strs));
	strcpy (strs[0], "maps/m.bsp");
	strcpy (strs[1], "a.pak");
	strcpy (strs[2], "b.pak");
	n = DLS_CollectPaks (strs, 6, paks, 4);
	for (i = 0; i < n; i++)
		if (!have_in_mod[i])
		{
			CHECK (!strcmp (paks[i], "b.pak"), "only the PAK that is missing from the mod directory is asked for: %s", paks[i]);
			requested++;
		}
	CHECK (requested == 1, "one request");
}

static void TestSoundNormalize (void)
{
	char	out[64];

	CHECK (DLS_NormalizeSoundPath ("sound/killa/oldelev", out, sizeof(out)) == 1
		&& !strcmp (out, "sound/killa/oldelev.wav"),
		"extensionless sound path appends .wav: '%s'", out);
	CHECK (DLS_NormalizeSoundPath ("sound/v1.2/oldelev", out, sizeof(out)) == 1
		&& !strcmp (out, "sound/v1.2/oldelev.wav"),
		"dot in parent directory does not suppress .wav normalization: '%s'", out);
	CHECK (DLS_NormalizeSoundPath ("SOUND/actors/player/male/jump1", out, sizeof(out)) == 1
		&& !strcmp (out, "SOUND/actors/player/male/jump1.wav"),
		"case-insensitive sound/ prefix normalized: '%s'", out);

	CHECK (DLS_NormalizeSoundPath ("sound/killa/oldelev.wav", out, sizeof(out)) == 0,
		"existing .wav extension left unchanged");
	CHECK (DLS_NormalizeSoundPath ("sound/killa/oldelev.ogg", out, sizeof(out)) == 0,
		"existing .ogg extension left unchanged");
	CHECK (DLS_NormalizeSoundPath ("sound/killa/bad.exe", out, sizeof(out)) == 0,
		"blocked executable extension rejected");
	CHECK (DLS_NormalizeSoundPath ("maps/xmas_tower", out, sizeof(out)) == 0,
		"non-sound/ directory not normalized");
	CHECK (DLS_NormalizeSoundPath ("sound/../evil", out, sizeof(out)) == 0,
		"traversal path rejected");
	CHECK (DLS_NormalizeSoundPath ("sound/killa/", out, sizeof(out)) == 0,
		"trailing slash empty basename rejected");
	CHECK (DLS_NormalizeSoundPath ("sound/killa\\oldelev", out, sizeof(out)) == 0,
		"backslash path rejected");
	CHECK (DLS_NormalizeSoundPath ("sound/killa/oldelev", out, 10) == 0,
		"insufficient output buffer rejected safely");
}

int main (void)
{
	TestWindow ();
	TestBucket ();
	TestSlots ();
	TestPaks ();
	TestBackup ();
	TestOrder ();
	TestSoundNormalize ();
	TestSim ();
	printf ("%i checks, %i failures\n", checks, failures);
	return failures ? 1 : 0;
}
