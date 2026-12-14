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
// in_win.c -- windows 95 mouse and joystick code
// 02/21/97 JCB Added extended DirectInput code to support external controllers.

#define KPLOG_AREA	LA_INPUT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "../client/client.h"
#include "../client/cl_vote.h"
#include "winquake.h"

extern	unsigned	sys_msg_time;

// joystick defines and variables
// where should defines be moved?
#define JOY_ABSOLUTE_AXIS	0x00000000		// control like a joystick
#define JOY_RELATIVE_AXIS	0x00000010		// control like a mouse, spinner, trackball
#define	JOY_MAX_AXES		6				// X, Y, Z, R, U, V
#define JOY_AXIS_X			0
#define JOY_AXIS_Y			1
#define JOY_AXIS_Z			2
#define JOY_AXIS_R			3
#define JOY_AXIS_U			4
#define JOY_AXIS_V			5

enum _ControlList
{
	AxisNada = 0, AxisForward, AxisLook, AxisSide, AxisTurn, AxisUp
};

DWORD	dwAxisFlags[JOY_MAX_AXES] =
{
	JOY_RETURNX, JOY_RETURNY, JOY_RETURNZ, JOY_RETURNR, JOY_RETURNU, JOY_RETURNV
};

DWORD	dwAxisMap[JOY_MAX_AXES];
DWORD	dwControlMap[JOY_MAX_AXES];
PDWORD	pdwRawValue[JOY_MAX_AXES];

cvar_t	*in_mouse;
static cvar_t	*in_statsframes;	// developer: print in_stats every N frames (a test script cannot queue commands behind a looping alias)
cvar_t	*in_joystick;


// none of these cvars are saved over a session
// this means that advanced controller configuration needs to be executed
// each time.  this avoids any problems with getting back to a default usage
// or when changing from one controller to another.  this way at least something
// works.
cvar_t	*joy_name;
cvar_t	*joy_advanced;
cvar_t	*joy_advaxisx;
cvar_t	*joy_advaxisy;
cvar_t	*joy_advaxisz;
cvar_t	*joy_advaxisr;
cvar_t	*joy_advaxisu;
cvar_t	*joy_advaxisv;
cvar_t	*joy_forwardthreshold;
cvar_t	*joy_sidethreshold;
cvar_t	*joy_pitchthreshold;
cvar_t	*joy_yawthreshold;
cvar_t	*cl_zoom_sens;		// KPX: FOV-scaled mouse sensitivity while zoomed (IN_MouseMove)
cvar_t	*joy_forwardsensitivity;
cvar_t	*joy_sidesensitivity;
cvar_t	*joy_pitchsensitivity;
cvar_t	*joy_yawsensitivity;
cvar_t	*joy_upthreshold;
cvar_t	*joy_upsensitivity;

qboolean	joy_avail, joy_advancedinit, joy_haspov;
DWORD		joy_oldbuttonstate, joy_oldpovstate;

int			joy_id;
DWORD		joy_flags;
DWORD		joy_numbuttons;

static JOYINFOEX	ji;

qboolean	in_appactive;

// forward-referenced functions
void IN_StartupJoystick (void);
void Joy_AdvancedUpdate_f (void);
void IN_JoyMove (usercmd_t *cmd);
static void IN_RawRegister (void);
static void IN_RawUnregister (void);

/*
============================================================

  MOUSE CONTROL

============================================================
*/

// mouse variables
cvar_t	*m_interpolate;		// IN_Init: Cvar_Get ("m_interpolate")

qboolean	mlooking;

void IN_MLookDown (void) { mlooking = true; }
void IN_MLookUp (void) {
mlooking = false;
if (!freelook->value && lookspring->value)
		IN_CenterView ();
}

int			mouse_buttons;
int			mouse_oldbuttonstate;
POINT		current_pos;
float		mouse_x, mouse_y, old_mouse_x, old_mouse_y;	// counts (fractions are kept: the m_interpolate average must not lose slow movement)
int			mx_accum, my_accum;

