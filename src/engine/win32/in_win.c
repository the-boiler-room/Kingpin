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
// in_win.c -- windows 95 mouse code

#define KPLOG_AREA	LA_INPUT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <stdint.h>
#include "../client/client.h"
#include "../client/cl_vote.h"
#include "../client/cl_kpxmenu.h"
#include "winquake.h"

/*
============================================================

  MOUSE CONTROL

============================================================
*/

// mouse variables
#define	MOUSE_BUTTONS	5		// MOUSE4 / MOUSE5 (XBUTTON1 / XBUTTON2) as the community patch

static int	mouse_oldbuttonstate;

// raw input : relative counts straight from the device, no Windows pointer speed or acceleration
static qboolean	raw_registered;		// RegisterRawInputDevices succeeded for the current window
static qboolean	raw_failed;			// it failed: the cursor-centring path is used instead (pointer settings apply there)
static LONG		raw_dx, raw_dy;		// counts accumulated since the last IN_ReadMouse
static qboolean	raw_abs_valid;		// absolute devices (remote desktop, tablets): the last position
static LONG		raw_abs_x, raw_abs_y;
static unsigned	raw_total_x, raw_total_y, raw_packets;	// totals for in_stats (cast to int for the sign)
static unsigned	raw_msgs;			// WM_INPUT messages seen, and the last GetRawInputData error (diagnostics)
static int		raw_geterr;

static int		window_center_x, window_center_y;
static RECT		window_rect;
static qboolean	ui_cursor_active = false;
static qboolean	ui_cursor_hidden = false;
static RECT		ui_clip_rect;


/*
===========
IN_RawRegisterDevice

RegisterRawInputDevices, with a second route. On this game's executable name Windows applies a compatibility shim
(apphelp: AcGenral.dll is loaded into the process) that makes user32's RegisterRawInputDevices fail with
ERROR_INVALID_PARAMETER, even through GetProcAddress, while the same call from any other executable name succeeds
(measured: the same exe as zzz.exe registers fine). The system call underneath (win32u!NtUserRegisterRawInputDevices,
same arguments) is not intercepted, so it is tried when user32's fails.
===========
*/
static BOOL IN_RawRegisterDevice (RAWINPUTDEVICE *rid)
{
	typedef BOOL (WINAPI *rawreg_t) (PCRAWINPUTDEVICE devices, UINT num, UINT cbsize);
	static rawreg_t	direct;
	static qboolean	direct_tried;
	const char		*route = "failed";
	DWORD			err = 0, err_user32;
	BOOL			ok;

	ok = RegisterRawInputDevices (rid, 1, sizeof (*rid));
	err_user32 = ok ? 0 : GetLastError ();
	if (ok)
		route = "user32";
	else
	{
		if (!direct_tried)
		{
			HMODULE	m;

			direct_tried = true;
			m = GetModuleHandle ("win32u.dll");
			if (m)
				direct = (rawreg_t)GetProcAddress (m, "NtUserRegisterRawInputDevices");
		}
		if (direct)
		{
			SetLastError (0);
			ok = direct (rid, 1, sizeof (*rid));
			if (ok)
				route = "win32u";
			else
				err = GetLastError ();
		}
	}

	// one event per registration, with everything about it (the compatibility fix shows as user32's error 87 and route win32u)
	KPLOG (LA_INPUT, LL_DEBUG, "input.raw.register", "usage_page=%u usage=%u flags=0x%x remove=%d target=0x%p ok=%d route=%s "
		"user32_err=%u win32u_err=%u", (unsigned)rid->usUsagePage, (unsigned)rid->usUsage, (unsigned)rid->dwFlags,
		(rid->dwFlags & RIDEV_REMOVE) != 0, (void *)rid->hwndTarget, ok != 0, route, (unsigned)err_user32, (unsigned)err);
	return ok;
}

