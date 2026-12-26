/*
Copyright (C) 2026 The Community Kingpin contributors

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
 *
 * The log file (last-run.log by default) is in Sys_LogDir, beside crash/. It holds one run: the file of the run before
 * is kept as last-run.prev.log, and the new one says how that run ended (log.prev).
 */
#ifndef _WIN32
#define _GNU_SOURCE		// dladdr, dlinfo
#endif
#include "qcommon.h"
#include "kplog.h"
#include "sha256.h"
#include <ctype.h>
#include <inttypes.h>
#ifdef _WIN32
#include <windows.h>
#include <intrin.h>		// __cpuid
#else
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <link.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#if defined __i386__ || defined __x86_64__
#include <cpuid.h>
#endif
#endif

unsigned char	kplog_max[LA_NUM];
const char		*kplog_area_names[LA_NUM] = { "core", "fs", "net", "server", "client", "game", "sound", "input", "video", "render", "model", "map", "perf" };
const char		*kplog_level_names[LL_NUM] = { "off", "error", "warn", "info", "debug", "trace" };

static unsigned char	lv_keep[LA_NUM], lv_con[LA_NUM], lv_file[LA_NUM];
static cvar_t	*log_file, *log_level, *log_keep, *log_flush, *log_private, *con_loglevel;
static int		log_inited;

// ---------------------------------------------------------------------------------------------------------------------
// the operating system: the lock, the clock and the file. The rest of the file calls only these, except the facts about
// the machine further down, which are gathered differently on each system.
//
// The crash path (KPLog_CrashLine, KPLog_DumpRing) uses OsTryLock, KPLog_Time, OsFileWrite, FileText and FormatLine.
// None of them allocates or waits: the lock is only tried, a file write is a system call, and no line formatted there is
// truncated (the line buffers hold MAX_LINE + 256 characters, a crash line and the ring's text less than MAX_LINE), so
// the MSVC-style _snprintf of q_platform.h never takes its allocating path.

#ifdef _WIN32

typedef HANDLE	osfile_t;
#define OSFILE_NONE			INVALID_HANDLE_VALUE
#define OS_HOME_VAR			"USERPROFILE"	// the environment variables of the player's home folder and user name
#define OS_USER_VAR			"USERNAME"

static CRITICAL_SECTION	log_cs;		// a thread that holds it can take it again
static LARGE_INTEGER	log_t0, log_freq;

static void OsLockInit (void)	{ InitializeCriticalSection (&log_cs); }
static void Lock (void)		{ EnterCriticalSection (&log_cs); }
static void Unlock (void)	{ LeaveCriticalSection (&log_cs); }
static int OsTryLock (void)	{ return TryEnterCriticalSection (&log_cs); }

static void OsClockStart (void)
{
	QueryPerformanceFrequency (&log_freq);
	QueryPerformanceCounter (&log_t0);
}

double KPLog_Time (void)
{
	LARGE_INTEGER	t;

	if (!log_inited)
		return 0;
	QueryPerformanceCounter (&t);
	return (double)(t.QuadPart - log_t0.QuadPart) / (double)log_freq.QuadPart;
}