int			old_x, old_y;

qboolean	mouseactive;	// false when not focus app

qboolean	mouseinitialized;

// raw input : relative counts straight from the device, no Windows pointer speed or acceleration
static qboolean	raw_registered;		// RegisterRawInputDevices succeeded for the current window
static qboolean	raw_failed;			// it failed: the cursor-centring path is used instead (pointer settings apply there)
static LONG		raw_dx, raw_dy;		// counts accumulated since the last IN_MouseMove
static qboolean	raw_abs_valid;		// absolute devices (remote desktop, tablets): the last position
static LONG		raw_abs_x, raw_abs_y;
static unsigned	raw_total_x, raw_total_y, raw_packets;	// totals for in_stats (cast to int for the sign)
static unsigned	raw_msgs;			// WM_INPUT messages seen, and the last GetRawInputData error (diagnostics)
static int		raw_geterr;

int			window_center_x, window_center_y;
RECT		window_rect;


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
	if (ri.header.dwType != RIM_TYPEMOUSE || !mouseactive || !raw_registered)
		return;

	if (ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)
	{
		// remote desktop, tablets and some virtual machines send absolute positions (0..65535 over the screen)
		LONG	ax, ay;

		ax = (LONG)((__int64)ri.data.mouse.lLastX * GetSystemMetrics (SM_CXSCREEN) / 65535);
		ay = (LONG)((__int64)ri.data.mouse.lLastY * GetSystemMetrics (SM_CYSCREEN) / 65535);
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
static void IN_Stats_f (void)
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

static qboolean	ui_cursor_active = false;
static qboolean	ui_cursor_hidden = false;
static RECT		ui_clip_rect;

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
	return CL_Vote_IsMenuOpen () ? true : false;
}

