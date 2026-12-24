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
 * src/engine/linux/sys_crash.c -- Strictly async-signal-safe Linux POSIX crash handler
 *                                 matching KPX_CLIENT_RESILIENCE_SPEC.md Section 5.
 */

#ifndef _WIN32

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sys_crash.h"

#include <dirent.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <ucontext.h>
#include <unistd.h>

/* Static 64 KiB alternate signal stack so stack overflows still dump cleanly. */
static unsigned char kpx_sigstack[65536];

static char kpx_crash_dir[512] = "kpx_crash";
static char kpx_crash_prefix[64] = "kpx-client";
static sys_crash_ring_dump_fn kpx_ring_dump_cb = NULL;
static volatile sig_atomic_t kpx_in_crash = 0;

/* Built-in static 64-line log ring (zero heap allocations). */
static char kpx_log_ring[SYS_CRASH_RING_LINES][SYS_CRASH_RING_LINELEN];
static volatile unsigned int kpx_log_ring_seq = 0;

void Sys_LinuxCrashLog (const char *line)
{
	unsigned int slot;
	char *dst;
	size_t i = 0;

	if (!line)
		return;

	slot = __atomic_fetch_add (&kpx_log_ring_seq, 1u, __ATOMIC_ACQ_REL);
	dst = kpx_log_ring[slot % SYS_CRASH_RING_LINES];

	while (line[i] && i + 1 < SYS_CRASH_RING_LINELEN)
	{
		char c = line[i];
		if (c == '\r' || c == '\n')
			break;
		dst[i++] = c;
	}
	dst[i] = '\0';
}

/* ============================================================================
 * Strictly Async-Signal-Safe Formatting & Output Primitives
 * (zero malloc, free, snprintf, fprintf, or syslog)
 * ============================================================================ */

static void Crash_WriteAll (int fd, const char *buf, size_t len)
{
	size_t off = 0;
	while (off < len)
	{
		ssize_t w = write (fd, buf + off, len - off);
		if (w < 0)
		{
			if (errno == EINTR)
				continue;
			break;
		}
		if (w == 0)
			break;
		off += (size_t)w;
	}
}

static void Crash_WriteStr (int fd, const char *s)
{
	size_t len = 0;
	if (fd < 0 || !s)
		return;
	while (s[len])
		len++;
	if (len > 0)
		Crash_WriteAll (fd, s, len);
}

static void Crash_WriteStrBounded (int fd, const char *s, size_t max_len)
{
	size_t len = 0;
	if (fd < 0 || !s)
		return;
	while (len < max_len && s[len])
		len++;
	if (len > 0)
		Crash_WriteAll (fd, s, len);
}

static void Crash_WriteHex (int fd, uintptr_t val)
{
	static const char hex[] = "0123456789abcdef";
	char buf[2 + sizeof(uintptr_t) * 2 + 1];
	int digits = (int)(sizeof(uintptr_t) * 2);
	int i;

	buf[0] = '0';
	buf[1] = 'x';
	for (i = 0; i < digits; i++)
	{
		int shift = (digits - 1 - i) * 4;
		buf[2 + i] = hex[(val >> shift) & 0xFu];
	}
	buf[2 + digits] = '\0';
	Crash_WriteAll (fd, buf, (size_t)(2 + digits));
}

static void Crash_WriteDec (int fd, unsigned long val)
{
	char buf[32];
	int pos = (int)sizeof(buf) - 1;

	buf[pos] = '\0';
	if (val == 0)
	{
		buf[--pos] = '0';
	}
	else
	{
		while (val > 0 && pos > 0)
		{
			buf[--pos] = (char)('0' + (val % 10UL));
			val /= 10UL;
		}
	}
	Crash_WriteAll (fd, buf + pos, (size_t)((int)sizeof(buf) - 1 - pos));
}

static size_t Crash_AppendStr (char *dst, size_t cap, size_t pos, const char *s)
{
	if (!s)
		return pos;
	while (*s && pos + 1 < cap)
		dst[pos++] = *s++;
	dst[pos] = '\0';
	return pos;
}

static size_t Crash_AppendDec (char *dst, size_t cap, size_t pos, unsigned long val)
{
	char num[32];
	int np = (int)sizeof(num) - 1;
	num[np] = '\0';
	if (val == 0)
	{
		num[--np] = '0';
	}
	else
	{
		while (val > 0 && np > 0)
		{
			num[--np] = (char)('0' + (val % 10UL));
			val /= 10UL;
		}
	}
	return Crash_AppendStr (dst, cap, pos, num + np);
}

static void Crash_DumpBuiltinRing (int fd)
{
	unsigned int seq = __atomic_load_n (&kpx_log_ring_seq, __ATOMIC_ACQUIRE);
	unsigned int count = (seq < SYS_CRASH_RING_LINES) ? seq : SYS_CRASH_RING_LINES;
	unsigned int start = seq - count;
	unsigned int i;

	for (i = 0; i < count; i++)
	{
		const char *line = kpx_log_ring[(start + i) % SYS_CRASH_RING_LINES];
		Crash_WriteStrBounded (fd, line, SYS_CRASH_RING_LINELEN - 1);
		Crash_WriteAll (fd, "\n", 1);
	}
}

