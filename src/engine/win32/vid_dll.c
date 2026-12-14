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
// Main windowed and fullscreen graphics interface module. This module
// is used for both the software and OpenGL rendering versions of the
// Quake refresh engine.
#define KPLOG_AREA	LA_VIDEO		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <assert.h>
#include <float.h>
#ifdef KP_OPTIONAL_RAGDOLL
#include "../client/rd_engine_joy.h"
#endif

#include "..\client\client.h"
#include "..\client\cl_vote.h"
#include "winquake.h"
#include "resource.h"
//#include "zmouse.h"

// Structure containing functions exported from refresh DLL
refexport_t	re;		// ref-ex: the extended table (ref_ex.h); a renderer with only the original interface fills only those slots, the rest stay NULL
qboolean	re_retail;	// the renderer was loaded through the original GetRefAPI (no GetRefAPIEx export)

cvar_t *win_allowalttab;

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL (WM_MOUSELAST+1)  // message that will be supported by the OS 
#endif

static UINT MSH_MOUSEWHEEL;

// Console variables that we need to access from this module
cvar_t		*vid_gamma;
cvar_t		*vid_ref;			// Name of Refresh DLL loaded
cvar_t		*vid_xpos;			// X coordinate of window position
cvar_t		*vid_ypos;			// Y coordinate of window position
cvar_t		*vid_fullscreen;
cvar_t		*vid_size;			// "WxH": custom resolution; when valid it overrides gl_mode 
cvar_t		*vid_nativefs;		// 1: fullscreen always uses the desktop resolution, and the window is resizable 

// Global variables used internally by this module
viddef_t	viddef;				// global video state; used by other modules
HINSTANCE	reflib_library;		// Handle to refresh DLL 
qboolean	reflib_active = 0;

HWND        cl_hwnd;            // Main window handle for life of program

#define VID_NUM_MODES 7U	/* Kingpin's VID_GetModeInfo accepts modes 0-6 only, and vid_modes holds exactly those 7 entries */

LONG WINAPI MainWndProc( HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam );

static qboolean s_alttab_disabled;

extern	unsigned	sys_msg_time;

/*
** WIN32 helper functions
*/
extern qboolean s_win95;

/*
** Keyboard hook, as the community patch: a low-level keyboard hook that acts only while our window has the focus.
** - the Windows keys do nothing in fullscreen or while playing (they would drop out to the Start menu);
** - Alt+Tab and Alt+Enter are swallowed only while win_allowalttab is 0 (WIN_DisableAltTab).
** The original registered Alt+Tab / Alt+Enter as hot keys (or the Win95 screen-saver trick) instead.
*/
static HHOOK	s_kbhook;

/*
** Focus observation. Wide events: one "input.alttab" per Alt+Tab / Alt+Esc press, written once its outcome is known
** (switched: the focus left the game; blocked by win_allowalttab 0; lost: passed on, Alt released, and the game still
** has the focus ALTTAB_WAIT_MS later), and one "win.focus" per activation change; vid_winstate writes the whole window
** state ("win.state"). The keyboard hook only records: Windows removes a low-level hook that takes too long, so the
** events are written from the window procedure and the frame. A lost press also prints one plain warning per session.
*/
#define ALTTAB_WAIT_MS	500		// after Alt is released: the time Windows gets to move the focus

static unsigned	s_hook_calls;			// keyboard hook calls (it stops counting when Windows has removed the hook)
static unsigned	s_hook_swallowed;		// key presses the hook kept from Windows
static DWORD	s_hook_last;			// tick of the last hook call (0: none yet)
static DWORD	s_hook_err;				// SetWindowsHookEx's error when it failed
static qboolean	s_switchkey_down[2];	// Tab, Esc held with Alt (a held key repeats; one press is one event)
static unsigned	s_alttab_seq;			// numbers the presses; win.focus names the one that caused it
static struct
{
	qboolean	pending;		// pressed, outcome not known yet
	unsigned	seq;
	DWORD		t;				// tick of the first press (the hook's own key time)
	DWORD		alt_up;			// tick Alt was released (0: still held)
	int			presses;		// Tab / Esc presses while Alt was held (cycling through the switcher)
	const char	*key;			// "tab" | "esc"
	qboolean	swallowed;
} s_alttab;
static DWORD	s_focus_t;				// tick of the last activation change
static qboolean	s_alttab_warned;		// the plain warning for a lost press was printed

extern void	CL_LagEvent (const char *kind, const char *name, double ms);	/* cl_main.c: a mark in the frame trace */

// a window's class name and process, for the logs
static const char *WIN_ClassOf( HWND w, DWORD *pid )
{
	static char	name[2][64];
	static int	which;
	char		*s = name[which++ & 1];

	*pid = 0;
	s[0] = 0;
	if ( w )
	{
		GetClassNameA( w, s, sizeof( name[0] ) );
		GetWindowThreadProcessId( w, pid );
	}
	if ( !s[0] )
		strcpy( s, "-" );
	return s;
}

// the game window's state as logfmt fields, shared by the focus events
static void WIN_StateFields( char *buf, int size )
{
	RECT		r = { 0, 0, 0, 0 };
	MONITORINFO	mi;
	LONG		style = 0, exstyle = 0;
	qboolean	covers = false;

	memset( &mi, 0, sizeof( mi ) );
	mi.cbSize = sizeof( mi );
	if ( cl_hwnd )
	{
		style = GetWindowLong( cl_hwnd, GWL_STYLE );
		exstyle = GetWindowLong( cl_hwnd, GWL_EXSTYLE );
		GetWindowRect( cl_hwnd, &r );
		if ( GetMonitorInfo( MonitorFromWindow( cl_hwnd, MONITOR_DEFAULTTONEAREST ), &mi ) )
			covers = EqualRect( &r, &mi.rcMonitor );
	}
	Com_sprintf( buf, size, "fullscreen=%d nativefs=%d topmost=%d iconic=%d visible=%d covers_monitor=%d style=0x%08x "
		"exstyle=0x%08x window_xywh=%d,%d,%d,%d monitor_xywh=%d,%d,%d,%d allowalttab=%d alttab_disabled=%d hook=%d "
		"hook_err=%u hook_calls=%u hook_idle_ms=%d hook_swallowed=%u active_app=%d minimized=%d shim_dlls=%s",
		vid_fullscreen ? (int)vid_fullscreen->value : -1, vid_nativefs ? (int)vid_nativefs->value : -1,
		( exstyle & WS_EX_TOPMOST ) != 0, cl_hwnd ? IsIconic( cl_hwnd ) != 0 : 0, cl_hwnd ? IsWindowVisible( cl_hwnd ) != 0 : 0,
		covers, (unsigned)style, (unsigned)exstyle, (int)r.left, (int)r.top, (int)( r.right - r.left ), (int)( r.bottom - r.top ),
		(int)mi.rcMonitor.left, (int)mi.rcMonitor.top, (int)( mi.rcMonitor.right - mi.rcMonitor.left ),
		(int)( mi.rcMonitor.bottom - mi.rcMonitor.top ), win_allowalttab ? (int)win_allowalttab->value : -1, s_alttab_disabled,
		s_kbhook != NULL, (unsigned)s_hook_err, s_hook_calls, s_hook_last ? (int)( GetTickCount() - s_hook_last ) : -1,
		s_hook_swallowed, ActiveApp, Minimized, KPLog_ShimDlls() );
}

