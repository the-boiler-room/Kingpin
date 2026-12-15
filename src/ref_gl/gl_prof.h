/*
Copyright (C) 2026 The Community Kingpin contributors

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
 * gl_prof.h (include after gl_local.h): CPU-time profiler for the optimised renderer.
 *
 * r_profile 1: every 1000 frames, prints the milliseconds per frame spent in each renderer stage and in each
 * exported entry point, and the rest of the frame (engine, game, sound, driver work outside our calls).
 * GL calls are asynchronous, so a stage's time is the CPU time to issue it, not its GPU time; a GPU-bound frame
 * shows up as time in EndFrame (SwapBuffers waits).
 */
#ifndef GL_PROF_H
#define GL_PROF_H

typedef enum
{
	PROF_PUSHDLIGHTS,
	PROF_SETUP,			// SetupFrame .. SetupFog, MarkLeaves included
	PROF_WORLD,
	PROF_REFLECTIONS,
	PROF_ENTITIES,
	PROF_DLIGHTS,
	PROF_ALPHA,
	PROF_SFXSPRITES,
	PROF_PARTICLES,
	PROF_MUZZLE,
	PROF_FLASH,
	PROF_LIGHTLEVEL_2D,	// R_SetLightLevel + R_SetGL2D
	PROF_LMBUILD,		// R_BuildLightMap + TexSubImage of dynamic lightmaps (inside PROF_WORLD)
	PROF_WLFLUSH,		// world shader path flush (inside PROF_WORLD)

	// r_frametrace: finer sections, all inclusive, nested inside the stages above
	PROF_PART_NORMAL,	// PART_Draw + PART_DrawSprites (immediate mode), inside PROF_PARTICLES
	PROF_PART_WEATHER,	// PART_DrawWeather + PART_DrawWeatherSprites
	PROF_SPRITEMODEL,	// R_DrawSpriteModel (inside PROF_ENTITIES)
	PROF_BEAM,			// R_DrawBeam
	PROF_ALIAS,			// R_DrawMeshModel, pass 0
	PROF_ALIAS_PASS1,	// R_DrawMeshModel, pass 1 (the extra pass of an alpha-skin model)
	PROF_BRUSHMODEL,	// R_DrawBrushModel (doors, lifts)
	PROF_WATER,			// EmitWaterPolys
	PROF_FLOWING,		// DrawGLFlowingPoly
	PROF_LMPOLY,		// GL_RenderLightmappedPoly per surface (immediate world surfaces; includes the world shader hand-off)
	PROF_IMGLOAD,		// GL_FindImage that loaded a new image (disk, decode, upload)
	PROF_MODLOAD,		// Mod_ForName that loaded a new model
	PROF_SETUP_FRAME,	// R_SetupFrame (inside PROF_SETUP)
	PROF_SETUP_GL,		// R_SetFrustum + R_SetupGL
	PROF_SETUP_MARK,	// R_MarkLeaves
	PROF_SETUP_FOG,		// R_SetupFog
	PROF_SETUP_VPPROJ,	// R_SetupGL: glViewport + projection matrix (inside PROF_SETUP_GL)
	PROF_SETUP_MVBUILD,	// R_SetupGL: modelview rotations / translate
	PROF_SETUP_GETMATRIX,	// R_SetupGL: glGetFloatv(GL_MODELVIEW_MATRIX)
	PROF_SETUP_GLSTATE,	// R_SetupGL: the enable / disable calls at the end
	PROF_FXDEPTH,		// the depth copy for soft effects (inside PROF_SFXSPRITES)
	// R_DrawMeshModel split (inside PROF_ALIAS / PROF_ALIAS_PASS1)
	PROF_AL_SETUP,		// cull, lighting (R_LightPoint, shell colours), up to the matrix set-up
	PROF_AL_SKIN,		// matrices, skin choice and bind, blend state
	PROF_AL_XLIGHT,		// directional / specular set-up: ML_Gather, the entity transform
	PROF_AL_POSE,		// RM_SubmitMesh before the submit: frames, light uniforms, material values (CPU)
	PROF_AL_SUBMIT,		// RM_SubmitRuns: program choice / build, uniform and buffer set-up, the draw calls
	PROF_AL_EMIT,		// RM_Emit: CPU-posed emitter vertices, sprites spawned, the muzzle flash set-up
	PROF_AL_SHADOW,		// RM_SubmitShadow
	PROF_AL_NORMALS,	// RMG_EnsureNormals: a model's normal streams made on first use (an upload)
	PROF_PROGBUILD,		// GLP_Build: a GLSL program compiled and linked (also a load event)

	PROF_API_BEGINFRAME,
	PROF_API_RENDERFRAME,
	PROF_API_2D,		// every Draw* export
	PROF_API_ENDFRAME,
	PROF_API_OTHER,		// registration, ClearDepthBuffer, ...

	PROF_NUM
} profsection_t;

