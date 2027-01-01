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
// cl.input.c  -- builds an intended movement command to send to the server

#define KPLOG_AREA	LA_INPUT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_vr.h"
#include "cl_movecore.h"
#include "cl_kpx_fx.h"
#include "../qcommon/kp_svopts.h"

/* Data of this file */
float	deadcam_last_angles[3] = {-999, -999, -999};	// the lagged view angles
int	cl_basemove_cmd[4];			// the first part of the usercmd CL_BaseMove just built (CL_ClampPitch reads its sidemove, the steering of the vehicle)
float	deadcam_last_frametime = 0;	// the last frametime
float	deadcam_last_delta[3] = {0, 0, 0};	// the last per-frame angle change
float	deadcam_last_delta2[3] = {0, 0, 0};	// the change of that change
kbutton_t	in_activate;
int	in_left_down;				// 0/1 copies of the left / right / move left / move right button state
int	in_moveleft_down;
int	in_moveright_down;
int	in_right_down;

cvar_t	*cl_nodelta;

unsigned	frame_msec;
unsigned	old_sys_frame_time;

#define SCRIPT_TIME0	10000		// above the 100 ms KeyDown backdates an untimed key

static unsigned	script_time = SCRIPT_TIME0;

/*
===============
CL_InputTime

The time held keys are counted by: the frame time, or with in_script and fixedtime a clock that gains fixedtime
milliseconds per client frame
===============
*/
static unsigned CL_InputTime (void)
{
	if (in_script->value && fixedtime->value > 0)
		return script_time;
	return sys_frame_time;
}

/*
===============
CL_ScriptFrame

A client frame starts: moves the in_script clock on one frame
===============
*/
void CL_ScriptFrame (void)
{
	if (fixedtime->value > 0)
		script_time += (int)fixedtime->value;
}

/*
===============================================================================

KEY BUTTONS

Continuous button event tracking is complicated by the fact that two different
input sources (say, mouse button 1 and the control key) can both press the
same button, but the button should only be released when both of the
pressing key have been released.

When a key event issues a button command (+forward, +attack, etc), it appends
its key number as a parameter to the command so it can be matched up with
the release.

state bit 0 is the current state of the key
state bit 1 is edge triggered on the up to down transition
state bit 2 is edge triggered on the down to up transition


Key_Event (int key, qboolean down, unsigned time);

  +mlook src time

===============================================================================
*/


kbutton_t	in_klook;
kbutton_t	in_left, in_right, in_forward, in_back;
kbutton_t	in_lookup, in_lookdown, in_moveleft, in_moveright;
kbutton_t	in_strafe, in_speed, in_use, in_attack;
kbutton_t	in_up, in_down;

static cl_jump_latch_t	cl_jump_latch;

static qboolean			cl_subtick_pending;
static int				cl_subtick_render_frame;
static short			cl_subtick_render_offset_ms;
static unsigned short	cl_subtick_frac_q16;
static float			cl_subtick_pitch;
static float			cl_subtick_yaw;

int			in_impulse;

void CL_Input_ResetPhysics (void)
{
	CL_JumpLatch_Reset (&cl_jump_latch);
	cl_subtick_pending = false;
}

void CL_Input_ClearActivate (void)
{
	memset (&in_activate, 0, sizeof(in_activate));
}

void CL_Input_OnPredictedJump (void)
{
	CL_JumpLatch_OnJumpTaken (&cl_jump_latch);
}

qboolean CL_Input_JumpLatchActive (void)
{
	return CL_JumpLatch_Active (&cl_jump_latch) ? true : false;
}


void KeyDown (kbutton_t *b)
{
	int		k;
	char	*c;
	
	c = Cmd_Argv(1);
	if (c[0])
		k = atoi(c);
	else
		k = -1;		// typed manually at the console for continuous down

	if (k == b->down[0] || k == b->down[1])
		return;		// repeating key
	
	if (!b->down[0])
		b->down[0] = k;
	else if (!b->down[1])
		b->down[1] = k;
	else
	{
		Com_Printf ("Three keys down for a button!\n");
		return;
	}
	
	if (b->state & 1)
		return;		// still down

	// save timestamp
	c = Cmd_Argv(2);
	b->downtime = atoi(c);
	if (!b->downtime)
		b->downtime = CL_InputTime () - 100;

	b->state |= 1 + 2;	// down + impulse down
}

void KeyUp (kbutton_t *b)
{
	int		k;
	char	*c;
	unsigned	uptime;

	c = Cmd_Argv(1);
	if (c[0])
		k = atoi(c);
	else
	{ // typed manually at the console, assume for unsticking, so clear all
		b->down[0] = b->down[1] = 0;
		b->state = 4;	// impulse up
		return;
	}

	if (b->down[0] == k)
		b->down[0] = 0;
	else if (b->down[1] == k)
		b->down[1] = 0;
	else
		return;		// key up without coresponding down (menu pass through)
	if (b->down[0] || b->down[1])
		return;		// some other key is still holding it down

	if (!(b->state & 1))
		return;		// still up (this should not happen)

	// save timestamp
	c = Cmd_Argv(2);
	uptime = atoi(c);
	if (uptime)
		b->msec += uptime - b->downtime;
	else
		b->msec += 10;

	b->state &= ~1;		// now up
	b->state |= 4; 		// impulse up
}

