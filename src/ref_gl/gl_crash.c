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
 * gl_crash.c: problem reports.
 *
 * Reports go to <gamedir>/kp-refgl-reports/<date-time>-<kind>/ (or %LOCALAPPDATA%\kp-refgl\reports when the game
 * folder cannot be written), one folder per problem, for the player to attach to a bug report. Nothing is sent anywhere.
 *
 *  - The session record: a small file mapped into memory while the renderer runs (session.dat). It holds the build,
 *    the host, Windows and GL versions, what the renderer is doing (stage, console command, map, last asset, frame
 *    count), the last error and the renderer's recent console lines. Mapped pages reach the disk even when the process
 *    is killed or exits without shutting the renderer down, so the next start can tell that and write a report.
 *  - The crash handler (vectored, so it runs even when the host catches the exception): on an access violation and the
 *    like, when the renderer is on the faulting stack, it writes report.txt (exception, registers, the code addresses on
 *    the stack as module+offset, the session record) and crash.dmp (a minidump, module paths filtered), once per process,
 *    from a helper thread so a stack overflow still has stack to use. It never calls into the host and always lets the exception
 *    go on to the host's own handling.
 *  - The next start: an unfinished session gives a console notice; a crash report of this same build gets symbols.txt
 *    (function and line for each renderer address) when ref_gl.pdb is beside the DLL.
 *  - r_bugreport writes the same kind of folder on demand (record, cvars, models, images, a screenshot);
 *    r_crashtest makes each kind of failure on purpose, to check the reports.
 *
 * Always on: nothing leaves the player's computer unless they attach a folder to a report themselves.
 */
#include <stdatomic.h>
#include "gl_local.h"
#include "gl_imgenc.h"
#include "gl_crash.h"
#include "ref_build.h"

#ifdef _WIN32	// the whole of the problem reports is Windows-only; other platforms get the entry points at the end, doing nothing

#define CR_MAGIC		"KPRSES4"
#define CR_RING			16384
#define CR_FRAMES		80			// code addresses listed from a stack
#define CR_SCAN			16384		// stack slots looked at
#define CR_NOTED_EXCEPTIONS	8		// serious exceptions that are not ours: the first ones are noted in the record
#define CR_MAXROOT		200			// longest reports folder path (report paths must fit MAX_PATH)

// Addresses and stack slots are pointer-sized (DWORD_PTR, the same type as DWORD on 32-bit Windows). A full address is
// printed with CR_ADDR and CR_A: eight hex digits on 32-bit, the pointer's width on 64-bit; offsets into a module fit
// in a DWORD on both. CR_SP and CR_IP: a thread context's stack and instruction pointers.
#ifdef _WIN64
#define CR_ADDR			"%p"
#define CR_A(a)			((void *)(a))
#define CR_SP(c)		((c)->Rsp)
#define CR_IP(c)		((c)->Rip)
#else
#define CR_ADDR			"%08lX"
#define CR_A(a)			((DWORD)(a))
#define CR_SP(c)		((c)->Esp)
#define CR_IP(c)		((c)->Eip)
#endif

enum { CR_NONE, CR_RUNNING, CR_CLEAN };

typedef struct
{
	char			magic[8];
	volatile LONG	state;
	DWORD			pid;
	char			build[192];
	char			started[24];
	char			host[40];
	char			os[48];
	char			gl_vendor[64];
	char			gl_renderer[128];
	char			gl_version[96];
	char			stage[48];
	char			command[48];
	char			map[64];
	char			asset[128];
	unsigned		frames;
	char			error[256];
	char			exitnote[160];
	char			exitstack[4096];
	char			report[64];			// folder of the crash report written in this session
	unsigned		exceptions;			// serious exceptions seen that were not the renderer's own crash
	char			lastexc[192];		// the last of them: code, address, thread
	char			lastexcstack[3072];
	unsigned		ringpos;			// bytes ever written to the ring
	char			ring[CR_RING];
} crsession_t;

static crsession_t	cr_local;				// until the file is mapped, and after it is closed
static crsession_t	*cr = &cr_local;
static HANDLE		cr_file = INVALID_HANDLE_VALUE, cr_mapping;
static char			cr_sessionpath[MAX_PATH];
static char			cr_sessiondir[MAX_PATH];	// live session.dat lives in %LOCALAPPDATA%/%TEMP% (never clutters gamedir)
static char			cr_root[MAX_PATH];		// the reports folder (materialized lazily only when a report is written)
static char			cr_fallback_root[MAX_PATH];
static int			cr_root_ready;
static int			cr_started;

static HMODULE		cr_module;				// this DLL
static DWORD_PTR	cr_base, cr_icd_base;
static DWORD		cr_size, cr_icd_size;	// the OpenGL driver (its own threads can fault without the renderer on their stack)
static char			cr_dllpath[MAX_PATH];
static char			cr_exename[64];
static char			cr_build[192];

static void			*cr_veh;
static _Atomic int		cr_fired;

typedef BOOL (WINAPI *minidump_fn_t) (HANDLE, DWORD, HANDLE, int, void *, void *, void *);
static minidump_fn_t	cr_minidump;
static HMODULE		cr_dbghelp;

static void Cpy (char *dst, const char *src, int size)
{
	if (!src)
		src = "";
	lstrcpynA (dst, src, size);
}

/*
==============================================================================

BUILD IDENTITY

==============================================================================
*/

// the CodeView record of this image: the PDB's GUID and age, which tie a report to ref_gl.pdb
static void CR_PdbId (char *out, int size)
{
	const BYTE					*base = (const BYTE *)cr_module;
	const IMAGE_NT_HEADERS		*nt;
	const IMAGE_DEBUG_DIRECTORY	*dd;
	DWORD						n, i;

	Cpy (out, "none", size);
	if (!base)
		return;
	nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
	n = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG].Size / sizeof (*dd);
	dd = (const IMAGE_DEBUG_DIRECTORY *)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG].VirtualAddress);
	for (i = 0; i < n; i++, dd++)
	{
		const BYTE	*cv = base + dd->AddressOfRawData;
		const GUID	*g;

		if (dd->Type != IMAGE_DEBUG_TYPE_CODEVIEW || !dd->AddressOfRawData || memcmp (cv, "RSDS", 4))
			continue;
		g = (const GUID *)(cv + 4);
		wsprintfA (out, "%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X/%lu",
			g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
			g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7], *(const DWORD *)(cv + 20));
		return;
	}
}

const char *CR_BuildString (void)
{
	if (!cr_build[0])
	{
		char	pdb[64];

		CR_PdbId (pdb, sizeof (pdb));
		wsprintfA (cr_build, REF_PRODUCT_NAME " " REF_VERSION_STRING " (%s, MSVC %lu, pdb %s)", REF_BUILD_REVISION,
			(DWORD)_MSC_FULL_VER, pdb);
	}
	return cr_build;
}

/*
==============================================================================

MODULES AND STACKS (no locks: usable inside the crash handler)

==============================================================================
*/

// the image that holds addr: its base and a name (the export name, the host's file name, or the base)
static int CR_ModuleOf (DWORD_PTR addr, DWORD_PTR *base, char *name, int size)
{
	MEMORY_BASIC_INFORMATION	mbi;
	const BYTE					*b;

	if (!VirtualQuery ((void *)addr, &mbi, sizeof (mbi)) || mbi.Type != MEM_IMAGE || mbi.State != MEM_COMMIT)
		return 0;
	b = (const BYTE *)mbi.AllocationBase;
	*base = (DWORD_PTR)b;
	if (name)
	{
		wsprintfA (name, "image@" CR_ADDR, CR_A (b));
		__try
		{
			const IMAGE_NT_HEADERS	*nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
			DWORD					rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;

			if ((HMODULE)b == GetModuleHandleA (NULL) && cr_exename[0])
				Cpy (name, cr_exename, size);
			else if (rva)
				Cpy (name, (const char *)(b + ((const IMAGE_EXPORT_DIRECTORY *)(b + rva))->Name), size);
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
		}
	}
	return 1;
}

