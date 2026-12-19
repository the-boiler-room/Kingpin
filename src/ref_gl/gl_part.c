/*
gl_part.c -- particles, rain and snow

Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_prof.h"
#include "gl_fx.h"
#include "gl_rmodel.h"
#include "gl_core.h"
#include "gl_rmgpu.h"
#include <xmmintrin.h>	// _mm_prefetch

// the distance-based size of a particle triangle (keeps far particles from disappearing)
static float R_ParticleScale (const vec3_t origin, float factor)
{
	float	scale;

	scale = (origin[0] - r_origin[0]) * vpn[0] +
			(origin[1] - r_origin[1]) * vpn[1] +
			(origin[2] - r_origin[2]) * vpn[2];

	if (scale < 20)
		return 1;
	return 1 + scale * factor;
}

static byte R_RampByte (float value)
{
	if (value <= 0)
		return 0;
	if (value >= 255)
		return 255;
	return (byte)value;
}


// colour ramps of the fire particle types 50, 51, 52: red, green and blue, each as
// (at alpha 1, at the knee, at alpha 0), then the alpha of the knee
float	part_fire_ramps[3][10] =
{
	{ 255, 255, 255,	255, 255, 135,	255, 144,   0,	0.25f },
	{ 255, 180,   0,	255, 180,   0,	255, 255, 128,	0.5f },
	{ 244, 215,  80,	244, 173,  11,	244,  63,   0,	0.5f },
};

/*
** PART_Draw
**
** The plain particles (type 0) and the colour-ramp fire particles (types 50 and up) as small triangles.
*/
void PART_Draw (int num_particles, const particle_t particles[], const unsigned colortable[256])
{
	const particle_t	*part;
	const fx_props_t	*props;
	const float			*ramps[3];
	int				index, channel, type, effect, differs_any, restate;
	vec3_t			up, right;
	float			scale;
	byte			color[4];
	GLenum			inherit_src = GL_SRC_ALPHA, inherit_dst = GL_ONE_MINUS_SRC_ALPHA;

	differs_any = 0;
	for (effect = FXE_PARTICLE; effect <= FXE_PARTICLE52; effect++)
		differs_any |= fx_props[effect].differs;
	restate = differs_any & (FXD_BLEND | FXD_TEXTURE | FXD_FOG | FXD_INTENSITY | FXD_COLOR_HI);

	for (index = 0; index < 3; index++)
	{
		ramps[index] = part_fire_ramps[index];
		if ((differs_any & FXD_RAMP) && (fx_props[FXE_PARTICLE50 + index].differs & FXD_RAMP))
			ramps[index] = fx_props[FXE_PARTICLE50 + index].ramp;
	}

	FX_Begin ("part");
	if (restate)
		FX_InheritedBlend (&inherit_src, &inherit_dst);
	FX_Bind (r_particletexture->texnum);
	FX_DepthMask (0);		// no z buffering
	FX_Enable (GL_BLEND);
	FX_TexEnv (GL_MODULATE);

	VectorScale (vup, 1.5, up);
	VectorScale (vright, 1.5, right);

	FX_BeginPrim (FXP_TRIS, FXV_B);
	PROF_COUNT (PROFC_PART_DRAWS, 1);

	for (part = particles, index = 0; index < num_particles; index++, part++)
	{
		type = part->kp_type;
		if (type != 0 && type < 50)
			continue;		// textured: PART_DrawSprites

		scale = R_ParticleScale (part->origin, 0.002f);

		*(int *)color = colortable[part->color];
		color[3] = (byte)(part->alpha * 255);

		if (type >= 50 && type <= 52)
		{
			const float	*ramp = ramps[type - 50];
			float		alpha = part->alpha, knee = ramp[9];

			for (channel = 0; channel < 3; channel++)
			{
				float	hi = ramp[channel*3+0], mid = ramp[channel*3+1], lo = ramp[channel*3+2];

				if (alpha < knee)
					color[channel] = R_RampByte (mid - (mid - lo) * (1 - alpha / knee));
				else
					color[channel] = R_RampByte (mid + (hi - mid) * (alpha - knee) / (1 - knee));
			}

			if (type == 52)
				scale *= 2;
			else if (type == 51)
			{
				if (alpha < knee)
					scale = 0.75f * ((1 - 2 * alpha) * 2 + 1) * scale;
				else
					scale = 0.75f * scale;
			}
		}

		if (differs_any && type <= 52)
		{
			effect = type ? FXE_PARTICLE50 + type - 50 : FXE_PARTICLE;
			props = &fx_props[effect];
			FX_PropsRGBAb (props, color);
			if (props->differs & FXD_SIZE)
				scale *= props->size[0];
			if (restate)
			{
				FX_EndPrim ();
				FX_BlendFromProps (props, inherit_src, inherit_dst);
				FX_PropsShade (props);
				FX_Bind (((props->differs & FXD_TEXTURE) && fx_images[effect]) ? fx_images[effect]->texnum : r_particletexture->texnum);
				FX_BeginPrim (FXP_TRIS, FXV_B);
				PROF_COUNT (PROFC_PART_DRAWS, 1);
			}
		}

		FX_Color4ubv (color);

		FX_TexCoord2f (0.0625f, 0.0625f);
		FX_Vertex3fv (part->origin);

		FX_TexCoord2f (1.0625f, 0.0625f);
		FX_Vertex3f (part->origin[0] + up[0]*scale,
					 part->origin[1] + up[1]*scale,
					 part->origin[2] + up[2]*scale);

		FX_TexCoord2f (0.0625f, 1.0625f);
		FX_Vertex3f (part->origin[0] + right[0]*scale,
					 part->origin[1] + right[1]*scale,
					 part->origin[2] + right[2]*scale);
	}

	FX_EndPrim ();
	FX_Disable (GL_BLEND);
	FX_Color4f (1, 1, 1, 1);
	FX_DepthMask (1);		// back to normal Z buffering
	FX_TexEnv (GL_REPLACE);
	FX_End ();
}