void IN_KLookDown (void) {KeyDown(&in_klook);}
void IN_KLookUp (void) {KeyUp(&in_klook);}
void IN_UpDown(void)
{
	int was_down = (in_up.state & 1);
	KeyDown(&in_up);
	if (!was_down && (in_up.state & 1))
		CL_JumpLatch_OnDown (&cl_jump_latch);
}
void IN_UpUp(void)
{
	int was_down = (in_up.state & 1);
	KeyUp(&in_up);
	if (was_down && !(in_up.state & 1))
		CL_JumpLatch_OnUp (&cl_jump_latch);
}
void IN_DownDown(void)
{
	KeyDown(&in_down);
	CL_JumpLatch_OnCrouchDown (&cl_jump_latch);
}
void IN_DownUp(void) {KeyUp(&in_down);}
void IN_LeftDown(void) {KeyDown(&in_left);}
void IN_LeftUp(void) {KeyUp(&in_left);}
void IN_RightDown(void) {KeyDown(&in_right);}
void IN_RightUp(void) {KeyUp(&in_right);}
void IN_ForwardDown(void) {KeyDown(&in_forward);}
void IN_ForwardUp(void) {KeyUp(&in_forward);}
void IN_BackDown(void) {KeyDown(&in_back);}
void IN_BackUp(void) {KeyUp(&in_back);}
void IN_LookupDown(void) {KeyDown(&in_lookup);}
void IN_LookupUp(void) {KeyUp(&in_lookup);}
void IN_LookdownDown(void) {KeyDown(&in_lookdown);}
void IN_LookdownUp(void) {KeyUp(&in_lookdown);}
void IN_MoveleftDown(void) {KeyDown(&in_moveleft);}
void IN_MoveleftUp(void) {KeyUp(&in_moveleft);}
void IN_MoverightDown(void) {KeyDown(&in_moveright);}
void IN_MoverightUp(void) {KeyUp(&in_moveright);}

void IN_SpeedDown(void) {KeyDown(&in_speed);}
void IN_SpeedUp(void) {KeyUp(&in_speed);}
void IN_StrafeDown(void) {KeyDown(&in_strafe);}
void IN_StrafeUp(void) {KeyUp(&in_strafe);}

void CL_RecordSubtickFire (void)
{
	float frac;
	int ofs;

	if (cls.state != ca_active || !cl.frame.valid)
		return;
	cl_subtick_pending = true;
	cl_subtick_render_frame = cl.frame.serverframe;
	ofs = CL_CurrentRenderOffsetMs ();
	if (ofs < -30000) ofs = -30000;
	else if (ofs > 30000) ofs = 30000;
	cl_subtick_render_offset_ms = (short)ofs;
	frac = CL_PhysSched_StepFrac ();
	if (frac < 0.0f) frac = 0.0f;
	else if (frac > 0.99998f) frac = 0.99998f;
	cl_subtick_frac_q16 = (unsigned short)(frac * 65536.0f);
	cl_subtick_pitch = cl.viewangles[PITCH];
	cl_subtick_yaw = cl.viewangles[YAW];
}

unsigned int CL_AckedCmdSeq (int ack_pkt)
{
	int p;

	for (p = ack_pkt; p >= ack_pkt - 16 && p > 0; p--)
	{
		int slot = p & (CMD_BACKUP - 1);
		if (cl.pkt_seq_tag[slot] == p)
		{
			cl.last_acked_cmd_seq = cl.pkt_newest_cmd_seq[slot];
			cl.has_acked_cmd_seq = true;
			return cl.last_acked_cmd_seq;
		}
	}
	if (cl.has_acked_cmd_seq)
		return cl.last_acked_cmd_seq;
	if (cl.cmds_sent_on_map > 0)
		return cl.first_cmd_seq - 1u;
	return (unsigned int)ack_pkt;
}

void IN_AttackDown(void) {KeyDown(&in_attack); CL_RecordSubtickFire (); CL_NetStats_FirePressed (false);}	// net.shot (cl_netstats.c)
void IN_AttackUp(void) {KeyUp(&in_attack);}

void IN_UseDown (void) {KeyDown(&in_use);}
void IN_UseUp (void) {KeyUp(&in_use);}

void IN_ActivateDown (void)
{
	/*
	 * Only track held BUTTON_ACTIVATE state when invoked from a real key bind
	 * ("+activate <keynum> <time>") that will receive a matching "-activate <keynum>"
	 * on key-up. Combined binds like `bind r "reload; +activate"`, aliases, and
	 * console taps pass no keynum; calling KeyDown() would latch down[0] = -1
	 * permanently and keep BUTTON_ACTIVATE stuck ON for the rest of the session.
	 */
	if (Cmd_Argv(1)[0] != '\0')
		KeyDown (&in_activate);
	if (cls.state == ca_active)
	{
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message, "+activate");
	}
}

void IN_ActivateUp (void)
{
	KeyUp (&in_activate);
}

void IN_KickDown (void)
{
	if (cls.state == ca_active && CL_KPX_IsCrashMode () && KP_OptEnabled ("crash_kick"))
	{
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message, "+kick");
	}
}

void IN_KickUp (void)
{
}

void IN_QuickNadeDown (void)
{
	if (cls.state == ca_active && CL_KPX_IsCrashMode ())
	{
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message, "quicknade");
	}
}

void IN_QuickNadeUp (void)
{
}

void IN_Impulse (void) {in_impulse=atoi(Cmd_Argv(1));}

/*
===============
CL_KeyState

Returns the fraction of the frame that the key was down
===============
*/
float CL_KeyState (kbutton_t *key)
{
	float		val;
	int			msec;
	unsigned	now = CL_InputTime ();

	key->state &= 1;		// clear impulses

	msec = key->msec;
	key->msec = 0;

	if (key->state)
	{	// still down
		msec += now - key->downtime;
		key->downtime = now;
	}

#if 0
	if (msec)
	{
		Com_Printf ("%i ", msec);
	}
#endif

	val = (float)msec / frame_msec;
	if (val < 0)
		val = 0;
	if (val > 1)
		val = 1;

	return val;
}




//==========================================================================

cvar_t	*cl_upspeed;
cvar_t	*cl_forwardspeed;
cvar_t	*cl_sidespeed;

cvar_t	*cl_yawspeed;
cvar_t	*cl_pitchspeed;

cvar_t	*cl_run;

cvar_t	*cl_anglespeedkey;


