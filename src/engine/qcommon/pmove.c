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

#include "qcommon.h"
#include "pmove_rules.h"

uint32_t pm_rules_mask = PM_RULES_STOCK_121;



#define	STEPSIZE	18

// all of the locals will be zeroed before each
// pmove, just to make damn sure we don't have
// any differences when running on client or server

typedef struct
{
	vec3_t		origin;			// full float precision
	vec3_t		velocity;		// full float precision

	vec3_t		forward, right, up;
	float		frametime;


	csurface_t	*groundsurface;
	cplane_t	groundplane;
	int			groundcontents;

	vec3_t		previous_origin;
	int			previous_origin32[3];
	qboolean	ladder;
	vec3_t		ladder_normal;
	qboolean	ladder_detach;
} pml_t;

static int (*pm_easy_ladders_hook)(void) = NULL;

void PM_SetEasyLaddersHook (int (*hook)(void))
{
	pm_easy_ladders_hook = hook;
}

static qboolean PM_EasyLaddersEnabled (void)
{
	if (pm_easy_ladders_hook)
		return pm_easy_ladders_hook () ? true : false;
	return Cvar_VariableValue ("sv_easy_ladders") != 0.0f ? true : false;
}

pmove_t		*pm;
pml_t		pml;
static int	pm_origin32_buf[3];
static int	pm_velocity32_buf[3];
static int	*pm_origin32 = pm_origin32_buf;
static int	*pm_velocity32 = pm_velocity32_buf;

static short PM_ClampShort (int v)
{
	if (v > 32767)
		return 32767;
	if (v < -32768)
		return -32768;
	return (short)v;
}

static int PM_FixedVel (float v, int keep)
{
	if (v != v)
		return keep;
	if (v >= 2147483520.0f)
		return 2147483520;
	if (v <= -2147483520.0f)
		return -2147483520;
	return (int)v;
}


// movement parameters
float	pm_stopspeed = 100;
float	pm_maxspeed = 300;
float	pm_duckspeed = 100;
float	pm_accelerate = 10;
float	pm_airaccelerate = 1;	/* 1.0 in Kingpin (Quake II: 0) */
float	pm_wateraccelerate = 10;
float	pm_friction = 6;
float	pm_waterfriction = 1;
float	pm_waterspeed = 400;

qboolean	pm_snap_nearest;	// PM_SnapPosition rounds to the nearest eighth (kpded2's "snp"); set only around the calls that ask for it

/* Kingpin additions (used by PM_AirMove) */
float	pm_hovercar_accel = 3;				/* hovercar acceleration */
vec3_t	pm_vehicle_mins = {-4, -4, 0};		/* hull mins of the vehicle ground probes */
vec3_t	pm_vehicle_maxs = {4, 4, 4};		/* hull maxs of the vehicle ground probes */

vec3_t	pm_vehicle_vec;					/* vehicle pitch (0) and roll (2) from the ground probes, read by cl_pred.c */

/*

  walking up a step should kill some velocity

*/


/*
==================
PM_ClipVelocity

Slide off of the impacting object
returns the blocked flags (1 = floor, 2 = step / wall)
==================
*/
#define	STOP_EPSILON	0.1

void PM_ClipVelocity (vec3_t in, vec3_t normal, vec3_t out, float overbounce)
{
	float	backoff;
	float	change;
	int		i;
	
	backoff = DotProduct (in, normal) * overbounce;

	for (i=0 ; i<3 ; i++)
	{
		change = normal[i]*backoff;
		out[i] = in[i] - change;
		if (out[i] > -STOP_EPSILON && out[i] < STOP_EPSILON)
			out[i] = 0;
	}
}




/*
==================
PM_StepSlideMove

Each intersection will try to step over the obstruction instead of
sliding along it.

Returns a new origin, velocity, and contact entity
Does not modify any world state?
==================
*/
#define	MIN_STEP_NORMAL	0.7		// can't step up onto very steep slopes
#define	MAX_CLIP_PLANES	5
void PM_StepSlideMove_ (void)
{
	int			bumpcount, numbumps;
	int			i, jn;
	vec3_t		primal_velocity;
	float		time_left;
	float		speed;
	vec3_t		end;
	vec3_t		dir;
	int			numplanes;
	vec3_t		planes[MAX_CLIP_PLANES];
	trace_t	trace;
	
	numbumps = 4;
	
	VectorCopy (pml.velocity, primal_velocity);
	numplanes = 0;
	
	time_left = pml.frametime;

	for (bumpcount=0 ; bumpcount<numbumps ; bumpcount++)
	{
		for (i=0 ; i<3 ; i++)
			end[i] = pml.origin[i] + time_left * pml.velocity[i];

		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);

		if (trace.allsolid)
		{	// entity is trapped in another solid
			pml.velocity[2] = 0;	// don't build up falling damage
			return;
		}

		if (trace.fraction > 0)
		{	// actually covered some distance
			VectorCopy (trace.endpos, pml.origin);
			numplanes = 0;
		}

		if (trace.fraction == 1)
			 break;		// moved the entire distance

		// save entity for contact
		if (pm->numtouch < MAXTOUCH && trace.ent)
		{
			pm->touchents[pm->numtouch] = trace.ent;
			pm->numtouch++;
		}
		
		time_left -= time_left * trace.fraction;

		// slide along this plane
		if (numplanes >= MAX_CLIP_PLANES)
		{	// this shouldn't really happen
			VectorCopy (vec3_origin, pml.velocity);
			break;
		}

		VectorCopy (trace.plane.normal, planes[numplanes]);
		numplanes++;

		// Kingpin: hit a steep plane, flag a wall collision (bike)
		if (fabs (trace.plane.normal[2]) < 0.6)
			pm->wall_collision = 1;
//
// modify original_velocity so it parallels all of the clip planes
//
		for (i=0 ; i<numplanes ; i++)
		{
			PM_ClipVelocity (pml.velocity, planes[i], pml.velocity, 1.01f);
			jn=0;
			do {
	if (jn != i)
				{
					if (DotProduct (pml.velocity, planes[jn]) < 0)
						break;	// not ok
				}
				jn++;
			} while (jn<numplanes);
			if (jn == numplanes)
				break;
		}
		
		if (!(i != numplanes))
		{	// go along the crease
			if (numplanes != 2)
			{
//				Con_Printf ("clip velocity, numplanes == %i\n",numplanes);
				VectorCopy (vec3_origin, pml.velocity);
				break;
			}
			CrossProduct (planes[0], planes[1], dir);
			VectorScale (dir, DotProduct (dir, pml.velocity), pml.velocity);
		}
		else
		{	// go along this plane
		}

		//
		// if velocity is against the original velocity, stop dead
		// to avoid tiny occilations in sloping corners
		//
		if (DotProduct (pml.velocity, primal_velocity) <= 0)
		{
			VectorCopy (vec3_origin, pml.velocity);
			break;
		}
	}

	if (pm->s.pm_time)
	{
		VectorCopy (primal_velocity, pml.velocity);
	}

	// Kingpin: keep the player stuck to the ground when moving down
	if (pm->groundentity && pml.velocity[2] <= 0)
	{
		vec3_t	v;
		v[0] = pml.origin[0];
		v[1] = pml.origin[1];
		v[2] = pml.origin[2];
		v[2] -= pml.frametime * 400;
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, v);
		if (trace.fraction < 1 && !trace.startsolid)
		{
			VectorCopy (trace.endpos, pml.origin);
		}
	}

	// Kingpin: bike / car glance off steep walls instead of stopping dead
	if (pm->s.pm_type == PM_BIKE || pm->s.pm_type == PM_CAR)
	{
		if ((speed = VectorLength (primal_velocity)) - VectorLength (pml.velocity) > 10)
		{
			for (i=0 ; i<3 ; i++)
				end[i] = pml.origin[i] + primal_velocity[i];
			trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);
			if (trace.fraction < 1 && trace.plane.normal[2] < 0.5 && trace.plane.normal[2] > -0.8)
			{
				vec3_t		ndir, v;
				VectorNormalize2 (primal_velocity, ndir);
				v[0] = ndir[0] + trace.plane.normal[0];
				v[1] = ndir[1] + trace.plane.normal[1];
				v[2] = ndir[2] + trace.plane.normal[2];
				VectorNormalize (v);
				VectorScale (v, speed, pml.velocity);
				if (trace.plane.normal[2] > -0.3)
					pml.velocity[2] += 180;
				pm->groundentity = NULL;
			}
		}
	}
}

