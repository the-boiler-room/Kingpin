/*
 * crash_test.c: offline test of the crash reports (src/engine/win32/sys_crash.c with kplog.c). No game.
 * build-opt.cmd crashtest, then build-opt\crashtest\crash_test.exe. Exit 0 when every check passes.
 *
 * 1. an access violation caught here, reported through Sys_CrashReport (as the filter does): .log and .dmp written, the crash
 *    line names the access, the module and the target;
 * 2. the real thing: a child process installs the filter and writes through NULL with nothing to catch it (Windows' error box
 *    turned off); the report must be there afterwards.
 * Reports go to crash\ next to the exe, which this test empties first.
 */
#include "../../src/engine/qcommon/qcommon.h"
#include <windows.h>

static int	checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

// ---- stubs of the engine (what kplog.c calls) ----
cvar_t	*developer, *verbose, *cvar_vars;
static cvar_t	cvars[16];
static int		ncvars;

cvar_t *Cvar_Get (char *name, char *value, int flags)
{
	int	i;

	for (i = 0 ; i < ncvars ; i++)
		if (!strcmp (cvars[i].name, name))
			return &cvars[i];
	cvars[ncvars].name = _strdup (name);
	cvars[ncvars].string = _strdup (value);
	cvars[ncvars].value = (float)atof (value);
	cvars[ncvars].flags = flags;
	return &cvars[ncvars++];
}

void Com_Printf (char *fmt, ...)						{ (void)fmt; }
void Com_sprintf (char *dest, int size, char *fmt, ...)
{
	va_list	a;

	va_start (a, fmt);
	_vsnprintf (dest, size - 1, fmt, a);
	va_end (a);
	dest[size - 1] = 0;
}
int Q_stricmp (char *a, char *b)						{ return _stricmp (a, b); }
int Q_strncasecmp (char *a, char *b, int n)			{ return _strnicmp (a, b, n); }
char *FS_Gamedir (void)								{ return "."; }
const char *Sys_LogDir (void)
{
	static char	dir[MAX_PATH];
	char		*slash;

	if (!dir[0])
	{
		GetModuleFileNameA (NULL, dir, sizeof(dir));
		slash = strrchr (dir, '\\');
		if (slash)
			*slash = 0;
		else
			strcpy (dir, ".");
	}
	return dir;
}
void FS_CreatePath (char *path)						{ (void)path; }
int Sys_Milliseconds (void)							{ return (int)GetTickCount (); }
void Con_LogLevelsChanged (void)					{ }

static char	crashdir[MAX_PATH];

static int CountReports (const char *ext, char *last, int lastsize)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				h;
	char				pat[MAX_PATH];
	int					n = 0;

	sprintf (pat, "%s\\kingpin-*.%s", crashdir, ext);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	do
	{
		n++;
		if (last)
			_snprintf (last, lastsize, "%s\\%s", crashdir, fd.cFileName);
	} while (FindNextFileA (h, &fd));
	FindClose (h);
	return n;
}

static void EmptyCrashDir (void)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				h;
	char				pat[MAX_PATH], p[MAX_PATH];

	sprintf (pat, "%s\\kingpin-*", crashdir);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		sprintf (p, "%s\\%s", crashdir, fd.cFileName);
		DeleteFileA (p);
	} while (FindNextFileA (h, &fd));
	FindClose (h);
}

static char *ReadAll (const char *path)
{
	static char	buf[1 << 20];
	FILE		*f = fopen (path, "rb");
	size_t		n = 0;

	buf[0] = 0;
	if (f)
	{
		n = fread (buf, 1, sizeof(buf) - 1, f);
		fclose (f);
	}
	buf[n] = 0;
	return buf;
}