/*
================
CL_AdjustAngles

Moves the local angle positions
================
*/
void CL_AdjustAngles (void)
{
	float	speed;
	float	up, down;
	
	if (in_speed.state & 1)
		speed = cls.frametime * cl_anglespeedkey->value;
	else
		speed = cls.frametime;

	in_left_down = in_left.state & 1;
	in_right_down = in_right.state & 1;
	in_moveleft_down = in_moveleft.state & 1;
	in_moveright_down = in_moveright.state & 1;

	if (!(in_strafe.state & 1))
	{
		float dyaw = -CL_KeyState (&in_right)*cl_yawspeed->value*speed
		             + CL_KeyState (&in_left)*speed*cl_yawspeed->value;
		if (cl.frame.playerstate.pmove.pm_type == PM_BIKE)
		{
			dyaw -= (in_moveright.state & 1)*speed*cl_yawspeed->value;
			dyaw += (in_moveleft.state & 1)*speed*cl_yawspeed->value;
		}
		if (CL_VR_IsActive ())
		{
			if (dyaw != 0.0f)
				CL_VR_AddMouseLook (dyaw, 0.0f);
		}
		else
		{
			cl.viewangles[YAW] += dyaw;
		}
	}
	if (in_klook.state & 1)
	{
		cl.viewangles[PITCH] -= CL_KeyState (&in_forward)*cl_pitchspeed->value*speed;
		cl.viewangles[PITCH] += CL_KeyState (&in_back)*cl_pitchspeed->value*speed;
	}
	
	up = CL_KeyState (&in_lookup);
	down = CL_KeyState(&in_lookdown);
	
	cl.viewangles[PITCH] -= speed*up*cl_pitchspeed->value;
	cl.viewangles[PITCH] += down*speed*cl_pitchspeed->value;
}

/*
================
CL_MoveSettings

Clears in and fills in what does not depend on how long the keys were held: the modifier keys and the speeds
================
*/
static void CL_MoveSettings (movein_t *in)
{
	memset (in, 0, sizeof(*in));
	in->strafe = (in_strafe.state & 1) != 0;
	in->klook = (in_klook.state & 1) != 0;
	in->run = ((in_speed.state & 1) ^ (int)(cl_run->value)) != 0;
	in->forwardspeed = cl_forwardspeed->value;
	in->sidespeed = cl_sidespeed->value;
	in->upspeed = cl_upspeed->value;
}

/*
================
CL_BaseMove

Send the intended movement message to the server
================
*/
void CL_BaseMove (usercmd_t *cmd)
{
	movein_t	in;

	CL_AdjustAngles ();

	memset (cmd, 0, sizeof(*cmd));

	VectorCopy (cl.viewangles, cmd->angles);

	// the keys' parts of the frame. CL_KeyState takes the time it reports, so each key is read once per command, and only
	// where it moves: left / right turn without strafe and forward / back look with klook (CL_AdjustAngles read those)
	CL_MoveSettings (&in);
	if (in.strafe)
	{
		in.right = CL_KeyState (&in_right);
		in.left = CL_KeyState (&in_left);
	}
	in.moveright = CL_KeyState (&in_moveright);
	in.moveleft = CL_KeyState (&in_moveleft);
	in.up = CL_KeyState (&in_up);
	in.down = CL_KeyState (&in_down);
	if (!in.klook)
	{
		in.forward = CL_KeyState (&in_forward);
		in.back = CL_KeyState (&in_back);
	}

	CL_MoveFromInput (&in, cmd);
	if (CL_VR_IsActive ())
		CL_VR_ApplyControllerMove (cmd, 0);

	cl_basemove_cmd[0] = ((int *)cmd)[0];
	cl_basemove_cmd[1] = ((int *)cmd)[1];
	cl_basemove_cmd[2] = ((int *)cmd)[2];
	cl_basemove_cmd[3] = ((int *)cmd)[3];
}

