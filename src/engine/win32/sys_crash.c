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
 * sys_crash.c: crash reports (new in this engine, not in the original game).
 *
 * An unhandled exception, or a fatal Com_Error, writes kpx_crash\kingpin-<date>-<time>.log next to kingpin_kpx.exe: what happened,
 * then the whole log ring (every record still in memory, debug included, whatever log_file says). An exception also writes
 * a minidump (.dmp, dbghelp.dll loaded at run time) and a list of the return-address candidates on the stack as
 * module+offset, which the build's .map files resolve (the optimised build has no frame pointers to walk).
 * The open log file, if any, gets the crash line too. Windows' own handling (the error dialog, a debugger) then goes on.
 */
#include "../qcommon/qcommon.h"
#include "winquake.h"
#include <dbghelp.h>

typedef BOOL (WINAPI *minidumpwrite_t) (HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
	PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

// "ref_gl.dll+0x1a2b3" for a code address, or "0x12345678" outside every module
static void Crash_Where (DWORD addr, char *out, int size)
{
	HMODULE	mod = NULL;
	char	path[MAX_PATH], *base;

	if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod) && mod
		&& GetModuleFileNameA (mod, path, sizeof(path)))
	{
		base = strrchr (path, '\\');
		_snprintf (out, size, "%s+0x%x", base ? base + 1 : path, (unsigned)(addr - (DWORD)mod));
	}
	else
		_snprintf (out, size, "0x%08x", (unsigned)addr);
	out[size - 1] = 0;
}

static const char *Crash_CodeName (DWORD code)
{
	switch (code)
	{
	case EXCEPTION_ACCESS_VIOLATION:		return "access_violation";
	case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:	return "array_bounds";
	case EXCEPTION_DATATYPE_MISALIGNMENT:	return "misalignment";
	case EXCEPTION_FLT_DIVIDE_BY_ZERO:		return "float_divide_by_zero";
	case EXCEPTION_FLT_INVALID_OPERATION:	return "float_invalid";
	case EXCEPTION_ILLEGAL_INSTRUCTION:		return "illegal_instruction";
	case EXCEPTION_IN_PAGE_ERROR:			return "in_page_error";
	case EXCEPTION_INT_DIVIDE_BY_ZERO:		return "divide_by_zero";
	case EXCEPTION_PRIV_INSTRUCTION:		return "privileged_instruction";
	case EXCEPTION_STACK_OVERFLOW:			return "stack_overflow";
	}
	return "exception";
}

static void Crash_Write (HANDLE f, const char *s)
{
	DWORD	written;

	WriteFile (f, s, (DWORD)strlen (s), &written, NULL);
}

// the dwords on the stack that point into a loaded module: return-address candidates, newest first
static void Crash_StackScan (HANDLE f, DWORD esp)
{
	char	line[256], where[160];
	DWORD	*p, v;
	int		i, found = 0;
	HMODULE	mod;

	for (i = 0, p = (DWORD *)esp ; i < 2048 && found < 32 ; i++, p++)
	{
		__try
		{
			v = *p;
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			break;
		}
		mod = NULL;
		if (v < 0x10000 || !GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)v, &mod) || !mod)
			continue;
		Crash_Where (v, where, sizeof(where));
		_snprintf (line, sizeof(line), "stack esp+0x%x %s\n", i * 4, where);
		line[sizeof(line) - 1] = 0;
		Crash_Write (f, line);
		found++;
	}
}