/*
==================
PM_StepSlideMove

==================
*/
void PM_StepSlideMove (void)
{
	vec3_t		start_o, start_v;
	vec3_t		down_o, down_v;
	trace_t		trace;
	float		down_dist, up_dist;
//	vec3_t		delta;
	vec3_t		up, down;

	VectorCopy (pml.origin, start_o);
	VectorCopy (pml.velocity, start_v);

	PM_StepSlideMove_ ();

	VectorCopy (pml.origin, down_o);
	VectorCopy (pml.velocity, down_v);

	VectorCopy (start_o, up);
	up[2] += STEPSIZE;

	trace = pm->trace (up, pm->mins, pm->maxs, up);
	if (trace.allsolid)
		return;		// can't step up

	// try sliding above
	VectorCopy (up, pml.origin);
	VectorCopy (start_v, pml.velocity);

	PM_StepSlideMove_ ();

	// push down the final amount
	VectorCopy (pml.origin, down);
	down[2] -= STEPSIZE;
	trace = pm->trace (pml.origin, pm->mins, pm->maxs, down);
	if (!trace.allsolid)
	{
		VectorCopy (trace.endpos, pml.origin);
	}

#if 0
	VectorSubtract (pml.origin, up, delta);
	up_dist = DotProduct (delta, start_v);

	VectorSubtract (down_o, start_o, delta);
	down_dist = DotProduct (delta, start_v);
#else
	VectorCopy(pml.origin, up);

	// decide which one went farther
    down_dist = (down_o[0] - start_o[0])*(down_o[0] - start_o[0])
        + (down_o[1] - start_o[1])*(down_o[1] - start_o[1]);
    up_dist = (up[0] - start_o[0])*(up[0] - start_o[0])
        + (up[1] - start_o[1])*(up[1] - start_o[1]);
#endif

	if (down_dist > up_dist || trace.plane.normal[2] < MIN_STEP_NORMAL)
	{
		VectorCopy (down_o, pml.origin);
		VectorCopy (down_v, pml.velocity);
		return;
	}
	//!! Special case
	// if we were walking along a plane, then we need to copy the Z over
	pml.velocity[2] = down_v[2];
}




/*
==============
PM_Accelerate

Handles user intended acceleration
==============
*/
/* Kingpin vehicle steering scratch */
float	pm_steer_blend = 0;		/* steering blend factor */
vec3_t	pm_steer_dir = {0, 0, 0};		/* blended steering direction */
vec3_t	pm_steer_vel = {0, 0, 0};		/* normalised current velocity */


/*
==================
PM_Friction

Handles both ground friction and water friction
==================
*/
void PM_Friction (void)
{
	float	*vel;
	float	speed, newspeed, control;
	float	friction;
	float	drop;
	
	if (pm->s.pm_type == PM_CAR)
		return;
	
	vel = pml.velocity;
	
	speed = sqrt(vel[0]*vel[0] +vel[1]*vel[1] + vel[2]*vel[2]);
	if (speed < 1)
	{
		vel[0] = 0;
		vel[1] = 0;
		return;
	}

	drop = 0;

// apply ground friction
	if ((pm->groundentity && pml.groundsurface && !(pml.groundsurface->flags & SURF_SLICK) ) || (pml.ladder) )
	{
		friction = pm_friction;
		if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_BIKE)
			friction = friction * 0.1;
		if (pm->s.pm_type == PM_BIKE && VectorLength (pml.velocity) > 1000)
			friction = friction * 0.3;
		control = speed < pm_stopspeed ? pm_stopspeed : speed;
		drop += control*pml.frametime*friction;
	}

// apply water friction
	if (pm->waterlevel >= 2 && !pml.ladder)
		drop += pm->waterlevel*pm_waterfriction*pml.frametime*speed;
	else if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK)
		drop += pm_waterfriction*pml.frametime*speed*2;

// scale the velocity
	newspeed = speed - drop;
	if (newspeed < 0)
	{
		newspeed = 0;
	}
	newspeed /= speed;

	vel[0] = vel[0] * newspeed;
	vel[1] = vel[1] * newspeed;
	vel[2] = vel[2] * newspeed;
}

void PM_Accelerate (vec3_t wishdir, float wishspeed, float accel)
{
	int			i;
	float		addspeed, currentspeed;
	float		speed;
	vec3_t		veldir;

	if (pm->s.pm_type == PM_CAR)
		return;

	// Kingpin: hovercar / bike get speed dependent acceleration
	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || (pm->s.pm_type == PM_BIKE && pm->cmd.forwardmove >= 0))
	{
		wishspeed = wishspeed + wishspeed;
		accel = (VectorLength (pml.velocity) / (pm_maxspeed + pm_maxspeed) * 0.08 + 0.02) * accel;
		if (pm->s.pm_type == PM_BIKE)
			accel = accel * 0.75;
		if (VectorNormalize2 (pml.velocity, veldir) > 0)
		{
			currentspeed = DotProduct (wishdir, veldir);
			if (currentspeed < 0)
			{
				wishspeed = 0;
				VectorCopy (pml.forward, wishdir);
			}
		}
	}

	if ((pm->s.pm_type != PM_HOVERCAR_GROUND && pm->s.pm_type != PM_BIKE) || pm->groundentity)
	{
		currentspeed = DotProduct (pml.velocity, wishdir);
	addspeed = wishspeed - currentspeed;
	if (addspeed > 0)
		{
			wishspeed = pml.frametime*wishspeed * accel;
			if (wishspeed > addspeed)
				wishspeed = addspeed;
	
	for (i=0 ; i<3 ; i++)
		pml.velocity[i] += wishspeed*wishdir[i];	
}
	}

	// Kingpin: vehicle steering, turn the velocity towards the wish direction
	if (!((pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR) && pm->cmd.forwardmove > 0))
	{
		if (pm->s.pm_type != PM_BIKE)
			return;
		if (VectorLength (pml.velocity) <= 0)
			return;
	}

	speed = VectorNormalize2 (pml.velocity, pm_steer_vel);
	pm_steer_blend = pml.frametime + pml.frametime;
	if (pm->s.pm_type == PM_BIKE && pm->groundentity)
		pm_steer_blend = 1.0;

	if (wishdir[0] == 0 && wishdir[1] == 0)
	{
		if (DotProduct (pm_steer_vel, pml.forward) > 0)
			VectorScale (pml.forward, pm_steer_blend, pm_steer_dir);
		else
			VectorScale (pml.forward, -pm_steer_blend, pm_steer_dir);
	}
	else
	{
		if (DotProduct (pm_steer_vel, pml.forward) > 0)
		{
			if (pm->cmd.forwardmove >= 0)
				VectorScale (wishdir, pm_steer_blend, pm_steer_dir);
			else
				VectorScale (pml.forward, pm_steer_blend, pm_steer_dir);
		}
		else
		{
			if (pm->cmd.forwardmove <= 0)
				return;
			VectorMA (pml.velocity, wishspeed + wishspeed, wishdir, pml.velocity);
		}
	}

	VectorMA (pm_steer_dir, 1.0f - pm_steer_blend, pm_steer_vel, pm_steer_dir);
	VectorNormalize (pm_steer_dir);
	VectorScale (pm_steer_dir, speed, pml.velocity);
}

