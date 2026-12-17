/*
 * modbinds_test.c: Deterministic offline round-trip unit test for per-mod user
 * keybind persistence (src/engine/client/cl_modbinds.c).
 *
 * Reproduces the exact user workflow:
 *   1. Launch kingpin_kpx in main (with main binds + main/autoexec.cfg).
 *   2. Connect to a Crash server (FS_SetGamedir("crash") + crash/autoexec.cfg).
 *   3. Rebind Kick (+kick), Quicknade (quicknade), and Scope (scope) in Crash.
 *   4. Quit (flush + clear all in-memory state).
 *   5. Relaunch in main -> verify main binds are unpolluted.
 *   6. Reconnect to Crash -> crash/autoexec.cfg + server-stuffed pak.cfg run ->
 *      verify ALL user Crash binds persist and survive autoexec.cfg & pak.cfg!
 *   7. Also tests explicit Backspace clear, direct +set game crash parity,
 *      legacy main->crash migration, and multi-mod isolation (crash vs mmod).
 */
#include "cl_modbinds.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <strings.h>
#include <unistd.h>
#define _stricmp strcasecmp
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fprintf(stderr, "\n"); \
	} \
} while (0)

#define K_MOUSE1	200
#define K_MOUSE4	203
#define K_F2		136
#define K_F3		137

static int mock_str_to_key (const char *s)
{
	if (!s || !s[0]) return -1;
	if (!s[1] && (unsigned char)s[0] > 32 && (unsigned char)s[0] < 127)
		return tolower ((unsigned char)s[0]);
	if (_stricmp (s, "MOUSE1") == 0) return K_MOUSE1;
	if (_stricmp (s, "MOUSE4") == 0) return K_MOUSE4;
	if (_stricmp (s, "F2") == 0) return K_F2;
	if (_stricmp (s, "F3") == 0) return K_F3;
	return -1;
}

static const char *mock_key_to_str (int k)
{
	static char buf[2];
	if (k > 32 && k < 127)
	{
		buf[0] = (char)k;
		buf[1] = 0;
		return buf;
	}
	if (k == K_MOUSE1) return "MOUSE1";
	if (k == K_MOUSE4) return "MOUSE4";
	if (k == K_F2) return "F2";
	if (k == K_F3) return "F3";
	return "<UNKNOWN>";
}

/* Simulated live engine binding state */
typedef struct
{
	char			*live[256];
	char			*startup[256];
	int				startup_saved;
	int				remote_mod;
	kp_modbinds_t	mb;
} sim_client_t;

static char *sim_dup (const char *s)
{
	size_t n;
	char *p;
	if (!s || !s[0]) return NULL;
	n = strlen (s) + 1;
	p = (char *)malloc (n);
	if (p) memcpy (p, s, n);
	return p;
}

static void sim_init (sim_client_t *c)
{
	memset (c, 0, sizeof(*c));
	KP_ModBinds_Init (&c->mb);
}

static void sim_free (sim_client_t *c)
{
	int i;
	for (i = 0; i < 256; i++)
	{
		free (c->live[i]);
		free (c->startup[i]);
	}
	KP_ModBinds_Reset (&c->mb);
	memset (c, 0, sizeof(*c));
}

static void sim_set_transient (sim_client_t *c, int k, const char *cmd)
{
	if (k < 0 || k >= 256) return;
	free (c->live[k]);
	c->live[k] = sim_dup (cmd);
}

static void sim_set_user (sim_client_t *c, int k, const char *cmd)
{
	sim_set_transient (c, k, cmd);
	if (c->remote_mod)
	{
		KP_ModBinds_RecordBind (&c->mb, k, cmd);
	}
	else
	{
		if (c->startup_saved)
		{
			free (c->startup[k]);
			c->startup[k] = sim_dup (cmd);
		}
		if (c->mb.mod_name[0])
			KP_ModBinds_RecordBind (&c->mb, k, cmd);
	}
}

static void sim_set_server (sim_client_t *c, int k, const char *cmd)
{
	if (c->mb.mod_name[0] && KP_ModBinds_BlocksServerBind (&c->mb, k, cmd))
		return;
	if (k == 'g' && c->live['g'] && KP_ModBinds_CrashCmdBit (c->live['g']) == KP_CRASH_BIT_QUICKNADE
		&& cmd && _stricmp (cmd, "use projectile") == 0)
		return;
	sim_set_transient (c, k, cmd);
}

static void sim_save_startup (sim_client_t *c)
{
	int i;
	if (c->startup_saved) return;
	for (i = 0; i < 256; i++)
		c->startup[i] = sim_dup (c->live[i]);
	c->startup_saved = 1;
}