static LONGLONG FileSize (const char *path)
{
	WIN32_FILE_ATTRIBUTE_DATA	a;

	if (!GetFileAttributesExA (path, GetFileExInfoStandard, &a))
		return -1;
	return ((LONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static volatile int	*null_target;

static __declspec(noinline) void WriteThroughNull (void)
{
	*null_target = 1;
}

static int Filter (EXCEPTION_POINTERS *ep)
{
	Sys_CrashReport ("exception", ep);
	return EXCEPTION_EXECUTE_HANDLER;
}

static int	g_unlock_hook_calls = 0;
static void FaultingUnlockHook (void)
{
	g_unlock_hook_calls++;
	/* Intentionally fault inside unlock hook to verify inner __try/__except guard */
	*null_target = 42;
}

static int CountAllCrashFiles (void)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				h;
	char				pat[MAX_PATH];
	int					n = 0;

	sprintf (pat, "%s\\kingpin-*", crashdir);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			n++;
	} while (FindNextFileA (h, &fd));
	FindClose (h);
	return n;
}

int main (int argc, char **argv)
{
	char	exe[MAX_PATH], log[MAX_PATH], dmp[MAX_PATH], cmd[MAX_PATH + 32], *text, *slash;
	STARTUPINFOA		si;
	PROCESS_INFORMATION	pi;
	DWORD				code;

	KPLog_Init ();
	KPLog_Print (LA_CORE, LL_DEBUG, 0, "a debug line before the crash\n");

	if (argc > 1 && !strcmp (argv[1], "--unhandled"))
	{
		SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
		Sys_InstallCrashHandler ();
		WriteThroughNull ();
		return 0;		// not reached
	}

	GetModuleFileNameA (NULL, exe, sizeof(exe));
	strcpy (crashdir, exe);
	slash = strrchr (crashdir, '\\');
	*slash = 0;
	strcat (crashdir, "\\kpx_crash");
	EmptyCrashDir ();

	// ---- 1. caught, reported by hand ----
	__try
	{
		WriteThroughNull ();
	}
	__except (Filter (GetExceptionInformation ()))
	{
	}
	CHECK (CountReports ("log", log, sizeof(log)) == 1, "one .log");
	CHECK (CountReports ("dmp", dmp, sizeof(dmp)) == 1, "one .dmp");
	text = ReadAll (log);
	CHECK (!strncmp (text, "crash code=0xc0000005 kind=access_violation at=crash_test.exe+0x", 64), "crash line: %.120s", text);
	CHECK (strstr (text, "access=write target=0x00000000") != NULL, "access and target");
	CHECK (strstr (text, "\nregisters eax=") != NULL, "registers");
	CHECK (strstr (text, "\nstack esp+0x") != NULL && strstr (text, "crash_test.exe+0x") != NULL, "stack candidates");
	CHECK (strstr (text, "--- log ring, oldest first ---\n") != NULL, "ring header");
	CHECK (strstr (text, "lvl=debug area=core ev=print msg=\"a debug line before the crash\"") != NULL, "the ring has the debug line");
	CHECK (strstr (text, "lvl=error area=core ev=crash code=0xc0000005") != NULL, "the crash line is a record too");
	CHECK (FileSize (dmp) > 4096 && !memcmp (ReadAll (dmp), "MDMP", 4), "minidump %lld bytes", FileSize (dmp));

	// ---- 2. unhandled, in a child ----
	EmptyCrashDir ();
	Sleep (1100);		// report names have a one-second clock
	_snprintf (cmd, sizeof(cmd), "\"%s\" --unhandled", exe);
	memset (&si, 0, sizeof(si));
	si.cb = sizeof(si);
	CHECK (CreateProcessA (NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi), "child started");
	WaitForSingleObject (pi.hProcess, 30000);
	GetExitCodeProcess (pi.hProcess, &code);
	CloseHandle (pi.hProcess);
	CloseHandle (pi.hThread);
	CHECK (code == 0xc0000005, "child died of the access violation: 0x%08x", (unsigned)code);
	CHECK (CountReports ("log", log, sizeof(log)) == 1 && CountReports ("dmp", dmp, sizeof(dmp)) == 1, "the unhandled crash wrote its report");
	text = ReadAll (log);
	CHECK (!strncmp (text, "crash code=0xc0000005 kind=access_violation at=crash_test.exe+0x", 64), "child crash line: %.120s", text);
	CHECK (strstr (text, "a debug line before the crash") != NULL, "child ring");

	// ---- 3. Step 6.4: retention cap (at most 20 files in kpx_crash/) ----
	{
		int		i;
		char	fname[MAX_PATH];
		FILE	*fp;

		EmptyCrashDir ();
		CreateDirectoryA (crashdir, NULL);
		for (i = 1; i <= 26; i++)
		{
			FILETIME	ft;
			ULONGLONG	t64 = 134000000000000000ULL + (ULONGLONG)i * 10000000ULL;
			HANDLE		fh;

			_snprintf (fname, sizeof(fname), "%s\\kingpin-20260101-0000%02d.log", crashdir, i);
			fp = fopen (fname, "wb");
			if (fp)
			{
				fprintf (fp, "dummy crash %d\n", i);
				fclose (fp);
			}
			ft.dwLowDateTime = (DWORD)(t64 & 0xFFFFFFFFu);
			ft.dwHighDateTime = (DWORD)(t64 >> 32);
			fh = CreateFileA (fname, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
			if (fh != INVALID_HANDLE_VALUE)
			{
				SetFileTime (fh, &ft, &ft, &ft);
				CloseHandle (fh);
			}
		}
		CHECK (CountAllCrashFiles () == 26, "seeded 26 crash files");
		Sys_InstallCrashHandler ();
		CHECK (CountAllCrashFiles () == 20, "Sys_InstallCrashHandler pruned kpx_crash/ down to 20 files (got %d)", CountAllCrashFiles ());
		_snprintf (fname, sizeof(fname), "%s\\kingpin-20260101-000001.log", crashdir);
		CHECK (GetFileAttributesA (fname) == INVALID_FILE_ATTRIBUTES, "oldest file 01 pruned");
		_snprintf (fname, sizeof(fname), "%s\\kingpin-20260101-000006.log", crashdir);
		CHECK (GetFileAttributesA (fname) == INVALID_FILE_ATTRIBUTES, "6th oldest file 06 pruned");
		_snprintf (fname, sizeof(fname), "%s\\kingpin-20260101-000007.log", crashdir);
		CHECK (GetFileAttributesA (fname) != INVALID_FILE_ATTRIBUTES, "file 07 kept");
		_snprintf (fname, sizeof(fname), "%s\\kingpin-20260101-000026.log", crashdir);
		CHECK (GetFileAttributesA (fname) != INVALID_FILE_ATTRIBUTES, "newest file 26 kept");

		/* Triggering another report must still keep total files <= 20 */
		__try
		{
			WriteThroughNull ();
		}
		__except (Filter (GetExceptionInformation ()))
		{
		}
		CHECK (CountAllCrashFiles () <= 20, "new crash report keeps kpx_crash/ capped at <= 20 files (got %d)", CountAllCrashFiles ());
	}

	// ---- 4. Step 6.4: Sys_CrashUnlockDisplay re-entrancy & inner __try/__except fault guard ----
	g_unlock_hook_calls = 0;
	Sys_SetCrashUnlockHook (FaultingUnlockHook);
	Sys_CrashUnlockDisplay ();
	Sys_CrashUnlockDisplay ();
	CHECK (g_unlock_hook_calls == 1, "Sys_CrashUnlockDisplay caught hook fault and ran exactly once (got %d)", g_unlock_hook_calls);
	Sys_SetCrashUnlockHook (NULL);

	EmptyCrashDir ();
	RemoveDirectoryA (crashdir);
	printf ("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