void PM_AirAccelerate (vec3_t wishdir, float wishspeed, float accel)
{
	int			i;
	float		addspeed, accelspeed, currentspeed, wishspd = wishspeed;
		
	if (wishspd > 30)
		wishspd = 30;
	currentspeed = DotProduct (pml.velocity, wishdir);
	addspeed = wishspd - currentspeed;
	if (addspeed <= 0)
		return;
	accelspeed = accel * wishspeed * pml.frametime;
	if (accelspeed > addspeed)
		accelspeed = addspeed;

	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_BIKE)
		accelspeed *= 0.6;
	
	for (i=0 ; i<3 ; i++)
		pml.velocity[i] += accelspeed*wishdir[i];	
}

/*
=============
PM_AddCurrents
=============
*/
void PM_AddCurrents (vec3_t	wishvel)
{
	vec3_t	v;
	float	s;

	//
	// account for ladders
	//

	if (pml.ladder && fabs(pml.velocity[2]) <= 200)
	{
		if (PM_EasyLaddersEnabled ())
		{
			float		nx = pml.ladder_normal[0];
			float		ny = pml.ladder_normal[1];
			float		tx_u = -ny;
			float		ty_u = nx;
			float		away = wishvel[0] * nx + wishvel[1] * ny;
			float		wish_horiz = sqrtf (wishvel[0] * wishvel[0] + wishvel[1] * wishvel[1]);

			/* Require a deliberate push away from the ladder (e.g. S backpedal or turning away + W)
			 * so small aim wobbles (away 10..60 u/s) never cause hair-trigger drops. */
			pml.ladder_detach = (away > 80.0f && away > 0.35f * wish_horiz) ? true : false;
			if (pml.ladder_detach)
			{
				/* Moving away from ladder: keep full horizontal intent so player
				 * disengages smoothly instead of sticking at 25 u/s. */
				if (pm->cmd.upmove > 0)
					wishvel[2] = 200;
				else if (pm->cmd.upmove < 0)
					wishvel[2] = -200;
				else
					wishvel[2] = 0;
			}
			else
			{
				const float	into_limit = -25.0f;
				const float	fwd_tan_limit = 28.0f;
				const float	strafe_tan_limit = 64.0f;
				float		fwd_tan = (pml.forward[0] * tx_u + pml.forward[1] * ty_u) * pm->cmd.forwardmove;
				float		side_tan = (pml.right[0] * tx_u + pml.right[1] * ty_u) * pm->cmd.sidemove;
				float		tan_out, tan_max, clamped_away;

				if ((pm->viewangles[PITCH] <= -5) && (pm->cmd.forwardmove > 0))
					wishvel[2] = 200;
				else if ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0))
					wishvel[2] = -200;
				else if (pm->cmd.upmove > 0)
					wishvel[2] = 200;
				else if (pm->cmd.upmove < 0)
					wishvel[2] = -200;
				else
					wishvel[2] = 0;

				/* Separate unintentional tangential slide from angled W (tight ~28 u/s rung grip)
				 * from deliberate A/D strafing (controlled ~64 u/s sideways speed). */
				if (fwd_tan > fwd_tan_limit)
					fwd_tan = fwd_tan_limit;
				else if (fwd_tan < -fwd_tan_limit)
					fwd_tan = -fwd_tan_limit;

				if (side_tan > strafe_tan_limit)
					side_tan = strafe_tan_limit;
				else if (side_tan < -strafe_tan_limit)
					side_tan = -strafe_tan_limit;

				tan_out = fwd_tan + side_tan;
				tan_max = (pm->cmd.sidemove != 0) ? strafe_tan_limit : fwd_tan_limit;
				if (tan_out > tan_max)
					tan_out = tan_max;
				else if (tan_out < -tan_max)
					tan_out = -tan_max;

				/* Clamp normal component to [-25, 0] while latched: gentle push into rungs for
				 * clean climb/ledge top-out, and zero outward drift from small aim wobbles. */
				clamped_away = away;
				if (clamped_away < into_limit)
					clamped_away = into_limit;
				else if (clamped_away > 0.0f)
					clamped_away = 0.0f;

				wishvel[0] = clamped_away * nx + tan_out * tx_u;
				wishvel[1] = clamped_away * ny + tan_out * ty_u;
			}
		}
		else
		{
			if ((pm->viewangles[PITCH] <= -15) && (pm->cmd.forwardmove > 0))
				wishvel[2] = 200;
			else if ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0))
				wishvel[2] = -200;
			else if (pm->cmd.upmove > 0)
				wishvel[2] = 200;
			else if (pm->cmd.upmove < 0)
				wishvel[2] = -200;
			else
				wishvel[2] = 0;

			// limit horizontal speed when on a ladder
			if (wishvel[0] < -25)
				wishvel[0] = -25;
			else if (wishvel[0] > 25)
				wishvel[0] = 25;

			if (wishvel[1] < -25)
				wishvel[1] = -25;
			else if (wishvel[1] > 25)
				wishvel[1] = 25;
		}
	}


	//
	// add water currents
	//

	if (pm->watertype & MASK_CURRENT)
	{
		VectorClear (v);

		if (pm->watertype & CONTENTS_CURRENT_0)
			v[0] += 1;
		if (pm->watertype & CONTENTS_CURRENT_90)
			v[1] += 1;
		if (pm->watertype & CONTENTS_CURRENT_180)
			v[0] -= 1;
		if (pm->watertype & CONTENTS_CURRENT_270)
			v[1] -= 1;
		if (pm->watertype & CONTENTS_CURRENT_UP)
			v[2] += 1;
		if (pm->watertype & CONTENTS_CURRENT_DOWN)
			v[2] -= 1;

		s = pm_waterspeed;
		if ((pm->waterlevel == 1) && (pm->groundentity))
			s /= 2;

		VectorMA (wishvel, s, v, wishvel);
	}

	//
	// add conveyor belt velocities
	//

	if (pm->groundentity)
	{
		VectorClear (v);

		if (pml.groundcontents & CONTENTS_CURRENT_0)
			v[0] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_90)
			v[1] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_180)
			v[0] -= 1;
		if (pml.groundcontents & CONTENTS_CURRENT_270)
			v[1] -= 1;
		if (pml.groundcontents & CONTENTS_CURRENT_UP)
			v[2] += 1;
		if (pml.groundcontents & CONTENTS_CURRENT_DOWN)
			v[2] -= 1;

		VectorMA (wishvel, 100 /* pm->groundentity->speed */, v, wishvel);
	}
}


/*
===================
PM_WaterMove

===================
*/
void PM_WaterMove (void)
{
	int		i;
	vec3_t	wishvel;
	float	wishspeed;
	vec3_t	wishdir;

//
// user intentions
//
	for (i=0 ; i<3 ; i++)
		wishvel[i] = pml.forward[i]*pm->cmd.forwardmove + pml.right[i]*pm->cmd.sidemove;

	if (!pm->cmd.forwardmove && !pm->cmd.sidemove && !pm->cmd.upmove)
		wishvel[2] -= 60;		// drift towards bottom
	else
		wishvel[2] += pm->cmd.upmove;

	PM_AddCurrents (wishvel);

	VectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	if (wishspeed > pm_maxspeed)
	{
		VectorScale (wishvel, pm_maxspeed/wishspeed, wishvel);
		wishspeed = pm_maxspeed;
	}
	wishspeed *= 0.5;

	PM_Accelerate (wishdir, wishspeed, pm_wateraccelerate);

	PM_StepSlideMove ();
}


