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
// in_main.c -- the mouse on every platform: when the game takes it, and its movement

#define KPLOG_AREA	LA_INPUT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_vote.h"
#include "cl_kpxmenu.h"
#include "cl_vr.h"

static cvar_t	*in_mouse;
static cvar_t	*in_statsframes;	// developer: print in_stats every N frames (a test script cannot queue commands behind a looping alias)
static cvar_t	*cl_zoom_sens;		// KPX: FOV-scaled mouse sensitivity while zoomed (IN_MouseMove)
cvar_t	*in_joystick;
cvar_t	*m_interpolate;

qboolean	mlooking;
qboolean	mouseactive;	// false when not focus app
qboolean	mouseinitialized;

static qboolean	in_appactive;
static qboolean	in_focus_known;
static float	old_mouse_x, old_mouse_y;	// counts (fractions are kept: the m_interpolate average must not lose slow movement)

static void IN_MLookDown (void) { mlooking = true; }
static void IN_MLookUp (void)
{
	mlooking = false;
	if (!freelook->value && lookspring->value)
		IN_CenterView ();
}

/*
===========
IN_Init
===========
*/
void IN_Init (void)
{
	// mouse variables (Ablation 6a: zero-latency raw default "0" in Patched/Full KPX; Vanilla preset sets "1")
	m_interpolate			= Cvar_Get ("m_interpolate",			"0",		CVAR_ARCHIVE);
	in_mouse				= Cvar_Get ("in_mouse",					"2",		CVAR_ARCHIVE);
	in_statsframes			= Cvar_Get ("in_statsframes",			"0",		0);
	cl_zoom_sens			= Cvar_Get ("cl_zoom_sens",				"1",		CVAR_ARCHIVE);	// KPX client feature (kp_features.c)

	in_joystick				= Cvar_Get ("in_joystick",				"0",		CVAR_ARCHIVE);

	// centering
	Cvar_Get ("v_centermove",	"0.15",	0);
	Cvar_Get ("v_centerspeed",	"500",	0);

	Cmd_AddCommand ("+mlook", IN_MLookDown);
	Cmd_AddCommand ("-mlook", IN_MLookUp);

	Cmd_AddCommand ("in_stats", IN_Stats_f);

	mouseinitialized = Cvar_Get ("in_initmouse", "1", CVAR_NOSET)->value != 0;
	IN_StartupJoystick ();
}

/*
===========
IN_ActivateMouse

Called when the window gains focus or changes in some way
===========
*/
static void IN_ActivateMouse (void)
{
	if (!mouseinitialized)
		return;
	if (!in_mouse->value)
	{
		mouseactive = false;
		return;
	}
	if (mouseactive)
		return;

	mouseactive = true;
	IN_GrabMouse (true);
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
	if (!mouseactive)
		return;

	mouseactive = false;
	IN_GrabMouse (false);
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
	in_focus_known = true;
	in_appactive = active;
	mouseactive = !active;		// force a new window check or turn off
}

qboolean IN_IsAppActive (void)
{
	return (!in_focus_known || in_appactive) ? true : false;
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

	if (!in_mouse || !in_mouse->value || !in_appactive || in_script->value)
	{
		IN_DeactivateMouse ();
		return;
	}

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
	if (IN_IsUICursorActive () || CL_Vote_IsMenuOpen () || CL_KPXMenu_IsOpen ())
		IN_SyncUICursorMode ();
}

/*
===========
IN_MouseMove
===========
*/
static void IN_MouseMove (usercmd_t *cmd)
{
	int		mx, my;
	float	mouse_x, mouse_y;

	if (!mouseactive)
		return;

	if (!IN_ReadMouse (&mx, &my))
		return;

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

	if (cl.attractloop && !CL_ViewDragging ())
	{
		extern int		keydown[256];
		extern float	cl_demo_look_angles[2];

		if (keydown[K_MOUSE1])
		{
			cl_demo_look_angles[1] -= m_yaw->value * mouse_x;
			cl_demo_look_angles[0] += m_pitch->value * mouse_y;
			if (cl_demo_look_angles[0] > 89.0f) cl_demo_look_angles[0] = 89.0f;
			if (cl_demo_look_angles[0] < -89.0f) cl_demo_look_angles[0] = -89.0f;
		}
		return;
	}

// add mouse X/Y movement to cmd
	if (CL_VR_IsActive ())
	{
		float dyaw = 0.0f, dpitch = 0.0f;

		if ( (in_strafe.state & 1) || (lookstrafe->value && mlooking ))
			cmd->sidemove += m_side->value * mouse_x;
		else
			dyaw = -m_yaw->value * mouse_x;

		if ( (mlooking || freelook->value) && !(in_strafe.state & 1) )
			dpitch = m_pitch->value * mouse_y;
		else
			cmd->forwardmove -= m_forward->value * mouse_y;

		if (dyaw != 0.0f || dpitch != 0.0f)
			CL_VR_AddMouseLook (dyaw, dpitch);
		return;
	}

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
}

/*
===========
IN_Move
===========
*/
void IN_Move (usercmd_t *cmd)
{
	IN_MouseMove (cmd);

	if (in_appactive)
		IN_JoyMove (cmd);
}
