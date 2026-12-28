/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// sys_win.h

#include "../qcommon/qcommon.h"
#include "../qcommon/kp_features.h"
#include "../game/game.h"
#include "winquake.h"
#include "resource.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif
#include <bcrypt.h>
#include <intrin.h>
#include <errno.h>
#include <float.h>
#include <fcntl.h>
#include <stdio.h>
#include <direct.h>
#include <io.h>
#include <conio.h>
#include <tlhelp32.h>
#include <stdatomic.h>
#include "../win32/conproc.h"
#include "../client/cl_sys.h"
#include "../client/vid.h"

#define MINIMUM_WIN_MEMORY	0x0a00000
#define MAXIMUM_WIN_MEMORY	0x1000000

//#define DEMO

qboolean s_win95;

int			starttime;
qboolean	ActiveApp;
qboolean	Minimized;

static HANDLE		hinput, houtput;
static atomic_int	console_quit;		// the console control handler's thread asks the main thread to quit (Sys_ConsoleInput)
static atomic_int	console_closing;	// that thread is waiting for the process to exit

unsigned	sys_msg_time;
unsigned	sys_frame_time;


static HANDLE		qwclsemaphore;

int			argc;
char		**argv;


/*
===============================================================================

SYSTEM IO

===============================================================================
*/


static qboolean s_timer_1ms_active = false;

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static HANDLE	s_pace_timer = NULL;
static qboolean	s_pace_timer_inited = false;
static qboolean	s_pace_timer_highres = false;