/*
==============
CL_ClampPitch

Quake II clamps the view pitch to +-89 (including the server delta angle).  Kingpin does that
for the living only; while dead, gibbed or frozen (death cam) the view is instead pulled
along behind the player's own view with a velocity dependent rate limit.
==============
*/
void CL_ClampPitch (void)
{
#define DEADCAM_TURN	(((short *)cl_basemove_cmd)[5])
	float	pitch;
	float	a, b;
	float	f;
	float	frametime;
	float	vel[3];
	float	diff;
	int		i;

	pitch = SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[PITCH]);
	if (pitch > 180)
		pitch -= 360;

	if (cl.frame.playerstate.pmove.pm_type != PM_HOVERCAR
		&& cl.frame.playerstate.pmove.pm_type != PM_HOVERCAR_GROUND
		&& cl.frame.playerstate.pmove.pm_type != PM_BIKE)
	{
		float	sum = cl.viewangles[PITCH] + pitch;
		float	limited;

		if (CL_ViewDragging ())
			return;		// the view is turned by hand in a demo: CL_CalcViewValues holds it to +-89

		// within -180..180: after the server sets a new delta_angles (respawn, teleport) the sum can be whole turns away
		// from the angle it means
		if (sum > 180)
			cl.viewangles[PITCH] -= 360 * ceil ((sum - 180) / 360);
		else if (sum < -180)
			cl.viewangles[PITCH] += 360 * ceil ((-180 - sum) / 360);
		sum = cl.viewangles[PITCH] + pitch;
		limited = PM_ClampPitch (sum);
		if (limited != sum)
			cl.viewangles[PITCH] = limited - pitch;
		return;
	}

	frametime = cls.frametime;

	if (cl.frame.playerstate.pmove.pm_type == PM_BIKE)
	{
		for (i=0 ; i<3 ; i++)
			vel[i] = cl.frame.kpx_pm_velocity[i] * 0.125;
		f = VectorLength (vel);
		if (f < 50.0)
		{
			if (f > 10.0)
			{
				a = 45;
				b = 6.75;
			}
			else
			{
				a = 0;
				b = 6.75;
			}
		}
		else if (f > 100.0)
		{
			a = 90;
			b = 13.5;
		}
		else
		{
			a = (f * 0.01) * 90.0;
			b = (f * 0.01) * 13.5;
		}

		// (no rate from a frame without time: the first one, or one in which no millisecond went by)
		if (deadcam_last_frametime > 0 && fabs (deadcam_last_delta2[1] / deadcam_last_frametime) < 5.0)
			b = (fabs (deadcam_last_delta2[1] / deadcam_last_frametime) * 0.2 + 1.0) * b * 0.5;

		if (DEADCAM_TURN == 0
			|| (AngleDiff (cl.viewangles[1], deadcam_last_angles[1]) < 0 && DEADCAM_TURN > 0)
			|| (AngleDiff (cl.viewangles[1], deadcam_last_angles[1]) > 0 && DEADCAM_TURN < 0))
		{
			if (!in_left_down && !in_right_down)
			{
				if (f < 100.0)
					a = ((((100.0 - f) * 0.01) * 0.6) + 0.4) * a;
				else
					a = a * 0.4;
			}
		}
	}
	else
	{
		a = 180;
		b = 45;
	}

	if (cl.frame.playerstate.pmove.pm_type == PM_HOVERCAR_GROUND
		|| cl.frame.playerstate.pmove.pm_type == PM_BIKE)
	{
		if (cl.viewangles[PITCH] + pitch > 0.0)
			cl.viewangles[PITCH] = -pitch;
		if (cl.viewangles[PITCH] + pitch < 0.0)
			cl.viewangles[PITCH] = -pitch;
	}
	else
	{
		if (cl.viewangles[PITCH] + pitch > 59.0)
			cl.viewangles[PITCH] = 59.0 - pitch;
		if (cl.viewangles[PITCH] + pitch < -59.0)
			cl.viewangles[PITCH] = -59.0 - pitch;
	}

	if (deadcam_last_angles[1] > -990)
	{
		if (frametime > 1/30.0)
			b = (1.0 - (1.0 - frametime * 30.0) * 0.5) * b;

		diff = AngleDiff (cl.viewangles[1], deadcam_last_angles[1]);
		if (fabs (diff) > a * frametime)
		{
			if (diff > 0)
				cl.viewangles[1] = anglemod (deadcam_last_angles[1] - a * frametime);
			else
				cl.viewangles[1] = anglemod (deadcam_last_angles[1] + a * frametime);
			if (cl.viewangles[1] > 180)
				cl.viewangles[1] -= 360;
		}

		diff = AngleDiff (cl.viewangles[0], deadcam_last_angles[0]);
		if (fabs (diff) > frametime * 90.0)
		{
			if (diff > 0)
				cl.viewangles[0] = anglemod (deadcam_last_angles[0] - frametime * 90.0);
			else
				cl.viewangles[0] = anglemod (deadcam_last_angles[0] + frametime * 90.0);
			if (cl.viewangles[0] > 180)
				cl.viewangles[0] -= 360;
		}

		for (i=0 ; i<3 ; i++)
		{
			if (i == 0 && cl.frame.playerstate.pmove.pm_type == PM_BIKE)
				continue;
			diff = AngleDiff (cl.viewangles[i], deadcam_last_angles[i]) - deadcam_last_delta[i];
			if (fabs (diff) > b * frametime)
			{
				if (diff > 0)
					cl.viewangles[i] = anglemod (deadcam_last_angles[i] - deadcam_last_delta[i] - b * frametime);
				else
					cl.viewangles[i] = anglemod (deadcam_last_angles[i] - deadcam_last_delta[i] + b * frametime);
				if (cl.viewangles[i] > 180)
					cl.viewangles[i] -= 360;
			}
		}
	}
	else
	{
		deadcam_last_angles[0] = cl.viewangles[0];
		deadcam_last_angles[1] = cl.viewangles[1];
		deadcam_last_angles[2] = cl.viewangles[2];
	}

	for (i=0 ; i<3 ; i++)
	{
		deadcam_last_delta2[i] = AngleDiff (cl.viewangles[i], deadcam_last_angles[i]) - deadcam_last_delta[i];
		deadcam_last_delta[i] = AngleDiff (cl.viewangles[i], deadcam_last_angles[i]);
		deadcam_last_angles[i] = cl.viewangles[i];
	}
	deadcam_last_frametime = frametime;
}

/*
==============
CL_FinishMove
==============
*/
void CL_FinishMove (usercmd_t *cmd)
{
	int		ms;
	int		i;

//
// figure button bits
//	
	if ( in_attack.state & 3 )
		cmd->buttons |= BUTTON_ATTACK;
	in_attack.state &= ~2;
	
	if (in_use.state & 3)
		cmd->buttons |= BUTTON_USE;
	in_use.state &= ~2;

	if (in_activate.state & 3)
		cmd->buttons |= 4;	// Kingpin: third button bit (+activate; name from the data map)
	in_activate.state &= ~2;

	if (CL_VR_IsActive ())
		CL_VR_ApplyControllerMove (cmd, 1);

	if (anykeydown && cls.key_dest == key_game)
		cmd->buttons |= BUTTON_ANY;

	// send milliseconds of time to apply the move
	ms = cls.frametime * 1000;
	if (ms > 250)
		ms = 100;		// time was unreasonable
	cmd->msec = ms;

	CL_ClampPitch ();
	for (i=0 ; i<3 ; i++)
		cmd->angles[i] = ANGLE2SHORT(cl.viewangles[i]);

	cmd->impulse = in_impulse;
	in_impulse = 0;

// send the ambient light level at the player's current position
	if (cl_lightlevel->value >= 255)
		cmd->lightlevel = 255;
	else if (cl_lightlevel->value > 0)
		cmd->lightlevel = (byte)cl_lightlevel->value;
	else
		cmd->lightlevel = 0;
}

/*
As the community patch: with cl_async the render frames read the mouse (view angles at the render rate); the
movement part of it is kept here until the next command is built
*/
usercmd_t	cl_async_move;
static int	cl_async_input_frame;		// cls.framecount + 1 of the frame CL_AsyncInput last ran in

void CL_AsyncInput (void)
{
	if (!in_script->value)
		IN_Move (&cl_async_move);
	CL_ClampPitch ();
	cl_async_input_frame = cls.framecount + 1;
}

// the fire button went down since the last command was built (the patch's "instant shots")
qboolean CL_AsyncFirePressed (void)
{
	return (in_attack.state & 2) != 0 || CL_VR_ControllerFirePressed ();
}

// nothing to tell the server: no movement, turning, button or impulse (the patch's "reduced idle bandwidth usage")
qboolean CL_InputIdle (void)
{
	int		i;

	if (CL_VR_ControllerHasInput ())
		return false;
	if ((in_left.state | in_right.state | in_forward.state | in_back.state | in_lookup.state | in_lookdown.state
		| in_moveleft.state | in_moveright.state | in_use.state | in_attack.state | in_up.state | in_down.state | in_activate.state) & 7)
		return false;
	if (cl.cmd.forwardmove || cl.cmd.sidemove || cl.cmd.upmove || cl.cmd.buttons)
		return false;
	if (in_impulse || cl_async_move.forwardmove || cl_async_move.sidemove || cl_async_move.upmove)
		return false;
	for (i = 0; i < 3; i++)
		if (cl.cmd.angles[i] != ANGLE2SHORT(cl.viewangles[i]))
			return false;
	return true;
}