typedef enum
{
	PROFC_SPRITES_VISITED,
	PROFC_SPRITES_DRAWN,		// past the frustum cull
	PROFC_BATCH_FLUSHES,
	PROFC_WORLD_BATCHED,		// lightmapped world surfaces drawn through the world vertex buffer
	PROFC_WORLD_DRAWS,			// glDrawElements calls of that path
	PROFC_WORLD_IMMEDIATE,		// lightmapped world surfaces drawn at once (immediate mode)
	PROFC_DLIGHTS,				// dlights in the frame (counted at R_PushDlights)
	PROFC_SURF_DLIT,			// surfaces drawn with dlightframe == framecount (world + brush entities)
	PROFC_DLIT_1, PROFC_DLIT_2, PROFC_DLIT_3, PROFC_DLIT_4, PROFC_DLIT_5_8, PROFC_DLIT_9UP,	// histogram of lights per dlit surface
	PROFC_SURF_STYLE,			// surfaces rebuilt because a lightstyle changed (no dlight)
	PROFC_LM_UPLOADS,			// glTexSubImage2D of dynamic lightmap texels
	PROFC_LM_BYTES,
	PROFC_WL_SURFS,				// surfaces drawn through the world shader
	PROFC_WL_ENT_SURFS,			// ... of them surfaces of brush entities (doors, lifts)
	// r_frametrace
	PROFC_ENTITIES,				// refdef entities
	PROFC_PART_ARRAY,			// refdef particles (the array is scanned four times)
	PROFC_PART_TRI,				// ... drawn as one triangle (kp_type 0 or >= 50)
	PROFC_PART_QUAD,			// ... drawn as a textured quad with its own bind (kp_type 1..49)
	PROFC_WPART_ARRAY,			// refdef weather particles
	PROFC_WPART_TRI,			// ... kp_type 0, one triangle
	PROFC_WPART_QUAD,			// ... kp_type != 0, a quad with its own bind
	PROFC_SPRITE_MODELS,		// R_DrawSpriteModel calls
	PROFC_BEAMS,				// R_DrawBeam calls
	PROFC_ALIAS_DRAWS,			// R_DrawMeshModel calls (both passes)
	PROFC_ALIAS_PASS1,			// ... of them the extra pass of an alpha-skin model (double-drawn)
	PROFC_BRUSH_MODELS,			// R_DrawBrushModel calls
	PROFC_ALPHA_SURFS,			// surfaces drawn by R_DrawAlphaSurfaces
	PROFC_WATER_POLYS,			// EmitWaterPolys calls
	PROFC_FLOW_POLYS,			// DrawGLFlowingPoly calls
	PROFC_REFL_SURFS,			// reflective surfaces drawn by REFL_DrawWindows
	PROFC_SPEC_SURFS,			// dlit surfaces with the specular flag (their dynamic lights are skipped)
	PROFC_FLASHBLEND,			// R_RenderDlight calls (gl_flashblend coronas)
	PROFC_POLYBLEND,			// full-screen blends drawn
	PROFC_MUZZLE,				// muzzle flash quads drawn
	PROFC_WL_LM_UPLOADS,		// glTexSubImage2D of dynamic lightmaps through the world shader path
	PROFC_IMAGE_LOADS,			// images loaded (new) in this frame
	PROFC_MODEL_LOADS,			// models loaded (new) in this frame
	PROFC_RD_X, PROFC_RD_Y, PROFC_RD_W, PROFC_RD_H, PROFC_RD_FOV100,	// the world refdef of the frame (view rectangle, fov_y x 100); one frame = its value
	// r_frametrace: what the effect paths cost in pixels and draw calls
	PROFC_SFX_PIXELS,			// projected on-screen pixels of the SFX quads emitted (per-type table: kplag_ref_types.csv)
	PROFC_SFX_QUADS,			// SFX quads emitted
	PROFC_PART_DRAWS,			// draw calls (glBegin) of the normal particle paths
	PROFC_WPART_DRAWS,			// draw calls (glBegin) of the weather particle paths
	PROFC_FX_OTHER_DRAWS,		// draw calls of beams, sprite models and the muzzle flash
	PROFC_FX_DRAWS,				// draw calls of the effect batcher (all five paths)
	PROFC_OVL_SURFS,			// map overlay surfaces drawn
	PROFC_WORLD_TRIS,			// triangles drawn by world / bmodel / alpha surface paths
	PROFC_ALPHA_DRAWS,			// immediate draw calls inside R_DrawAlphaSurfaces
	PROFC_NUM
} profcounter_t;