static void Sys_InitPaceTimer (void)
{
	typedef HANDLE (WINAPI *create_waitable_timer_exw_t) (
		LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
	HMODULE						k32;
	create_waitable_timer_exw_t	pCreateEx;

	if (s_pace_timer_inited)
		return;
	s_pace_timer_inited = true;

	k32 = GetModuleHandleA ("kernel32.dll");
	pCreateEx = k32 ? (create_waitable_timer_exw_t)GetProcAddress (k32, "CreateWaitableTimerExW") : NULL;
	if (pCreateEx)
	{
		s_pace_timer = pCreateEx (NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		if (s_pace_timer)
		{
			s_pace_timer_highres = true;
			return;
		}
	}

	s_pace_timer = CreateWaitableTimerW (NULL, FALSE, NULL);
	s_pace_timer_highres = false;
}

static void Sys_ShutdownPaceTimer (void)
{
	if (s_pace_timer)
	{
		CloseHandle (s_pace_timer);
		s_pace_timer = NULL;
	}
	s_pace_timer_inited = false;
	s_pace_timer_highres = false;
}

static void Sys_WaitTimerUs (double wait_us)
{
	LARGE_INTEGER	due;
	LONGLONG		ticks100ns;

	if (wait_us <= 0.0)
		return;
	if (!s_pace_timer)
	{
		Sleep (1);
		return;
	}
	if (wait_us > 16000.0)
		wait_us = 16000.0;
	ticks100ns = (LONGLONG)(wait_us * 10.0);
	if (ticks100ns < 500)
		ticks100ns = 500;
	due.QuadPart = -ticks100ns;
	if (SetWaitableTimer (s_pace_timer, &due, 0, NULL, NULL, FALSE))
		WaitForSingleObject (s_pace_timer, INFINITE);
	else
		Sleep (1);
}

static void Sys_SetTimerResolution (qboolean high_res)
{
	if (high_res && !s_timer_1ms_active)
	{
		if (timeBeginPeriod (1) == TIMERR_NOERROR)
			s_timer_1ms_active = true;
	}
	else if (!high_res && s_timer_1ms_active)
	{
		timeEndPeriod (1);
		s_timer_1ms_active = false;
	}
}

void Sys_Error (char *error, ...)
{
	va_list		argptr;
	char		text[1024];

	Sys_ShutdownPaceTimer ();
	Sys_SetTimerResolution (false);
	CL_Shutdown ();
	Qcommon_Shutdown ();

	va_start (argptr, error);
	vsnprintf (text, sizeof(text), error, argptr);
	text[sizeof(text) - 1] = 0;
	va_end (argptr);

	KPLOG (LA_CORE, LL_ERROR, "sys.error", "msg=%s", KPLog_Q (text));	// into the log file before the box
	KPLog_Shutdown ();

	MessageBox(NULL, text, "Error", 0 /* MB_OK */ );

	if (qwclsemaphore)
		CloseHandle (qwclsemaphore);

// shut down QHOST hooks if necessary
	DeinitConProc ();

	exit (1);
}

void Sys_Quit (void)
{
	Sys_ShutdownPaceTimer ();
	Sys_SetTimerResolution (false);

	Qcommon_Shutdown ();
	CloseHandle (qwclsemaphore);
	if (dedicated && dedicated->value && !atomic_load (&console_closing))
		FreeConsole ();

// shut down QHOST hooks if necessary
	DeinitConProc ();

	exit (0);
}


void WinError (void)
{
	LPVOID lpMsgBuf;

	FormatMessage( 
		FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM,
		NULL,
		GetLastError(),
		MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
		(LPTSTR) &lpMsgBuf,
		0,
		NULL 
	);

	// Display the string.
	MessageBox( NULL, lpMsgBuf, "GetLastError", MB_OK|MB_ICONINFORMATION );

	// Free the buffer.
	LocalFree( lpMsgBuf );
}

char cd_mci_err[256];		/* MCI error text of the CD check */

/* the copy protection's fatal error, message box "Tragic Error", then exit */
void Sys_TragicError (char *message)
{
	MessageBox( NULL, message, "Tragic Error", MB_OK|MB_ICONERROR );
	exit( 1 );
}

/* opens "<drive>:" as an MCI cdaudio device and accepts a disc of 75..99 minutes */
int Sys_CheckCDDrive (char drive)
{
	char			elem2[8];
	DWORD			seconds;
	DWORD			frames;
	MCI_STATUS_PARMS	mciStatus;
	MCI_OPEN_PARMS	mciOpenm;
	MCIERROR		dwReturn;
	MCIDEVICEID		wDeviceID3;
	DWORD			minutes;

	if ( cd_check_skip )
		return 1;

	elem2[0] = drive;
	elem2[1] = ':';
	elem2[2] = 0;
	mciOpenm.lpstrDeviceType = "cdaudio";
	mciOpenm.lpstrElementName = elem2;
	dwReturn = mciSendCommand( 0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_ELEMENT | MCI_OPEN_SHAREABLE, (DWORD_PTR)&mciOpenm );
	if ( dwReturn )
	{
		mciGetErrorString( dwReturn, cd_mci_err, 256 );
		Sys_TragicError( cd_mci_err );
	}
	wDeviceID3 = mciOpenm.wDeviceID;
	mciStatus.dwItem = MCI_STATUS_LENGTH;
	dwReturn = mciSendCommand( wDeviceID3, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&mciStatus );
	minutes = MCI_MSF_MINUTE( mciStatus.dwReturn );
	seconds = MCI_MSF_SECOND( mciStatus.dwReturn );
	frames = MCI_MSF_FRAME( mciStatus.dwReturn );
	mciSendCommand( wDeviceID3, MCI_CLOSE, 0, 0 );
	if ( minutes > 74 && minutes < 100 )
		return 1;
	return 0;
}

//================================================================


//================================================================


/* the original game's copy protection helpers: drive letter check, file check (file-local) */
int Sys_CheckCDDrive (char drive);	/* true when the skip flag is set, else MCI "cdaudio" disc length 75..99 minutes */
int Sys_CheckCDFile (LPCSTR path);	/* GetDriveTypeA(path) == DRIVE_CDROM */


static qboolean	sys_cd_present;
static int sys_sleep_time;	/* unused */
static int sys_game_last;	/* unused */

/*
================
Sys_ScanForCD

================
*/
char *Sys_ScanForCD (void)
{
	static qboolean	done;
	static char	cddir[MAX_OSPATH];
	char		drive[4];
	FILE		*f;
	char		test[MAX_QPATH];

	// no abort/retry/fail errors
	SetErrorMode (SEM_FAILCRITICALERRORS);

	drive[0] = 'c';
	drive[1] = ':';
	drive[2] = '\\';
	drive[3] = 0;

	done = true;

	// scan the drives
	for (drive[0] = 'c' ; drive[0] <= 'z' ; drive[0]++)
	{
		// where activision put the stuff...
		sprintf (cddir, "%s", drive);
		sprintf (test, "%skingpin\\data1.cab", drive);
		f = fopen(test, "r");
		if (f)
		{
			fclose (f);
			if (GetDriveType (drive) == DRIVE_CDROM)
				return cddir;
		}
	}

	cddir[0] = 0;
	
	return NULL;
}

/*
================
Sys_CopyProtect

================
*/
void	Sys_CopyProtect (void)
{
	char	*cddir;

#ifdef KP_NO_CDCHECK
	// no CD check (the build defines it)
	return;
#endif
	if (sys_cd_present)
		return;

	cddir = Sys_ScanForCD();
	if (!cddir)
		Com_Error (ERR_FATAL, "You must have the KINGPIN CD in the drive to play.");
	if (!Sys_CheckCDDrive (*cddir))
		Com_Error (ERR_FATAL, "You must have the KINGPIN CD in the drive to play.");
	if (!Sys_CheckCDFile (cddir))
		Com_Error (ERR_FATAL, "You must have the KINGPIN CD in the drive to play.");

	sys_cd_present = true;
}

int __cdecl Sys_CheckCDFile(LPCSTR lpRootPathName)
{
  return GetDriveTypeA(lpRootPathName) == 5;
}


//================================================================


/*
================
Sys_StopCompatThreads

Windows has a compatibility entry for the original game, chosen by the executable's name and the files beside it. One of
its fixes runs a thread inside AcGenral.dll that keeps Alt+Tab from the game, so Alt+Tab in fullscreen did nothing. As
the community patch does, the threads of this process that started in AcGenral.dll are ended. Called at startup and
again when the game window exists (the fix may start its thread late); each call is logged as a header event.
================
*/
void Sys_StopCompatThreads (const char *when)
{
	typedef LONG (WINAPI *ntqit_t) (HANDLE thread, int infoclass, void *info, ULONG size, ULONG *retsize);
	HMODULE			acgenral = GetModuleHandleA ("AcGenral.dll");
	ntqit_t			ntqit;
	HANDLE			snap;
	THREADENTRY32	te;
	DWORD			pid = GetCurrentProcessId ();
	int				threads = 0, found = 0, stopped = 0;

	if (!acgenral)
		return;		// no compatibility fixes in this process: nothing to do, nothing to log
	ntqit = (ntqit_t)GetProcAddress (GetModuleHandleA ("ntdll.dll"), "NtQueryInformationThread");
	snap = CreateToolhelp32Snapshot (TH32CS_SNAPTHREAD, 0);
	if (ntqit && snap != INVALID_HANDLE_VALUE)
	{
		te.dwSize = sizeof(te);
		if (Thread32First (snap, &te))
		{
			do
			{
				HANDLE		h;
				void		*start = NULL;
				HMODULE		owner = NULL;

				if (te.th32OwnerProcessID != pid || te.th32ThreadID == GetCurrentThreadId ())
					continue;
				threads++;
				h = OpenThread (THREAD_QUERY_INFORMATION | THREAD_TERMINATE, FALSE, te.th32ThreadID);
				if (!h)
					continue;
				// 9: ThreadQuerySetWin32StartAddress, the address the thread was started at
				if (ntqit (h, 9, &start, sizeof(start), NULL) >= 0 && start
					&& GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						(LPCSTR)start, &owner) && owner == acgenral)
				{
					found++;
					if (TerminateThread (h, 0))
						stopped++;
				}
				CloseHandle (h);
			} while (Thread32Next (snap, &te));
		}
	}
	if (snap != INVALID_HANDLE_VALUE)
		CloseHandle (snap);

	KPLog_Header ("compat.threads", "when=%s threads=%d found=%d stopped=%d shim_dlls=%s", when, threads, found, stopped,
		KPLog_ShimDlls ());
}

/*
================
Sys_FixRawInput

Another fix of that compatibility entry makes RegisterRawInputDevices fail, and SDL3 has no relative mouse mode without it.
The system call underneath works, so SDL3.dll's import of the function is pointed at it.
================
*/
static void Sys_FixRawInput (void)
{
	byte						*sdl = (byte *)GetModuleHandleA ("SDL3.dll");
	HMODULE						win32u = GetModuleHandleA ("win32u.dll");
	FARPROC						direct = win32u ? GetProcAddress (win32u, "NtUserRegisterRawInputDevices") : NULL;
	IMAGE_NT_HEADERS			*nt;
	IMAGE_IMPORT_DESCRIPTOR		*import;
	IMAGE_THUNK_DATA			*name, *func;
	DWORD						protect;
	int							fixed = 0;

	if (!GetModuleHandleA ("AcGenral.dll") || !sdl || !direct)
		return;

	nt = (IMAGE_NT_HEADERS *)(sdl + ((IMAGE_DOS_HEADER *)sdl)->e_lfanew);
	import = (IMAGE_IMPORT_DESCRIPTOR *)(sdl + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
	for ( ; import->Name ; import++)
	{
		name = (IMAGE_THUNK_DATA *)(sdl + import->OriginalFirstThunk);
		func = (IMAGE_THUNK_DATA *)(sdl + import->FirstThunk);
		for ( ; name->u1.AddressOfData ; name++, func++)
		{
			if (IMAGE_SNAP_BY_ORDINAL (name->u1.Ordinal)
				|| strcmp ((char *)((IMAGE_IMPORT_BY_NAME *)(sdl + name->u1.AddressOfData))->Name, "RegisterRawInputDevices"))
				continue;
			if (!VirtualProtect (&func->u1.Function, sizeof(func->u1.Function), PAGE_READWRITE, &protect))
				continue;
			func->u1.Function = (ULONG_PTR)direct;
			VirtualProtect (&func->u1.Function, sizeof(func->u1.Function), protect, &protect);
			fixed++;
		}
	}

	KPLog_Header ("compat.rawinput", "fixed=%d", fixed);
}

/*
================
Sys_ConsoleCtrlHandler

Ctrl+C, Ctrl+Break and closing the console window of a dedicated server run on a thread of their own. The
handler only asks the main thread to run "quit" (Sys_ConsoleInput), so the server shuts down in the usual order.
The system ends the process when the handler returns from a close, so it waits there for the main thread's exit
(the system ends the process anyway after a few seconds). Logoff and shutdown never come here: the system does
not send them to a process that has loaded user32.dll; Sys_SessionWndProc gets them instead.
================
*/
static BOOL WINAPI Sys_ConsoleCtrlHandler (DWORD ctrl_type)
{
	switch (ctrl_type)
	{
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
		atomic_store (&console_quit, 1);
		return TRUE;

	case CTRL_CLOSE_EVENT:
		atomic_store (&console_closing, 1);
		atomic_store (&console_quit, 1);
		Sleep (INFINITE);
		return TRUE;
	}

	return FALSE;
}

/*
================
Sys_SessionWndProc

The window procedure of the dedicated server's hidden window. The system tells a process with a window that the user
is logging off or Windows is shutting down by sending it WM_QUERYENDSESSION and then WM_ENDSESSION, and ends the
process as soon as the second returns. Agree to the first, and on the second quit in the usual order (clients are
told, the game library shuts down, the logs are closed). Sys_PumpSessionMessages runs this on the main thread, so
Com_Quit is called there, as the "quit" command is, and does not return.
================
*/
static LRESULT CALLBACK Sys_SessionWndProc (HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	switch (uMsg)
	{
	case WM_QUERYENDSESSION:
		return TRUE;

	case WM_ENDSESSION:
		if (wParam)
			Com_Quit ();
		return 0;
	}

	return DefWindowProc (hWnd, uMsg, wParam, lParam);
}

/*
================
Sys_CreateSessionWindow

A hidden top-level window for the dedicated server's main thread, which only receives the end of the session (see
Sys_SessionWndProc). A message-only window would not be sent WM_QUERYENDSESSION and WM_ENDSESSION.
================
*/
static void Sys_CreateSessionWindow (void)
{
	WNDCLASSA	wc;

	memset (&wc, 0, sizeof(wc));
	wc.lpfnWndProc = Sys_SessionWndProc;
	wc.hInstance = global_hInstance;
	wc.lpszClassName = "KingpinDedicatedSession";

	if (!RegisterClassA (&wc)
		|| !CreateWindowExA (0, wc.lpszClassName, "Kingpin dedicated server", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL,
							global_hInstance, NULL))
		Com_Printf ("Couldn't create the window that receives logoff and shutdown: the server will not quit in order then\n");
}

/*
================
Sys_PumpSessionMessages

The dedicated server's message pump, run every frame: it has no game window, and its only window is the one
Sys_CreateSessionWindow makes.
================
*/
static void Sys_PumpSessionMessages (void)
{
	MSG		msg;

	while (PeekMessage (&msg, NULL, 0, 0, PM_REMOVE))
		DispatchMessage (&msg);
}

/*
================
Sys_Init
================
*/
void Sys_Init (void)
{
	OSVERSIONINFOW	vinfo;

	Sys_StopCompatThreads ("startup");
	Sys_FixRawInput ();

#if 0
	// allocate a named semaphore on the client so the
	// front end can tell if it is alive

	// mutex will fail if semephore already exists
    qwclsemaphore = CreateMutex(
        NULL,         /* Security attributes */
        0,            /* owner       */
        "qwcl"); /* Semaphore name      */
	if (!qwclsemaphore)
		Sys_Error ("QWCL is already running on this system");
	CloseHandle (qwclsemaphore);

    qwclsemaphore = CreateSemaphore(
        NULL,         /* Security attributes */
        0,            /* Initial count       */
        1,            /* Maximum count       */
        "qwcl"); /* Semaphore name      */
#endif

	Sys_SetTimerResolution (true);

	if (!KPLog_OsVersion (&vinfo))
		Sys_Error ("Couldn't get OS info");

	if (vinfo.dwMajorVersion < 4)
		Sys_Error ("Kingpin requires windows version 4 or greater");
	if (vinfo.dwPlatformId == VER_PLATFORM_WIN32s)
		Sys_Error ("Kingpin doesn't run on Win32s");
	else if ( vinfo.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS )
		s_win95 = true;

	if (dedicated->value)
	{
		if (!AllocConsole ())
			Sys_Error ("Couldn't create dedicated server console");
		SetConsoleCtrlHandler (Sys_ConsoleCtrlHandler, TRUE);
		Sys_CreateSessionWindow ();
		hinput = GetStdHandle (STD_INPUT_HANDLE);
		houtput = GetStdHandle (STD_OUTPUT_HANDLE);
	
		// let QHOST hook in
		InitConProc (argc, argv);
	}
}


static char	console_text[256];
static int	console_textlen;

/*
================
Sys_ConsoleInput
================
*/
char *Sys_ConsoleInput (void)
{
	INPUT_RECORD	recs[1024];
	int		dummy;
	int		ch, numread, numevents;

	if (!dedicated || !dedicated->value)
		return NULL;

	if (atomic_exchange (&console_quit, 0))
		return "quit";

	for ( ;; )
	{
		if (!GetNumberOfConsoleInputEvents (hinput, &numevents))
			Sys_Error ("Error getting # of console events");

		if (numevents <= 0)
			break;

		if (!ReadConsoleInput(hinput, recs, 1, &numread))
			Sys_Error ("Error reading console input");

		if (numread != 1)
			Sys_Error ("Couldn't read console input");

		if (recs[0].EventType == KEY_EVENT)
		{
			if (!recs[0].Event.KeyEvent.bKeyDown)
			{
				ch = recs[0].Event.KeyEvent.uChar.AsciiChar;

				switch (ch)
				{
					case '\r':
						WriteFile(houtput, "\r\n", 2, &dummy, NULL);	

						if (console_textlen)
						{
							console_text[console_textlen] = 0;
							console_textlen = 0;
							return console_text;
						}
						break;

					case '\b':
						if (console_textlen)
						{
							console_textlen--;
							WriteFile(houtput, "\b \b", 3, &dummy, NULL);	
						}
						break;

					default:
						if (ch >= ' ')
						{
							if (console_textlen < sizeof(console_text)-2)
							{
								WriteFile(houtput, &ch, 1, &dummy, NULL);	
								console_text[console_textlen] = ch;
								console_textlen++;
							}
						}

						break;

				}
			}
		}
	}

	return NULL;
}


/*
================
Sys_ConsoleOutput

Print text to the dedicated console
================
*/
void Sys_ConsoleOutput (char *string)
{
	int		dummy;
	char	text[sizeof(console_text) + 3];		// \r, a space for each typed character, \r, the zero

	if (!dedicated || !dedicated->value)
		return;

	if (console_textlen)
	{
		text[0] = '\r';
		memset(&text[1], ' ', console_textlen);
		text[console_textlen+1] = '\r';
		text[console_textlen+2] = 0;
		WriteFile(houtput, text, console_textlen+2, &dummy, NULL);
	}

	WriteFile(houtput, string, strlen(string), &dummy, NULL);

	if (console_textlen)
		WriteFile(houtput, console_text, console_textlen, &dummy, NULL);
}


/*
========================================================================

GAME DLL

========================================================================
*/

static HINSTANCE	game_library;

/*
=================
Sys_UnloadGame
=================
*/
void Sys_UnloadGame (void)
{
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_detach_game ();
#endif
	if (!FreeLibrary (game_library))
		Com_Error (ERR_FATAL, "FreeLibrary failed for game library");
	game_library = NULL;
}

/*
=================
Sys_KPXGameDLLWanted

A non-Vanilla preset is active: the KPX core game layer (kp_extlimits_game) or any KPX server-option toggle is on. The Vanilla 1.21
preset has every one of those at its stock value, so it keeps loading the stock (or the mod's own) gamex86.dll untouched.
=================
*/
static qboolean Sys_KPXGameDLLWanted (void)
{
	int	i, count = KP_FeatureCount ();

	if (Cvar_VariableValue ("kp_extlimits_game") != 0.0f)
		return true;
	for (i = 0; i < count; i++)
	{
		const kp_feature_t	*f = KP_FeatureGet (i);
		cvar_t				*v;

		if (!f || f->sync != KP_SYNC_SERVER_OPT)
			continue;
		if (f->kind != KP_FEAT_BOOL && f->kind != KP_FEAT_FLOAT)
			continue;
		v = Cvar_FindVar ((char *)f->cvar);
		if (!v || !v->string[0])
			continue;
		if (f->kind == KP_FEAT_FLOAT)
		{
			const char *off_s = (f->val_off && f->val_off[0]) ? f->val_off : "0";
			if (fabs (atof (v->string) - atof (off_s)) > 1e-4)
				return true;
		}
		else if (Q_stricmp (v->string, (char *)f->val_off))
		{
			return true;
		}
	}
	return false;
}

/*
=================
Sys_LoadModKPXGameDLL

Non-Vanilla presets in a mod folder: <moddir>\gamex86_kpx.dll (the mod's KPX build) before <moddir>\gamex86.dll. A missing or
unloadable side-by-side DLL falls back cleanly to the normal search.
=================
*/
static HINSTANCE Sys_LoadModKPXGameDLL (char *name, int namesize)
{
	const char	*g = Cvar_VariableString ("game");
	const char	*dirs[2];
	int			i;
	HINSTANCE	lib;

	if (!g || !g[0] || !Q_stricmp ((char *)g, BASEDIRNAME) || !Sys_KPXGameDLLWanted ())
		return NULL;
	dirs[0] = FS_Gamedir ();
	dirs[1] = FS_ReadGamedir ();
	for (i = 0; i < 2; i++)
	{
		const char *gdir = dirs[i];
		if (!gdir || !gdir[0])
			continue;
		if (i == 1 && dirs[0] && !Q_stricmp ((char *)dirs[0], (char *)gdir))
			continue;
		if (strlen (gdir) + strlen ("/gamex86_kpx.dll") + 1 >= (size_t)namesize)
			continue;
		Com_sprintf (name, namesize, "%s/gamex86_kpx.dll", gdir);
		if (GetFileAttributesA (name) == INVALID_FILE_ATTRIBUTES)
			continue;
		lib = LoadLibrary (name);
		if (lib)
		{
			Com_DPrintf ("LoadLibrary (%s)\n", name);
			return lib;
		}
		Com_Printf ("WARNING: could not load %s (error %lu); using the mod's gamex86.dll\n", name, (unsigned long)GetLastError ());
		return NULL;
	}
	return NULL;
}

/*
=================
Sys_GetGameAPI

Loads the game dll
=================
*/
static HINSTANCE Sys_LoadGameDLL (void)
{
	char	name[MAX_OSPATH];
	char	*path;
	char	cwd[MAX_OSPATH];
#if defined _M_IX86
	const char *gamename = "gamex86.dll";

#ifdef NDEBUG
	const char *debugdir = "release";
#else
	const char *debugdir = "debug";
#endif

#elif defined _M_X64
	const char *gamename = "gamex86_64.dll";	// as the 64-bit Linux game library is named (gamex86_64.so)

#ifdef NDEBUG
	const char *debugdir = "release";
#else
	const char *debugdir = "debug";
#endif

#elif defined _M_ALPHA
	const char *gamename = "gameaxp.dll";

#ifdef NDEBUG
	const char *debugdir = "releaseaxp";
#else
	const char *debugdir = "debugaxp";
#endif

#endif

	if (game_library)
		Com_Error (ERR_FATAL, "Sys_GetGameAPI without Sys_UnloadingGame");

#ifdef KP_OPTIONAL_RAGDOLL
	{
		qboolean is_mp = (Cvar_VariableValue ("dedicated") != 0.0f ||
			Cvar_VariableValue ("deathmatch") != 0.0f ||
			Cvar_VariableValue ("coop") != 0.0f);
		qboolean want_kpx_main = (Cvar_VariableValue ("kp_extlimits_game") != 0.0f ||
			Cvar_VariableValue ("g_weapon_cancel") != 0.0f ||
			(is_mp && (Cvar_VariableValue ("dm_lightramp") != 0.0f ||
				Cvar_VariableValue ("dm_cast_bum") != 0.0f ||
				Cvar_VariableValue ("dm_cast") != 0.0f ||
				Cvar_VariableValue ("dm_jumppad_lock") != 0.0f ||
				Cvar_VariableValue ("dm_props") != 0.0f ||
				Cvar_VariableValue ("dm_modern_entities") != 0.0f)) ||
			Sys_KPXGameDLLWanted ());
		qboolean want_sp_ragdoll = (rd_joy_plugin_loaded () &&
			Cvar_VariableValue ("cl_ragdoll") != 0.0f &&
			!is_mp);
		if (want_kpx_main || want_sp_ragdoll)
		{
			char *g = Cvar_VariableString ("game");
			if (!g || !g[0] || !Q_stricmp (g, BASEDIRNAME))
		{
			const char *rgname = "gamex86_kpx.dll";
			char exedir[MAX_OSPATH];
			DWORD len = GetModuleFileNameA (NULL, exedir, sizeof(exedir));
			game_library = NULL;
			if (len > 0 && len < sizeof(exedir))
			{
				char *slash = strrchr (exedir, '\\');
				char *fslash = strrchr (exedir, '/');
				if (fslash && (!slash || fslash > slash))
					slash = fslash;
				if (slash)
					*slash = 0;
				if (strlen (exedir) + strlen (rgname) + 2 < sizeof(name))
				{
					Com_sprintf (name, sizeof(name), "%s/%s", exedir, rgname);
					game_library = LoadLibrary (name);
				}
			}
			if (!game_library)
			{
				const char *bdir = FS_Basedir ();
				if (bdir && bdir[0] && strlen (bdir) + strlen (rgname) + 2 < sizeof(name))
				{
					Com_sprintf (name, sizeof(name), "%s/%s", bdir, rgname);
					game_library = LoadLibrary (name);
				}
			}
			if (game_library)
			{
				Com_DPrintf ("LoadLibrary (%s)\n", name);
				return game_library;
			}
		}
		}
	}
#endif

	// a mod folder's KPX build (non-Vanilla presets only)
	game_library = Sys_LoadModKPXGameDLL (name, sizeof(name));
	if (game_library)
		return game_library;

	// check the current debug directory first for development purposes
	// (_getcwd fails when the folder name does not fit: cwd was then left uninitialised, a stack garbage path, a likely cause of the dedicated-server crash from a deep folder). The two development lookups are skipped then; the search paths below do not use it.)
	if (!_getcwd (cwd, sizeof(cwd)))
		cwd[0] = 0;
	name[0] = 0;
	game_library = NULL;
	if (cwd[0] && strlen (cwd) + strlen (debugdir) + strlen (gamename) + 3 < sizeof(name))
	{
		Com_sprintf (name, sizeof(name), "%s/%s/%s", cwd, debugdir, gamename);
		game_library = LoadLibrary ( name );
	}
	if (game_library)
	{
		Com_DPrintf ("LoadLibrary (%s)\n", name);
	}
	else
	{
		// check the current directory for other development purposes
		if (cwd[0] && strlen (cwd) + strlen (gamename) + 2 < sizeof(name))
		{
			Com_sprintf (name, sizeof(name), "%s/%s", cwd, gamename);
			game_library = LoadLibrary ( name );
		}
		if (game_library)
		{
			Com_DPrintf ("LoadLibrary (%s)\n", name);
		}
		else
		{
			// now run through the search paths
			path = NULL;
			while (1)
			{
				path = FS_NextPath (path);
				if (!path)
					return NULL;		// couldn't find one anywhere
				if (strlen (path) + strlen (gamename) + 2 >= sizeof(name))
					Sys_Error ("game directory path is too long to load %s from: \"%s\" (the limit is %i characters)", gamename, path, (int)sizeof(name) - (int)strlen (gamename) - 2);
				Com_sprintf (name, sizeof(name), "%s/%s", path, gamename);
				game_library = LoadLibrary (name);
				if (game_library)
				{
					Com_DPrintf ("LoadLibrary (%s)\n",name);
					break;
				}
			}
		}
	}

	return game_library;
}

game_export_t *Sys_GetGameAPI (game_import_t *parms)
{
	game_export_t	*(*GetGameAPI) (game_import_t *);

	if (!Sys_LoadGameDLL ())
		return NULL;

	GetGameAPI = (game_export_t *(*)(game_import_t *))GetProcAddress (game_library, "GetGameAPI");
	if (!GetGameAPI)
	{
		Sys_UnloadGame ();		
		return NULL;
	}

#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_attach_game (game_library);
#endif
	return GetGameAPI (parms);
}

void *Sys_GetGameAPIEx (void *parms, qboolean *found_ex)
{
	void	*(*GetGameAPIEx) (void *);

	if (found_ex)
		*found_ex = false;

	if (!Sys_LoadGameDLL ())
		return NULL;

	GetGameAPIEx = (void *)GetProcAddress (game_library, "GetGameAPIEx");
	if (!GetGameAPIEx)
	{
		Sys_UnloadGame ();
		return NULL;
	}

	if (found_ex)
		*found_ex = true;
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_attach_game (game_library);
#endif
	return GetGameAPIEx (parms);
}

//=======================================================================


/*
==================
ParseCommandLine

==================
*/
void ParseCommandLine (LPSTR lpCmdLine)
{
	// room for the program's name, a NULL and the most arguments the line can hold: (length + 1) / 2, each a character
	// and a separator but the last
	argv = malloc (((strlen (lpCmdLine) + 1) / 2 + 2) * sizeof(*argv));
	if (!argv)
		Sys_Error ("no memory for the command line");
	argc = 1;
	argv[0] = "exe";

	while (*lpCmdLine)
	{
		while (*lpCmdLine && (((unsigned char)*lpCmdLine <= 32) || ((unsigned char)*lpCmdLine > 126)))
			lpCmdLine++;

		if (*lpCmdLine)
		{
			qboolean in_quotes = false;
			argv[argc] = lpCmdLine;
			argc++;

			while (*lpCmdLine)
			{
				if (*lpCmdLine == '"')
				{
					in_quotes = !in_quotes;
					lpCmdLine++;
					continue;
				}
				if (!in_quotes && (((unsigned char)*lpCmdLine <= 32) || ((unsigned char)*lpCmdLine > 126)))
					break;
				lpCmdLine++;
			}

			if (*lpCmdLine)
			{
				*lpCmdLine = 0;
				lpCmdLine++;
			}
			
		}
	}
	argv[argc] = NULL;
}

/*
==================
WinMain

==================
*/
HINSTANCE	global_hInstance;


/* file-local, see Sys_CheckCDDrive: runs the intro movie player and waits for it */
int Sys_LaunchIntro (char *name)
{
	PROCESS_INFORMATION	pi;
	STARTUPINFO			si;

	si.cb = sizeof(si);
	si.lpReserved = NULL;
	si.lpDesktop = NULL;
	si.lpTitle = "New Title";
	si.dwX = 100;
	si.dwY = 100;
	si.dwXSize = 0;
	si.dwYSize = 0;
	si.dwXCountChars = 132;
	si.dwYCountChars = 10;
	si.dwFillAttribute = 0;
	si.dwFlags = STARTF_USEPOSITION | STARTF_USECOUNTCHARS;
	si.wShowWindow = 0;
	si.cbReserved2 = 0;
	si.lpReserved2 = NULL;
	pi.hProcess = NULL;

	if ( CreateProcess( name, NULL, NULL, NULL, TRUE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi ) == 1 )
	{
		WaitForSingleObject( pi.hProcess, INFINITE );
		return 1;
	}
	return 0;
}

/*
==================
WinMain

==================
*/
#ifdef KP_TIMEDEMO_UNCAPPED
static cvar_t	*timedemo_var;		// optimised branch: see the frame loop
#endif
static cvar_t	*sys_precise;		// 1: pace the frame loop with the performance counter (see the frame loop)
static cvar_t	*cpusleep;			// 1: the frame loop waits asleep, never spinning (lower CPU use; frames may start ~1 ms late)
static cvar_t	*win_priority;		// -2..2 process priority boost when foreground

static void Sys_UpdatePriority (void)
{
	static int	last_prio = -999;
	static int	last_active = -1;
	int			prio, fg;
	DWORD		cls_prio = NORMAL_PRIORITY_CLASS;

	if (!win_priority)
		return;
	prio = (int)win_priority->value;
	fg = ((dedicated && dedicated->value) || (ActiveApp && !Minimized)) ? 1 : 0;
	if (!win_priority->modified && prio == last_prio && fg == last_active)
		return;
	win_priority->modified = false;
	last_prio = prio;
	last_active = fg;

	if (!fg && prio >= 0)
	{
		cvar_t *sf = Cvar_FindVar ("s_focus");
		/* Drop background client priority below normal unless user keeps background audio unmuted (s_focus 0). */
		prio = (sf && sf->value == 0.0f) ? 0 : -1;
	}
	switch (prio)
	{
	case -2: cls_prio = IDLE_PRIORITY_CLASS; break;
	case -1: cls_prio = BELOW_NORMAL_PRIORITY_CLASS; break;
	case 0:  cls_prio = NORMAL_PRIORITY_CLASS; break;
	case 1:  cls_prio = ABOVE_NORMAL_PRIORITY_CLASS; break;
	default: cls_prio = HIGH_PRIORITY_CLASS; break;
	}
	SetPriorityClass (GetCurrentProcess (), cls_prio);
}
double			cl_lag_msg_ms, cl_lag_late_ms;	// the frame trace's inputs (cl_sys.h)
int				cl_lag_waited;
double			cl_lag_loop_us[4];
int				Sys_FramePaced;		// set by the frame loop while it paces frames itself (cl_sys.h)
double			sys_frame_exact_ms;	// the time of this pass of the frame loop from the performance counter (the engine's own time is whole milliseconds)

/*
================
Sys_MicroSeconds

Performance counter time in microseconds.
================
*/
double Sys_MicroSeconds (void)
{
	static LARGE_INTEGER	freq;
	LARGE_INTEGER			t;

	if (!freq.QuadPart)
		QueryPerformanceFrequency (&freq);
	QueryPerformanceCounter (&t);
	return (double)t.QuadPart * 1000000.0 / (double)freq.QuadPart;
}

/*
================
Sys_PhysicalMemory
================
*/
uint64_t Sys_PhysicalMemory (void)
{
	MEMORYSTATUSEX	ms;

	ms.dwLength = sizeof (ms);
	if (!GlobalMemoryStatusEx (&ms))
		return 0;
	return ms.ullTotalPhys;
}

/*
================
Sys_RandomBytes

From the system's preferred random number generator (BCryptGenRandom)
================
*/
void Sys_RandomBytes (void *buffer, size_t size)
{
	if (!BCRYPT_SUCCESS (BCryptGenRandom (NULL, buffer, (ULONG)size, BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
		Sys_Error ("BCryptGenRandom failed");
}

/*
================
Sys_Setenv
================
*/
void Sys_Setenv (const char *name, const char *value)
{
	_putenv_s (name, value);
}

/*
================
Sys_ParentalLock

The original installer's parental lock: on when the registry value ParentalLock is set; its password is the value
Password. Returns 1 with the password in password (cut to size) when both are there.
================
*/
int Sys_ParentalLock (char *password, int size)
{
	HKEY	hKey;
	DWORD	len;
	DWORD	type;
	LONG	status;
	BYTE	buf[256];
	int		on = 0;

	len = 0x100;
	if (RegOpenKeyEx (HKEY_LOCAL_MACHINE, "Software\\Xatrix\\Kingpin\\1.00.000", 0, KEY_QUERY_VALUE, &hKey) == 0)
	{
		status = RegQueryValueEx (hKey, "ParentalLock", NULL, &type, buf, &len);
		len = 0x100;
		if (status == 0 && buf[0] != 0)
		{
			if (RegQueryValueEx (hKey, "Password", NULL, &type, buf, &len) == 0)
			{
				buf[sizeof(buf) - 1] = 0;
				strncpy (password, (char *)buf, size - 1);
				password[size - 1] = 0;
				on = 1;
			}
		}
		RegCloseKey (hKey);
	}
	return on;
}

int WINAPI WinMain (HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
	int				unusedn;
	int				time;
	int				oldtime;
	int				newtime;
	HANDLE			hMutex;
	int				skipintro;

	unusedn = 0;
	skipintro = 0;

    /* previous instances do not exist in Win32 */
    if (hPrevInstance)
        return 0;

	global_hInstance = hInstance;

	Sys_InstallCrashHandler ();		// crash reports (sys_crash.c)
	ParseCommandLine (lpCmdLine);

	{
		int		i;

		for (i = 1; i < argc; i++)
		{
			if (!strcmp(argv[i], "--dump-features"))
			{
				const char *out = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[i + 1] : NULL;
				return KP_FeaturesWriteJSON(out) ? 0 : 1;
			}
		}
	}

	hMutex = CreateMutex (NULL, TRUE, "KingpinAutorunMutex");

	{
		int		i;

		// don't override a cddir on the command line
		for (i=0 ; i<argc ; i++)
			if (!strcmp(argv[i], "dedicated"))
				skipintro = 1;
	}

#ifndef KP_NO_CDCHECK
	if (!skipintro)
	{
		FILE	*fp;
		fp = fopen ("kpintro.exe", "r");
		if (!fp)
			skipintro = 1;
		else
		{
			fclose (fp);
			fp = fopen ("kingpin.ini", "r");
			if (fp)
			{
				skipintro = 1;
				fclose (fp);
			}
			else
			{
				fp = fopen ("kingpin.ini", "w");
				if (fp)
				{
					fprintf (fp, "skipintro=1");
					fclose (fp);
				}
			}
		}
	}

	if (!skipintro)
		Sys_LaunchIntro ("kpintro.exe");
#else
	(void)skipintro;
#endif

	Qcommon_Init (argc, argv);
#ifdef KP_TIMEDEMO_UNCAPPED
	timedemo_var = Cvar_Get ("timedemo", "0", 0);
#endif
	sys_precise = Cvar_Get ("sys_precisetiming", "1", CVAR_ARCHIVE);
	cpusleep = Cvar_Get ("cpusleep", "0", CVAR_ARCHIVE);		// as the community patch's "lower cpu usage"
	win_priority = Cvar_Get ("win_priority", "1", CVAR_ARCHIVE);
	Sys_SetTimerResolution (true);
	oldtime = Sys_Milliseconds ();

    /* main window message loop */
	while (1)
	{
		double		loop_top = Sys_MicroSeconds ();
		double		lag_t0 = loop_top;
		static double	bg_next_frame_us = 0.0;
		qboolean	ded_on = (dedicated && dedicated->value) ? true : false;
		qboolean	timedemo_on =
#ifdef KP_TIMEDEMO_UNCAPPED
			(timedemo_var && timedemo_var->value) ? true : false;
#else
			false;
#endif
		extern qboolean CL_IsConnectedForSleep (void);
		extern qboolean CL_UdpDownloadActive (void);
		qboolean	udp_dl = (!ded_on && CL_UdpDownloadActive ()) ? true : false;
		qboolean	in_bg = (!ded_on && (Minimized || !ActiveApp) && !timedemo_on && !udp_dl) ? true : false;
		qboolean	fg_post_pump = false;

		Sys_UpdatePriority ();
		/* E-04: Release global 1 ms Windows timer resolution immediately on focus loss; restore on focus regain. */
		Sys_SetTimerResolution (in_bg ? false : true);

		if (ded_on)
		{
			Sleep (1);
			lag_t0 = Sys_MicroSeconds ();
			Sys_PumpSessionMessages ();
			cl_lag_loop_us[0] = loop_top;
			cl_lag_loop_us[1] = lag_t0;
			cl_lag_loop_us[2] = Sys_MicroSeconds ();
			perf_pump_us += cl_lag_loop_us[2] - lag_t0;
			cl_lag_msg_ms = (cl_lag_loop_us[2] - lag_t0) * 0.001;
		}
		else if (in_bg)
		{
			/* E-04: Yield immediately on focus loss (no 5-second grace spin), ignore mouse-hover
			 * QS_MOUSEMOVE wakeup storms, and hold calm background cadence until focus returns. */
			DWORD	bg_sleep_ms = CL_IsConnectedForSleep () ? 25 : 50;
			double	now_us = loop_top;

			if (bg_next_frame_us <= 0.0 || now_us - bg_next_frame_us > 500000.0)
				bg_next_frame_us = now_us + (double)bg_sleep_ms * 1000.0;

			while (now_us < bg_next_frame_us)
			{
				DWORD rem_ms = (DWORD)((bg_next_frame_us - now_us) / 1000.0);
				DWORD wait_rc;
				if (rem_ms < 1)
					rem_ms = 1;
				if (rem_ms > bg_sleep_ms)
					rem_ms = bg_sleep_ms;
				wait_rc = MsgWaitForMultipleObjects (0, NULL, FALSE, rem_ms,
					QS_KEY | QS_MOUSEBUTTON | QS_SENDMESSAGE | QS_POSTMESSAGE | QS_PAINT);
				VID_PumpEvents ();
				if (ActiveApp && !Minimized)
				{
					in_bg = false;
					bg_next_frame_us = 0.0;
					Sys_SetTimerResolution (true);
					Sys_UpdatePriority ();
					break;
				}
				if (wait_rc == WAIT_OBJECT_0)
					Sleep (1);
				now_us = Sys_MicroSeconds ();
			}
			if (in_bg)
				bg_next_frame_us = Sys_MicroSeconds () + (double)bg_sleep_ms * 1000.0;

			lag_t0 = Sys_MicroSeconds ();
			VID_PumpEvents ();
			cl_lag_loop_us[0] = loop_top;
			cl_lag_loop_us[1] = lag_t0;
			cl_lag_loop_us[2] = Sys_MicroSeconds ();
			perf_pump_us += cl_lag_loop_us[2] - lag_t0;
			cl_lag_msg_ms = (cl_lag_loop_us[2] - lag_t0) * 0.001;
		}
		else
		{
			/* Ablation 6a: In foreground, wait to the frame deadline FIRST and pump Win32 input events
			 * immediately AFTER waking so mouse/key deltas have minimal input-to-photon latency. */
			bg_next_frame_us = 0.0;
			fg_post_pump = true;
		}

#ifdef KP_TIMEDEMO_UNCAPPED
		// optimised branch: during a timedemo, do not wait for the millisecond clock to tick (that caps the frame rate
		// at 1000 fps and makes the benchmark measure the wait); the engine still gets at least 1 ms per frame
		if (timedemo_on)
		{
			Sys_FramePaced = 0;
			newtime = Sys_Milliseconds ();
			time = newtime - oldtime;
			if (time < 1)
				time = 1;
		}
		else
#endif
		if (udp_dl)
		{
			// (patch readme "Faster downloading": not limited by cl_maxfps or vsync): while an in-band UDP download runs,
			// the loop is not paced to the frame rate; CL_Frame (CL_DownloadPump) reads packets and asks for chunks on every pass.
			Sys_FramePaced = 0;
			Sleep (1);
			newtime = Sys_Milliseconds ();
			time = newtime - oldtime;
			if (time < 1)
				time = 1;
		}
		else
		if (sys_precise && sys_precise->value && !ded_on && ActiveApp && !Minimized)
		{
			// Ablation 6a: sub-millisecond frame pacer using a cached high-resolution waitable timer
			// (CreateWaitableTimerExW + CREATE_WAITABLE_TIMER_HIGH_RESOLUTION) down to <= 0.5 ms
			// before target deadline, followed by a tiny _mm_pause() spin for the final <= 0.5 ms.
			static double	next_due;
			double			now, interval = 0;

			Sys_InitPaceTimer ();
			{
				float			fps = CL_FrameRateLimit ();		// cl_maxfps, or r_maxfps with cl_async (N6)

				if (fps > 0)
					interval = 1000000.0 / fps;
			}
			now = Sys_MicroSeconds ();
			if (interval > 0)
			{
				if (next_due - now > interval * 2.0)
					next_due = now + interval;
				cl_lag_waited = now < next_due;
				while (now < next_due)
				{
					double	rem_us = next_due - now;

					if ((cpusleep && cpusleep->value) || !ActiveApp)
					{
						if (s_pace_timer_highres)
							Sys_WaitTimerUs (rem_us);
						else
							Sleep (1);
					}
					else if (s_pace_timer_highres && rem_us > 550.0)
					{
						Sys_WaitTimerUs (rem_us - 500.0);
					}
					else if (!s_pace_timer_highres && rem_us > 2000.0)
					{
						if (s_pace_timer)
							Sys_WaitTimerUs (rem_us - 1500.0);
						else
							Sleep (1);
					}
					else
					{
						_mm_pause ();
					}
					now = Sys_MicroSeconds ();
				}
				cl_lag_late_ms = cl_lag_waited ? (now - next_due) * 0.001 : 0;		// wip-lag: how late the pacing wait woke up
				next_due += interval;
				if (now > next_due)			// fell behind (a hitch, a load): do not try to catch up
					next_due = now + interval;
			}
			else
			{
				next_due = 0.0;
				cl_lag_waited = 0;
				cl_lag_late_ms = 0.0;
			}
			Sys_FramePaced = 1;
			newtime = Sys_Milliseconds ();
			time = newtime - oldtime;
		}
		else
		{
			Sys_FramePaced = 0;
			do
			{
				newtime = Sys_Milliseconds ();
				time = newtime - oldtime;
				if (time < 1)
				{
					if ((cpusleep && cpusleep->value) || Minimized || !ActiveApp)
						Sleep (1);		// cpusleep 1 or background: wait asleep, not spinning
					else
						_mm_pause ();
				}
			} while (time < 1);
		}
//			Con_Printf ("time:%5.2f - %5.2f = %5.2f\n", newtime, oldtime, time);

		if (fg_post_pump)
		{
			double	pump_end;

			lag_t0 = Sys_MicroSeconds ();
			VID_PumpEvents ();
			sys_frame_time = timeGetTime ();
			pump_end = Sys_MicroSeconds ();
			cl_lag_loop_us[0] = loop_top;
			cl_lag_loop_us[1] = lag_t0;
			cl_lag_loop_us[2] = pump_end;
			perf_pump_us += pump_end - lag_t0;
			cl_lag_msg_ms = (pump_end - lag_t0) * 0.001;		// wip-lag: message pump time (read by the frame trace)
			if (Sys_FramePaced && !timedemo_on && !udp_dl)
			{
				newtime = Sys_Milliseconds ();
				time = newtime - oldtime;
			}
		}

		{
			static double	old_us;
			double			us = Sys_MicroSeconds ();

			sys_frame_exact_ms = old_us ? (us - old_us) * 0.001 : time;
			old_us = us;
			cl_lag_loop_us[3] = us;		// the wait for the frame's time is over
		}

		//	_controlfp( ~( _EM_ZERODIVIDE /*| _EM_INVALID*/ ), _MCW_EM );
#if KP_MSVC_X86
		_controlfp( _PC_24, _MCW_PC );	// x87 precision control: x86 only (the x64 CRT rejects it)
#endif
		Qcommon_Frame (time);

		oldtime = newtime;
	}

	// never gets here
    return TRUE;
}