/*
=================
CL_PendingCmd

The command as it would be built now, covering msec milliseconds, for predicting the time since the last command was
sent (cl_async). It only reads the input state: the keys count as held for the whole time, key turning is not applied, and
nothing is consumed, so the command that is sent later is built exactly as before.
=================
*/
void CL_PendingCmd (usercmd_t *cmd, int msec)
{
	movein_t	in;
	int		i;

	memset (cmd, 0, sizeof(*cmd));

	// the same move as CL_BaseMove builds, with each key held all the time or not at all (CL_KeyState would take the time)
	CL_MoveSettings (&in);
	in.right = (float)(in_right.state & 1);
	in.left = (float)(in_left.state & 1);
	in.moveright = (float)(in_moveright.state & 1);
	in.moveleft = (float)(in_moveleft.state & 1);
	in.up = (float)((in_up.state & 1) || (cl_jump_latch.buffer_ms > 0 && !cl_jump_latch.pending_repress));
	in.down = (float)(in_down.state & 1);
	in.forward = (float)(in_forward.state & 1);
	in.back = (float)(in_back.state & 1);
	CL_MoveFromInput (&in, cmd);
	if (CL_VR_IsActive ())
		CL_VR_ApplyControllerMove (cmd, 0);

	cmd->forwardmove += cl_async_move.forwardmove;
	cmd->sidemove += cl_async_move.sidemove;
	cmd->upmove += cl_async_move.upmove;

	if (msec > 200)
		msec = 200;
	cmd->msec = msec;
	for (i=0 ; i<3 ; i++)
		cmd->angles[i] = ANGLE2SHORT(cl.viewangles[i]);
}

/*
=================
CL_CreateCmd
=================
*/
usercmd_t CL_CreateCmd (void)
{
	usercmd_t	cmd;
	unsigned	now = CL_InputTime ();

	frame_msec = now - old_sys_frame_time;
	if (frame_msec < 1)
		frame_msec = 1;
	if (frame_msec > 200)
		frame_msec = 200;
	
	// get basic movement from keyboard
	CL_BaseMove (&cmd);

	// allow mice or other external controllers to add to the move. With cl_async the render frame has read them already
	// (CL_AsyncInput): a second read in the same frame sees no mouse movement, which halves the m_interpolate average on
	// every frame that sends a command, and applies the joystick's turn twice
	if (cl_async_input_frame != cls.framecount + 1 && !in_script->value)
		IN_Move (&cmd);

	// N6 (cl_async): the mouse movement gathered by the render frames since the last command
	cmd.forwardmove += cl_async_move.forwardmove;
	cmd.sidemove += cl_async_move.sidemove;
	cmd.upmove += cl_async_move.upmove;
	memset (&cl_async_move, 0, sizeof(cl_async_move));

	CL_FinishMove (&cmd);

	old_sys_frame_time = now;

//cmd.impulse = cls.framecount;

	return cmd;
}

static float CL_FixedKeyState (kbutton_t *key, qboolean is_substep)
{
	float	val;

	if (is_substep)
		return (float)(key->state & 1);
	val = CL_KeyState (key);
	if ((key->state & 1) && val <= 0.0f)
		val = 1.0f;
	return val;
}

static void CL_AdjustAnglesFixed (qboolean is_substep)
{
	float	speed;
	float	up, down;

	if (in_speed.state & 1)
		speed = cls.frametime * cl_anglespeedkey->value;
	else
		speed = cls.frametime;

	in_left_down = in_left.state & 1;
	in_right_down = in_right.state & 1;
	in_moveleft_down = in_moveleft.state & 1;
	in_moveright_down = in_moveright.state & 1;

	if (!(in_strafe.state & 1))
	{
		float dyaw = -CL_FixedKeyState (&in_right, is_substep) * cl_yawspeed->value * speed
		             + CL_FixedKeyState (&in_left, is_substep) * speed * cl_yawspeed->value;
		if (cl.frame.playerstate.pmove.pm_type == PM_BIKE)
		{
			dyaw -= (in_moveright.state & 1) * speed * cl_yawspeed->value;
			dyaw += (in_moveleft.state & 1) * speed * cl_yawspeed->value;
		}
		if (CL_VR_IsActive ())
		{
			if (dyaw != 0.0f)
				CL_VR_AddMouseLook (dyaw, 0.0f);
		}
		else
		{
			cl.viewangles[YAW] += dyaw;
		}
	}
	if (in_klook.state & 1)
	{
		cl.viewangles[PITCH] -= CL_FixedKeyState (&in_forward, is_substep) * cl_pitchspeed->value * speed;
		cl.viewangles[PITCH] += CL_FixedKeyState (&in_back, is_substep) * cl_pitchspeed->value * speed;
	}

	up = CL_FixedKeyState (&in_lookup, is_substep);
	down = CL_FixedKeyState (&in_lookdown, is_substep);

	cl.viewangles[PITCH] -= speed * up * cl_pitchspeed->value;
	cl.viewangles[PITCH] += down * speed * cl_pitchspeed->value;
}

static void CL_BaseMoveFixed (usercmd_t *cmd, int step_msec, qboolean is_substep)
{
	movein_t	in;
	unsigned	now = CL_InputTime ();

	CL_AdjustAnglesFixed (is_substep);

	memset (cmd, 0, sizeof(*cmd));
	VectorCopy (cl.viewangles, cmd->angles);

	CL_MoveSettings (&in);
	if (in.strafe)
	{
		in.right = CL_FixedKeyState (&in_right, is_substep);
		in.left = CL_FixedKeyState (&in_left, is_substep);
	}
	in.moveright = CL_FixedKeyState (&in_moveright, is_substep);
	in.moveleft = CL_FixedKeyState (&in_moveleft, is_substep);

	/* Keep in_up's kbutton timers clean while delegating jump output to the zero-drop latch */
	in_up.state &= 1;
	in_up.msec = 0;
	if (in_up.state)
		in_up.downtime = now;
	in.up = CL_JumpLatch_ConsumeStep (&cl_jump_latch, (in_up.state & 1) ? 1 : 0, CL_PredJumpHeld (), step_msec);

	in.down = CL_FixedKeyState (&in_down, is_substep);
	if (!in.klook)
	{
		in.forward = CL_FixedKeyState (&in_forward, is_substep);
		in.back = CL_FixedKeyState (&in_back, is_substep);
	}

	CL_MoveFromInput (&in, cmd);
	if (CL_VR_IsActive ())
		CL_VR_ApplyControllerMove (cmd, 0);

	cl_basemove_cmd[0] = ((int *)cmd)[0];
	cl_basemove_cmd[1] = ((int *)cmd)[1];
	cl_basemove_cmd[2] = ((int *)cmd)[2];
	cl_basemove_cmd[3] = ((int *)cmd)[3];
}

