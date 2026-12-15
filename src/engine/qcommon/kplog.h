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
 * kplog.h: the logging framework.
 *
 * Every print becomes a record: time, frame, level, area, flags and text. Records go to three sinks:
 *   - an in-memory ring (log_keep, default debug): the console is drawn from it, and a crash report dumps it;
 *   - the console (con_loglevel, default info);
 *   - a file (log_file, default last-run.log; log_level picks what goes in), one structured logfmt line per record,
 *     with the player's private details taken out (log_private).
 *
 * Calls are cheap when nobody listens: KPLOG tests one byte (kplog_max[area]) before formatting anything.
 *
 * This header is shared by kingpin.exe and ref_gl.dll (ref.h includes it), so it depends on nothing else of the engine
 * but q_platform.h.
 */
#ifndef KPLOG_H
#define KPLOG_H

#include <stdarg.h>

#include "q_platform.h"

// levels: lower is more severe; a sink shows records at or below its level
typedef enum
{
	LL_OFF = 0,
	LL_ERROR,
	LL_WARN,
	LL_INFO,
	LL_DEBUG,
	LL_TRACE,
	LL_NUM
} loglevel_t;

// areas (channels). Names in kplog.c (kplog_area_names); keep the two in step
typedef enum
{
	LA_CORE,		// startup, commands, cvars, configs: the default of a plain Com_Printf
	LA_FS,			// file system, paks, game directories
	LA_NET,			// sockets, netchan, downloads, master servers
	LA_SERVER,		// the server (sv_*) and gamex86.dll's dprintf
	LA_CLIENT,		// the client (cl_*), demos, prediction
	LA_GAME,		// what the server says to this player (svc_print: chat, obituaries, pickups); always on the console
	LA_SOUND,		// sound, music
	LA_INPUT,		// keyboard, mouse, joystick
	LA_VIDEO,		// window, video modes, the GL context
	LA_RENDER,		// ref_gl.dll (a plain ri.Con_Printf)
	LA_MODEL,		// model and image loaders (MD2, MDX, glTF, textures)
	LA_MAP,			// map loading, map overlays, lighting
	LA_PERF,		// timing and counters
	LA_NUM
} logarea_t;

// record flags
#define LF_CHAT		1		// a chat line from the server (drawn in the chat overlay; top bit set in the console text)
#define LF_ALT		2		// a line of a print that asked for the alternate characters (the print starts with \1 or \2)
#define LF_EVENT	4		// a structured event (KPLOG): the text is "event key=value ..."
#define LF_HEADER	8		// a fact about the run (process, system, modules): always in the log file, debug on the console
#define LF_COLOR_MASK	0xF0	// bits 4..7: the colour of a server print's lines (an index into the console's table), 0: none
#define LF_COLOR_SHIFT	4
#define LF_NOTIFY	0x100	// the line also flashes in the notify area (console sink only: a record keeps the low 8 bits)
#define LF_OBIT		0x200	// a PRINT_MEDIUM server message (obituaries / kill feed; console sink only, outside LF_COLOR_MASK)

#ifndef KPLOG_REF
// ---- kingpin.exe side ----

extern unsigned char	kplog_max[LA_NUM];		// the most verbose level any sink wants per area (the cheap test)
extern const char		*kplog_area_names[LA_NUM];
extern const char		*kplog_level_names[LL_NUM];

#define KPLOG_ON(area, level)	((level) <= kplog_max[area])

// a structured event: KPLOG (LA_MAP, LL_INFO, "map.load", "map=%s ms=%d", name, ms). fields are logfmt key=value pairs;
// pass string values that may hold spaces or quotes through KPLog_Q
#define KPLOG(area, level, event, ...)	do { if (KPLOG_ON (area, level)) KPLog_Event (area, level, event, __VA_ARGS__); } while (0)

void		KPLog_Init (void);						// first thing in Qcommon_Init: the ring and the clock
void		KPLog_InitCvars (void);					// after the configs ran: reads log_* / con_loglevel, may open the file
void		KPLog_Frame (void);						// end of every host frame: cvar changes, file flush
void		KPLog_Shutdown (void);					// flush and close the file
void		KPLog_Flush (void);

// text in Com_Printf style (fragments are joined into lines; a line takes the area and level of its first fragment)
void		KPLog_Print (int area, int level, int flags, const char *text);
void		KPLog_Printf (int area, int level, const char *fmt, ...) KP_PRINTF (3, 4);
void		KPLog_Event (int area, int level, const char *event, const char *fmt, ...) KP_PRINTF (4, 5);
void		KPLog_EventV (int area, int level, const char *event, const char *fmt, va_list args);
const char	*KPLog_Q (const char *s);				// s quoted for logfmt (8 rotating buffers)

// logs a loaded module's path and SHA-256 (module: an HMODULE on Windows, a dlopen handle elsewhere; NULL: the
// executable). The SHA-256 is computed on Windows only for now ("unknown" elsewhere)
void		KPLog_Module (const char *what, void *module);
void		KPLog_Header (const char *event, const char *fmt, ...) KP_PRINTF (2, 3);	// always in the log file, debug on the console
const char	*KPLog_ShimDlls (void);					// Windows compatibility fix DLLs in this process ("AcGenral,AcSpecfc" or "-")
int			KPLog_FrameCount (void);
unsigned	KPLog_Count (int level);				// records of that level made so far (an event's warnings=N: the difference)
double		KPLog_Time (void);						// seconds since KPLog_Init

// the ring, read by the console (records are numbered from 0; older ones fall out of the ring)
typedef struct
{
	unsigned	seq;
	double		t;
	int			frame;
	int			realtime;		// cls.realtime when it was printed (the console's notify fade)
	int			level, area, flags;
	int			len;
	char		*text;			// a copy (KPLog_Record fills the caller's buffer); no trailing newline
} logrecord_t;

unsigned	KPLog_First (void);						// oldest record still in the ring
unsigned	KPLog_Next (void);						// the number the next record will get
int			KPLog_Record (unsigned seq, logrecord_t *r, char *buf, int bufsize);	// 0 if it fell out of the ring

// the console sink (console.c): sees every fragment that will be part of a record, as it arrives
typedef void (*kplog_consink_t) (int area, int level, int flags, const char *fragment, unsigned seq);
void		KPLog_SetConsoleSink (kplog_consink_t sink);
int			KPLog_ConsoleWants (int area, int level, int flags);
int			KPLog_ParseSpec (const char *spec, unsigned char *levels);	// "info,render=debug,net=off": 0 on a parse error

// the crash report (sys_crash.c). Neither allocates or waits for the lock.
// KPLog_DumpRing writes the whole ring to file (a HANDLE on Windows, a file descriptor elsewhere),
// oldest first, in the file format and through its privacy filter. KPLog_CrashLine writes an error record (text shorter
// than 4096 characters) and flushes the log file at once.
#ifdef _WIN32
typedef void	*kplog_file_t;
#else
typedef int		kplog_file_t;
#endif
void		KPLog_DumpRing (kplog_file_t file);
void		KPLog_CrashLine (const char *text);
const char	*KPLog_FileName (void);					// the open log file's path, "" when there is none
#ifdef _WIN32
struct _OSVERSIONINFOW;
int			KPLog_OsVersion (struct _OSVERSIONINFOW *v);
#endif

#endif	// KPLOG_REF

#endif	// KPLOG_H
