/*
Copyright (C) 1997-2001 Id Software, Inc.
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
 * win_focus.c: the game window's focus on Windows: the keyboard hook (Windows keys, Alt+Tab, win_allowalttab), the
 * focus and Alt+Tab log events ("win.focus", "input.alttab", "win.state") and the commands vid_winstate, minimize and
 * vid_front.
 */
#define KPLOG_AREA	LA_VIDEO		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "../client/client.h"
#include "winquake.h"

cvar_t	*win_allowalttab;

static qboolean	s_alttab_disabled;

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
void WIN_FocusEvent( int change, HWND other, DWORD now )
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
void VID_WinState( int level )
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
}

void WIN_EnableAltTab( void )
{
	s_alttab_disabled = false;
}

/* minimize: minimise the game window (as the community patch) */
static void VID_Minimize_f( void )
{
	if ( cl_hwnd )
		ShowWindow( cl_hwnd, SW_MINIMIZE );
}

static void VID_Front_f( void )
{
	if ( cl_hwnd )
	{
		SetWindowPos( cl_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE );
		SetForegroundWindow( cl_hwnd );
	}
}

/*
** Registers win_allowalttab and the commands, and installs the keyboard hook.
*/
void WIN_FocusInit( void )
{
	win_allowalttab = Cvar_Get( "win_allowalttab", "1", CVAR_ARCHIVE );	/* 1 as the community patch (the original: 0) */
	Cmd_AddCommand ("vid_front", VID_Front_f);
	Cmd_AddCommand ("vid_winstate", VID_WinState_f);
	Cmd_AddCommand ("minimize", VID_Minimize_f);	/* as the community patch */
	if ( ActiveApp && !Minimized )
		WIN_InstallKeyboardHook ();
}

void WIN_FocusShutdown( void )
{
	WIN_RemoveKeyboardHook ();
}

/*
** Once a frame: the outcome of a pending Alt+Tab, and a changed win_allowalttab.
*/
void WIN_FocusFrame( void )
{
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
}

/*
** The game became active or inactive: with win_allowalttab 0, Alt+Tab is blocked only while it is active.
*/
void WIN_FocusActivate( qboolean active )
{
	/* Only keep the global WH_KEYBOARD_LL hook installed while the game is focused so
	   background sleep never stalls system-wide keyboard delivery in other apps. */
	if ( active )
		WIN_InstallKeyboardHook ();
	else
	{
		WIN_RemoveKeyboardHook ();
		/* E-04: Clear WS_EX_TOPMOST on focus loss so desktop windows never fight KPX z-order. */
		if ( cl_hwnd && ( GetWindowLong( cl_hwnd, GWL_EXSTYLE ) & WS_EX_TOPMOST ) )
			SetWindowPos( cl_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
	}

	if ( !win_allowalttab->value )
	{
		if ( active )
			WIN_DisableAltTab();
		else
			WIN_EnableAltTab();
	}
}