static void IN_SyncUICursorPos (void)
{
	POINT	pt;
	RECT	cr;
	int		mx, my;

	if (!ui_cursor_active || !cl_hwnd)
		return;
	if (!GetCursorPos (&pt))
		return;
	if (!ScreenToClient (cl_hwnd, &pt))
		return;
	if (!GetClientRect (cl_hwnd, &cr) || cr.right <= 0 || cr.bottom <= 0)
		return;

	mx = (int)((float)pt.x * (float)viddef.width / (float)cr.right);
	my = (int)((float)pt.y * (float)viddef.height / (float)cr.bottom);
	if (mx < 0) mx = 0;
	if (my < 0) my = 0;
	if (mx >= viddef.width) mx = viddef.width - 1;
	if (my >= viddef.height) my = viddef.height - 1;
	CL_Vote_MousePos (mx, my);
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

	was_gameplay = mouseactive;
	if (mouseactive)
	{
		IN_RawUnregister ();
		mouseactive = false;
		mouse_oldbuttonstate = 0;
		raw_dx = raw_dy = 0;
		old_mouse_x = old_mouse_y = 0;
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

/*
===========
IN_ActivateMouse

Called when the window gains focus or changes in some way
===========
*/
void IN_ActivateMouse (void)
{
	if (!mouseinitialized)
		return;
	if (!in_mouse->value)
	{
		IN_DeactivateUICursor ();
		mouseactive = false;
		mouse_oldbuttonstate = 0;
		return;
	}
	if (ui_cursor_active)
		IN_DeactivateUICursor ();
	if (mouseactive)
		return;

	mouseactive = true;

	// the client area (the fullscreen window has no frame, so it is the whole window)
	IN_ComputeClientScreenRect (&window_rect);

	window_center_x = (window_rect.right + window_rect.left)/2;
	window_center_y = (window_rect.top + window_rect.bottom)/2;

	SetCursorPos (window_center_x, window_center_y);

	old_x = window_center_x;
	old_y = window_center_y;
	raw_dx = raw_dy = 0;
	old_mouse_x = old_mouse_y = 0;

	/* Stock 1.21 / MH Patch v12 in_mouse parity: 0 = off, 1 = legacy Windows cursor-centering, 2 = Raw Input */
	if ((int)in_mouse->value >= 2)
		IN_RawRegister ();
	else
		IN_RawUnregister ();

	Com_DPrintf ("IN_ActivateMouse: cursor clipped to %d,%d-%d,%d\n", window_rect.left, window_rect.top, window_rect.right, window_rect.bottom);
	SetCapture ( cl_hwnd );
	ClipCursor (&window_rect);
	while (ShowCursor (FALSE) >= 0)
		;
}


/*
===========
IN_DeactivateMouse

Called when the window loses focus
===========
*/
void IN_DeactivateMouse (void)
{
	if (!mouseinitialized)
		return;
	if (ui_cursor_active)
		IN_DeactivateUICursor ();
	if (!mouseactive)
		return;

	IN_RawUnregister ();

	mouseactive = false;
	mouse_oldbuttonstate = 0;

	Com_DPrintf ("IN_DeactivateMouse: cursor released\n");
	ClipCursor (NULL);
	ReleaseCapture ();
	while (ShowCursor (TRUE) < 0)
		;
}

qboolean IN_IsMouseCaptured (void)
{
	return mouseactive;
}

qboolean IN_IsUICursorActive (void)
{
	return ui_cursor_active;
}

qboolean IN_ShouldDrawCustomUICursor (void)
{
	return (ui_cursor_active && Cvar_VariableValue ("vid_fullscreen") != 0.0f) ? true : false;
}



/*
===========
IN_StartupMouse
===========
*/
void IN_StartupMouse (void)
{
	cvar_t		*cv;

	cv = Cvar_Get ("in_initmouse", "1", CVAR_NOSET);
	if ( !cv->value ) 
		return; 

	mouseinitialized = true;
	mouse_buttons = 5;		// MOUSE4 / MOUSE5 (XBUTTON1 / XBUTTON2) as the community patch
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

// perform button actions
	for (i=0 ; i<mouse_buttons ; i++)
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
IN_MouseMove
===========
*/
void IN_MouseMove (usercmd_t *cmd)
{
	int		mx, my;

	if (ui_cursor_active)
	{
		/* Mouse-enabled UI uses the native OS pointer (exact OS speed + acceleration)
		   confined to the game window via ClipCursor. */
		IN_SyncUICursorPos ();
		return;
	}

	if (!mouseactive)
		return;

	if (raw_registered)
	{
		// raw counts since the last command; the cursor is not moved (it is clipped to the window and hidden)
		mx = raw_dx;
		my = raw_dy;
		raw_dx = raw_dy = 0;
	}
	else
	{
		// fallback: find mouse movement from the cursor's distance to the window centre
		if (!GetCursorPos (&current_pos))
			return;

		mx = current_pos.x - window_center_x;
		my = current_pos.y - window_center_y;
	}

#if 0
	if (!mx && !my)
		return;
#endif

	if (CL_Vote_IsMenuOpen ())
	{
		/* Dedicated captured-cursor movement (fullscreen): bypass m_interpolate/viewangles
		   and scale raw counts by sensitivity inside CL_Vote_MouseDelta. */
		old_mouse_x = 0;
		old_mouse_y = 0;
		if (mx || my)
			CL_Vote_MouseDelta ((float)mx, (float)my);
		if (!raw_registered && (mx || my))
			SetCursorPos (window_center_x, window_center_y);
		return;
	}

	if (m_interpolate->value)
	{
		mouse_x = (mx + old_mouse_x) * 0.5f;
		mouse_y = (my + old_mouse_y) * 0.5f;
	}
	else
	{
		mouse_x = mx;
		mouse_y = my;
	}

	old_mouse_x = mx;
	old_mouse_y = my;

	mouse_x *= sensitivity->value;
	mouse_y *= sensitivity->value;

	// KPX cl_zoom_sens: while the game narrows the view (a zoom: player_state fov below the user's fov), turn by the same share of
	// the screen per mouse count: tan(fov/2) / tan(base_fov/2). The user's sensitivity is never rewritten (cl_parse.c drops a stuffed one)
	if (cl_zoom_sens && cl_zoom_sens->value && cls.state == ca_active && !cl.attractloop)
	{
		extern cvar_t	*fov;
		float			base = fov ? fov->value : 90.0f;
		float			cur = cl.frame.playerstate.fov;

		if (base < 1.0f) base = 1.0f;
		if (base > 179.0f) base = 179.0f;
		if (cur >= 1.0f && cur < base - 0.01f)
		{
			float	ratio = (float)(tan (cur * (M_PI / 360.0)) / tan (base * (M_PI / 360.0)));

			if (ratio < 0.02f) ratio = 0.02f;
			if (ratio > 1.0f) ratio = 1.0f;
			mouse_x *= ratio;
			mouse_y *= ratio;
		}
	}

	if (cl.attractloop)
	{
		extern int keydown[256];
		extern float cl_demo_look_angles[2];
		if (keydown[K_MOUSE1])
		{
			cl_demo_look_angles[1] -= m_yaw->value * mouse_x;
			cl_demo_look_angles[0] += m_pitch->value * mouse_y;
			if (cl_demo_look_angles[0] > 89.0f) cl_demo_look_angles[0] = 89.0f;
			if (cl_demo_look_angles[0] < -89.0f) cl_demo_look_angles[0] = -89.0f;
		}
		if (!raw_registered && (mx || my))
			SetCursorPos (window_center_x, window_center_y);
		return;
	}

// add mouse X/Y movement to cmd
	if ( (in_strafe.state & 1) || (lookstrafe->value && mlooking ))
		cmd->sidemove += m_side->value * mouse_x;
	else
		cl.viewangles[YAW] -= m_yaw->value * mouse_x;

	if ( (mlooking || freelook->value) && !(in_strafe.state & 1))
	{
		cl.viewangles[PITCH] += m_pitch->value * mouse_y;
	}
	else
	{
		cmd->forwardmove -= m_forward->value * mouse_y;
	}

	// fallback only: force the mouse to the center, so there's room to move
	if (!raw_registered && (mx || my))
		SetCursorPos (window_center_x, window_center_y);
}


/*
=========================================================================

VIEW CENTERING

=========================================================================
*/

cvar_t	*v_centermove;
cvar_t	*v_centerspeed;


/*
===========
IN_Init
===========
*/
void IN_Init (void)
{
	// mouse variables
	m_interpolate				= Cvar_Get ("m_interpolate",				"1",		0);
    in_mouse				= Cvar_Get ("in_mouse",					"1",		CVAR_ARCHIVE);
	in_statsframes			= Cvar_Get ("in_statsframes",			"0",		0);
	cl_zoom_sens			= Cvar_Get ("cl_zoom_sens",				"1",		CVAR_ARCHIVE);	// KPX client feature (kp_features.c)

	// joystick variables
	in_joystick				= Cvar_Get ("in_joystick",				"0",		CVAR_ARCHIVE);
	joy_name				= Cvar_Get ("joy_name",					"joystick",	0);
	joy_advanced			= Cvar_Get ("joy_advanced",				"0",		0);
	joy_advaxisx			= Cvar_Get ("joy_advaxisx",				"0",		0);
	joy_advaxisy			= Cvar_Get ("joy_advaxisy",				"0",		0);
	joy_advaxisz			= Cvar_Get ("joy_advaxisz",				"0",		0);
	joy_advaxisr			= Cvar_Get ("joy_advaxisr",				"0",		0);
	joy_advaxisu			= Cvar_Get ("joy_advaxisu",				"0",		0);
	joy_advaxisv			= Cvar_Get ("joy_advaxisv",				"0",		0);
	joy_forwardthreshold	= Cvar_Get ("joy_forwardthreshold",		"0.15",		0);
	joy_sidethreshold		= Cvar_Get ("joy_sidethreshold",		"0.15",		0);
	joy_upthreshold  		= Cvar_Get ("joy_upthreshold",			"0.15",		0);
	joy_pitchthreshold		= Cvar_Get ("joy_pitchthreshold",		"0.15",		0);
	joy_yawthreshold		= Cvar_Get ("joy_yawthreshold",			"0.15",		0);
	joy_forwardsensitivity	= Cvar_Get ("joy_forwardsensitivity",	"-1",		0);
	joy_sidesensitivity		= Cvar_Get ("joy_sidesensitivity",		"-1",		0);
	joy_upsensitivity		= Cvar_Get ("joy_upsensitivity",		"-1",		0);
	joy_pitchsensitivity	= Cvar_Get ("joy_pitchsensitivity",		"1",		0);
	joy_yawsensitivity		= Cvar_Get ("joy_yawsensitivity",		"-1",		0);

	// centering
	v_centermove			= Cvar_Get ("v_centermove",				"0.15",		0);
	v_centerspeed			= Cvar_Get ("v_centerspeed",			"500",		0);

	Cmd_AddCommand ("+mlook", IN_MLookDown);
	Cmd_AddCommand ("-mlook", IN_MLookUp);

	Cmd_AddCommand ("joy_advancedupdate", Joy_AdvancedUpdate_f);
	Cmd_AddCommand ("in_stats", IN_Stats_f);

	IN_StartupMouse ();
	IN_StartupJoystick ();
}

/*
===========
IN_Shutdown
===========
*/
void IN_Shutdown (void)
{
	IN_DeactivateMouse ();
}


/*
===========
IN_Activate

Called when the main window gains or loses focus.
The window may have been destroyed and recreated
between a deactivate and an activate.
===========
*/
void IN_Activate (qboolean active)
{
	in_appactive = active;
	if (!active)
		IN_DeactivateUICursor ();
	else if (ui_cursor_active)
		memset (&ui_clip_rect, 0, sizeof(ui_clip_rect));
	mouseactive = !active;		// force a new window check or turn off
}


/*
==================
IN_Frame

Called every frame, even if not generating commands
==================
*/
void IN_Frame (void)
{
	static int	statsn;

	if (in_statsframes && in_statsframes->value > 0 && ++statsn >= in_statsframes->value)
	{
		statsn = 0;
		IN_Stats_f ();
	}

	if (!mouseinitialized)
		return;

	if (in_mouse && in_mouse->modified)
	{
		in_mouse->modified = false;
		IN_DeactivateMouse ();
	}

	if (!in_mouse || !in_mouse->value || !in_appactive)
	{
		IN_DeactivateMouse ();
		return;
	}

	if (IN_WantsUICursor ())
	{
		IN_ActivateUICursor ();
		return;
	}
	if (ui_cursor_active)
		IN_DeactivateUICursor ();

	if ( !cl.refresh_prepped
		|| cls.key_dest == key_console
		|| cls.key_dest == key_menu)
	{
		// temporarily deactivate if in fullscreen
		if (Cvar_VariableValue ("vid_fullscreen") == 0)
		{
			IN_DeactivateMouse ();
			return;
		}
	}

	IN_ActivateMouse ();
}

/*
===========
IN_Move
===========
*/
void IN_Move (usercmd_t *cmd)
{
	IN_MouseMove (cmd);

	if (ActiveApp)
		IN_JoyMove (cmd);
}


/*
===================
IN_ClearStates
===================
*/
void IN_ClearStates (void)
{
	mx_accum = 0;
	my_accum = 0;
	raw_dx = raw_dy = 0;
	mouse_oldbuttonstate = 0;
}


/*
=========================================================================

JOYSTICK

=========================================================================
*/

/* 
=============== 
IN_StartupJoystick 
=============== 
*/  
void IN_StartupJoystick (void) 
{ 
	int			numdevs;
	JOYCAPS		jc;
	MMRESULT	mmr;
	cvar_t		*cv;

 	// assume no joystick
	joy_avail = false; 

	// abort startup if user requests no joystick
	cv = Cvar_Get ("in_initjoy", "1", CVAR_NOSET);
	if ( !cv->value ) 
		return; 
 
	// verify joystick driver is present
	if ((numdevs = joyGetNumDevs ()) == 0)
	{
//		Com_Printf ("\njoystick not found -- driver not present\n\n");
		return;
	}

	// cycle through the joystick ids for the first valid one
	for (joy_id=0 ; joy_id<numdevs ; joy_id++)
	{
		memset (&ji, 0, sizeof(ji));
		ji.dwSize = sizeof(ji);
		ji.dwFlags = JOY_RETURNCENTERED;

		if ((mmr = joyGetPosEx (joy_id, &ji)) == JOYERR_NOERROR)
			break;
	} 

	// abort startup if we didn't find a valid joystick
	if (mmr != JOYERR_NOERROR)
	{
		Com_DPrintf ("\njoystick not found -- no valid joysticks (%x)\n\n", mmr);
		return;
	}

	// get the capabilities of the selected joystick
	// abort startup if command fails
	memset (&jc, 0, sizeof(jc));
	if ((mmr = joyGetDevCaps (joy_id, &jc, sizeof(jc))) != JOYERR_NOERROR)
	{
		Com_DPrintf ("\njoystick not found -- invalid joystick capabilities (%x)\n\n", mmr); 
		return;
	}

	// save the joystick's number of buttons and POV status
	joy_numbuttons = jc.wNumButtons;
	joy_haspov = jc.wCaps & JOYCAPS_HASPOV;

	// old button and POV states default to no buttons pressed
	joy_oldbuttonstate = joy_oldpovstate = 0;

	// mark the joystick as available and advanced initialization not completed
	// this is needed as cvars are not available during initialization

	joy_avail = true; 
	joy_advancedinit = false;

	Com_Printf ("\njoystick detected\n\n"); 
}


/*
===========
RawValuePointer
===========
*/
PDWORD RawValuePointer (int axis)
{
	switch (axis)
	{
	case JOY_AXIS_X:
		return &ji.dwXpos;
	case JOY_AXIS_Y:
		return &ji.dwYpos;
	case JOY_AXIS_Z:
		return &ji.dwZpos;
	case JOY_AXIS_R:
		return &ji.dwRpos;
	case JOY_AXIS_U:
		return &ji.dwUpos;
	case JOY_AXIS_V:
		return &ji.dwVpos;
	}
}


/*
===========
Joy_AdvancedUpdate_f
===========
*/
void Joy_AdvancedUpdate_f (void)
{

	// called once by IN_ReadJoystick and by user whenever an update is needed
	// cvars are now available
	int	i;
	DWORD dwTemp;

	// initialize all the maps
	for (i = 0; i < JOY_MAX_AXES; i++)
	{
		dwAxisMap[i] = AxisNada;
		dwControlMap[i] = JOY_ABSOLUTE_AXIS;
		pdwRawValue[i] = RawValuePointer(i);
	}

	if( joy_advanced->value == 0.0)
	{
		// default joystick initialization
		// 2 axes only with joystick control
		dwAxisMap[JOY_AXIS_X] = AxisTurn;
		// dwControlMap[JOY_AXIS_X] = JOY_ABSOLUTE_AXIS;
		dwAxisMap[JOY_AXIS_Y] = AxisForward;
		// dwControlMap[JOY_AXIS_Y] = JOY_ABSOLUTE_AXIS;
	}
	else
	{
		if (strcmp (joy_name->string, "joystick") != 0)
		{
			// notify user of advanced controller
			Com_Printf ("\n%s configured\n\n", joy_name->string);
		}

		// advanced initialization here
		// data supplied by user via joy_axisn cvars
		dwTemp = (DWORD) joy_advaxisx->value;
		dwAxisMap[JOY_AXIS_X] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_X] = dwTemp & JOY_RELATIVE_AXIS;
		dwTemp = (DWORD) joy_advaxisy->value;
		dwAxisMap[JOY_AXIS_Y] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_Y] = dwTemp & JOY_RELATIVE_AXIS;
		dwTemp = (DWORD) joy_advaxisz->value;
		dwAxisMap[JOY_AXIS_Z] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_Z] = dwTemp & JOY_RELATIVE_AXIS;
		dwTemp = (DWORD) joy_advaxisr->value;
		dwAxisMap[JOY_AXIS_R] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_R] = dwTemp & JOY_RELATIVE_AXIS;
		dwTemp = (DWORD) joy_advaxisu->value;
		dwAxisMap[JOY_AXIS_U] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_U] = dwTemp & JOY_RELATIVE_AXIS;
		dwTemp = (DWORD) joy_advaxisv->value;
		dwAxisMap[JOY_AXIS_V] = dwTemp & 0x0000000f;
		dwControlMap[JOY_AXIS_V] = dwTemp & JOY_RELATIVE_AXIS;
	}

	// compute the axes to collect from DirectInput
	joy_flags = JOY_RETURNCENTERED | JOY_RETURNBUTTONS | JOY_RETURNPOV;
	for (i = 0; i < JOY_MAX_AXES; i++)
	{
		if (dwAxisMap[i] != AxisNada)
		{
			joy_flags |= dwAxisFlags[i];
		}
	}
}


