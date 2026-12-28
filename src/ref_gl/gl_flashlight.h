/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_flashlight.h: Doom 3-style projective spotlight flashlights with
 * real-time 2x2 depth shadow-map atlas and soft PCF shadows.
 */
#ifndef GL_FLASHLIGHT_H
#define GL_FLASHLIGHT_H

#include "gl_core.h"

#define FL_SHADOW_UNIT	6
#define FL_COOKIE_UNIT	7

typedef struct
{
	int	u_count;
	int	u_pos;
	int	u_col;
	int	u_mat;
	int	u_atlas;
	int	u_shadow;
	int	u_cookie;
	int	u_eye;
	int	last_frame;
	int	last_enabled;
} fl_uniforms_t;

void		FL_Register (void);
void		FL_WarmShaders (void);
void		FL_Shutdown (void);
void		FL_OnContextRestore (void);
int			FL_SetFlashlights (const rflashlight_t *lights, int count);
int			FL_IsProjectedReady (void);
int			FL_ActiveCount (void);
void		FL_EvalPoint (const vec3_t pos, vec3_t out_rgb);
void		FL_EvalPointN (const vec3_t pos, const vec3_t normal, vec3_t out_rgb);
void		FL_RenderShadowMaps (void);
void		FL_DrawVolumetricCones (void);
const char	*FL_SnipFS (void);
void		FL_QueryUniforms (glprog_t *prog, fl_uniforms_t *u);
void		FL_ApplyUniforms (glprog_t *prog, fl_uniforms_t *u, int enabled);
void		FL_BuildBrushXform (const entity_t *ent, float out_xform[12]);
qboolean	FL_BeginSurfShader (int use_lm, float alpha_cutoff, int cutoff_gequal, float twosided, const float tint[4], const entity_t *ent);
void		FL_EndSurfShader (void);

/* World / chunk / mesh shadow-depth helpers called from FL_RenderShadowMaps */
void		FL_UseDepthShader (int alpha_mask);
qboolean	FL_CullBox (const vec3_t mins, const vec3_t maxs);
qboolean	FL_CullSphere (const vec3_t org, float radius);

void		RW_DrawShadowDepth (void);
qboolean	RC_DrawShadowDepth (void);
void		RC_WarmShadowShader (void);
void		RM_DrawShadowDepth (entity_t *ent);

#endif	/* GL_FLASHLIGHT_H */