/*
===================
PM_AirMove

===================
*/
// Function shape contributed by a Kingpin community member (FREDZ) on 2026-11-25; the acceleration variables
// follow the original game (hovercar pm_hovercar_accel, everything else pm_accelerate).
void PM_AirMove (void)
{
	int			i;
	vec3_t		wishvel;
	float		fmove, smove;
	vec3_t		wishdir;
	float		wishspeed;
	float		maxspeed;

	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.sidemove;
	
	//FREDZ Kingpin: bikes reverse very slowly
	if (pm->s.pm_type == PM_BIKE && fmove < 0)
		fmove *= 0.1;

	if (pm->s.pm_type == PM_HOVERCAR)
	{
		// full 3D movement
		pml.right[2] = 0;
	VectorNormalize (pml.forward);
	VectorNormalize (pml.right);

		for (i = 0; i < 3; i++)
			wishvel[i] = pml.forward[i]*fmove + pml.right[i]*smove;

		wishvel[2] += pm->cmd.upmove;
		PM_AddCurrents (wishvel);

		VectorCopy (wishvel, wishdir);
		wishspeed = VectorNormalize(wishdir);
	}
	else
	{
		if (pm->s.pm_type != PM_HOVERCAR_GROUND && pm->s.pm_type == PM_BIKE)//FREDZ Kingpin
			smove = 0;

		// normal (Quake II)
		for (i=0 ; i<2 ; i++)
		wishvel[i] = pml.forward[i]*fmove + pml.right[i]*smove;
	wishvel[2] = 0;

	PM_AddCurrents (wishvel);

	VectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);
	}


//
// clamp to server defined max speed
//
	maxspeed = (pm->s.pm_flags & PMF_DUCKED) ? pm_duckspeed : pm_maxspeed;

	//FREDZ Kingpin: vehicles go faster
	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_BIKE)
	{
		maxspeed *= 2.0f;
	}

	if (wishspeed > maxspeed)
	{
		VectorScale (wishvel, maxspeed/wishspeed, wishvel);
		wishspeed = maxspeed;
	}
	
	//FREDZ Kingpin
	if (pm->s.pm_type == PM_HOVERCAR)
	{
		PM_Accelerate(wishdir, wishspeed, pm_hovercar_accel);

		if (pml.velocity[0] || pml.velocity[1] || pml.velocity[2])
			PM_StepSlideMove();

		return;
	}

	//FREDZ Kingpin Jetpack
	if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK && !pm->groundentity)
	{
		// as the original game: pm_accelerate / 6
		PM_Accelerate(wishdir, wishspeed, pm_accelerate * 0.16666667f);

		if (pml.velocity[0] || pml.velocity[1] || pml.velocity[2])
			PM_StepSlideMove();

		return;
	}
	
	if ( pml.ladder )
	{
		float	ladder_accel = pm_accelerate;
		if (PM_EasyLaddersEnabled () && !pml.ladder_detach && pm->cmd.sidemove != 0
			&& wishspeed > 0.0f && wishspeed < pm_stopspeed)
		{
			/* Compensate for pm_stopspeed friction floor (600 u/s^2) so deliberate stationary
			 * A/D ladder strafing reaches its controlled ~64 u/s cap crisply instead of sluggishly. */
			ladder_accel = pm_accelerate * (pm_stopspeed / wishspeed);
		}
		PM_Accelerate (wishdir, wishspeed, ladder_accel);
		if (!wishvel[2])
		{
			if (pml.ladder_detach && PM_EasyLaddersEnabled ())
			{
				pml.velocity[2] -= pm->s.gravity * pml.frametime;
			}
			else if (pml.velocity[2] > 0)
			{
				pml.velocity[2] -= pm->s.gravity * pml.frametime;
				if (pml.velocity[2] < 0)
					pml.velocity[2]  = 0;
			}
			else
			{
				pml.velocity[2] += pm->s.gravity * pml.frametime;
				if (pml.velocity[2] > 0)
					pml.velocity[2]  = 0;
			}
		}
		PM_StepSlideMove ();
		return;
	}
	else
	{
		if ( !pm->groundentity )
	{
			if (pm->s.pm_type != PM_HOVERCAR_GROUND && pm->s.pm_type != PM_BIKE)
			{
				PM_AirAccelerate(wishdir, wishspeed, pm_accelerate);
				pml.velocity[2] = pml.velocity[2] - pm->s.gravity * pml.frametime;
				PM_StepSlideMove ();
				return;
			}
		}

		if (pm->groundentity)
			pml.velocity[2] = 0;
	}

	PM_Accelerate (wishdir, wishspeed, pm_accelerate);
		// add gravity
		pml.velocity[2] -= pm->s.gravity * pml.frametime;

	if (pm->s.pm_type == PM_HOVERCAR_GROUND ||
		pm->s.pm_type == PM_BIKE ||
		pml.velocity[0] != 0 ||
		pml.velocity[1] != 0)
	{
		PM_StepSlideMove ();
	}

	if ( pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE )
	{
		vec3_t start;
		vec3_t end;
		vec3_t right;
		vec3_t ground_pos;
		vec3_t ground_angles;
		trace_t trace;

		if ( pm->s.pm_type != PM_BIKE )
		{
			VectorMA(pml.origin, 10.0, pml.right, start);
			start[2] = pml.origin[2];
			VectorCopy(start, end);
			end[2] -= 128;
			trace = pm->trace(start, pm_vehicle_mins, pm_vehicle_maxs, end);
			VectorCopy(trace.endpos, right);
			VectorMA(pml.origin, -10.0, pml.right, start);
			start[2] = pml.origin[2];
			VectorCopy(start, end);
			end[2] -= 128;
			trace = pm->trace(start, pm_vehicle_mins, pm_vehicle_maxs, end);
			VectorSubtract(trace.endpos, right, ground_pos);
			VectorNormalize(ground_pos);
			vectoangles(ground_pos, ground_angles);
			pm_vehicle_vec[2] = ground_angles[0];

			if ( ground_angles[0] > 180.0 )
			{
				pm_vehicle_vec[2] = ground_angles[0] - 360.0;
			}

			if ( pm_vehicle_vec[2] < -180.0 )
			{
				pm_vehicle_vec[2] = pm_vehicle_vec[2] + 360.0;
			}
		}
		else
		{
			pm_vehicle_vec[2] = 0;
		}
		VectorMA(pml.origin, 10, pml.forward, start);
		start[2] = pml.origin[2];
		VectorCopy(start, end);
		end[2] -= 128;
		trace = pm->trace(start, pm_vehicle_mins, pm_vehicle_maxs, end);
		VectorCopy(trace.endpos, right);
		VectorMA(pml.origin, -10, pml.forward, start);
		start[2] = pml.origin[2];
		VectorCopy(start, end);
		end[2] -= 128;
		trace = pm->trace(start, pm_vehicle_mins, pm_vehicle_maxs, end);
		VectorSubtract(trace.endpos, right, ground_pos);
		VectorNormalize(ground_pos);
		vectoangles(ground_pos, ground_angles);
		pm_vehicle_vec[0] = -ground_angles[0];
		if ( pm_vehicle_vec[0] > 180.0 )
		{
			pm_vehicle_vec[0] = pm_vehicle_vec[0] - 360.0;
		}
		if ( pm_vehicle_vec[0] < -180.0 )
		{
			pm_vehicle_vec[0] = pm_vehicle_vec[0] + 360.0;
		}
		pm_vehicle_vec[1] = 0;
	}
}