/*
===========
IN_RawRegister

Asks for WM_INPUT from every mouse (HID generic desktop, usage 2) on the game window. Called when the game takes the
mouse, so raw packets only arrive while it wants them. If the registration fails, the cursor-centring path stays in use.
===========
*/
static void IN_RawRegister (void)
{
	RAWINPUTDEVICE	rid;

	raw_dx = raw_dy = 0;
	raw_abs_valid = false;

	if (raw_registered)
		return;

	rid.usUsagePage = 0x01;		// HID_USAGE_PAGE_GENERIC
	rid.usUsage = 0x02;			// HID_USAGE_GENERIC_MOUSE
	rid.dwFlags = 0;			// not RIDEV_NOLEGACY: the button and wheel messages keep working
	rid.hwndTarget = cl_hwnd;

	if (IN_RawRegisterDevice (&rid))
	{
		raw_registered = true;
		if (raw_failed)
			Com_Printf ("raw mouse input is available again\n");
		raw_failed = false;
	}
	else if (!raw_failed)
	{
		raw_failed = true;
		Com_Printf ("raw mouse input registration failed (error %d): using the cursor mouse path, Windows pointer settings apply\n", (int)GetLastError ());
	}
}

/*
===========
IN_RawUnregister
===========
*/
static void IN_RawUnregister (void)
{
	RAWINPUTDEVICE	rid;

	raw_dx = raw_dy = 0;
	if (!raw_registered)
		return;
	raw_registered = false;

	rid.usUsagePage = 0x01;
	rid.usUsage = 0x02;
	rid.dwFlags = RIDEV_REMOVE;
	rid.hwndTarget = NULL;		// required with RIDEV_REMOVE
	IN_RawRegisterDevice (&rid);
}

/*
===========
IN_RawInput

WM_INPUT: adds the packet's relative movement to the frame's total. Called from MainWndProc.
===========
*/
void IN_RawInput (HRAWINPUT hri)
{
	RAWINPUT	ri;
	UINT		size;
	LONG		dx, dy;

	raw_msgs++;
	size = sizeof (ri);
	if (GetRawInputData (hri, RID_INPUT, &ri, &size, sizeof (RAWINPUTHEADER)) == (UINT)-1)
	{
		raw_geterr = (int)GetLastError ();
		return;
	}
	if (ri.header.dwType != RIM_TYPEMOUSE || !mouseactive || ui_cursor_active || !raw_registered)
		return;

	if (ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)
	{
		// remote desktop, tablets and some virtual machines send absolute positions (0..65535 over the screen)
		LONG	ax, ay;

		ax = (LONG)((int64_t)ri.data.mouse.lLastX * GetSystemMetrics (SM_CXSCREEN) / 65535);
		ay = (LONG)((int64_t)ri.data.mouse.lLastY * GetSystemMetrics (SM_CYSCREEN) / 65535);
		if (raw_abs_valid)
		{
			dx = ax - raw_abs_x;
			dy = ay - raw_abs_y;
		}
		else
			dx = dy = 0;
		raw_abs_x = ax;
		raw_abs_y = ay;
		raw_abs_valid = true;
	}
	else
	{
		dx = ri.data.mouse.lLastX;
		dy = ri.data.mouse.lLastY;
	}

	raw_dx += dx;
	raw_dy += dy;
	raw_total_x += dx;
	raw_total_y += dy;
	raw_packets++;
}

/*
===========
IN_RawShutdown

The window is going away (vid_restart, quit): the registration goes with it.
===========
*/
void IN_RawShutdown (void)
{
	IN_RawUnregister ();
}

/*
===========
IN_Stats_f

Developer command: raw input counters and the exact view angles, for checking sensitivity * m_yaw * counts.
===========
*/
void IN_Stats_f (void)
{
	CURSORINFO	ci;
	int			level;

	// the game thread's own view of the cursor: the ShowCursor display count (read by undoing a ShowCursor call) and CURSOR_SHOWING
	level = ShowCursor (TRUE) - 1;
	ShowCursor (FALSE);
	ci.cbSize = sizeof (ci);
	if (!GetCursorInfo (&ci))
		ci.flags = 0;

	Com_Printf ("in_stats: raw %d failed %d active %d packets %u total %d %d viewangles %.4f %.4f %.4f sens %g m_yaw %g m_pitch %g interp %g msgs %u geterr %d cursorlevel %d showing %d\n",
		raw_registered, raw_failed, mouseactive, raw_packets, (int)raw_total_x, (int)raw_total_y,
		cl.viewangles[PITCH], cl.viewangles[YAW], cl.viewangles[ROLL], sensitivity->value, m_yaw->value, m_pitch->value, m_interpolate->value, raw_msgs, raw_geterr,
		level, (int)(ci.flags & CURSOR_SHOWING));
}