/*
** PART_DrawSprites
**
** The textured particles (types 1 - 49) as quads with the sprite type images.
*/
void PART_DrawSprites (int num_particles, const particle_t particles[])
{
	const particle_t	*part;
	const fx_props_t	*props;
	int		index, type;
	float	size_up, size_right;
	vec3_t	up, right;
	vec3_t	plop_angles = { 90, 0, 0 };
	image_t	*image;

	FX_Begin ("part2");
	FX_DepthMask (0);
	FX_Disable (GL_ALPHA_TEST);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	FX_Enable (GL_BLEND);

	VectorCopy (vup, up);
	VectorCopy (vright, right);

	for (part = particles, index = 0; index < num_particles; index++, part++)
	{
		type = part->kp_type;
		if (type == 0 || type >= 50)
			continue;

		if (type == 5)
		{
			// blood plop: grows for four seconds, lying flat (the axes stay for the particles after it)
			float	age = reftime - part->kp_extra * 0.001f;

			size_up = size_right = 24;
			if (age < 4)
				size_up = size_right = (age / 4) * 24;
			AngleVectors (plop_angles, NULL, right, up);
			if (kpx_blood_lighting)
			{
				static const vec3_t	plop_n = { 0, 0, 1 };
				vec3_t				lit;

				R_LightPointFX (part->origin, plop_n, lit);
				FX_Color4f (0.5f * lit[0], 0.5f * lit[1], 0.5f * lit[2], 1);
			}
			else
				FX_Color4f (0.5f, 0.5f, 0.5f, 1);
		}
		else
		{
			size_up = size_right = (type == 7) ? 0.5f : 8;
			if (kpx_blood_lighting && (type == 6 || type == 7))
			{
				vec3_t	lit;

				R_LightPointFX (part->origin, NULL, lit);
				FX_Color4f (lit[0], lit[1], lit[2], part->alpha);
			}
			else
				FX_Color4f (1, 1, 1, part->alpha);
		}

		props = &fx_props[type];
		if (props->differs)
		{
			FX_PropsCurrent (props);
			if (props->differs & FXD_SIZE)
			{
				size_up *= props->size[0];
				size_right *= props->size[1];
			}
			FX_BlendFromProps (props, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			FX_PropsShade (props);
		}
		else if (fx_props_any & (FXD_BLEND | FXD_FOG | FXD_INTENSITY | FXD_COLOR_HI))
		{
			FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			FX_PropsShade (NULL);
		}

		image = spr_images[type] ? spr_images[type] : r_notexture;
		FX_Bind (image->texnum);
		FX_TexEnv (GL_MODULATE);

		FX_BeginPrim (FXP_QUADIDX, FXV_F);
		FX_TexCoord2f (1, 0);
		FX_Vertex3f (part->origin[0] - size_up*up[0] - size_right*right[0], part->origin[1] - size_up*up[1] - size_right*right[1], part->origin[2] - size_up*up[2] - size_right*right[2]);
		FX_TexCoord2f (1, 1);
		FX_Vertex3f (part->origin[0] + size_up*up[0] - size_right*right[0], part->origin[1] + size_up*up[1] - size_right*right[1], part->origin[2] + size_up*up[2] - size_right*right[2]);
		FX_TexCoord2f (0, 1);
		FX_Vertex3f (part->origin[0] + size_up*up[0] + size_right*right[0], part->origin[1] + size_up*up[1] + size_right*right[1], part->origin[2] + size_up*up[2] + size_right*right[2]);
		FX_TexCoord2f (0, 0);
		FX_Vertex3f (part->origin[0] - size_up*up[0] + size_right*right[0], part->origin[1] - size_up*up[1] + size_right*right[1], part->origin[2] - size_up*up[2] + size_right*right[2]);
		FX_EndPrim ();
		PROF_COUNT (PROFC_PART_DRAWS, 1);
	}

	FX_TexEnv (GL_REPLACE);
	FX_Disable (GL_BLEND);
	FX_Enable (GL_CULL_FACE);
	FX_DepthMask (1);
	FX_End ();
}

/*
** PART_DrawWeather
**
** Rain and snow drops (type 0) as small grey triangles.
*/
void PART_DrawWeather (int num_particles, const particle_t particles[], const unsigned colortable[256])
{
	const particle_t	*part;
	const fx_props_t	*props = &fx_props[FXE_WEATHER];
	int		index;
	vec3_t	up, right;
	float	scale;

	FX_Begin ("weather");
	FX_Bind (r_particletexture->texnum);
	FX_DepthMask (0);		// no z buffering
	FX_Enable (GL_BLEND);
	FX_TexEnv (GL_MODULATE);
	if (props->differs & FXD_BLEND)
		FX_BlendFromProps (props, 0, 0);
	if (props->differs)
		FX_PropsShade (props);
	if ((props->differs & FXD_TEXTURE) && fx_images[FXE_WEATHER])
		FX_Bind (fx_images[FXE_WEATHER]->texnum);

	VectorScale (vup, 1.5, up);
	VectorScale (vright, 1.5, right);

	PROF_COUNT (PROFC_WPART_DRAWS, 1);
	FX_BeginPrim (FXP_TRIS, FXV_F);

	for (part = particles, index = 0; index < num_particles; index++, part++)
	{
		if (part->kp_type != 0)
			continue;

		scale = R_ParticleScale (part->origin, 0.004f);

		if (R_EntColor_HasWeather ())
		{
			vec3_t	wtint;

			if (R_EntColor_ForWeather (part->origin, wtint))
				FX_Color4f (0.5f * wtint[0], 0.5f * wtint[1], 0.5f * wtint[2], part->alpha);
			else
				FX_Color4f (0.5f, 0.5f, 0.5f, part->alpha);
		}
		else
			FX_Color4f (0.5f, 0.5f, 0.5f, part->alpha);
		if (props->differs)
		{
			FX_PropsCurrent (props);
			if (props->differs & FXD_SIZE)
				scale *= props->size[0];
		}

		FX_TexCoord2f (0.0625f, 0.0625f);
		FX_Vertex3fv (part->origin);

		FX_TexCoord2f (1.0625f, 0.0625f);
		FX_Vertex3f (part->origin[0] + up[0]*scale,
					 part->origin[1] + up[1]*scale,
					 part->origin[2] + up[2]*scale);

		FX_TexCoord2f (0.0625f, 1.0625f);
		FX_Vertex3f (part->origin[0] + right[0]*scale,
					 part->origin[1] + right[1]*scale,
					 part->origin[2] + right[2]*scale);
	}

	FX_EndPrim ();
	FX_Disable (GL_BLEND);
	FX_Color4f (1, 1, 1, 1);
	FX_DepthMask (1);		// back to normal Z buffering
	FX_TexEnv (GL_REPLACE);
	FX_End ();
}

/*
** PART_DrawWeatherSprites
**
** The textured weather particles (types other than 0): splashes and rain streaks take their axes from the current
** entity; once one has, the axes and the disabled face culling stay for the rest of the list.
*/
void PART_DrawWeatherSprites (int num_particles, const particle_t particles[])
{
	const particle_t	*part;
	const fx_props_t	*props;
	int		index, type;
	float	size_up, size_right;
	vec3_t	up, right;
	image_t	*image;

	FX_Begin ("weather2");
	FX_DepthMask (0);
	FX_Disable (GL_ALPHA_TEST);
	FX_Enable (GL_BLEND);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	FX_TexEnv (GL_MODULATE);

	VectorCopy (vright, right);
	VectorCopy (vup, up);

	for (part = particles, index = 0; index < num_particles; index++, part++)
	{
		type = part->kp_type;
		if (type == 0 || (unsigned)type >= MAX_SPR_TYPES)
			continue;

		if (type == 0x15 || (type >= 0x7c && type <= 0x7f))
		{
			size_up = size_right = (type == 0x15) ? 1 : 6;
			FX_Disable (GL_CULL_FACE);
			if (currententity)
				AngleVectors (currententity->angles, NULL, right, up);
		}
		else
			size_up = size_right = 8;

		FX_Color4f (1, 1, 1, part->alpha);

		props = &fx_props[type];
		if (props->differs)
		{
			FX_PropsCurrent (props);
			if (props->differs & FXD_SIZE)
			{
				size_up *= props->size[0];
				size_right *= props->size[1];
			}
			FX_BlendFromProps (props, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			FX_PropsShade (props);
		}
		else if (fx_props_any & (FXD_BLEND | FXD_FOG | FXD_INTENSITY | FXD_COLOR_HI))
		{
			FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			FX_PropsShade (NULL);
		}

		image = spr_images[type] ? spr_images[type] : r_notexture;
		FX_Bind (image->texnum);

		FX_BeginPrim (FXP_QUADIDX, FXV_F);
		FX_TexCoord2f (1, 0);
		FX_Vertex3f (part->origin[0] - size_up*up[0] - size_right*right[0], part->origin[1] - size_up*up[1] - size_right*right[1], part->origin[2] - size_up*up[2] - size_right*right[2]);
		FX_TexCoord2f (1, 1);
		FX_Vertex3f (part->origin[0] + size_up*up[0] - size_right*right[0], part->origin[1] + size_up*up[1] - size_right*right[1], part->origin[2] + size_up*up[2] - size_right*right[2]);
		FX_TexCoord2f (0, 1);
		FX_Vertex3f (part->origin[0] + size_up*up[0] + size_right*right[0], part->origin[1] + size_up*up[1] + size_right*right[1], part->origin[2] + size_up*up[2] + size_right*right[2]);
		FX_TexCoord2f (0, 0);
		FX_Vertex3f (part->origin[0] - size_up*up[0] + size_right*right[0], part->origin[1] - size_up*up[1] + size_right*right[1], part->origin[2] - size_up*up[2] + size_right*right[2]);
		FX_EndPrim ();
		PROF_COUNT (PROFC_WPART_DRAWS, 1);
	}

	FX_TexEnv (GL_REPLACE);
	FX_Disable (GL_BLEND);
	FX_Enable (GL_CULL_FACE);
	FX_DepthMask (1);
	FX_End ();
}

/*
===============
R_DrawParticles
===============
*/
void R_DrawParticles (void)
{
	if (Lag_Active ())
	{
		const particle_t	*part;
		int					index;

		PROF_COUNT (PROFC_PART_ARRAY, r_newrefdef.num_particles);
		for (index = 0, part = r_newrefdef.particles; index < r_newrefdef.num_particles; index++, part++)
		{
			if (part->kp_type == 0 || part->kp_type >= 50)
				PROF_COUNT (PROFC_PART_TRI, 1);
			else
				PROF_COUNT (PROFC_PART_QUAD, 1);
		}

		PROF_COUNT (PROFC_WPART_ARRAY, r_newrefdef.num_weather_particles);
		for (index = 0, part = r_newrefdef.weather_particles; index < r_newrefdef.num_weather_particles; index++, part++)
		{
			if (part->kp_type == 0)
				PROF_COUNT (PROFC_WPART_TRI, 1);
			else
				PROF_COUNT (PROFC_WPART_QUAD, 1);
		}
	}

	PROF_BEGIN (PROF_PART_NORMAL);
	PART_Draw (r_newrefdef.num_particles, r_newrefdef.particles, d_8to24table);
	PART_DrawSprites (r_newrefdef.num_particles, r_newrefdef.particles);
	PROF_END (PROF_PART_NORMAL);

	PROF_BEGIN (PROF_PART_WEATHER);
	PART_DrawWeather (r_newrefdef.num_weather_particles, r_newrefdef.weather_particles, d_8to24table);
	PART_DrawWeatherSprites (r_newrefdef.num_weather_particles, r_newrefdef.weather_particles);
	PROF_END (PROF_PART_WEATHER);
}

// 0 to 1
float frand (void)
{
	return Q_rand () / (float)Q_RAND_MAX;
}