/*
=============
PM_CatagorizePosition
=============
*/
void PM_CatagorizePosition (void)
{
	vec3_t		point;
	int			cont;
	trace_t		trace;
	float		sample1;
	float		sample2;
	int			vehicle;

// if the player hull point one unit down is solid, the player
// is on ground

// see if standing on something solid	
	point[0] = pml.origin[0];
	point[1] = pml.origin[1];
	point[2] = pml.origin[2] - 0.25;
	// Kingpin: vehicles may rise faster before they leave the ground
	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_BIKE)
		vehicle = 1;
	else
		vehicle = 0;

	if (pml.velocity[2] > (vehicle * 5 + 5) * 36) //!!ZOID changed from 100 to 180 (ramp accel)
	{
		pm->s.pm_flags &= ~PMF_ON_GROUND;
		pm->groundentity = NULL;
	}
	else
	{
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, point);
		pml.groundplane = trace.plane;
		pml.groundsurface = trace.surface;
		pml.groundcontents = trace.contents;

		// Kingpin: footstep type from the surface flags
		if (trace.surface->flags & SURF_CONCRETE)
			pm->footsteptype = 0;
		else if (trace.surface->flags & SURF_FABRIC)
			pm->footsteptype = 1;
		else if (trace.surface->flags & SURF_GRAVEL)
			pm->footsteptype = 2;
		else if (trace.surface->flags & SURF_METAL)
			pm->footsteptype = 3;
		else if (trace.surface->flags & SURF_METAL_L)
			pm->footsteptype = 4;
		else if (trace.surface->flags & SURF_SNOW)
			pm->footsteptype = 5;
		else if (trace.surface->flags & SURF_TILE)
			pm->footsteptype = 6;
		else if (trace.surface->flags & SURF_WOOD)
			pm->footsteptype = 7;
		else if (trace.surface->flags & SURF_WATER)
			pm->footsteptype = 8;
		else
			pm->footsteptype = 0;

		if (!trace.ent || (trace.plane.normal[2] < 0.7 && !trace.startsolid) )
		{
			pm->groundentity = NULL;
			pm->s.pm_flags &= ~PMF_ON_GROUND;
		}
		else
		{
			pm->groundentity = trace.ent;

			// hitting solid ground will end a waterjump
			if (pm->s.pm_flags & PMF_TIME_WATERJUMP)
			{
				pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
				pm->s.pm_time = 0;
			}

			if (! (pm->s.pm_flags & PMF_ON_GROUND) )
			{	// just hit the ground
				pm->s.pm_flags |= PMF_ON_GROUND;
				// don't do landing time if we were just going down a slope
				if (pml.velocity[2] < -200)
				{
					pm->s.pm_flags |= PMF_TIME_LAND;
					// don't allow another jump for a little while
					if (pml.velocity[2] < -400)
						pm->s.pm_time = 25;	
					else
						pm->s.pm_time = 18;
				}
			}

			// Kingpin repeats the landing test (a no-op the second time)
			if (! (pm->s.pm_flags & PMF_ON_GROUND) )
			{	// just hit the ground
				pm->s.pm_flags |= PMF_ON_GROUND;
				// don't do landing time if we were just going down a slope
				if (pml.velocity[2] < -200)
				{
					pm->s.pm_flags |= PMF_TIME_LAND;
					// don't allow another jump for a little while
					if (pml.velocity[2] < -400)
						pm->s.pm_time = 25;
					else
						pm->s.pm_time = 18;
				}
			}
		}

		if (pm->numtouch < MAXTOUCH && trace.ent)
		{
			pm->touchents[pm->numtouch] = trace.ent;
			pm->numtouch++;
		}
	}

//
// get waterlevel, accounting for ducking
//
	pm->waterlevel = 0;
	pm->watertype = 0;

	sample2 = pm->viewheight - pm->mins[2];
	if (pm_rules_mask & PMR_WATERLEVEL_FIX)
		sample1 = sample2 * 0.6f; // MH: weapon is higher than half way up
	else
		sample1 = sample2 * 0.5f;

	point[2] = pml.origin[2] + pm->mins[2] + 1;	
	cont = pm->pointcontents (point);

	if (cont & MASK_WATER)
	{
		pm->watertype = cont;
		pm->waterlevel = 1;
		point[2] = pml.origin[2] + pm->mins[2] + sample1;
		cont = pm->pointcontents (point);
		if (cont & MASK_WATER)
		{
			pm->waterlevel = 2;
			point[2] = pml.origin[2] + pm->mins[2] + sample2;
			cont = pm->pointcontents (point);
			if (cont & MASK_WATER)
				pm->waterlevel = 3;
		}
	}

	// Kingpin: wading in shallow water uses the water footstep
	if (pm->waterlevel == 1)
		pm->footsteptype = 8;
}


/*
=============
PM_CheckJump
=============
*/
void PM_CheckJump (void)
{
	trace_t	trace;
	vec3_t	end;

	if (pm->s.pm_type == PM_NORMAL_WITH_JETPACK)
	{	// jetpack: up / down thrust instead of jumping
		if (pm->cmd.upmove != 0)
		{
			pml.velocity[2] += (float)(pm->cmd.upmove > 0 ? 3 : 0) * pm->cmd.upmove * pml.frametime;
			if (pm->cmd.upmove > 0)
			{
				if (pml.velocity[2] > 500)
					pml.velocity[2] = 500;
			}
			if (pm->cmd.upmove < 0 && pml.velocity[2] < 300)
				pml.velocity[2] = -300;
			pm->groundentity = NULL;
			return;
		}
		return;
	}

	if (pm->s.pm_flags & PMF_TIME_LAND)
	{	// hasn't been long enough since landing to jump again
		return;
	}

	if (pm->s.pm_type == PM_BIKE)
		return;

	if (pm->cmd.upmove < 10)
	{	// not holding jump
		pm->s.pm_flags &= ~PMF_JUMP_HELD;
		return;
	}

	// must wait for jump to be released
	if (pm->s.pm_flags & PMF_JUMP_HELD)
		return;

	if (pm->s.pm_type == PM_DEAD)
		return;

	if (pm->waterlevel >= 2)
	{	// swimming, not jumping
		pm->groundentity = NULL;

		if (pml.velocity[2] <= -300)
			return;

		if (pm->watertype == CONTENTS_WATER)
			pml.velocity[2] = 100;
		else if (pm->watertype == CONTENTS_SLIME)
			pml.velocity[2] = 80;
		else
			pml.velocity[2] = 50;
		return;
	}

	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR)
	{	// hovercar: lift off while close to the ground
		VectorCopy (pml.origin, end);
		end[2] -= 48.0;
		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);
		if (trace.fraction < 1)
		{
			pml.velocity[2] += pml.frametime * 500.0;
			if (pml.velocity[2] > 300.0)
			{
				pml.velocity[2] = 300;
				return;
			}
			if (pml.velocity[2] > 0.0)
				pm->groundentity = NULL;
		}
		return;
	}

	if (pm->groundentity == NULL)
		return;		// in air, so no effect

	pm->s.pm_flags |= PMF_JUMP_HELD;

	pm->groundentity = NULL;
	pml.velocity[2] += 270;
	if (pml.velocity[2] < 270)
		pml.velocity[2] = 270;
}