static void IN_ComputeClientScreenRect (RECT *out_rect)
{
	POINT	tl, br;
	RECT	cr;
	int		vx, vy, vw, vh;

	GetClientRect (cl_hwnd, &cr);
	tl.x = cr.left;  tl.y = cr.top;
	br.x = cr.right; br.y = cr.bottom;
	ClientToScreen (cl_hwnd, &tl);
	ClientToScreen (cl_hwnd, &br);
	out_rect->left = tl.x;  out_rect->top = tl.y;
	out_rect->right = br.x; out_rect->bottom = br.y;

	// stay inside the virtual desktop (the window may be on a monitor left of or below the primary one)
	vx = GetSystemMetrics (SM_XVIRTUALSCREEN);
	vy = GetSystemMetrics (SM_YVIRTUALSCREEN);
	vw = GetSystemMetrics (SM_CXVIRTUALSCREEN);
	vh = GetSystemMetrics (SM_CYVIRTUALSCREEN);

	if (out_rect->left < vx)
		out_rect->left = vx;
	if (out_rect->top < vy)
		out_rect->top = vy;
	if (out_rect->right > vx + vw)
		out_rect->right = vx + vw;
	if (out_rect->bottom > vy + vh)
		out_rect->bottom = vy + vh;
}

static qboolean IN_WantsUICursor (void)
{
	return (CL_Vote_IsMenuOpen () || CL_KPXMenu_IsOpen ()) ? true : false;
}

static qboolean IN_ReadWindowCursorPos (int *out_mx, int *out_my)
{
	POINT	pt;
	RECT	cr;
	int		mx, my;

	if (!cl_hwnd)
		return false;
	if (!GetCursorPos (&pt))
		return false;
	if (!ScreenToClient (cl_hwnd, &pt))
		return false;
	if (!GetClientRect (cl_hwnd, &cr) || cr.right <= 0 || cr.bottom <= 0)
		return false;

	mx = (int)((float)pt.x * (float)viddef.width / (float)cr.right);
	my = (int)((float)pt.y * (float)viddef.height / (float)cr.bottom);
	if (mx < 0) mx = 0;
	if (my < 0) my = 0;
	if (mx >= viddef.width) mx = viddef.width - 1;
	if (my >= viddef.height) my = viddef.height - 1;
	*out_mx = mx;
	*out_my = my;
	return true;
}

static void IN_SyncUICursorPos (void)
{
	int	mx, my;

	if (!ui_cursor_active || !IN_ReadWindowCursorPos (&mx, &my))
		return;
	CL_Vote_MousePos (mx, my);
	CL_KPXMenu_MousePos (mx, my);
}

static void IN_DeactivateUICursor (void)
{
	if (!ui_cursor_active)
		return;
	ui_cursor_active = false;
	ClipCursor (NULL);
	if (ui_cursor_hidden)
	{
		while (ShowCursor (TRUE) < 0)
			;
		ui_cursor_hidden = false;
	}
}