// the outcome of the pending Alt+Tab / Alt+Esc press: one event with everything about it
static void WIN_AltTabDone( const char *outcome )
{
	char		state[768];
	DWORD		pid;
	HWND		fg = GetForegroundWindow();
	int			ms = (int)( GetTickCount() - s_alttab.t );
	char		mark[32];

	s_alttab.pending = false;
	if ( KPLOG_ON( LA_INPUT, LL_DEBUG ) )
	{
		const char	*fgclass = WIN_ClassOf( fg, &pid );

		WIN_StateFields( state, sizeof( state ) );
		KPLOG( LA_INPUT, LL_DEBUG, "input.alttab", "alttab_seq=%u key=%s decision=%s outcome=%s presses=%d held_ms=%d ms=%d "
			"fg_self=%d fg_class=%s fg_pid=%u %s", s_alttab.seq, s_alttab.key, s_alttab.swallowed ? "swallow" : "pass", outcome,
			s_alttab.presses, s_alttab.alt_up ? (int)( s_alttab.alt_up - s_alttab.t ) : -1, ms, fg && fg == cl_hwnd,
			KPLog_Q( fgclass ), (unsigned)pid, state );
	}
	Com_sprintf( mark, sizeof( mark ), "alttab_%s", outcome );
	CL_LagEvent( "key", mark, ms );

	// the player sees one plain sentence, once (the event above holds the details)
	if ( !strcmp( outcome, "lost" ) && !s_alttab_warned )
	{
		s_alttab_warned = true;
		if ( strcmp( KPLog_ShimDlls(), "-" ) )
			Com_Printf( "WARNING: Alt+Tab did not leave the game. Windows applies its compatibility fixes for the original "
				"game to this executable (%s), and they block Alt+Tab.\n", KPLog_ShimDlls() );
		else
			Com_Printf( "WARNING: Alt+Tab did not leave the game (vid_winstate shows the window's state).\n" );
	}
}

// once per frame: a press blocked on purpose is reported at once; one passed on is judged once Alt is up (Windows
// switches on the release) and the focus has had ALTTAB_WAIT_MS to move
static void WIN_AltTabFrame( void )
{
	DWORD	now;

	if ( !s_alttab.pending )
		return;
	if ( s_alttab.swallowed )
	{
		WIN_AltTabDone( "blocked" );
		return;
	}
	now = GetTickCount();
	if ( !s_alttab.alt_up && !( GetAsyncKeyState( VK_MENU ) & 0x8000 ) && now - s_alttab.t >= ALTTAB_WAIT_MS )
		s_alttab.alt_up = now;		// the release was not seen by the hook (another window had the keyboard)
	if ( s_alttab.alt_up && now - s_alttab.alt_up >= ALTTAB_WAIT_MS )
		WIN_AltTabDone( GetForegroundWindow() == cl_hwnd ? "lost" : "switched" );
}

// a window activation change (WM_ACTIVATE, after AppActivate): one event; it also settles a pending Alt+Tab
static void WIN_FocusEvent( int change, HWND other, DWORD now )
{
	DWORD		opid = 0;
	qboolean	by_alttab;

	if ( other )
		GetWindowThreadProcessId( other, &opid );
	by_alttab = s_alttab.pending && !s_alttab.swallowed && opid != GetCurrentProcessId();

	if ( KPLOG_ON( LA_VIDEO, LL_DEBUG ) )
	{
		char		fields[768];
		DWORD		fpid;
		const char	*oclass = WIN_ClassOf( other, &opid );
		const char	*fclass = WIN_ClassOf( GetForegroundWindow(), &fpid );

		WIN_StateFields( fields, sizeof( fields ) );
		KPLOG( LA_VIDEO, LL_DEBUG, "win.focus", "change=%s cause=%s alttab_seq=%u since_ms=%d other_class=%s other_pid=%u "
			"fg_class=%s fg_pid=%u %s", change == WA_INACTIVE ? "inactive" : change == WA_CLICKACTIVE ? "click" : "active",
			by_alttab ? "alttab" : "other", by_alttab ? s_alttab.seq : 0u, s_focus_t ? (int)( now - s_focus_t ) : -1,
			KPLog_Q( oclass ), (unsigned)opid, KPLog_Q( fclass ), (unsigned)fpid, fields );
	}
	s_focus_t = now;
	s_switchkey_down[0] = s_switchkey_down[1] = false;		// a release that went to another window
	CL_LagEvent( "focus", change == WA_INACTIVE ? "deactivate" : "activate", 0 );

	if ( change == WA_INACTIVE && by_alttab )
		WIN_AltTabDone( "switched" );
}

/*
** vid_winstate: the game window's state and the focus, on the console and in the log (bind it to a key when the
** keyboard seems not to reach Windows)
*/
static void VID_WinState( int level )
{
	char		fields[768];
	DWORD		pid;
	HWND		fg = GetForegroundWindow();
	const char	*fclass = WIN_ClassOf( fg, &pid );

	WIN_StateFields( fields, sizeof( fields ) );
	KPLOG( LA_VIDEO, level, "win.state", "fg_self=%d fg_class=%s fg_pid=%u focus_self=%d active_self=%d capture_self=%d "
		"key_msgs=%u %s", fg && fg == cl_hwnd, KPLog_Q( fclass ), (unsigned)pid, cl_hwnd && GetFocus() == cl_hwnd,
		cl_hwnd && GetActiveWindow() == cl_hwnd, cl_hwnd && GetCapture() == cl_hwnd, perf_msgs_key, fields );
}

