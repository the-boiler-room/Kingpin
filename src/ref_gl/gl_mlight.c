/*
gl_mlight.c -- model lighting: the lights around an entity and per-vertex light

Copyright (C) 2026 The kp-refgl contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include "gl_local.h"
#include "gl_prof.h"
#include "gl_fx.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_renderer_bridge.h"
#endif

// borrowed: the entity rotation (gl_envmap.c) and the vertex normal table (gl_mesh.c)
extern float	em_rot[9];
extern float	r_avertexnormals[162][3];

// lighting mode and line of sight
int		ml_directional;		// the 12-light directional model lighting is on

// model light set: up to 12 lights per model
int		ml_count;
int		ml_top_count;			// how many of them are static lights
vec3_t	ml_origins[12];			// light origins
vec3_t	ml_dirs[12];			// direction to each light, model space
vec3_t	ml_raw_colors[12];	// before the light style
vec3_t	ml_colors[12];		// after the light style
vec3_t	ml_shade[12];		// colour times strength
float	ml_intensity[12];
int		ml_shadowed[12];	// the light is blocked for this model
float	ml_total;			// sum of the dynamic lights' brightest channels
float	ml_total_dir[3];			// sum of the dynamic light directions

// the three strongest static lights, strongest first
int		ml_top_index[3];				// -1 = none
float	ml_top_value[3];
float	ml_top_dir[3][3];

// entity pose at the last ML_Gather
float	ml_last_origin[3];
float	ml_last_angles[3];

// model properties lighting lights = N, S and lighting ambient: set by R_DrawMeshModel for the model being lit; the defaults are the 1999 literals
int		rm_bml_max = 12, rm_bml_static = 3;
int		rm_bml_nodl;				// dlight response = vertex / world: the dynamic lights are not among the 12 (the shader adds them per vertex)
float	rm_lfv_ambient = 0.05f;		// the double literal 0.05 stored into a float is this value: the default arithmetic is unchanged

// the extra rules of the directional lighting for the model being drawn (ML_PostSetup): an ambient floor from the world light under the
// model, the dynamic lights on the model, the hue of over-bright light and the pulse of glowing items. All off: the plain 12-light sum.
ml_post_t	ml_post;
int			ml_post_off;

// per vertex colours of the model being drawn (dynamic pose scratch sized by RM_EnsurePoseScratch)
byte	*LightVertsDone = NULL;
vec3_t	*OutVertexColors = NULL;
extern int	rm_pose_scratch_cap, rm_pose_cur_verts;
void RM_EnsurePoseScratch (int num_poseverts);


// a world-space direction into the model space of em_rot (its transpose applied as the inverse)
static void ML_ToModelSpace (const float *world_dir, float *model_dir)
{
	int		row;

	for (row = 0; row < 3; row++)
		model_dir[row] = em_rot[3 * row] * world_dir[0] + em_rot[3 * row + 1] * world_dir[1] + em_rot[3 * row + 2] * world_dir[2];
}

/*
=================
ML_Gather

Collects the lights of the current entity's model: the strongest static lights of its lighting data first (at most rm_bml_static),
then the dynamic lights that reach sample_origin, up to rm_bml_max in all. ML_VertexLight and the GPU path read the arrays.
=================
*/
void ML_Gather (vec3_t sample_origin)
{
	entity_t				*ent = currententity;
	const model_lighting_t	*lighting = &ent->model_lighting;
	float					static_dir[3] = {0, 0, 0};		// toward the last static light taken
	int						i, rank, slot, num_candidates, max_lights, max_static;

	if (!LightVertsDone)
		RM_EnsurePoseScratch (RM_MAX_POSEVERTS);
	{
		int	clear_n = rm_pose_cur_verts > 16 ? rm_pose_cur_verts : 16;
		if (clear_n > rm_pose_scratch_cap)
			clear_n = rm_pose_scratch_cap;
		if (clear_n > 0)
			memset (LightVertsDone, 0, (size_t)clear_n);
	}
	for (i = 0; i < 3; i++)
	{
		ml_top_value[i] = 0;
		ml_top_index[i] = -1;
		VectorClear (ml_top_dir[i]);
	}
	VectorCopy (ent->origin, ml_last_origin);
	VectorCopy (ent->angles, ml_last_angles);
	ml_top_count = 0;
	ml_count = 0;
	ml_total = 0;
	VectorClear (ml_total_dir);

	max_lights = rm_bml_max < 12 ? rm_bml_max : 12;
	if (max_lights <= 0)
		return;

	// rank the static lights by how far inside their radius the entity is
	num_candidates = lighting->num_dir_lights;
	if (num_candidates > MAX_MODEL_DIR_LIGHTS)
		num_candidates = MAX_MODEL_DIR_LIGHTS;
	for (i = 0; i < num_candidates; i++)
	{
		float	from_light[3], dist, strength;

		VectorSubtract (ent->origin, lighting->light_orgs[i], from_light);
		dist = VectorNormalize (from_light);
		strength = (lighting->light_intensities[i] - dist) * 0.003921569f;
		for (rank = 0; rank < 3; rank++)
		{
			if (strength > ml_top_value[rank])
			{
				int		lower;

				for (lower = 2; lower > rank; lower--)
				{
					ml_top_value[lower] = ml_top_value[lower - 1];
					ml_top_index[lower] = ml_top_index[lower - 1];
					VectorCopy (ml_top_dir[lower - 1], ml_top_dir[lower]);
				}
				ml_top_value[rank] = strength;
				ml_top_index[rank] = i;
				VectorNegate (from_light, ml_top_dir[rank]);		// from the entity toward the light
				break;
			}
		}
	}

	// the static lights, strongest first
	max_static = rm_bml_static < 3 ? rm_bml_static : 3;
	for (rank = 0; rank < max_static; rank++)
	{
		int		light = ml_top_index[rank];
		float	dist;

		if (light < 0)
			continue;
		slot = ml_count;
		VectorCopy (lighting->light_colors[light], ml_raw_colors[slot]);
		if (r_worldmodel && r_newrefdef.lightstyles)
		{
			const float	*style_rgb = r_newrefdef.lightstyles[lighting->light_styles[light]].rgb;

			for (i = 0; i < 3; i++)
				ml_colors[slot][i] = lighting->light_colors[light][i] * style_rgb[i];
		}
		else
			VectorCopy (lighting->light_colors[light], ml_colors[slot]);

		VectorSubtract (lighting->light_orgs[light], ent->origin, static_dir);
		dist = VectorNormalize (static_dir);
		ml_intensity[slot] = dist / lighting->light_intensities[light];		// the fraction of the radius the model is away
		ML_ToModelSpace (static_dir, ml_dirs[slot]);
		VectorScale (ml_colors[slot], ml_top_value[rank], ml_shade[slot]);
		VectorCopy (lighting->light_orgs[light], ml_origins[slot]);

		ml_top_count++;
		ml_count++;
		if (ml_count >= max_lights)
			return;
	}

	// dynamic lights (unless the shader adds them per vertex)
	if (ml_count < max_lights && !rm_bml_nodl && gl_dynamic->value >= 2)
	{
		dlight_t		*dlight = r_newrefdef.dlights;

		for (i = 0; i < r_newrefdef.num_dlights; i++, dlight++)
		{
			float	to_light[3], dist, strength, peak;

			VectorSubtract (dlight->origin, sample_origin, to_light);
			dist = VectorLength (to_light);
			strength = (float)((dlight->intensity * 0.6 - dist) * 0.00390625);
			if (strength <= 0)
				continue;

			slot = ml_count;
			VectorCopy (dlight->origin, ml_origins[slot]);
			VectorScale (dlight->color, strength, ml_colors[slot]);
			VectorCopy (dlight->color, ml_raw_colors[slot]);
			if (dist > 0.001f)
				VectorScale (to_light, 1.0f / dist, to_light);
			ML_ToModelSpace (to_light, ml_dirs[slot]);
			ml_intensity[slot] = strength;
			VectorAdd (ml_total_dir, ml_dirs[slot], ml_total_dir);
			peak = dlight->color[0];
			if (dlight->color[1] > peak)
				peak = dlight->color[1];
			if (dlight->color[2] > peak)
				peak = dlight->color[2];
			ml_total += peak;
			VectorScale (ml_colors[slot], ml_total, ml_shade[slot]);

			ml_count++;
			if (ml_count >= max_lights)
				return;
		}
	}
}