static void sim_restore_startup (sim_client_t *c, int discard)
{
	int i;
	if (!c->startup_saved) return;
	for (i = 0; i < 256; i++)
	{
		sim_set_transient (c, i, c->startup[i]);
		if (discard)
		{
			free (c->startup[i]);
			c->startup[i] = NULL;
		}
	}
	if (discard) c->startup_saved = 0;
}

static int sim_any_bound_bit (const sim_client_t *c, unsigned int bit)
{
	int i;
	for (i = 0; i < 256; i++)
		if (c->live[i] && KP_ModBinds_CrashCmdBit (c->live[i]) == bit)
			return 1;
	return 0;
}

static void sim_apply_crash_defaults (sim_client_t *c)
{
	const struct { int k; const char *cmd; unsigned int bit; const char *stock; } defs[3] = {
		{ 'q', "+kick",     KP_CRASH_BIT_KICK,      "key2" },
		{ 'z', "scope",     KP_CRASH_BIT_SCOPE,     NULL },
		{ 'g', "quicknade", KP_CRASH_BIT_QUICKNADE, "use projectile" }
	};
	int i;
	for (i = 0; i < 3; i++)
	{
		const char *cur = c->live[defs[i].k];
		if (KP_ModBinds_IsCrashBitCleared (&c->mb, defs[i].bit)) continue;
		if (sim_any_bound_bit (c, defs[i].bit)) continue;
		if (KP_ModBinds_IsKeyProtected (&c->mb, defs[i].k)) continue;
		if (cur && cur[0] && (!defs[i].stock || _stricmp (cur, defs[i].stock) != 0)
			&& _stricmp (cur, "holster") != 0)
			continue;
		sim_set_transient (c, defs[i].k, defs[i].cmd);
	}
}

/* Simulates connecting from main -> Crash server (autoexec.cfg + cl_apply_mod_binds + pak.cfg) */
static void sim_connect_crash (sim_client_t *c, const char *root_dir, int with_joybinds)
{
	int i;
	sim_save_startup (c);
	c->remote_mod = 1;
	KP_ModBinds_Reset (&c->mb);
	sim_restore_startup (c, 0);

	/* 1. crash/autoexec.cfg executes as server stufftext BEFORE cl_apply_mod_binds */
	sim_set_server (c, '4', "use automatic");
	sim_set_server (c, '5', "use rifle");
	sim_set_server (c, '6', "use projectile");
	sim_set_server (c, 'g', "use projectile");
	sim_set_server (c, K_F2, "radio");
	sim_set_server (c, K_F3, "radiomenu");
	if (with_joybinds)
	{
		sim_set_server (c, 'q', "use defuse;wait;use bomb");
		sim_set_server (c, 'g', "use bomb;wait;use defuse");
	}

	/* 2. cl_apply_mod_binds runs AFTER autoexec.cfg */
	KP_ModBinds_Load (&c->mb, "crash", root_dir, root_dir, mock_str_to_key);
	if (!c->mb.loaded_from_file)
		KP_ModBinds_SeedFromLegacyStartup (&c->mb, c->startup);
	for (i = 0; i < 256; i++)
	{
		if (c->mb.state[i] == KP_MODBINDS_BIND && c->mb.cmd[i])
			sim_set_transient (c, i, c->mb.cmd[i]);
		else if (c->mb.state[i] == KP_MODBINDS_UNBIND)
			sim_set_transient (c, i, "");
	}
	sim_apply_crash_defaults (c);

	/* 3. Server stuffs "exec pak.cfg" slightly after connect */
	sim_set_server (c, 'z', "scope");
	sim_set_server (c, '4', "use automatic");
	sim_set_server (c, 'g', "use projectile");
	sim_set_server (c, 'f', "server_clobber_attempt");
}

static void sim_relocate_cmd (sim_client_t *c, const char *cmd)
{
	int i;
	for (i = 0; i < 256; i++)
	{
		if (c->live[i] && _stricmp (c->live[i], cmd) == 0)
		{
			if (!c->remote_mod)
			{
				sim_set_user (c, i, "");
			}
			else if (c->startup_saved && c->startup[i] && c->startup[i][0]
				&& _stricmp (c->startup[i], cmd) != 0)
			{
				KP_ModBinds_ClearKeyOverride (&c->mb, i);
				sim_set_transient (c, i, c->startup[i]);
			}
			else if (c->startup_saved && c->startup[i] && c->startup[i][0]
				&& _stricmp (c->startup[i], cmd) == 0)
			{
				sim_set_user (c, i, "");
			}
			else
			{
				KP_ModBinds_ClearKeyOverride (&c->mb, i);
				sim_set_transient (c, i, "");
			}
		}
	}
}

