/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wnorm.h: World BSP normal-map & water-ripple normal subsystem.
 * Uploads .tga.props normal textures (PBR_IMG_RELIEF / PBR_IMG_WATERN),
 * extracts static lights from BSP entities + SURF_LIGHT faces, assigns
 * unobstructed per-surface lights, builds per-frame active light uniforms
 * for gl_rworld.c, and renders rippled BSP SURF_WARP water.
 */
#ifndef GL_WNORM_H
#define GL_WNORM_H

#include "gl_wnormcore.h"

extern cvar_t	*r_world_normals;	/* 1: BSP .tga.props normal maps & water ripples (0: flat) */

/* Upload and validate the normal texture named by a world material's .tga.props. */
void		WN_LoadTexinfoNormal (const char *texlabel, rm_wmat_t *w, int surf_flags);

/* Build per-map static light list and per-surface light assignments (after nodes, faces, entities loaded). */
void		WN_BuildMap (model_t *mod, const char *ent_text, size_t ent_len);
void		WN_WarmShaders (void);
void		WN_FreeModel (model_t *mod);
void		WN_Shutdown (void);

/* True when the loaded world model has any normal-mapped surfaces and r_world_normals is enabled. */
qboolean	WN_Enabled (void);
qboolean	WN_MapHasNormals (const model_t *mod);

/* Query static light indices (WN_SURF_LIGHTS shorts, -1 = none) for surface index surf_idx. */
const short	*WN_SurfaceLights (int surf_idx);
int			WN_MapLightCount (void);

/* Fill GLSL light uniform arrays for a frame light palette (modulated by current frame's lightstyles). */
void		WN_FillLightUniforms (const int *palette, int count, int max_slots,
	float *out_pos, float *out_col, float *out_dir, float *out_off);

/* Draw a rippled SURF_WARP BSP water surface using its .tga.props normal map. Returns true if drawn. */
qboolean	WN_DrawWater (msurface_t *surf, image_t *image, const float tint[4],
	qboolean is_translucent, const entity_t *ent);

#endif /* GL_WNORM_H */
