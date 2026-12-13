/*
Copyright (C) 2026 The kp-engine contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/
/*
 * kplog.c: the logging framework (new in this engine, not in the original game). See kplog.h.
 *
 * Records live in a ring (16384 headers, 1 MB of text). The console draws from it, the file sink formats each record as
 * one logfmt line into a 64 KB buffer that goes to disk at the end of the frame (at once for warnings and errors), and
 * a crash report writes the ring out. Text arrives as Com_Printf fragments; a record is made at each newline.
 */
#include "qcommon.h"
#include "kplog.h"
#include <windows.h>
#include <wincrypt.h>
#include <intrin.h>

unsigned char	kplog_max[LA_NUM];
const char		*kplog_area_names[LA_NUM] = { "core", "fs", "net", "server", "client", "game", "sound", "input", "video", "render", "model", "map", "perf" };
const char		*kplog_level_names[LL_NUM] = { "off", "error", "warn", "info", "debug", "trace" };

static unsigned char	lv_keep[LA_NUM], lv_con[LA_NUM], lv_file[LA_NUM];
static cvar_t	*log_file, *log_level, *log_keep, *log_flush, *con_loglevel;
static int		log_inited;
static CRITICAL_SECTION	log_cs;
static LARGE_INTEGER	log_t0, log_freq;
static int		log_frame;
static unsigned	log_count[LL_NUM];	// records made per level (KPLog_Count)
static kplog_consink_t	log_consink;

// ---------------------------------------------------------------------------------------------------------------------
// the ring

#define RING_RECS	16384			// a power of two
#define RING_TEXT	(1 << 20)		// a power of two
#define MAX_LINE	4096

// the console: info, but the perf windows (every perf_window seconds) only in the file and the ring
#define CON_LOGLEVEL_DEFAULT	"info,perf=warn"

typedef struct
{
	double			t;
	int				frame, realtime;
	unsigned		off;			// text_next when the text was written
	unsigned short	len;
	unsigned char	level, area, flags;
} rec_t;

static rec_t	ring_recs[RING_RECS];
static unsigned	rec_next;
static char		ring_text[RING_TEXT];
static unsigned	text_next;

// the line being assembled from fragments
static char		pend[MAX_LINE];
static int		pend_len, pend_active, pend_area, pend_level, pend_flags;

// the file sink
static HANDLE	file_h = INVALID_HANDLE_VALUE;
static char		file_name[MAX_OSPATH];
static char		file_buf[65536];
static int		file_len;

static void Lock (void)		{ EnterCriticalSection (&log_cs); }
static void Unlock (void)	{ LeaveCriticalSection (&log_cs); }

double KPLog_Time (void)
{
	LARGE_INTEGER	t;

	if (!log_inited)
		return 0;
	QueryPerformanceCounter (&t);
	return (double)(t.QuadPart - log_t0.QuadPart) / (double)log_freq.QuadPart;
}

unsigned KPLog_Count (int level)
{
	return (unsigned)level < LL_NUM ? log_count[level] : 0;
}

int KPLog_FrameCount (void)
{
	return log_frame;
}

static int RecValid (unsigned seq)
{
	rec_t	*r;

	if (rec_next - seq > RING_RECS || seq == rec_next)
		return 0;
	r = &ring_recs[seq & (RING_RECS - 1)];
	return text_next - r->off <= RING_TEXT;
}

unsigned KPLog_First (void)
{
	unsigned	seq;

	Lock ();
	seq = rec_next > RING_RECS ? rec_next - RING_RECS : 0;
	while (seq != rec_next && !RecValid (seq))
		seq++;
	Unlock ();
	return seq;
}

unsigned KPLog_Next (void)
{
	return rec_next;
}

static void CopyOut (unsigned off, int len, char *buf)
{
	int		i, p;

	p = off & (RING_TEXT - 1);
	if (p + len <= RING_TEXT)
		memcpy (buf, ring_text + p, len);
	else
	{
		i = RING_TEXT - p;
		memcpy (buf, ring_text + p, i);
		memcpy (buf + i, ring_text, len - i);
	}
	buf[len] = 0;
}

