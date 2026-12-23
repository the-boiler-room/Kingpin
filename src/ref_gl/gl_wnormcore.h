/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wnormcore.h: Pure-C world normal-map math, BSP entity light parser,
 * per-surface light selection, and frame light-palette packing.
 * Zero OpenGL dependencies (linked into ref_gl.dll and offline wnorm_test.exe).
 */
#ifndef GL_WNORMCORE_H
#define GL_WNORMCORE_H

#include <stddef.h>

#define WN_LIGHT_POINT		1
#define WN_LIGHT_SPOT		2
#define WN_LIGHT_DIR		3

#define WN_MAX_MAP_LIGHTS	2048
#define WN_SURF_LIGHTS		4
#define WN_WATER_LIGHTS		8
#define WN_FRAME_LIGHTS		48

typedef struct
{
	int		kind;			/* WN_LIGHT_POINT / WN_LIGHT_SPOT / WN_LIGHT_DIR */
	float	pos[3];			/* world position (POINT / SPOT) */
	float	dir[3];			/* unit shine direction (SPOT / DIR) */
	float	rad[3];			/* calibrated display-ready RGB energy */
	float	range;			/* cutoff range in world units (0 = infinite for DIR) */
	float	spot_scale;		/* 1 / (cos(inner) - cos(outer)) */
	float	spot_offset;	/* -cos(outer) * spot_scale */
	int		style;			/* BSP lightstyle index 0..255 */
	int		delay;			/* ericw-tools / qrad3 attenuation mode */
} wn_light_t;

/* Optional BSP visibility callbacks used by WN_SelectSurfaceLights */
typedef int (*wn_ray_vis_fn) (void *ctx, const float p0[3], const float p1[3], float sunk_tol);
typedef int (*wn_sky_vis_fn) (void *ctx, const float p0[3], const float to_sky_dir[3]);

/*
 * Exact orthonormal OpenGL (+Y up) tangent frame for a planar BSP face.
 * T aligns with projected +vec0 (+s right); B aligns with projected -vec1 (+Y up) via cross(N, T) * w.
 * Returns 1 if tangent axes are non-degenerate, 0 if a fallback basis was synthesized.
 */
int WN_ComputeFaceFrame (const float plane_normal[3], int plane_back,
	const float vec0[3], const float vec1[3],
	float out_n[3], float out_t[3], float out_b[3], float *out_w);

/* Converts ericw-tools mangle (yaw, pitch in degrees; pitch -90 = straight down) to unit shine direction. */
void WN_MangleToDir (float yaw_deg, float pitch_deg, float out_dir[3]);

/*
 * Parses BSP LUMP_ENTITIES text into static world lights:
 *   - worldspawn _sunlight / _sun2 directional suns
 *   - light / light_mine1 / light_mine2 / light_fluoro / light_fluorospark / junior point, spot, and _sun entities
 *   - target -> info_null / target_position spotlight direction resolution
 * Returns number of lights written (<= max_out).
 */
int WN_ParseEntityLights (const char *ent_text, size_t ent_len, wn_light_t *out, int max_out);

/*
 * Selects up to max_pick strongest front-facing visible static lights for a surface.
 * verts: pointer to vertex positions (first 3 floats of each vertex), stride vert_stride_floats.
 * out_indices: filled with selected light indices (0..num_lights-1), padded with -1.
 * Returns number of selected lights.
 */
int WN_SelectSurfaceLights (const float center[3], const float normal[3],
	const float *verts, int numverts, int vert_stride_floats,
	const wn_light_t *lights, int num_lights,
	wn_ray_vis_fn ray_vis, wn_sky_vis_fn sky_vis, void *ctx,
	int max_pick, short *out_indices);

/*
 * Packs the top max_palette unique static map lights referenced by visible surfaces into
 * out_palette[0..n-1] and builds a lookup table out_map_to_slot[0..total_map_lights-1] (-1 = not in palette).
 * surf_weights (optional, may be NULL): per-surface priority weight (e.g., proximity + in-front-of-camera).
 * Returns number of active lights in out_palette (0..max_palette).
 */
int WN_BuildFrameLightPalette (const short *const *surf_light_ptrs, const unsigned int *surf_weights,
	int num_visible_surfs, int lights_per_surf, int total_map_lights,
	int *out_palette, int max_palette, signed char *out_map_to_slot);

#endif /* GL_WNORMCORE_H */
