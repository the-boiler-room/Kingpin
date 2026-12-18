/*
 * srvlist_test.c: offline test of the servers.txt parser (src/engine/client/cl_srvlist.c). No game, no file system, no network:
 * build-opt.cmd srvlisttest, then build-opt\srvlisttest\srvlist_test.exe. Exit 0 when every check passes.
 */
#include <stdio.h>
#include <string.h>
#include "../../src/engine/client/cl_srvlist.h"

static int	checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

static char	msgs[4096];
static int	nmsgs, lastline;

static void Report (void *ctx, int line, const char *msg)
{
	char	b[300];

	(void)ctx;
	nmsgs++;
	lastline = line;
	sprintf (b, "%i:%s\n", line, msg);
	if (strlen (msgs) + strlen (b) < sizeof(msgs))
		strcat (msgs, b);
}

static srvl_entry_t	E[8];

static int Parse (const char *t, int maxout, int *total)
{
	msgs[0] = 0;
	nmsgs = 0;
	return SRVL_Parse (t, (int)strlen (t), E, maxout, total, Report, NULL);
}

int main (void)
{
	int	n, total;

	n = Parse ("1.2.3.4:31510\n5.6.7.8\n", 8, &total);
	CHECK (n == 2 && total == 2 && nmsgs == 0, "plain: n=%i total=%i msgs=%s", n, total, msgs);
	CHECK (!strcmp (E[0].text, "1.2.3.4:31510") && E[0].line == 1 && !strcmp (E[1].text, "5.6.7.8") && E[1].line == 2, "plain entries");

	n = Parse ("// header\n# another\n\n   \t10.0.0.1:1234   \r\n\thost.example.com:27910 // note\n9.9.9.9 # note\n", 8, &total);
	CHECK (n == 3 && nmsgs == 0, "comments, blanks, trim, CRLF: n=%i msgs=%s", n, msgs);
	CHECK (!strcmp (E[0].text, "10.0.0.1:1234") && E[0].line == 4, "trimmed, line number");
	CHECK (!strcmp (E[1].text, "host.example.com:27910") && E[1].line == 5, "host name with trailing comment");
	CHECK (!strcmp (E[2].text, "9.9.9.9") && E[2].line == 6, "trailing # comment");

	n = Parse ("\xEF\xBB\xBF" "1.1.1.1:1\n", 8, &total);
	CHECK (n == 1 && !strcmp (E[0].text, "1.1.1.1:1"), "BOM");

	n = Parse ("1.2.3.4:31510\nnot an address\n300.1.1.1\n1.2.3\n1.2.3.4:0\n1.2.3.4:70000\n1.2.3.4:x\nfoo bar:1\n:31510\n[::1]:5\n1.2.3.4:\n1..2\nok-host_1:99\n", 8, &total);
	CHECK (n == 2 && total == 2, "bad lines skipped: n=%i", n);
	CHECK (nmsgs == 11, "every bad line reported once: %i\n%s", nmsgs, msgs);
	CHECK (!strncmp (msgs, "2:", 2), "line 2 reported first");
	CHECK (!strcmp (E[1].text, "ok-host_1:99") && E[1].line == 13, "the line after the bad ones keeps its number");

	n = Parse ("1.2.3.4:31510\n1.2.3.4:31510\nHOST.example.com\nhost.EXAMPLE.com\n", 8, &total);
	CHECK (n == 2 && total == 2 && nmsgs == 2, "repeats reported and ignored: n=%i msgs=%s", n, msgs);
	CHECK (lastline == 4, "repeat's line number");

	n = Parse ("1.1.1.1\n2.2.2.2\n3.3.3.3\n4.4.4.4\n", 2, &total);
	CHECK (n == 2 && total == 4, "cap: stored %i, total %i", n, total);

	n = Parse ("", 8, &total);
	CHECK (n == 0 && total == 0 && nmsgs == 0, "empty file");
	n = Parse ("no final newline 1.2.3.4", 8, &total);
	CHECK (n == 0 && nmsgs == 1, "one word per line");
	n = Parse ("7.7.7.7", 8, &total);
	CHECK (n == 1, "last line without newline");

	{
		char	big[600];

		memset (big, '1', sizeof(big) - 2);
		big[sizeof(big) - 2] = '\n';
		big[sizeof(big) - 1] = 0;
		n = Parse (big, 8, &total);
		CHECK (n == 0 && nmsgs == 1, "over-long line reported");
	}

	// ---- GameSpy status replies
	{
		srvl_gs_t	g;
		const char	*one = "\\gamename\\kingpin\\gamever\\kpded 2.3 beta\\location\\0\\hostname\\Newskool Classic Gangbang\\hostport\\31510\\mapname\\kpdm2\\gametype\\Monkey Mod v2.1 beta\\numplayers\\0\\maxplayers\\16\\queryid\\1.1\\final\\";
		const char	*p1 = "\\hostname\\Split Server\\mapname\\kpdm1\\numplayers\\3\\queryid\\7.1";
		const char	*p2 = "\\maxplayers\\12\\hostport\\31520\\gametype\\Bagman\\player_0\\Joe\\frags_0\\4\\queryid\\7.2";
		const char	*p3 = "\\player_1\\Ann\\ping_1\\50\\queryid\\7.3\\final\\\\queryid\\7.4";

		SRVL_GSInit (&g);
		n = SRVL_GSParse (&g, one, (int)strlen (one));
		CHECK (n == 10 && g.gotany && g.final, "one datagram: %i keys", n);
		CHECK (!strcmp (g.hostname, "Newskool Classic Gangbang") && !strcmp (g.mapname, "kpdm2") && !strcmp (g.gametype, "Monkey Mod v2.1 beta"), "strings: %s|%s|%s", g.hostname, g.mapname, g.gametype);
		CHECK (g.numplayers == 0 && g.maxplayers == 16 && g.hostport == 31510, "numbers %i %i %i", g.numplayers, g.maxplayers, g.hostport);
		CHECK (SRVL_GSGamePort (&g, 31500) == 31510, "hostport wins over query+10");

		SRVL_GSInit (&g);
		CHECK (SRVL_GSParse (&g, p1, (int)strlen (p1)) == 4 && !g.final && g.maxplayers == -1 && g.hostport == 0, "part 1");
		CHECK (SRVL_GSGamePort (&g, 31500) == 31510, "no hostport yet: query+10");
		CHECK (SRVL_GSParse (&g, p2, (int)strlen (p2)) == 5 && !g.final, "part 2 (player_0 parsed, frags ignored)");
		CHECK (SRVL_GSParse (&g, p3, (int)strlen (p3)) >= 2 && g.final, "part 3 with final");
		CHECK (!strcmp (g.hostname, "Split Server") && !strcmp (g.mapname, "kpdm1") && !strcmp (g.gametype, "Bagman") && g.numplayers == 3 && g.maxplayers == 12 && g.hostport == 31520, "merged split reply");
		CHECK (SRVL_GSGamePort (&g, 31500) == 31520, "merged hostport");

		// Bot exclusion in player counts ('+' and high-bit 0xAB JoyBots)
		CHECK (SRVL_IsBotName ("+TainT", 6) == 1 && SRVL_IsBotName ("\xAB" "Rossi", 6) == 1, "bot prefix detection");
		CHECK (SRVL_IsBotName ("Joyeuse", 7) == 0 && SRVL_IsBotName ("", 0) == 0, "human name not bot");
		{
			const char *bot_info = "\\hostname\\BotLobby\\mapname\\kpdm1\\numplayers\\3\\maxplayers\\16\\final\\";
			const char *bot_pl   = "\\player_0\\+TainT\\player_1\\\xAB" "Rossi\\player_2\\+Smiley\\final\\";
			const char *mix_info = "\\hostname\\MixLobby\\mapname\\kpdm1\\numplayers\\4\\maxplayers\\16\\final\\";
			const char *mix_pl   = "\\player_0\\+TainT\\player_1\\Joyeuse\\player_2\\\xAB" "Rossi\\player_3\\hudson\\final\\";
			const char *kpd_info = "\\hostname\\KPXServer\\mapname\\kpdm1\\numplayers\\2\\numhumans\\2\\numbots\\4\\maxplayers\\16\\final\\";

			SRVL_GSInit (&g);
			SRVL_GSParse (&g, bot_info, (int)strlen (bot_info));
			CHECK (SRVL_GSHumanPlayers (&g) == 3, "before \\players\\ fallback uses numplayers");
			SRVL_GSParse (&g, bot_pl, (int)strlen (bot_pl));
			CHECK (g.seen_players == 3 && g.bot_players == 3 && g.human_players == 0 && SRVL_GSHumanPlayers (&g) == 0,
				"bot-only server shows 0 humans");

			SRVL_GSInit (&g);
			SRVL_GSParse (&g, mix_info, (int)strlen (mix_info));
			SRVL_GSParse (&g, mix_pl, (int)strlen (mix_pl));
			CHECK (SRVL_GSHumanPlayers (&g) == 2 && g.bot_players == 2, "mixed server shows 2 humans");
			// Duplicate \players\ datagram must be idempotent
			SRVL_GSParse (&g, mix_pl, (int)strlen (mix_pl));
			CHECK (g.seen_players == 4 && g.human_players == 2 && g.bot_players == 2 && SRVL_GSHumanPlayers (&g) == 2,
				"duplicate player packet idempotent");

			SRVL_GSInit (&g);
			SRVL_GSParse (&g, kpd_info, (int)strlen (kpd_info));
			CHECK (g.numhumans == 2 && g.numbots == 4 && SRVL_GSHumanPlayers (&g) == 2, "kpded2 numhumans respected directly");
		}

		SRVL_GSInit (&g);
		one = "\\hostname\\NoPort\\mapname\\q2dm1\\numplayers\\1\\maxplayers\\8\\final\\";
		SRVL_GSParse (&g, one, (int)strlen (one));
		CHECK (g.hostport == 0 && SRVL_GSGamePort (&g, 31500) == 31510 && SRVL_GSGamePort (&g, 65530) == 65530, "missing hostport falls back to query+10");

		SRVL_GSInit (&g);
		CHECK (SRVL_GSParse (&g, "\xff\xff\xff\xffinfo", 8) == -1, "an out-of-band packet is not a GameSpy reply");
		CHECK (SRVL_GSParse (&g, "\\", 1) == -1 && SRVL_GSParse (&g, "", 0) == -1 && SRVL_GSParse (&g, NULL, 5) == -1, "empty");
		one = "\\hostport\\99999\\hostname";
		CHECK (SRVL_GSParse (&g, one, (int)strlen (one)) == 1 && g.hostport == 0, "bad port ignored, cut-off key ignored");
		one = "\\hostname\\a\001b\\numplayers\\x12\\maxplayers\\-3\\bogus\\1";
		SRVL_GSParse (&g, one, (int)strlen (one));
		CHECK (!strcmp (g.hostname, "a?b") && g.numplayers == 0 && g.maxplayers == -3, "control characters and junk numbers");
		{
			static char big[SRVL_GS_MAXLEN + 10];

			memset (big, 'x', sizeof(big));
			big[0] = '\\';
			CHECK (SRVL_GSParse (&g, big, (int)sizeof(big)) == -1, "oversize datagram refused");
			memset (big, 0, sizeof(big));
			strcpy (big, "\\hostname\\");
			memset (big + 10, 'y', 2000);
			SRVL_GSInit (&g);
			SRVL_GSParse (&g, big, 2010);
			CHECK (strlen (g.hostname) == sizeof(g.hostname) - 1, "long value truncated, bounded");
		}
	}


	// ---- text fitting and rows (the Join Server list)
	{
		char	o[64];

		n = SRVL_FitText (o, sizeof(o), "short", 10, "...");
		CHECK (n == 5 && !strcmp (o, "short"), "fits: %s", o);
		n = SRVL_FitText (o, sizeof(o), "exactly ten", 11, "...");
		CHECK (n == 11 && !strcmp (o, "exactly ten"), "exact width untouched: %s", o);
		n = SRVL_FitText (o, sizeof(o), "visit www.kingpin.info for games schedule", 20, "...");
		CHECK (n == 20 && !strcmp (o, "visit www.kingpin..."), "cut with ellipsis: %s", o);
		n = SRVL_FitText (o, sizeof(o), "coop (companions wip) - kp.satori.org", 12, "...");
		CHECK (n == 12 && !strcmp (o, "coop (com..."), "12: %s", o);
		n = SRVL_FitText (o, sizeof(o), "abcdefgh", 3, "...");
		CHECK (n == 3 && !strcmp (o, "abc"), "width not above the ellipsis: plain cut: %s", o);
		n = SRVL_FitText (o, sizeof(o), "abcdefgh", 5, NULL);
		CHECK (n == 5 && !strcmp (o, "abcde"), "no ellipsis: %s", o);
		n = SRVL_FitText (o, sizeof(o), "a\001b", 10, "...");
		CHECK (!strcmp (o, "a?b"), "control chars: %s", o);
		n = SRVL_FitText (o, 6, "abcdefghij", 20, "...");
		CHECK (n == 5 && strlen (o) == 5, "never beyond the buffer: %s", o);
		n = SRVL_FitText (o, sizeof(o), "", 5, "...");
		CHECK (n == 0 && !o[0], "empty");
	}
	{
		char	name[96], map[16];
		int		num, max, found;

		found = SRVL_SplitInfo ("Newskool Classic Gangbang kpdm2  3/16", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (found && !strcmp (name, "Newskool Classic Gangbang") && !strcmp (map, "kpdm2") && num == 3 && max == 16, "split: %i|%s|%s|%i/%i", found, name, map, num, max);
		found = SRVL_SplitInfo ("coop (companions wip) - kp.satori.org sr1  0/ 8", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (found && !strcmp (name, "coop (companions wip) - kp.satori.org") && !strcmp (map, "sr1") && num == 0 && max == 8, "split 2: %s|%s", name, map);
		found = SRVL_SplitInfo ("visit www.kingpin.info for games schedule - 0/16", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (found && !strcmp (name, "visit www.kingpin.info for games schedule") && !strcmp (map, "-"), "split 3: %s|%s", name, map);
		found = SRVL_SplitInfo ("some odd reply without players", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (!found && !strcmp (name, "some odd reply without players") && !map[0] && num < 0 && max < 0, "no n/m: all name (was cut to 45 and shown whole before)");
		found = SRVL_SplitInfo ("name map 12/x", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (!found, "a bad players token is not players");
		found = SRVL_SplitInfo ("  lonely 2/4  ", name, sizeof(name), map, sizeof(map), &num, &max);
		CHECK (found && !name[0] && !strcmp (map, "lonely") && num == 2, "map and players only: %s|%s", name, map);
	}
	{
		srvl_layout_t	lay;
		char			row[SRVL_ROW_SIZE];
		int				cols, k, r;
		const char		*names[] = { "x", "Luschen Botmatch", "visit www.kingpin.info for games schedule", "coop (companions wip) - kp.satori.org",
			"Newskool Classic Gangbang", "", "a name with  double  spaces and some more words to be cut" };
		const char		*maps[] = { "-", "kpdm2", "dm_espana_v2", "", "sickre" };

		SRVL_Layout (&lay, 10);
		CHECK (lay.cols == SRVL_MIN_COLS, "minimum columns: %i", lay.cols);
		SRVL_Layout (&lay, 500);
		CHECK (lay.cols == SRVL_MAX_COLS && lay.showtype, "maximum columns, with the game type: %i", lay.cols);
		SRVL_Layout (&lay, 32);
		CHECK (!lay.showtype && lay.namew >= SRVL_MIN_NAME_W, "narrow (4:3): no game type, name %i", lay.namew);

		// every row of every width is exactly cols characters: nothing overflows, nothing pushes the next column out of line
		for (cols = 20; cols <= 100; cols++)
		{
			SRVL_Layout (&lay, cols);
			for (k = 0; k < 7; k++)
				for (r = 0; r < 5; r++)
				{
					int		p;

					for (p = -1; p <= 9999; p += (p < 0 ? 1 : 5000))
					{
						SRVL_FormatRow (row, sizeof(row), &lay, names[k], maps[r], p < 0 ? -1 : 3, p < 0 ? -1 : 16, "Monkey Mod v2.1 beta", p);
						if ((int)strlen (row) != lay.cols)
						{
							CHECK (0, "cols %i: row length %i (%s) for %s / %s", lay.cols, (int)strlen (row), row, names[k], maps[r]);
							goto rowsdone;
						}
					}
				}
		}
rowsdone:
		checks++;
		SRVL_Layout (&lay, 44);
		SRVL_FormatRow (row, sizeof(row), &lay, "visit www.kingpin.info for games schedule", "-", 0, 16, "", 25);
		CHECK (strlen (row) == 44 && strstr (row, "...") && strstr (row, " 0/16") && !strncmp (row + 40, "  25", 4), "a long name: [%s]", row);
		SRVL_FormatRow (row, sizeof(row), &lay, "Luschen Botmatch", "sickre", 4, 20, "", -1);
		CHECK (!strcmp (row, "Luschen Botmatch         sickre    4/20   --"), "a short name is padded, ping unknown: [%s]", row);
		SRVL_Layout (&lay, 64);
		SRVL_FormatRow (row, sizeof(row), &lay, "Luschen Botmatch", "sickre", 4, 20, "Botmatch.v39.5", 120);
		CHECK (strlen (row) == 64 && strstr (row, "Botmatch.v ") && !strstr (row, "Botmatch.v39.5"), "game type cut to its column: [%s]", row);
	}

	// ---- the master server: the public GameSpy list protocol, as observed from master.kingpin.info on 2026-12-03
	{
		char	val[64], ch[16], buf[300];
		const char	*greet = "\\basic\\\\secure\\TXKOAT";

		n = SRVL_GSSecKey (val, sizeof(val), "TXKOAT", "QFWxY2");
		CHECK (n == 8 && !strcmp (val, "wwke+FSs"), "validate for the observed challenge (the master accepted this answer): %s", val);
		n = SRVL_GSSecKey (val, 8, "TXKOAT", "QFWxY2");
		CHECK (n == 0, "a buffer too small is refused");
		CHECK (SRVL_GSSecKey (val, sizeof(val), "", "QFWxY2") == 0 && SRVL_GSSecKey (val, sizeof(val), "abc", "") == 0, "empty challenge or key");
		CHECK (SRVL_GSSecKey (val, sizeof(val), "ABCDEFG", "QFWxY2") == 12, "7 characters: 3 groups of 4: %s", val);

		CHECK (SRVL_MasterChallenge (greet, (int)strlen (greet), ch, sizeof(ch)) && !strcmp (ch, "TXKOAT"), "challenge: %s", ch);
		CHECK (!SRVL_MasterChallenge ("\\basic\\\\secure\\TXK", 18, ch, sizeof(ch)), "partial 3-char challenge waits for next read");
		CHECK (SRVL_MasterChallenge ("\\basic\\\\secure\\TXK\\final\\", 25, ch, sizeof(ch)) && !strcmp (ch, "TXK"), "short challenge ended by backslash accepted");
		CHECK (!SRVL_MasterChallenge ("\\basic\\", 7, ch, sizeof(ch)), "a greeting without a challenge");
		CHECK (!SRVL_MasterChallenge ("", 0, ch, sizeof(ch)) && !SRVL_MasterChallenge (NULL, 5, ch, sizeof(ch)), "empty greeting");
		CHECK (!SRVL_MasterChallenge ("\\basic\\\\secure\\", 15, ch, sizeof(ch)), "an empty challenge");

		n = SRVL_MasterHello (buf, sizeof(buf), "kingpin", "1.21", "wwke+FSs");
		CHECK (n > 0 && !strcmp (buf, "\\gamename\\kingpin\\gamever\\1.21\\location\\0\\validate\\wwke+FSs\\final\\"), "hello: %s", buf);
		n = SRVL_MasterListQuery (buf, sizeof(buf), "kingpin");
		CHECK (n > 0 && !strcmp (buf, "\\list\\\\gamename\\kingpin\\final\\"), "list query: %s", buf);
		CHECK (SRVL_MasterHello (buf, 20, "kingpin", "1.21", "x") == -1 && SRVL_MasterListQuery (buf, 10, "kingpin") == -1, "too small a buffer is refused");
	}
	{
		// the reply the master sent (the start of it, as observed), cut at the end with its terminator
		const char	*reply = "\\ip\\108.181.63.74:31501\\ip\\108.181.63.74:31500\\ip\\93.226.88.201:31500\\ip\\45.94.58.60:31509\\ip\\45.94.58.60:31509\\final\\";
		srvl_entry_t	e[8];
		int				fin;

		msgs[0] = 0;
		nmsgs = 0;
		n = SRVL_MasterParseList (reply, (int)strlen (reply), e, 8, &total, &fin, Report, NULL);
		CHECK (n == 4 && total == 4 && fin == 1, "list: %i entries, final %i", n, fin);
		CHECK (!strcmp (e[0].text, "108.181.63.74:31501") && !strcmp (e[3].text, "45.94.58.60:31509"), "entries in order");
		CHECK (nmsgs == 1, "the repeated address is reported once: %s", msgs);

		fin = 7;
		reply = "\\ip\\1.2.3.4:31500\\ip\\5.6.7.8:31500";
		n = SRVL_MasterParseList (reply, (int)strlen (reply), e, 8, &total, &fin, Report, NULL);
		CHECK (n == 2 && fin == 0, "a reply cut off before \\final\\ says so (%i entries, final %i)", n, fin);

		msgs[0] = 0;
		nmsgs = 0;
		reply = "\\queryid\\1.1\\ip\\1.2.3.4\\ip\\999.1.1.1:5\\ip\\\\ip\\ok.example.com:31500\\ip\\x y:1\\junk\\z\\ip\\9.9.9.9:0\\ip\\10.20.30.40:31500\\final\\";
		n = SRVL_MasterParseList (reply, (int)strlen (reply), e, 8, &total, &fin, Report, NULL);
		CHECK (n == 1 && !strcmp (e[0].text, "10.20.30.40:31500") && fin == 1, "only IPv4:port accepted, hostname & bad entries skipped: %i", n);
		CHECK (nmsgs == 6 && strstr (msgs, "host name"), "each bad entry (including hostname) is reported: %i\n%s", nmsgs, msgs);

		// 64-char and 71-char values must be refused without overflowing srvl_entry_t.text[64]
		{
			char	longreply[256];
			char	a64[65], a71[72];
			memset (a64, '1', 64); a64[64] = 0;
			memset (a71, '2', 71); a71[71] = 0;
			sprintf (longreply, "\\ip\\%s\\ip\\%s\\ip\\1.2.3.4:31500\\final\\", a64, a71);
			msgs[0] = 0;
			nmsgs = 0;
			memset (e, 0x5a, sizeof(e));
			n = SRVL_MasterParseList (longreply, (int)strlen (longreply), e, 8, &total, &fin, Report, NULL);
			CHECK (n == 1 && !strcmp (e[0].text, "1.2.3.4:31500") && nmsgs == 2 && fin == 1, "64/71-char addresses refused safely (%i, msgs=%i)", n, nmsgs);
		}

		n = SRVL_MasterParseList ("not a list", 10, e, 8, &total, &fin, NULL, NULL);
		CHECK (n == 0 && fin == 0, "not a list");
		n = SRVL_MasterParseList ("\\final\\", 7, e, 8, &total, &fin, NULL, NULL);
		CHECK (n == 0 && fin == 1, "an empty list that is complete");
		n = SRVL_MasterParseList ("\\ip\\1.1.1.1:1\\ip\\2.2.2.2:2\\ip\\3.3.3.3:3\\final\\", 41, e, 2, &total, &fin, NULL, NULL);
		CHECK (n == 2 && total == 3, "more than maxout: stored %i, counted %i", n, total);
	}
	{
		char	host[64], text[512];
		int		port;
		srvl_entry_t	in[3], out[8];
		int		len;

		CHECK (SRVL_SplitHostPort ("master.kingpin.info", host, sizeof(host), &port, 28900) && !strcmp (host, "master.kingpin.info") && port == 28900, "default port");
		CHECK (SRVL_SplitHostPort ("m.example.com:1234", host, sizeof(host), &port, 28900) && !strcmp (host, "m.example.com") && port == 1234, "port given");
		CHECK (!SRVL_SplitHostPort ("", host, sizeof(host), &port, 28900) && !SRVL_SplitHostPort (":5", host, sizeof(host), &port, 28900), "empty");
		CHECK (!SRVL_SplitHostPort ("a:0", host, sizeof(host), &port, 1) && !SRVL_SplitHostPort ("a:70000", host, sizeof(host), &port, 1) && !SRVL_SplitHostPort ("a:x", host, sizeof(host), &port, 1)
			&& !SRVL_SplitHostPort ("a b", host, sizeof(host), &port, 1) && !SRVL_SplitHostPort ("a:", host, sizeof(host), &port, 1), "bad specs");

		// what the game writes to servers.txt reads back the same through the servers.txt parser
		strcpy (in[0].text, "108.181.63.74:31501");
		strcpy (in[1].text, "45.94.58.60:31500");
		strcpy (in[2].text, "host.example.com:31500");
		len = SRVL_FormatList (text, sizeof(text), in, 3, "master.kingpin.info");
		CHECK (len > 0 && text[0] == '/' && strstr (text, "master.kingpin.info"), "list text has a header comment");
		n = SRVL_Parse (text, len, out, 8, &total, NULL, NULL);
		CHECK (n == 3 && !strcmp (out[0].text, in[0].text) && !strcmp (out[2].text, in[2].text), "written list parses back: %i", n);
		CHECK (SRVL_FormatList (text, 30, in, 3, "x") == -1, "too small a buffer is refused");
	}

	printf ("%i checks, %i failures\n", checks, failures);
	return failures ? 1 : 0;
}