static void sim_unbind_cmd (sim_client_t *c, const char *cmd)
{
	int i;
	for (i = 0; i < 256; i++)
		if (c->live[i] && _stricmp (c->live[i], cmd) == 0)
			sim_set_user (c, i, "");
}

static int str_eq (const char *a, const char *b)
{
	if (!a && !b) return 1;
	if (!a || !b) return 0;
	return _stricmp (a, b) == 0;
}

static void cleanup_dir (const char *root)
{
	char p[512];
	snprintf (p, sizeof(p), "%s/crash/kpx_binds.cfg", root); remove (p);
	snprintf (p, sizeof(p), "%s/crash/kpx_binds.cfg.bak", root); remove (p);
	snprintf (p, sizeof(p), "%s/mmod/kpx_binds.cfg", root); remove (p);
	snprintf (p, sizeof(p), "%s/mmod/kpx_binds.cfg.bak", root); remove (p);
}

int main (void)
{
	const char *root = "modbinds_test_tmp";
	sim_client_t c;

	cleanup_dir (root);

	/* =========================================================================
	 * Test 1: Exact user repro
	 *   main -> connect(crash) -> rebind kick/quicknade/scope -> quit ->
	 *   relaunch(main) -> reconnect(crash) [with crash/autoexec.cfg + joybinds + pak.cfg]
	 * ========================================================================= */
	sim_init (&c);
	sim_set_user (&c, 'f', "flashlight");
	sim_set_user (&c, 'q', "key2");
	sim_set_user (&c, 'g', "holster");
	sim_set_user (&c, 'z', "weapprev");
	sim_set_user (&c, '4', "use tommygun");
	sim_set_user (&c, K_MOUSE4, "setsnipe");

	/* Connect to Crash from main (first time, no crash/kpx_binds.cfg yet) */
	sim_connect_crash (&c, root, 0);
	CHECK(str_eq (c.live['q'], "+kick"), "initial Crash default seeded q -> +kick");
	CHECK(str_eq (c.live['g'], "quicknade"), "initial Crash default seeded g -> quicknade (overrode autoexec use projectile)");
	CHECK(str_eq (c.live['4'], "use automatic"), "Crash autoexec weapon bind 4 applied");

	/* User opens Options -> Customize Controls in Crash and rebinds:
	 *   kick -> MOUSE4, quicknade -> g, scope -> x */
	sim_relocate_cmd (&c, "+kick");
	sim_set_user (&c, K_MOUSE4, "+kick");
	sim_relocate_cmd (&c, "quicknade");
	sim_set_user (&c, 'g', "quicknade");
	sim_relocate_cmd (&c, "scope");
	sim_set_user (&c, 'x', "scope");
	CHECK(KP_ModBinds_Save (&c.mb, mock_key_to_str) == 1, "saved crash/kpx_binds.cfg");

	/* Main startup binds must NOT be polluted by Crash edits */
	CHECK(str_eq (c.startup['f'], "flashlight"), "main startup f still flashlight");
	CHECK(str_eq (c.startup['q'], "key2"), "main startup q still key2");
	CHECK(str_eq (c.startup['g'], "holster"), "main startup g still holster");
	CHECK(str_eq (c.startup[K_MOUSE4], "setsnipe"), "main startup MOUSE4 still setsnipe");

	/* Quit kingpin_kpx completely */
	sim_restore_startup (&c, 1);
	sim_free (&c);

	/* Relaunch kingpin_kpx in main (even with joybinds overwriting q/g in main!) */
	sim_init (&c);
	sim_set_user (&c, 'f', "flashlight");
	sim_set_user (&c, 'q', "use defuse;wait;use bomb");
	sim_set_user (&c, 'g', "use bomb;wait;use defuse");
	sim_set_user (&c, 'z', "weapprev");
	sim_set_user (&c, '4', "use tommygun");
	sim_set_user (&c, K_MOUSE4, "setsnipe");

	/* Reconnect to Boiler Room Crash server (with autoexec.cfg + joybinds.cfg + pak.cfg) */
	sim_connect_crash (&c, root, 1);

	CHECK(str_eq (c.live[K_MOUSE4], "+kick"), "persisted MOUSE4 -> +kick survived restart + autoexec + pak.cfg");
	CHECK(str_eq (c.live['g'], "quicknade"), "persisted g -> quicknade survived autoexec use projectile + joybinds");
	CHECK(str_eq (c.live['x'], "scope"), "persisted x -> scope survived restart");
	CHECK(str_eq (c.live['q'], "use defuse;wait;use bomb"), "relocating default +kick off q restored q cleanly without stranding unbind");
	CHECK(str_eq (c.live['z'], "weapprev"), "pak.cfg bind z scope blocked and z preserved weapprev because user moved scope to x");
	CHECK(str_eq (c.live['4'], "use automatic"), "non-overridden Crash weapon bind 4 still works");
	CHECK(str_eq (c.live['f'], "server_clobber_attempt") || str_eq (c.live['f'], "flashlight"), "unprotected f handled normally");

	/* Now bind kick to f too -> verify server pak.cfg cannot clobber user-bound f */
	sim_relocate_cmd (&c, "+kick");
	sim_set_user (&c, 'f', "+kick");
	CHECK(KP_ModBinds_Save (&c.mb, mock_key_to_str) == 1, "re-saved crash/kpx_binds.cfg with f -> +kick");
	sim_free (&c);

	sim_init (&c);
	sim_set_user (&c, 'f', "flashlight");
	sim_set_user (&c, 'z', "weapprev");
	sim_set_user (&c, K_MOUSE4, "setsnipe");
	sim_connect_crash (&c, root, 1);
	CHECK(str_eq (c.live['f'], "+kick"), "user-bound f -> +kick blocks server_clobber_attempt");
	CHECK(str_eq (c.live[K_MOUSE4], "setsnipe"), "moving +kick from MOUSE4 to f restored MOUSE4 -> setsnipe");
	CHECK(str_eq (c.startup['f'], "flashlight"), "main f remains flashlight while playing Crash");

	/* =========================================================================
	 * Test 2: Explicit Backspace clear of quicknade does NOT get resurrected
	 * ========================================================================= */
	sim_unbind_cmd (&c, "quicknade");
	KP_ModBinds_MarkCrashCmdCleared (&c.mb, "quicknade");
	CHECK(KP_ModBinds_Save (&c.mb, mock_key_to_str) == 1, "saved cleared_crash mask");
	sim_free (&c);

	sim_init (&c);
	sim_set_user (&c, 'g', "holster");
	sim_connect_crash (&c, root, 0);
	CHECK(c.live['g'] == NULL, "explicitly cleared quicknade stays unbound across restart + reconnect");

	/* =========================================================================
	 * Test 3: Legacy migration (main/kpx_config.cfg already has Crash binds,
	 *         no crash/kpx_binds.cfg yet) preserves them over crash/autoexec.cfg
	 * ========================================================================= */
	sim_free (&c);
	cleanup_dir (root);
	sim_init (&c);
	sim_set_user (&c, 'q', "+kick");
	sim_set_user (&c, 'g', "quicknade");
	sim_set_user (&c, 'x', "scope");
	sim_set_user (&c, 'z', "weapprev");
	sim_connect_crash (&c, root, 1);
	CHECK(str_eq (c.live['q'], "+kick"), "legacy main q -> +kick preserved over crash/autoexec + joybinds");
	CHECK(str_eq (c.live['g'], "quicknade"), "legacy main g -> quicknade preserved over crash/autoexec + joybinds");
	CHECK(str_eq (c.live['x'], "scope"), "legacy main x -> scope preserved");
	CHECK(str_eq (c.live['z'], "weapprev"), "pak.cfg bind z scope blocked when legacy main had x -> scope");

	/* =========================================================================
	 * Test 4: Direct +set game crash parity & multi-mod isolation (crash vs mmod)
	 * ========================================================================= */
	sim_set_user (&c, 'v', "quicknade");
	CHECK(KP_ModBinds_Save (&c.mb, mock_key_to_str) == 1, "saved v -> quicknade in crash");
	sim_free (&c);

	/* Direct launch in mmod must NOT load crash/kpx_binds.cfg */
	sim_init (&c);
	CHECK(KP_ModBinds_Load (&c.mb, "mmod", root, root, mock_str_to_key) == 0, "mmod has no kpx_binds.cfg");
	CHECK(c.mb.state['v'] == KP_MODBINDS_NONE, "crash binds do not leak into mmod");
	/* Direct launch in crash DOES load crash/kpx_binds.cfg */
	CHECK(KP_ModBinds_Load (&c.mb, "crash", root, root, mock_str_to_key) == 1, "direct +set game crash loads kpx_binds.cfg");
	CHECK(c.mb.state['v'] == KP_MODBINDS_BIND && str_eq (c.mb.cmd['v'], "quicknade"),
		"direct +set game crash sees v -> quicknade saved from main->crash session");
	sim_free (&c);

	/* Cleanup */
	cleanup_dir (root);
#ifdef _WIN32
	_rmdir ("modbinds_test_tmp/crash");
	_rmdir ("modbinds_test_tmp/mmod");
	_rmdir ("modbinds_test_tmp");
#endif

	if (g_fails == 0)
	{
		printf ("modbinds_test: ALL PASSED (%d checks)\n", g_checks);
		return 0;
	}
	fprintf (stderr, "modbinds_test: %d FAILURE(S) out of %d checks\n", g_fails, g_checks);
	return 1;
}