/*
=============
PM_CheckSpecialMovement
=============
*/
void PM_CheckSpecialMovement (void)
{
	vec3_t	spot;
	int		cont;
	vec3_t	flatforward;
	trace_t	trace;

	// MH: don't do ladders or waterjumps if dead
	if ((pm_rules_mask & PMR_DEADHEIGHT_FIX) && pm->s.pm_type >= PM_DEAD)
		return;

	if (pm->s.pm_time)
		return;

	pml.ladder = false;
	pml.ladder_detach = false;
	VectorClear (pml.ladder_normal);

	// check for ladder
	flatforward[0] = pml.forward[0];
	flatforward[1] = pml.forward[1];
	flatforward[2] = 0;
	VectorNormalize (flatforward);

	VectorMA (pml.origin, 1, flatforward, spot);
	trace = pm->trace (pml.origin, pm->mins, pm->maxs, spot);
	if (!((trace.fraction < 1) && (trace.contents & CONTENTS_LADDER))
		&& PM_EasyLaddersEnabled () && !pm->groundentity && fabsf (pml.velocity[2]) <= 200.0f)
	{
		/* Airborne side-glance / angled-approach retention: probe 1.5u at +/-45 deg from flatforward
		 * so glancing sideways mid-climb never drops you, while never grabbing ladders behind your back. */
		static const float	diag_s = 0.70710678f;
		vec3_t				flatright, probe_dir;
		int					k;

		flatright[0] = flatforward[1];
		flatright[1] = -flatforward[0];
		flatright[2] = 0;

		for (k = 0; k < 2; k++)
		{
			float	sgn = (k == 0) ? 1.0f : -1.0f;
			trace_t	dtrace;

			probe_dir[0] = (flatforward[0] + sgn * flatright[0]) * diag_s;
			probe_dir[1] = (flatforward[1] + sgn * flatright[1]) * diag_s;
			probe_dir[2] = 0;
			VectorMA (pml.origin, 1.5f, probe_dir, spot);
			dtrace = pm->trace (pml.origin, pm->mins, pm->maxs, spot);
			if ((dtrace.fraction < 1) && (dtrace.contents & CONTENTS_LADDER))
			{
				float	hnx = dtrace.plane.normal[0];
				float	hny = dtrace.plane.normal[1];
				float	hlen = sqrtf (hnx * hnx + hny * hny);
				if (hlen >= 0.001f)
				{
					hnx /= hlen;
					hny /= hlen;
					/* Front-hemisphere check: ladder face must not be behind the player's back */
					if (flatforward[0] * hnx + flatforward[1] * hny <= 0.05f)
					{
						trace = dtrace;
						break;
					}
				}
			}
		}
	}
	if ((trace.fraction < 1) && (trace.contents & CONTENTS_LADDER))
	{
		pml.ladder = true;
		pml.ladder_normal[0] = trace.plane.normal[0];
		pml.ladder_normal[1] = trace.plane.normal[1];
		pml.ladder_normal[2] = 0;
		if (VectorNormalize (pml.ladder_normal) < 0.001f)
		{
			pml.ladder_normal[0] = -flatforward[0];
			pml.ladder_normal[1] = -flatforward[1];
			pml.ladder_normal[2] = 0;
		}
		if (PM_EasyLaddersEnabled () && pm->groundentity)
		{
			float		raw_x = flatforward[0] * pm->cmd.forwardmove + pml.right[0] * pm->cmd.sidemove;
			float		raw_y = flatforward[1] * pm->cmd.forwardmove + pml.right[1] * pm->cmd.sidemove;
			float		away = raw_x * pml.ladder_normal[0] + raw_y * pml.ladder_normal[1];
			float		tx = raw_x - away * pml.ladder_normal[0];
			float		ty = raw_y - away * pml.ladder_normal[1];
			float		side = sqrtf (tx * tx + ty * ty);
			qboolean	want_up = ((pm->viewangles[PITCH] <= -5) && (pm->cmd.forwardmove > 0)) || (pm->cmd.upmove > 0);
			qboolean	want_down = ((pm->viewangles[PITCH] >= 15) && (pm->cmd.forwardmove > 0)) || (pm->cmd.upmove < 0);
			qboolean	push_into = (-away > 40.0f && -away >= side * 0.7f) ? true : false;
			qboolean	walking_away = (away > 20.0f) ? true : false;
			qboolean	passing_sideways = (side > 25.0f && -away < side * 0.85f) ? true : false;

			/* On the ground, latch cleanly when actively pressing into the ladder face to climb,
			 * while refusing to glue when walking away, brushing past sideways, or walking level. */
			if (walking_away)
				pml.ladder = false;
			else if (push_into && (want_up || want_down))
				pml.ladder = true;
			else if (passing_sideways || (!want_up && !want_down))
				pml.ladder = false;
		}
	}

	// check for water jump
	if (pm->waterlevel != 2)
		return;

	VectorMA (pml.origin, 30, flatforward, spot);
	spot[2] += (pm_rules_mask & PMR_WATERLEVEL_FIX) ? 10 : 4;
	cont = pm->pointcontents (spot);
	if (!(cont & CONTENTS_SOLID))
		return;

	spot[2] += (pm_rules_mask & PMR_WATERLEVEL_FIX) ? 22 : 16;
	cont = pm->pointcontents (spot);
	if (cont)
		return;
	// jump out of water
	VectorScale (flatforward, 50, pml.velocity);
	pml.velocity[2] = 350;

	pm->s.pm_flags |= PMF_TIME_WATERJUMP;
	pm->s.pm_time = 255;
}


/*
===============
PM_FlyMove
===============
*/
void PM_FlyMove (qboolean doclip)
{
	float	maxspeed;
	float	speed, drop, friction, control, newspeed;
	float	currentspeed, addspeed, accelspeed;
	int			i;
	vec3_t		wishvel;
	float		fmove, smove;
	vec3_t		wishdir;
	float		wishspeed;
	vec3_t		end;
	trace_t	trace;

	pm->viewheight = (pm_rules_mask & PMR_FLYVIEW_36) ? 36.0f : 40.0f;

	// friction

	speed = VectorLength (pml.velocity);
	if (speed < 1)
	{
		VectorCopy (vec3_origin, pml.velocity);
	}
	else
	{
		drop = 0;

		friction = pm_friction*1.5;	// extra friction
		control = speed < pm_stopspeed ? pm_stopspeed : speed;
		drop += control*friction*pml.frametime;

		// scale the velocity
		newspeed = speed - drop;
		if (newspeed < 0)
			newspeed = 0;
		newspeed /= speed;

		VectorScale (pml.velocity, newspeed, pml.velocity);
	}

	// accelerate
	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.sidemove;
	
	VectorNormalize (pml.forward);
	VectorNormalize (pml.right);

	maxspeed = pm_maxspeed;

	if (pm->s.pm_type == PM_SPECTATOR)
	{
		fmove = fmove * 3;
		maxspeed = maxspeed * 3;
	}

	for (i=0 ; i<3 ; i++)
		wishvel[i] = pml.forward[i]*fmove + pml.right[i]*smove;
	wishvel[2] += pm->cmd.upmove;

	VectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	//
	// clamp to server defined max speed
	//
	if (wishspeed > maxspeed)
	{
		VectorScale (wishvel, maxspeed/wishspeed, wishvel);
		wishspeed = maxspeed;
	}


	currentspeed = DotProduct(pml.velocity, wishdir);
	addspeed = wishspeed - currentspeed;
	if (addspeed <= 0)
		return;
	accelspeed = pm_accelerate*pml.frametime*wishspeed;
	if (accelspeed > addspeed)
		accelspeed = addspeed;
	
	for (i=0 ; i<3 ; i++)
		pml.velocity[i] += accelspeed*wishdir[i];	

	if (doclip) {
		for (i=0 ; i<3 ; i++)
			end[i] = pml.origin[i] + pml.frametime * pml.velocity[i];

		trace = pm->trace (pml.origin, pm->mins, pm->maxs, end);

		VectorCopy (trace.endpos, pml.origin);
	} else {
		// move
		VectorMA (pml.origin, pml.frametime, pml.velocity, pml.origin);
	}
}