// an empty file at path; OSFILE_NONE when another process has the file open
static osfile_t OsFileCreate (const char *path)
{
	return CreateFileA (path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

// renames the file at path to to, replacing to; 0 when another process has the file at path open
static int OsFileRename (const char *path, const char *to)
{
	return MoveFileExA (path, to, MOVEFILE_REPLACE_EXISTING) || GetLastError () != ERROR_SHARING_VIOLATION;
}

static void OsFileWrite (osfile_t f, const char *s, int len)
{
	DWORD	written;

	WriteFile (f, s, len, &written, NULL);
}

static void OsFileClose (osfile_t f)	{ CloseHandle (f); }
static unsigned OsLastError (void)		{ return (unsigned)GetLastError (); }

#else	// !_WIN32

typedef int		osfile_t;
#define OSFILE_NONE			(-1)
#define OS_HOME_VAR			"HOME"		// the environment variables of the player's home folder and user name
#define OS_USER_VAR			"USER"

static pthread_mutex_t	log_mutex;	// recursive, as Windows' critical section
static struct timespec	log_t0;

static void OsLockInit (void)
{
	pthread_mutexattr_t	attr;

	pthread_mutexattr_init (&attr);
	pthread_mutexattr_settype (&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init (&log_mutex, &attr);
	pthread_mutexattr_destroy (&attr);
}

static void Lock (void)		{ pthread_mutex_lock (&log_mutex); }
static void Unlock (void)	{ pthread_mutex_unlock (&log_mutex); }
static int OsTryLock (void)	{ return pthread_mutex_trylock (&log_mutex) == 0; }

static void OsClockStart (void)	{ clock_gettime (CLOCK_MONOTONIC, &log_t0); }

double KPLog_Time (void)
{
	struct timespec	t;

	if (!log_inited)
		return 0;
	clock_gettime (CLOCK_MONOTONIC, &t);
	return (double)(t.tv_sec - log_t0.tv_sec) + (double)(t.tv_nsec - log_t0.tv_nsec) * 1e-9;
}

// an empty file at path, locked while it is open; OSFILE_NONE when another process holds the lock
static osfile_t OsFileCreate (const char *path)
{
	int		f = open (path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);

	if (f < 0)
		return OSFILE_NONE;
	if (flock (f, LOCK_EX | LOCK_NB) || ftruncate (f, 0))
	{
		close (f);
		return OSFILE_NONE;
	}
	return f;
}

// renames the file at path to to, replacing to; 0 when another process holds the file at path locked
static int OsFileRename (const char *path, const char *to)
{
	int			f = open (path, O_RDONLY | O_CLOEXEC), ok;
	struct stat	locked, now;

	if (f < 0)
		return 1;
	ok = !flock (f, LOCK_EX | LOCK_NB) && !fstat (f, &locked) && !stat (path, &now)
		&& locked.st_dev == now.st_dev && locked.st_ino == now.st_ino;
	if (ok)
		rename (path, to);
	close (f);
	return ok;
}

static void OsFileWrite (osfile_t f, const char *s, int len)
{
	while (len > 0)
	{
		ssize_t	n = write (f, s, (size_t)len);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;
		s += n;
		len -= (int)n;
	}
}

static void OsFileClose (osfile_t f)	{ close (f); }
static unsigned OsLastError (void)		{ return (unsigned)errno; }

#endif	// !_WIN32

// ---------------------------------------------------------------------------------------------------------------------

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

#define MAX_LOGPATH			1024			// the log file's full path
#define FILE_ORDINARY_MAX	(1 << 20)		// a log file takes records below warn up to this size (then one log.full line),
#define FILE_TOTAL_MAX		(4 << 20)		// warnings up to this one, and errors always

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
static osfile_t	file_h = OSFILE_NONE;
static char		file_name[MAX_LOGPATH];
static char		file_buf[65536];
static int		file_len;
static int		file_size, file_full;		// bytes written to the file; whether log.full was written

// the last record written to the file, and how often it came again since (written as log.repeats when another comes)
static char		last_text[MAX_LINE];
static int		last_level, last_area, last_flags, last_frame, last_repeats;
static double	last_t;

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
// privacy (log_private 1, the default): what the log file and a crash report get has the home folder as ~, the user name
// as <user>, the values of password cvars and the word after a word that names a password as ***, internet addresses
// without their last part, rcon and say commands without their arguments, and no chat. The ring and the console
// keep the text as it was printed.

#define PRIV_SECRETS	8

static char		priv_home[MAX_LOGPATH], priv_user[64];
static cvar_t	*priv_vars[PRIV_SECRETS];			// the cvars named *password* (PrivacyFrame)
static char		priv_secret[PRIV_SECRETS][256];		// their values, copied on the main thread
static int		priv_numvars;
static int		priv_on = 1;						// log_private, copied on the main thread
static const char	*priv_commands[] = { "rcon", "say", "say_team" };	// commands written without their arguments

static int IsSep (int c)
{
	return c == '/' || c == '\\';
}

// a path component ends at a slash, a quote, a space or the end of the text
static int ComponentEnd (int c)
{
	return !c || IsSep (c) || c == '"' || c == ' ';
}

// the length of the path pat at s, 0 when it is not there: letters match in either case, either slash matches either,
// and a doubled backslash (as a quoted logfmt value writes one) matches one
static int PathAt (const char *s, const char *pat)
{
	const char	*p = s;

	for ( ; *pat ; pat++)
	{
		if (IsSep (*pat) && IsSep (*p))
			p += (p[0] == '\\' && p[1] == '\\') ? 2 : 1;
		else if (*p && tolower ((unsigned char)*p) == tolower ((unsigned char)*pat))
			p++;
		else
			return 0;
	}
	return (int)(p - s);
}

// the first place word is in s, letters in either case; NULL when it is not there
static const char *FindWord (const char *s, const char *word)
{
	int		len = (int)strlen (word);

	for ( ; *s ; s++)
		if (!Q_strncasecmp ((char *)s, (char *)word, len))
			return s;
	return NULL;
}

// text into buf (size characters), cut if it is longer; returns the length copied
static int CopyText (char *buf, int size, const char *text)
{
	buf[0] = 0;
	strncat (buf, text, size - 1);
	return (int)strlen (buf);
}

// puts rep in place of the len characters at s in text (*n long, in a buffer of size characters); returns the end of rep
static char *Splice (char *text, int *n, int size, char *s, int len, const char *rep)
{
	int		at = (int)(s - text), r = (int)strlen (rep), tail = *n - at - len;

	if (at + r + tail > size - 1)
		tail = size - 1 - at - r;
	if (tail < 0)
	{
		r += tail;
		tail = 0;
	}
	memmove (s + r, s + len, tail);
	strncpy (s, rep, r);
	*n = at + r + tail;
	text[*n] = 0;
	return s + r;
}

// the IPv4 address at s (not part of a longer run of digits and dots) and its four parts; its length, 0 when there is none
static int AddressAt (const char *s, int *part)
{
	const char	*p = s;
	int			i, digits;

	for (i = 0 ; i < 4 ; i++)
	{
		if (i && *p++ != '.')
			return 0;
		part[i] = 0;
		for (digits = 0 ; digits < 4 && isdigit ((unsigned char)*p) ; digits++)
			part[i] = part[i] * 10 + *p++ - '0';
		if (!digits || digits > 3 || part[i] > 255)
			return 0;
	}
	if (isdigit ((unsigned char)*p) || (*p == '.' && isdigit ((unsigned char)p[1])))
		return 0;
	return (int)(p - s);
}

// an address that can tell who someone is: not this host, a private or shared network, link-local, multicast or reserved
static int AddressPublic (const int *a)
{
	return !(a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224
		|| (a[0] == 100 && a[1] >= 64 && a[1] < 128)
		|| (a[0] == 169 && a[1] == 254)
		|| (a[0] == 172 && a[1] >= 16 && a[1] < 32)
		|| (a[0] == 192 && a[1] == 168));
}

static void PrivacyInit (void)
{
	const char	*home = getenv (OS_HOME_VAR), *user = getenv (OS_USER_VAR);
	int			n;

	if (home)
	{
		Com_sprintf (priv_home, sizeof(priv_home), "%s", home);
		for (n = (int)strlen (priv_home) ; n > 0 && IsSep (priv_home[n - 1]) ; )
			priv_home[--n] = 0;
		if (n <= 3)
			priv_home[0] = 0;		// "/" or "C:\" is not a home folder to hide
	}
	if (user && strlen (user) >= 2)
		Com_sprintf (priv_user, sizeof(priv_user), "%s", user);
}

// on the main thread: log_private and the values of the password cvars, which other threads and a crash report cannot
// read from the cvars themselves. The cvars are looked for again every 64 frames.
static void PrivacyFrame (void)
{
	cvar_t	*var;
	int		i, on;

	on = log_private->value != 0;
	if (on != priv_on)
	{
		Lock ();
		priv_on = on;
		Unlock ();
	}
	if (!(log_frame & 63))
	{
		Lock ();
		priv_numvars = 0;
		for (var = cvar_vars ; var && priv_numvars < PRIV_SECRETS ; var = var->next)
			if (FindWord (var->name, "password"))
				priv_vars[priv_numvars++] = var;
		Unlock ();
	}
	for (i = 0 ; i < priv_numvars ; i++)
		if (strncmp (priv_secret[i], priv_vars[i]->string, sizeof(priv_secret[i]) - 1))
		{
			Lock ();
			CopyText (priv_secret[i], sizeof(priv_secret[i]), priv_vars[i]->string);
			Unlock ();
		}
}

// the home folder as ~ and the user name, as a folder name, as <user>
static void HidePaths (char *buf, int *n, int size)
{
	char	*s;
	int		len;

	if (priv_home[0])
		for (s = buf ; *s ; )
		{
			len = PathAt (s, priv_home);
			if (len && ComponentEnd (s[len]))
				s = Splice (buf, n, size, s, len, "~");
			else
				s++;
		}

	len = (int)strlen (priv_user);
	if (len && *n)
		for (s = buf + 1 ; *s ; )
		{
			if (IsSep (s[-1]) && !Q_strncasecmp (s, priv_user, len) && ComponentEnd (s[len]))
				s = Splice (buf, n, size, s, len, "<user>");
			else
				s++;
		}
}

// the values of the password cvars, and a value given after the name of a password (a command line, a typed command, a
// cvar not made yet), as ***
static void HideSecrets (char *buf, int *n, int size)
{
	char	*s;
	int		i, len, quoted;

	for (i = 0 ; i < priv_numvars ; i++)
	{
		len = (int)strlen (priv_secret[i]);
		if (len < 3)
			continue;
		for (s = strstr (buf, priv_secret[i]) ; s ; s = strstr (s, priv_secret[i]))
			s = Splice (buf, n, size, s, len, "***");
	}

	for (s = buf ; (s = (char *)FindWord (s, "password")) != NULL ; )
	{
		while (*s && *s != ' ' && *s != '"')
			s++;
		if (*s == '"')
			s++;
		while (*s == ' ')
			s++;
		quoted = *s == '"' || (s[0] == '\\' && s[1] == '"');
		if (quoted)
			s += 1 + (*s == '\\');
		for (len = 0 ; s[len] && s[len] != '"' && (quoted || s[len] != ' ') ; len++)
			;
		if (quoted && len && s[len - 1] == '\\')
			len--;
		if (len)
			s = Splice (buf, n, size, s, len, "***");
	}
}

// rcon, say and say_team at the start of a record (as the console echoes a typed command, after "]", or as a server prints
// a remote rcon) without their arguments
static void HideCommand (char *buf, int *n)
{
	char	*s = buf;
	int		i, len;

	if (s[0] == ']')
		s += 1 + IsSep (s[1]);
	for (i = 0 ; i < (int)(sizeof(priv_commands) / sizeof(priv_commands[0])) ; i++)
	{
		len = (int)strlen (priv_commands[i]);
		if (!Q_strncasecmp (s, (char *)priv_commands[i], len) && (!s[len] || s[len] == ' '))
		{
			s[len] = 0;
			*n = (int)(s + len - buf);
			return;
		}
	}
}

// the last part of a public internet address as x
static void HideAddresses (char *buf, int *n, int size)
{
	char	*s, *cut;
	int		len, part[4];

	for (s = buf ; *s ; )
	{
		if ((s == buf || (!isdigit ((unsigned char)s[-1]) && s[-1] != '.'))
			&& (len = AddressAt (s, part)) != 0 && AddressPublic (part))
		{
			cut = s + len;
			while (cut[-1] != '.')
				cut--;
			s = Splice (buf, n, size, cut, (int)(s + len - cut), "x");
		}
		else
			s++;
	}
}

// the text a record has in the log file and in a crash report: text itself when log_private is 0, else its private parts
// taken out into buf; NULL when the record is left out
static const char *FileText (int flags, const char *text, char *buf, int size)
{
	int		n;

	if (!priv_on)
		return text;
	if (flags & LF_CHAT)
		return NULL;
	n = CopyText (buf, size, text);
	HidePaths (buf, &n, size);
	HideSecrets (buf, &n, size);
	HideCommand (buf, &n);
	HideAddresses (buf, &n, size);
	return buf;
}

// ---------------------------------------------------------------------------------------------------------------------
// the file sink

static void FileWriteRaw (const char *s, int len)
{
	if (file_h != OSFILE_NONE)
		OsFileWrite (file_h, s, len);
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
	if (file_h == OSFILE_NONE)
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

// one line in the file: the record through the privacy filter, counted against the size limits
static void FileLine (double t, int frame, int level, int area, int flags, const char *text)
{
	char	line[MAX_LINE + 256], buf[MAX_LINE];
	int		n;

	text = FileText (flags, text, buf, sizeof(buf));
	if (!text)
		return;
	n = FormatLine (t, frame, level, area, flags, text, line, sizeof(line));
	file_size += n;
	FileAppend (line, n);
}

// a line of the file sink's own (log.start, log.full, log.end): written whatever the levels and the size limits say
static void FileControl (const char *event, const char *fmt, ...)
{
	va_list	args;
	char	text[MAX_LINE];
	int		n;

	n = _snprintf (text, sizeof(text), "%s ", event);
	va_start (args, fmt);
	_vsnprintf (text + n, sizeof(text) - n, fmt, args);
	va_end (args);
	text[sizeof(text) - 1] = 0;
	FileLine (KPLog_Time (), log_frame, LL_INFO, LA_CORE, LF_EVENT, text);
}

// whether the size limits leave room for a record of that level
static int FileRoom (int level)
{
	if (level <= LL_ERROR)
		return 1;
	if (file_size >= FILE_TOTAL_MAX)
		return 0;
	if (level <= LL_WARN || file_size < FILE_ORDINARY_MAX)
		return 1;
	if (!file_full)
	{
		file_full = 1;
		FileControl ("log.full", "bytes=%d kept=warn", file_size);
	}
	return 0;
}

// how often the last record came again since it was written
static void FileRepeats (void)
{
	char	text[64];

	if (!last_repeats)
		return;
	if (FileRoom (last_level))
	{
		_snprintf (text, sizeof(text), "log.repeats repeats=%d", last_repeats);
		FileLine (last_t, last_frame, last_level, last_area, last_flags | LF_EVENT, text);
	}
	last_repeats = 0;
}

static void FileRecord (double t, int frame, int level, int area, int flags, const char *text)
{
	if (file_h == OSFILE_NONE || (level > lv_file[area] && !(flags & LF_HEADER)))
		return;
	if (!(flags & LF_EVENT) && !text[0])
		return;		// the console's spacing lines say nothing in a file
	if (level == last_level && area == last_area && flags == last_flags && !strcmp (text, last_text))
	{
		last_repeats++;
		last_t = t;
		last_frame = frame;
		return;
	}
	FileRepeats ();
	CopyText (last_text, sizeof(last_text), text);
	last_level = level;
	last_area = area;
	last_flags = flags;
	if (!FileRoom (level))
		return;
	FileLine (t, frame, level, area, flags, text);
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
	s = text;
	if (*s == 1 || *s == 2)
	{
		flags |= LF_ALT;		// the console draws every line of the print in the alternate characters
		s++;
	}
	Lock ();
	while (*s)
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

static void EventFlagsV (int area, int level, int flags, const char *event, const char *fmt, va_list args)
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

void KPLog_EventV (int area, int level, const char *event, const char *fmt, va_list args)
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
		if (file_h != OSFILE_NONE && lv_file[i] > m)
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

// the SHA-256 of a file as 64 hex digits, or "unknown" when it cannot be read
static void Sha256File (const char *path, char *hex)
{
	sha256_t		c;
	FILE			*f = fopen (path, "rb");
	unsigned char	buf[65536];
	size_t			got;

	strcpy (hex, "unknown");
	if (!f)
		return;
	SHA256_Init (&c);
	do
	{
		got = fread (buf, 1, sizeof(buf), f);
		SHA256_Update (&c, buf, got);
	} while (got == sizeof(buf));
	if (!ferror (f))
		SHA256_Hex (&c, hex);
	fclose (f);
}

static void ModuleEvent (const char *what, const char *path, uintptr_t base)
{
	char	hex[SHA256_HEX];

	Sha256File (path, hex);
	HeaderEvent ("module", "name=%s base=0x%08" PRIxPTR " sha256=%s path=%s", what, base, hex, KPLog_Q (path));
}

#ifdef _WIN32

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
	char	path[MAX_LOGPATH];
	DWORD	n;

	n = GetModuleFileNameA ((HMODULE)module, path, (DWORD)sizeof(path));
	if (n > 0 && n < sizeof(path))
	{
		path[n] = 0;
		ModuleEvent (what, path, module ? (uintptr_t)module : (uintptr_t)GetModuleHandle (NULL));
	}
}

int KPLog_OsVersion (OSVERSIONINFOW *v)
{
	typedef LONG (WINAPI *rtlgetversion_t) (OSVERSIONINFOW *);
	rtlgetversion_t	rgv = (rtlgetversion_t)GetProcAddress (GetModuleHandleA ("ntdll.dll"), "RtlGetVersion");

	memset (v, 0, sizeof(*v));
	v->dwOSVersionInfoSize = sizeof(*v);
	return rgv && rgv (v) == 0;
}

static void SystemFacts (void)
{
	OSVERSIONINFOW		ov;
	MEMORYSTATUSEX		ms;
	SYSTEM_INFO			si;
	int					regs[4];
	char				brand[49];
	char				cmdline[2048];
	SYSTEMTIME			lt;

	GetLocalTime (&lt);
	// the wide copy: WinMain's ParseCommandLine cuts the narrow one into arguments with NULs in place
	cmdline[0] = 0;
	WideCharToMultiByte (CP_ACP, 0, GetCommandLineW (), -1, cmdline, sizeof(cmdline) - 1, NULL, NULL);
	cmdline[sizeof(cmdline) - 1] = 0;
	HeaderEvent ("process", "date=%04d-%02d-%02dT%02d:%02d:%02d pid=%u cmdline=%s", lt.wYear, lt.wMonth, lt.wDay,
		lt.wHour, lt.wMinute, lt.wSecond, (unsigned)GetCurrentProcessId (), KPLog_Q (cmdline));

	KPLog_OsVersion (&ov);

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
		char	exe[MAX_LOGPATH], layer[256], *base;
		DWORD	n;

		exe[0] = 0;
		n = GetModuleFileNameA (NULL, exe, (DWORD)sizeof(exe));
		if (n >= sizeof(exe))
			n = sizeof(exe) - 1;
		exe[n] = 0;
		base = strrchr (exe, '\\');
		base = base ? base + 1 : exe;
		n = GetEnvironmentVariableA ("__COMPAT_LAYER", layer, sizeof(layer));
		if (!n || n >= sizeof(layer))
			strcpy (layer, "-");
		HeaderEvent ("compat", "exe=%s shim_dlls=%s compat_layer=%s", KPLog_Q (base), KPLog_ShimDlls (), KPLog_Q (layer));
	}
	KPLog_Module ("kingpin.exe", NULL);
}

#else	// !_WIN32

// no compatibility fix DLLs outside Windows
const char *KPLog_ShimDlls (void)
{
	return "-";
}

// a loaded module's file (module: a dlopen handle; NULL: the executable) and the address it is loaded at; 0 when unknown
static int ModuleFile (void *module, char *path, int size, uintptr_t *base)
{
	struct link_map	*lm;
	Dl_info			info;
	ssize_t			n;

	if (module)
	{
		if (dlinfo (module, RTLD_DI_LINKMAP, &lm) || !lm->l_name || !lm->l_name[0])
			return 0;
		Com_sprintf (path, size, "%s", lm->l_name);
		*base = (uintptr_t)lm->l_addr;
		return 1;
	}
	n = readlink ("/proc/self/exe", path, (size_t)size - 1);
	if (n <= 0)
		return 0;
	path[n] = 0;
	*base = dladdr ((void *)ModuleFile, &info) ? (uintptr_t)info.dli_fbase : 0;
	return 1;
}

void KPLog_Module (const char *what, void *module)
{
	char		path[PATH_MAX];
	uintptr_t	base;

	if (ModuleFile (module, path, sizeof(path), &base))
		ModuleEvent (what, path, base);
}

// the command line, the arguments joined by spaces
static void CommandLine (char *cmdline, int size)
{
	int		fd, n, i;

	cmdline[0] = 0;
	fd = open ("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = (int)read (fd, cmdline, (size_t)size - 1);
	close (fd);
	if (n < 0)
		n = 0;
	while (n > 0 && !cmdline[n - 1])
		n--;
	for (i = 0 ; i < n ; i++)
		if (!cmdline[i])
			cmdline[i] = ' ';
	cmdline[n] = 0;
}

// the processor's brand string, empty when it has none
static void CpuBrand (char *brand, int size)
{
	memset (brand, 0, size);
#if defined __i386__ || defined __x86_64__
	{
		unsigned	r[4], i;

		if (size >= 49 && __get_cpuid (0x80000000, &r[0], &r[1], &r[2], &r[3]) && r[0] >= 0x80000004)
			for (i = 0 ; i < 3 ; i++)
			{
				__get_cpuid (0x80000002 + i, &r[0], &r[1], &r[2], &r[3]);
				memcpy (brand + i * 16, r, 16);
			}
	}
#endif
}

// os= is the kernel release; there is no compat line (Windows' compatibility fixes)
static void SystemFacts (void)
{
	struct utsname	u;
	struct tm		lt;
	time_t			now;
	unsigned		ver[3] = { 0, 0, 0 };
	long			threads, pages, pagesize;
	char			brand[49], cmdline[2048], exe[PATH_MAX], *name;
	uintptr_t		base;

	now = time (NULL);
	if (!localtime_r (&now, &lt))
		memset (&lt, 0, sizeof(lt));
	CommandLine (cmdline, sizeof(cmdline));
	HeaderEvent ("process", "date=%04d-%02d-%02dT%02d:%02d:%02d pid=%u cmdline=%s", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
		lt.tm_hour, lt.tm_min, lt.tm_sec, (unsigned)getpid (), KPLog_Q (cmdline));

	if (!uname (&u))
		sscanf (u.release, "%u.%u.%u", &ver[0], &ver[1], &ver[2]);
	CpuBrand (brand, sizeof(brand));
	threads = sysconf (_SC_NPROCESSORS_ONLN);
	pages = sysconf (_SC_PHYS_PAGES);
	pagesize = sysconf (_SC_PAGESIZE);
	HeaderEvent ("system", "os=%u.%u.%u cpu=%s threads=%u ram_mb=%u", ver[0], ver[1], ver[2], KPLog_Q (brand),
		threads > 0 ? (unsigned)threads : 0, pages > 0 && pagesize > 0 ? (unsigned)(((uint64_t)pages * (uint64_t)pagesize) >> 20) : 0);

	if (!ModuleFile (NULL, exe, sizeof(exe), &base))
		return;
	name = strrchr (exe, '/');
	ModuleEvent (name ? name + 1 : exe, exe, base);
}

#endif	// !_WIN32

// ---------------------------------------------------------------------------------------------------------------------
// setup

void KPLog_Init (void)
{
	if (log_inited)
		return;
	OsLockInit ();
	OsClockStart ();
	log_inited = 1;
	// until the cvars exist: keep debug in the ring, show info on the console, no file
	memset (lv_keep, LL_DEBUG, LA_NUM);
	memset (lv_con, LL_INFO, LA_NUM);
	lv_con[LA_PERF] = LL_WARN;		// as CON_LOGLEVEL_DEFAULT
	memset (lv_file, LL_OFF, LA_NUM);
	Recompute ();
	PrivacyInit ();
	SystemFacts ();
}

static void FileClose (void)
{
	if (file_h == OSFILE_NONE)
		return;
	FileRepeats ();
	FileControl ("log.end", "bytes=%d", file_size);
	KPLog_Flush ();
	OsFileClose (file_h);
	file_h = OSFILE_NONE;
	file_name[0] = 0;
}

// how the run that wrote the log file at path ended, from the file's last lines: "quit" (the log was closed), "crash" (a
// crash or a fatal error), "unknown" (killed, hung, or the power went); NULL when there is no such file
static const char *FileEnd (const char *path)
{
	FILE	*f;
	char	tail[4096];
	long	size;
	size_t	n;

	f = fopen (path, "rb");
	if (!f)
		return NULL;
	fseek (f, 0, SEEK_END);
	size = ftell (f);
	fseek (f, size > (long)sizeof(tail) - 1 ? size - ((long)sizeof(tail) - 1) : 0, SEEK_SET);
	n = fread (tail, 1, sizeof(tail) - 1, f);
	fclose (f);
	tail[n] = 0;
	if (strstr (tail, " area=core ev=crash ") || strstr (tail, " area=core ev=fatal ")
		|| strstr (tail, " area=core ev=sys.error "))
		return "crash";
	if (strstr (tail, " area=core ev=log.end "))
		return "quit";
	return "unknown";
}

// opens log_file, a file name ending in .log, in Sys_LogDir, and writes the ring into it, so the log has the startup
// lines. The file starts empty: the one already there is kept with ".prev" before ".log" (last-run.prev.log)
static void FileOpen (void)
{
	char		path[MAX_LOGPATH], prev[MAX_LOGPATH + 8], text[MAX_LINE];
	const char	*name = log_file->string, *end;
	int			len = (int)strlen (name);
	unsigned	seq;
	logrecord_t	r;
	osfile_t	f;

	if (!len)
		return;
	if (len < 5 || Q_stricmp ((char *)name + len - 4, ".log") || strpbrk (name, "/\\:") || strstr (name, ".."))
	{
		Com_Printf ("WARNING: log_file \"%s\": expected a file name ending in .log, without a folder\n", name);
		return;
	}
	Com_sprintf (path, sizeof(path), "%s/%s", Sys_LogDir (), name);
	Com_sprintf (prev, sizeof(prev), "%s/%.*s.prev.log", Sys_LogDir (), len - 4, name);
	FS_CreatePath (path);

	end = FileEnd (path);
	if (end && !OsFileRename (path, prev))
	{
		Com_Printf ("WARNING: log_file: %s is in use by another program\n", path);
		return;
	}
	f = OsFileCreate (path);
	if (f == OSFILE_NONE)
	{
		Com_Printf ("WARNING: log_file: cannot open %s (error %u)\n", path, OsLastError ());
		return;
	}
	PrivacyFrame ();

	Lock ();
	file_h = f;
	Com_sprintf (file_name, sizeof(file_name), "%s", path);
	file_size = file_full = 0;
	last_text[0] = 0;
	last_level = last_area = last_flags = last_repeats = 0;
	Recompute ();
	FileControl ("log.start", "file=%s log_level=%s log_keep=%s log_private=%s replay_from=%u", KPLog_Q (path),
		KPLog_Q (log_level->string), KPLog_Q (log_keep->string), KPLog_Q (log_private->string), KPLog_First ());
	for (seq = KPLog_First () ; seq != rec_next ; seq++)
		if (KPLog_Record (seq, &r, text, sizeof(text)))
			FileRecord (r.t, r.frame, r.level, r.area, r.flags, r.text);
	HeaderEvent ("log.prev", "end=%s", end ? end : "none");
	KPLog_Flush ();
	Unlock ();
}

void KPLog_InitCvars (void)
{
	log_file = Cvar_Get ("log_file", "last-run.log", 0);
	log_level = Cvar_Get ("log_level", "info", 0);
	log_keep = Cvar_Get ("log_keep", "debug", 0);
	log_flush = Cvar_Get ("log_flush", "0", 0);
	log_private = Cvar_Get ("log_private", "1", 0);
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
	int				con_changed = 0;

	log_frame++;
	if (!log_file)
		return;
	PrivacyFrame ();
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
	if (log_file->modified)
	{
		log_file->modified = false;
		Lock ();
		FileClose ();
		Unlock ();
		FileOpen ();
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

void KPLog_DumpRing (kplog_file_t file)
{
	char		line[MAX_LINE + 256], text[MAX_LINE], buf[MAX_LINE];
	const char	*shown;
	unsigned	seq, first;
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
		shown = FileText (r->flags, text, buf, sizeof(buf));
		if (!shown)
			continue;
		n = FormatLine (r->t, r->frame, r->level, r->area, r->flags, shown, line, sizeof(line));
		OsFileWrite (file, line, n);
	}
}

void KPLog_CrashLine (const char *text)
{
	int		locked;

	if (!log_inited)
		return;
	locked = OsTryLock ();
	Commit (LA_CORE, LL_ERROR, LF_EVENT, text, (int)strlen (text));
	KPLog_Flush ();
	if (locked)
		Unlock ();
}

const char *KPLog_FileName (void)
{
	return file_name;
}
