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
// winquake.h: Win32-specific Quake header file

#pragma warning( disable : 4229 )  // mgraph gets this

#include <windows.h>

extern	HINSTANCE	global_hInstance;

extern HWND			cl_hwnd;
extern qboolean		ActiveApp, Minimized;
extern unsigned		sys_msg_time;	// the time of the window message being handled (sys_win.c)
extern qboolean		s_win95;
extern int			cd_check_skip;	// set when the CD check is to be skipped (cd_win.c)

void IN_Activate (qboolean active);
void IN_MouseEvent (int mstate);
void IN_RawInput (HRAWINPUT hri);
void IN_RawShutdown (void);

// win_focus.c: the game window's focus (keyboard hook, Alt+Tab, focus log events)
void WIN_FocusInit (void);				// win_allowalttab, vid_front, vid_winstate, minimize; installs the keyboard hook
void WIN_FocusShutdown (void);			// removes the keyboard hook
void WIN_FocusFrame (void);				// once a frame: a pending Alt+Tab's outcome, a changed win_allowalttab
void WIN_FocusActivate (qboolean active);	// after the game became active or inactive (blocks Alt+Tab while active)
void WIN_FocusEvent (int change, HWND other, DWORD now);	// WM_ACTIVATE's "win.focus" event (change: WA_*)
void VID_WinState (int level);			// the "win.state" event at that log level

LONG CDAudio_MessageHandler (HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);	// cd_win.c: MM_MCINOTIFY