static int CR_IsExecutable (DWORD_PTR addr)
{
	MEMORY_BASIC_INFORMATION	mbi;

	if (!VirtualQuery ((void *)addr, &mbi, sizeof (mbi)) || mbi.Type != MEM_IMAGE || mbi.State != MEM_COMMIT)
		return 0;
	return (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// n bytes at addr, copied by the system; 0 when they cannot be read. The scans read other functions' stack frames and
// code that can be unloaded meanwhile: a load could fault, and a sanitizer build reports it
static int CR_Read (const void *addr, void *out, SIZE_T n)
{
	SIZE_T	got;

	return ReadProcessMemory (GetCurrentProcess (), addr, out, n, &got) && got == n;
}

// a return address follows a call instruction (E8 rel32, or FF /2 with a 2..7 byte operand)
static int CR_AfterCall (DWORD_PTR addr)
{
	BYTE		code[7];
	const BYTE	*p = code + sizeof (code);		// p[-k]: the byte k before addr
	int			k;

	if (!CR_IsExecutable (addr - 7) || !CR_IsExecutable (addr - 1) || !CR_Read ((const void *)(addr - 7), code, sizeof (code)))
		return 0;
	if (p[-5] == 0xE8)
		return 1;
	for (k = 2; k <= 7; k++)
		if (p[-k] == 0xFF && ((p[-k + 1] >> 3) & 7) == 2)
			return 1;
	return 0;
}

static int CR_Ours (DWORD_PTR addr)
{
	return cr_base && addr - cr_base < cr_size;
}

// a scan starts at esp (aligned) only when it lies inside this thread's stack [StackLimit, StackBase); top is StackBase
static const DWORD_PTR *CR_ScanStart (DWORD_PTR esp, const DWORD_PTR *top)
{
	const DWORD_PTR	*low = (const DWORD_PTR *)((NT_TIB *)NtCurrentTeb ())->StackLimit;
	const DWORD_PTR	*p = (const DWORD_PTR *)(esp & ~(DWORD_PTR)(sizeof (DWORD_PTR) - 1));

	return (p >= low && p < top) ? p : top;
}

// the code addresses on a stack, as "module+offset" lines; returns how many were renderer addresses
static int CR_StackList (DWORD_PTR eip, const DWORD_PTR *esp, const DWORD_PTR *top, char *out, int size)
{
	char		name[64], line[160];
	DWORD_PTR	base;
	int			n = 0, ours = 0, slots = 0, len = 0;

	out[0] = 0;
	esp = (const DWORD_PTR *)((DWORD_PTR)esp & ~(DWORD_PTR)(sizeof (DWORD_PTR) - 1));
	if (eip && CR_ModuleOf (eip, &base, name, sizeof (name)))
	{
		len += wsprintfA (out + len, "  eip      %s+0x%08lX\r\n", name, (DWORD)(eip - base));
		ours += CR_Ours (eip);
	}
	else if (eip)
		len += wsprintfA (out + len, "  eip      " CR_ADDR " (not in a module)\r\n", CR_A (eip));
	for (; esp < top && slots < CR_SCAN && n < CR_FRAMES; esp++, slots++)
	{
		DWORD_PTR	v;

		if (!CR_Read (esp, &v, sizeof (v)))
			break;
		if (v < 0x10000 || !CR_AfterCall (v) || !CR_ModuleOf (v, &base, name, sizeof (name)))
			continue;
		wsprintfA (line, "  [%05lX]  %s+0x%08lX%s\r\n", (DWORD)slots * (DWORD)sizeof (DWORD_PTR), name, (DWORD)(v - base),
			CR_Ours (v) ? "  *" : "");
		if (len + lstrlenA (line) >= size)
			break;
		lstrcpyA (out + len, line);
		len += lstrlenA (line);
		ours += CR_Ours (v);
		n++;
	}
	return ours;
}

// is the renderer on this stack at all (eip, or a return address into it)?
static int CR_Involved (DWORD_PTR eip, const DWORD_PTR *esp, const DWORD_PTR *top)
{
	int		slots = 0;

	if (CR_Ours (eip))
		return 1;
	for (; esp < top && slots < CR_SCAN; esp++, slots++)
	{
		DWORD_PTR	v;

		if (!CR_Read (esp, &v, sizeof (v)))
			break;
		if (CR_Ours (v) && CR_AfterCall (v))
			return 1;
	}
	return 0;
}

/*
==============================================================================

THE RECORD

==============================================================================
*/

static void CR_RingAdd (const char *text)
{
	crsession_t	*s = cr;

	for (; *text; text++)
	{
		if (*text == '\r')
			continue;
		s->ring[s->ringpos % CR_RING] = *text;
		s->ringpos++;
	}
}

void CR_SetGLStrings (const char *vendor, const char *renderer, const char *version)
{
	Cpy (cr->gl_vendor, vendor, sizeof (cr->gl_vendor));
	Cpy (cr->gl_renderer, renderer, sizeof (cr->gl_renderer));
	Cpy (cr->gl_version, version, sizeof (cr->gl_version));

	// the driver's own DLL: where the context's entry points are (opengl32.dll only forwards to it)
	cr_icd_base = cr_icd_size = 0;
	if (qwglGetProcAddress)
	{
		DWORD_PTR	fn = (DWORD_PTR)qwglGetProcAddress ("glBindBuffer"), base;

		if (!fn)
			fn = (DWORD_PTR)qwglGetProcAddress ("glActiveTextureARB");
		if (fn && CR_ModuleOf (fn, &base, NULL, 0) && (HMODULE)base != cr_module)
		{
			const IMAGE_NT_HEADERS	*nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);

			cr_icd_base = base;
			cr_icd_size = nt->OptionalHeader.SizeOfImage;
		}
	}
}

void CR_Asset (const char *name)
{
	Cpy (cr->asset, name, sizeof (cr->asset));
}

static const char *CR_Stage (const char *stage)
{
	static char	prev[48];

	Cpy (prev, cr->stage, sizeof (prev));
	Cpy (cr->stage, stage, sizeof (cr->stage));
	return prev;
}

static void CR_Now (char *out, int dashed)
{
	SYSTEMTIME	t;

	GetLocalTime (&t);
	if (dashed)
		wsprintfA (out, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	else
		wsprintfA (out, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

static int R_OsVersion (OSVERSIONINFOW *v)
{
	typedef LONG (WINAPI *rtlgetversion_t) (OSVERSIONINFOW *);
	HMODULE			ntdll = GetModuleHandleA ("ntdll.dll");
	rtlgetversion_t	fn = ntdll ? (rtlgetversion_t)GetProcAddress (ntdll, "RtlGetVersion") : NULL;

	memset (v, 0, sizeof (*v));
	v->dwOSVersionInfoSize = sizeof (*v);
	return fn && fn (v) == 0;
}

static void CR_OsVersion (char *out)
{
	OSVERSIONINFOW	v;

	if (R_OsVersion (&v))
		wsprintfA (out, "Windows %lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
	else
		Cpy (out, "Windows (version unknown)", 48);
}

/*
==============================================================================

REPORT TEXT (static buffers: also used inside the crash handler)

==============================================================================
*/

static char		cr_text[128 * 1024];
static int		cr_textlen;

static void CR_Text (const char *fmt, ...)
{
	char	line[1100];
	va_list	args;
	int		n;

	va_start (args, fmt);
	n = wvsprintfA (line, fmt, args);
	va_end (args);
	if (n > 0 && cr_textlen + n < (int)sizeof (cr_text) - 1)
	{
		memcpy (cr_text + cr_textlen, line, n);
		cr_textlen += n;
		cr_text[cr_textlen] = 0;
	}
}

static void CR_TextRaw (const char *s, int n)
{
	for (; n > 0 && cr_textlen < (int)sizeof (cr_text) - 2; s++, n--)
	{
		if (*s == '\n')
			cr_text[cr_textlen++] = '\r';
		cr_text[cr_textlen++] = *s;
	}
	cr_text[cr_textlen] = 0;
}

// the session record as text
static void CR_TextRecord (const crsession_t *s)
{
	unsigned	start, count;

	CR_Text ("build      %s\r\n", s->build);
	CR_Text ("started    %s\r\n", s->started);
	CR_Text ("host       %s\r\n", s->host);
	CR_Text ("windows    %s\r\n", s->os);
	CR_Text ("gl         %s | %s | %s\r\n", s->gl_vendor, s->gl_renderer, s->gl_version);
	CR_Text ("stage      %s\r\n", s->stage);
	CR_Text ("command    %s\r\n", s->command);
	CR_Text ("map        %s\r\n", s->map);
	CR_Text ("asset      %s\r\n", s->asset);
	CR_Text ("frames     %lu\r\n", (DWORD)s->frames);
	CR_Text ("last error %s\r\n", s->error);
	if (s->exitnote[0])
		CR_Text ("exit       %s\r\n", s->exitnote);
	if (s->lastexc[0])
	{
		CR_Text ("exceptions %lu not reported as a renderer crash; the last of the first %d: %s\r\n", (DWORD)s->exceptions,
			CR_NOTED_EXCEPTIONS, s->lastexc);
		CR_Text ("\r\nits stack (code addresses, newest first; * = renderer):\r\n");
		CR_TextRaw (s->lastexcstack, lstrlenA (s->lastexcstack));
	}
	if (s->exitstack[0])
	{
		CR_Text ("\r\nstack at exit (code addresses, newest first; * = renderer):\r\n");
		CR_TextRaw (s->exitstack, lstrlenA (s->exitstack));
	}
	CR_Text ("\r\nrecent renderer console lines:\r\n");
	count = s->ringpos < CR_RING ? s->ringpos : CR_RING;
	start = s->ringpos - count;
	while (count)
	{
		unsigned	at = start % CR_RING, n = CR_RING - at;

		if (n > count)
			n = count;
		CR_TextRaw (s->ring + at, n);
		start += n;
		count -= n;
	}
	CR_Text ("\r\n");
}

static int CR_WriteFile (const char *path, const void *data, int size)
{
	HANDLE	f = CreateFileA (path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	DWORD	done = 0;

	if (f == INVALID_HANDLE_VALUE)
		return 0;
	WriteFile (f, data, size, &done, NULL);
	CloseHandle (f);
	return done == (DWORD)size;
}

static void CR_AppendFile (const char *path, const char *text)
{
	HANDLE	f = CreateFileA (path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	DWORD	done;

	if (f == INVALID_HANDLE_VALUE)
		return;
	WriteFile (f, text, lstrlenA (text), &done, NULL);
	CloseHandle (f);
}

static int CR_EnsureRootReady (void);

// a new report folder <root>\<date-time>-<kind>; its name goes to folder
static int CR_NewFolder (const char *kind, char *folder, char *path)
{
	char	stamp[24];
	int		k;

	if (!CR_EnsureRootReady ())
		return 0;
	CR_Now (stamp, 1);
	for (k = 0; k < 10; k++)
	{
		if (k)
			wsprintfA (folder, "%s-%s-%d", stamp, kind, k);
		else
			wsprintfA (folder, "%s-%s", stamp, kind);
		wsprintfA (path, "%s\\%s", cr_root, folder);
		if (CreateDirectoryA (path, NULL))
			return 1;
	}
	return 0;
}

/*
==============================================================================

THE CRASH HANDLER

==============================================================================
*/

// copies of the exception (the faulting frame is gone once the handler returns, and a late helper thread must not read
// it), the faulting thread and its stack, and who writes the report: the helper thread or, if it does not run, the handler
static EXCEPTION_RECORD		cr_er;
static CONTEXT				cr_ctx;
static EXCEPTION_POINTERS	cr_eps = { &cr_er, &cr_ctx };
static EXCEPTION_POINTERS	*cr_ep = &cr_eps;
static DWORD				cr_thread;
static const DWORD_PTR		*cr_stacktop, *cr_stackstart;
static _Atomic int			cr_writer;
static volatile DWORD		cr_scanning;			// the thread scanning in the handler: a fault while scanning is not looked at
static char					cr_stack[6000];

static const char *CR_CodeName (DWORD code)
{
	switch (code)
	{
	case EXCEPTION_ACCESS_VIOLATION:		return "access violation";
	case EXCEPTION_ILLEGAL_INSTRUCTION:		return "illegal instruction";
	case EXCEPTION_PRIV_INSTRUCTION:		return "privileged instruction";
	case EXCEPTION_INT_DIVIDE_BY_ZERO:		return "integer divide by zero";
	case EXCEPTION_IN_PAGE_ERROR:			return "in-page error";
	case EXCEPTION_STACK_OVERFLOW:			return "stack overflow";
	case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:	return "array bounds exceeded";
	case 0xC0000374:						return "heap corruption";
	}
	return NULL;
}

static void CR_WriteCrash (int inline_write)
{
	const EXCEPTION_RECORD	*er = cr_ep->ExceptionRecord;
	const CONTEXT			*c = cr_ep->ContextRecord;
	char					folder[64], path[MAX_PATH], file[MAX_PATH], name[64];
	DWORD_PTR				base;

	if (atomic_exchange (&cr_writer, 1))
		return;			// the other path writes it
	if (!CR_NewFolder ("crash", folder, path))
		return;

	cr_textlen = 0;
	cr_text[0] = 0;
	CR_Text ("kp-refgl crash report\r\n\r\n");
	CR_Text ("exception  %08lX %s\r\n", er->ExceptionCode, CR_CodeName (er->ExceptionCode));
	if (CR_ModuleOf ((DWORD_PTR)er->ExceptionAddress, &base, name, sizeof (name)))
		CR_Text ("address    %s+0x%08lX\r\n", name, (DWORD)((DWORD_PTR)er->ExceptionAddress - base));
	else
		CR_Text ("address    " CR_ADDR "\r\n", CR_A (er->ExceptionAddress));
	if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
		CR_Text ("access     %s " CR_ADDR "\r\n", er->ExceptionInformation[0] == 0 ? "read of" : er->ExceptionInformation[0] == 1 ? "write to" : "execution of",
			CR_A (er->ExceptionInformation[1]));
	CR_Text ("thread     %lu\r\n", cr_thread);
#ifdef _WIN64
	CR_Text ("registers  rax %p rbx %p rcx %p rdx %p rsi %p rdi %p\r\n", CR_A (c->Rax), CR_A (c->Rbx), CR_A (c->Rcx),
		CR_A (c->Rdx), CR_A (c->Rsi), CR_A (c->Rdi));
	CR_Text ("           rsp %p rbp %p rip %p efl %08lX\r\n", CR_A (c->Rsp), CR_A (c->Rbp), CR_A (c->Rip), c->EFlags);
#else
	CR_Text ("registers  eax %08lX ebx %08lX ecx %08lX edx %08lX esi %08lX edi %08lX\r\n",
		c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi);
	CR_Text ("           esp %08lX ebp %08lX eip %08lX efl %08lX\r\n", c->Esp, c->Ebp, c->Eip, c->EFlags);
#endif
	CR_Text ("\r\nstack (code addresses, newest first; * = renderer):\r\n");
	CR_StackList (CR_IP (c), cr_stackstart, cr_stacktop, cr_stack, sizeof (cr_stack));
	CR_TextRaw (cr_stack, lstrlenA (cr_stack));
	CR_Text ("\r\n");
	CR_TextRecord (cr);

	wsprintfA (file, "%s\\report.txt", path);
	CR_WriteFile (file, cr_text, cr_textlen);
	Cpy (cr->report, folder, sizeof (cr->report));

	// the minidump last: the text report is there even if this fails
	if (cr_minidump && !(inline_write && er->ExceptionCode == EXCEPTION_STACK_OVERFLOW))
	{
		struct { DWORD thread; EXCEPTION_POINTERS *ep; BOOL client; } info;
		HANDLE	f;
		int		type = 0x00000080 | 0x00000020;		// MiniDumpFilterModulePaths | MiniDumpWithUnloadedModules

		wsprintfA (file, "%s\\crash.dmp", path);
		f = CreateFileA (file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (f != INVALID_HANDLE_VALUE)
		{
			info.thread = cr_thread;
			info.ep = cr_ep;
			info.client = FALSE;
			cr_minidump (GetCurrentProcess (), GetCurrentProcessId (), f, type, &info, NULL, NULL);
			CloseHandle (f);
		}
	}
	if (cr_file != INVALID_HANDLE_VALUE)
		FlushViewOfFile (cr, 0);
}

static DWORD WINAPI CR_CrashThread (void *unused)
{
	(void)unused;
	CR_WriteCrash (0);
	return 0;
}

static LONG CALLBACK CR_Vectored (EXCEPTION_POINTERS *ep)
{
	DWORD	code = ep->ExceptionRecord->ExceptionCode, self = GetCurrentThreadId ();
	HANDLE	t;
	const DWORD_PTR	*top, *start;
	int		ours;

	if ((code >> 30) != 3 || code == 0xE06D7363 || atomic_load (&cr_fired) || IsDebuggerPresent ())
		return EXCEPTION_CONTINUE_SEARCH;		// not an error (or a C++ exception, which its own code handles)
	if (cr_scanning == self)
		return EXCEPTION_CONTINUE_SEARCH;		// a read of the scan below faulted: its own __except handles it
	top = (const DWORD_PTR *)((NT_TIB *)NtCurrentTeb ())->StackBase;
	start = CR_ScanStart (CR_SP (ep->ContextRecord), top);

	cr_scanning = self;
	ours = CR_CodeName (code) && (CR_Involved (CR_IP (ep->ContextRecord), start, top)
		|| (cr_icd_base && CR_IP (ep->ContextRecord) - cr_icd_base < cr_icd_size));
	if (!ours)
	{
		// not a crash of the renderer or the driver: keep a note in case the host stops the game over it
		char	name[64];
		DWORD_PTR	base, eip = (DWORD_PTR)ep->ExceptionRecord->ExceptionAddress;

		if (++cr->exceptions <= CR_NOTED_EXCEPTIONS)
		{
			if (CR_ModuleOf (eip, &base, name, sizeof (name)))
				wsprintfA (cr->lastexc, "%08lX %s at %s+0x%08lX, thread %lu", code, CR_CodeName (code) ? CR_CodeName (code) : "",
					name, (DWORD)(eip - base), self);
			else
				wsprintfA (cr->lastexc, "%08lX %s at " CR_ADDR ", thread %lu", code, CR_CodeName (code) ? CR_CodeName (code) : "",
					CR_A (eip), self);
			cr->lastexcstack[0] = 0;
			if (code != EXCEPTION_STACK_OVERFLOW)
				CR_StackList (CR_IP (ep->ContextRecord), start, top, cr->lastexcstack, sizeof (cr->lastexcstack));
		}
		cr_scanning = 0;
		return EXCEPTION_CONTINUE_SEARCH;
	}
	cr_scanning = 0;
	if (atomic_exchange (&cr_fired, 1))
		return EXCEPTION_CONTINUE_SEARCH;

	cr_er = *ep->ExceptionRecord;
	cr_er.ExceptionRecord = NULL;
	cr_ctx = *ep->ContextRecord;
	cr_thread = self;
	cr_stacktop = top;
	cr_stackstart = start;
	// a helper thread has a whole stack of its own (a stack overflow leaves this one almost none); if it cannot start
	// or has not begun writing after 20 seconds (the loader lock held by this thread, say), write here; whichever
	// comes first writes, the other does nothing
	t = CreateThread (NULL, 256 * 1024, CR_CrashThread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
	if (!t || WaitForSingleObject (t, 20000) != WAIT_OBJECT_0)
	{
		if (t && atomic_load (&cr_writer))
			WaitForSingleObject (t, 60000);		// it is writing: let it finish
		else
			CR_WriteCrash (1);
	}
	if (t)
		CloseHandle (t);
	return EXCEPTION_CONTINUE_SEARCH;
}

/*
==============================================================================

THE SESSION FILE AND THE NEXT START

==============================================================================
*/

typedef BOOL (WINAPI *syminit_t) (HANDLE, const char *, BOOL);
typedef DWORD (WINAPI *symopt_t) (DWORD);
typedef DWORD64 (WINAPI *symload_t) (HANDLE, HANDLE, const char *, const char *, DWORD64, DWORD, void *, DWORD);
typedef BOOL (WINAPI *symfromaddr_t) (HANDLE, DWORD64, DWORD64 *, void *);
typedef BOOL (WINAPI *symline_t) (HANDLE, DWORD64, DWORD *, void *);
typedef BOOL (WINAPI *symcleanup_t) (HANDLE);

// names for the renderer addresses of a crash report written by this same build (needs ref_gl.pdb beside the DLL)
static void CR_Symbolise (const char *folder)
{
	syminit_t		sym_init;
	symopt_t		sym_opt;
	symload_t		sym_load;
	symfromaddr_t	sym_from;
	symline_t		sym_line;
	symcleanup_t	sym_clean;
	HANDLE			h = (HANDLE)(INT_PTR)0x4B505247;
	char			path[MAX_PATH], dir[MAX_PATH], *data, *p, *slash;
	FILE			*f;
	long			len;
	int				n = 0;
	DWORD			seen[64];

	if (!cr_dbghelp)
		return;
	sym_init = (syminit_t)GetProcAddress (cr_dbghelp, "SymInitialize");
	sym_opt = (symopt_t)GetProcAddress (cr_dbghelp, "SymSetOptions");
	sym_load = (symload_t)GetProcAddress (cr_dbghelp, "SymLoadModuleEx");
	sym_from = (symfromaddr_t)GetProcAddress (cr_dbghelp, "SymFromAddr");
	sym_line = (symline_t)GetProcAddress (cr_dbghelp, "SymGetLineFromAddr64");
	sym_clean = (symcleanup_t)GetProcAddress (cr_dbghelp, "SymCleanup");
	if (!sym_init || !sym_opt || !sym_load || !sym_from || !sym_line || !sym_clean)
		return;

	Com_sprintf (path, sizeof (path), "%s\\%s\\report.txt", cr_root, folder);
	f = fopen (path, "rb");
	if (!f)
		return;
	fseek (f, 0, SEEK_END);
	len = ftell (f);
	fseek (f, 0, SEEK_SET);
	data = (len > 0 && len < 16 * 1024 * 1024) ? (char *)malloc (len + 1) : NULL;
	if (!data)
	{
		fclose (f);
		return;
	}
	len = (long)fread (data, 1, len, f);
	data[len] = 0;
	fclose (f);

	// only a report of this exact build: another build's addresses mean other functions
	if (!strstr (data, CR_BuildString ()))
	{
		free (data);
		return;
	}

	Cpy (dir, cr_dllpath, sizeof (dir));
	slash = strrchr (dir, '\\');
	if (slash)
		*slash = 0;
	// without ref_gl.pdb dbghelp would fall back to the export names, which name the wrong functions
	Com_sprintf (path, sizeof (path), "%s\\ref_gl.pdb", dir);
	if (GetFileAttributesA (path) == INVALID_FILE_ATTRIBUTES)
	{
		free (data);
		return;
	}
	sym_opt (0x00000002 | 0x00000010 | 0x00000200);		// SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS
	if (!sym_init (h, dir, FALSE))
	{
		free (data);
		return;
	}
	if (sym_load (h, NULL, cr_dllpath, NULL, cr_base, cr_size, NULL, 0))
	{
		cr_textlen = 0;
		cr_text[0] = 0;
		CR_Text ("renderer addresses of report.txt with function and line (from ref_gl.pdb)\r\n\r\n");
		for (p = strstr (data, "ref_gl.dll+0x"); p; p = strstr (p + 1, "ref_gl.dll+0x"))
		{
			struct { DWORD size; DWORD typeindex; DWORD64 reserved[2]; DWORD index, symsize; DWORD64 modbase; DWORD flags;
				DWORD64 value, address; DWORD reg, scope, tag, namelen, maxnamelen; char name[256]; } sym;
			struct { DWORD size; void *key; DWORD line; char *file; DWORD64 address; } line;
			DWORD64	disp = 0;
			DWORD	off = strtoul (p + 13, NULL, 16), ldisp = 0;
			int		k;

			for (k = 0; k < n && seen[k] != off; k++)
				;
			if (k < n)
				continue;
			seen[n] = off;
			memset (&sym, 0, sizeof (sym));
			sym.size = 88;		// sizeof (SYMBOL_INFO)
			sym.maxnamelen = sizeof (sym.name);
			memset (&line, 0, sizeof (line));
			line.size = sizeof (line);
			if (!sym_from (h, cr_base + off, &disp, &sym))
				CR_Text ("ref_gl.dll+0x%08lX  ?\r\n", off);
			else if (sym_line (h, cr_base + off, &ldisp, &line))
			{
				// the file name only: the folders are those of the computer that built the DLL
				const char	*file = strrchr (line.file, '\\') ? strrchr (line.file, '\\') + 1 : line.file;

				CR_Text ("ref_gl.dll+0x%08lX  %s+0x%lX  %s:%lu\r\n", off, sym.name, (DWORD)disp, file, line.line);
			}
			else
				CR_Text ("ref_gl.dll+0x%08lX  %s+0x%lX\r\n", off, sym.name, (DWORD)disp);
			if (++n >= 64)
				break;
		}
		Com_sprintf (path, sizeof (path), "%s\\%s\\symbols.txt", cr_root, folder);
		if (n)
			CR_WriteFile (path, cr_text, cr_textlen);
	}
	sym_clean (h);
	free (data);
}

// a session file left by an earlier run: if it never shut down, report it
static void CR_Previous (const char *session_dir, const char *file)
{
	char		path[MAX_PATH], folder[64], dir[MAX_PATH];
	HANDLE		f;
	DWORD		got = 0;
	static crsession_t	old;

	Com_sprintf (path, sizeof (path), "%s\\%s", session_dir, file);
	f = CreateFileA (path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return;			// still in use: another copy of the game is running
	memset (&old, 0, sizeof (old));
	if (!ReadFile (f, &old, sizeof (old), &got, NULL))
		got = 0;
	CloseHandle (f);
	DeleteFileA (path);
	if (got != sizeof (old) || memcmp (old.magic, CR_MAGIC, 8) || old.state != CR_RUNNING)
		return;

	// the process may have died in the middle of a write: every text field ends inside its array
#define CR_END(field)	old.field[sizeof (old.field) - 1] = 0
	CR_END (build); CR_END (started); CR_END (host); CR_END (os); CR_END (gl_vendor); CR_END (gl_renderer);
	CR_END (gl_version); CR_END (stage); CR_END (command); CR_END (map); CR_END (asset); CR_END (error);
	CR_END (exitnote); CR_END (exitstack); CR_END (report); CR_END (lastexc); CR_END (lastexcstack);
#undef CR_END
	// the report folder name becomes part of a path: one name, nothing else
	if (strchr (old.report, '\\') || strchr (old.report, '/') || strstr (old.report, ".."))
		old.report[0] = 0;
	if (old.report[0])
	{
		// the crash report is there already; check primary root then fallback root
		Com_sprintf (path, sizeof (path), "%s\\%s\\report.txt", cr_root, old.report);
		if (GetFileAttributesA (path) == INVALID_FILE_ATTRIBUTES && cr_fallback_root[0])
		{
			char alt[MAX_PATH];
			Com_sprintf (alt, sizeof (alt), "%s\\%s\\report.txt", cr_fallback_root, old.report);
			if (GetFileAttributesA (alt) != INVALID_FILE_ATTRIBUTES)
			{
				Cpy (cr_root, cr_fallback_root, sizeof (cr_root));
				Cpy (path, alt, sizeof (path));
			}
		}
		CR_AppendFile (path, "outcome    the game ended without shutting the renderer down after this exception\r\n");
		ri.Con_Printf (PRINT_ALL, "^1The previous session crashed. A report was written to %s\\%s\n", cr_root, old.report);
		CR_Symbolise (old.report);
		return;
	}

	if (!CR_NewFolder ("exit", folder, dir))
		return;
	cr_textlen = 0;
	cr_text[0] = 0;
	CR_Text ("kp-refgl report: the previous session ended unexpectedly\r\n\r\n");
	CR_Text ("The game stopped without shutting the renderer down and the renderer saw no crash of its own. ");
	if (old.exitnote[0])
		CR_Text ("It exited normally from Windows' point of view (see \"exit\" below and the stack at exit).\r\n\r\n");
	else
		CR_Text ("The process was ended from outside (Task Manager, a debugger, a crash outside the renderer that the game "
			"caught, or a hang that was ended), so the renderer had no chance to record anything else.\r\n\r\n");
	CR_TextRecord (&old);
	Com_sprintf (path, sizeof (path), "%s\\report.txt", dir);
	CR_WriteFile (path, cr_text, cr_textlen);
	ri.Con_Printf (PRINT_ALL, "^1The previous session ended unexpectedly. A report was written to %s\\%s\n", cr_root, folder);
}

static const char cr_readme[] =
	"kp-refgl problem reports\r\n"
	"========================\r\n\r\n"
	"Each folder here is one problem: a crash, a fatal error, a session that ended unexpectedly, or a report made\r\n"
	"with the r_bugreport console command. To report a problem, zip the folder and attach it to your bug report, with what\r\n"
	"you were doing. Nothing is ever sent anywhere by the renderer.\r\n\r\n"
	"What the files hold\r\n"
	"  report.txt   the renderer version, Windows version, graphics card and driver strings, what the renderer was\r\n"
	"               doing (map, model or image being loaded, console command), the renderer's recent console lines,\r\n"
	"               and for a crash the error, the processor registers and the code addresses on the stack.\r\n"
	"  symbols.txt  the same addresses with function names, added when the game starts again.\r\n"
	"  crash.dmp    a minidump: the state of the game's threads and the memory of their stacks at the crash. It does\r\n"
	"               not hold your files or the whole memory of the game, and folder names (which can contain your user\r\n"
	"               name) are left out of its module list; a stack can still hold any text the game was handling.\r\n"
	"  screenshot.tga, cvars.txt, models.txt, images.txt  (r_bugreport only) the screen and the renderer's settings\r\n"
	"               and loaded content.\r\n\r\n"
	"session.dat is the record of the session that is running now; it is removed when the game closes normally.\r\n";

static void CR_EnsureDirTree (const char *path)
{
	char	tmp[MAX_PATH];
	char	*p;

	Cpy (tmp, path, sizeof (tmp));
	for (p = tmp; *p; p++)
	{
		if (*p == '/')
			*p = '\\';
	}
	for (p = tmp + 1; *p; p++)
	{
		if (*p == '\\')
		{
			if (p[-1] == ':' || p[-1] == '\\')
				continue;
			*p = 0;
			CreateDirectoryA (tmp, NULL);
			*p = '\\';
		}
	}
	CreateDirectoryA (tmp, NULL);
}

static int CR_TryRoot (const char *root)
{
	char	path[MAX_PATH];

	// report paths add up to about 50 characters to the folder and must fit MAX_PATH
	if (!root || !root[0] || lstrlenA (root) > CR_MAXROOT)
		return 0;
	CR_EnsureDirTree (root);
	// writing the README when materializing the reports folder also tests that the folder can be written to
	wsprintfA (path, "%s\\README.txt", root);
	if (!CR_WriteFile (path, cr_readme, sizeof (cr_readme) - 1))
		return 0;
	Cpy (cr_root, root, sizeof (cr_root));
	cr_root_ready = 1;
	return 1;
}

static int CR_EnsureRootReady (void)
{
	if (cr_root_ready && cr_root[0])
		return 1;
	if (cr_root[0] && CR_TryRoot (cr_root))
		return 1;
	if (cr_fallback_root[0] && lstrcmpiA (cr_fallback_root, cr_root) != 0 && CR_TryRoot (cr_fallback_root))
		return 1;
	return 0;
}

static void CR_ScanPreviousSessions (const char *dir)
{
	WIN32_FIND_DATAA	fd;
	HANDLE				find;
	char				path[MAX_PATH];

	if (!dir || !dir[0])
		return;
	Com_sprintf (path, sizeof (path), "%s\\session*.dat", dir);
	find = FindFirstFileA (path, &fd);
	if (find != INVALID_HANDLE_VALUE)
	{
		do
			CR_Previous (dir, fd.cFileName);
		while (FindNextFileA (find, &fd));
		FindClose (find);
	}
}

static int CR_OpenSession (void)
{
	void	*view;

	if (!cr_sessiondir[0])
		return 0;

	// earlier sessions first (check dedicated session dir, and any legacy session files if reports dir already exists)
	CR_ScanPreviousSessions (cr_sessiondir);
	if (cr_root[0] && lstrcmpiA (cr_root, cr_sessiondir) != 0 &&
		GetFileAttributesA (cr_root) != INVALID_FILE_ATTRIBUTES)
		CR_ScanPreviousSessions (cr_root);

	Com_sprintf (cr_sessionpath, sizeof (cr_sessionpath), "%s\\session.dat", cr_sessiondir);
	cr_file = CreateFileA (cr_sessionpath, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (cr_file == INVALID_HANDLE_VALUE)
	{
		// another copy of the game holds session.dat
		Com_sprintf (cr_sessionpath, sizeof (cr_sessionpath), "%s\\session-%lu.dat", cr_sessiondir, GetCurrentProcessId ());
		cr_file = CreateFileA (cr_sessionpath, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	}
	if (cr_file == INVALID_HANDLE_VALUE)
		return 0;
	cr_mapping = CreateFileMappingA (cr_file, NULL, PAGE_READWRITE, 0, sizeof (crsession_t), NULL);
	view = cr_mapping ? MapViewOfFile (cr_mapping, FILE_MAP_WRITE, 0, 0, sizeof (crsession_t)) : NULL;
	if (!view)
	{
		if (cr_mapping)
			CloseHandle (cr_mapping);
		CloseHandle (cr_file);
		DeleteFileA (cr_sessionpath);
		cr_mapping = NULL;
		cr_file = INVALID_HANDLE_VALUE;
		return 0;
	}
	memcpy (view, &cr_local, sizeof (crsession_t));
	cr = (crsession_t *)view;
	return 1;
}

/*
==============================================================================

IMPORT AND EXPORT WRAPPERS

==============================================================================
*/

static void		(*cr_con_printf) (int print_level, char *str, ...);
static void		(*cr_con_printf_area) (int area, int print_level, char *str, ...);
static void		(*cr_sys_error) (int err_level, char *str, ...);
static cvar_t	*(*cr_cvar_get) (char *name, char *value, int flags);
static void		(*cr_cmd_add) (char *name, void (*cmd) (void));
static void		(*cr_cmd_remove) (char *name);

static void CR_ConPrintf (int print_level, char *fmt, ...)
{
	char	text[4096];
	va_list	args;

	va_start (args, fmt);
	_vsnprintf (text, sizeof (text) - 1, fmt, args);
	text[sizeof (text) - 1] = 0;
	va_end (args);
	CR_RingAdd (text);
	cr_con_printf (print_level, "%s", text);
}

static void CR_ConPrintfArea (int area, int print_level, char *fmt, ...)
{
	char	text[4096];
	va_list	args;

	va_start (args, fmt);
	_vsnprintf (text, sizeof (text) - 1, fmt, args);
	text[sizeof (text) - 1] = 0;
	va_end (args);
	CR_RingAdd (text);
	cr_con_printf_area (area, print_level, "%s", text);
}

static void CR_SysError (int err_level, char *fmt, ...)
{
	char	text[1024];
	va_list	args;

	va_start (args, fmt);
	_vsnprintf (text, sizeof (text) - 1, fmt, args);
	text[sizeof (text) - 1] = 0;
	va_end (args);
	Cpy (cr->error, text, sizeof (cr->error));
	CR_RingAdd ("error: ");
	CR_RingAdd (text);
	CR_RingAdd ("\n");

	// a fatal error ends the game (the host shuts the renderer down first, so the session itself looks clean): report it now
	if (err_level == ERR_FATAL && cr_started && cr_root[0])
	{
		char	folder[64], dir[MAX_PATH], path[MAX_PATH];
		DWORD_PTR	here = 0;		// its address: where this thread's stack is now

		if (CR_NewFolder ("error", folder, dir))
		{
			cr_textlen = 0;
			cr_text[0] = 0;
			CR_Text ("kp-refgl report: a fatal error ended the game\r\n\r\n");
			CR_Text ("error      %s\r\n", text);
			CR_Text ("\r\nstack at the error (code addresses, newest first; * = renderer):\r\n");
			CR_StackList (0, &here, (const DWORD_PTR *)((NT_TIB *)NtCurrentTeb ())->StackBase, cr_stack, sizeof (cr_stack));
			CR_TextRaw (cr_stack, lstrlenA (cr_stack));
			CR_Text ("\r\n");
			CR_TextRecord (cr);
			Com_sprintf (path, sizeof (path), "%s\\report.txt", dir);
			CR_WriteFile (path, cr_text, cr_textlen);
		}
	}
	cr_sys_error (err_level, "%s", text);
}

// every cvar the renderer uses, for r_bugreport
#define CR_MAXCVARS		640
static cvar_t	*cr_cvars[CR_MAXCVARS];
static int		cr_numcvars;

static cvar_t *CR_CvarGet (char *name, char *value, int flags)
{
	cvar_t	*v = cr_cvar_get (name, value, flags);
	int		i;

	if (!v)
		return v;
	for (i = 0; i < cr_numcvars; i++)
		if (cr_cvars[i] == v)
			return v;
	if (cr_numcvars < CR_MAXCVARS)
		cr_cvars[cr_numcvars++] = v;
	return v;
}

// console commands run through a stub that records which one is running
#define CR_MAXCMDS		48
static struct { char name[40]; void (*fn) (void); } cr_cmds[CR_MAXCMDS];

static void CR_RunCommand (int index)
{
	char	prev[48];
	void	(*fn) (void) = cr_cmds[index].fn;

	Cpy (prev, CR_Stage ("console command"), sizeof (prev));
	Cpy (cr->command, cr_cmds[index].name, sizeof (cr->command));
	if (fn)
		fn ();
	CR_Stage (prev);
}

// stub names are two digits, group and member (00..07, 10..17, ..., 50..57); the slot is group * 8 + member
#define CR_STUB(n)		static void CR_Cmd##n (void) { CR_RunCommand ((n) / 10 * 8 + (n) % 10); }
#define CR_STUB8(n)		CR_STUB(n##0) CR_STUB(n##1) CR_STUB(n##2) CR_STUB(n##3) CR_STUB(n##4) CR_STUB(n##5) CR_STUB(n##6) CR_STUB(n##7)
CR_STUB8(0) CR_STUB8(1) CR_STUB8(2) CR_STUB8(3) CR_STUB8(4) CR_STUB8(5)
#define CR_LIST8(n)		CR_Cmd##n##0, CR_Cmd##n##1, CR_Cmd##n##2, CR_Cmd##n##3, CR_Cmd##n##4, CR_Cmd##n##5, CR_Cmd##n##6, CR_Cmd##n##7
static void (*const cr_stubs[CR_MAXCMDS]) (void) = { CR_LIST8(0), CR_LIST8(1), CR_LIST8(2), CR_LIST8(3), CR_LIST8(4), CR_LIST8(5) };

// each stub must run its own slot
static int	cr_probe;

static void CR_Probe (void)
{
	cr_probe = 1;
}

static void CR_CheckStubs (void)
{
	int		i;

	for (i = 0; i < CR_MAXCMDS; i++)
	{
		cr_probe = 0;
		cr_cmds[i].fn = CR_Probe;
		cr_stubs[i] ();
		cr_cmds[i].fn = NULL;
		if (!cr_probe)
			cr_con_printf (PRINT_ALL, "ref_gl: command stub %d does not reach its slot\n", i);
	}
	cr->stage[0] = cr->command[0] = 0;
}

static void CR_CmdAdd (char *name, void (*cmd) (void))
{
	int		i, free_slot = -1;

	for (i = 0; i < CR_MAXCMDS; i++)
	{
		if (!cr_cmds[i].fn && free_slot < 0)
			free_slot = i;
		if (cr_cmds[i].fn && !Q_stricmp (cr_cmds[i].name, name))
		{
			free_slot = i;
			break;
		}
	}
	if (free_slot < 0 || strlen (name) >= sizeof (cr_cmds[0].name))
	{
		cr_cmd_add (name, cmd);
		return;
	}
	Cpy (cr_cmds[free_slot].name, name, sizeof (cr_cmds[0].name));
	cr_cmds[free_slot].fn = cmd;
	cr_cmd_add (name, cr_stubs[free_slot]);
}

static void CR_CmdRemove (char *name)
{
	int		i;

	for (i = 0; i < CR_MAXCMDS; i++)
		if (cr_cmds[i].fn && !Q_stricmp (cr_cmds[i].name, name))
			cr_cmds[i].fn = NULL;
	cr_cmd_remove (name);
}

void CR_HookImports (void)
{
	cr_con_printf = ri.Con_Printf;
	ri.Con_Printf = CR_ConPrintf;
	if (ri.Con_PrintfArea)
	{
		cr_con_printf_area = ri.Con_PrintfArea;
		ri.Con_PrintfArea = CR_ConPrintfArea;
	}
	cr_sys_error = ri.Sys_Error;
	ri.Sys_Error = CR_SysError;
	cr_cvar_get = ri.Cvar_Get;
	ri.Cvar_Get = CR_CvarGet;
	cr_cmd_add = ri.Cmd_AddCommand;
	ri.Cmd_AddCommand = CR_CmdAdd;
	cr_cmd_remove = ri.Cmd_RemoveCommand;
	ri.Cmd_RemoveCommand = CR_CmdRemove;
	cr_numcvars = 0;
	memset (cr_cmds, 0, sizeof (cr_cmds));
	CR_CheckStubs ();
	Cpy (cr->host, ref_retail_host ? "retail engine (GetRefAPI)" : "extended engine (GetRefAPIEx)", sizeof (cr->host));
}

static refexport_t	cr_re;
static int			cr_bugshot;			// r_bugreport: the folder waits for the next frame's picture
static char			cr_bugfolder[MAX_PATH];

static qboolean W_Init (void *hinstance, void *wndproc)
{
	qboolean	ok;

	CR_Stage ("start-up");
	ok = cr_re.Init (hinstance, wndproc);
	CR_Stage (ok == true ? "menu or console" : "start-up failed");		// R_Init returns true or -1
	return ok;
}

static void W_Shutdown (void)
{
	CR_Stage ("shutdown");
	cr_re.Shutdown ();
}

static void W_BeginRegistration (char *map)
{
	CR_Stage ("loading the map");
	Cpy (cr->map, map, sizeof (cr->map));
	cr_re.BeginRegistration (map);
	CR_Stage ("loading models and images");
}

static struct model_s *W_RegisterModel (char *name)
{
	const char		*prev = CR_Stage ("loading a model");
	char			keep[48];
	struct model_s	*m;

	Cpy (keep, prev, sizeof (keep));
	CR_Asset (name);
	m = cr_re.RegisterModel (name);
	CR_Stage (keep);
	return m;
}

static struct image_s *W_RegisterSkin (char *name)
{
	CR_Asset (name);
	return cr_re.RegisterSkin (name);
}

static struct image_s *W_RegisterPic (char *name)
{
	CR_Asset (name);
	return cr_re.RegisterPic (name);
}

static void W_EndRegistration (void)
{
	CR_Stage ("ending registration");
	cr_re.EndRegistration ();
	CR_Stage ("in game");
}

static void W_RenderFrame (refdef_t *fd)
{
	char	keep[48];

	Cpy (keep, CR_Stage ((fd->rdflags & RDF_NOWORLDMODEL) ? "drawing a model view" : "drawing the world"), sizeof (keep));
	cr_re.RenderFrame (fd);
	CR_Stage (keep);
}

static void W_BeginFrame (float camera_separation)
{
	cr->frames++;
	cr_re.BeginFrame (camera_separation);
}

static void CR_BugShot (void);

static void W_EndFrame (void)
{
	if (cr_bugshot)
		CR_BugShot ();
	cr_re.EndFrame ();
}

void CR_WrapExports (refexport_t *re)
{
	cr_re = *re;
	re->Init = W_Init;
	re->Shutdown = W_Shutdown;
	re->BeginRegistration = W_BeginRegistration;
	re->RegisterModel = W_RegisterModel;
	re->RegisterSkin = W_RegisterSkin;
	re->RegisterPic = W_RegisterPic;
	re->EndRegistration = W_EndRegistration;
	re->RenderFrame = W_RenderFrame;
	re->BeginFrame = W_BeginFrame;
	re->EndFrame = W_EndFrame;
}

/*
==============================================================================

r_bugreport AND r_crashtest

==============================================================================
*/

static void CR_BugReport_f (void)
{
	char		folder[64], dir[MAX_PATH], path[MAX_PATH];
	FILE		*f;
	int			i;

	if (!cr_root[0] || !CR_NewFolder ("bug", folder, dir))
	{
		ri.Con_Printf (PRINT_ALL, "r_bugreport: cannot create a report folder\n");
		return;
	}

	cr_textlen = 0;
	cr_text[0] = 0;
	CR_Text ("kp-refgl problem report (r_bugreport)\r\n\r\n");
	if (ri.Cmd_Argc () > 1)
	{
		CR_Text ("note      ");
		for (i = 1; i < ri.Cmd_Argc (); i++)
			CR_Text (" %s", ri.Cmd_Argv (i));
		CR_Text ("\r\n");
	}
	CR_Text ("video      %d x %d\r\n", vid.width, vid.height);
	CR_TextRecord (cr);
	Com_sprintf (path, sizeof (path), "%s\\report.txt", dir);
	CR_WriteFile (path, cr_text, cr_textlen);

	Com_sprintf (path, sizeof (path), "%s\\cvars.txt", dir);
	if ((f = fopen (path, "w")) != NULL)
	{
		for (i = 0; i < cr_numcvars; i++)
			fprintf (f, "%s \"%s\"\n", cr_cvars[i]->name, cr_cvars[i]->string);
		fclose (f);
	}
	Com_sprintf (path, sizeof (path), "%s\\models.txt", dir);
	if ((f = fopen (path, "w")) != NULL)
	{
		model_t	*mod;

		for (i = 0; (mod = Mod_KnownModel (i)) != NULL; i++)
			if (mod->name[0])
				fprintf (f, "%s\n", mod->name);
		fclose (f);
	}
	Com_sprintf (path, sizeof (path), "%s\\images.txt", dir);
	if ((f = fopen (path, "w")) != NULL)
	{
		for (i = 0; i < numgltextures; i++)
			if (gltextures[i].name[0])
				fprintf (f, "%s %dx%d\n", gltextures[i].name, gltextures[i].width, gltextures[i].height);
		fclose (f);
	}

	Com_sprintf (cr_bugfolder, sizeof (cr_bugfolder), "%s", dir);
	cr_bugshot = 1;
	ri.Con_Printf (PRINT_ALL, "Problem report written to %s\\%s\n", cr_root, folder);
}

// the picture of the frame being finished, before it is shown (the console is in it when it is open)
static void CR_BugShot (void)
{
	char	path[MAX_PATH];
	byte	*rgb;

	cr_bugshot = 0;
	rgb = (byte *)malloc (vid.width * vid.height * 3);
	if (!rgb)
		return;
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadBuffer (GL_BACK);
	qglReadPixels (0, 0, vid.width, vid.height, GL_RGB, GL_UNSIGNED_BYTE, rgb);
	Com_sprintf (path, sizeof (path), "%s\\screenshot.tga", cr_bugfolder);
	GL_WriteImage (path, rgb, vid.width, vid.height, 1, GL_IMG_TGA, 0);
	free (rgb);
}

static int CR_Recurse (volatile int *depth)
{
	volatile char	pad[4096];

	pad[0] = (char)*depth;
	if (++(*depth) < 0)		// never: the stack runs out first
		return pad[0];
	return CR_Recurse (depth) + pad[0];
}

static void CR_CrashTest_f (void)
{
	const char	*what = ri.Cmd_Argc () > 1 ? ri.Cmd_Argv (1) : "";

	if (!strcmp (what, "null"))
		*(volatile int *)0 = 1;
	else if (!strcmp (what, "driver"))
		qglReadPixels (0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, (void *)16);		// an access violation inside the GL driver
	else if (!strcmp (what, "stack"))
	{
		volatile int	depth = 0;

		CR_Recurse (&depth);
	}
	else if (!strcmp (what, "exit"))
		ExitProcess (3);
	else if (!strcmp (what, "kill"))
		TerminateProcess (GetCurrentProcess (), 4);
	else if (!strcmp (what, "error"))
		ri.Sys_Error (ERR_FATAL, "r_crashtest: a fatal error on purpose");
	else
		ri.Con_Printf (PRINT_ALL, "usage: r_crashtest null|driver|stack|exit|kill|error\n"
			"  ends the game on purpose to check the problem reports (see kp-refgl-reports)\n");
}

/*
==============================================================================

START AND STOP

==============================================================================
*/

static void CR_LoadDbghelp (void)
{
	char	path[MAX_PATH];
	UINT	n = GetSystemDirectoryA (path, sizeof (path) - 16);

	if (cr_dbghelp || !n || n >= sizeof (path) - 16)
		return;
	lstrcatA (path, "\\dbghelp.dll");
	cr_dbghelp = LoadLibraryA (path);
	if (cr_dbghelp)
		cr_minidump = (minidump_fn_t)GetProcAddress (cr_dbghelp, "MiniDumpWriteDump");
}

void CR_Start (void)
{
	char	root[MAX_PATH], local[MAX_PATH], *gamedir, *p;
	DWORD	n;

	ri.Cmd_AddCommand ("r_bugreport", CR_BugReport_f);
	ri.Cmd_AddCommand ("r_crashtest", CR_CrashTest_f);

	Cpy (cr->build, CR_BuildString (), sizeof (cr->build));
	CR_OsVersion (cr->os);
	if (!cr->started[0])
		CR_Now (cr->started, 0);
	cr->pid = GetCurrentProcessId ();
	if (cr_started)
		return;

	cr_root[0] = 0;
	cr_fallback_root[0] = 0;
	cr_sessiondir[0] = 0;
	cr_root_ready = 0;

	// Compute primary reports path without creating directories or README.txt on clean startup.
	gamedir = ri.FS_Gamedir ();
	Com_sprintf (root, sizeof (root), "%s\\kp-refgl-reports", gamedir && gamedir[0] ? gamedir : ".");
	for (p = root; *p; p++)
		if (*p == '/')
			*p = '\\';
	if (strlen (root) <= CR_MAXROOT)
		Cpy (cr_root, root, sizeof (cr_root));

	// Compute fallback reports dir and live session marker dir under %LOCALAPPDATA% (or %TEMP%).
	n = GetEnvironmentVariableA ("LOCALAPPDATA", local, sizeof (local));
	if (n && n < sizeof (local) - 32)
	{
		Com_sprintf (root, sizeof (root), "%s\\kp-refgl\\reports", local);
		if (strlen (root) <= CR_MAXROOT)
			Cpy (cr_fallback_root, root, sizeof (cr_fallback_root));
		Com_sprintf (cr_sessiondir, sizeof (cr_sessiondir), "%s\\kp-refgl\\sessions", local);
		CR_EnsureDirTree (cr_sessiondir);
	}
	else
	{
		n = GetTempPathA (sizeof (local), local);
		if (n && n < sizeof (local) - 32)
		{
			while (n > 0 && (local[n - 1] == '\\' || local[n - 1] == '/'))
				local[--n] = 0;
			Com_sprintf (root, sizeof (root), "%s\\kp-refgl-reports", local);
			if (strlen (root) <= CR_MAXROOT)
				Cpy (cr_fallback_root, root, sizeof (cr_fallback_root));
			Com_sprintf (cr_sessiondir, sizeof (cr_sessiondir), "%s\\kp-refgl-sessions", local);
			CR_EnsureDirTree (cr_sessiondir);
		}
	}

	if (!cr_root[0] && cr_fallback_root[0])
		Cpy (cr_root, cr_fallback_root, sizeof (cr_root));
	if (!cr_root[0])
		return;

	CR_LoadDbghelp ();
	CR_OpenSession ();
	memcpy (cr->magic, CR_MAGIC, 8);
	cr->state = CR_RUNNING;
	cr->report[0] = 0;
	cr->exitnote[0] = 0;
	cr->exitstack[0] = 0;
	atomic_store (&cr_fired, 0);
	atomic_store (&cr_writer, 0);
	cr_veh = AddVectoredExceptionHandler (1, CR_Vectored);
	cr_started = 1;
}

static void CR_RemoveHandler (void)
{
	if (cr_veh)
		RemoveVectoredExceptionHandler (cr_veh);
	cr_veh = NULL;
}

void CR_Stop (void)
{
	CR_RemoveHandler ();
	ri.Cmd_RemoveCommand ("r_bugreport");
	ri.Cmd_RemoveCommand ("r_crashtest");
	if (!cr_started)
		return;
	cr_started = 0;

	if (cr->report[0])
	{
		char	path[MAX_PATH];

		// the host handled the exception and carried on
		Com_sprintf (path, sizeof (path), "%s\\%s\\report.txt", cr_root, cr->report);
		CR_AppendFile (path, "outcome    the game carried on after this exception and later shut the renderer down normally\r\n");
	}
	else if (cr->lastexc[0])
	{
		char	folder[64], dir[MAX_PATH], path[MAX_PATH];

		// a serious exception that was not the renderer's own crash, then a shutdown: the host may have stopped the game
		// over it (or carried on and quit later)
		if (CR_NewFolder ("exception", folder, dir))
		{
			cr_textlen = 0;
			cr_text[0] = 0;
			CR_Text ("kp-refgl report: the game shut down after an exception the renderer did not count as its own crash\r\n\r\n");
			CR_TextRecord (cr);
			Com_sprintf (path, sizeof (path), "%s\\report.txt", dir);
			CR_WriteFile (path, cr_text, cr_textlen);
		}
	}
	cr->state = CR_CLEAN;
	if (cr != &cr_local)
	{
		memcpy (&cr_local, cr, sizeof (crsession_t));
		UnmapViewOfFile (cr);
		cr = &cr_local;
		CloseHandle (cr_mapping);
		CloseHandle (cr_file);
		cr_mapping = NULL;
		cr_file = INVALID_HANDLE_VALUE;
		DeleteFileA (cr_sessionpath);
	}
	// the handler is gone: dbghelp is loaded again by the next start
	if (cr_dbghelp)
	{
		cr_minidump = NULL;
		FreeLibrary (cr_dbghelp);
		cr_dbghelp = NULL;
	}
}

// DllMain: process exit or unload without R_Shutdown
static void CR_Detach (int process_exit)
{
	CR_RemoveHandler ();
	if (!cr_started || cr->state != CR_RUNNING)
		return;
	if (process_exit)
	{
		NT_TIB	*tib = (NT_TIB *)NtCurrentTeb ();
		DWORD_PTR	here = 0;		// its address: where this thread's stack is now

		// this thread is the one that called ExitProcess: its stack shows who did
		Cpy (cr->exitnote, "the process called ExitProcess without shutting the renderer down", sizeof (cr->exitnote));
		CR_StackList (0, &here, (const DWORD_PTR *)tib->StackBase, cr->exitstack, sizeof (cr->exitstack));
	}
	else
		Cpy (cr->exitnote, "the renderer was unloaded without being shut down", sizeof (cr->exitnote));
	FlushViewOfFile (cr, 0);
}

BOOL WINAPI DllMain (HINSTANCE inst, DWORD reason, LPVOID reserved)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		const BYTE				*b = (const BYTE *)inst;
		const IMAGE_NT_HEADERS	*nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
		char					exe[MAX_PATH], *slash;

		cr_module = inst;
		cr_base = (DWORD_PTR)b;
		cr_size = nt->OptionalHeader.SizeOfImage;
		GetModuleFileNameA (inst, cr_dllpath, sizeof (cr_dllpath));
		GetModuleFileNameA (NULL, exe, sizeof (exe));
		slash = strrchr (exe, '\\');
		Cpy (cr_exename, slash ? slash + 1 : exe, sizeof (cr_exename));
	}
	else if (reason == DLL_PROCESS_DETACH)
		CR_Detach (reserved != NULL);
	return TRUE;
}

#else	// !_WIN32

// No problem reports outside Windows yet: no session record, crash handler or report commands. The entry points keep
// the build line and otherwise do nothing.

#if defined __clang__
#define CR_COMPILER		"Clang " __clang_version__
#elif defined __GNUC__
#define CR_COMPILER		"GCC " __VERSION__
#else
#define CR_COMPILER		"unknown compiler"
#endif

const char *CR_BuildString (void)
{
	return REF_PRODUCT_NAME " " REF_VERSION_STRING " (" REF_BUILD_REVISION ", " CR_COMPILER ")";
}

void CR_HookImports (void)
{
}

void CR_WrapExports (refexport_t *re)
{
}

void CR_Start (void)
{
}

void CR_Stop (void)
{
}

void CR_SetGLStrings (const char *vendor, const char *renderer, const char *version)
{
}

void CR_Asset (const char *name)
{
}

#endif	// !_WIN32