static void VID_WinState_f( void )
{
	VID_WinState( LL_INFO );
}

static LRESULT CALLBACK WIN_KeyboardHook( int code, WPARAM wParam, LPARAM lParam )
{
	if ( code == HC_ACTION )
	{
		KBDLLHOOKSTRUCT	*k = (KBDLLHOOKSTRUCT *)lParam;
		qboolean		down = ( wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN );
		int				sw = k->vkCode == VK_TAB ? 0 : k->vkCode == VK_ESCAPE ? 1 : -1;

		// wherever the focus is (the releases may go to the window switched to): counters, key releases, Alt up
		s_hook_calls++;
		s_hook_last = k->time ? k->time : 1;
		if ( sw >= 0 && !down )
			s_switchkey_down[sw] = false;
		if ( !down && s_alttab.pending && !s_alttab.alt_up
			&& ( k->vkCode == VK_LMENU || k->vkCode == VK_RMENU || k->vkCode == VK_MENU ) )
			s_alttab.alt_up = k->time ? k->time : 1;

		if ( cl_hwnd && GetForegroundWindow() == cl_hwnd
			&& ( wParam == WM_KEYDOWN || wParam == WM_KEYUP || wParam == WM_SYSKEYDOWN || wParam == WM_SYSKEYUP ) )
		{
			if ( k->vkCode == VK_LWIN || k->vkCode == VK_RWIN )
			{
				if ( ( vid_fullscreen && vid_fullscreen->value ) || ( cls.state == ca_active && cls.key_dest == key_game ) )
				{
					if ( down )
						s_hook_swallowed++;
					return 1;
				}
			}
			else if ( ( k->flags & LLKHF_ALTDOWN ) && ( sw >= 0 || k->vkCode == VK_RETURN ) )
			{
				qboolean	swallow = s_alttab_disabled && k->vkCode != VK_ESCAPE;

				// record only (no logging in the hook); the outcome is written by WIN_FocusEvent / WIN_AltTabFrame
				if ( sw >= 0 && down && !s_switchkey_down[sw] )
				{
					s_switchkey_down[sw] = true;
					if ( s_alttab.pending )
						s_alttab.presses++;
					else
					{
						s_alttab.pending = true;
						s_alttab.seq = ++s_alttab_seq;
						s_alttab.t = k->time;
						s_alttab.alt_up = 0;
						s_alttab.presses = 1;
						s_alttab.key = sw ? "esc" : "tab";
						s_alttab.swallowed = swallow;
					}
				}
				if ( swallow )
				{
					if ( down )
						s_hook_swallowed++;
					return 1;
				}
			}
		}
	}
	return CallNextHookEx( s_kbhook, code, wParam, lParam );
}

static void WIN_InstallKeyboardHook( void )
{
	if ( !s_kbhook )
	{
		s_kbhook = SetWindowsHookEx( WH_KEYBOARD_LL, WIN_KeyboardHook, GetModuleHandle( NULL ), 0 );
		s_hook_err = s_kbhook ? 0 : GetLastError();		// in win.state (hook_err)
	}
}

static void WIN_RemoveKeyboardHook( void )
{
	if ( s_kbhook )
	{
		UnhookWindowsHookEx( s_kbhook );
		s_kbhook = NULL;
	}
}

static void WIN_DisableAltTab( void )
{
	s_alttab_disabled = true;
	WIN_InstallKeyboardHook();
}

void WIN_EnableAltTab( void )
{
	s_alttab_disabled = false;
	WIN_RemoveKeyboardHook();
}

/*
==========================================================================

DLL GLUE

==========================================================================
*/

#define	MAXPRINTMSG	4096

// a renderer print in a log area (kplog.h): VID_Printf is the render area, VID_PrintfArea (refimport slot 21)
// the area ref_gl's file gives (R_Printf: model, map, video)
static void VID_PrintArea (int area, int print_level, char *fmt, va_list argptr)
{
	char		msg[MAXPRINTMSG];

	if ((unsigned)area >= LA_NUM)
		area = LA_RENDER;
	if (print_level == PRINT_DEVELOPER && !KPLOG_ON (area, LL_DEBUG))
		return;		// nobody wants it, so don't format it

	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	msg[sizeof(msg) - 1] = 0;

	if (print_level == PRINT_ALL)
	{
		Com_PrintText (area, Com_PrintLevel (msg), 0, msg);
	}
	else if ( print_level == PRINT_DEVELOPER )
	{
		Com_PrintText (area, LL_DEBUG, 0, msg);
	}
	else if ( print_level == PRINT_ALERT )
	{
		Com_PrintText (area, LL_WARN, 0, msg);
		KPLog_Flush ();
		MessageBox( 0, msg, "PRINT_ALERT", MB_ICONWARNING );
		OutputDebugString( msg );
	}
}

void VID_Printf (int print_level, char *fmt, ...)
{
	va_list		argptr;

	va_start (argptr,fmt);
	VID_PrintArea (LA_RENDER, print_level, fmt, argptr);
	va_end (argptr);
}

// refimport slot 19: a renderer print at a log level, through Com_PrintText like every other print (redirect, the dedicated
// console, qconsole.log), not straight into the log
static void VID_LogPrintf (int area, int level, const char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	if ((unsigned)area >= LA_NUM)
		area = LA_RENDER;
	if (!KPLOG_ON (area, level))
		return;
	va_start (argptr, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;
	Com_PrintText (area, level, 0, msg);
}

void VID_PrintfArea (int area, int print_level, char *fmt, ...)
{
	va_list		argptr;

	va_start (argptr,fmt);
	VID_PrintArea (area, print_level, fmt, argptr);
	va_end (argptr);
}

void VID_Error (int err_level, char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];
	
	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	msg[sizeof(msg) - 1] = 0;
	va_end (argptr);

	Com_Error (err_level,"%s", msg);
}

//==========================================================================

