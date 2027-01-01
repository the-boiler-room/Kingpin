/*
 * modswitch_test.c: Offline regression suite linking directly against the real
 * engine filesystem, cvar, and command buffer (files.c, cvar.c, cmd.c, q_shared.c).
 *
 * Verifies remote mod auto-selection & pak mounting (e.g. main -> crash_xmas):
 *   1. Clean main -> crash_xmas auto-switch runs pak.cfg -> crash_xmas.run -> cxv=5.
 *   2. User checking another game mod (e.g. crash) in kp_packdirs cannot shadow
 *      a remote non-KPX server's mod (crash_xmas), while pure packs/* asset packs
 *      stay mounted below the remote mod and local kp_packdirs restore on disconnect.
 *   3. Auto-downloaded pak1.pak (.dl marker) mounted via FS_MountDownloadedPak wins
 *      for server-stuffed exec pak.cfg / crash_xmas.run even if main/ or packs/* has
 *      a non-downloaded pak.cfg, while local exec default.cfg cannot be hijacked.
 *   4. kpded2 ClientLoadNewPAK ("game -") resets cleanly to main without creating
 *      a bogus "-" directory or writing "-/kpx_config.cfg".
 *   5. CVAR_LATCH stale latched_string does not cause UAF or skip FS_SetGamedir("crash_xmas")
 *      after Com_ServerState() returns to 0.
 *   6. Same-gamedir remote connect (crash with kp_packdirs="crash_xmas") isolates
 *      the remote mod cleanly via FS_SetRemoteModActive(true, true).
 */
#include "qcommon.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define MKDIR(p) _mkdir (p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir ((p), 0755)
#endif

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, ...) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf (stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
		fprintf (stderr, __VA_ARGS__); \
		fprintf (stderr, "\n"); \
	} \
} while (0)

/* ---- Engine stubs for files.c / cvar.c / cmd.c ---- */
static int	g_server_state = 0;
static char	g_last_forwarded[512];
static char	g_last_echo[512];
static int g_config_write_count = 0;
static char g_last_config_gamedir[MAX_OSPATH];
static char g_stub_logdir[MAX_OSPATH];
static int g_set_logdir_calls = 0;

int Com_ServerState (void) { return g_server_state; }
int COM_Argc (void) { return 0; }
char *COM_Argv (int arg) { (void)arg; return ""; }
void COM_ClearArgv (int arg) { (void)arg; }
unsigned Com_BlockChecksum (void *buffer, int length) { (void)buffer; (void)length; return 0; }
void CM_SourcesChanged (void) {}

void *Z_Malloc (int size)
{
	void *p = calloc (1, (size_t)(size > 0 ? size : 1));
	if (!p) abort ();
	return p;
}

void Z_Free (void *ptr)
{
	free (ptr);
}

char *CopyString (char *in)
{
	size_t n = strlen (in) + 1;
	char *out = (char *)Z_Malloc ((int)n);
	memcpy (out, in, n);
	return out;
}

void SZ_Init (sizebuf_t *buf, byte *data, int length)
{
	memset (buf, 0, sizeof(*buf));
	buf->data = data;
	buf->maxsize = length;
}

void SZ_Clear (sizebuf_t *buf)
{
	buf->cursize = 0;
	buf->overflowed = false;
}

void *SZ_GetSpace (sizebuf_t *buf, int length)
{
	void *data;
	if (buf->cursize + length > buf->maxsize)
	{
		buf->overflowed = true;
		SZ_Clear (buf);
	}
	data = buf->data + buf->cursize;
	buf->cursize += length;
	return data;
}

void SZ_Write (sizebuf_t *buf, void *data, int length)
{
	memcpy (SZ_GetSpace (buf, length), data, (size_t)length);
}

void Com_Printf (char *fmt, ...) { (void)fmt; }
void Com_DPrintf (char *fmt, ...) { (void)fmt; }
void Com_PrintfArea (int area, char *fmt, ...) { (void)area; (void)fmt; }
void Com_DPrintfArea (int area, char *fmt, ...) { (void)area; (void)fmt; }
void Com_PrintfEx (int area, int level, int flags, char *fmt, ...) { (void)area; (void)level; (void)flags; (void)fmt; }
unsigned char kplog_max[LA_NUM];
void KPLog_Event (int area, int level, const char *name, const char *fmt, ...) { (void)area; (void)level; (void)name; (void)fmt; }
int KPLog_Enabled (int area, int level) { (void)area; (void)level; return 0; }
const char *KPLog_Q (const char *s) { return s ? s : ""; }

void Com_Error (int code, char *fmt, ...)
{
	va_list ap;
	fprintf (stderr, "FATAL Com_Error(%d): ", code);
	va_start (ap, fmt);
	vfprintf (stderr, fmt, ap);
	va_end (ap);
	fprintf (stderr, "\n");
	exit (2);
}

void Sys_Error (char *error, ...)
{
	va_list ap;
	fprintf (stderr, "FATAL Sys_Error: ");
	va_start (ap, error);
	vfprintf (stderr, error, ap);
	va_end (ap);
	fprintf (stderr, "\n");
	exit (2);
}

void Sys_Mkdir (char *path) { MKDIR (path); }
qboolean Sys_FileExists (const char *path)
{
	struct stat st;
	return (path && stat (path, &st) == 0) ? true : false;
}
qboolean Sys_CasePath (char *path, int keep) { (void)path; (void)keep; return false; }
const char *Sys_HomeDir (void) { return ""; }
const char *Sys_LogDir (void) { return g_stub_logdir[0] ? g_stub_logdir : "."; }
void Sys_SetLogDir (const char *dir)
{
	g_set_logdir_calls++;
	if (!dir)
	{
		g_stub_logdir[0] = 0;
		return;
	}
	strncpy (g_stub_logdir, dir, sizeof(g_stub_logdir) - 1);
	g_stub_logdir[sizeof(g_stub_logdir) - 1] = 0;
}
static int g_sec10_mod_ae_seen = 0;
static int g_sec10_from_server_seen = 0;

static void Mock_ModAutoexecBegin_f (void)
{
	if (Cmd_LocalOnly ("cl_mod_autoexec_begin"))
		return;
	fs_mod_autoexec_active = true;
}

static void Mock_ModAutoexecEnd_f (void)
{
	if (Cmd_LocalOnly ("cl_mod_autoexec_end"))
		return;
	fs_mod_autoexec_active = false;
}

static void Mock_CheckLocal_f (void)
{
	if (fs_mod_autoexec_active)
		g_sec10_mod_ae_seen++;
	if (Cmd_FromServer ())
		g_sec10_from_server_seen++;
}