static usercmd_t CL_CreateCmdFixed (int msec, qboolean is_substep, qboolean zero_input)
{
	usercmd_t	cmd;
	unsigned	now = CL_InputTime ();
	float		saved_ft = cls.frametime;

	if (msec < 1)
		msec = 1;
	if (msec > 200)
		msec = 200;

	cls.frametime = (float)msec * 0.001f;

	if (zero_input)
	{
		int	i;

		memset (&cmd, 0, sizeof(cmd));
		CL_ClampPitch ();
		for (i = 0; i < 3; i++)
			cmd.angles[i] = ANGLE2SHORT (cl.viewangles[i]);
		cmd.msec = (byte)msec;
		if (cl_lightlevel->value >= 255)
			cmd.lightlevel = 255;
		else if (cl_lightlevel->value > 0)
			cmd.lightlevel = (byte)cl_lightlevel->value;
		cls.frametime = saved_ft;
		old_sys_frame_time = now;
		return cmd;
	}

	frame_msec = now - old_sys_frame_time;
	if (frame_msec < 1)
		frame_msec = 1;
	if (frame_msec > 200)
		frame_msec = 200;

	CL_BaseMoveFixed (&cmd, msec, is_substep);

	if (!is_substep && cl_async_input_frame != cls.framecount + 1 && !in_script->value)
		IN_Move (&cmd);

	if (!is_substep)
	{
		cmd.forwardmove += cl_async_move.forwardmove;
		cmd.sidemove += cl_async_move.sidemove;
		cmd.upmove += cl_async_move.upmove;
		memset (&cl_async_move, 0, sizeof(cl_async_move));
	}

	CL_FinishMove (&cmd);
	cmd.msec = (byte)msec;

	cls.frametime = saved_ft;
	old_sys_frame_time = now;
	return cmd;
}


void IN_CenterView (void)
{
	if (CL_VR_IsActive ())
	{
		CL_VR_Recenter ();
		return;
	}
	cl.viewangles[PITCH] = -SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[PITCH]);
}

/*
============
CL_InitInput
============
*/
void CL_InitInput (void)
{
	Cmd_AddCommand ("centerview",IN_CenterView);

	Cmd_AddCommand ("+moveup",IN_UpDown);
	Cmd_AddCommand ("-moveup",IN_UpUp);
	Cmd_AddCommand ("+movedown",IN_DownDown);
	Cmd_AddCommand ("-movedown",IN_DownUp);
	Cmd_AddCommand ("+left",IN_LeftDown);
	Cmd_AddCommand ("-left",IN_LeftUp);
	Cmd_AddCommand ("+right",IN_RightDown);
	Cmd_AddCommand ("-right",IN_RightUp);
	Cmd_AddCommand ("+forward",IN_ForwardDown);
	Cmd_AddCommand ("-forward",IN_ForwardUp);
	Cmd_AddCommand ("+back",IN_BackDown);
	Cmd_AddCommand ("-back",IN_BackUp);
	Cmd_AddCommand ("+lookup", IN_LookupDown);
	Cmd_AddCommand ("-lookup", IN_LookupUp);
	Cmd_AddCommand ("+lookdown", IN_LookdownDown);
	Cmd_AddCommand ("-lookdown", IN_LookdownUp);
	Cmd_AddCommand ("+strafe", IN_StrafeDown);
	Cmd_AddCommand ("-strafe", IN_StrafeUp);
	Cmd_AddCommand ("+moveleft", IN_MoveleftDown);
	Cmd_AddCommand ("-moveleft", IN_MoveleftUp);
	Cmd_AddCommand ("+moveright", IN_MoverightDown);
	Cmd_AddCommand ("-moveright", IN_MoverightUp);
	Cmd_AddCommand ("+speed", IN_SpeedDown);
	Cmd_AddCommand ("-speed", IN_SpeedUp);
	Cmd_AddCommand ("+attack", IN_AttackDown);
	Cmd_AddCommand ("-attack", IN_AttackUp);
	Cmd_AddCommand ("+use", IN_UseDown);
	Cmd_AddCommand ("-use", IN_UseUp);
	Cmd_AddCommand ("+activate", IN_ActivateDown);
	Cmd_AddCommand ("-activate", IN_ActivateUp);
	Cmd_AddCommand ("+kick", IN_KickDown);
	Cmd_AddCommand ("-kick", IN_KickUp);
	Cmd_AddCommand ("+quicknade", IN_QuickNadeDown);
	Cmd_AddCommand ("-quicknade", IN_QuickNadeUp);
	Cmd_AddCommand ("impulse", IN_Impulse);
	Cmd_AddCommand ("+klook", IN_KLookDown);
	Cmd_AddCommand ("-klook", IN_KLookUp);

	cl_nodelta = Cvar_Get ("cl_nodelta", "0", 0);

	if (in_script->value)
		Com_Printf ("in_script: input devices are ignored; held keys are timed by fixedtime\n");
}