/*
=================
ML_PostSetup

Works out the extra lighting rules for ent once per draw. Not for the entity flags 0x42 (RF_VIEWERMODEL, RF_FRAMELERP). glow_pulse is
the pulse of an RF_GLOW entity and glow_floor the fraction of the colour it never goes below.
=================
*/
void ML_PostSetup (const entity_t *ent, float glow_pulse, float glow_floor)
{
	int		c, i;

	memset (&ml_post, 0, sizeof(ml_post));
	if (ml_post_off || (ent->flags & (RF_VIEWERMODEL | RF_FRAMELERP)))
		return;

	// 1: the floor
	if (r_directional_lighting->value >= 2)
	{
		if (ent->flags & RF_FULLBRIGHT)
		{
			VectorSet (ml_post.floor_color, 1, 1, 1);
			ml_post.floor_k = 0.9f;
		}
		else
		{
#ifdef KP_OPTIONAL_RAGDOLL
			vec3_t	rd_org;
			float	*pos = (rd_renderer_lighting_origin ((entity_t *)ent, rd_org) == RD_LIGHT_ORIGIN_MOVED) ? rd_org : ((entity_t *)ent)->origin;
			R_LightPointGround (pos, 1024, ml_post.floor_color);
#else
			R_LightPointGround (((entity_t *)ent)->origin, 1024, ml_post.floor_color);
#endif
			ml_post.floor_k = 0.5f;
		}
	}

	// 2: dynamic lights on the model
	if (r_gunflashlight->value)
	{
		const dlight_t	*dl = r_newrefdef.dlights;

		for (i = 0; i < r_newrefdef.num_dlights; i++, dl++)
		{
			int		on_model = dl->origin[0] == ent->origin[0] && dl->origin[1] == ent->origin[1] && dl->origin[2] == ent->origin[2];

			if (!on_model && (ent->flags & RF_WEAPONMODEL) && dl->color[0] == 1.0f && dl->color[1] == 0.6f && dl->color[2] == 0.23f)
			{
				vec3_t	apart;

				VectorSubtract (ent->origin, dl->origin, apart);
				on_model = VectorLength (apart) <= 60;
			}
			if (on_model)
				for (c = 0; c < 3; c++)
					ml_post.dlight[c] += dl->color[c] * (dl->intensity / 256);
		}
	}

	// 3, 4
	ml_post.keep_hue = r_lightkeephue->value != 0;
	if ((ent->flags & RF_GLOW) && r_glowpulse->value)
	{
		ml_post.glow = 1;
		ml_post.glow_pulse = glow_pulse;
		ml_post.glow_floor = glow_floor;
	}
}

