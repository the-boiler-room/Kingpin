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
// input.h -- external (non-keyboard) input devices

void IN_Init (void);

void IN_Shutdown (void);

void IN_Frame (void);

void IN_Move (usercmd_t *cmd);
// add additional movement on top of the keyboard move cmd

void IN_Activate (qboolean active);
void IN_DeactivateMouse (void);
qboolean IN_IsMouseCaptured (void);
qboolean IN_IsUICursorActive (void);
qboolean IN_ShouldDrawCustomUICursor (void);
void IN_ClearStates (void);
void IN_SyncUICursorMode (void);
qboolean IN_IsPrimaryMouseDown (void);

/*
====================================================================

  SYSTEM SPECIFIC FUNCTIONS

====================================================================
*/

void IN_GrabMouse (qboolean grab);
// takes the mouse for the game, or lets it go

qboolean IN_ReadMouse (int *mx, int *my);
// the mouse movement since the last call, in counts; false when it could not be read

void IN_Stats_f (void);

void IN_StartupJoystick (void);

void IN_Commands (void);
// oportunity for devices to stick commands on the script buffer

void IN_JoyMove (usercmd_t *cmd);

extern	qboolean	mlooking, mouseactive, mouseinitialized;
extern	cvar_t		*in_joystick, *m_interpolate;