byte        scantokey[128] = 
					{ 
//  0           1       2       3       4       5       6       7 
//  8           9       A       B       C       D       E       F 
	0  ,    27,     '1',    '2',    '3',    '4',    '5',    '6', 
	'7',    '8',    '9',    '0',    '-',    '=',    K_BACKSPACE, 9, // 0 
	'q',    'w',    'e',    'r',    't',    'y',    'u',    'i', 
	'o',    'p',    '[',    ']',    13 ,    K_CTRL,'a',  's',      // 1 
	'd',    'f',    'g',    'h',    'j',    'k',    'l',    ';', 
	'\'' ,    '`',    K_SHIFT,'\\',  'z',    'x',    'c',    'v',      // 2 
	'b',    'n',    'm',    ',',    '.',    '/',    K_SHIFT,'*', 
	K_ALT,' ',   0  ,    K_F1, K_F2, K_F3, K_F4, K_F5,   // 3 
	K_F6, K_F7, K_F8, K_F9, K_F10,  K_PAUSE,    0  , K_HOME, 
	K_UPARROW,K_PGUP,K_KP_MINUS,K_LEFTARROW,K_KP_5,K_RIGHTARROW, K_KP_PLUS,K_END, //4 
	K_DOWNARROW,K_PGDN,K_INS,K_DEL,0,0,             0,              K_F11, 
	K_F12,0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 5
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0,        // 6 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0, 
	0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0  ,    0         // 7 
}; 

/*
=======
MapKey

Map from windows to quake keynums
=======
*/
int MapKey (int key)
{
	int result;
	int modified = ( key >> 16 ) & 255;
	qboolean is_extended = false;

	if ( modified > 127)
		return 0;

	if ( key & ( 1 << 24 ) )
		is_extended = true;

	result = scantokey[modified];

	if ( !is_extended )
	{
		switch ( result )
		{
		case K_HOME:
			return K_KP_HOME;
		case K_UPARROW:
			return K_KP_UPARROW;
		case K_PGUP:
			return K_KP_PGUP;
		case K_LEFTARROW:
			return K_KP_LEFTARROW;
		case K_RIGHTARROW:
			return K_KP_RIGHTARROW;
		case K_END:
			return K_KP_END;
		case K_DOWNARROW:
			return K_KP_DOWNARROW;
		case K_PGDN:
			return K_KP_PGDN;
		case K_INS:
			return K_KP_INS;
		case K_DEL:
			return K_KP_DEL;
		default:
			return result;
		}
	}
	else
	{
		switch ( result )
		{
		case 0x0D:
			return K_KP_ENTER;
		case 0x2F:
			return K_KP_SLASH;
		case 0xAF:
			return K_KP_PLUS;
		}
		return result;
	}
}

void AppActivate(BOOL fActive, BOOL minimize)
{
	Minimized = minimize;		// (the change itself is logged by WIN_FocusEvent, "win.focus")

	Key_ClearStates();

	// we don't want to act like we're active if we're minimized
	if (fActive && !Minimized)
		ActiveApp = true;
	else
		ActiveApp = false;

	// minimize/restore mouse-capture on demand
	if (!ActiveApp)
	{
		IN_Activate (false);
		IN_DeactivateMouse ();		// release the mouse now, not at the next frame (ClipCursor, capture, cursor)
		CDAudio_Activate (false);
		S_Activate (false);

		if ( !win_allowalttab->value )
		{
			WIN_EnableAltTab();
		}
	}
	else
	{
		IN_Activate (true);
		CDAudio_Activate (true);
		S_Activate (true);
		if ( !win_allowalttab->value )
		{
			WIN_DisableAltTab();
		}
	}
}