static void IN_ActivateUICursor (void)
{
	RECT		rect;
	qboolean	want_hidden;
	qboolean	was_gameplay;

	if (!mouseinitialized || !cl_hwnd)
		return;

	was_gameplay = (mouseactive && !ui_cursor_active) ? true : false;
	if (was_gameplay)
	{
		IN_RawUnregister ();
		mouse_oldbuttonstate = 0;
		raw_dx = raw_dy = 0;
		ReleaseCapture ();
	}

	IN_ComputeClientScreenRect (&rect);
	window_rect = rect;
	window_center_x = (window_rect.right + window_rect.left) / 2;
	window_center_y = (window_rect.top + window_rect.bottom) / 2;
	want_hidden = (Cvar_VariableValue ("vid_fullscreen") != 0.0f) ? true : false;

	if (!ui_cursor_active)
	{
		POINT	cur;

		ui_cursor_active = true;
		ui_clip_rect = rect;
		if (was_gameplay || !GetCursorPos (&cur)
			|| cur.x < rect.left || cur.x >= rect.right
			|| cur.y < rect.top || cur.y >= rect.bottom)
		{
			SetCursorPos (window_center_x, window_center_y);
		}
		ClipCursor (&rect);
		if (want_hidden)
		{
			while (ShowCursor (FALSE) >= 0)
				;
			ui_cursor_hidden = true;
		}
		else
		{
			while (ShowCursor (TRUE) < 0)
				;
			ui_cursor_hidden = false;
		}
	}
	else
	{
		if (rect.left != ui_clip_rect.left || rect.top != ui_clip_rect.top
			|| rect.right != ui_clip_rect.right || rect.bottom != ui_clip_rect.bottom)
		{
			ui_clip_rect = rect;
			ClipCursor (&rect);
		}
		if (want_hidden && !ui_cursor_hidden)
		{
			while (ShowCursor (FALSE) >= 0)
				;
			ui_cursor_hidden = true;
		}
		else if (!want_hidden && ui_cursor_hidden)
		{
			while (ShowCursor (TRUE) < 0)
				;
			ui_cursor_hidden = false;
		}
	}

	IN_SyncUICursorPos ();
}

static void IN_GrabGameplayMouse (void)
{
	if (!cl_hwnd)
		return;

	// the client area (the fullscreen window has no frame, so it is the whole window)
	IN_ComputeClientScreenRect (&window_rect);

	window_center_x = (window_rect.right + window_rect.left)/2;
	window_center_y = (window_rect.top + window_rect.bottom)/2;

	SetCursorPos (window_center_x, window_center_y);
	raw_dx = raw_dy = 0;

	/* Stock 1.21 / MH Patch v12 in_mouse parity: 0 = off, 1 = legacy Windows cursor-centering, 2 = Raw Input */
	if ((int)Cvar_VariableValue ("in_mouse") >= 2)
		IN_RawRegister ();
	else
		IN_RawUnregister ();

	Com_DPrintf ("IN_GrabMouse: cursor clipped to %ld,%ld-%ld,%ld\n", window_rect.left, window_rect.top, window_rect.right, window_rect.bottom);
	SetCapture ( cl_hwnd );
	ClipCursor (&window_rect);
	while (ShowCursor (FALSE) >= 0)
		;
}

/*
===========
IN_GrabMouse

Takes the mouse, or lets it go
===========
*/
void IN_GrabMouse (qboolean grab)
{
	if (!grab)
	{
		IN_DeactivateUICursor ();
		IN_RawUnregister ();
		mouse_oldbuttonstate = 0;
		raw_dx = raw_dy = 0;

		Com_DPrintf ("IN_GrabMouse: cursor released\n");
		ClipCursor (NULL);
		ReleaseCapture ();
		while (ShowCursor (TRUE) < 0)
			;
		return;
	}

	if (IN_WantsUICursor ())
	{
		IN_ActivateUICursor ();
		return;
	}

	if (ui_cursor_active)
		IN_DeactivateUICursor ();

	IN_GrabGameplayMouse ();
}

qboolean IN_IsMouseCaptured (void)
{
	return (mouseactive && !ui_cursor_active) ? true : false;
}

qboolean IN_IsUICursorActive (void)
{
	return ui_cursor_active;
}

qboolean IN_ShouldDrawCustomUICursor (void)
{
	return (ui_cursor_active && Cvar_VariableValue ("vid_fullscreen") != 0.0f) ? true : false;
}