/*
===========
IN_Commands
===========
*/
void IN_Commands (void)
{
	int		i, key_index;
	DWORD	buttonstate, povstate;

	if (!joy_avail)
	{
		return;
	}

	
	// loop through the joystick buttons
	// key a joystick event or auxillary event for higher number buttons for each state change
	buttonstate = ji.dwButtons;
	for (i=0 ; i < joy_numbuttons ; i++)
	{
		if ( (buttonstate & (1<<i)) && !(joy_oldbuttonstate & (1<<i)) )
		{
			key_index = (i < 4) ? K_JOY1 : K_AUX1;
			Key_Event (key_index + i, true, 0);
		}

		if ( !(buttonstate & (1<<i)) && (joy_oldbuttonstate & (1<<i)) )
		{
			key_index = (i < 4) ? K_JOY1 : K_AUX1;
			Key_Event (key_index + i, false, 0);
		}
	}
	joy_oldbuttonstate = buttonstate;

	if (joy_haspov)
	{
		// convert POV information into 4 bits of state information
		// this avoids any potential problems related to moving from one
		// direction to another without going through the center position
		povstate = 0;
		if(ji.dwPOV != JOY_POVCENTERED)
		{
			if (ji.dwPOV == JOY_POVFORWARD)
				povstate |= 0x01;
			if (ji.dwPOV == JOY_POVRIGHT)
				povstate |= 0x02;
			if (ji.dwPOV == JOY_POVBACKWARD)
				povstate |= 0x04;
			if (ji.dwPOV == JOY_POVLEFT)
				povstate |= 0x08;
		}
		// determine which bits have changed and key an auxillary event for each change
		for (i=0 ; i < 4 ; i++)
		{
			if ( (povstate & (1<<i)) && !(joy_oldpovstate & (1<<i)) )
			{
				Key_Event (K_AUX29 + i, true, 0);
			}

			if ( !(povstate & (1<<i)) && (joy_oldpovstate & (1<<i)) )
			{
				Key_Event (K_AUX29 + i, false, 0);
			}
		}
		joy_oldpovstate = povstate;
	}
}