extern int prof_enabled;
extern int prof_count[PROFC_NUM];

#define PROF_COUNT(c, n)	(prof_count[c] += (n))

/*
 * Model feature coverage (r_profile report): one count per draw call of R_DrawAliasModel that got past the cull, per
 * feature. A reflective model is drawn twice (pass 1 then pass 0), so it counts twice. Counters only: the hooks make
 * no GL calls, no Q_rand() calls and change no state.
 */
typedef enum
{
	PROFF_MD2,				// IDP2 model
	PROFF_MDX,				// IDPX model
	PROFF_HAS_PARTS,		// entity has per-part skins
	PROFF_OBJMASK,			// invisible_objects != 0
	PROFF_OBJ8,				// MDX whose glcmds use a sub-object number >= 8
	PROFF_REFL_PASS,		// pass != 0 (reflection map)
	PROFF_DIRECTIONAL,		// directional lighting
	PROFF_SHELL,			// RF_SHELL_RED | GREEN | BLUE
	PROFF_TRANSLUCENT,		// RF_TRANSLUCENT (after RF2_PASSALPHA)
	PROFF_SCALE,			// e->scale != 0
	PROFF_WEAPON,			// RF_WEAPONMODEL (view model)
	PROFF_SHADOW,			// planar shadow drawn
	PROFF_EMITTER_SPAWN,	// SPR_Spawn call from a model's sfx entry
	PROFF_MUZZLE,			// muzzle flash set up (sfx type 99..109)
	PROFF_SAMEFRAME,		// frame == oldframe or RF2_8: GL_LerpVerts_SameFrame
	PROFF_FRAME511,			// frame or oldframe > 511
	PROFF_EMITTER_MODEL,	// MDX with sfx entries drawn in pass 0 (spawns are attempted)
	PROFF_NUM
} proffeature_t;

void		Prof_Feature (proffeature_t f);
struct rmodel_s;
void		Prof_ModelDraw (entity_t *e, int pass, const struct rmodel_s *rm, int directional);
void		Prof_Shutdown (void);

#define PROF_FEATURE(f)	do { if (prof_enabled) Prof_Feature (f); } while (0)
#define PROF_MODELDRAW(e, pass, rm, dir)	do { if (prof_enabled) Prof_ModelDraw (e, pass, rm, dir); } while (0)

// gl_mdigest.c (r_modeldigest)
void		Mdl_DigestInit (void);			// registers r_modeldigest
void		Mdl_DigestShutdown (void);
// gl_rmtest.c (r_modeltest, r_pbrtest)
void		Mdl_TestInit (void);
void		Mdl_TestShutdown (void);

double		Prof_NowMs (void);					// performance counter, milliseconds
int			Lag_Active (void);					// r_frametrace is recording
int			Prof_WorldFrame (void);				// world frames since the last BeginRegistration (r_shot numbering)
void		Lag_Event (const char *kind, const char *name, double ms);	// "image" / "model" / "sound" load during a trace

void		Prof_Begin (profsection_t s);
void		Prof_End (profsection_t s);
void		Prof_Init (void);
void		Prof_Wrap (refexport_t *re);	// after GetRefAPI has filled the table

#define PROF_BEGIN(s)	do { if (prof_enabled) Prof_Begin (s); } while (0)
#define PROF_END(s)		do { if (prof_enabled) Prof_End (s); } while (0)

#endif
