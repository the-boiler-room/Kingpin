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
#include "winquake.h"
#include "resource.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif
#include <errno.h>
#include <float.h>
#include <fcntl.h>
#include <stdio.h>
#include <direct.h>
#include <io.h>
#include <conio.h>
#include <tlhelp32.h>
#include "../win32/conproc.h"

#define MINIMUM_WIN_MEMORY	0x0a00000
#define MAXIMUM_WIN_MEMORY	0x1000000

//#define DEMO

qboolean s_win95;

int			starttime;
int			ActiveApp;
qboolean	Minimized;

static HANDLE		hinput, houtput;

unsigned	sys_msg_time;
unsigned	sys_frame_time;


static HANDLE		qwclsemaphore;

#define	MAX_NUM_ARGVS	128
int			argc;
char		*argv[MAX_NUM_ARGVS];


/*
===============================================================================

SYSTEM IO

===============================================================================
*/


void Sys_Error (char *error, ...)
{
	va_list		argptr;
	char		text[1024];

	CL_Shutdown ();
	Qcommon_Shutdown ();

	va_start (argptr, error);
	_vsnprintf (text, sizeof(text) - 1, error, argptr);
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
	timeEndPeriod( 1 );

	CL_Shutdown();
	Qcommon_Shutdown ();
	CloseHandle (qwclsemaphore);
	if (dedicated && dedicated->value)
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
extern int cd_check_skip;	/* set when the CD check is to be skipped */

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
	dwReturn = mciSendCommand( 0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_ELEMENT | MCI_OPEN_SHAREABLE, (DWORD)(LPVOID)&mciOpenm );
	if ( dwReturn )
	{
		mciGetErrorString( dwReturn, cd_mci_err, 256 );
		Sys_TragicError( cd_mci_err );
	}
	wDeviceID3 = mciOpenm.wDeviceID;
	mciStatus.dwItem = MCI_STATUS_LENGTH;
	dwReturn = mciSendCommand( wDeviceID3, MCI_STATUS, MCI_STATUS_ITEM, (DWORD)(LPVOID)&mciStatus );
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
Sys_Init
================
*/
void Sys_Init (void)
{
	OSVERSIONINFO	vinfo;

	Sys_StopCompatThreads ("startup");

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

	timeBeginPeriod( 1 );

	vinfo.dwOSVersionInfoSize = sizeof(vinfo);

	if (!GetVersionEx (&vinfo))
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
	char	text[256];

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
================
Sys_SendKeyEvents

Send Key_Event calls
================
*/
double Sys_MicroSeconds (void);

void Sys_SendKeyEvents (void)
{
    MSG        msg;
	extern int	cl_lag_on;		// cl_main.c: the frame trace is recording
	int			timed = cl_lag_on || perf_on;		// the pump's time is wanted (the counter is read only then)
	double		t0 = 0;

	if (timed)
		t0 = Sys_MicroSeconds ();

	while (PeekMessage (&msg, NULL, 0, 0, PM_NOREMOVE))
	{
		if (!GetMessage (&msg, NULL, 0, 0))
			Sys_Quit ();
		sys_msg_time = msg.time;
      	TranslateMessage (&msg);
      	DispatchMessage (&msg);
		perf_msgs++;
	}
	if (timed)
		perf_pump2_us += Sys_MicroSeconds () - t0;

	// grab frame time 
	sys_frame_time = timeGetTime();	// FIXME: should this be at start?
}



/*
================
Sys_GetClipboardData

================
*/
char *Sys_GetClipboardData( void )
{
	char *data = NULL;
	char *cliptext;

	if ( OpenClipboard( NULL ) != 0 )
	{
		HANDLE hClipboardData;

		if ( ( hClipboardData = GetClipboardData( CF_TEXT ) ) != 0 )
		{
			if ( ( cliptext = GlobalLock( hClipboardData ) ) != 0 ) 
			{
				data = malloc( GlobalSize( hClipboardData ) + 1 );
				strcpy( data, cliptext );
				GlobalUnlock( hClipboardData );
			}
		}
		CloseClipboard();
	}
	return data;
}

/*
==============================================================================

 WINDOWS CRAP

==============================================================================
*/

/*
=================
Sys_AppActivate
=================
*/
void Sys_AppActivate (void)
{
	ShowWindow ( cl_hwnd, SW_RESTORE);
	SetForegroundWindow ( cl_hwnd );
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

		if (!f || f->sync != KP_SYNC_SERVER_OPT || f->kind != KP_FEAT_BOOL)
			continue;
		v = Cvar_FindVar ((char *)f->cvar);
		if (v && v->string[0] && Q_stricmp (v->string, (char *)f->val_off))
			return true;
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
			const char *g = Cvar_VariableString ("game");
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

void *Sys_GetGameAPI (void *parms)
{
	void	*(*GetGameAPI) (void *);

	if (!Sys_LoadGameDLL ())
		return NULL;

	GetGameAPI = (void *)GetProcAddress (game_library, "GetGameAPI");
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
	argc = 1;
	argv[0] = "exe";

	while (*lpCmdLine && (argc < MAX_NUM_ARGVS))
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
	fg = (ActiveApp && !Minimized) ? 1 : 0;
	if (!win_priority->modified && prio == last_prio && fg == last_active)
		return;
	win_priority->modified = false;
	last_prio = prio;
	last_active = fg;

	if (!fg && prio > 0)
		prio = 0;		// drop raised priority back to normal in background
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
extern cvar_t	*cl_maxfps;
double			cl_lag_msg_ms, cl_lag_late_ms;	// wip-lag frame trace inputs (cl_main.c)
int				cl_lag_waited;
double			cl_lag_loop_us[4];	// wip-lag: this pass of the frame loop, performance counter microseconds: its top, the message pump's start and end, the end of the wait for the frame's time
extern qboolean	CL_DownloadActive (void);	// cl_parse.c: a download is running (the frame loop is then not paced)
int				Sys_FramePaced;		// set by the frame loop while it paces frames itself; CL_Frame then skips its own fps throttles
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

int WINAPI WinMain (HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
	int				unusedn;
	int				time;
	int				oldtime;
	int				newtime;
	MSG				msg;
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
	timeBeginPeriod (1);
	oldtime = Sys_Milliseconds ();

    /* main window message loop */
	while (1)
	{
		double	loop_top = Sys_MicroSeconds ();
		double	lag_t0 = loop_top;
		static int	bg_since_ms = 0;

		Sys_UpdatePriority ();

		if (!ActiveApp || Minimized)
		{
			if (!bg_since_ms)
				bg_since_ms = Sys_Milliseconds ();
		}
		else
			bg_since_ms = 0;

		// if at a full screen console or inactive background, sleep to cut CPU use
		if (Minimized || (dedicated && dedicated->value) || (!ActiveApp && !CL_DownloadActive ()
#ifdef KP_TIMEDEMO_UNCAPPED
			&& !(timedemo_var && timedemo_var->value)
#endif
			))
		{
			int bg_ms = bg_since_ms ? (Sys_Milliseconds () - bg_since_ms) : 0;
			Sleep (bg_ms > 5000 ? 50 : 1);
			lag_t0 = Sys_MicroSeconds ();
		}

		{

			while (PeekMessage (&msg, NULL, 0, 0, PM_NOREMOVE))
			{
				if (!GetMessage (&msg, NULL, 0, 0))
					Com_Quit ();
				sys_msg_time = msg.time;
				TranslateMessage (&msg);
   				DispatchMessage (&msg);
				perf_msgs++;
			}
			cl_lag_loop_us[0] = loop_top;
			cl_lag_loop_us[1] = lag_t0;
			cl_lag_loop_us[2] = Sys_MicroSeconds ();
			perf_pump_us += cl_lag_loop_us[2] - lag_t0;
			cl_lag_msg_ms = (cl_lag_loop_us[2] - lag_t0) * 0.001;		// wip-lag: message pump time (read by the frame trace)
		}

#ifdef KP_TIMEDEMO_UNCAPPED
		// optimised branch: during a timedemo, do not wait for the millisecond clock to tick (that caps the frame rate
		// at 1000 fps and makes the benchmark measure the wait); the engine still gets at least 1 ms per frame
		if (timedemo_var && timedemo_var->value)
		{
			newtime = Sys_Milliseconds ();
			time = newtime - oldtime;
			if (time < 1)
				time = 1;
		}
		else
#endif
		if (!(dedicated && dedicated->value) && CL_DownloadActive ())
		{
			// (patch readme "Faster downloading": not limited by cl_maxfps or vsync): while a download runs the loop is not
			// paced to the frame rate; CL_Frame (CL_DownloadPump) reads packets and asks for chunks on every pass, and renders only now and then
			Sys_FramePaced = 0;
			Sleep (1);
			newtime = Sys_Milliseconds ();
			time = newtime - oldtime;
			if (time < 1)
				time = 1;
		}
		else
		if (sys_precise && sys_precise->value && !(dedicated && dedicated->value) && !Minimized)
		{
			// precise pacing : wait on the performance counter until the next frame is due (cl_maxfps,
			// 0 = no limit), sleeping for the long part and spinning only for the last ~2 ms. The engine's own time stays
			// whole milliseconds (timeGetTime), so a frame may see 0 ms pass at more than 1000 fps; on average it is exact.
			static double	next_due;
			double			now, interval = 0;

			{
				extern float	CL_FrameRateLimit (void);
				float			fps = CL_FrameRateLimit ();		// cl_maxfps, or r_maxfps with cl_async (N6)

				if (fps > 0)
					interval = 1000000.0 / fps;
			}
			now = Sys_MicroSeconds ();
			if (interval > 0)
			{
				cl_lag_waited = now < next_due;
				while (now < next_due)
				{
					if (next_due - now > 2000 || (cpusleep && cpusleep->value) || !ActiveApp)		// cpusleep 1 or inactive: sleep
						Sleep (1);
					now = Sys_MicroSeconds ();
				}
				cl_lag_late_ms = cl_lag_waited ? (now - next_due) * 0.001 : 0;		// wip-lag: how late the pacing wait woke up
				next_due += interval;
				if (now > next_due)			// fell behind (a hitch, a load): do not try to catch up
					next_due = now + interval;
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
				if (time < 1 && cpusleep && cpusleep->value)
					Sleep (1);		// cpusleep 1: wait for the next millisecond asleep, not spinning
			} while (time < 1);
		}
//			Con_Printf ("time:%5.2f - %5.2f = %5.2f\n", newtime, oldtime, time);

		{
			static double	old_us;
			double			us = Sys_MicroSeconds ();

			sys_frame_exact_ms = old_us ? (us - old_us) * 0.001 : time;
			old_us = us;
			cl_lag_loop_us[3] = us;		// the wait for the frame's time is over
		}

		//	_controlfp( ~( _EM_ZERODIVIDE /*| _EM_INVALID*/ ), _MCW_EM );
		_controlfp( _PC_24, _MCW_PC );
		Qcommon_Frame (time);

		oldtime = newtime;
	}

	// never gets here
    return TRUE;
}