int KPLog_Record (unsigned seq, logrecord_t *out, char *buf, int bufsize)
{
	rec_t	*r;
	int		len;

	Lock ();
	if (!RecValid (seq))
	{
		Unlock ();
		return 0;
	}
	r = &ring_recs[seq & (RING_RECS - 1)];
	len = r->len < bufsize - 1 ? r->len : bufsize - 1;
	CopyOut (r->off, len, buf);
	out->seq = seq;
	out->t = r->t;
	out->frame = r->frame;
	out->realtime = r->realtime;
	out->level = r->level;
	out->area = r->area;
	out->flags = r->flags;
	out->len = len;
	out->text = buf;
	Unlock ();
	return 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// formatting

// s quoted for logfmt when it needs it (space, quote, '=', control or top-bit characters, empty); 8 rotating buffers
const char *KPLog_Q (const char *s)
{
	static char		bufs[8][1024];
	static int		which;
	char			*o, *b;
	const unsigned char	*p;
	int				need;

	b = bufs[which++ & 7];
	need = !*s;
	for (p = (const unsigned char *)s ; *p && !need ; p++)
		if (*p <= ' ' || *p == '"' || *p == '=' || *p == '\\' || *p >= 127)
			need = 1;
	if (!need)
	{
		Com_sprintf (b, sizeof(bufs[0]), "%s", (char *)s);
		return b;
	}
	o = b;
	*o++ = '"';
	for (p = (const unsigned char *)s ; *p && o < b + sizeof(bufs[0]) - 6 ; p++)
	{
		unsigned c = *p & 0x7f;		// the console's coloured characters are plain text in a file

		if (c == '"' || c == '\\')
		{
			*o++ = '\\';
			*o++ = (char)c;
		}
		else if (c == '\n')
		{
			*o++ = '\\';
			*o++ = 'n';
		}
		else if (c == '\t')
		{
			*o++ = '\\';
			*o++ = 't';
		}
		else if (c < ' ' || c == 127)
			o += sprintf (o, "\\x%02x", c);
		else
			*o++ = (char)c;
	}
	*o++ = '"';
	*o = 0;
	return b;
}

// one record as one file line (with the newline); returns its length
static int FormatLine (double t, int frame, int level, int area, int flags, const char *text, char *out, int outsize)
{
	int		n;

	n = _snprintf (out, outsize, "t=%.3f f=%d lvl=%s area=%s ", t, frame, kplog_level_names[level], kplog_area_names[area]);
	if (n < 0)
		n = 0;
	if (flags & LF_EVENT)
		n += _snprintf (out + n, outsize - n, "ev=%s", text);
	else
		n += _snprintf (out + n, outsize - n, "ev=print%s msg=%s", (flags & LF_CHAT) ? " chat=1" : "", KPLog_Q (text));
	if (n < 0 || n > outsize - 2)
		n = outsize - 2;
	out[n++] = '\n';
	out[n] = 0;
	return n;
}

// ---------------------------------------------------------------------------------------------------------------------
// the file sink

static void FileWriteRaw (const char *s, int len)
{
	DWORD	written;

	if (file_h != INVALID_HANDLE_VALUE)
		WriteFile (file_h, s, len, &written, NULL);
}

void KPLog_Flush (void)
{
	if (file_len)
	{
		FileWriteRaw (file_buf, file_len);
		file_len = 0;
	}
}

static void FileAppend (const char *s, int len)
{
	if (file_h == INVALID_HANDLE_VALUE)
		return;
	if (file_len + len > (int)sizeof(file_buf))
		KPLog_Flush ();
	if (len > (int)sizeof(file_buf))
	{
		FileWriteRaw (s, len);
		return;
	}
	memcpy (file_buf + file_len, s, len);
	file_len += len;
}

static void FileRecord (double t, int frame, int level, int area, int flags, const char *text)
{
	char	line[MAX_LINE + 256];
	int		n;

	if (file_h == INVALID_HANDLE_VALUE || (level > lv_file[area] && !(flags & LF_HEADER)))
		return;
	if (!(flags & LF_EVENT) && !text[0])
		return;		// the console's spacing lines say nothing in a file
	n = FormatLine (t, frame, level, area, flags, text, line, sizeof(line));
	FileAppend (line, n);
	if (level <= LL_WARN || (log_flush && log_flush->value))
		KPLog_Flush ();
}

// ---------------------------------------------------------------------------------------------------------------------
// records

static void Commit (int area, int level, int flags, const char *text, int len)
{
	rec_t		*r;
	unsigned	p;
	int			i;

	if (len > 65535)
		len = 65535;
	r = &ring_recs[rec_next & (RING_RECS - 1)];
	r->t = KPLog_Time ();
	r->frame = log_frame;
	r->realtime = Sys_Milliseconds ();
	r->off = text_next;
	r->len = (unsigned short)len;
	r->level = (unsigned char)level;
	r->area = (unsigned char)area;
	r->flags = (unsigned char)flags;
	p = text_next & (RING_TEXT - 1);
	if (p + len <= RING_TEXT)
		memcpy (ring_text + p, text, len);
	else
	{
		i = RING_TEXT - p;
		memcpy (ring_text + p, text, i);
		memcpy (ring_text, text + i, len - i);
	}
	text_next += len;
	rec_next++;
	log_count[level]++;
	FileRecord (r->t, r->frame, level, area, flags, text);
}

// kplog_max covers the console's levels too (Recompute), so one test says whether any sink wants it
static int Wanted (int area, int level, int flags)
{
	if ((unsigned)area >= LA_NUM)
		return 0;
	return level <= kplog_max[area];
}

void KPLog_Print (int area, int level, int flags, const char *text)
{
	const char	*s;
	int			wanted;

	if (!log_inited)
		KPLog_Init ();
	if ((unsigned)area >= LA_NUM)
		area = LA_CORE;
	Lock ();
	for (s = text ; *s ; )
	{
		const char	*e;
		int			n;

		if (!pend_active)
		{
			pend_active = 1;
			pend_area = area;
			pend_level = level;
			pend_flags = flags & ~LF_EVENT;
			pend_len = 0;
			if (*s == 1 || *s == 2)
			{
				pend_flags |= LF_ALT;		// the console draws the line in the alternate characters
				s++;
				continue;
			}
		}
		else if (level < pend_level && level <= LL_WARN)
			pend_level = level;		// a later fragment can make the line a warning or error, never lift detail to info

		wanted = Wanted (pend_area, pend_level, pend_flags);
		for (e = s ; *e && *e != '\n' && *e != '\r' ; e++)
			;
		if (*e)
			e++;		// the fragment includes its newline or carriage return
		n = (int)(e - s);
		if (wanted)
		{
			if (log_consink && KPLog_ConsoleWants (pend_area, pend_level, pend_flags))
			{
				char	frag[MAX_LINE];
				int		k = n < MAX_LINE - 1 ? n : MAX_LINE - 1;

				memcpy (frag, s, k);
				frag[k] = 0;
				log_consink (pend_area, pend_level, pend_flags, frag, rec_next);
			}
			if (e[-1] != '\n' && e[-1] != '\r')
			{
				int k = n < MAX_LINE - 1 - pend_len ? n : MAX_LINE - 1 - pend_len;
				memcpy (pend + pend_len, s, k);
				pend_len += k;
			}
			else
			{
				int k = n - 1 < MAX_LINE - 1 - pend_len ? n - 1 : MAX_LINE - 1 - pend_len;
				memcpy (pend + pend_len, s, k);
				pend_len += k;
			}
		}
		if (e[-1] == '\n')
		{
			pend[pend_len] = 0;
			if (wanted && pend_level <= kplog_max[pend_area])
				Commit (pend_area, pend_level, pend_flags, pend, pend_len);
			pend_active = 0;
		}
		else if (e[-1] == '\r')
			pend_active = 0;		// the line is overwritten on screen (a progress line); it makes no record
		s = e;
	}
	Unlock ();
}

void KPLog_Printf (int area, int level, const char *fmt, ...)
{
	va_list	args;
	char	msg[MAX_LINE];

	if (!log_inited)
		KPLog_Init ();
	if ((unsigned)area >= LA_NUM)
		area = LA_CORE;
	if (level > kplog_max[area])
		return;
	va_start (args, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, args);
	va_end (args);
	msg[sizeof(msg) - 1] = 0;
	KPLog_Print (area, level, 0, msg);
}

static void EventFlagsV (int area, int level, int flags, const char *event, const char *fmt, char *args)
{
	char	msg[MAX_LINE];
	int		n;

	if (!log_inited)
		KPLog_Init ();
	if ((unsigned)area >= LA_NUM)
		area = LA_CORE;
	flags |= LF_EVENT;
	if (!(flags & LF_HEADER) && !Wanted (area, level, flags))
		return;
	n = _snprintf (msg, sizeof(msg) - 2, "%s%s", event, (fmt && fmt[0]) ? " " : "");
	if (n < 0)
		n = sizeof(msg) - 2;
	if (fmt && fmt[0])
	{
		int k = _vsnprintf (msg + n, sizeof(msg) - 2 - n, fmt, args);
		n = k < 0 ? (int)sizeof(msg) - 2 : n + k;
	}
	msg[n] = 0;
	Lock ();
	if (log_consink && KPLog_ConsoleWants (area, level, flags))
	{
		msg[n] = '\n';
		msg[n + 1] = 0;
		log_consink (area, level, flags, msg, rec_next);
		msg[n] = 0;
	}
	if (level <= kplog_max[area] || (flags & LF_HEADER))
		Commit (area, level, flags, msg, n);
	Unlock ();
}

void KPLog_EventV (int area, int level, const char *event, const char *fmt, char *args)
{
	EventFlagsV (area, level, 0, event, fmt, args);
}

// a fact about the run: kept whatever log_keep says, always written to the log file, at debug on the console
static void HeaderEvent (const char *event, const char *fmt, ...)
{
	va_list	args;

	va_start (args, fmt);
	EventFlagsV (LA_CORE, LL_DEBUG, LF_HEADER, event, fmt, args);
	va_end (args);
}

// a header event from elsewhere in the engine (a fact about the run that must reach the log file whatever the levels)
void KPLog_Header (const char *event, const char *fmt, ...)
{
	va_list	args;

	va_start (args, fmt);
	EventFlagsV (LA_CORE, LL_DEBUG, LF_HEADER, event, fmt, args);
	va_end (args);
}

void KPLog_Event (int area, int level, const char *event, const char *fmt, ...)
{
	va_list	args;

	va_start (args, fmt);
	KPLog_EventV (area, level, event, fmt, args);
	va_end (args);
}

// ---------------------------------------------------------------------------------------------------------------------
// levels

// "info", "debug,render=trace,net=off", "*=warn,game=info": items apply left to right from "all off"; a bare level is every area
int KPLog_ParseSpec (const char *spec, unsigned char *levels)
{
	char	item[64], *eq;
	int		i, j, a, l, len;
	const char	*p;

	memset (levels, LL_OFF, LA_NUM);
	for (p = spec ; *p ; )
	{
		while (*p == ',' || *p == ' ' || *p == ';')
			p++;
		for (len = 0 ; p[len] && p[len] != ',' && p[len] != ' ' && p[len] != ';' ; len++)
			;
		if (!len)
			break;
		if (len >= (int)sizeof(item))
			return 0;
		memcpy (item, p, len);
		item[len] = 0;
		p += len;

		eq = strchr (item, '=');
		if (eq)
			*eq++ = 0;
		l = -1;
		for (j = 0 ; j < LL_NUM ; j++)
			if (!Q_stricmp (eq ? eq : item, (char *)kplog_level_names[j]))
				l = j;
		if (l < 0 && (eq ? eq : item)[0] >= '0' && (eq ? eq : item)[0] <= '5' && !(eq ? eq : item)[1])
			l = (eq ? eq : item)[0] - '0';
		if (l < 0)
			return 0;
		if (!eq || !strcmp (item, "*"))
		{
			memset (levels, l, LA_NUM);
			continue;
		}
		a = -1;
		for (i = 0 ; i < LA_NUM ; i++)
			if (!Q_stricmp (item, (char *)kplog_area_names[i]))
				a = i;
		if (a < 0)
			return 0;
		levels[a] = (unsigned char)l;
	}
	return 1;
}

int KPLog_ConsoleWants (int area, int level, int flags)
{
	if ((unsigned)area >= LA_NUM)
		return 0;
	if (area == LA_GAME && level <= LL_INFO)
		return 1;		// what the game says to the player (chat, obituaries, pickups) always reaches the console
	return level <= lv_con[area];
}

static void Recompute (void)
{
	int		i;

	for (i = 0 ; i < LA_NUM ; i++)
	{
		unsigned char m = lv_keep[i];

		if (lv_con[i] > m)
			m = lv_con[i];
		if (file_h != INVALID_HANDLE_VALUE && lv_file[i] > m)
			m = lv_file[i];
		kplog_max[i] = m;
	}
	if (kplog_max[LA_GAME] < LL_INFO)
		kplog_max[LA_GAME] = LL_INFO;	// the console always shows these (KPLog_ConsoleWants), so the ring keeps them
}

static void ParseCvar (cvar_t *var, unsigned char *levels, const char *fallback)
{
	if (!KPLog_ParseSpec (var->string, levels))
	{
		KPLog_ParseSpec (fallback, levels);
		Com_Printf ("WARNING: %s \"%s\": expected levels like \"info,render=debug,net=off\" (levels off error warn info debug trace;"
			" areas core fs net server client game sound input video render model map perf); using \"%s\"\n", var->name, var->string, fallback);
	}
}

static void ConsoleLevels (void)
{
	int		i;

	ParseCvar (con_loglevel, lv_con, CON_LOGLEVEL_DEFAULT);
	// Com_DPrintf's old switch: developer and verbose show the debug records
	if (developer && developer->value && verbose && verbose->value)
		for (i = 0 ; i < LA_NUM ; i++)
			if (lv_con[i] < LL_DEBUG)
				lv_con[i] = LL_DEBUG;
}

// ---------------------------------------------------------------------------------------------------------------------
// facts about the machine (into the ring at startup, so every log and every crash report has them)

static void Sha256File (const char *path, char *hex)
{
	HCRYPTPROV	prov = 0;
	HCRYPTHASH	hash = 0;
	HANDLE		f;
	BYTE		buf[65536], digest[32];
	DWORD		got, dlen = sizeof(digest);
	int			i, ok = 0;

	strcpy (hex, "unknown");
	f = CreateFileA (path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return;
	if (CryptAcquireContextA (&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) && CryptCreateHash (prov, CALG_SHA_256, 0, 0, &hash))
	{
		ok = 1;
		while (ReadFile (f, buf, sizeof(buf), &got, NULL) && got)
			if (!CryptHashData (hash, buf, got, 0))
				ok = 0;
		if (ok && CryptGetHashParam (hash, HP_HASHVAL, digest, &dlen, 0) && dlen == 32)
			for (i = 0 ; i < 32 ; i++)
				sprintf (hex + i * 2, "%02x", digest[i]);
	}
	if (hash)
		CryptDestroyHash (hash);
	if (prov)
		CryptReleaseContext (prov, 0);
	CloseHandle (f);
}

// Windows' compatibility fixes are DLLs it loads into a process it has an entry for (chosen by executable name and the
// files beside it); which of them are loaded, comma separated, or "-"
const char *KPLog_ShimDlls (void)
{
	static const char	*dlls[] = { "AcGenral", "AcSpecfc", "AcLayers", "AcXtrnal", "AcWinRT" };
	static char			list[80];
	char				name[32];
	int					i;

	list[0] = 0;
	for (i = 0; i < (int)(sizeof(dlls) / sizeof(dlls[0])); i++)
	{
		sprintf (name, "%s.dll", dlls[i]);
		if (!GetModuleHandleA (name))
			continue;
		if (list[0])
			strcat (list, ",");
		strcat (list, dlls[i]);
	}
	if (!list[0])
		strcpy (list, "-");
	return list;
}

void KPLog_Module (const char *what, void *module)
{
	char	path[MAX_PATH], hex[80];

	if (!GetModuleFileNameA ((HMODULE)module, path, sizeof(path)))
		return;
	Sha256File (path, hex);
	HeaderEvent ("module", "name=%s base=0x%08x sha256=%s path=%s", what, module ? (unsigned)module : (unsigned)GetModuleHandle (NULL),
		hex, KPLog_Q (path));
}

typedef LONG (WINAPI *rtlgetversion_t) (OSVERSIONINFOW *);

static void SystemFacts (void)
{
	OSVERSIONINFOW		ov;
	MEMORYSTATUSEX		ms;
	SYSTEM_INFO			si;
	rtlgetversion_t		rgv;
	int					regs[4];
	char				brand[49];
	char				cmdline[1000];
	SYSTEMTIME			lt;

	GetLocalTime (&lt);
	// the wide copy: WinMain's ParseCommandLine cuts the narrow one into arguments with NULs in place
	cmdline[0] = 0;
	WideCharToMultiByte (CP_ACP, 0, GetCommandLineW (), -1, cmdline, sizeof(cmdline) - 1, NULL, NULL);
	cmdline[sizeof(cmdline) - 1] = 0;
	HeaderEvent ("process", "date=%04d-%02d-%02dT%02d:%02d:%02d pid=%u cmdline=%s", lt.wYear, lt.wMonth, lt.wDay,
		lt.wHour, lt.wMinute, lt.wSecond, (unsigned)GetCurrentProcessId (), KPLog_Q (cmdline));

	memset (&ov, 0, sizeof(ov));
	ov.dwOSVersionInfoSize = sizeof(ov);
	rgv = (rtlgetversion_t)GetProcAddress (GetModuleHandleA ("ntdll.dll"), "RtlGetVersion");
	if (rgv)
		rgv (&ov);

	memset (brand, 0, sizeof(brand));
	__cpuid (regs, 0x80000000);
	if ((unsigned)regs[0] >= 0x80000004)
	{
		__cpuid ((int *)(brand + 0), 0x80000002);
		__cpuid ((int *)(brand + 16), 0x80000003);
		__cpuid ((int *)(brand + 32), 0x80000004);
	}
	GetSystemInfo (&si);
	ms.dwLength = sizeof(ms);
	GlobalMemoryStatusEx (&ms);
	HeaderEvent ("system", "os=%u.%u.%u cpu=%s threads=%u ram_mb=%u", (unsigned)ov.dwMajorVersion, (unsigned)ov.dwMinorVersion,
		(unsigned)ov.dwBuildNumber, KPLog_Q (brand), (unsigned)si.dwNumberOfProcessors, (unsigned)(ms.ullTotalPhys >> 20));

	// Windows' compatibility fixes, which it applies by executable name (and files beside it): the original game's entry
	// blocks Alt+Tab and changes raw input and OpenGL, so a log should say whether they are in this process
	{
		char	exe[MAX_PATH], layer[256], *base;
		DWORD	n;

		exe[0] = 0;
		GetModuleFileNameA (NULL, exe, sizeof(exe));
		exe[sizeof(exe) - 1] = 0;
		base = strrchr (exe, '\\');
		base = base ? base + 1 : exe;
		n = GetEnvironmentVariableA ("__COMPAT_LAYER", layer, sizeof(layer));
		if (!n || n >= sizeof(layer))
			strcpy (layer, "-");
		HeaderEvent ("compat", "exe=%s shim_dlls=%s compat_layer=%s", KPLog_Q (base), KPLog_ShimDlls (), KPLog_Q (layer));
	}
	KPLog_Module ("kingpin.exe", NULL);
}

// ---------------------------------------------------------------------------------------------------------------------
// setup

void KPLog_Init (void)
{
	if (log_inited)
		return;
	InitializeCriticalSection (&log_cs);
	QueryPerformanceFrequency (&log_freq);
	QueryPerformanceCounter (&log_t0);
	log_inited = 1;
	// until the cvars exist: keep debug in the ring, show info on the console, no file
	memset (lv_keep, LL_DEBUG, LA_NUM);
	memset (lv_con, LL_INFO, LA_NUM);
	lv_con[LA_PERF] = LL_WARN;		// as CON_LOGLEVEL_DEFAULT
	memset (lv_file, LL_OFF, LA_NUM);
	Recompute ();
	SystemFacts ();
}

static void FileClose (void)
{
	if (file_h == INVALID_HANDLE_VALUE)
		return;
	KPLog_Flush ();
	CloseHandle (file_h);
	file_h = INVALID_HANDLE_VALUE;
	file_name[0] = 0;
}

// opens log_file (appending; a relative name is under the game directory) and writes the ring into it, so the log has the
// startup lines even when a config turned it on
static void FileOpen (void)
{
	char		path[MAX_OSPATH], line[MAX_LINE + 256], text[MAX_LINE];
	unsigned	seq;
	logrecord_t	r;
	int			n;

	if (!log_file->string[0])
		return;
	if (log_file->string[0] == '/' || log_file->string[0] == '\\' || strchr (log_file->string, ':'))
		Com_sprintf (path, sizeof(path), "%s", log_file->string);
	else
		Com_sprintf (path, sizeof(path), "%s/%s", FS_Gamedir (), log_file->string);
	FS_CreatePath (path);
	file_h = CreateFileA (path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file_h == INVALID_HANDLE_VALUE)
	{
		Com_Printf ("WARNING: log_file: cannot open %s (error %u)\n", path, (unsigned)GetLastError ());
		return;
	}
	Com_sprintf (file_name, sizeof(file_name), "%s", path);
	Recompute ();

	Lock ();
	n = _snprintf (line, sizeof(line), "t=%.3f f=%d lvl=info area=core ev=log.start file=%s log_level=%s log_keep=%s replay_from=%u\n",
		KPLog_Time (), log_frame, KPLog_Q (path), KPLog_Q (log_level->string), KPLog_Q (log_keep->string), KPLog_First ());
	FileAppend (line, n);
	for (seq = KPLog_First () ; seq != rec_next ; seq++)
		if (KPLog_Record (seq, &r, text, sizeof(text)) && (r.level <= lv_file[r.area] || (r.flags & LF_HEADER)) && ((r.flags & LF_EVENT) || r.text[0]))
			FileAppend (line, FormatLine (r.t, r.frame, r.level, r.area, r.flags, r.text, line, sizeof(line)));
	KPLog_Flush ();
	Unlock ();
}

void KPLog_InitCvars (void)
{
	log_file = Cvar_Get ("log_file", "", 0);
	log_level = Cvar_Get ("log_level", "info", 0);
	log_keep = Cvar_Get ("log_keep", "debug", 0);
	log_flush = Cvar_Get ("log_flush", "0", 0);
	con_loglevel = Cvar_Get ("con_loglevel", CON_LOGLEVEL_DEFAULT, 0);	// not archived: a saved level would outlive a changed default

	ParseCvar (log_level, lv_file, "info");
	ParseCvar (log_keep, lv_keep, "debug");
	ConsoleLevels ();
	log_file->modified = log_level->modified = log_keep->modified = con_loglevel->modified = false;
	FileOpen ();
	Recompute ();
}

// end of a host frame: cvar changes, then the file buffer goes to disk
void KPLog_Frame (void)
{
	static float	dev_was = -1, verbose_was = -1;
	extern void		Con_LogLevelsChanged (void);
	int				con_changed = 0;

	log_frame++;
	if (!log_file)
		return;
	if (log_file->modified)
	{
		log_file->modified = false;
		Lock ();
		FileClose ();
		Unlock ();
		FileOpen ();
	}
	if (log_level->modified)
	{
		log_level->modified = false;
		ParseCvar (log_level, lv_file, "info");
	}
	if (log_keep->modified)
	{
		log_keep->modified = false;
		ParseCvar (log_keep, lv_keep, "debug");
	}
	if (con_loglevel->modified || (developer && developer->value != dev_was) || (verbose && verbose->value != verbose_was))
	{
		con_loglevel->modified = false;
		dev_was = developer ? developer->value : 0;
		verbose_was = verbose ? verbose->value : 0;
		ConsoleLevels ();
		con_changed = 1;
	}
	Recompute ();
	if (con_changed)
		Con_LogLevelsChanged ();
	if (file_len)
	{
		Lock ();
		KPLog_Flush ();
		Unlock ();
	}
}

void KPLog_Shutdown (void)
{
	if (!log_inited)
		return;
	Lock ();
	FileClose ();
	Unlock ();
}

void KPLog_SetConsoleSink (kplog_consink_t sink)
{
	log_consink = sink;
}

// ---------------------------------------------------------------------------------------------------------------------
// crash reports (sys_crash.c). No lock waits here: the crash may have happened while the lock was held

void KPLog_DumpRing (void *file)
{
	char		line[MAX_LINE + 256], text[MAX_LINE];
	unsigned	seq, first;
	DWORD		written;
	rec_t		*r;
	int			n, len;

	first = rec_next > RING_RECS ? rec_next - RING_RECS : 0;
	for (seq = first ; seq != rec_next ; seq++)
	{
		if (!RecValid (seq))
			continue;
		r = &ring_recs[seq & (RING_RECS - 1)];
		len = r->len < MAX_LINE - 1 ? r->len : MAX_LINE - 1;
		CopyOut (r->off, len, text);
		n = FormatLine (r->t, r->frame, r->level, r->area, r->flags, text, line, sizeof(line));
		WriteFile ((HANDLE)file, line, n, &written, NULL);
	}
}

void KPLog_CrashLine (const char *text)
{
	int		locked;

	if (!log_inited)
		return;
	locked = TryEnterCriticalSection (&log_cs);
	Commit (LA_CORE, LL_ERROR, LF_EVENT, text, (int)strlen (text));
	KPLog_Flush ();
	if (locked)
		Unlock ();
}

const char *KPLog_FileName (void)
{
	return file_name;
}