// rule 1, on the sum of the lights before it is limited to 1: normal_z is the vertex normal's z in the space of the light directions
void ML_PostFloor (float *color, float normal_z)
{
	float	f;
	int		c;

	if (ml_post.floor_k <= 0)
		return;
	f = ml_post.floor_k * (1 + (normal_z > 0 ? normal_z : 0)) + 0.1f;
	for (c = 0; c < 3; c++)
		if (ml_post.floor_color[c] * f > color[c])
			color[c] = ml_post.floor_color[c] * f;
}

// rules 2 to 4 and the final limit, on a colour already limited to 1
void ML_PostFinish (float *color)
{
	int		c;

	for (c = 0; c < 3; c++)
		color[c] += ml_post.dlight[c];
	if (ml_post.keep_hue)
	{
		float	brightest = color[0];

		if (color[1] > brightest)
			brightest = color[1];
		if (color[2] > brightest)
			brightest = color[2];
		if (brightest > 1)
			for (c = 0; c < 3; c++)
				color[c] *= 1 / brightest;
	}
	for (c = 0; c < 3; c++)
		if (color[c] > 1)
			color[c] = 1;
	if (ml_post.glow)
		for (c = 0; c < 3; c++)
		{
			float	lowest = color[c] * ml_post.glow_floor;

			color[c] += ml_post.glow_pulse;
			if (color[c] < lowest)
				color[c] = lowest;
		}
}