FILE *Sys_FOpenShared (const char *path, const char *mode) { return fopen (path, mode); }
char *Sys_FindFirst (char *path, unsigned musthave, unsigned canthave)
{
	(void)musthave; (void)canthave;
	if (path && !strchr (path, '*') && !strchr (path, '?') && Sys_FileExists (path))
		return path;
	return NULL;
}
char *Sys_FindNext (unsigned musthave, unsigned canthave) { (void)musthave; (void)canthave; return NULL; }
void Sys_FindClose (void) {}

void CDAudio_Stop (void) {}
void SCR_UpdateScreen (void) {}
void S_AsyncWait (void) {}
void CL_GamedirChange (void) {}
void CL_SearchPathsChanged (void) {}
void CL_WriteConfiguration (void)
{
	g_config_write_count++;
	strncpy (g_last_config_gamedir, FS_Gamedir (), sizeof(g_last_config_gamedir) - 1);
	g_last_config_gamedir[sizeof(g_last_config_gamedir) - 1] = 0;
}

qboolean cl_config_loaded = false;
qboolean userinfo_modified = false;
void (*cvar_archive_hook)(const char *name, const char *value, qboolean from_server) = NULL;

void KP_Vote_ParseEntLump (const char *ents, int len, char *out_title, int title_size, int *out_flags)
{
	(void)ents; (void)len;
	if (out_title && title_size > 0) out_title[0] = 0;
	if (out_flags) *out_flags = 0;
}

void Cmd_ForwardToServer (void)
{
	if (Cmd_Argc () > 1)
		snprintf (g_last_forwarded, sizeof(g_last_forwarded), "%s %s", Cmd_Argv (0), Cmd_Args ());
	else
		snprintf (g_last_forwarded, sizeof(g_last_forwarded), "%s", Cmd_Argv (0));
}

static void Mock_CaptureEcho_f (void)
{
	snprintf (g_last_echo, sizeof(g_last_echo), "%s", Cmd_Args ());
}

/* ---- Helpers to build real Quake2/Kingpin PACK files ---- */
typedef struct
{
	const char	*name;
	const char	*data;
} pak_entry_t;

static int write_pak (const char *path, const pak_entry_t *entries, int count)
{
	FILE		*f;
	dpackheader_t hdr;
	dpackfile_t	dir[16];
	int			i, ofs;

	if (count > 16)
		return 0;
	f = fopen (path, "wb");
	if (!f)
		return 0;

	memset (&hdr, 0, sizeof(hdr));
	fwrite (&hdr, 1, sizeof(hdr), f);
	ofs = (int)sizeof(hdr);

	for (i = 0; i < count; i++)
	{
		int len = (int)strlen (entries[i].data);
		memset (&dir[i], 0, sizeof(dir[i]));
		strncpy (dir[i].name, entries[i].name, sizeof(dir[i].name) - 1);
		dir[i].filepos = ofs;
		dir[i].filelen = len;
		fwrite (entries[i].data, 1, (size_t)len, f);
		ofs += len;
	}

	fwrite (dir, sizeof(dpackfile_t), (size_t)count, f);

	hdr.ident = IDPAKHEADER;
	hdr.dirofs = ofs;
	hdr.dirlen = count * (int)sizeof(dpackfile_t);
	fseek (f, 0, SEEK_SET);
	fwrite (&hdr, 1, sizeof(hdr), f);
	fclose (f);
	return 1;
}

static int write_text (const char *path, const char *text)
{
	FILE *f = fopen (path, "wb");
	if (!f) return 0;
	fwrite (text, 1, strlen (text), f);
	fclose (f);
	return 1;
}

static void remove_tree_best_effort (const char *root)
{
	char cmd[MAX_OSPATH + 64];
#ifdef _WIN32
	char winpath[MAX_OSPATH];
	int i;
	strncpy (winpath, root, sizeof(winpath) - 1);
	winpath[sizeof(winpath) - 1] = 0;
	for (i = 0; winpath[i]; i++)
		if (winpath[i] == '/') winpath[i] = '\\';
	snprintf (cmd, sizeof(cmd), "rmdir /s /q \"%s\" >nul 2>&1", winpath);
#else
	snprintf (cmd, sizeof(cmd), "rm -rf \"%s\" >/dev/null 2>&1", root);
#endif
	system (cmd);
}

static void run_server_stuff (const char *text)
{
	g_last_forwarded[0] = 0;
	Cbuf_AddStuffText (text);
	Cbuf_Execute ();
}

