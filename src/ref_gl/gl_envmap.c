/*
gl_envmap.c -- the entity transform and the eye ray for the model drawing code

EnvMap_EntityTransform sets the rotation and translation of the entity being drawn (em_rot, em_trans);
the viewer position and the eye ray (em_vieworg, em_eye_ray) are set by the model drawing code. The
shaders do the reflection-map lookup.

Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include <math.h>

#include "gl_local.h"

// the entity being drawn: its transform, the viewer and the eye ray
float	em_rot[9];				// entity rotation, row-major
float	em_trans[3];
float	em_vieworg[3];
float	em_eye_ray[3];					// eye ray, normalised; kept between calls

/*
The entity's rotation and translation. Pitch and roll are negated. The matrix is a true rotation only
when yaw or roll is a multiple of 180 degrees (the [7] term keeps the game's sign); everything that uses
its transpose as the inverse depends on that.
*/
void EnvMap_EntityTransform (float *origin, float *angles)
{
	const float	deg_to_rad = 0.017453292f;
	float		yaw = angles[1] * deg_to_rad, pitch = angles[0] * -deg_to_rad, roll = angles[2] * -deg_to_rad;
	float		sin_yaw = sinf (yaw), cos_yaw = cosf (yaw);
	float		sin_pitch = sinf (pitch), cos_pitch = cosf (pitch);
	float		sin_roll = sinf (roll), cos_roll = cosf (roll);
	float		*rot = em_rot;

	rot[0] = cos_roll*cos_yaw + sin_roll*sin_pitch*sin_yaw;
	rot[1] = sin_roll*sin_pitch*cos_yaw - cos_roll*sin_yaw;
	rot[2] = sin_roll*cos_pitch;
	rot[3] = cos_pitch*sin_yaw;
	rot[4] = cos_pitch*cos_yaw;
	rot[5] = -sin_pitch;
	rot[6] = cos_roll*sin_pitch*sin_yaw - sin_roll*cos_yaw;
	rot[7] = cos_roll*sin_pitch*cos_yaw - sin_roll*sin_yaw;
	rot[8] = cos_roll*cos_pitch;

	em_trans[0] = origin[0];
	em_trans[1] = origin[1];
	em_trans[2] = origin[2];
}