/*
=================
CL_SendCmd
=================
*/
static void CL_SendMoveExt (int new_count, unsigned int newest_cmd_seq)
{
	sizebuf_t	buf;
	byte		data[512];
	usercmd_t	nullcmd;
	int			checksumIndex, start_ofs, lastframe;
	int			want_total, total_count, k, bias_ms, pkt_slot;
	byte		flags = 0x01; /* HAS_INTERP_BIAS */
	qboolean	any_attack = false;
	qboolean	send_subtick = false;
	usercmd_t	*newest_cmd;

	if (new_count < 1)
		new_count = 1;
	if (new_count > 5)
		new_count = 5;

	newest_cmd = &cl.cmds[newest_cmd_seq & (CMD_BACKUP - 1)];

	if (userinfo_modified)
	{
		CL_FixUpGender ();
		userinfo_modified = false;
		MSG_WriteByte (&cls.netchan.message, clc_userinfo);
		MSG_WriteString (&cls.netchan.message, CL_Userinfo ());
	}

	if (newest_cmd->buttons && cl.cinematictime > 0 && !cl.attractloop
		&& cls.realtime - cl.cinematictime > 1000)
	{
		SCR_FinishCinematic ();
	}

	for (k = 0; k < new_count; k++)
	{
		unsigned int seq_k = newest_cmd_seq - (unsigned int)(new_count - 1 - k);
		if (cl.cmds[seq_k & (CMD_BACKUP - 1)].buttons & BUTTON_ATTACK)
			any_attack = true;
	}

	if ((cls.kpxnet_mask & KPXNET_SUBTICK) && any_attack)
	{
		if (!cl_subtick_pending)
			CL_RecordSubtickFire ();
		if (cl_subtick_pending)
		{
			send_subtick = true;
			flags |= 0x02; /* HAS_SUBTICK_FIRE */
			cl_subtick_pending = false;
		}
	}
	else if (!any_attack)
	{
		cl_subtick_pending = false;
	}

	want_total = (CL_InterpAuto_LossPct () > 0.02f || (cl_maxfps && cl_maxfps->value > 100.0f) || new_count >= 3) ? 8 : 6;
	if (want_total < new_count)
		want_total = new_count;
	if (want_total > 8)
		want_total = 8;
	total_count = want_total;
	if ((unsigned int)total_count > cl.cmds_sent_on_map)
		total_count = (int)cl.cmds_sent_on_map;
	if (total_count < new_count)
		total_count = new_count;

	lastframe = (cl_nodelta->value || !cl.frame.valid || cls.demowaiting) ? -1 : cl.frame.serverframe;

	bias_ms = (int)(CL_InterpAuto_BiasMs () + 0.5f);
	if (bias_ms < 0)
		bias_ms = 0;
	else if (bias_ms > 75)
		bias_ms = 75;

	SZ_Init (&buf, data, sizeof(data));

	MSG_WriteByte (&buf, clc_move_ext);
	checksumIndex = buf.cursize;
	MSG_WriteByte (&buf, 0);
	start_ofs = buf.cursize;

	MSG_WriteByte (&buf, flags);
	MSG_WriteLong (&buf, lastframe);
	MSG_WriteByte (&buf, (byte)((new_count & 0x0F) | ((total_count & 0x0F) << 4)));
	MSG_WriteLong (&buf, (int)newest_cmd_seq);
	MSG_WriteByte (&buf, (byte)bias_ms);

	if (send_subtick)
	{
		MSG_WriteLong (&buf, cl_subtick_render_frame);
		MSG_WriteShort (&buf, cl_subtick_render_offset_ms);
		MSG_WriteShort (&buf, (short)cl_subtick_frac_q16);
		MSG_WriteFloat (&buf, cl_subtick_pitch);
		MSG_WriteFloat (&buf, cl_subtick_yaw);
	}

	memset (&nullcmd, 0, sizeof(nullcmd));
	for (k = 0; k < total_count; k++)
	{
		unsigned int seq_k = newest_cmd_seq - (unsigned int)(total_count - 1 - k);
		usercmd_t *cur = &cl.cmds[seq_k & (CMD_BACKUP - 1)];
		usercmd_t *prev = (k == 0) ? &nullcmd : &cl.cmds[(seq_k - 1u) & (CMD_BACKUP - 1)];
		MSG_WriteDeltaUsercmd (&buf, prev, cur);
	}

	buf.data[checksumIndex] = COM_BlockSequenceCRCByte (
		buf.data + start_ofs, buf.cursize - start_ofs,
		cls.netchan.outgoing_sequence, cls.challenge);

	pkt_slot = cls.netchan.outgoing_sequence & (CMD_BACKUP - 1);
	cl.pkt_newest_cmd_seq[pkt_slot] = newest_cmd_seq;
	cl.pkt_seq_tag[pkt_slot] = cls.netchan.outgoing_sequence;
	cl.cmd_time[pkt_slot] = cls.realtime;

	Netchan_Transmit (&cls.netchan, buf.cursize, buf.data);
	CL_NetStats_Sent (lastframe, newest_cmd->buttons);
	cl_netstats_early = 0;
}

