/*
Copyright (C) 2026 The kp-refgl contributors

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
 * gl_rmgpu.h (include after gl_rmodel.h): the GPU side of the model draw path. Vertex animation (MD2 / MDX and morph-target glTF)
 * is posed in the vertex shader from per-frame vertex buffers; lighting, reflection texcoords, the shell offset and the
 * shadow projection are shader variants of one source. gl_rmdraw.c decides *what* to draw (culling, set-up, the retail
 * lighting rules) and hands the numbers to this file; the arithmetic that used to run per vertex on the CPU is here.
 */
#ifndef GL_RMGPU_H
#define GL_RMGPU_H

enum { RMG_LIGHT_BASE, RMG_LIGHT_CONST, RMG_LIGHT_DIR, RMG_LIGHT_SMOOTH };		// shadedots row / one constant colour / the 12-light loop / the shadedots formula on real normals

#define RMG_NUM_LIGHTS	12

typedef struct
{
	rmodel_t	*rm;
	int			frame, oldframe;
	int			blend3;						// a third frame stream (a pose fading into two others): pose = v*frontv + ov*backv + v3*thirdv + move
	int			frame3;
	float		thirdv[3];
	float		nw[3];						// blend3: the weights of the three normals (frame, oldframe, frame3)
	int			light;						// RMG_LIGHT_*
	int			shell;						// RF_SHELL_*: constant colour, positions pushed out along the normal
	int			refl;						// pass 1: texcoords from the reflection map
	int			refl_vlos;					// line of sight per vertex (entity nearer than 196 units) instead of per entity
	int			shadow;						// 0 = model, 1 = MD2 shadow, 2 = MDX shadow, 3 = MDX directional shadow
	int			notex;						// r_debug_lighting: no texturing
	float		frontv[3], backv[3], move[3];	// pose: v*frontv + ov*backv + move
	float		shade[3], alpha;			// shadelight (RMG_LIGHT_BASE / CONST: the colour; BASE multiplies it by the dot)
	const float	*dots;						// the shadedots row (256 floats), BASE
	float		backlerp;					// normal lerp (DIR, reflection)
	float		lightvec[RMG_NUM_LIGHTS][3], lightcol[RMG_NUM_LIGHTS][3];	// DIR: model-space light vectors and shade colours, unused zero
	float		rot[9], trans[3], vieworg[3], los[3];						// entity transform (row-major), view origin, entity line of sight
	float		shadevec[3], lheight, height;								// shadow
	float		ldir[3];					// SMOOTH: the model-space direction of the light the shadedots row was made for
	int			spec;						// glTF material with a specular term (not for shadows, shells, the reflection pass): 1 = highlight, 2 = highlight + environment
	struct image_s	*env;					// spec 2: the engine's reflection map (textures/reflmap.tga), bound to texture unit 1
	float		spec_mat[4];				// metallic, shininess (exponent), strength, environment mix (with mr: shininess unused, the mix is multiplied by the pixel's metallic)
	struct image_s	*mr;					// glTF metallicRoughness image (texture unit 2) or NULL: metallic and roughness per pixel
	float		mr_rough;				// roughnessFactor (multiplies the image's G)
	float		sdir[3], scol[3], eye[3];	// specular light direction (model space, unit) and colour; the eye in model space
	const float	*shell_normals;				// shell with the same-frame pose (retail's U6): [num_verts][3] normals to push out along, else NULL
	int			skin;						// skeletal replacement: the program skins every vertex with the joint matrices below
	const float	*mats;						// skin: num_joints * 12 floats (3 rows of 4 per joint, Quake axes): RM_SkelPose of the draw
	// property values that are not the compiled-in literals (the PROPS variant; a model whose values are all the defaults never sets this)
	int			props;
	float		pvec[8];					// [0..2] directional ambient (lighting ambient * rgb), [3] unused, [4] shell offset, [5] reflection strength, [6] dlight divisor
	float		penv;						// env gain
	int			dlights;					// dlight response = vertex / world: dlpos / dlcol hold up to 8 lights (model space; w: intensity / mode 1 vertex, 2 world)
	float		dlpos[8][4], dlcol[8][4];
	// glTF material extras of the run (the MATX variant; lit pass-0 draws only)
	int			matx;
	float		xf[3][6];					// texture transforms of the base colour, metallicRoughness and emissive textures (rows of three)
	float		emis[3];					// emission, display space (may exceed 1)
	struct image_s	*emis_tex;				// emissiveTexture (texture unit 3) or NULL
	int			ffront;						// 1: GL's front-facing triangles are the model's front faces (culling GL_BACK), 0: GL's back-facing ones, 2: single-sided run
	float		post_floor[4], post_dlight[3], post_opt[4];	// DIR: the extra rules of ml_post (floor colour and k, dynamic light, keep hue / glow on, pulse, floor fraction), all zero = off
	float		shade_b[3];					// LIGHT_CONST with a double-sided material: the back faces' colour (vertex 3 lit with the normal reversed)
	// a run of a material with shading = pbr (lit pass-0 draws only): the pbr program and these values instead of the ones above
	int			pbr;
	int			pbr_nmap;					// the material has a normal map (tangent streams; variant NMAP)
	struct image_s	*pbr_mr, *pbr_nrm, *pbr_emis;	// texture units 2, 4, 3 (the base colour is the run's image on unit 0)
	float		pbr_basef[4];				// baseColorFactor, linear, the vid_gamma curve applied (alpha as it is)
	float		pbr_mrf[3];					// metallic, roughness, normalTexture.scale
	float		pbr_emisf[3];				// emissiveFactor x strength, linear, the vid_gamma curve applied
	float		pbr_xf[5][6];				// texture transforms: base colour, metallic-roughness, normal, emissive, occlusion
	struct image_s	*pbr_occ, *pbr_env;		// the occlusion texture (NULL: none; the metallic-roughness image when it is the same) and the
											// environment image (unit 1; the neutral image for env = none)
	float		pbr_envp[4];				// env strength, 1 / the environment's mean linear luminance (0: env = none), its mip levels - 1, occlusion strength
	// the light mapping of the draw (RM_PbrLights, gl_rmdraw.c): one block of uniforms
	int			pbr_lmode;					// 0 table (A per pixel from peak and ldir0), 1 directional, 2 flat
	int			pbr_noceil;					// development (r_pbrlightalt, sheet (a) of 22.8): no 1999 ceiling
	float		pbr_peak[3];				// table: min (2 s, 1)
	float		pbr_amb[3];					// directional / flat: A
	float		pbr_aside[3];				// A at the terminator (the ambient level of the environment term)
	float		pbr_ldir0[3];				// table: the light's model-space direction
	float		pbr_ld[RMG_NUM_LIGHTS][3], pbr_lr[RMG_NUM_LIGHTS][3];	// model-space light directions and linear radiances (unused: zero)
	int			no_flashlight;				// 1: view weapon or shadow-depth draw (skip projected flashlight eval)
#ifdef KP_OPTIONAL_RAGDOLL
	int			rd_override;				// CPU-supplied ragdoll pose vertices / normals in s_lerped order
	const float	(*rd_points)[4];			// [num_poseverts][4] model-space xyz (w ignored)
	const float	(*rd_normals)[3];			// [num_poseverts][3] model-space unit normals
#endif
} rmg_draw_t;

