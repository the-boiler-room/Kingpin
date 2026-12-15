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
 * cl_movecore.c: the movement keys turned into the move of a command. See cl_movecore.h.
 *
 * The move fields are shorts and every statement stores into them, so each key's part is cut to a whole number before the
 * next is added, and the running factor applies to that whole number. Adding the parts up first and cutting once gives
 * different commands (for example 165 instead of 166 for a key held a third of the time while running); keep the order.
 */
#include "../game/q_shared.h"
#include "cl_movecore.h"

void CL_MoveFromInput (const movein_t *in, usercmd_t *cmd)
{
	cmd->forwardmove = 0;
	cmd->sidemove = 0;
	cmd->upmove = 0;

	if (in->strafe)
	{
		cmd->sidemove += in->sidespeed * in->right;
		cmd->sidemove -= in->sidespeed * in->left;
	}

	cmd->sidemove += in->sidespeed * in->moveright;
	cmd->sidemove -= in->sidespeed * in->moveleft;

	cmd->upmove += in->upspeed * in->up;
	cmd->upmove -= in->upspeed * in->down;

	if (!in->klook)
	{
		cmd->forwardmove += in->forwardspeed * in->forward;
		cmd->forwardmove -= in->forwardspeed * in->back;
	}

	if (in->run)
	{
		cmd->forwardmove *= 2.5;
		cmd->sidemove *= 2.5;
		cmd->upmove *= 2;
	}
}