/*
====================
MainWndProc

main window procedure
====================
*/
LONG WINAPI MainWndProc (
    HWND    hWnd,
    UINT    uMsg,
    WPARAM  wParam,
    LPARAM  lParam)
{
	LONG			lRet = 0;

	// the messages by kind, for the frame trace and the perf window
	if (uMsg == WM_INPUT)
		perf_msgs_raw++;
	else if (uMsg == WM_MOUSEMOVE)
		perf_msgs_move++;
	else if (uMsg >= WM_KEYFIRST && uMsg <= WM_KEYLAST)
		perf_msgs_key++;

	if ( uMsg == MSH_MOUSEWHEEL )
	{
		if ( ( ( int ) wParam ) > 0 )
		{
			Key_Event( K_MWHEELUP, true, sys_msg_time );
			Key_Event( K_MWHEELUP, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELDOWN, true, sys_msg_time );
			Key_Event( K_MWHEELDOWN, false, sys_msg_time );
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
	}

	switch (uMsg)
	{
	case WM_MOUSEWHEEL:
		/*
		** this chunk of code theoretically only works under NT4 and Win98
		** since this message doesn't exist under Win95
		*/
		if ( ( short ) HIWORD( wParam ) > 0 )
		{
			Key_Event( K_MWHEELUP, true, sys_msg_time );
			Key_Event( K_MWHEELUP, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELDOWN, true, sys_msg_time );
			Key_Event( K_MWHEELDOWN, false, sys_msg_time );
		}
		break;

	case 0x020E:	// WM_MOUSEHWHEEL (Vista): MWHEEL_R / MWHEEL_L as the community patch
		if ( ( short ) HIWORD( wParam ) > 0 )
		{
			Key_Event( K_MWHEELRIGHT, true, sys_msg_time );
			Key_Event( K_MWHEELRIGHT, false, sys_msg_time );
		}
		else
		{
			Key_Event( K_MWHEELLEFT, true, sys_msg_time );
			Key_Event( K_MWHEELLEFT, false, sys_msg_time );
		}
		return 0;

	case WM_HOTKEY:
		return 0;

	case WM_INPUT:
		// raw mouse movement (only registered while the game has the mouse); the system needs DefWindowProc to clean up
		IN_RawInput ((HRAWINPUT)lParam);
		return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_CREATE:
		cl_hwnd = hWnd;

		{
			HICON hIconBig = (HICON)LoadImage( global_hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
				GetSystemMetrics( SM_CXICON ), GetSystemMetrics( SM_CYICON ), LR_SHARED );
			HICON hIconSmall = (HICON)LoadImage( global_hInstance, MAKEINTRESOURCE( IDI_ICON1 ), IMAGE_ICON,
				GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ), LR_SHARED );
			if ( hIconBig )
				SendMessage( hWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig );
			if ( hIconSmall )
				SendMessage( hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall );
		}

		MSH_MOUSEWHEEL = RegisterWindowMessage("MSWHEEL_ROLLMSG"); 
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_PAINT:
		SCR_DirtyScreen ();	// force entire screen to update next frame
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_DESTROY:
		// let sound and input know about this?
		IN_RawShutdown ();		// the raw mouse registration belongs to this window
		cl_hwnd = NULL;
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_ACTIVATE:
		{
			int		fActive, fMinimized;
			DWORD	now = GetTickCount();

			// KJB: Watch this for problems in fullscreen modes with Alt-tabbing.
			fActive = LOWORD(wParam);
			fMinimized = (BOOL) HIWORD(wParam);

			AppActivate( fActive != WA_INACTIVE, fMinimized);

			if ( reflib_active )
				re.AppActivate( !( fActive == WA_INACTIVE ) );

			WIN_FocusEvent( fActive, (HWND)lParam, now );	// after: the event shows the state the change led to
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_SIZE:
		// the renderer follows the window's client size itself (GLimp_CheckResize); the mouse clip needs to follow too
		if ( wParam != SIZE_MINIMIZED && !vid_fullscreen->value && ActiveApp )
			IN_Activate (true);
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case WM_MOVE:
		{
			int		xPos, yPos;
			RECT r;
			int		style;

			if (!vid_fullscreen->value && !IsIconic(hWnd))
			{
				xPos = (short) LOWORD(lParam);    // horizontal position 
				yPos = (short) HIWORD(lParam);    // vertical position 

				r.left   = 0;
				r.top    = 0;
				r.right  = 1;
				r.bottom = 1;

				style = GetWindowLong( hWnd, GWL_STYLE );
				AdjustWindowRect( &r, style, FALSE );

				Cvar_SetValue( "vid_xpos", xPos + r.left);
				Cvar_SetValue( "vid_ypos", yPos + r.top);
				vid_xpos->modified = false;
				vid_ypos->modified = false;
				if (ActiveApp)
					IN_Activate (true);
			}
		}
        return DefWindowProc (hWnd, uMsg, wParam, lParam);

// this is complicated because Win32 seems to pack multiple mouse events into
// one update sometimes, so we always check all states and look for events
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case 0x020B:	// WM_XBUTTONDOWN
	case 0x020C:	// WM_XBUTTONUP
	case WM_MOUSEMOVE:
		{
			int	temp;

			temp = 0;

			if (wParam & MK_LBUTTON)
				temp |= 1;

			if (wParam & MK_RBUTTON)
				temp |= 2;

			if (wParam & MK_MBUTTON)
				temp |= 4;

			if (wParam & 0x0020)	// MK_XBUTTON1
				temp |= 8;

			if (wParam & 0x0040)	// MK_XBUTTON2
				temp |= 16;

			if (CL_Vote_IsMenuOpen () && !IN_IsMouseCaptured ())
			{
				RECT cr;
				int mx = (short)LOWORD (lParam);
				int my = (short)HIWORD (lParam);
				if (GetClientRect (hWnd, &cr) && cr.right > 0 && cr.bottom > 0)
				{
					mx = (int)((float)mx * (float)viddef.width / (float)cr.right);
					my = (int)((float)my * (float)viddef.height / (float)cr.bottom);
				}
				CL_Vote_MousePos (mx, my);
			}

			IN_MouseEvent (temp);
		}
		if (uMsg == 0x020B || uMsg == 0x020C)
			return TRUE;		// WM_XBUTTON*: an application that handles them returns TRUE
		break;

	case WM_CLOSE:
		Com_Quit ();
		return 0;

	case WM_CHAR:
		Key_CharEvent ((int)wParam);
		return 0;

	case WM_SYSCOMMAND:
		if ( wParam == SC_SCREENSAVE )
			return 0;
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
	case WM_SYSKEYDOWN:
		if ( wParam == VK_F4 && (lParam & (1 << 29)) )
		{
			Com_Quit ();
			return 0;
		}
		if ( wParam == 13 )
		{
			if ( vid_fullscreen )
			{
				Cvar_SetValue( "vid_fullscreen", !vid_fullscreen->value );
			}
			return 0;
		}
		// fall through
	case WM_KEYDOWN:
		if ( !((cls.key_dest == key_console || cls.key_dest == key_message)
			&& wParam >= VK_NUMPAD0 && wParam <= VK_DIVIDE) )
			Key_Event( MapKey( lParam ), true, sys_msg_time);
		return 0;

	case WM_SYSKEYUP:
	case WM_KEYUP:
		Key_Event( MapKey( lParam ), false, sys_msg_time);
		return 0;

	case WM_KILLFOCUS:
		Key_ClearStates ();
		return DefWindowProc (hWnd, uMsg, wParam, lParam);

	case MM_MCINOTIFY:
		{
			LONG CDAudio_MessageHandler(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
			lRet = CDAudio_MessageHandler (hWnd, uMsg, wParam, lParam);
		}
		break;

	default:	// pass all unhandled messages to DefWindowProc
        return DefWindowProc (hWnd, uMsg, wParam, lParam);
    }

    /* return 0 if handled message, 1 if not */
    return DefWindowProc( hWnd, uMsg, wParam, lParam );
}

/*
============
VID_Restart_f

Console command to re-start the video mode and refresh DLL. We do this
simply by setting the modified flag for the vid_ref variable, which will
cause the entire video mode and refresh DLL to be reset on the next frame.
============
*/
void VID_Restart_f (void)
{
	vid_ref->modified = true;
}

/* minimize: minimise the game window (as the community patch) */
static void VID_Minimize_f( void )
{
	if ( cl_hwnd )
		ShowWindow( cl_hwnd, SW_MINIMIZE );
}

void VID_Front_f( void )
{
	SetWindowLong( cl_hwnd, GWL_EXSTYLE, WS_EX_TOPMOST );
	SetForegroundWindow( cl_hwnd );
}

/*
** VID_GetModeInfo
*/
typedef struct vidmode_s
{
	const char *description;
	int         width, height;
	int         mode;
} vidmode_t;

vidmode_t vid_modes[] =
{
	{ "Mode 3: 640x480",   640,  480,  3 },
	{ "Mode 4: 800x600",   800,  600,  4 },
	{ "Mode 5: 960x720",   960,  720,  5 },
	{ "Mode 6: 1024x768",  1024, 768,  6 },
	{ "Mode 7: 1152x864",  1152, 864,  7 },
	{ "Mode 8: 1280x960",  1280, 960,  8 },
	{ "Mode 9: 1600x1200", 1600, 1200, 9 }
};	/* 7 entries: the table starts at 640x480 and the mode field reads 3..9 */

/*
** VID_ParseSize
**
** "WxH" (also "W H" or "WxH" with spaces) to a size; false if it is not a usable one.
*/
qboolean VID_ParseSize( const char *s, int *width, int *height )
{
	int w = 0, h = 0;

	if ( !s || !*s )
		return false;
	if ( sscanf( s, "%d%*[xX ]%d", &w, &h ) != 2 )
		return false;
	if ( w < 320 || h < 240 || w > 16384 || h > 16384 )
		return false;

	*width = w;
	*height = h;
	return true;
}

/*
** VID_GetModeInfo
**
** vid_size, when it holds a valid size, overrides the mode number. The classic modes 0-6 keep their meaning.
*/
qboolean VID_GetModeInfo( int *width, int *height, int mode )
{
	if ( vid_size && VID_ParseSize( vid_size->string, width, height ) )
		return true;

	if ( mode < 0 || mode >= VID_NUM_MODES )
		return false;

	*width  = vid_modes[mode].width;
	*height = vid_modes[mode].height;

	return true;
}

/*
** The list of sizes the video menu offers: the classic modes plus every size the display
** supports (EnumDisplaySettings) from 640x480 up, plus the size currently in use. Ascending.
*/
#define VID_MAX_LIST 128

static vidlistmode_t vid_list[VID_MAX_LIST];
static int vid_list_count;

static void VID_ListAdd( int w, int h, int classic )
{
	int i, j;

	for ( i = 0; i < vid_list_count; i++ )
	{
		if ( vid_list[i].width == w && vid_list[i].height == h )
		{
			if ( classic >= 0 )
				vid_list[i].classic = classic;
			return;
		}
	}
	if ( vid_list_count >= VID_MAX_LIST )
		return;

	// keep the list sorted by width, then height
	for ( i = 0; i < vid_list_count; i++ )
	{
		if ( vid_list[i].width > w || ( vid_list[i].width == w && vid_list[i].height > h ) )
			break;
	}
	for ( j = vid_list_count; j > i; j-- )
		vid_list[j] = vid_list[j - 1];
	vid_list[i].width = w;
	vid_list[i].height = h;
	vid_list[i].classic = classic;
	vid_list_count++;
}

int VID_BuildModeList( void )
{
	DEVMODE dm;
	int i, w, h;

	vid_list_count = 0;

	for ( i = 0; i < VID_NUM_MODES; i++ )
		VID_ListAdd( vid_modes[i].width, vid_modes[i].height, i );

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	for ( i = 0; EnumDisplaySettings( NULL, i, &dm ); i++ )
	{
		if ( dm.dmBitsPerPel < 16 )
			continue;
		if ( dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480 )
			continue;
		VID_ListAdd( dm.dmPelsWidth, dm.dmPelsHeight, -1 );
	}

	if ( vid_size && VID_ParseSize( vid_size->string, &w, &h ) )
		VID_ListAdd( w, h, -1 );

	return vid_list_count;
}

const vidlistmode_t *VID_ListMode( int i )
{
	if ( i < 0 || i >= vid_list_count )
		return NULL;
	return &vid_list[i];
}

/*
** VID_DesktopSize: the desktop's own resolution (the registry setting, not a temporary fullscreen mode).
*/
qboolean VID_DesktopSize( int *width, int *height )
{
	DEVMODE dm;

	memset( &dm, 0, sizeof( dm ) );
	dm.dmSize = sizeof( dm );
	if ( !EnumDisplaySettings( NULL, ENUM_REGISTRY_SETTINGS, &dm ) || dm.dmPelsWidth == 0 )
		return false;
	*width = dm.dmPelsWidth;
	*height = dm.dmPelsHeight;
	return true;
}

/*
** VID_UpdateWindowPosAndSize
*/
void VID_UpdateWindowPosAndSize( int x, int y )
{
	RECT r;
	int		style;
	int		w, h;

	r.left   = 0;
	r.top    = 0;
	r.right  = viddef.width;
	r.bottom = viddef.height;

	style = GetWindowLong( cl_hwnd, GWL_STYLE );
	AdjustWindowRect( &r, style, FALSE );

	w = r.right - r.left;
	h = r.bottom - r.top;

	MoveWindow( cl_hwnd, vid_xpos->value, vid_ypos->value, w, h, TRUE );
}

/*
** VID_NewWindow
*/
void VID_NewWindow ( int width, int height)
{
	if (viddef.width != width || viddef.height != height)
		userinfo_modified = true;
	viddef.width  = width;
	viddef.height = height;

	cl.force_refdef = true;		// can't use a paused refdef
}

void VID_FreeReflib (void)
{
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_detach_renderer ();
#endif
	if ( !FreeLibrary( reflib_library ) )
		Com_Error( ERR_FATAL, "Reflib FreeLibrary failed" );
	memset (&re, 0, sizeof(re));
	reflib_library = NULL;
	reflib_active  = false;
}

/*
==============
VID_LoadRefresh
==============
*/
qboolean VID_LoadRefresh( char *name )
{
	refimport_t		ri;
	GetRefAPI_t		GetRefAPI;
	GetRefAPIEx_t	GetRefAPIEx;
	double		vid_t0 = KPLog_Time ();		// the video.init event's ms
	char		loaded_name[MAX_PATH];
	char		exe_dir[MAX_PATH];
	char		*slash;

	if ( reflib_active )
	{
		re.Shutdown();
		VID_FreeReflib ();
	}

	Com_Printf( "------- Loading %s -------\n", name );

	Com_sprintf( loaded_name, sizeof(loaded_name), "%s", name );
	reflib_library = NULL;
	if ( GetModuleFileNameA( NULL, exe_dir, sizeof(exe_dir) ) )
	{
		slash = strrchr( exe_dir, '\\' );
		if ( slash )
		{
			*slash = 0;
			if ( stricmp( name, "ref_gl.dll" ) == 0 )
			{
				Com_sprintf( loaded_name, sizeof(loaded_name), "%s\\ref_kpx.dll", exe_dir );
				reflib_library = LoadLibraryA( loaded_name );
			}
			if ( !reflib_library )
			{
				Com_sprintf( loaded_name, sizeof(loaded_name), "%s\\%s", exe_dir, name );
				reflib_library = LoadLibraryA( loaded_name );
			}
		}
	}
	if ( !reflib_library )
	{
		Com_sprintf( loaded_name, sizeof(loaded_name), "%s", name );
		reflib_library = LoadLibraryA( loaded_name );
	}
	if ( !reflib_library )
	{
		Com_Printf( "LoadLibrary(\"%s\") failed\n", name );

		return false;
	}
	Com_Printf( "Loaded renderer: %s\n", loaded_name );

	memset (&ri, 0, sizeof(ri));
	ri.size = sizeof(ri);					// ref-ex: the extended import table (ref_ex.h)
	ri.abi = REFEX_ABI;
	ri.caps = REFEX_HOST_ENTITY_ANIM;
	ri.refdef_size = sizeof(refdef_t);
	ri.Cmd_AddCommand = Cmd_AddCommand;
	ri.Cmd_RemoveCommand = Cmd_RemoveCommand;
	ri.Cmd_Argc = Cmd_Argc;
	ri.Cmd_Argv = Cmd_Argv;
	ri.Cmd_ExecuteText = Cbuf_ExecuteText;
	ri.Con_Printf = VID_Printf;
	ri.Sys_Error = VID_Error;
	ri.FS_LoadFile = FS_LoadFile;
	ri.FS_FreeFile = FS_FreeFile;
	ri.FS_Gamedir = FS_Gamedir;
	ri.Cvar_Get = Cvar_Get;
	ri.Cvar_Set = Cvar_Set;
	ri.Cvar_SetValue = Cvar_SetValue;
	ri.Vid_GetModeInfo = VID_GetModeInfo;
	ri.Vid_MenuInit = VID_MenuInit;
	ri.Vid_NewWindow = VID_NewWindow;
	ri.Com_ServerState = Com_ServerState;
	ri.FS_FileGamedir = FS_FileGamedir;
	ri.Log_Event = KPLog_Event;			// slots 18-20: the log (kplog.h)
	ri.Log_Printf = VID_LogPrintf;
	ri.log_max = kplog_max;
	ri.Con_PrintfArea = VID_PrintfArea;	// slot 21

	KPLog_Module (loaded_name, reflib_library);	// which renderer this is (path, SHA-256)

	// ref-ex: the extended interface when the renderer has it, else the original one with every extension off
	memset (&re, 0, sizeof(re));
	re_retail = false;
	GetRefAPIEx = (GetRefAPIEx_t)GetProcAddress (reflib_library, "GetRefAPIEx");
	if (GetRefAPIEx)
	{
		re.size = sizeof(re);
		if (GetRefAPIEx (&ri, &re) != REFEX_ABI || (size_t)re.size < REFEXPORT_SIZE_RETAIL || (size_t)re.size > sizeof(re))
		{
			Com_Printf ("%s declined the extended interface (abi %d, size %d); using the retail one\n", loaded_name, re.abi, re.size);
			memset (&re, 0, sizeof(re));
			GetRefAPIEx = NULL;
		}
		else
			RefEx_Clip (&re, (size_t)re.size);
	}
	if (!GetRefAPIEx)
	{
		refimport_retail_t	ri3;
		refexport_retail_t	re3;

		if ( ( GetRefAPI = (GetRefAPI_t) GetProcAddress( reflib_library, "GetRefAPI" ) ) == 0 )
			Com_Error( ERR_FATAL, "GetProcAddress failed on %s", loaded_name );

		memcpy (&ri3, &ri.Sys_Error, sizeof(ri3));		// the original slots, same order (REF_IMPORTS_RETAIL)
		re3 = GetRefAPI (ri3);

		if (re3.api_version != REF_API_VERSION_RETAIL)
		{
			VID_FreeReflib ();
			Com_Error (ERR_FATAL, "%s has incompatible api_version", name);
		}
		memcpy (&re.Init, &re3.Init, sizeof(re3) - offsetof (refexport_retail_t, Init));
		re.AddFogBrush = NULL;			// slot 32: the original ref_gl leaves it uninitialised
		re.size = (int)REFEXPORT_SIZE_RETAIL;
		re_retail = true;
	}
	Com_Printf ("%s: %s interface (%d-byte export table)\n", name, re_retail ? "retail" : "extended", re.size);

	if ( re.Init( global_hInstance, MainWndProc ) == -1 )
	{
		re.Shutdown();
		VID_FreeReflib ();
		return false;
	}

	/* MH: override renderer screenshot with clean nomsg/nohud/nogun version */
	{
		extern void SCR_ScreenShot_f (void);
		Cmd_RemoveCommand ("screenshot");
		Cmd_AddCommand ("screenshot", SCR_ScreenShot_f);
	}

	Sys_InstallCrashHandler ();		// again, in case the GL driver installed its own filter (sys_crash.c)
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_attach_renderer (reflib_library);
#endif

	Com_Printf( "------------------------------------\n");
	reflib_active = true;
//PGM
//======

	// a renderer loaded again (vid_restart, a driver change) is one wide event; the first load is part of
	// the startup event (common.c)
	{
		static int	loads;
		char		fields[1024];

		if (loads++ && re.LogFields && KPLOG_ON (LA_VIDEO, LL_INFO))
		{
			re.LogFields (0, fields, sizeof(fields));
			KPLOG (LA_VIDEO, LL_INFO, "video.init", "ref=%s ms=%d %s", KPLog_Q (name), (int)((KPLog_Time () - vid_t0) * 1000.0 + 0.5), fields);
		}
	}
	// the compatibility fix may start its Alt+Tab thread once there is a window (once is enough: it is not restarted)
	{
		static qboolean	window_checked;

		if (!window_checked)
		{
			window_checked = true;
			Sys_StopCompatThreads ("window");
		}
	}
	if (KPLOG_ON (LA_VIDEO, LL_DEBUG))
		VID_WinState (LL_DEBUG);		// the new window: styles, fullscreen, the monitor it covers

	return true;
}

/*
============
VID_CheckChanges

This function gets called once just before drawing each frame, and it's sole purpose in life
is to check to see if any of the video mode parameters have changed, and if they have to 
update the rendering DLL and/or video mode to match.
============
*/
/* Quake II 3.19 code, kept as it is. */
void VID_CheckChanges (void)
{
	char name[100];
	qboolean tried3dfx = false;
	qboolean triedogl = false;
	qboolean gamma_auto = false;	/* vid_gamma had no value: its default follows the driver being tried */

	WIN_AltTabFrame();

	if ( win_allowalttab->modified )
	{
		if ( win_allowalttab->value == 0 )
		{
			WIN_DisableAltTab();
		}
		else
		{
			WIN_EnableAltTab();
		}
		win_allowalttab->modified = false;
	}

	/*
	** a changed gl_mode (with vid_size left alone) selects that classic mode again
	*/
	{
		cvar_t *glm = Cvar_FindVar( "gl_mode" );

		if ( glm && glm->modified && vid_size && !vid_size->modified && vid_size->string[0] )
			Cvar_Set( "vid_size", "" );
	}

	if ( vid_ref->modified )
	{
		cl.force_refdef = true;		// can't use a paused refdef
		S_StopAllSounds();
	}
	while (vid_ref->modified)
	{
		/*
		** refresh has changed
		*/
		vid_ref->modified = false;
		vid_fullscreen->modified = true;
		cl.refresh_prepped = false;
		cls.disable_screen = true;

		Cvar_Set( "vid_ref", "gl" );
		Com_sprintf( name, sizeof(name), "ref_%s.dll", vid_ref->string );

		/* vid_gamma -1 (no saved value yet): pick the driver's default before loading, so the renderer loads once.
		   The original loaded, then set the default and loaded the whole renderer again. */
		if ( vid_gamma->value < 0 )
			gamma_auto = true;
		if ( gamma_auto )
		{
			char *drv = Cvar_Get( "gl_driver", "opengl32", 0 )->string;
			if ( strcmp( drv, "3dfxgl" ) == 0 )
				Cvar_Set( "vid_gamma", "1.2" );
			else
				Cvar_Set( "vid_gamma", "0.5" );	/* the 1.2 community patch's default (the original game: 0.6; see retail.cfg) */
		}

		if ( !VID_LoadRefresh( name ) )
		{
			Cvar_Get( "gl_mode", "0", CVAR_ARCHIVE );
			if ( tried3dfx && triedogl )
			{
				Com_Error (ERR_FATAL, "Hardware Device not found.\n\nAn OpenGL supported video card is required\nto run Kingpin.\n\nPlease make sure you have an OpenGL\nsupported card installed, and the latest\ndrivers from the manufacturer.\n");
				return;
			}
			Cvar_Set( "gl_mode", "0" );
			if ( !tried3dfx )
			{
				Cvar_Set( "gl_driver", "3dfxgl" );
				tried3dfx = true;
			}
			else if ( !triedogl )
			{
				Cvar_Set( "gl_driver", "opengl32" );
				triedogl = true;
			}
			vid_ref->modified = true;

			/*
			** drop the console if we fail to load a refresh
			*/
			if ( cls.state == ca_active && cls.key_dest != key_console )
			{
				Con_ToggleConsole_f();
			}
		}
		else
			gamma_auto = false;		/* loaded: the default chosen for this driver stays */
		cls.disable_screen = false;
	}

	/*
	** update our window position
	*/
	if ( vid_xpos->modified || vid_ypos->modified )
	{
		if (!vid_fullscreen->value)
			VID_UpdateWindowPosAndSize( vid_xpos->value, vid_ypos->value );

		vid_xpos->modified = false;
		vid_ypos->modified = false;
	}
}

/*
============
VID_Init
============
*/
void VID_Init (void)
{
	/* Create the video variables so we know how to start the graphics drivers */
	vid_ref = Cvar_Get ("vid_ref", "gl", CVAR_ARCHIVE);
	vid_xpos = Cvar_Get ("vid_xpos", "3", CVAR_ARCHIVE);
	vid_ypos = Cvar_Get ("vid_ypos", "22", CVAR_ARCHIVE);
	vid_fullscreen = Cvar_Get ("vid_fullscreen", "0", CVAR_ARCHIVE);
	vid_size = Cvar_Get ("vid_size", "", CVAR_ARCHIVE);
	vid_nativefs = Cvar_Get ("vid_nativefs", "1", CVAR_ARCHIVE);	/* 1 as the community patch: fullscreen at the desktop resolution (no display mode change) */
	vid_gamma = Cvar_Get( "vid_gamma", "-1", CVAR_ARCHIVE );
	win_allowalttab = Cvar_Get( "win_allowalttab", "1", CVAR_ARCHIVE );	/* 1 as the community patch (the original: 0) */

	/* Add some console commands that we want to handle */
	Cmd_AddCommand ("vid_restart", VID_Restart_f);
	Cmd_AddCommand ("vid_front", VID_Front_f);
	Cmd_AddCommand ("vid_winstate", VID_WinState_f);
	Cmd_AddCommand ("minimize", VID_Minimize_f);	/* as the community patch */
	if ( !win_allowalttab->value )
		WIN_DisableAltTab ();

	/*
	** this is a gross hack but necessary to clamp the mode for 3Dfx
	*/
#if 0
	{
		cvar_t *gl_driver = Cvar_Get( "gl_driver", "opengl32", 0 );
		cvar_t *gl_mode = Cvar_Get( "gl_mode", "3", 0 );

		if ( stricmp( gl_driver->string, "3dfxgl" ) == 0 )
		{
			Cvar_SetValue( "gl_mode", 3 );
			viddef.width  = 640;
			viddef.height = 480;
		}
	}
#endif

	/* real pixels on scaled displays (the window and the desktop mode are then the same size) */
	{
		typedef BOOL (WINAPI *setdpiaware_t)( void );
		setdpiaware_t pSetProcessDPIAware = (setdpiaware_t) GetProcAddress( GetModuleHandle( "user32.dll" ), "SetProcessDPIAware" );

		if ( pSetProcessDPIAware )
			pSetProcessDPIAware();
	}

	/* Disable the 3Dfx splash screen */
	putenv("FX_GLIDE_NO_SPLASH=0");
		
	/* Start the graphics mode and load refresh DLL */
	VID_CheckChanges();
}

/*
============
VID_Shutdown
============
*/
void VID_Shutdown (void)
{
	WIN_RemoveKeyboardHook ();
	if ( reflib_active )
	{
		re.Shutdown ();
		VID_FreeReflib ();
	}
}


