/*
gl_envmap.c -- spherical reflection-map texture coordinates for shiny alias models

For each model vertex the eye ray is reflected about the (lerped) vertex normal, and the reflected
direction gives the texture coordinate. Rotated normals are cached per entity: em_pass is
bumped once per entity, and a normal is rotated again only when its stamp is older than the pass.

Copyright (C) 2026 The kp-refgl contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include <math.h>
#include <string.h>

#define EM_NUMNORMALS	162
#define EM_MAXVERTS		32768

static const float em_table_normals[EM_NUMNORMALS][3] =
{
#include "anorms.h"
};

static int		em_build_lookup = 1;		// em_lookup still to be built

// lookup table and default map
float	em_lookup[256 * 2];
float	em_default_map[11];

// the entity being drawn: its transform, the viewer and the eye ray
float	em_rot[9];				// entity rotation, row-major
float	em_trans[3];
float	em_entorg[3];
float	em_vieworg[3];
float	em_eye_ray[3];					// eye ray, normalised; kept between calls

// its vertices
float	(*em_lerped)[4];				// vertex positions of the model being drawn (16-byte stride)
void	*em_verts;

// rotated normal cache
float	em_normals[EM_NUMNORMALS * 3];	// normals rotated for the current entity
int		em_normal_pass[EM_NUMNORMALS];	// pass that last rotated each normal
int		em_pass;

// per vertex results (dynamic pose scratch sized by RM_EnsurePoseScratch)
float	(*em_reflected)[3] = NULL;	// reflected direction per vertex
int		*em_vert_done = NULL;
float	(*em_st)[2] = NULL;			// resulting texture coordinates

// specular pass
int		em_specular_pass;						// a specular pass is being drawn
float	em_light_angles[3];				// light direction, subtracted in a specular pass

// entry points
void	EnvMap_Init (void);
void	EnvMap_EntityTransform (float *origin, float *angles);
void	EnvMap_VertexCoords (int vert, void *unused, int normal_index, int old_normal_index, float backlerp, int new_eye_ray);
void	VectorScale (float *src, float factor, float *dst);

static float	em_sy, em_cy, em_sp, em_cp, em_sr, em_cr;	// em_angles_to_dirs scratch


void EnvMap_Init (void)
{
	static const float	default_map[9] = { 0, 1, 0, 0, 0, 1, -1, 0, 0 };

	em_pass = 0;
	memset (em_normal_pass, 0, sizeof(em_normal_pass));
	memcpy (em_default_map, default_map, sizeof(default_map));
}

void VectorScale (float *src, float factor, float *dst)
{
	dst[0] = src[0] * factor;
	dst[1] = src[1] * factor;
	dst[2] = src[2] * factor;
}

static void EM_Normalize (float *vec)
{
	float	length = sqrtf (vec[0]*vec[0] + vec[1]*vec[1] + vec[2]*vec[2]);

	if (length)
	{
		length = 1.0f / length;
		vec[0] *= length;
		vec[1] *= length;
		vec[2] *= length;
	}
}

// dst = em_rot * src
static void EM_Rotate (const float *src, float *dst)
{
	const float	*rot = em_rot;

	dst[0] = rot[0]*src[0] + rot[1]*src[1] + rot[2]*src[2];
	dst[1] = rot[3]*src[0] + rot[4]*src[1] + rot[5]*src[2];
	dst[2] = rot[6]*src[0] + rot[7]*src[1] + rot[8]*src[2];
}


// direction to Euler angles in whole degrees
static void em_dir_to_angles (float *dir, float *angles)
{
	float	yaw, pitch, ground_len;

	if (dir[0] == 0 && dir[1] == 0)
	{
		yaw = 0;
		pitch = dir[2] > 0 ? 90.0f : 270.0f;
	}
	else
	{
		yaw = (float)(int)(atan2 (dir[1], dir[0]) * 180 / 3.14159265358979323846);
		if (yaw < 0)
			yaw += 360;
		ground_len = sqrtf (dir[0]*dir[0] + dir[1]*dir[1]);
		pitch = (float)(int)(atan2 (dir[2], ground_len) * 180 / 3.14159265358979323846);
		if (pitch < 0)
			pitch += 360;
	}
	angles[0] = -pitch;
	angles[1] = yaw;
	angles[2] = 0;
}

static void em_angles_to_dirs (float *angles, float *forward, float *right, float *up)
{
	const float	deg_to_rad = (float)(3.14159265358979323846 * 2 / 360);

	em_sy = sinf (angles[1] * deg_to_rad);	em_cy = cosf (angles[1] * deg_to_rad);
	em_sp = sinf (angles[0] * deg_to_rad);	em_cp = cosf (angles[0] * deg_to_rad);
	em_sr = sinf (angles[2] * deg_to_rad);	em_cr = cosf (angles[2] * deg_to_rad);

	if (forward)
	{
		forward[0] = em_cp * em_cy;
		forward[1] = em_cp * em_sy;
		forward[2] = -em_sp;
	}
	if (right)
	{
		right[0] = -em_sr * em_sp * em_cy + em_cr * em_sy;
		right[1] = -em_sr * em_sp * em_sy - em_cr * em_cy;
		right[2] = -em_sr * em_cp;
	}
	if (up)
	{
		up[0] = em_cr * em_sp * em_cy + em_sr * em_sy;
		up[1] = em_cr * em_sp * em_sy - em_sr * em_cy;
		up[2] = em_cr * em_cp;
	}
}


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


// a table normal, rotated for this entity (cached for the pass)
static const float *EM_EntityNormal (int normal_index)
{
	float	*rotated = em_normals + normal_index * 3;

	if (em_normal_pass[normal_index] != em_pass)
	{
		EM_Rotate (em_table_normals[normal_index], rotated);
		em_normal_pass[normal_index] = em_pass;
	}
	return rotated;
}

/*
Texture coordinates of vertex `vert`, with normal_index its normal in this frame and old_normal_index in
the previous one (weighted by backlerp). A non-zero new_eye_ray recomputes the eye ray from this vertex;
otherwise the last one is reused. `unused` is not read.
*/
void EnvMap_VertexCoords (int vert, void *unused, int normal_index, int old_normal_index, float backlerp, int new_eye_ray)
{
	const float	*cur_normal, *old_normal;
	float		world_pos[3], normal[3], reflected[3], twice_dot;
	int			i;

	(void)unused;

	if (em_build_lookup)
	{
		for (i = 0; i < 256; i++)
		{
			float	t = i / 255.0f;

			em_lookup[i*2 + 0] = (float)(atan (t) / 3.14159265358979323846);
			em_lookup[i*2 + 1] = (float)(0.5 - asin (2 * t - 1) / 3.14159265358979323846);
		}
		em_build_lookup = 0;
	}

	EM_Rotate (em_lerped[vert], world_pos);
	world_pos[0] += em_trans[0];
	world_pos[1] += em_trans[1];
	world_pos[2] += em_trans[2];

	cur_normal = EM_EntityNormal (normal_index);
	old_normal = EM_EntityNormal (old_normal_index);
	for (i = 0; i < 3; i++)
		normal[i] = cur_normal[i] * (1 - backlerp) + old_normal[i] * backlerp;

	if (new_eye_ray)
	{
		for (i = 0; i < 3; i++)
			em_eye_ray[i] = world_pos[i] - em_vieworg[i];
		EM_Normalize (em_eye_ray);
	}

	twice_dot = 2 * (em_eye_ray[0]*normal[0] + em_eye_ray[1]*normal[1] + em_eye_ray[2]*normal[2]);
	for (i = 0; i < 3; i++)
		reflected[i] = em_eye_ray[i] - twice_dot * normal[i];
	EM_Normalize (reflected);
	memcpy (em_reflected[vert], reflected, sizeof(reflected));

	if (em_specular_pass)
	{
		float	refl_angles[3];

		em_dir_to_angles (reflected, refl_angles);
		for (i = 0; i < 3; i++)
			refl_angles[i] -= em_light_angles[i];
		em_angles_to_dirs (refl_angles, reflected, NULL, NULL);
	}

	em_vert_done[vert] = 1;
	em_st[vert][0] = reflected[1] * 0.5f + 0.5f;
	em_st[vert][1] = 0.5f - reflected[2] * 0.5f;
}
