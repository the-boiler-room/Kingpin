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
 * src/engine/linux/sys_crash.h -- Linux POSIX async-signal-safe crash handler
 *                                 (sigaltstack 64 KiB, backtrace warm-up,
 *                                  register + ring + backtrace + /proc/self/maps dump,
 *                                  startup retention pruning capped at 20 files).
 */
#ifndef SYS_CRASH_LINUX_H
#define SYS_CRASH_LINUX_H

#include <stddef.h>

#define SYS_CRASH_RING_LINES    64
#define SYS_CRASH_RING_LINELEN  256
#define SYS_CRASH_MAX_KEEP      20

/*
 * Optional external ring-buffer dumper called from inside the crash signal handler.
 * Implementations MUST use only async-signal-safe syscalls (e.g. write(fd, ...)).
 */
typedef void (*sys_crash_ring_dump_fn)(int fd);

/*
 * Installs the async-signal-safe POSIX crash handler for SIGSEGV, SIGBUS,
 * SIGFPE, SIGILL, and SIGABRT on a static 64 KiB alternate signal stack,
 * warms up libgcc_s backtrace() before installation, and prunes old crash
 * reports in crash_dir down to SYS_CRASH_MAX_KEEP (20) newest files.
 *
 * crash_dir : directory for reports (default "kpx_crash" if NULL/empty)
 * prefix    : file prefix (default "kpx-client" if NULL/empty ->
 *             "<crash_dir>/<prefix>-sig<N>-<pid>.txt")
 * ring_dump : optional external async-signal-safe ring writer (NULL uses the
 *             built-in static 64-line ring populated via Sys_LinuxCrashLog()).
 */
void Sys_InstallLinuxCrashHandler (const char *crash_dir, const char *prefix,
	sys_crash_ring_dump_fn ring_dump);

/*
 * Appends a single line to the built-in static 64-line crash ring buffer
 * without heap allocation (safe to read async-signal-safely on crash).
 */
void Sys_LinuxCrashLog (const char *line);

/*
 * Prunes "<crash_dir>/kpx-*-sig*.txt" (and "<prefix>-sig*.txt" if different)
 * down to at most max_keep newest files ordered by modification time.
 */
void Sys_PruneLinuxCrashReports (const char *crash_dir, const char *prefix, int max_keep);

#endif /* SYS_CRASH_LINUX_H */
