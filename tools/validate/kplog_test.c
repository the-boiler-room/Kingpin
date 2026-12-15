/*
 * kplog_test.c: offline test of the logging framework (src/engine/qcommon/kplog.c). No game: the few engine functions
 * kplog.c calls are stubbed here. build-opt.cmd logtest, then build-opt\logtest\kplog_test.exe. Exit 0 when every check passes.
 */
#include "../../src/engine/qcommon/qcommon.h"
#include <windows.h>

static int	checks, failures;

#define CHECK(c, ...)	do { checks++; if (!(c)) { failures++; printf ("FAIL %s:%i: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

// ---- stubs of the engine ----------------------------------------------------------------------------------------------

cvar_t	*developer, *verbose, *cvar_vars;
static cvar_t	cvars[16];
static int		ncvars;
static char		printed[8192];
static int		levels_changed;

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

static void SetCvar (char *name, char *value)
{
	cvar_t	*v = Cvar_Get (name, value, 0);

	v->string = _strdup (value);
	v->value = (float)atof (value);
	v->modified = true;
}

void Com_Printf (char *fmt, ...)
{
	va_list	a;
	size_t	n = strlen (printed);

	va_start (a, fmt);
	_vsnprintf (printed + n, sizeof(printed) - n - 1, fmt, a);
	va_end (a);
}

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
	size_t		n;

	if (!dir[0])
	{
		GetTempPathA (sizeof(dir), dir);
		n = strlen (dir);
		while (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
			dir[--n] = 0;
	}
	return dir;
}
void FS_CreatePath (char *path)						{ (void)path; }
int Sys_Milliseconds (void)							{ return (int)GetTickCount (); }
void Con_LogLevelsChanged (void)					{ levels_changed++; }

// ---- the console sink: collects what it is given ----------------------------------------------------------------------

static char	sink[65536];
static int	sink_calls, sink_last_area, sink_last_level, sink_last_flags;

static void Sink (int area, int level, int flags, const char *frag, unsigned seq)
{
	(void)seq;
	sink_calls++;
	sink_last_area = area;
	sink_last_level = level;
	sink_last_flags = flags;
	if (strlen (sink) + strlen (frag) < sizeof(sink) - 1)
		strcat (sink, frag);
}

// ---- helpers ----------------------------------------------------------------------------------------------------------

static logrecord_t	R;
static char			Rbuf[8192];

static int Last (int back)		// the record `back` before the newest (0 = the newest)
{
	return KPLog_Record (KPLog_Next () - 1 - back, &R, Rbuf, sizeof(Rbuf));
}

static char *ReadFileText (const char *path)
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

static int CountLines (const char *s)
{
	int	n = 0;

	for ( ; *s ; s++)
		if (*s == '\n')
			n++;
	return n;
}