static void CL_SendCmdInternal (qboolean fixed, int fixed_msec, qboolean is_substep, qboolean zero_input)
{
	sizebuf_t	buf;
	byte		data[128];
	int			i;
	usercmd_t	*cmd, *oldcmd;
	usercmd_t	nullcmd;
	int			checksumIndex;

	if (cls.state == ca_active && (cls.kpxnet_mask & KPXNET_MCMD))
	{
		unsigned int seq;
		if (cl.cmds_sent_on_map == 0)
		{
			cl.cmd_seq = (unsigned int)cls.netchan.outgoing_sequence;
			cl.first_cmd_seq = cl.cmd_seq;
		}
		seq = cl.cmd_seq;
		cmd = &cl.cmds[seq & (CMD_BACKUP - 1)];
		if (fixed)
			*cmd = CL_CreateCmdFixed (fixed_msec, is_substep, zero_input);
		else
			*cmd = CL_CreateCmd ();
		cl.cmd = *cmd;
		cl.cmd_seq = seq + 1u;
		cl.cmds_sent_on_map++;
		CL_SendMoveExt (1, seq);
		return;
	}

	// build a command even if not connected

	// save this command off for prediction
	i = cls.netchan.outgoing_sequence & (CMD_BACKUP-1);
	cmd = &cl.cmds[i];
	cl.cmd_time[i] = cls.realtime;	// for netgraph ping calculation

	if (fixed)
		*cmd = CL_CreateCmdFixed (fixed_msec, is_substep, zero_input);
	else
		*cmd = CL_CreateCmd ();

	cl.cmd = *cmd;

	if (cls.state == ca_disconnected || cls.state == ca_connecting)
		return;

	if ( cls.state == ca_connected)
	{
		// fast-downloads: while a download runs, CL_DownloadPump sends every packet (the chunk requests, the queued message and the
		// keep-alive) so the client's packet rate stays under download_pps; otherwise the usual keep-alive / queued message
		if (CL_DownloadActive ())
			return;
		// a new reliable message is acknowledged at once: kpded2 sends the next configstrings / baselines only after that
		if (cls.netchan.message.cursize	|| curtime - cls.netchan.last_sent > 1000
			|| cls.netchan.incoming_reliable_sequence != cls.netchan.incoming_reliable_sent)
			Netchan_Transmit (&cls.netchan, 0, NULL);
		return;
	}

	if (cl.cmds_sent_on_map == 0)
		cl.first_cmd_seq = (unsigned int)cls.netchan.outgoing_sequence;
	cl.pkt_newest_cmd_seq[i] = (unsigned int)cls.netchan.outgoing_sequence;
	cl.pkt_seq_tag[i] = cls.netchan.outgoing_sequence;
	cl.cmd_seq = (unsigned int)(cls.netchan.outgoing_sequence + 1);
	cl.cmds_sent_on_map++;

	// send a userinfo update if needed
	if (userinfo_modified)
	{
		CL_FixUpGender();
		userinfo_modified = false;
		MSG_WriteByte (&cls.netchan.message, clc_userinfo);
		MSG_WriteString (&cls.netchan.message, CL_Userinfo() );
	}

	SZ_Init (&buf, data, sizeof(data));

	if (cmd->buttons && cl.cinematictime > 0 && !cl.attractloop 
		&& cls.realtime - cl.cinematictime > 1000)
	{	// skip the rest of the cinematic
		SCR_FinishCinematic ();
	}

	// begin a client move command
	MSG_WriteByte (&buf, clc_move);

	// save the position for a checksum byte
	checksumIndex = buf.cursize;
	MSG_WriteByte (&buf, 0);

	// let the server know what the last frame we
	// got was, so the next message can be delta compressed
	if (cl_nodelta->value || !cl.frame.valid || cls.demowaiting)
		MSG_WriteLong (&buf, -1);	// no compression
	else
		MSG_WriteLong (&buf, cl.frame.serverframe);

	// send this and the previous cmds in the message, so
	// if the last packet was dropped, it can be recovered
	i = (cls.netchan.outgoing_sequence-2) & (CMD_BACKUP-1);
	cmd = &cl.cmds[i];
	memset (&nullcmd, 0, sizeof(nullcmd));
	MSG_WriteDeltaUsercmd (&buf, &nullcmd, cmd);
	oldcmd = cmd;

	i = (cls.netchan.outgoing_sequence-1) & (CMD_BACKUP-1);
	cmd = &cl.cmds[i];
	MSG_WriteDeltaUsercmd (&buf, oldcmd, cmd);
	oldcmd = cmd;

	i = (cls.netchan.outgoing_sequence) & (CMD_BACKUP-1);
	cmd = &cl.cmds[i];
	MSG_WriteDeltaUsercmd (&buf, oldcmd, cmd);

	// calculate a checksum over the move commands
	buf.data[checksumIndex] = COM_BlockSequenceCRCByte(
		buf.data + checksumIndex + 1, buf.cursize - checksumIndex - 1,
		cls.netchan.outgoing_sequence, cls.challenge);

	//
	// deliver the message
	//
	Netchan_Transmit (&cls.netchan, buf.cursize, buf.data);	
	// net.window / net.shot (cl_netstats.c)
	CL_NetStats_Sent ((cl_nodelta->value || !cl.frame.valid || cls.demowaiting) ? -1 : cl.frame.serverframe, cmd->buttons);
	cl_netstats_early = 0;
}

void CL_SendCmd (void)
{
	CL_SendCmdInternal (false, 0, false, false);
}

void CL_SendCmdFixed (int msec, qboolean is_substep, qboolean zero_input)
{
	CL_SendCmdInternal (true, msec, is_substep, zero_input);
}

void CL_SendCmdBundleFixed (int idle_pad_msec, int num_steps, int step_msec)
{
	int			s, total_new;
	unsigned int start_seq, newest_seq;

	if (idle_pad_msec <= 0 && num_steps <= 0)
		return;

	if (cls.state != ca_active || !(cls.kpxnet_mask & KPXNET_MCMD))
	{
		if (idle_pad_msec > 0)
			CL_SendCmdFixed (idle_pad_msec, false, true);
		for (s = 0; s < num_steps; s++)
			CL_SendCmdFixed (step_msec, s > 0 ? true : false, false);
		return;
	}

	if (num_steps > 5)
		num_steps = 5;

	/* clc_move_ext caps new_count to [1..5]; if idle_pad + 5 steps = 6, flush idle_pad first */
	if (idle_pad_msec > 0 && num_steps >= 5)
	{
		CL_SendCmdFixed (idle_pad_msec, false, true);
		idle_pad_msec = 0;
	}

	if (cl.cmds_sent_on_map == 0)
	{
		cl.cmd_seq = (unsigned int)cls.netchan.outgoing_sequence;
		cl.first_cmd_seq = cl.cmd_seq;
	}

	start_seq = cl.cmd_seq;
	total_new = 0;

	if (idle_pad_msec > 0)
	{
		unsigned int seq = start_seq + (unsigned int)total_new;
		cl.cmds[seq & (CMD_BACKUP - 1)] = CL_CreateCmdFixed (idle_pad_msec, false, true);
		total_new++;
	}
	for (s = 0; s < num_steps; s++)
	{
		unsigned int seq = start_seq + (unsigned int)total_new;
		cl.cmds[seq & (CMD_BACKUP - 1)] = CL_CreateCmdFixed (step_msec, s > 0 ? true : false, false);
		total_new++;
	}

	newest_seq = start_seq + (unsigned int)total_new - 1u;
	cl.cmd = cl.cmds[newest_seq & (CMD_BACKUP - 1)];
	cl.cmd_seq = newest_seq + 1u;
	cl.cmds_sent_on_map += (unsigned int)total_new;

	CL_SendMoveExt (total_new, newest_seq);
}