/*
==============
PM_CheckDuck

Sets mins, maxs, and pm->viewheight
==============
*/
void PM_CheckDuck (void)
{
	trace_t	trace;

	pm->mins[0] = -16;
	pm->mins[1] = -16;

	pm->maxs[0] = 16;
	pm->maxs[1] = 16;

	if (pm->s.pm_type == PM_GIB)
	{
		pm->mins[2] = 0;
		pm->maxs[2] = 16;
		pm->viewheight = 8;
		return;
	}

	pm->mins[2] = -24;

	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_BIKE)
	{
		pm->mins[2] = -2;
	}
	else if (pm->s.pm_type == PM_DEAD)
	{
		if (pm_rules_mask & PMR_DEADHEIGHT_FIX)
		{
			pm->maxs[2] = -4;
			pm->viewheight = -8;
			return;
		}
		pm->s.pm_flags |= PMF_DUCKED;
	}
	else if (pm->cmd.upmove < 0 && (pm->s.pm_flags & PMF_ON_GROUND) )
	{	// duck
		pm->s.pm_flags |= PMF_DUCKED;
	}
	else
	{	// stand up if possible
		if (pm->s.pm_flags & PMF_DUCKED)
		{
			// try to stand up
			pm->maxs[2] = 48;
			trace = pm->trace (pml.origin, pm->mins, pm->maxs, pml.origin);
			if (!trace.allsolid)
				pm->s.pm_flags &= ~PMF_DUCKED;
		}
	}

	if (pm->s.pm_flags & PMF_DUCKED)
	{
		pm->maxs[2] = 24;
		pm->viewheight = 18;
	}
	else
	{
		pm->maxs[2] = 48;
		pm->viewheight = 36;
	}

	if (pm->s.pm_type == PM_HOVERCAR_GROUND || pm->s.pm_type == PM_HOVERCAR || pm->s.pm_type == PM_BIKE)
	{
		pm->mins[0] = pm->mins[1] = -32;
		pm->maxs[0] = pm->maxs[1] = 32;
	}
}


/*
==============
PM_DeadMove
==============
*/
void PM_DeadMove (void)
{
	float	forward;

	if (!pm->groundentity)
		return;

	// extra friction

	forward = VectorLength (pml.velocity);
	forward -= 20;
	if (forward <= 0)
	{
		VectorClear (pml.velocity);
	}
	else
	{
		VectorNormalize (pml.velocity);
		VectorScale (pml.velocity, forward, pml.velocity);
	}
}


qboolean	PM_GoodPosition (void)
{
	trace_t	trace;
	vec3_t	origin, end;
	int		i;

	if (pm->s.pm_type == PM_SPECTATOR)
		return true;

	for (i=0 ; i<3 ; i++)
		origin[i] = end[i] = pm_origin32[i]*0.125f;
	trace = pm->trace (origin, pm->mins, pm->maxs, end);

	return !trace.allsolid;
}

/*
================
PM_SnapPosition

On exit, the origin will have a value that is pre-quantized to the 0.125
precision of the network channel and in a valid position.
================
*/
void PM_SnapPosition (void)
{
	int		sign[3];
	int		i, j, bits;
	int		base[3];
	// try all single bits first
	static int jitterbits[8] = {0,4,1,2,3,5,6,7};

	// snap velocity to eigths (saturating cleanly instead of wrapping on 16-bit overflow or NaN)
	if (pm_rules_mask & PMR_ROUND_VELOCITY)
	{
		for (i=0 ; i<3 ; i++)
		{
			pm_velocity32[i] = PM_FixedVel (pml.velocity[i] * 8.0f + (pml.velocity[i] < 0.0f ? -0.5f : 0.5f), pm_velocity32[i]);
			pm->s.velocity[i] = PM_ClampShort (pm_velocity32[i]);
		}
	}
	else
	{
		for (i=0 ; i<3 ; i++)
		{
			pm_velocity32[i] = PM_FixedVel (pml.velocity[i] * 8.0f, pm_velocity32[i]);
			pm->s.velocity[i] = PM_ClampShort (pm_velocity32[i]);
		}
	}

	for (i=0 ; i<3 ; i++)
	{
		if (pm_snap_nearest)
		{
			// kpded2's "snp": round to the nearest eighth; the jitter goes towards the exact position
			pm_origin32[i] = (int)(pml.origin[i] * 8 + (pml.origin[i] < 0 ? -0.5f : 0.5f));
			if (pm_origin32[i] * 0.125f == pml.origin[i])
				sign[i] = 0;
			else if (pm_origin32[i] * 0.125f < pml.origin[i])
				sign[i] = 1;
			else
				sign[i] = -1;
			continue;
		}
		pm_origin32[i] = (int)(pml.origin[i] * 8);
		if (pml.origin[i] >= 0)
			sign[i] = 1;
		else
			sign[i] = -1;
	}
	base[0] = pm_origin32[0];
	base[1] = pm_origin32[1];
	base[2] = pm_origin32[2];

	// try all combinations
	for (j=0 ; j<8 ; j++)
	{
		bits = jitterbits[j];
		pm_origin32[0] = base[0];
		pm_origin32[1] = base[1];
		pm_origin32[2] = base[2];
		for (i=0 ; i<3 ; i++)
			if (bits & (1<<i) )
				pm_origin32[i] += sign[i];

		if (PM_GoodPosition ())
		{
			for (i=0 ; i<3 ; i++)
				pm->s.origin[i] = PM_ClampShort (pm_origin32[i]);
			return;
		}
	}

	// go back to the last position
	pm_origin32[0] = pml.previous_origin32[0];
	pm_origin32[1] = pml.previous_origin32[1];
	pm_origin32[2] = pml.previous_origin32[2];
	for (i=0 ; i<3 ; i++)
		pm->s.origin[i] = PM_ClampShort (pm_origin32[i]);
//	Com_DPrintf ("using previous_origin\n");
}

#if 0
//NO LONGER USED
/*
================
PM_InitialSnapPosition

================
*/
void PM_InitialSnapPosition (void)
{
	int		x, y, z;
	short	base[3];

	VectorCopy (pm->s.origin, base);

	for (z=1 ; z>=-1 ; z--)
	{
		pm->s.origin[2] = base[2] + z;
		for (y=1 ; y>=-1 ; y--)
		{
			pm->s.origin[1] = base[1] + y;
			for (x=1 ; x>=-1 ; x--)
			{
				pm->s.origin[0] = base[0] + x;
				if (PM_GoodPosition ())
				{
					pml.origin[0] = pm->s.origin[0]*0.125;
					pml.origin[1] = pm->s.origin[1]*0.125;
					pml.origin[2] = pm->s.origin[2]*0.125;
					VectorCopy (pm->s.origin, pml.previous_origin);
					return;
				}
			}
		}
	}

	Com_DPrintf ("Bad InitialSnapPosition\n");
}
#else