/*
=================
ML_VertexLight

The colour of pose vertex vert from the lights ML_Gather collected, into OutVertexColors[vert] (once per vertex per model draw).
normal_a and normal_b are the normal indexes of the two frames, blend the weight of normal_b.
=================
*/
float ML_VertexLight (int vert, int normal_a, int normal_b, float blend)
{
	static const float	zero_dir[3] = {0, 0, 0};
	float				*color, normal[3], length;
	const float			*dir_a, *dir_b;
	int					light, c;

	if (vert < 0 || vert >= rm_pose_scratch_cap || !LightVertsDone || !OutVertexColors)
		return 1;
	if (LightVertsDone[vert])
		return 1;
	LightVertsDone[vert] = 1;

	color = OutVertexColors[vert];
	color[0] = color[1] = color[2] = rm_lfv_ambient;

	dir_a = (normal_a >= 0 && normal_a < NUMVERTEXNORMALS) ? r_avertexnormals[normal_a] : zero_dir;
	dir_b = (normal_b >= 0 && normal_b < NUMVERTEXNORMALS) ? r_avertexnormals[normal_b] : zero_dir;
	for (c = 0; c < 3; c++)
		normal[c] = dir_a[c] * (1.0f - blend) + dir_b[c] * blend;
	length = (float)sqrt (normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
	if (length > 0)
	{
		length = 1.0f / length;
		normal[0] *= length;
		normal[1] *= length;
		normal[2] *= length;
	}

	for (light = 0; light < ml_count && light < 12; light++)
	{
		float	facing = ml_dirs[light][0] * normal[0] + ml_dirs[light][1] * normal[1] + ml_dirs[light][2] * normal[2];

		if (facing < 0)
			continue;
		if (facing > 1)
			facing = 1;
		for (c = 0; c < 3; c++)
			color[c] += facing * ml_shade[light][c];
	}
	ML_PostFloor (color, normal[2]);
	for (c = 0; c < 3; c++)
		if (color[c] > 1)
			color[c] = 1;
	ML_PostFinish (color);
	return 1;
}

/*
=================
ML_EntityMatrix

The current entity's 3x3 rotation, row-major, from its angles (pitch and roll negated); the same formula as the entity transform
of the reflection code.
=================
*/
void ML_EntityMatrix (float *rot)
{
	const float	*angles = currententity->angles;
	float		yaw = angles[1] * 0.017453292f, pitch = -angles[0] * 0.017453292f, roll = -angles[2] * 0.017453292f;
	float		sin_yaw = (float)sin (yaw), cos_yaw = (float)cos (yaw);
	float		sin_pitch = (float)sin (pitch), cos_pitch = (float)cos (pitch);
	float		sin_roll = (float)sin (roll), cos_roll = (float)cos (roll);

	rot[0] = cos_roll * cos_yaw + sin_roll * sin_pitch * sin_yaw;
	rot[1] = sin_roll * sin_pitch * cos_yaw - cos_roll * sin_yaw;
	rot[2] = sin_roll * cos_pitch;
	rot[3] = cos_pitch * sin_yaw;
	rot[4] = cos_pitch * cos_yaw;
	rot[5] = -sin_pitch;
	rot[6] = cos_roll * sin_pitch * sin_yaw - sin_roll * cos_yaw;
	rot[7] = cos_roll * sin_pitch * cos_yaw - sin_roll * sin_yaw;
	rot[8] = cos_roll * cos_pitch;
}