// development (r_pbrtest): the light point and the light set of a test tile, forced for retail and pbr materials alike
typedef struct
{
	int		on;
	int		mode;							// 0 table, 1 directional (nl lights: model-space directions ld, shade colours lc), 2 flat (lighting = flat)
	float	s[3];							// the light point (shadelight)
	int		nl;
	float	ld[RMG_NUM_LIGHTS][3], lc[RMG_NUM_LIGHTS][3];
} rm_lightforce_t;
extern rm_lightforce_t	rm_lightforce;
int		RMG_HasTangents (const rmodel_t *rm);	// the model has a tangent stream
// programs and buffers made at load, and a counter of those made at a draw
void	RMG_Warm (const rmg_draw_t *d);			// builds the program of a run (and its BLEND3 twin for a model with an animation declaration)
void	RMG_Loading (int on);					// a model is loading: what is built now is not a draw's
void	RMG_LateReset (void);					// at a map load
extern int	rmg_late_progs, rmg_late_bufs;		// programs built / buffers created at a draw since the map load
void	RM_WarmModel (struct model_s *mod);		// gl_rmdraw.c: the dry draws at the end of a model's load

// per-model buffers (built when the model is loaded, freed with it); the normal stream is built when first needed
void	RMG_Upload (rmodel_t *rm);
void	RMG_Free (rmodel_t *rm);
int		RMG_Bytes (const rmodel_t *rm);
void	RMG_PrintTotals (void);			// one line: models, MB, uniform limit (end of registration)
void	RMG_Shutdown (void);			// before the GL layer goes: programs and the shell-normal stream

// one model draw: Begin sets up program and uniforms, DrawRun draws a run of indexes (rm->indexes order; streams are set per run),
// End returns to the fixed-function state. Begin returns 0 when the model has no GPU data (nothing to draw).
int		RMG_Begin (const rmg_draw_t *d);
void	RMG_DrawRun (const rmodel_t *rm, int first_index, int num_indexes);
void	RMG_End (void);
void	RMG_SetPalette (const rmg_draw_t *d, int palette);		// skin: uploads the joint matrices of palette `palette` (after RMG_Begin, before the runs that index it)

// gl_rmdraw.c
float	*RM_PoseVert (int pv);			// CPU pose of one vertex of the current draw (emitters, muzzle flash, r_modeltest's dump)
extern void	(*rm_test_hook) (int what, const rmg_draw_t *g, int a, int b);	// r_modeltest record mode; see gl_rmdraw.c

// development: r_modeltest counts GL errors after every draw (glGetError) while this is set
extern int	rmg_check_errors, rmg_errors_seen;

#endif