static void Sys_LinuxCrashSignalHandler (int sig, siginfo_t *si, void *uctx)
{
	void *bt[32];
	int bt_n;
	int fd;
	int maps_fd;
	char path[768];
	size_t pos = 0;
	unsigned long pid_num = (unsigned long)getpid ();
	unsigned long sig_num = (unsigned long)(sig & 0x7f);

	if (kpx_in_crash)
		_exit (128 + (int)sig_num);
	kpx_in_crash = 1;

	/* Assemble "<crash_dir>/<prefix>-sig<N>-<pid>.txt" strictly without snprintf/malloc */
	pos = Crash_AppendStr (path, sizeof(path), pos, kpx_crash_dir);
	if (pos > 0 && path[pos - 1] != '/')
		pos = Crash_AppendStr (path, sizeof(path), pos, "/");
	pos = Crash_AppendStr (path, sizeof(path), pos, kpx_crash_prefix);
	pos = Crash_AppendStr (path, sizeof(path), pos, "-sig");
	pos = Crash_AppendDec (path, sizeof(path), pos, sig_num);
	pos = Crash_AppendStr (path, sizeof(path), pos, "-");
	pos = Crash_AppendDec (path, sizeof(path), pos, pid_num);
	pos = Crash_AppendStr (path, sizeof(path), pos, ".txt");

	(void)mkdir (kpx_crash_dir, 0755);
	fd = open (path, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		fd = STDERR_FILENO;

	Crash_WriteStr (fd, "KPX Linux crash report\nsignal=");
	Crash_WriteDec (fd, sig_num);
	Crash_WriteStr (fd, " pid=");
	Crash_WriteDec (fd, pid_num);
	if (si)
	{
		Crash_WriteStr (fd, " si_code=");
		Crash_WriteDec (fd, (unsigned long)(si->si_code < 0 ? 0 : si->si_code));
		Crash_WriteStr (fd, " fault_addr=");
		Crash_WriteHex (fd, (uintptr_t)si->si_addr);
	}
	Crash_WriteStr (fd, "\n");

#if defined(__x86_64__) && defined(REG_RIP)
	if (uctx)
	{
		const ucontext_t *uc = (const ucontext_t *)uctx;
		Crash_WriteStr (fd, "RIP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RIP]);
		Crash_WriteStr (fd, " RSP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RSP]);
		Crash_WriteStr (fd, " RBP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RBP]);
		Crash_WriteStr (fd, " RAX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RAX]);
		Crash_WriteStr (fd, " RBX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RBX]);
		Crash_WriteStr (fd, " RCX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RCX]);
		Crash_WriteStr (fd, " RDX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_RDX]);
		Crash_WriteStr (fd, "\n");
	}
#elif defined(__i386__) && defined(REG_EIP)
	if (uctx)
	{
		const ucontext_t *uc = (const ucontext_t *)uctx;
		Crash_WriteStr (fd, "EIP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_EIP]);
		Crash_WriteStr (fd, " ESP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_ESP]);
		Crash_WriteStr (fd, " EBP=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_EBP]);
		Crash_WriteStr (fd, " EAX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_EAX]);
		Crash_WriteStr (fd, " EBX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_EBX]);
		Crash_WriteStr (fd, " ECX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_ECX]);
		Crash_WriteStr (fd, " EDX=");
		Crash_WriteHex (fd, (uintptr_t)uc->uc_mcontext.gregs[REG_EDX]);
		Crash_WriteStr (fd, "\n");
	}
#else
	(void)uctx;
#endif

	Crash_WriteStr (fd, "--- log ring (oldest first) ---\n");
	if (kpx_ring_dump_cb)
		kpx_ring_dump_cb (fd);
	else
		Crash_DumpBuiltinRing (fd);

	Crash_WriteStr (fd, "--- backtrace ---\n");
	bt_n = backtrace (bt, 32);
	if (bt_n > 0)
		backtrace_symbols_fd (bt, bt_n, fd);

	maps_fd = open ("/proc/self/maps", O_RDONLY);
	if (maps_fd >= 0)
	{
		char mbuf[512];
		ssize_t r;
		Crash_WriteStr (fd, "--- /proc/self/maps ---\n");
		while ((r = read (maps_fd, mbuf, sizeof(mbuf))) > 0)
			Crash_WriteAll (fd, mbuf, (size_t)r);
		close (maps_fd);
	}

	if (fd != STDERR_FILENO)
		close (fd);

	_exit (128 + (int)sig_num);
}

/* ============================================================================
 * Startup Crash-Report Retention Pruning (runs in normal context before signals)
 * ============================================================================ */

typedef struct
{
	char    name[256];
	time_t  mtime_sec;
	long    mtime_nsec;
} crash_file_entry_t;

static int CompareCrashFileDesc (const void *a, const void *b)
{
	const crash_file_entry_t *ea = (const crash_file_entry_t *)a;
	const crash_file_entry_t *eb = (const crash_file_entry_t *)b;
	if (ea->mtime_sec != eb->mtime_sec)
		return (ea->mtime_sec > eb->mtime_sec) ? -1 : 1;
	if (ea->mtime_nsec != eb->mtime_nsec)
		return (ea->mtime_nsec > eb->mtime_nsec) ? -1 : 1;
	return strcmp (eb->name, ea->name);
}

static int MatchesCrashReportName (const char *name, const char *prefix)
{
	size_t nlen;
	const char *sig_pos;

	if (!name)
		return 0;
	nlen = strlen (name);
	if (nlen < 12 || strcmp (name + nlen - 4, ".txt") != 0)
		return 0;

	/* Match standard "kpx-*-sig*.txt" reports */
	if (strncmp (name, "kpx-", 4) == 0)
	{
		sig_pos = strstr (name + 4, "-sig");
		if (sig_pos && sig_pos[4] >= '0' && sig_pos[4] <= '9')
			return 1;
	}

	/* Also match custom "<prefix>-sig*.txt" if prefix does not start with "kpx-" */
	if (prefix && prefix[0])
	{
		size_t plen = strlen (prefix);
		if (nlen > plen + 8 && strncmp (name, prefix, plen) == 0
			&& strncmp (name + plen, "-sig", 4) == 0
			&& name[plen + 4] >= '0' && name[plen + 4] <= '9')
			return 1;
	}

	return 0;
}

void Sys_PruneLinuxCrashReports (const char *crash_dir, const char *prefix, int max_keep)
{
	DIR *d;
	struct dirent *de;
	crash_file_entry_t *entries = NULL;
	size_t count = 0, cap = 0, i;
	const char *dir = (crash_dir && crash_dir[0]) ? crash_dir : "kpx_crash";

	if (max_keep < 0)
		max_keep = 0;

	d = opendir (dir);
	if (!d)
		return;

	while ((de = readdir (d)) != NULL)
	{
		char full[768];
		struct stat st;

		if (!MatchesCrashReportName (de->d_name, prefix))
			continue;

		snprintf (full, sizeof(full), "%s/%s", dir, de->d_name);
		if (stat (full, &st) != 0 || !S_ISREG (st.st_mode))
			continue;

		if (count == cap)
		{
			size_t new_cap = cap ? (cap * 2) : 32;
			crash_file_entry_t *grown = (crash_file_entry_t *)realloc (entries, new_cap * sizeof(*entries));
			if (!grown)
				break;
			entries = grown;
			cap = new_cap;
		}
		snprintf (entries[count].name, sizeof(entries[count].name), "%s", de->d_name);
		entries[count].mtime_sec = st.st_mtim.tv_sec;
		entries[count].mtime_nsec = st.st_mtim.tv_nsec;
		count++;
	}
	closedir (d);

	if (count > (size_t)max_keep)
	{
		qsort (entries, count, sizeof(*entries), CompareCrashFileDesc);
		for (i = (size_t)max_keep; i < count; i++)
		{
			char full[768];
			snprintf (full, sizeof(full), "%s/%s", dir, entries[i].name);
			(void)unlink (full);
		}
	}

	free (entries);
}

void Sys_InstallLinuxCrashHandler (const char *crash_dir, const char *prefix,
	sys_crash_ring_dump_fn ring_dump)
{
	stack_t ss;
	struct sigaction sa;

	if (crash_dir && crash_dir[0])
		snprintf (kpx_crash_dir, sizeof(kpx_crash_dir), "%s", crash_dir);
	else
		snprintf (kpx_crash_dir, sizeof(kpx_crash_dir), "kpx_crash");

	if (prefix && prefix[0])
		snprintf (kpx_crash_prefix, sizeof(kpx_crash_prefix), "%s", prefix);
	else
		snprintf (kpx_crash_prefix, sizeof(kpx_crash_prefix), "kpx-client");

	kpx_ring_dump_cb = ring_dump;

	/* Prune old crash reports down to newest SYS_CRASH_MAX_KEEP (20) on clean startup. */
	Sys_PruneLinuxCrashReports (kpx_crash_dir, kpx_crash_prefix, SYS_CRASH_MAX_KEEP);

	/* Pre-load libgcc_s.so.1 outside signal context so backtrace() never calls dlopen()/malloc() on crash. */
	{
		void *warm[2];
		(void)backtrace (warm, 2);
	}

	memset (&ss, 0, sizeof(ss));
	ss.ss_sp = kpx_sigstack;
	ss.ss_size = sizeof(kpx_sigstack);
	ss.ss_flags = 0;
	(void)sigaltstack (&ss, NULL);

	memset (&sa, 0, sizeof(sa));
	sa.sa_sigaction = Sys_LinuxCrashSignalHandler;
	sigemptyset (&sa.sa_mask);
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;

	(void)sigaction (SIGSEGV, &sa, NULL);
	(void)sigaction (SIGBUS, &sa, NULL);
	(void)sigaction (SIGFPE, &sa, NULL);
	(void)sigaction (SIGILL, &sa, NULL);
	(void)sigaction (SIGABRT, &sa, NULL);
}

#endif /* !_WIN32 */
