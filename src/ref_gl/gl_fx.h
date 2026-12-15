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
 * gl_fx.h (include after gl_local.h): effects (SFX sprites, particles, beams, sprite models, the muzzle flash).
 *
 * Stage S0 (measurement):
 *   r_fxdigest FILE      every draw of the effect paths, in order, with the GL state in force and a CRC32 of its vertex bytes, one line per
 *                        run of draws with an identical state; per world frame the SFX spawn calls (count and CRC32 of their arguments).
 *                        Consecutive draws with the same state are folded into one line (vertex count and CRC continued), so a build that
 *                        merges draws gives the same lines apart from the draw count. Never calls Q_rand ().
 *   r_fxdigest_range A-B world frames to record (default: all)
 *   lag trace (r_frametrace): projected pixels of the SFX quads per frame, per-type totals written to kplag_ref_types.csv.
 */
#ifndef GL_FX_H
#define GL_FX_H

#include "gl_rmodel.h"		// fx_props_t

void	FX_Init (void);					// R_Register
void	FX_Shutdown (void);				// R_Shutdown
void	FXT_Init (void);				// r_fxtest (gl_fxtest.c)
void	FXT_Shutdown (void);

// digest (r_fxdigest)
extern int	fxd_on;						// recording this frame
void	FXD_Draw (const char *path, GLenum prim, int nverts, const void *bytes, int nbytes);
void	FXD_FrameBegin (int worldframe);	// R_RenderView, before anything is drawn
void	FXD_Visit (int type);				// the SFX draw loop visits a sprite (digest per-type counts)
void	FXD_FrameEnd (void);				// R_RenderView, after the last effect path
void	FXD_Spawn (int type, int flags, const float *origin, const float *dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13);

// lag-trace statistics (only while r_frametrace records)
extern int	fxs_type;					// SFX type of the quads being emitted, -1 outside SPR_DrawAll
extern int	fxs_flare;					// the sprite being emitted has the light-flare flag
void	FXS_Quad (int type, int flare, const float *xyz, int stride);	// one SFX quad: projected pixels, per-type counts
void	FXS_Reset (void);				// Lag_Start
void	FXS_EndFrame (void);			// end of a traced frame
void	FXS_Write (const char *path);	// Lag_Dump: per-type table
double	FXS_PolyPixels (const float *xyz, int stride, int n);
double	FXS_Pixels (const float *xyz, int stride);	// on-screen pixels of a world-space quad in the current view

// the batcher (S1): the effect paths emit through it; state set here is logical and applied at the draw
enum { FXP_TRIS, FXP_QUADS, FXP_QUADIDX, FXP_STRIP };	// GL_TRIANGLES, GL_QUADS, quads as indexed triangles (0,1,2) (0,2,3), GL_TRIANGLE_STRIP
enum { FXV_F, FXV_B };									// vertex formats: xyz st rgba as floats (36 bytes) / rgba as bytes (24 bytes)
void	FX_BatchInit (void);
void	FX_Begin (const char *path);	// a path starts: nothing about the GL state is assumed
void	FX_End (void);					// flushes and applies everything the path set: the GL state it leaves is the one it left before
void	FX_Flush (void);
void	FX_Enable (GLenum cap);			// GL_TEXTURE_2D, GL_BLEND, GL_CULL_FACE, GL_ALPHA_TEST are tracked; other caps flush and apply at once
void	FX_Disable (GLenum cap);
void	FX_BlendFunc (GLenum src, GLenum dst);
void	FX_AlphaFunc (GLenum func, float ref);
void	FX_DepthRange (double dmin, double dmax);
void	FX_DepthMask (int on);
void	FX_TexEnv (GLenum mode);
void	FX_ShadeModel (GLenum mode);
void	FX_Bind (int texnum);
void	FX_Color4f (float r, float g, float b, float a);
void	FX_Color4ubv (const byte *c);
void	FX_TexCoord2f (float s, float t);
void	FX_BeginPrim (int prim, int fmt);
void	FX_EndPrim (void);
void	FX_Vertex3f (float x, float y, float z);
void	FX_Vertex3fv (const float *v);

// effect properties (fx_props_t in gl_rmodel.h)
void	FX_ResolveEffects (void);		// SPR_Init: every effect from its layers
extern int	fx_props_any;				// FXD_* bits of all effects ORed: 0 = nothing differs anywhere
extern fx_props_t	fx_props[FXE_COUNT];
extern int	fx_mask_any;				// some effect has alpha = mask
extern image_t	*fx_images[FXE_COUNT];		// texture = PATH (else NULL)
extern float	part_fire_ramps[3][10];		// gl_part.c: the colour ramps of the particle effects 50, 51 and 52
// hooks of the paths (each a no-op for a value that is the derived default)
void	FX_PropsRGBA (const fx_props_t *fp, float *c);
void	FX_PropsRGBAb (const fx_props_t *fp, byte *c);
void	FX_PropsCurrent (const fx_props_t *fp);
void	FX_BlendFromProps (const fx_props_t *props, GLenum fallbackSrc, GLenum fallbackDst);
void	FX_PropsMask (const fx_props_t *fp);
void	FX_InheritedBlend (GLenum *src, GLenum *dst);
void	FX_PropsShade (const fx_props_t *fp);
void	FX_SoftCopy (void);				// S8: the scene depth for soft effects, once per frame

#endif