/* 
=============== 
IN_ReadJoystick
=============== 
*/  
qboolean IN_ReadJoystick (void)
{

	memset (&ji, 0, sizeof(ji));
	ji.dwSize = sizeof(ji);
	ji.dwFlags = joy_flags;

	if (joyGetPosEx (joy_id, &ji) == JOYERR_NOERROR)
	{
		return true;
	}
	else
	{
		// read error occurred
		// turning off the joystick seems too harsh for 1 read error,\
		// but what should be done?
		// Com_Printf ("IN_ReadJoystick: no response\n");
		// joy_avail = false;
		return false;
	}
}


/*
===========
IN_JoyMove
===========
*/
void IN_JoyMove (usercmd_t *cmd)
{
	float	speed, aspeed;
	float	fAxisValue;
	int		i;

	// complete initialization if first time in
	// this is needed as cvars are not available at initialization time
	if( joy_advancedinit != true )
	{
		Joy_AdvancedUpdate_f();
		joy_advancedinit = true;
	}

	// verify joystick is available and that the user wants to use it
	if (!joy_avail || !in_joystick->value)
	{
		return; 
	}
 
	// collect the joystick data, if possible
	if (IN_ReadJoystick () != true)
	{
		return;
	}

	if ( (in_speed.state & 1) ^ (int)cl_run->value)
		speed = 2;
	else
		speed = 1;
	aspeed = speed * cls.frametime;

	// loop through the axes
	for (i = 0; i < JOY_MAX_AXES; i++)
	{
		// get the floating point zero-centered, potentially-inverted data for the current axis
		fAxisValue = (float) *pdwRawValue[i];
		// move centerpoint to zero
		fAxisValue -= 32768.0;

		// convert range from -32768..32767 to -1..1 
		fAxisValue /= 32768.0;

		switch (dwAxisMap[i])
		{
		case AxisForward:
			if ((joy_advanced->value == 0.0) && mlooking)
			{
				// user wants forward control to become look control
				if (fabs(fAxisValue) > joy_pitchthreshold->value)
				{		
					// if mouse invert is on, invert the joystick pitch value
					// only absolute control support here (joy_advanced is false)
					if (m_pitch->value < 0.0)
					{
						cl.viewangles[PITCH] -= (fAxisValue * joy_pitchsensitivity->value) * aspeed * cl_pitchspeed->value;
					}
					else
					{
						cl.viewangles[PITCH] += (fAxisValue * joy_pitchsensitivity->value) * aspeed * cl_pitchspeed->value;
					}
				}
			}
			else
			{
				// user wants forward control to be forward control
				if (fabs(fAxisValue) > joy_forwardthreshold->value)
				{
					cmd->forwardmove += (fAxisValue * joy_forwardsensitivity->value) * speed * cl_forwardspeed->value;
				}
			}
			break;

		case AxisSide:
			if (fabs(fAxisValue) > joy_sidethreshold->value)
			{
				cmd->sidemove += (fAxisValue * joy_sidesensitivity->value) * speed * cl_sidespeed->value;
			}
			break;

		case AxisUp:
			if (fabs(fAxisValue) > joy_upthreshold->value)
			{
				cmd->upmove += (fAxisValue * joy_upsensitivity->value) * speed * cl_upspeed->value;
			}
			break;

		case AxisTurn:
			if ((in_strafe.state & 1) || (lookstrafe->value && mlooking))
			{
				// user wants turn control to become side control
				if (fabs(fAxisValue) > joy_sidethreshold->value)
				{
					cmd->sidemove -= (fAxisValue * joy_sidesensitivity->value) * speed * cl_sidespeed->value;
				}
			}
			else
			{
				// user wants turn control to be turn control
				if (fabs(fAxisValue) > joy_yawthreshold->value)
				{
					if(dwControlMap[i] == JOY_ABSOLUTE_AXIS)
					{
						cl.viewangles[YAW] += (fAxisValue * joy_yawsensitivity->value) * aspeed * cl_yawspeed->value;
					}
					else
					{
						cl.viewangles[YAW] += (fAxisValue * joy_yawsensitivity->value) * speed * 180.0;
					}

				}
			}
			break;

		case AxisLook:
			if (mlooking)
			{
				if (fabs(fAxisValue) > joy_pitchthreshold->value)
				{
					// pitch movement detected and pitch movement desired by user
					if(dwControlMap[i] == JOY_ABSOLUTE_AXIS)
					{
						cl.viewangles[PITCH] += (fAxisValue * joy_pitchsensitivity->value) * aspeed * cl_pitchspeed->value;
					}
					else
					{
						cl.viewangles[PITCH] += (fAxisValue * joy_pitchsensitivity->value) * speed * 180.0;
					}
				}
			}
			break;

		default:
			break;
		}
	}
}