void Sys_CrashReport (const char *why, void *exception_pointers)
{
	EXCEPTION_POINTERS	*ep = (EXCEPTION_POINTERS *)exception_pointers;
	char		dir[MAX_PATH], base[MAX_PATH], path[MAX_PATH], line[1024], where[160], *slash;
	SYSTEMTIME	lt;
	HANDLE		f;
	HMODULE		dbghelp;
	minidumpwrite_t	writedump;

	// kpx_crash\ next to kingpin_kpx.exe (avoids colliding with TRAM Design's crash\ mod folder)
	if (!GetModuleFileNameA (NULL, dir, sizeof(dir)))
		strcpy (dir, ".\\kingpin.exe");
	slash = strrchr (dir, '\\');
	if (slash)
		*slash = 0;
	if (strlen (dir) + strlen ("\\kpx_crash") < sizeof(dir))
		strcat (dir, "\\kpx_crash");
	CreateDirectoryA (dir, NULL);
	GetLocalTime (&lt);
	_snprintf (base, sizeof(base), "%s\\kingpin-%04d%02d%02d-%02d%02d%02d", dir, lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond);
	base[sizeof(base) - 1] = 0;

	if (ep)
	{
		EXCEPTION_RECORD	*er = ep->ExceptionRecord;

		Crash_Where ((DWORD)er->ExceptionAddress, where, sizeof(where));
		if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
			_snprintf (line, sizeof(line), "crash code=0x%08x kind=%s at=%s access=%s target=0x%08x report=%s", (unsigned)er->ExceptionCode,
				Crash_CodeName (er->ExceptionCode), where, er->ExceptionInformation[0] == 0 ? "read" : er->ExceptionInformation[0] == 8 ? "execute" : "write",
				(unsigned)er->ExceptionInformation[1], KPLog_Q (base));
		else
			_snprintf (line, sizeof(line), "crash code=0x%08x kind=%s at=%s report=%s", (unsigned)er->ExceptionCode, Crash_CodeName (er->ExceptionCode),
				where, KPLog_Q (base));
	}
	else
		_snprintf (line, sizeof(line), "fatal msg=%s report=%s", KPLog_Q (why), KPLog_Q (base));
	line[sizeof(line) - 1] = 0;
	KPLog_CrashLine (line);		// into the ring and the open log file (flushed)

	// the report: the crash line, the stack candidates, the ring
	_snprintf (path, sizeof(path), "%s.log", base);
	path[sizeof(path) - 1] = 0;
	f = CreateFileA (path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f != INVALID_HANDLE_VALUE)
	{
		Crash_Write (f, line);
		Crash_Write (f, "\n");
		if (ep)
		{
			CONTEXT	*c = ep->ContextRecord;

			_snprintf (line, sizeof(line), "registers eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x eip=%08x\n",
				(unsigned)c->Eax, (unsigned)c->Ebx, (unsigned)c->Ecx, (unsigned)c->Edx, (unsigned)c->Esi, (unsigned)c->Edi, (unsigned)c->Ebp,
				(unsigned)c->Esp, (unsigned)c->Eip);
			line[sizeof(line) - 1] = 0;
			Crash_Write (f, line);
			Crash_StackScan (f, c->Esp);
		}
		Crash_Write (f, "--- log ring, oldest first ---\n");
		KPLog_DumpRing (f);
		CloseHandle (f);
	}

	if (!ep)
		return;

	// the minidump
	dbghelp = LoadLibraryA ("dbghelp.dll");
	writedump = dbghelp ? (minidumpwrite_t)GetProcAddress (dbghelp, "MiniDumpWriteDump") : NULL;
	if (writedump)
	{
		MINIDUMP_EXCEPTION_INFORMATION	mei;

		_snprintf (path, sizeof(path), "%s.dmp", base);
		path[sizeof(path) - 1] = 0;
		f = CreateFileA (path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (f != INVALID_HANDLE_VALUE)
		{
			mei.ThreadId = GetCurrentThreadId ();
			mei.ExceptionPointers = ep;
			mei.ClientPointers = FALSE;
			writedump (GetCurrentProcess (), GetCurrentProcessId (), f,
				(MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory), &mei, NULL, NULL);
			CloseHandle (f);
		}
	}
}

static LONG WINAPI Sys_CrashFilter (EXCEPTION_POINTERS *ep)
{
	static volatile LONG	inside;

	if (InterlockedExchange (&inside, 1))
		return EXCEPTION_CONTINUE_SEARCH;		// a crash while reporting one
	Sys_CrashReport ("exception", ep);
	return EXCEPTION_CONTINUE_SEARCH;			// Windows goes on as it would have (error dialog, debugger)
}

void Sys_InstallCrashHandler (void)
{
	SetUnhandledExceptionFilter (Sys_CrashFilter);
}