qboolean IN_IsPrimaryMouseDown (void)
{
	int	vk = GetSystemMetrics (SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
	return ((GetAsyncKeyState (vk) & 0x8000) != 0) ? true : false;
}

void IN_SyncUICursorMode (void)
{
	raw_dx = raw_dy = 0;
	if (IN_WantsUICursor ())
	{
		if (mouseactive)
			IN_ActivateUICursor ();
		if (ui_cursor_active && (mouse_oldbuttonstate & 1) && !IN_IsPrimaryMouseDown ())
			IN_MouseEvent (mouse_oldbuttonstate & ~1);
	}
	else if (ui_cursor_active)
	{
		IN_DeactivateUICursor ();
		if (mouseactive)
			IN_GrabGameplayMouse ();
	}
}

void IN_ClearStates (void)
{
	raw_dx = raw_dy = 0;
	mouse_oldbuttonstate = 0;
	if (IN_WantsUICursor ())
	{
		if (mouseactive)
			IN_ActivateUICursor ();
	}
	else if (ui_cursor_active)
	{
		IN_DeactivateUICursor ();
		if (mouseactive)
			IN_GrabGameplayMouse ();
	}
}
/*
===========
IN_MouseEvent
===========
*/
void IN_MouseEvent (int mstate)
{
	int		i;

	if (!mouseinitialized)
		return;

	if (CL_KPXMenu_IsOpen () && !IN_IsMouseCaptured ())
	{
		int mx, my;
		if (IN_ReadWindowCursorPos (&mx, &my))
			CL_KPXMenu_MousePos (mx, my);
	}

// perform button actions
	for (i=0 ; i<MOUSE_BUTTONS ; i++)
	{
		int		key = i < 3 ? K_MOUSE1 + i : K_MOUSE4 + i - 3;	// K_MOUSE1 + 3 is K_JOY1

		if ( (mstate & (1<<i)) &&
			!(mouse_oldbuttonstate & (1<<i)) )
		{
			Key_Event (key, true, sys_msg_time);
		}

		if ( !(mstate & (1<<i)) &&
			(mouse_oldbuttonstate & (1<<i)) )
		{
				Key_Event (key, false, sys_msg_time);
		}
	}	
		
	mouse_oldbuttonstate = mstate;
}


/*
===========
IN_ReadMouse
===========
*/
qboolean IN_ReadMouse (int *mx, int *my)
{
	POINT		current_pos;
	qboolean	want_raw;

	if (IN_WantsUICursor ())
	{
		/* Mouse-enabled UI uses the native OS pointer (exact OS speed + acceleration)
		   confined to the game window via ClipCursor. */
		IN_ActivateUICursor ();
		return false;
	}
	if (ui_cursor_active)
	{
		IN_DeactivateUICursor ();
		IN_GrabGameplayMouse ();
		return false;
	}

	want_raw = ((int)Cvar_VariableValue ("in_mouse") >= 2) ? true : false;
	if (want_raw && !raw_registered && !raw_failed)
	{
		IN_RawRegister ();
		return false;
	}
	if (!want_raw && raw_registered)
	{
		IN_RawUnregister ();
		SetCursorPos (window_center_x, window_center_y);
		return false;
	}

	if (raw_registered)
	{
		/* Ablation 6a: Drain any fresh WM_INPUT packets queued right before building the frame
		 * so raw mouse deltas reflect the absolute latest post-sleep hardware state. */
		if (cl_hwnd)
		{
			MSG	msg;
			while (PeekMessage (&msg, cl_hwnd, WM_INPUT, WM_INPUT, PM_REMOVE))
			{
				DispatchMessage (&msg);
				perf_msgs++;
			}
		}
		// raw counts since the last command; the cursor is not moved (it is clipped to the window and hidden)
		*mx = raw_dx;
		*my = raw_dy;
		raw_dx = raw_dy = 0;
		return true;
	}

	// fallback: find mouse movement from the cursor's distance to the window centre
	if (!GetCursorPos (&current_pos))
		return false;

	*mx = current_pos.x - window_center_x;
	*my = current_pos.y - window_center_y;

	// force the mouse to the center, so there's room to move
	if (*mx || *my)
		SetCursorPos (window_center_x, window_center_y);
	return true;
}