#endif
/*
================
PM_InitialSnapPosition

================
*/
void PM_InitialSnapPosition(void)
{
	int        x, y, z;
	int        base[3];
	static const int offset_fix[3] = { 0, -1, 1 };
	static const int offset_stock[3] = { 1, 0, -1 };
	const int *offset = (pm_rules_mask & PMR_SNAP_ORDER_FIX) ? offset_fix : offset_stock;

	base[0] = pm_origin32[0];
	base[1] = pm_origin32[1];
	base[2] = pm_origin32[2];

	for ( z = 0 ; z < 3 ; z++) {
		pm_origin32[2] = base[2] + offset[z];
		for ( y = 0 ; y < 3 ; y++) {
			pm_origin32[1] = base[1] + offset[y];
			for ( x = 0 ; x < 3 ; x++) {
				pm_origin32[0] = base[0] + offset[x];
				if (PM_GoodPosition ()) {
					pml.origin[0] = pm_origin32[0]*0.125f;
					pml.origin[1] = pm_origin32[1]*0.125f;
					pml.origin[2] = pm_origin32[2]*0.125f;
					pml.previous_origin32[0] = pm_origin32[0];
					pml.previous_origin32[1] = pm_origin32[1];
					pml.previous_origin32[2] = pm_origin32[2];
					pml.previous_origin[0] = (float)pm_origin32[0];
					pml.previous_origin[1] = (float)pm_origin32[1];
					pml.previous_origin[2] = (float)pm_origin32[2];
					pm->s.origin[0] = PM_ClampShort (pm_origin32[0]);
					pm->s.origin[1] = PM_ClampShort (pm_origin32[1]);
					pm->s.origin[2] = PM_ClampShort (pm_origin32[2]);
					return;
				}
			}
		}
	}

	pm_origin32[0] = base[0];
	pm_origin32[1] = base[1];
	pm_origin32[2] = base[2];
	Com_DPrintf ("Bad InitialSnapPosition\n");
}

/*
================
PM_ClampPitch

The limit of looking up or down, in degrees from the horizontal (negative is up)
================
*/
float PM_ClampPitch (float pitch)
{
	if (pitch > 89)
		return 89;
	if (pitch < -89)
		return -89;
	return pitch;
}

/*
================
PM_ClampAngles

================
*/
void PM_ClampAngles (void)
{
	short	temp;
	int		i;

	if (pm->s.pm_flags & PMF_TIME_TELEPORT)
	{
		pm->viewangles[YAW] = SHORT2ANGLE(pm->cmd.angles[YAW] + pm->s.delta_angles[YAW]);
		pm->viewangles[PITCH] = 0;
		pm->viewangles[ROLL] = 0;
	}
	else
	{
		// circularly clamp the angles with deltas
		for (i=0 ; i<3 ; i++)
		{
			temp = pm->cmd.angles[i] + pm->s.delta_angles[i];
			pm->viewangles[i] = SHORT2ANGLE(temp);
		}

		// don't let the player look up or down more than 90 degrees
		pm->viewangles[PITCH] = PM_ClampPitch (pm->viewangles[PITCH]);
	}
	AngleVectors (pm->viewangles, pml.forward, pml.right, pml.up);
}

/*
================
PmoveEx

32-bit (29.3 fixed-point) player movement core.
================
*/
void PmoveEx (pmove_t *pmove, int origin32[3], int velocity32[3])
{
	pm = pmove;
	pm_origin32 = origin32 ? origin32 : pm_origin32_buf;
	pm_velocity32 = velocity32 ? velocity32 : pm_velocity32_buf;

	// clear results
	pm->numtouch = 0;
	VectorClear (pm->viewangles);
	pm->viewheight = 0;
	pm->groundentity = 0;
	pm->watertype = 0;
	pm->waterlevel = 0;
	pm->footsteptype = pm->wall_collision = 0;

	// clear all pmove local vars
	memset (&pml, 0, sizeof(pml));

	// convert origin and velocity to float values
	pml.origin[0] = pm_origin32[0]*0.125f;
	pml.origin[1] = pm_origin32[1]*0.125f;
	pml.origin[2] = pm_origin32[2]*0.125f;

	pml.velocity[0] = pm_velocity32[0]*0.125f;
	pml.velocity[1] = pm_velocity32[1]*0.125f;
	pml.velocity[2] = pm_velocity32[2]*0.125f;

	// save old org in case we get stuck
	pml.previous_origin32[0] = pm_origin32[0];
	pml.previous_origin32[1] = pm_origin32[1];
	pml.previous_origin32[2] = pm_origin32[2];
	pml.previous_origin[0] = (float)pm_origin32[0];
	pml.previous_origin[1] = (float)pm_origin32[1];
	pml.previous_origin[2] = (float)pm_origin32[2];

	pml.frametime = pm->cmd.msec * 0.001;

	if (pm->s.pm_type == PM_HOVERCAR_GROUND)
		pm->s.gravity = pm->s.gravity * 0.4;

	PM_ClampAngles ();

	if (pm->s.pm_type == PM_SPECTATOR)
	{
		PM_FlyMove (false);
		PM_SnapPosition ();
		return;
	}

	if (pm->s.pm_type >= PM_DEAD)
	{
		pm->cmd.forwardmove = 0;
		pm->cmd.sidemove = 0;
		pm->cmd.upmove = 0;
	}

	if (pm->s.pm_type == PM_FREEZE)
		return;		// no movement at all

	// set mins, maxs, and viewheight
	PM_CheckDuck ();

	if (pm->snapinitial)
		PM_InitialSnapPosition ();

	// set groundentity, watertype, and waterlevel
	PM_CatagorizePosition ();

	if (pm->s.pm_type == PM_DEAD)
		PM_DeadMove ();

	PM_CheckSpecialMovement ();

	// drop timing counter
	if (pm->s.pm_time)
	{
		int		msec;

		msec = pm->cmd.msec >> 3;
		if (!msec)
			msec = 1;
		if ( msec >= pm->s.pm_time) 
		{
			pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
			pm->s.pm_time = 0;
		}
		else
			pm->s.pm_time -= msec;
	}

	if (pm->s.pm_flags & PMF_TIME_TELEPORT)
	{	// teleport pause stays exactly in place
	}
	else if (pm->s.pm_flags & PMF_TIME_WATERJUMP)
	{	// waterjump has no control, but falls
		pml.velocity[2] -= pm->s.gravity * pml.frametime;
		if (pml.velocity[2] < 0)
		{	// cancel as soon as we are falling down again
			pm->s.pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_TELEPORT);
			pm->s.pm_time = 0;
		}

		PM_StepSlideMove ();
	}
	else
	{
		PM_CheckJump ();

		PM_Friction ();

		if (pm->waterlevel >= 2)
			PM_WaterMove ();
		else {
			vec3_t	angles;

			VectorCopy(pm->viewangles, angles);
			if (angles[PITCH] > 180)
				angles[PITCH] = angles[PITCH] - 360;
			angles[PITCH] /= 3;

			AngleVectors (angles, pml.forward, pml.right, pml.up);

			PM_AirMove ();
		}
	}

	// set groundentity, watertype, and waterlevel for final spot
	PM_CatagorizePosition ();

	PM_SnapPosition ();
}

/*
================
Pmove

Can be called by either the server or the client
================
*/
void Pmove (pmove_t *pmove)
{
	int			org32[3], vel32[3];

	org32[0] = pmove->s.origin[0];
	org32[1] = pmove->s.origin[1];
	org32[2] = pmove->s.origin[2];
	vel32[0] = pmove->s.velocity[0];
	vel32[1] = pmove->s.velocity[1];
	vel32[2] = pmove->s.velocity[2];

	PmoveEx (pmove, org32, vel32);

	pm_origin32 = pm_origin32_buf;
	pm_velocity32 = pm_velocity32_buf;
}

