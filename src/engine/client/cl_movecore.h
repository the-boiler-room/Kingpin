/*
Copyright (C) 2026 The Community Kingpin contributors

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
 * cl_movecore.h: the movement keys turned into the move of a command, without the input system. The command sent
 * (CL_BaseMove) and the command predicted before it is sent (CL_PendingCmd) both build their move here, so the two agree.
 */
#ifndef CL_MOVECORE_H
#define CL_MOVECORE_H

// usercmd_t comes from q_shared.h, which has no include guard: include it (or client.h) before this header

typedef struct
{
	// the part of the command's time each key was down, 0..1
	float	forward, back, moveleft, moveright, left, right, up, down;
	int		strafe;		// +strafe: left / right move sideways instead of turning
	int		klook;		// +klook: forward / back look instead of moving
	int		run;		// the speed key and cl_run together ask for running (0 or 1)
	float	forwardspeed, sidespeed, upspeed;	// cl_forwardspeed, cl_sidespeed, cl_upspeed
} movein_t;

// sets cmd's forwardmove, sidemove and upmove; nothing else in cmd is touched. Each key's part is added to the move in
// turn (a whole number after every step) and running scales the result, as the original game builds its commands
void CL_MoveFromInput (const movein_t *in, usercmd_t *cmd);

#endif
