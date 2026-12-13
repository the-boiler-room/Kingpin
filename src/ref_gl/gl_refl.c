/*
gl_refl.c -- reflections: window reflections, environment images and map fog setup

Copyright (C) 2026 The kp-refgl contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include <assert.h>
#include "gl_local.h"
#include "gl_prof.h"
#include "gl_fx.h"

// the world walk's surfaces that reflect the sky, for REFL_DrawWindows; reset every frame
msurface_t	**refl_list;
int			refl_count;
static int	refl_cap;

void R_AddReflSurface (msurface_t *surf)
{
	if (!surf || !(surf->texinfo->wmat->refl_strength > 0))
		return;
	if (!(kp_extlimits_world && kp_extlimits_world->value != 0) && refl_count >= MAX_REFL_LIST)
		return;
	if (refl_count >= refl_cap)
	{
		int			newcap = refl_cap ? refl_cap * 2 : MAX_REFL_LIST;
		msurface_t	**p = (msurface_t **)realloc (refl_list, (size_t)newcap * sizeof(msurface_t *));
		if (!p)
			ri.Sys_Error (ERR_FATAL, "R_AddReflSurface: out of memory");
		refl_list = p;
		refl_cap = newcap;
	}
	refl_list[refl_count++] = surf;
}

void REFL_Shutdown (void)
{
	free (refl_list);
	refl_list = NULL;
	refl_cap = 0;
	refl_count = 0;
}

/*
================
REFL_DrawWindows

Adds the sky's window reflection over every reflective surface collected
by the last world walk. The texture coordinates come from the view
direction mirrored on the surface plane.
================
*/
void REFL_DrawWindows (void)
{
	int			surfnum, vertnum;
	msurface_t	*surf;
	glpoly_t	*poly;
	float		strength, eye_push, dist, along_normal, *vert, *normal;
	vec3_t		eye, view_dir, refl_dir;

	if (!refl_window_image)
		return;

	PROF_COUNT (PROFC_REFL_SURFS, refl_count);

	GL_Bind (refl_window_image->texnum);
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE);
	GL_TexEnv (GL_MODULATE);
	qglDepthMask (GL_FALSE);
	qglEnable (GL_POLYGON_OFFSET_FILL);
	qglPolygonOffset (-1.0f, -1.0f);

	for (surfnum = 0; surfnum < refl_count; surfnum++)
	{
		surf = refl_list[surfnum];

		strength = surf->texinfo->wmat->refl_strength;
		if (strength <= 0)
			continue;
		if (!(gl_config.renderer & GL_RENDERER_3DFX))
			strength *= 2;
		if (!surf->polys)
			continue;

		normal = surf->plane->normal;

		for (poly = surf->polys; poly; poly = poly->chain)
		{
			// near the viewer, the eye is pushed off the plane so the reflection shifts as it approaches
			eye_push = 0;
			for (vertnum = 0, vert = poly->verts[0]; vertnum < poly->numverts; vertnum++, vert += VERTEXSIZE)
			{
				VectorSubtract (vert, r_newrefdef.vieworg, view_dir);
				dist = VectorLength (view_dir);
				if (dist < 2048 && (2048 - dist) * 0.1 > eye_push)
					eye_push = (2048 - dist) * 0.1;
			}
			if (surf->flags & SURF_PLANEBACK)
				VectorMA (r_newrefdef.vieworg, -eye_push, normal, eye);
			else
				VectorMA (r_newrefdef.vieworg, eye_push, normal, eye);

			qglColor4f (1, 1, 1, strength);
			qglBegin (GL_POLYGON);
			for (vertnum = 0, vert = poly->verts[0]; vertnum < poly->numverts; vertnum++, vert += VERTEXSIZE)
			{
				// mirror the view direction on the plane
				VectorSubtract (vert, eye, view_dir);
				VectorNormalize (view_dir);
				along_normal = DotProduct (normal, view_dir);
				VectorMA (view_dir, -2 * along_normal, normal, refl_dir);
				VectorNormalize (refl_dir);

				qglTexCoord2f (0.5 - refl_dir[1] * 0.5, 0.5 - refl_dir[0] * 0.5);
				qglVertex3fv (vert);
			}
			qglEnd ();
		}
	}

	qglDisable (GL_POLYGON_OFFSET_FILL);
	qglDepthMask (GL_TRUE);
	qglDisable (GL_BLEND);
	qglColor4f (1, 1, 1, 1);
}


// the sky's window reflection image (env/<sky>winrefl.tga), drawn by REFL_DrawWindows
image_t		*refl_window_image;

// the level's fog and the images of the reflection and fire effects
void __cdecl R_SetMapEnvironment(float fog_density, vec3_t fog_color, float voodoo_fog_density, vec3_t voodoo_fog_color)
{
	// Voodoo boards get the level's second fog setting
	if (gl_config.renderer & (GL_RENDERER_VOODOO | GL_RENDERER_VOODOO2))
	{
		VectorCopy (voodoo_fog_color, map_fog_color);
		map_fog_density = voodoo_fog_density;
	}
	else
	{
		VectorCopy (fog_color, map_fog_color);
		map_fog_density = fog_density;
	}

	env_refl_image = GL_FindImage ("textures/reflmap.tga", it_skin);
	env_spec_image = GL_FindImage ("textures/specular.tga", it_skin);
	fire_overlay_image = GL_FindImage ("sprites/firescreen.tga", it_sky);

	SPR_Init ();
}

// reflection and specular images
image_t		*env_model_image;		// reflection image of the model being drawn
image_t		*env_refl_image;		// textures/reflmap.tga
image_t		*env_spec_image;	// textures/specular.tga