int main (void)
{
	char		root[MAX_OSPATH];
	char		path[MAX_OSPATH + 64];
	char		xmas_pak[MAX_OSPATH + 64];
	char		*buf = NULL;
	int			len;
	qboolean	fromserver = false;

	Swap_Init ();
	Cbuf_Init ();
	Cmd_Init ();
	Cvar_Init ();
	Cmd_AddCommand ("mark", Mock_CaptureEcho_f);
	Cmd_AddCommand ("cl_mod_autoexec_begin", Mock_ModAutoexecBegin_f);
	Cmd_AddCommand ("cl_mod_autoexec_end", Mock_ModAutoexecEnd_f);
	Cmd_AddCommand ("check_local", Mock_CheckLocal_f);

#ifdef _WIN32
	{
		char tdir[MAX_PATH];
		DWORD tn = GetTempPathA ((DWORD)sizeof(tdir), tdir);
		if (tn > 0 && tn < 72)
		{
			size_t k;
			for (k = 0; k < (size_t)tn; k++)
				if (tdir[k] == '\\') tdir[k] = '/';
			while (tn > 0 && tdir[tn - 1] == '/')
				tdir[--tn] = 0;
			snprintf (root, sizeof(root), "%s/kpx_msw_%lu", tdir, (unsigned long)GetCurrentProcessId ());
		}
		else
		{
			snprintf (root, sizeof(root), "./tmp_modswitch_%lu", (unsigned long)GetCurrentProcessId ());
		}
	}
#else
	snprintf (root, sizeof(root), "/tmp/kpx_msw_%d", (int)getpid ());
#endif
	remove_tree_best_effort (root);

	MKDIR (root);
	snprintf (path, sizeof(path), "%s/main", root); MKDIR (path);
	snprintf (path, sizeof(path), "%s/crash", root); MKDIR (path);
	snprintf (path, sizeof(path), "%s/crash_xmas", root); MKDIR (path);
	snprintf (path, sizeof(path), "%s/packs", root); MKDIR (path);
	snprintf (path, sizeof(path), "%s/packs/hd", root); MKDIR (path);

	{
		static const pak_entry_t main_pak[] = {
			{ "default.cfg", "mark MAIN_DEFAULT\n" },
			{ "textures/shared.tga", "MAIN_TEX" }
		};
		static const pak_entry_t crash_pak[] = {
			{ "pak.cfg", "exec crash.mod\r\nbind z \"scope\"\r\n" },
			{ "crash.mod", "set cv \"6\"\r\n" },
			{ "textures/crash_only.tga", "CRASH_ONLY" }
		};
		static const pak_entry_t xmas_entries[] = {
			{ "pak.cfg", "exec crash_xmas.run\r\nbind z \"scope\"\r\n" },
			{ "crash_xmas.run", "set cxv \"5\"\r\n" },
			{ "default.cfg", "mark HIJACKED_DEFAULT\n" },
			{ "textures/shared.tga", "XMAS_TEX" }
		};
		static const pak_entry_t hd_entries[] = {
			{ "pak.cfg", "set cxv \"WRONG_PACK\"\r\n" },
			{ "textures/shared.tga", "HD_TEX" },
			{ "textures/hd_only.tga", "HD_ONLY" }
		};

		snprintf (path, sizeof(path), "%s/main/pak0.pak", root);
		CHECK (write_pak (path, main_pak, 2), "wrote main/pak0.pak");
		snprintf (path, sizeof(path), "%s/crash/pak1.pak", root);
		CHECK (write_pak (path, crash_pak, 3), "wrote crash/pak1.pak");
		snprintf (xmas_pak, sizeof(xmas_pak), "%s/crash_xmas/pak1.pak", root);
		CHECK (write_pak (xmas_pak, xmas_entries, 4), "wrote crash_xmas/pak1.pak");
		snprintf (path, sizeof(path), "%s/packs/hd/pak0.pak", root);
		CHECK (write_pak (path, hd_entries, 3), "wrote packs/hd/pak0.pak");
	}

	char orig_cwd[MAX_OSPATH];
	int have_orig_cwd = 0;

#ifdef _WIN32
	if (_getcwd (orig_cwd, sizeof(orig_cwd)))
		have_orig_cwd = 1;
#else
	if (getcwd (orig_cwd, sizeof(orig_cwd)))
		have_orig_cwd = 1;
#endif
	Cvar_Get ("basedir", root, CVAR_NOSET);
	FS_InitFilesystem ();

	/* ------------------------------------------------------------------
	 * 1. Clean main -> crash_xmas auto-switch
	 * ------------------------------------------------------------------ */
	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\nset cxv \"\"");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"clean main->crash_xmas vercheck expected 'vercheck 5', got '%s'", g_last_forwarded);
	CHECK (strcmp (Cvar_VariableString ("cxv"), "") == 0,
		"cxv cleared after check");

	/* Disconnect back to main */
	FS_SetRemoteModActive (false, false);
	Cvar_Set ("game", "");
	CHECK (strcmp (Cvar_VariableString ("game"), "") == 0, "restored game='' on disconnect");

	/* ------------------------------------------------------------------
	 * 2. User has kp_packdirs="crash;packs/hd", joins remote crash_xmas
	 *    crash/pak1.pak MUST NOT shadow crash_xmas/pak1.pak!
	 *    packs/hd stays mounted BELOW crash_xmas.
	 * ------------------------------------------------------------------ */
	Cvar_Set ("kp_packdirs", "crash;packs/hd");
	FS_SetGamedir (""); /* local main with kp_packdirs active */
	CHECK (FS_LoadFile ("textures/crash_only.tga", NULL) > 0,
		"local main mounts kp_packdirs=crash before remote connect");

	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	CHECK (FS_LoadFile ("textures/crash_only.tga", NULL) == -1,
		"remote crash_xmas skips conflicting top-level mod 'crash' in kp_packdirs");
	CHECK (FS_LoadFile ("textures/hd_only.tga", NULL) > 0,
		"remote crash_xmas keeps packs/hd asset pack available below mod");
	len = FS_LoadFile ("textures/shared.tga", (void **)&buf);
	CHECK (len == 8 && buf && memcmp (buf, "XMAS_TEX", 8) == 0,
		"remote crash_xmas wins over packs/hd on overlapping assets");
	if (buf) { FS_FreeFile (buf); buf = NULL; }

	Cvar_Set ("cv", "");
	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\nset cxv \"\"");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"remote crash_xmas with kp_packdirs='crash;packs/hd' expected 'vercheck 5', got '%s'", g_last_forwarded);
	CHECK (strcmp (Cvar_VariableString ("cv"), "") == 0,
		"crash/pak1.pak pak.cfg did NOT run (cv stays empty)");

	/* Disconnect -> local kp_packdirs restored */
	FS_SetRemoteModActive (false, false);
	Cvar_Set ("game", "");
	CHECK (FS_LoadFile ("textures/crash_only.tga", NULL) > 0,
		"local kp_packdirs restored after disconnect");

	/* ------------------------------------------------------------------
	 * 3. Auto-downloaded crash_xmas/pak1.pak (.dl marker) + stray main/pak.cfg
	 *    Mounted live via FS_MountDownloadedPak.
	 *    Server-stuffed exec pak.cfg MUST pick crash_xmas/pak1.pak (fromserver=true)
	 *    over main/pak.cfg & packs/hd/pak.cfg; local exec default.cfg MUST NOT be hijacked.
	 * ------------------------------------------------------------------ */
	snprintf (path, sizeof(path), "%s/main/pak.cfg", root);
	CHECK (write_text (path, "set cxv \"STRAY_MAIN\"\r\n"), "wrote stray main/pak.cfg");

	/* Remove crash_xmas/pak1.pak before joining, then "download" it mid-connect */
	remove (xmas_pak);
	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	{
		static const pak_entry_t dl_xmas_entries[] = {
			{ "pak.cfg", "exec crash_xmas.run\r\nbind z \"scope\"\r\n" },
			{ "crash_xmas.run", "set cxv \"5\"\r\n" },
			{ "default.cfg", "mark HIJACKED_DEFAULT\n" },
			{ "textures/shared.tga", "XMAS_DL_TEX" }
		};
		CHECK (FS_MarkDownloadedPak (xmas_pak), "wrote crash_xmas/pak1.pak.dl marker");
		CHECK (write_pak (xmas_pak, dl_xmas_entries, 4), "wrote downloaded crash_xmas/pak1.pak");
		FS_MountDownloadedPak (xmas_pak);
	}

	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\nset cxv \"\"");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"downloaded crash_xmas/pak1.pak (.dl) beat stray main/pak.cfg & packs/hd/pak.cfg: got '%s'",
		g_last_forwarded);

	/* Verify fromserver=true for downloaded pak.cfg when Cmd_FromServer is active */
	/* And verify local (non-server) exec default.cfg STILL loads main/pak0.pak, NEVER hijacked by .dl pak */
	g_last_echo[0] = 0;
	Cbuf_AddLocalText ("exec default.cfg\n");
	Cbuf_Execute ();
	CHECK (strcmp (g_last_echo, "MAIN_DEFAULT") == 0,
		"local exec default.cfg cannot be hijacked by downloaded pak (got '%s')", g_last_echo);

	fromserver = false;
	len = FS_LoadExecFile ("default.cfg", (void **)&buf, &fromserver);
	CHECK (len > 0 && !fromserver && buf && strstr (buf, "MAIN_DEFAULT") != NULL,
		"FS_LoadExecFile local default.cfg stays from main/pak0.pak (fromserver=%d)", (int)fromserver);
	if (buf) { FS_FreeFile (buf); buf = NULL; }

	/* ------------------------------------------------------------------
	 * 4. kpded2 ClientLoadNewPAK ("game -") resets cleanly to main
	 *    without creating a "-" directory or writing "-/kpx_config.cfg"
	 * ------------------------------------------------------------------ */
	run_server_stuff ("game -\n");
	CHECK (strcmp (Cvar_VariableString ("game"), "") == 0,
		"game '-' sentinel normalized to empty game cvar (got '%s')", Cvar_VariableString ("game"));
	CHECK (strcmp (Cvar_VariableString ("gamedir"), "") == 0,
		"game '-' sentinel normalized to empty gamedir cvar (got '%s')", Cvar_VariableString ("gamedir"));
	CHECK (strstr (FS_Gamedir (), "/-") == NULL,
		"FS_Gamedir never points to '/-' (got '%s')", FS_Gamedir ());
	snprintf (path, sizeof(path), "%s/-", root);
	CHECK (!Sys_FileExists (path), "no bogus '-' folder created on disk");

	/* Reconnect back to crash_xmas after game - */
	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\nset cxv \"\"");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"reconnect after game '-' still runs crash_xmas pak.cfg -> vercheck 5 (got '%s')", g_last_forwarded);

	FS_SetRemoteModActive (false, false);
	Cvar_Set ("game", "");

	/* ------------------------------------------------------------------
	 * 5. CVAR_LATCH stale latched_string regression (cvar.c)
	 *    Latching game="crash_xmas" while Com_ServerState()!=0, then dropping
	 *    server to 0 without Cvar_GetLatchedVars(), then Cvar_Set("game","crash_xmas")
	 *    MUST apply immediately and clear latched_string (no UAF, no skipped FS_SetGamedir).
	 * ------------------------------------------------------------------ */
	g_server_state = 2;
	Cvar_Set ("game", "crash_xmas");
	CHECK (strcmp (Cvar_VariableString ("game"), "") == 0, "latched while server active");
	CHECK (fs_gamedirvar->latched_string && strcmp (fs_gamedirvar->latched_string, "crash_xmas") == 0,
		"latched_string recorded while server active");

	g_server_state = 0;
	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	CHECK (fs_gamedirvar->latched_string == NULL, "latched_string cleared to NULL when applied immediately");
	CHECK (strcmp (Cvar_VariableString ("game"), "crash_xmas") == 0,
		"Cvar_Set('game','crash_xmas') applied despite matching stale latch");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\nset cxv \"\"");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"FS_SetGamedir('crash_xmas') actually mounted pak1.pak after stale latch");

	/* Also verify switching to a DIFFERENT value after a latch clears latched_string cleanly */
	g_server_state = 2;
	Cvar_Set ("game", "crash");
	g_server_state = 0;
	FS_SetRemoteModActive (false, false);
	Cvar_Set ("game", "");
	CHECK (fs_gamedirvar->latched_string == NULL, "latched_string cleared on switch to main");
	CHECK (strcmp (Cvar_VariableString ("game"), "") == 0, "switched cleanly to main");

	/* ------------------------------------------------------------------
	 * 6. Same-gamedir remote connect isolates conflicting kp_packdirs
	 *    (Start in crash with non-downloaded crash_xmas checked in kp_packdirs,
	 *     then join a remote crash server -> crash/pak1.pak wins; disconnect -> restored)
	 * ------------------------------------------------------------------ */
	snprintf (path, sizeof(path), "%s.dl", xmas_pak);
	remove (path);
	Cvar_Set ("kp_packdirs", "crash_xmas");
	Cvar_Set ("game", "crash");
	/* Locally, crash_xmas is stacked on top of crash */
	Cvar_Set ("cv", "");
	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\n");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"locally crash + kp_packdirs='crash_xmas' mounts crash_xmas on top (got '%s')", g_last_forwarded);

	/* Remote connect to a crash server (same gamedir -> rebuild_now=true) */
	FS_SetRemoteModActive (true, true);
	Cvar_Set ("cv", "");
	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cv\n");
	CHECK (strcmp (g_last_forwarded, "vercheck 6") == 0,
		"remote crash server isolates crash/pak1.pak from kp_packdirs='crash_xmas' (got '%s')",
		g_last_forwarded);

	/* Disconnect from remote crash server -> local kp_packdirs restored */
	FS_SetRemoteModActive (false, true);
	Cvar_Set ("cv", "");
	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\n");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"local kp_packdirs restored after remote crash disconnect (got '%s')", g_last_forwarded);

	/* ------------------------------------------------------------------
	 * 7. KPX server modstack ("\x7fp modstack -") + case-insensitive MAIN
	 * ------------------------------------------------------------------ */
	FS_SetRemoteModActive (true, false);
	Cvar_Set ("game", "crash_xmas");
	FS_SetServerModStack ("");
	CHECK (FS_LoadFile ("textures/hd_only.tga", NULL) == -1,
		"explicit empty server modstack disables local packs/hd");
	Cvar_Set ("cxv", "");
	run_server_stuff ("exec pak.cfg\nvercheck $cxv\n");
	CHECK (strcmp (g_last_forwarded, "vercheck 5") == 0,
		"empty server modstack still runs crash_xmas pak.cfg (got '%s')", g_last_forwarded);

	FS_SetRemoteModActive (false, false);
	FS_SetServerModStack (NULL);
	Cvar_Set ("game", "MAIN");
	CHECK (strcmp (Cvar_VariableString ("game"), "") == 0,
		"case-insensitive 'MAIN' normalizes to empty game cvar (got '%s')", Cvar_VariableString ("game"));

	/* ------------------------------------------------------------------
	 * 8. MAX_OSPATH=512, MAX_TOKEN_CHARS=128, deep >150-char kp_writedir,
	 *    Sys_SetLogDir anchoring, and CC-06 CWD switch to basedir
	 * ------------------------------------------------------------------ */
	CHECK (MAX_OSPATH == 512, "MAX_OSPATH raised to 512 (got %d)", MAX_OSPATH);
	CHECK (MAX_TOKEN_CHARS == 128, "MAX_TOKEN_CHARS pinned at 128 for CC-02 ABI safety (got %d)", MAX_TOKEN_CHARS);
	{
		char saved_cwd[MAX_OSPATH];
		char cur_cwd[MAX_OSPATH];
		char deep_base[MAX_OSPATH];
		char deep_write[MAX_OSPATH];
		char pbuf[MAX_OSPATH + 64];
		char *fbuf = NULL;
		int flen;
		int have_cwd = 0;

#ifdef _WIN32
		if (_getcwd (saved_cwd, sizeof(saved_cwd)))
			have_cwd = 1;
#else
		if (getcwd (saved_cwd, sizeof(saved_cwd)))
			have_cwd = 1;
#endif
		/* Build >150-char nested basedir and kp_writedir paths (115-char suffix guarantees >128 even from short cwd) */
		snprintf (deep_base, sizeof(deep_base),
			"%s/deep_steam_library_folder_01/steamapps_common_folder_02/kingpin_retail_install_dir_03/classic_mod_sub_level_04_end", root);
		snprintf (deep_write, sizeof(deep_write),
			"%s/deep_local_appdata_folder_01/user_profile_writedir_02/kpx_separate_write_folder_03/user_config_sub_level_04_end", root);
		CHECK (strlen (deep_base) > 128 && strlen (deep_write) > 128,
			"test deep paths exceed legacy MAX_OSPATH=128 (%u, %u)",
			(unsigned)strlen (deep_base), (unsigned)strlen (deep_write));

		snprintf (pbuf, sizeof(pbuf), "%s/main/base_only.txt", deep_base);
		FS_CreatePath (pbuf);
		CHECK (write_text (pbuf, "FROM_BASEDIR"), "wrote deep basedir loose file");

		snprintf (pbuf, sizeof(pbuf), "%s/crash/crash.cfg", deep_base);
		FS_CreatePath (pbuf);
		CHECK (write_text (pbuf, "// classic crash cfg\n"), "wrote deep basedir crash/crash.cfg");

		snprintf (pbuf, sizeof(pbuf), "%s/main/write_override.txt", deep_write);
		FS_CreatePath (pbuf);
		CHECK (write_text (pbuf, "FROM_WRITEDIR"), "wrote deep kp_writedir loose file");

		g_stub_logdir[0] = 0;
		g_set_logdir_calls = 0;
		Cvar_ForceSet ("basedir", deep_base);
		Cvar_ForceSet ("kp_writedir", deep_write);
		Cvar_Set ("kp_packdirs", "");
		FS_InitFilesystem ();

		CHECK (g_set_logdir_calls > 0 && strstr (g_stub_logdir, "kpx_separate_write_folder_03") != NULL,
			"Sys_SetLogDir anchored to deep kp_writedir (got '%s')", g_stub_logdir);
		CHECK (strstr (FS_Gamedir (), "kpx_separate_write_folder_03") != NULL,
			"FS_Gamedir writes strictly to kp_writedir (got '%s')", FS_Gamedir ());
		CHECK (strcmp (Cvar_VariableString ("basedir"), ".") == 0,
			"basedir shortened to '.' after CWD switch so Steam/long paths never fail SV_CheckGamePaths (got '%s')",
			Cvar_VariableString ("basedir"));
		CHECK (strcmp (FS_ReadGamedir (), "./main") == 0,
			"FS_ReadGamedir resolves cleanly via CWD (got '%s')", FS_ReadGamedir ());

		flen = FS_LoadFile ("write_override.txt", (void **)&fbuf);
		CHECK (flen == 13 && fbuf && memcmp (fbuf, "FROM_WRITEDIR", 13) == 0,
			"deep kp_writedir file readable");
		if (fbuf) { FS_FreeFile (fbuf); fbuf = NULL; }

		flen = FS_LoadFile ("base_only.txt", (void **)&fbuf);
		CHECK (flen == 12 && fbuf && memcmp (fbuf, "FROM_BASEDIR", 12) == 0,
			"deep basedir fallback file readable");
		if (fbuf) { FS_FreeFile (fbuf); fbuf = NULL; }

		/* CC-06: verify process CWD switched to basedir so CWD-relative fopen("crash/crash.cfg") succeeds */
		{
			FILE *cf = fopen ("crash/crash.cfg", "rb");
			CHECK (cf != NULL, "CC-06: CWD-relative fopen('crash/crash.cfg') succeeds from basedir");
			if (cf) fclose (cf);
		}
#ifdef _WIN32
		if (_getcwd (cur_cwd, sizeof(cur_cwd)))
			CHECK (strstr (cur_cwd, "kingpin_retail_install_dir_03") != NULL,
				"process CWD points to deep basedir (got '%s')", cur_cwd);
		/* Steam launcher regression: starting from a long CWD with basedir="." + kp_writedir must keep basedir="." */
		Cvar_ForceSet ("basedir", ".");
		Cvar_ForceSet ("kp_writedir", deep_write);
		FS_InitFilesystem ();
		CHECK (strcmp (Cvar_VariableString ("basedir"), ".") == 0,
			"Steam regression: basedir='.' stays '.' with kp_writedir (got '%s')", Cvar_VariableString ("basedir"));
		if (have_cwd)
			_chdir (saved_cwd);
#else
		if (getcwd (cur_cwd, sizeof(cur_cwd)))
			CHECK (strstr (cur_cwd, "kingpin_retail_install_dir_03") != NULL,
				"process CWD points to deep basedir (got '%s')", cur_cwd);
		Cvar_ForceSet ("basedir", ".");
		Cvar_ForceSet ("kp_writedir", deep_write);
		FS_InitFilesystem ();
		CHECK (strcmp (Cvar_VariableString ("basedir"), ".") == 0,
			"Steam regression: basedir='.' stays '.' with kp_writedir (got '%s')", Cvar_VariableString ("basedir"));
		if (have_cwd && chdir (saved_cwd) != 0)
			{}
#endif
		Cvar_ForceSet ("basedir", root);
		Cvar_ForceSet ("kp_writedir", "");
		FS_InitFilesystem ();
	}
	/* ------------------------------------------------------------------
	 * 9. O(1) .pak hash lookup, PAK_FLAG_* fast-reject, persistent handle
	 *    reuse (FS_LoadFile & FS_LoadFileThread), zero-open stat, and FS_FileGamedir
	 * ------------------------------------------------------------------ */
	{
		char		p9_pak[MAX_OSPATH + 64];
		char		*tbuf = NULL;
		void		*thbuf = NULL;
		int			flen, r1, r2;
		static const pak_entry_t hash_entries[] = {
			{ "textures/Mixed_Case.tga", "TGA_DATA_1234" },
			{ "hires/pics/armor_bg.png", "PNG_HIRES_BYTES" },
			{ "sound/test.wav.props", "volume = 1\n" },
			{ "models/custom.glb", "GLB_MAGIC" },
			{ "sound/track.ogg", "OGGS_DATA" },
			{ "models/hero.anim", "ANIM_SPEC" }
		};

		snprintf (p9_pak, sizeof(p9_pak), "%s/main/pak9.pak", root);
		CHECK (write_pak (p9_pak, hash_entries, 6), "section 9: wrote pak9.pak with mixed extensions");
		FS_SetGamedir ("");
		FS_MountDownloadedPak (p9_pak);

		/* Case-insensitive hit & exact stat length via buffer==NULL */
		CHECK (FS_LoadFile ("TEXTURES/mixed_case.TGA", NULL) == 13,
			"section 9: case-insensitive pak stat length");
		CHECK (FS_LoadFile ("hires/pics/armor_bg.png", NULL) == 15,
			"section 9: hires + png flag pak stat length");
		CHECK (FS_LoadFile ("hires/pics/armor_bg.jpg", NULL) == -1,
			"section 9: missing hires jpg rejected");
		CHECK (FS_LoadFile ("sound/missing.wav.props", NULL) == -1,
			"section 9: missing .props rejected");
		CHECK (FS_LoadFile ("textures", NULL) == -1,
			"section 9: directory name not treated as regular file");

		/* Back-to-back reads from same persistent pak->handle via FS_LoadFile & FS_LoadFileThread */
		flen = FS_LoadFile ("textures/MIXED_CASE.tga", (void **)&tbuf);
		CHECK (flen == 13 && tbuf && memcmp (tbuf, "TGA_DATA_1234", 13) == 0,
			"section 9: persistent pak handle read #1");
		if (tbuf) { FS_FreeFile (tbuf); tbuf = NULL; }

		flen = FS_LoadFileThread ("models/custom.glb", &thbuf);
		CHECK (flen == 9 && thbuf && memcmp (thbuf, "GLB_MAGIC", 9) == 0,
			"section 9: FS_LoadFileThread persistent pak handle read #2");
		free (thbuf); thbuf = NULL;

		flen = FS_LoadFile ("sound/track.ogg", (void **)&tbuf);
		CHECK (flen == 9 && tbuf && memcmp (tbuf, "OGGS_DATA", 9) == 0,
			"section 9: persistent pak handle read #3 after thread read");
		if (tbuf) { FS_FreeFile (tbuf); tbuf = NULL; }

		flen = FS_LoadFileThread ("HIRES/PICS/ARMOR_BG.PNG", &thbuf);
		CHECK (flen == 15 && thbuf && memcmp (thbuf, "PNG_HIRES_BYTES", 15) == 0,
			"section 9: FS_LoadFileThread case-insensitive hires png read");
		free (thbuf); thbuf = NULL;

		/* FS_FileGamedir on pak vs loose regular file vs missing */
		r1 = FS_FileGamedir ("sound/test.wav.props");
		r2 = FS_FileGamedir ("sound/missing.wav.props");
		CHECK (r1 >= 0 && r2 == -1,
			"section 9: FS_FileGamedir hash hit/miss (r1=%d, r2=%d)", r1, r2);
		/* Loose regular file vs loose directory stat */
		{
			char lpath[MAX_OSPATH + 64];
			snprintf (lpath, sizeof(lpath), "%s/loose_dir/sub.txt", FS_Gamedir ());
			FS_CreatePath (lpath);
			CHECK (write_text (lpath, "LOOSE_BYTES_77"), "section 9: wrote loose file in loose_dir");
			CHECK (FS_LoadFile ("loose_dir/sub.txt", NULL) == 14,
				"section 9: loose regular file zero-open stat length");
			CHECK (FS_LoadFile ("loose_dir", NULL) == -1,
				"section 9: loose directory rejected by FS_LoadFile(NULL)");
			CHECK (FS_FileGamedir ("loose_dir/sub.txt") >= 0,
				"section 9: FS_FileGamedir loose regular file hit");
			CHECK (FS_FileGamedir ("loose_dir") == -1,
				"section 9: FS_FileGamedir rejects loose directory");
		}
	}

	/* ------------------------------------------------------------------
	 * 10. Remote mod local autoexec.cfg runs as local text (never tainted
	 *     by CBUF_SERVER), bracketed by cl_mod_autoexec_begin/end so
	 *     nested local execs (e.g. joybinds.cfg) keep F11/F12 screenshot
	 *     unblocked while staying transient.
	 * ------------------------------------------------------------------ */
	{
		char ae_path[MAX_OSPATH + 64];
		char jb_path[MAX_OSPATH + 64];

		snprintf (ae_path, sizeof(ae_path), "%s/crash/autoexec.cfg", root);
		snprintf (jb_path, sizeof(jb_path), "%s/crash/joybinds.cfg", root);
		CHECK (write_text (ae_path, "exec joybinds.cfg\n"), "section 10: wrote crash/autoexec.cfg");
		CHECK (write_text (jb_path, "check_local\nmark JOYBINDS_LOCAL\n"), "section 10: wrote crash/joybinds.cfg");

		g_last_forwarded[0] = 0;
		g_last_echo[0] = 0;
		g_sec10_mod_ae_seen = 0;
		g_sec10_from_server_seen = 0;
		FS_SetRemoteModActive (true, false);
		fs_exec_autoexec_as_stufftext = true;
		Cvar_Set ("game", "crash");
		fs_exec_autoexec_as_stufftext = false;
		Cbuf_Execute ();
		CHECK (g_sec10_mod_ae_seen == 1,
			"section 10: fs_mod_autoexec_active was true inside nested joybinds.cfg (got %d)", g_sec10_mod_ae_seen);
		CHECK (g_sec10_from_server_seen == 0,
			"section 10: Cmd_FromServer was FALSE inside nested joybinds.cfg (got %d)", g_sec10_from_server_seen);
		CHECK (!Cmd_FromServer (), "section 10: Cmd_FromServer false after autoexec");
		CHECK (!fs_mod_autoexec_active, "section 10: fs_mod_autoexec_active false after autoexec");
		CHECK (strstr (g_last_echo, "JOYBINDS_LOCAL") != NULL,
			"section 10: nested joybinds.cfg executed cleanly from crash/autoexec.cfg");
		FS_SetRemoteModActive (false, false);
		Cvar_Set ("game", "");
	}

	/* ------------------------------------------------------------------
	 * 11. Crash Team View Arms (kpx_crash_stock_arms.pak) per-weapon
	 *     auto-detection against custom weapon packs (e.g. hypov8's pack)
	 *     and HD .glb/.md3/hires replacements.
	 * ------------------------------------------------------------------ */
	{
		char	arms_pak[MAX_OSPATH + 64];
		char	fbuf[MAX_OSPATH + 96];
		char	*dummy_stock;
		FILE	*fp;
		const pak_entry_t arms_entries[] = {
			{ "models/weapons/blakjak/hand.mdx",           "KPX_ARMS_BLAKJAK" },
			{ "models/weapons/shotgun/hand.mdx",           "KPX_ARMS_SHOTGUN" },
			{ "models/weapons/v_colt/handl.mdx",           "KPX_ARMS_HANDL__" },
			{ "models/weapons/v_colt/handr.mdx",           "KPX_ARMS_HANDR__" },
			{ "models/weapons/v_m4/v_m4.mdx",              "KPX_ARMS_M4_____" },
			{ "models/weapons/v_deactivator/pliers.mdx",   "KPX_ARMS_PLIERS_" },
			{ "models/weapons/kpx_arms/stk_cs_crash_thug.tga", "TGA_SKIN" }
		};
		static const struct { const char *rel; int sz; } stock_files[] = {
			{ "models/weapons/blakjak/blakjak.mdx",        17280 },
			{ "models/weapons/blakjak/hand.mdx",           37752 },
			{ "models/weapons/shotgun/shotgun.mdx",        38988 },
			{ "models/weapons/shotgun/hand.mdx",           42872 },
			{ "models/weapons/v_colt/pistol.mdx",          49840 },
			{ "models/weapons/v_colt/handl.mdx",           42428 },
			{ "models/weapons/v_colt/handr.mdx",           33796 },
			{ "models/weapons/v_m4/v_m4.mdx",             145512 },
			{ "models/weapons/v_deactivator/pliers.mdx",   78520 }
		};
		int si;
		void *loaded = NULL;
		int llen;

		snprintf (arms_pak, sizeof(arms_pak), "%s/kpx_crash_stock_arms.pak", root);
		CHECK (write_pak (arms_pak, arms_entries, 7), "section 11: wrote kpx_crash_stock_arms.pak");

		/* Seed exact stock-sized Crash weapon MDXs under crash/ */
		for (si = 0; si < (int)(sizeof(stock_files) / sizeof(stock_files[0])); si++)
		{
			snprintf (fbuf, sizeof(fbuf), "%s/crash/%s", root, stock_files[si].rel);
			FS_CreatePath (fbuf);
			dummy_stock = (char *)calloc (1, (size_t)stock_files[si].sz);
			CHECK (dummy_stock != NULL, "section 11: alloc stock dummy");
			fp = fopen (fbuf, "wb");
			CHECK (fp != NULL, "section 11: open stock dummy %s", stock_files[si].rel);
			if (fp && dummy_stock)
			{
				memcpy (dummy_stock, "STOCK_MDX", 9);
				fwrite (dummy_stock, 1, (size_t)stock_files[si].sz, fp);
				fclose (fp);
			}
			free (dummy_stock);
		}

		/* 11a. All stock weapons -> kpx_crash_stock_arms.pak supplies team arms for every slot */
		Cvar_Get ("cl_crash_team_arms", "1", 0);
		Cvar_Set ("cl_crash_team_arms", "1");
		Cvar_Set ("game", "crash");
		CHECK (FS_CrashTeamArmsActive (), "section 11a: FS_CrashTeamArmsActive true on stock Crash");
		CHECK (FS_CrashWeaponArmsGroup ("models/weapons/blakjak/hand.mdx") == 1, "section 11a: blakjak group 1");
		CHECK (FS_CrashWeaponArmsGroup ("models/weapons/v_m4/v_m4.mdx") == 2, "section 11a: v_m4 group 2");
		CHECK (FS_CrashWeaponArmsGroup ("models/weapons/v_colt/pistol.mdx") == 0, "section 11a: pistol.mdx group 0");
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/blakjak/hand.mdx"), "section 11a: stock blakjak uses team arms");
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/v_colt/handr.mdx"), "section 11a: stock pistol uses team arms");
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/v_m4/v_m4.mdx"), "section 11a: stock m4 uses team arms");
		CHECK (!FS_CrashWeaponIsCustom ("models/weapons/blakjak/hand.mdx"), "section 11a: stock blakjak not custom");
		llen = FS_LoadFile ("models/weapons/blakjak/hand.mdx", &loaded);
		CHECK (llen == 16 && loaded && memcmp (loaded, "KPX_ARMS_BLAKJAK", 16) == 0,
			"section 11a: stock blakjak/hand.mdx loaded from kpx_crash_stock_arms.pak (len=%d)", llen);
		if (loaded) { FS_FreeFile (loaded); loaded = NULL; }

		/* 11b. Partial custom pack (hypov8-style knife, pistol, M4) -> custom weapons bypass pak, stock stay on team arms */
		{
			static const struct { const char *rel; int sz; } custom_files[] = {
				{ "models/weapons/blakjak/blakjak.mdx",  48629 },
				{ "models/weapons/blakjak/hand.mdx",    133642 },
				{ "models/weapons/v_colt/pistol.mdx",   324064 },
				{ "models/weapons/v_colt/handl.mdx",      6178 },
				{ "models/weapons/v_colt/handr.mdx",    229572 },
				{ "models/weapons/v_m4/v_m4.mdx",       498712 }
			};
			for (si = 0; si < (int)(sizeof(custom_files) / sizeof(custom_files[0])); si++)
			{
				snprintf (fbuf, sizeof(fbuf), "%s/crash/%s", root, custom_files[si].rel);
				dummy_stock = (char *)calloc (1, (size_t)custom_files[si].sz);
				fp = fopen (fbuf, "wb");
				if (fp && dummy_stock)
				{
					memcpy (dummy_stock, "CUSTOM_HYPO", 11);
					fwrite (dummy_stock, 1, (size_t)custom_files[si].sz, fp);
					fclose (fp);
				}
				free (dummy_stock);
			}
		}
		/* Rebuild search paths (same as reconnect/map load) */
		Cvar_Set ("game", "");
		Cvar_Set ("game", "crash");

		CHECK (FS_CrashTeamArmsActive (), "section 11b: FS_CrashTeamArmsActive still true for remaining stock weapons");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/blakjak/hand.mdx"), "section 11b: custom knife bypasses team arms");
		CHECK (FS_CrashWeaponIsCustom ("\\models\\weapons\\blakjak\\hand.mdx"), "section 11b: backslash normalized custom knife");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/v_colt/handl.mdx"), "section 11b: custom pistol handl bypasses");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/v_colt/handr.mdx"), "section 11b: custom pistol handr bypasses");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/v_m4/v_m4.mdx"), "section 11b: custom M4 bypasses");
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/shotgun/hand.mdx"), "section 11b: stock shotgun keeps team arms");
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/v_deactivator/pliers.mdx"), "section 11b: stock pliers keep team arms");

		llen = FS_LoadFile ("models/weapons/blakjak/hand.mdx", &loaded);
		CHECK (llen == 133642 && loaded && memcmp (loaded, "CUSTOM_HYPO", 11) == 0,
			"section 11b: custom blakjak/hand.mdx loads from crash/ (len=%d)", llen);
		if (loaded) { FS_FreeFile (loaded); loaded = NULL; }
		CHECK (FS_LoadFile ("models/weapons/v_colt/handr.mdx", NULL) == 229572,
			"section 11b: custom v_colt/handr.mdx loads from crash/");
		CHECK (FS_LoadFile ("models/weapons/v_m4/v_m4.mdx", NULL) == 498712,
			"section 11b: custom v_m4/v_m4.mdx loads from crash/");
		llen = FS_LoadFile ("models/weapons/shotgun/hand.mdx", &loaded);
		CHECK (llen == 16 && loaded && memcmp (loaded, "KPX_ARMS_SHOTGUN", 16) == 0,
			"section 11b: stock shotgun/hand.mdx still loads from kpx_crash_stock_arms.pak (len=%d)", llen);
		if (loaded) { FS_FreeFile (loaded); loaded = NULL; }
		CHECK (FS_LoadFile ("models/weapons/kpx_arms/stk_cs_crash_thug.tga", NULL) == 8,
			"section 11b: arm skin tga inside kpx_crash_stock_arms.pak remains readable");

		/* 11c. HD .glb override on companion shotgun.glb causes shotgun/hand.mdx to bypass pak */
		snprintf (fbuf, sizeof(fbuf), "%s/crash/models/weapons/shotgun/shotgun.glb", root);
		CHECK (write_text (fbuf, "glTF_DUMMY"), "section 11c: wrote shotgun.glb");
		Cvar_Set ("game", "");
		Cvar_Set ("game", "crash");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/shotgun/hand.mdx"), "section 11c: shotgun.glb disables shotgun team arms");
		CHECK (FS_CrashWeaponIsCustom ("models/weapons/shotgun/hand.mdx"), "section 11c: shotgun.glb marks shotgun custom");
		CHECK (FS_LoadFile ("models/weapons/shotgun/hand.mdx", NULL) == 42872,
			"section 11c: shotgun/hand.mdx falls through to underlying file when shotgun.glb present");

		/* 11d. cl_crash_team_arms 2 force-overrides even custom weapons */
		Cvar_Set ("cl_crash_team_arms", "2");
		FS_SyncCrashOptionalPacks ();
		CHECK (FS_CrashWeaponUsesTeamArms ("models/weapons/blakjak/hand.mdx"), "section 11d: mode 2 forces blakjak team arms");
		CHECK (FS_LoadFile ("models/weapons/blakjak/hand.mdx", NULL) == 16, "section 11d: mode 2 reads from arms pak");

		/* 11e. cl_crash_team_arms 0 unmounts pak while retaining custom-weapon detection */
		Cvar_Set ("cl_crash_team_arms", "0");
		FS_SyncCrashOptionalPacks ();
		CHECK (!FS_CrashTeamArmsActive (), "section 11e: mode 0 disables team arms");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/v_deactivator/pliers.mdx"), "section 11e: mode 0 disables pliers team arms");
		CHECK (FS_CrashWeaponIsCustom ("models/weapons/blakjak/hand.mdx"), "section 11e: mode 0 still reports custom knife");
		CHECK (!FS_CrashWeaponIsCustom ("models/weapons/v_deactivator/pliers.mdx"), "section 11e: mode 0 still reports stock pliers");

		/* 11f. FS_DownloadFileExists ignores kpx_crash_stock_arms.pak and FS_SyncCrashOptionalPacks refreshes masks after loose download */
		Cvar_Set ("cl_crash_team_arms", "1");
		FS_SyncCrashOptionalPacks ();
		snprintf (fbuf, sizeof(fbuf), "%s/crash/models/weapons/v_deactivator/pliers.mdx", root);
		remove (fbuf);
		FS_SyncCrashOptionalPacks ();
		CHECK (!FS_DownloadFileExists ("models/weapons/v_deactivator/pliers.mdx"),
			"section 11f: pliers.mdx only in kpx_crash_stock_arms.pak must NOT satisfy FS_DownloadFileExists");
		CHECK (FS_LoadFile ("models/weapons/v_deactivator/pliers.mdx", NULL) == 16,
			"section 11f: pliers.mdx still readable from kpx_crash_stock_arms.pak");
		CHECK (FS_DownloadFileExists ("models/weapons/blakjak/hand.mdx"),
			"section 11f: loose custom blakjak/hand.mdx satisfies FS_DownloadFileExists");
		{
			char *custom_pliers = (char *)calloc (1, 90000);
			fp = fopen (fbuf, "wb");
			if (fp && custom_pliers)
			{
				memcpy (custom_pliers, "CUSTOM_PLRS", 11);
				fwrite (custom_pliers, 1, 90000, fp);
				fclose (fp);
			}
			free (custom_pliers);
		}
		CHECK (FS_DownloadFileExists ("models/weapons/v_deactivator/pliers.mdx"),
			"section 11f: loose downloaded pliers.mdx now satisfies FS_DownloadFileExists");
		FS_SyncCrashOptionalPacks ();
		CHECK (FS_CrashWeaponIsCustom ("models/weapons/v_deactivator/pliers.mdx"),
			"section 11f: FS_SyncCrashOptionalPacks refreshes custom mask without gamedir/cvar change");
		CHECK (!FS_CrashWeaponUsesTeamArms ("models/weapons/v_deactivator/pliers.mdx"),
			"section 11f: newly downloaded custom pliers bypasses team arms pak immediately");
		CHECK (FS_LoadFile ("models/weapons/v_deactivator/pliers.mdx", NULL) == 90000,
			"section 11f: newly downloaded custom pliers loads instead of stock arms pak");

		Cvar_Set ("cl_crash_team_arms", "1");
		Cvar_Set ("game", "");
		remove (arms_pak);
	}

	/* ------------------------------------------------------------------
	 * 12. KPX player accessory metadata download allowlist
	 * ------------------------------------------------------------------ */
	CHECK (FS_DownloadAllowed ("players/male_thug/extras.txt"), "section 12: extras.txt allowed under players/");
	CHECK (FS_DownloadAllowed ("players/male_thug/extras_kpx.txt"), "section 12: extras_kpx.txt allowed under players/");
	CHECK (FS_DownloadAllowed ("players/male_thug/extras_fit.txt"), "section 12: extras_fit.txt allowed under players/");
	CHECK (FS_DownloadAllowed ("players/female_chick/EXTRAS_KPX.TXT"), "section 12: case-insensitive EXTRAS_KPX.TXT allowed");
	CHECK (FS_DownloadAllowed ("players/female_chick/EXTRAS_FIT.TXT"), "section 12: case-insensitive EXTRAS_FIT.TXT allowed");
	CHECK (!FS_DownloadAllowed ("models/props/extras_kpx.txt"), "section 12: extras_kpx.txt rejected outside players/");
	CHECK (!FS_DownloadAllowed ("players/male_thug/evil.txt"), "section 12: arbitrary .txt rejected under players/");

	if (have_orig_cwd)
	{
#ifdef _WIN32
		_chdir (orig_cwd);
#else
		if (chdir (orig_cwd) != 0) {}
#endif
	}
	remove_tree_best_effort (root);

	printf ("modswitch_test: %d/%d checks passed\n", g_checks - g_fails, g_checks);
	return g_fails ? 1 : 0;
}