int main (void)
{
	unsigned char	lv[LA_NUM];
	unsigned		before, first;
	char			path[MAX_PATH], big[3001], *text, *p;
	int				i, ok;

	KPLog_Init ();
	KPLog_SetConsoleSink (Sink);

	// ---- startup facts ----
	CHECK (KPLog_Next () >= 3, "startup records: %u", KPLog_Next ());
	ok = 0;
	for (i = 0 ; i < 3 ; i++)
		if (Last (i) && (R.flags & LF_EVENT) && !strncmp (R.text, "module name=kingpin.exe", 23) && strstr (R.text, "sha256="))
			ok = 1;
	CHECK (ok, "the exe's module event with its sha256");
	CHECK (R.level == LL_DEBUG && (R.flags & LF_HEADER) && !KPLog_ConsoleWants (R.area, R.level, R.flags), "startup facts are header records, not console lines");

	// ---- level specs ----
	CHECK (KPLog_ParseSpec ("info", lv) && lv[LA_CORE] == LL_INFO && lv[LA_PERF] == LL_INFO, "info");
	CHECK (KPLog_ParseSpec ("debug,render=trace,net=off", lv) && lv[LA_CORE] == LL_DEBUG && lv[LA_RENDER] == LL_TRACE && lv[LA_NET] == LL_OFF, "mixed");
	CHECK (KPLog_ParseSpec ("render=warn", lv) && lv[LA_CORE] == LL_OFF && lv[LA_RENDER] == LL_WARN, "areas start off");
	CHECK (KPLog_ParseSpec ("*=warn,game=info", lv) && lv[LA_FS] == LL_WARN && lv[LA_GAME] == LL_INFO, "star");
	CHECK (KPLog_ParseSpec ("render=5, map=1", lv) && lv[LA_RENDER] == LL_TRACE && lv[LA_MAP] == LL_ERROR, "numbers and spaces");
	CHECK (KPLog_ParseSpec ("INFO,Render=Debug", lv) && lv[LA_RENDER] == LL_DEBUG, "case");
	CHECK (KPLog_ParseSpec ("", lv) && lv[LA_CORE] == LL_OFF, "empty is all off");
	CHECK (!KPLog_ParseSpec ("loud", lv), "unknown level");
	CHECK (!KPLog_ParseSpec ("graphics=info", lv), "unknown area");

	// ---- quoting ----
	CHECK (!strcmp (KPLog_Q ("pv_h"), "pv_h"), "plain: %s", KPLog_Q ("pv_h"));
	CHECK (!strcmp (KPLog_Q ("a b"), "\"a b\""), "space: %s", KPLog_Q ("a b"));
	CHECK (!strcmp (KPLog_Q ("say \"hi\"\n"), "\"say \\\"hi\\\"\\n\""), "escapes: %s", KPLog_Q ("say \"hi\"\n"));
	CHECK (!strcmp (KPLog_Q (""), "\"\""), "empty: %s", KPLog_Q (""));
	CHECK (!strcmp (KPLog_Q ("k=v"), "\"k=v\""), "equals: %s", KPLog_Q ("k=v"));
	CHECK (!strcmp (KPLog_Q ("\xc8\xe9"), "\"Hi\""), "top bit stripped: %s", KPLog_Q ("\xc8\xe9"));

	// ---- fragments become one record ----
	before = KPLog_Next ();
	sink[0] = 0;
	KPLog_Print (LA_CORE, LL_INFO, 0, "abc");
	KPLog_Print (LA_CORE, LL_INFO, 0, "def\n");
	CHECK (KPLog_Next () == before + 1, "one record from two fragments");
	CHECK (Last (0) && !strcmp (R.text, "abcdef") && R.level == LL_INFO && R.area == LA_CORE, "text '%s'", R.text);
	CHECK (!strcmp (sink, "abcdef\n"), "console got the fragments: '%s'", sink);

	// a later fragment raises the level, never lowers it
	KPLog_Print (LA_FS, LL_INFO, 0, "x ");
	KPLog_Print (LA_FS, LL_WARN, 0, "y ");
	KPLog_Print (LA_FS, LL_INFO, 0, "z\n");
	CHECK (Last (0) && !strcmp (R.text, "x y z") && R.level == LL_WARN && R.area == LA_FS, "upgrade: '%s' level %i", R.text, R.level);

	// ...but an info continuation does not lift a debug line ("...setting mode 0:" then " 3840 2160 FS\n")
	KPLog_Print (LA_RENDER, LL_DEBUG, 0, "...setting mode 0:");
	KPLog_Print (LA_RENDER, LL_INFO, 0, " 3840 2160 FS\n");
	CHECK (Last (0) && !strcmp (R.text, "...setting mode 0: 3840 2160 FS") && R.level == LL_DEBUG, "continuation: '%s' level %i", R.text, R.level);

	// the per-level counts (an event's warnings=N)
	before = KPLog_Count (LL_WARN);
	KPLog_Print (LA_CORE, LL_WARN, 0, "WARNING: counted\n");
	KPLog_Print (LA_CORE, LL_INFO, 0, "not counted as a warning\n");
	CHECK (KPLog_Count (LL_WARN) == before + 1, "warning count %u -> %u", before, KPLog_Count (LL_WARN));

	// \r: the line is overwritten on screen and makes no record
	before = KPLog_Next ();
	sink[0] = 0;
	KPLog_Print (LA_CORE, LL_INFO, 0, "progress\r");
	KPLog_Print (LA_CORE, LL_INFO, 0, "real line\n");
	CHECK (KPLog_Next () == before + 1 && Last (0) && !strcmp (R.text, "real line"), "carriage return: '%s'", R.text);
	CHECK (!strcmp (sink, "progress\rreal line\n"), "the console still sees the \\r: '%s'", sink);

	// \1: the alternate characters, as a flag
	KPLog_Print (LA_CORE, LL_INFO, 0, "\001green\n");
	CHECK (Last (0) && !strcmp (R.text, "green") && (R.flags & LF_ALT), "alt: '%s' %i", R.text, R.flags);

	// several lines in one print, and an unfinished one
	before = KPLog_Next ();
	KPLog_Print (LA_CORE, LL_INFO, 0, "a\nb\nc");
	CHECK (KPLog_Next () == before + 2, "two complete lines");
	CHECK (Last (1) && !strcmp (R.text, "a"), "a");
	CHECK (Last (0) && !strcmp (R.text, "b"), "b");
	KPLog_Print (LA_CORE, LL_INFO, 0, "\n");
	CHECK (Last (0) && !strcmp (R.text, "c"), "c finished by the next print");

	// empty lines are records (the console's spacing) but not file lines (checked below)
	before = KPLog_Next ();
	KPLog_Print (LA_CORE, LL_INFO, 0, "\n");
	CHECK (KPLog_Next () == before + 1 && Last (0) && R.len == 0, "empty line record");

	// chat flag
	KPLog_Print (LA_GAME, LL_INFO, LF_CHAT, "Joe: hi\n");
	CHECK (Last (0) && (R.flags & LF_CHAT) && R.area == LA_GAME, "chat flag");

	// ---- what is kept ----
	before = KPLog_Next ();
	KPLog_Print (LA_CORE, LL_DEBUG, 0, "debug kept\n");
	KPLog_Print (LA_CORE, LL_TRACE, 0, "trace dropped\n");
	CHECK (KPLog_Next () == before + 1 && Last (0) && !strcmp (R.text, "debug kept"), "default keep is debug");
	CHECK (!KPLOG_ON (LA_CORE, LL_TRACE) && KPLOG_ON (LA_CORE, LL_DEBUG), "the cheap test agrees");

	// the console sees info, not debug, and always the game
	CHECK (KPLog_ConsoleWants (LA_CORE, LL_INFO, 0) && !KPLog_ConsoleWants (LA_CORE, LL_DEBUG, 0), "console info");
	sink[0] = 0;
	KPLog_Print (LA_CORE, LL_DEBUG, 0, "hidden\n");
	CHECK (!sink[0], "debug did not reach the console: '%s'", sink);

	// ---- events ----
	before = KPLog_Next ();
	sink[0] = 0;
	KPLog_Event (LA_MAP, LL_INFO, "map.load", "map=%s ms=%d", "pv_h", 812);
	CHECK (KPLog_Next () == before + 1 && Last (0) && !strcmp (R.text, "map.load map=pv_h ms=812") && (R.flags & LF_EVENT) && R.area == LA_MAP, "event '%s'", R.text);
	CHECK (!strcmp (sink, "map.load map=pv_h ms=812\n") && (sink_last_flags & LF_EVENT), "event to the console: '%s'", sink);
	KPLog_Event (LA_MAP, LL_INFO, "bare", "");
	CHECK (Last (0) && !strcmp (R.text, "bare"), "event without fields: '%s'", R.text);
	before = KPLog_Next ();
	KPLOG (LA_PERF, LL_TRACE, "never", "x=%d", 1);
	CHECK (KPLog_Next () == before, "a disabled KPLOG makes nothing");

	// ---- the cvars and the file ----
	_snprintf (path, sizeof(path), "%s/kplog_test.log", Sys_LogDir ());
	path[sizeof(path) - 1] = 0;
	DeleteFileA (path);
	SetCvar ("log_file", "kplog_test.log");
	SetCvar ("log_level", "info,map=debug");
	SetCvar ("log_private", "0");
	KPLog_InitCvars ();
	CHECK (!strcmp (KPLog_FileName (), path), "file open: '%s'", KPLog_FileName ());
	KPLog_Print (LA_MAP, LL_DEBUG, 0, "map debug line\n");
	KPLog_Print (LA_CORE, LL_DEBUG, 0, "core debug line\n");
	KPLog_Print (LA_CORE, LL_WARN, 0, "WARNING: flushed at once\n");
	text = ReadFileText (path);
	CHECK (!strncmp (text, "t=", 2) && strstr (text, " ev=log.start ") != NULL, "first line is log.start");
	CHECK (strstr (text, "lvl=debug area=core ev=module name=kingpin.exe") != NULL, "startup header replayed although core is at info");
	CHECK (strstr (text, "ev=process ") != NULL && strstr (text, "ev=system ") != NULL, "process and system header lines");
	CHECK (strstr (text, "lvl=info area=core ev=print msg=abcdef\n") != NULL, "a print line");
	CHECK (strstr (text, "lvl=info area=map ev=map.load map=pv_h ms=812\n") != NULL, "an event line");
	CHECK (strstr (text, "ev=print chat=1 msg=\"Joe: hi\"") != NULL, "chat line");
	CHECK (strstr (text, "msg=\"map debug line\"") != NULL, "map=debug reaches the file");
	CHECK (strstr (text, "core debug line") == NULL, "core debug does not");
	CHECK (strstr (text, "lvl=warn area=core ev=print msg=\"WARNING: flushed at once\"") != NULL, "warning flushed without a frame");
	CHECK (strstr (text, "msg=\"\"") == NULL, "no empty print lines in the file");
	// every line has the fixed prefix
	ok = 1;
	for (p = text ; *p ; )
	{
		char *e = strchr (p, '\n');

		if (!e)
		{
			ok = 0;		// a line without its newline
			break;
		}
		if (strncmp (p, "t=", 2) || !strstr (p, " f=") || !strstr (p, " lvl=") || !strstr (p, " area=") || !strstr (p, " ev="))
			ok = 0;
		p = e + 1;
	}
	CHECK (ok, "every line is t= f= lvl= area= ev=");

	// buffered until the frame ends
	i = CountLines (ReadFileText (path));
	KPLog_Print (LA_CORE, LL_INFO, 0, "buffered\n");
	CHECK (CountLines (ReadFileText (path)) == i, "info waits for the frame");
	KPLog_Frame ();
	CHECK (CountLines (ReadFileText (path)) == i + 1, "and is written at its end");
	CHECK (KPLog_FrameCount () == 1, "frame count");

	// changing the console level tells the console
	levels_changed = 0;
	SetCvar ("con_loglevel", "warn");
	KPLog_Frame ();
	CHECK (levels_changed == 1 && !KPLog_ConsoleWants (LA_CORE, LL_INFO, 0) && KPLog_ConsoleWants (LA_CORE, LL_WARN, 0), "con_loglevel warn");
	CHECK (KPLog_ConsoleWants (LA_GAME, LL_INFO, LF_CHAT), "the game still reaches the console");
	SetCvar ("con_loglevel", "rubbish");
	printed[0] = 0;
	KPLog_Frame ();
	CHECK (strstr (printed, "WARNING: con_loglevel") != NULL && KPLog_ConsoleWants (LA_CORE, LL_INFO, 0), "a bad spec warns and falls back to info");

	// developer + verbose show debug on the console (Com_DPrintf's old switch)
	developer = Cvar_Get ("developer", "1", 0);
	developer->value = 1;
	verbose = Cvar_Get ("verbose", "1", 0);
	verbose->value = 1;
	KPLog_Frame ();
	CHECK (KPLog_ConsoleWants (LA_CORE, LL_DEBUG, 0), "developer and verbose");
	developer->value = 0;
	KPLog_Frame ();
	CHECK (!KPLog_ConsoleWants (LA_CORE, LL_DEBUG, 0), "and back");

	// a crash line goes to the file at once
	KPLog_CrashLine ("crash code=0xc0000005 kind=access_violation at=ref_gl.dll+0x1234");
	CHECK (strstr (ReadFileText (path), "lvl=error area=core ev=crash code=0xc0000005") != NULL, "crash line in the file");

	// closing the file: log_file ""
	SetCvar ("log_file", "");
	KPLog_Frame ();
	CHECK (!KPLog_FileName ()[0], "file closed");

	// ---- the ring wraps (records and text) ----
	for (i = 0 ; i < 20000 ; i++)
		KPLog_Printf (LA_CORE, LL_INFO, "line %d\n", i);
	first = KPLog_First ();
	CHECK (first > 0 && KPLog_Next () - first <= 16384, "record ring wrapped: first %u next %u", first, KPLog_Next ());
	CHECK (KPLog_Record (first, &R, Rbuf, sizeof(Rbuf)) && !KPLog_Record (first - 1, &R, Rbuf, sizeof(Rbuf)), "first is the oldest");
	CHECK (Last (0) && !strcmp (R.text, "line 19999"), "newest '%s'", R.text);

	for (i = 0 ; i < 3000 ; i++)
		big[i] = 'a' + i % 26;
	big[3000] = 0;
	for (i = 0 ; i < 500 ; i++)		// 1.5 MB of text through a 1 MB ring
	{
		big[0] = 'A' + i % 26;
		KPLog_Printf (LA_CORE, LL_INFO, "%s\n", big);
	}
	first = KPLog_First ();
	ok = 1;
	for (i = 0 ; i < 300 ; i++)
	{
		big[0] = 'A' + (499 - i) % 26;
		if (!Last (i) || R.len != 3000 || strcmp (R.text, big))
			ok = 0;
	}
	CHECK (ok, "the newest big records read back whole across the text wrap");
	CHECK (KPLog_Next () - first < 400, "text ring holds about 1 MB: %u records", KPLog_Next () - first);

	DeleteFileA (path);
	printf ("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
