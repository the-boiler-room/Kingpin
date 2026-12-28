/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// r_main.c
#include "gl_local.h"
#include "gl_wnorm.h"
#include "gl_glstate.h"
#include "gl_prof.h"
#include "gl_fx.h"
#include "gl_rmodel.h"
#include "gl_core.h"
#include "gl_rmodel.h"
#include "gl_rmgpu.h"
#include "gl_flashlight.h"
#include "gl_crash.h"
#include "gl_vr.h"
#if defined(_MSC_VER) && _MSC_VER >= 1300
#include <xmmintrin.h>	// _mm_prefetch
#endif

viddef_t	vid;

refimport_t	ri;

model_t		*r_worldmodel;

float		gldepthmin, gldepthmax;

// world fog from the map (R_SetMapEnvironment)
vec3_t	map_fog_color;				// colour, 0 - 1
float	map_fog_density;		// GL_EXP density

glconfig_t gl_config;
glstate_t  gl_state;

image_t		*r_notexture;		// use for bad textures
image_t		*r_particletexture;	// little dot for particles
image_t		*r_lasertexture;	// the rail trail: a 32 x 16 strip (left half) and flare (right half), their shape in the alpha

entity_t	*currententity;
model_t		*currentmodel;

cplane_t	frustum[4];

int			r_visframecount;	// bumped when going to a new PVS
int			r_framecount;		// used for dlight push checking

int			c_brush_polys, c_alias_polys;

float		v_blend[4];			// final blending color

//
// view origin
//
vec3_t	vup;
vec3_t	vpn;
vec3_t	vright;
vec3_t	r_origin;

float	r_world_matrix[16];
float	r_base_world_matrix[16];

//
// screen size info
//
refdef_t	r_newrefdef;

int		r_viewcluster, r_viewcluster2, r_oldviewcluster, r_oldviewcluster2;

cvar_t	*r_norefresh;
cvar_t	*r_drawentities;
cvar_t	*r_drawworld;
cvar_t	*r_speeds;
cvar_t	*r_fullbright;
cvar_t	*r_novis;
cvar_t	*r_nocull;
cvar_t	*r_lerpmodels;
cvar_t	*r_lefthand;

cvar_t	*r_lightlevel;	// FIXME: This is a HACK to get the client's light level
cvar_t	*kp_extlimits_world;
cvar_t	*kp_zfar;

float R_GetZFar (void)
{
	float	zf;

	if (!kp_extlimits_world || !kp_extlimits_world->value || !kp_zfar)
		return (float)R_ZFAR;
	zf = kp_zfar->value;
	if (zf < (float)R_ZFAR)
		zf = (float)R_ZFAR;
	else if (zf > 131072.0f)
		zf = 131072.0f;
	return zf;
}

cvar_t	*gl_nosubimage;
cvar_t	*gl_allow_software;

cvar_t	*gl_vertex_arrays;

cvar_t	*gl_particle_min_size;
cvar_t	*gl_particle_max_size;
cvar_t	*gl_particle_size;
cvar_t	*gl_particle_att_a;
cvar_t	*gl_particle_att_b;
cvar_t	*gl_particle_att_c;

cvar_t	*gl_ext_swapinterval;
cvar_t	*gl_ext_palettedtexture;
cvar_t	*gl_ext_multitexture;
cvar_t	*gl_ext_pointparameters;
cvar_t	*gl_ext_compiled_vertex_array;

cvar_t	*gl_log;
cvar_t	*gl_bitdepth;
cvar_t	*gl_drawbuffer;
cvar_t  *gl_driver;
cvar_t	*gl_lightmap;
cvar_t	*gl_shadows;
cvar_t	*gl_shadowstyle;
cvar_t	*gl_mode;
cvar_t	*gl_dynamic;
cvar_t	*gl_generatemipmap;
cvar_t  *gl_monolightmap;
cvar_t	*gl_modulate;
cvar_t	*gl_nobind;
cvar_t	*gl_round_down;
cvar_t	*gl_picmip;
cvar_t	*gl_skymip;
cvar_t	*gl_showtris;
cvar_t	*gl_ztrick;
cvar_t	*gl_finish;
cvar_t	*gl_clear;
cvar_t	*gl_cull;
cvar_t	*gl_polyblend;
cvar_t	*gl_flashblend;
cvar_t	*gl_playermip;
cvar_t  *gl_saturatelighting;
cvar_t	*gl_swapinterval;
cvar_t	*gl_anisotropy;		// 1 = off, 2..16: anisotropic filtering (GL_EXT_texture_filter_anisotropic)
cvar_t	*gl_multisample;	// 0 = off, 2..16: multisample anti-aliasing (WGL_ARB_multisample); needs a vid_restart
cvar_t	*gl_texturemode;
cvar_t	*gl_texturealphamode;
cvar_t	*gl_texturesolidmode;
cvar_t	*gl_lockpvs;
cvar_t	*gl_3dlabs_broken;


cvar_t	*vid_fullscreen;
cvar_t	*vid_size;		// engine-owned: "WxH" overrides gl_mode
cvar_t	*vid_nativefs;	// engine-owned: fullscreen at the desktop resolution, resizable window
cvar_t	*vid_gamma;
cvar_t	*vid_ref;

// Kingpin cvars: lighting and surfaces
cvar_t	*gl_fog;
cvar_t	*gl_maxtexsize;
cvar_t	*gl_reflections;
cvar_t	*gl_specular;
cvar_t	*gl_test_specular;
cvar_t	*r_debug_lighting;
cvar_t	*r_directional_lighting;
cvar_t	*r_gunflashlight;
cvar_t	*r_lightkeephue;
cvar_t	*r_glowpulse;
cvar_t	*r_alphalightmaps;
cvar_t	*r_picblend;
cvar_t	*r_painskins;
cvar_t	*r_painskins_fallback;
cvar_t	*r_entity_color;

// Kingpin cvars: world detail texture (r_speeds prints only while r_detail_alpha is above 0)
cvar_t	*r_detail_alpha;
cvar_t	*r_detail_dist;
cvar_t	*r_detail_scale;

// Kingpin cvars: sprite effects and debugging
cvar_t	*r_sfx_gametime;	// renderer clock (sprite ageing) from the game time in the refdef, not the
							// real-time clock; for timedemo, which plays the demo faster than real time
cvar_t	*r_sfx_pause;
cvar_t	*r_showbbox;

// burn_pickcolor: the colour swatch and its components
cvar_t	*burn_enabled;
cvar_t	*burn_b, *burn_g, *burn_r;

// renderer clock, both set by R_RenderView
float	reftime;			// seconds
double	refclock;			// seconds, full precision
int		refclock_game;		// refclock is the game time
float	framerate;			// frames per second
image_t		*fire_overlay_image;						// screen fire overlay (sprites/firescreen.tga)

static float	r_clear_color[4] = { 1.0f, 0.0f, 0.5f, 0.5f };

static void R_SetClearColor (float r, float g, float b, float a)
{
	r_clear_color[0] = r;
	r_clear_color[1] = g;
	r_clear_color[2] = b;
	r_clear_color[3] = a;
	qglClearColor (r, g, b, a);
}

// gl_fog (the user's switch) and the map overlay's fog key ("off" turns the fog off while that map is loaded)
qboolean R_FogOn (void)
{
	return gl_fog->value && OVL_Fog (NULL, NULL) != 2;
}

/*
=================
R_SetupFog

GL fog for the frame: the map's own (map_fog_color), the overlay's, or none. The clear colour follows the fog colour so the
background matches it; with fog off it is left as it is.
=================
*/
void R_SetupFog (void)
{
	float	color[4] = { 0, 0, 0, 1 };
	float	density = 0;
	int		overlay_fog;

	overlay_fog = OVL_Fog (color, &density);
	if (!gl_fog->value || overlay_fog == 2)
	{
		qglDisable (GL_FOG);
		return;
	}

	if (overlay_fog != 1)
	{
		VectorCopy (map_fog_color, color);
		density = map_fog_density;
	}
	color[3] = 1;

	qglEnable (GL_FOG);
	qglFogi (GL_FOG_MODE, GL_EXP);
	qglFogfv (GL_FOG_COLOR, color);
	qglFogf (GL_FOG_DENSITY, density);
	qglHint (GL_FOG_HINT, GL_DONT_CARE);
	qglFogf (GL_FOG_START, 1);
	qglFogf (GL_FOG_END, 5);

	R_SetClearColor (color[0], color[1], color[2], 1);
}

/*
=================
R_CullBox

Returns true if the box is completely outside the frustom
=================
*/
qboolean R_CullBox (vec3_t mins, vec3_t maxs)
{
	int		i;

	if (r_nocull->value)
		return false;

	for (i=0 ; i<4 ; i++)
		if ( BOX_ON_PLANE_SIDE(mins, maxs, &frustum[i]) == 2)
			return true;
	return false;
}


void R_RotateForEntity (entity_t *e)
{
    qglTranslatef (e->origin[0],  e->origin[1],  e->origin[2]);

    qglRotatef (e->angles[1],  0, 0, 1);
    qglRotatef (-e->angles[0],  0, 1, 0);
    qglRotatef (-e->angles[2],  1, 0, 0);
}








static void R_DrawSpriteModel_ (entity_t *ent);
void R_DrawSpriteModel (entity_t *ent)
{
	PROF_COUNT (PROFC_SPRITE_MODELS, 1);
	PROF_COUNT (PROFC_FX_OTHER_DRAWS, 1);
	PROF_BEGIN (PROF_SPRITEMODEL);
	R_DrawSpriteModel_ (ent);
	PROF_END (PROF_SPRITEMODEL);
}

static void R_DrawSpriteModel_ (entity_t *ent)
{
	float		alpha = 1.0F;
	vec3_t		point, forward, ent_right, ent_up;
	float		*up, *right;
	float		width, height, origin_x, origin_y;
	int			framenum;
	dsprframe_t	*frame;
	dsprite_t	*sprite;
	const fx_props_t	*props = (const fx_props_t *)currentmodel->fxprops;

	// don't even bother culling, because it's just a single
	// polygon without a surface cache

	sprite = (dsprite_t *)currentmodel->extradata;

	framenum = ent->frame % sprite->numframes;
	if (framenum < 0)
		framenum += sprite->numframes;
	if (!currentmodel->skins[framenum])
		return;		// the frame's picture was not found
	frame = &sprite->frames[framenum];

	AngleVectors (ent->angles, forward, ent_right, ent_up);
	if (ent->flags & RF_FACING)
	{	// oriented by the entity's angles
		up = ent_up;
		right = ent_right;
	}
	else if (ent->flags & RF_FACINGUP)
	{	// the entity's up, turned to the view
		up = ent_up;
		right = vright;
	}
	else
	{	// normal sprite
		up = vup;
		right = vright;
	}

	if (ent->flags & RF_TRANSLUCENT)
		alpha = ent->alpha;

	FX_Begin ("spritemodel");
	if (ent->flags & RF_FACING)
		FX_Disable (GL_CULL_FACE);

	FX_Enable (GL_BLEND);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	{
		vec3_t	spr_tint;

		if (R_EntColor_ForEntity (ent, spr_tint))
			FX_Color4f (spr_tint[0], spr_tint[1], spr_tint[2], alpha);
		else
			FX_Color4f (1, 1, 1, alpha);
	}
	FX_Bind (currentmodel->skins[framenum]->texnum);
	FX_TexEnv (GL_MODULATE);
	FX_Disable (GL_ALPHA_TEST);

	width = (float)frame->width;
	height = (float)frame->height;
	origin_x = (float)frame->origin_x;
	origin_y = (float)frame->origin_y;

	if (props)
	{
		FX_PropsCurrent (props);
		FX_BlendFromProps (props, 0, 0);
		FX_PropsShade (props);
		if (props->differs & FXD_SIZE)
		{
			width = (float)(int)(width * props->size[0] + 0.5f);
			height = (float)(int)(height * props->size[1] + 0.5f);
			origin_x = (float)(int)(origin_x * props->size[0] + 0.5f);
			origin_y = (float)(int)(origin_y * props->size[1] + 0.5f);
		}
	}

	FX_BeginPrim (FXP_QUADIDX, FXV_F);

	FX_TexCoord2f (0, 1);
	VectorMA (ent->origin, -origin_y, up, point);
	VectorMA (point, -origin_x, right, point);
	FX_Vertex3fv (point);

	FX_TexCoord2f (0, 0);
	VectorMA (ent->origin, height - origin_y, up, point);
	VectorMA (point, -origin_x, right, point);
	FX_Vertex3fv (point);

	FX_TexCoord2f (1, 0);
	VectorMA (ent->origin, height - origin_y, up, point);
	VectorMA (point, width - origin_x, right, point);
	FX_Vertex3fv (point);

	FX_TexCoord2f (1, 1);
	VectorMA (ent->origin, -origin_y, up, point);
	VectorMA (point, width - origin_x, right, point);
	FX_Vertex3fv (point);

	FX_EndPrim ();

	if (ent->flags & RF_FACING)
		FX_Enable (GL_CULL_FACE);
	FX_Disable (GL_ALPHA_TEST);
	FX_TexEnv (GL_REPLACE);
	if (alpha != 1.0F)
		FX_Disable (GL_BLEND);		// with alpha 1 blending stays on
	FX_Color4f (1, 1, 1, 1);
	FX_End ();
}


/*
=============
R_DrawNullModel
=============
*/
void R_DrawNullModel (void)
{
	vec3_t	shadelight;
	int		quarter;

	if (currententity->flags & RF_FULLBRIGHT)
		shadelight[0] = shadelight[1] = shadelight[2] = 1.0F;
	else if (currententity->flags & RF_DIMLIGHT)
		shadelight[0] = shadelight[1] = shadelight[2] = 0.6F;
	else
		R_LightPoint (currententity->origin, shadelight);

	{
		vec3_t	null_tint;

		if (R_EntColor_ForEntity (currententity, null_tint))
		{
			shadelight[0] *= null_tint[0];
			shadelight[1] *= null_tint[1];
			shadelight[2] *= null_tint[2];
		}
	}

	qglPushMatrix ();
	R_RotateForEntity (currententity);

	qglDisable (GL_TEXTURE_2D);
	qglColor3fv (shadelight);

	qglBegin (GL_TRIANGLE_FAN);
	qglVertex3f (0, 0, -16);
	for (quarter = 0; quarter <= 4; quarter++)
		qglVertex3f (16 * cos (quarter * M_PI / 2), 16 * sin (quarter * M_PI / 2), 0);
	qglEnd ();

	qglBegin (GL_TRIANGLE_FAN);
	qglVertex3f (0, 0, 16);
	for (quarter = 4; quarter >= 0; quarter--)
		qglVertex3f (16 * cos (quarter * M_PI / 2), 16 * sin (quarter * M_PI / 2), 0);
	qglEnd ();

	qglColor3f (1, 1, 1);
	qglPopMatrix ();
	qglEnable (GL_TEXTURE_2D);
}

//==================================================================================

// sets flag when interval seconds have passed since *last
static void R_TimingFlag (float *last, float interval, int flag)
{
	if (fabs (reftime - *last) >= interval)
	{
		spr_ticks |= flag;
		*last = reftime;
	}
}

r_transent_t	r_transents[MAX_ENTITIES];
int				r_num_transents;

// the entities of a player model drawn at the same distance: the body before the legs
static int R_TransEntCompare (const void *a, const void *b)
{
	const r_transent_t	*ta = a, *tb = b;
	int					a_body, a_legs, b_body, b_legs;

	if (ta->dist != tb->dist)
		return ta->dist < tb->dist ? 1 : -1;

	a_body = ta->ent->model && strstr (((model_t *)ta->ent->model)->name, "body.mdx");
	a_legs = ta->ent->model && strstr (((model_t *)ta->ent->model)->name, "legs.mdx");
	b_body = tb->ent->model && strstr (((model_t *)tb->ent->model)->name, "body.mdx");
	b_legs = tb->ent->model && strstr (((model_t *)tb->ent->model)->name, "legs.mdx");
	if (a_legs && b_body)
		return 1;
	if (a_body && b_legs)
		return -1;

	// the same distance: the order of the entity list
	return ta->ent < tb->ent ? -1 : (ta->ent > tb->ent);
}

/*
=============
R_DrawTranslucentEntity

One entity that waits for the translucent pass (not a beam): a model, a sprite or the null model. Draws without depth writes
when the caller has turned them off.
=============
*/
void R_DrawTranslucentEntity (entity_t *ent)
{
	currententity = ent;
	ent->drawn = 1;

	currentmodel = ent->model;
	if (!currentmodel)
	{
		R_DrawNullModel ();
		return;
	}
	switch (currentmodel->type)
	{
	case mod_alias:
		R_DrawMeshModel (ent, 0);
		break;
	case mod_brush:
		R_DrawBrushModel (ent);
		break;
	case mod_sprite:
		R_DrawSpriteModel (ent);
		break;
	default:
		ri.Sys_Error (ERR_DROP, "Bad modeltype");
		break;
	}
}

/*
=============
R_TrailPassBegin

The state of the rail trail's textured quads: blended, without depth writes, the texture's alpha times the entity's colour
(skinnum, 0x00BBGGRR) and alpha.
=============
*/
static void R_TrailPassBegin (const entity_t *ent)
{
	FX_Begin ("trail");
	FX_Enable (GL_TEXTURE_2D);
	FX_Bind (r_lasertexture->texnum);
	FX_TexEnv (GL_MODULATE);
	FX_Enable (GL_BLEND);
	FX_Disable (GL_ALPHA_TEST);
	FX_Disable (GL_CULL_FACE);
	FX_DepthMask (GL_FALSE);
	FX_Color4f ((ent->skinnum & 0xFF) / 255.0F, ((ent->skinnum >> 8) & 0xFF) / 255.0F, ((ent->skinnum >> 16) & 0xFF) / 255.0F, ent->alpha);
}

static void R_TrailPassEnd (void)
{
	FX_Enable (GL_CULL_FACE);
	FX_TexEnv (GL_REPLACE);
	FX_Disable (GL_BLEND);
	FX_DepthMask (GL_TRUE);
	FX_End ();
}

/*
=============
R_DrawTrailBeam

The rail trail: a strip from origin to oldorigin turned to face the viewer, drawn twice. A narrow pass (1.25 units each side)
blends normally; a wide pass (scale units each side, starting that much further back) adds. The strip is a 5 unit lead-in
that rises, then the rest of the way.
=============
*/
static void R_DrawTrailBeam (entity_t *ent)
{
	vec3_t	toward_start, toward_end, side, dir, a, b, lead_a, lead_b, end_a, end_b, start;
	float	halfwidth;
	int		pass;

	VectorSubtract (ent->origin, r_origin, toward_start);
	VectorSubtract (ent->oldorigin, r_origin, toward_end);
	VectorNormalize (toward_start);
	VectorNormalize (toward_end);
	CrossProduct (toward_start, toward_end, side);
	VectorSubtract (ent->oldorigin, ent->origin, dir);
	if (VectorNormalize (side) == 0 || VectorNormalize (dir) == 0)
		return;

	PROF_COUNT (PROFC_BEAMS, 1);
	PROF_COUNT (PROFC_FX_OTHER_DRAWS, 1);
	R_TrailPassBegin (ent);
	for (pass = 0; pass < 2; pass++)
	{
		halfwidth = pass ? ent->scale : 1.25F;
		FX_BlendFunc (GL_SRC_ALPHA, pass ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);

		VectorMA (ent->origin, 1.25F - halfwidth, dir, start);
		VectorMA (start, halfwidth, side, a);
		VectorMA (start, -halfwidth, side, b);
		VectorMA (a, 5, dir, lead_a);
		VectorMA (b, 5, dir, lead_b);
		VectorMA (ent->oldorigin, halfwidth, side, end_a);
		VectorMA (ent->oldorigin, -halfwidth, side, end_b);

		FX_BeginPrim (FXP_QUADIDX, FXV_F);
		FX_TexCoord2f (0.015625F, 0);
		FX_Vertex3fv (a);
		FX_TexCoord2f (0.015625F, 1);
		FX_Vertex3fv (b);
		FX_TexCoord2f (0.234375F, 1);
		FX_Vertex3fv (lead_b);
		FX_TexCoord2f (0.234375F, 0);
		FX_Vertex3fv (lead_a);

		FX_TexCoord2f (0.265625F, 0);
		FX_Vertex3fv (lead_a);
		FX_TexCoord2f (0.265625F, 1);
		FX_Vertex3fv (lead_b);
		FX_TexCoord2f (0.484375F, 1);
		FX_Vertex3fv (end_b);
		FX_TexCoord2f (0.484375F, 0);
		FX_Vertex3fv (end_a);
		FX_EndPrim ();
	}
	R_TrailPassEnd ();
}

/*
=============
R_DrawTrailFlare

The rail trail's flare: a square of scale units each side of origin, in the plane that has the unit vector in oldorigin as
its normal, added.
=============
*/
static void R_DrawTrailFlare (entity_t *ent)
{
	static const float	across[4] = {-1, 1, 1, -1}, along[4] = {-1, -1, 1, 1}, s[4] = {0.515625F, 0.984375F, 0.984375F, 0.515625F};
	vec3_t	right, up, corner;
	float	d;
	int		i;

	// two axes in the plane (the same pair MakeNormalVectors gives)
	right[0] = ent->oldorigin[2];
	right[1] = -ent->oldorigin[0];
	right[2] = ent->oldorigin[1];
	d = DotProduct (right, ent->oldorigin);
	VectorMA (right, -d, ent->oldorigin, right);
	if (VectorNormalize (right) == 0)
		return;
	CrossProduct (right, ent->oldorigin, up);

	PROF_COUNT (PROFC_FX_OTHER_DRAWS, 1);
	R_TrailPassBegin (ent);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE);
	FX_BeginPrim (FXP_QUADIDX, FXV_F);
	for (i = 0; i < 4; i++)
	{
		VectorMA (ent->origin, across[i] * ent->scale, right, corner);
		VectorMA (corner, along[i] * ent->scale, up, corner);
		FX_TexCoord2f (s[i], along[i] > 0);
		FX_Vertex3fv (corner);
	}
	FX_EndPrim ();
	R_TrailPassEnd ();
}

// a beam entity: the rail trail's strip or flare when the host asked for them, else the plain beam
static void R_DrawBeamEntity (entity_t *ent)
{
	if (ri.caps & REFEX_HOST_TRAIL_FX)
	{
		if (ent->renderfx2 & RF2_TRAIL_BEAM)
		{
			R_DrawTrailBeam (ent);
			return;
		}
		if (ent->renderfx2 & RF2_TRAIL_FLARE)
		{
			R_DrawTrailFlare (ent);
			return;
		}
	}
	R_DrawBeam (ent);
}

/*
=============
R_DrawBeams

Every beam that is not drawn yet (all but the ones that are not translucent), after the sprites and before the
particles, added to what is behind them. Not drawn in a view with RDF_NOWORLDMODELALPHA.
=============
*/
static void R_DrawBeams (void)
{
	int			index;
	entity_t	*ent;

	if (!r_drawentities->value)
		return;

	qglBlendFunc (GL_SRC_ALPHA, GL_ONE);
	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		currententity = ent = &r_newrefdef.entities[index];
		if (!(ent->flags & RF_BEAM) || ent->drawn)
			continue;
		ent->drawn = 1;
		R_DrawBeamEntity (ent);
	}
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/*
===============================================================================
KPX Through-Wall Teammate Silhouette Outline (Smooth Outer-Contour FBO Pass)

Renders all occluded teammate body parts (head + body + legs) as one unified
solid mask into an offscreen FBO sharing the world depth (via depth blit), then
composites a smooth, anti-aliased outer-silhouette contour onto the scene
framebuffer. Eliminates internal mesh/limb seams and keeps outline thickness
smooth and consistent at all distances.
===============================================================================
*/
int r_outline_mask_mode = 0;

#define SILGL_READ_FRAMEBUFFER			0x8CA8
#define SILGL_DRAW_FRAMEBUFFER			0x8CA9
#define SILGL_FRAMEBUFFER				0x8D40
#define SILGL_RENDERBUFFER				0x8D41
#define SILGL_COLOR_ATTACHMENT0			0x8CE0
#define SILGL_DEPTH_STENCIL_ATTACHMENT	0x821A
#define SILGL_DEPTH24_STENCIL8			0x88F0
#define SILGL_FRAMEBUFFER_COMPLETE		0x8CD5
#define SILGL_CLAMP_TO_EDGE				0x812F

static void   (APIENTRY *sglGenFramebuffers) (GLsizei, GLuint *);
static void   (APIENTRY *sglDeleteFramebuffers) (GLsizei, const GLuint *);
static void   (APIENTRY *sglBindFramebuffer) (GLenum, GLuint);
static void   (APIENTRY *sglFramebufferTexture2D) (GLenum, GLenum, GLenum, GLuint, GLint);
static void   (APIENTRY *sglFramebufferRenderbuffer) (GLenum, GLenum, GLenum, GLuint);
static GLenum (APIENTRY *sglCheckFramebufferStatus) (GLenum);
static void   (APIENTRY *sglBlitFramebuffer) (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static void   (APIENTRY *sglGenRenderbuffers) (GLsizei, GLuint *);
static void   (APIENTRY *sglDeleteRenderbuffers) (GLsizei, const GLuint *);
static void   (APIENTRY *sglBindRenderbuffer) (GLenum, GLuint);
static void   (APIENTRY *sglRenderbufferStorage) (GLenum, GLenum, GLsizei, GLsizei);

static struct
{
	int			state;		/* 0=uninit, 1=ready, -1=unavailable (fallback) */
	GLuint		fbo;
	GLuint		tex;
	GLuint		depth_rb;
	int			w, h;
	int			blit_checked;
	int			idle_frames;
	int			reg_seq;
	glprog_t	prog_opt;
	int			u_opt_mask;
	int			u_opt_inv;
	int			u_opt_rad;
	glprog_t	prog_legacy;
	int			u_leg_mask;
	int			u_leg_inv;
	int			u_leg_rad;
} r_sil;

static const char r_sil_vs[] =
	"varying vec2 v_uv;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = vec4 (gl_Vertex.xy, 0.0, 1.0);\n"
	"\tv_uv = gl_MultiTexCoord0.xy;\n"
	"}\n";

/* Optimized zero-trig, interior-early-out 12-tap staggered outline shader (r_sil_opt 1) */
static const char r_sil_fs_opt[] =
	"uniform sampler2D u_mask;\n"
	"uniform float u_inv[2];\n"
	"uniform float u_rad;\n"
	"varying vec2 v_uv;\n"
	"void main ()\n"
	"{\n"
	"\tvec2 px = vec2 (u_inv[0], u_inv[1]);\n"
	"\tvec4 c = texture2D (u_mask, v_uv);\n"
	"\tfloat outer_only = 1.0;\n"
	"\tif (c.a > 0.004)\n"
	"\t{\n"
	"\t\tfloat c4 = texture2D (u_mask, v_uv + vec2 ( px.x, 0.0)).a\n"
	"\t\t         + texture2D (u_mask, v_uv + vec2 (-px.x, 0.0)).a\n"
	"\t\t         + texture2D (u_mask, v_uv + vec2 (0.0,  px.y)).a\n"
	"\t\t         + texture2D (u_mask, v_uv + vec2 (0.0, -px.y)).a;\n"
	"\t\tfloat c_aa = c.a * 0.55 + c4 * 0.1125;\n"
	"\t\touter_only = 1.0 - smoothstep (0.32, 0.86, c_aa);\n"
	"\t\tif (outer_only <= 0.004)\n"
	"\t\t\tdiscard;\n"
	"\t}\n"
	"\tfloat core_max = c.a;\n"
	"\tvec3 col_acc = c.rgb * c.a;\n"
	"\tfloat col_w = c.a;\n"
	"\tvec2 d1 = px * (u_rad * 0.48);\n"
	"\tvec4 s0 = texture2D (u_mask, v_uv + vec2 ( d1.x, 0.0));\n"
	"\tvec4 s1 = texture2D (u_mask, v_uv + vec2 (-d1.x, 0.0));\n"
	"\tvec4 s2 = texture2D (u_mask, v_uv + vec2 (0.0,  d1.y));\n"
	"\tvec4 s3 = texture2D (u_mask, v_uv + vec2 (0.0, -d1.y));\n"
	"\tcore_max = max (core_max, max (max (s0.a, s1.a), max (s2.a, s3.a)));\n"
	"\tcol_acc += s0.rgb * s0.a + s1.rgb * s1.a + s2.rgb * s2.a + s3.rgb * s3.a;\n"
	"\tcol_w += s0.a + s1.a + s2.a + s3.a;\n"
	"\tvec2 d2 = px * (u_rad * 0.94);\n"
	"\tvec2 oA = vec2 (0.92387953, 0.38268343) * d2;\n"
	"\tvec2 oB = vec2 (0.38268343, 0.92387953) * d2;\n"
	"\tvec4 r0 = texture2D (u_mask, v_uv + vec2 ( oA.x,  oA.y));\n"
	"\tvec4 r1 = texture2D (u_mask, v_uv + vec2 (-oA.x,  oA.y));\n"
	"\tvec4 r2 = texture2D (u_mask, v_uv + vec2 ( oA.x, -oA.y));\n"
	"\tvec4 r3 = texture2D (u_mask, v_uv + vec2 (-oA.x, -oA.y));\n"
	"\tvec4 r4 = texture2D (u_mask, v_uv + vec2 ( oB.x,  oB.y));\n"
	"\tvec4 r5 = texture2D (u_mask, v_uv + vec2 (-oB.x,  oB.y));\n"
	"\tvec4 r6 = texture2D (u_mask, v_uv + vec2 ( oB.x, -oB.y));\n"
	"\tvec4 r7 = texture2D (u_mask, v_uv + vec2 (-oB.x, -oB.y));\n"
	"\tfloat ring_sum = r0.a + r1.a + r2.a + r3.a + r4.a + r5.a + r6.a + r7.a;\n"
	"\tfloat ring_max = max (max (max (r0.a, r1.a), max (r2.a, r3.a)), max (max (r4.a, r5.a), max (r6.a, r7.a)));\n"
	"\tif (core_max <= 0.004 && ring_max <= 0.004)\n"
	"\t\tdiscard;\n"
	"\tcol_acc += (r0.rgb * r0.a + r1.rgb * r1.a + r2.rgb * r2.a + r3.rgb * r3.a\n"
	"\t          + r4.rgb * r4.a + r5.rgb * r5.a + r6.rgb * r6.a + r7.rgb * r7.a) * 0.5;\n"
	"\tcol_w += ring_sum * 0.5;\n"
	"\tfloat outer_soft = smoothstep (0.04, 0.30, ring_sum * 0.125);\n"
	"\tfloat contour = max (smoothstep (0.14, 0.84, core_max), outer_soft * 0.94);\n"
	"\tfloat alpha = contour * outer_only * 0.92;\n"
	"\tif (alpha <= 0.004)\n"
	"\t\tdiscard;\n"
	"\tvec3 base_col = (col_w > 0.001) ? (col_acc / col_w) : vec3 (1.0);\n"
	"\tvec3 final_col = mix (base_col, min (base_col * 1.18 + vec3 (0.14), vec3 (1.0)), contour * 0.65);\n"
	"\tgl_FragColor = vec4 (final_col, alpha);\n"
	"}\n";

/* Legacy 29-tap polar shader preserved for r_sil_opt 0 A/B benchmarking */
static const char r_sil_fs_legacy[] =
	"uniform sampler2D u_mask;\n"
	"uniform float u_inv[2];\n"
	"uniform float u_rad;\n"
	"varying vec2 v_uv;\n"
	"void main ()\n"
	"{\n"
	"\tvec2 px = vec2 (u_inv[0], u_inv[1]);\n"
	"\tvec4 c = texture2D (u_mask, v_uv);\n"
	"\tfloat c4 = texture2D (u_mask, v_uv + vec2 ( px.x, 0.0)).a\n"
	"\t         + texture2D (u_mask, v_uv + vec2 (-px.x, 0.0)).a\n"
	"\t         + texture2D (u_mask, v_uv + vec2 (0.0,  px.y)).a\n"
	"\t         + texture2D (u_mask, v_uv + vec2 (0.0, -px.y)).a;\n"
	"\tfloat c_aa = c.a * 0.55 + c4 * 0.1125;\n"
	"\tfloat outer_only = 1.0 - smoothstep (0.32, 0.86, c_aa);\n"
	"\tif (outer_only <= 0.004)\n"
	"\t\tdiscard;\n"
	"\tfloat core_max = c.a;\n"
	"\tfloat ring_sum = 0.0;\n"
	"\tfloat ring_max = 0.0;\n"
	"\tvec3 col_acc = c.rgb * c.a;\n"
	"\tfloat col_w = c.a;\n"
	"\tvec2 d1 = px * (u_rad * 0.48);\n"
	"\tfor (int i = 0; i < 8; i++)\n"
	"\t{\n"
	"\t\tfloat ang = float (i) * 0.78539816;\n"
	"\t\tvec4 s = texture2D (u_mask, v_uv + vec2 (cos (ang), sin (ang)) * d1);\n"
	"\t\tcore_max = max (core_max, s.a);\n"
	"\t\tcol_acc += s.rgb * s.a;\n"
	"\t\tcol_w += s.a;\n"
	"\t}\n"
	"\tvec2 d2 = px * (u_rad * 0.96);\n"
	"\tfor (int i = 0; i < 16; i++)\n"
	"\t{\n"
	"\t\tfloat ang = float (i) * 0.39269908;\n"
	"\t\tvec4 s = texture2D (u_mask, v_uv + vec2 (cos (ang), sin (ang)) * d2);\n"
	"\t\tring_sum += s.a;\n"
	"\t\tring_max = max (ring_max, s.a);\n"
	"\t\tcol_acc += s.rgb * s.a * 0.5;\n"
	"\t\tcol_w += s.a * 0.5;\n"
	"\t}\n"
	"\tif (core_max <= 0.004 && ring_max <= 0.004)\n"
	"\t\tdiscard;\n"
	"\tfloat outer_soft = smoothstep (0.04, 0.30, ring_sum / 16.0);\n"
	"\tfloat contour = max (smoothstep (0.14, 0.84, core_max), outer_soft * 0.94);\n"
	"\tfloat alpha = contour * outer_only * 0.92;\n"
	"\tif (alpha <= 0.004)\n"
	"\t\tdiscard;\n"
	"\tvec3 base_col = (col_w > 0.001) ? (col_acc / col_w) : vec3 (1.0);\n"
	"\tvec3 final_col = mix (base_col, min (base_col * 1.18 + vec3 (0.14), vec3 (1.0)), contour * 0.65);\n"
	"\tgl_FragColor = vec4 (final_col, alpha);\n"
	"}\n";

static void R_SilFreeTarget (void)
{
	if (r_sil.fbo && sglDeleteFramebuffers)
		sglDeleteFramebuffers (1, &r_sil.fbo);
	if (r_sil.depth_rb && sglDeleteRenderbuffers)
		sglDeleteRenderbuffers (1, &r_sil.depth_rb);
	if (r_sil.tex)
		qglDeleteTextures (1, &r_sil.tex);
	r_sil.fbo = 0;
	r_sil.depth_rb = 0;
	r_sil.tex = 0;
	r_sil.w = 0;
	r_sil.h = 0;
	r_sil.idle_frames = 0;
}

static void R_SilCheckIdle (void)
{
	if (!r_sil.fbo)
		return;
	if (!r_sil_opt || r_sil_opt->value != 0.0f)
	{
		if (r_sil.reg_seq != registration_sequence)
			R_SilFreeTarget ();
	}
}

static void R_ShutdownTeamOutlines (void)
{
	if (r_sil.state > 0)
		R_SilFreeTarget ();
	GLP_Free (&r_sil.prog_opt);
	GLP_Free (&r_sil.prog_legacy);
	memset (&r_sil, 0, sizeof(r_sil));
	r_outline_mask_mode = 0;
}

static int R_SilEnsure (int vw, int vh, GLuint scene_fbo, int use_opt)
{
	if (r_sil.state < 0)
		return 0;

	if (r_sil.state == 0)
	{
		r_sil.state = -1;
		sglGenFramebuffers = NULL;
		if (GLC_Version (3, 0) || GLC_Extension ("GL_ARB_framebuffer_object"))
		{
			*(void **)&sglGenFramebuffers = QGL_GetProcAddress ("glGenFramebuffers");
			*(void **)&sglDeleteFramebuffers = QGL_GetProcAddress ("glDeleteFramebuffers");
			*(void **)&sglBindFramebuffer = QGL_GetProcAddress ("glBindFramebuffer");
			*(void **)&sglFramebufferTexture2D = QGL_GetProcAddress ("glFramebufferTexture2D");
			*(void **)&sglFramebufferRenderbuffer = QGL_GetProcAddress ("glFramebufferRenderbuffer");
			*(void **)&sglCheckFramebufferStatus = QGL_GetProcAddress ("glCheckFramebufferStatus");
			*(void **)&sglBlitFramebuffer = QGL_GetProcAddress ("glBlitFramebuffer");
			*(void **)&sglGenRenderbuffers = QGL_GetProcAddress ("glGenRenderbuffers");
			*(void **)&sglDeleteRenderbuffers = QGL_GetProcAddress ("glDeleteRenderbuffers");
			*(void **)&sglBindRenderbuffer = QGL_GetProcAddress ("glBindRenderbuffer");
			*(void **)&sglRenderbufferStorage = QGL_GetProcAddress ("glRenderbufferStorage");
		}
		if (!sglGenFramebuffers || !sglDeleteFramebuffers || !sglBindFramebuffer
			|| !sglFramebufferTexture2D || !sglFramebufferRenderbuffer || !sglCheckFramebufferStatus
			|| !sglBlitFramebuffer || !sglGenRenderbuffers || !sglDeleteRenderbuffers
			|| !sglBindRenderbuffer || !sglRenderbufferStorage || !GLC_OkForGpuPath ()
			|| !qglSelectTextureSGIS)
		{
			return 0;
		}
		if (!GLP_Build (&r_sil.prog_opt, "kpx_team_silhouette_opt", r_sil_vs, r_sil_fs_opt, NULL, NULL, 0))
			return 0;
		r_sil.u_opt_mask = GLP_Uniform (&r_sil.prog_opt, "u_mask");
		r_sil.u_opt_inv = GLP_Uniform (&r_sil.prog_opt, "u_inv");
		r_sil.u_opt_rad = GLP_Uniform (&r_sil.prog_opt, "u_rad");
		r_sil.state = 1;
	}

	if (!use_opt && !r_sil.prog_legacy.id)
	{
		if (!GLP_Build (&r_sil.prog_legacy, "kpx_team_silhouette", r_sil_vs, r_sil_fs_legacy, NULL, NULL, 0))
			return 0;
		r_sil.u_leg_mask = GLP_Uniform (&r_sil.prog_legacy, "u_mask");
		r_sil.u_leg_inv = GLP_Uniform (&r_sil.prog_legacy, "u_inv");
		r_sil.u_leg_rad = GLP_Uniform (&r_sil.prog_legacy, "u_rad");
	}

	if (r_sil.w != vw || r_sil.h != vh || !r_sil.fbo)
	{
		GLenum	status;

		R_SilFreeTarget ();
		while (qglGetError () != GL_NO_ERROR)
			;

		qglGenTextures (1, &r_sil.tex);
		qglSelectTextureSGIS (GL_TEXTURE0_SGIS + 2);
		qglBindTexture (GL_TEXTURE_2D, r_sil.tex);
		qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, vw, vh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, SILGL_CLAMP_TO_EDGE);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, SILGL_CLAMP_TO_EDGE);
		qglBindTexture (GL_TEXTURE_2D, 0);
		qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);

		sglGenRenderbuffers (1, &r_sil.depth_rb);
		sglBindRenderbuffer (SILGL_RENDERBUFFER, r_sil.depth_rb);
		sglRenderbufferStorage (SILGL_RENDERBUFFER, SILGL_DEPTH24_STENCIL8, vw, vh);
		sglBindRenderbuffer (SILGL_RENDERBUFFER, 0);

		sglGenFramebuffers (1, &r_sil.fbo);
		sglBindFramebuffer (SILGL_FRAMEBUFFER, r_sil.fbo);
		sglFramebufferTexture2D (SILGL_FRAMEBUFFER, SILGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r_sil.tex, 0);
		sglFramebufferRenderbuffer (SILGL_FRAMEBUFFER, SILGL_DEPTH_STENCIL_ATTACHMENT, SILGL_RENDERBUFFER, r_sil.depth_rb);
		status = sglCheckFramebufferStatus (SILGL_FRAMEBUFFER);
		sglBindFramebuffer (SILGL_FRAMEBUFFER, scene_fbo);
		if (status != SILGL_FRAMEBUFFER_COMPLETE || qglGetError () != GL_NO_ERROR)
		{
			R_SilFreeTarget ();
			r_sil.state = -1;
			return 0;
		}
		r_sil.w = vw;
		r_sil.h = vh;
		r_sil.blit_checked = 0;
	}

	r_sil.idle_frames = 0;
	r_sil.reg_seq = registration_sequence;
	return 1;
}

typedef struct
{
	int	x0, y0, x1, y1;
} sil_rect_t;

static int R_SilProjectEntityRect (const entity_t *ent, const float mvp[16], int vw, int vh, int pad, sil_rect_t *out)
{
	static const int edges[12][2] = {
		{0,1}, {2,3}, {4,5}, {6,7},
		{0,2}, {1,3}, {4,6}, {5,7},
		{0,4}, {1,5}, {2,6}, {3,7}
	};
	const model_t	*m = (const model_t *)ent->model;
	float			grow = (ent->scale != 0.0f) ? (ent->scale + 1.0f) : 1.0f;
	float			rad = (m && m->radius > 1.0f) ? (m->radius * 1.35f) : 56.0f;
	float			clip[8][4];
	float			minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
	int				i, any_front = 0, any_ndc = 0;
	int				out_l = 1, out_r = 1, out_b = 1, out_t = 1, out_f = 1;
	int				x0, y0, x1, y1;

	if (grow < 0.01f)
		grow = 0.01f;
	rad *= grow;
	if (rad < 56.0f)
		rad = 56.0f;
	rad += 16.0f;

	for (i = 0; i < 8; i++)
	{
		float wx = ent->origin[0] + ((i & 1) ? rad : -rad);
		float wy = ent->origin[1] + ((i & 2) ? rad : -rad);
		float wz = ent->origin[2] + ((i & 4) ? rad : -rad);
		float cx = mvp[0] * wx + mvp[4] * wy + mvp[8]  * wz + mvp[12];
		float cy = mvp[1] * wx + mvp[5] * wy + mvp[9]  * wz + mvp[13];
		float cz = mvp[2] * wx + mvp[6] * wy + mvp[10] * wz + mvp[14];
		float cw = mvp[3] * wx + mvp[7] * wy + mvp[11] * wz + mvp[15];

		clip[i][0] = cx;
		clip[i][1] = cy;
		clip[i][2] = cz;
		clip[i][3] = cw;
		if (cw > 0.001f)
		{
			float nx = cx / cw;
			float ny = cy / cw;
			any_front = 1;
			any_ndc = 1;
			if (nx < minx) minx = nx;
			if (nx > maxx) maxx = nx;
			if (ny < miny) miny = ny;
			if (ny > maxy) maxy = ny;
		}
		if (cx >= -cw) out_l = 0;
		if (cx <=  cw) out_r = 0;
		if (cy >= -cw) out_b = 0;
		if (cy <=  cw) out_t = 0;
		if (cz <=  cw) out_f = 0;
	}

	if (!any_front || out_l || out_r || out_b || out_t || out_f)
		return 0;

	/* Clip cube edges crossing near plane w = 0.001 so teammates standing close by keep exact tight bounds */
	for (i = 0; i < 12; i++)
	{
		const float *a = clip[edges[i][0]];
		const float *b = clip[edges[i][1]];
		int fa = (a[3] > 0.001f);
		int fb = (b[3] > 0.001f);
		if (fa != fb)
		{
			float t = (0.001f - a[3]) / (b[3] - a[3]);
			float nx = (a[0] + t * (b[0] - a[0])) / 0.001f;
			float ny = (a[1] + t * (b[1] - a[1])) / 0.001f;
			any_ndc = 1;
			if (nx < minx) minx = nx;
			if (nx > maxx) maxx = nx;
			if (ny < miny) miny = ny;
			if (ny > maxy) maxy = ny;
		}
	}

	if (!any_ndc)
		return 0;

	x0 = (int)floorf ((minx * 0.5f + 0.5f) * (float)vw) - pad;
	y0 = (int)floorf ((miny * 0.5f + 0.5f) * (float)vh) - pad;
	x1 = (int)ceilf  ((maxx * 0.5f + 0.5f) * (float)vw) + pad;
	y1 = (int)ceilf  ((maxy * 0.5f + 0.5f) * (float)vh) + pad;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > vw) x1 = vw;
	if (y1 > vh) y1 = vh;
	if (x0 >= x1 || y0 >= y1)
		return 0;

	out->x0 = x0;
	out->y0 = y0;
	out->x1 = x1;
	out->y1 = y1;
	return 1;
}

static void R_DrawTeamOutlines (void)
{
	int			index;
	entity_t	*ent;
	qboolean	any_outline = false;
	qboolean	reversed_z = (gldepthmin > gldepthmax) ? true : false;
	int			vx, vy, vw, vh;
	GLuint		scene_fbo;
	int			use_opt = (!r_sil_opt || r_sil_opt->value != 0.0f) ? 1 : 0;

	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		ent = &r_newrefdef.entities[index];
		if ((ent->renderfx2 & (RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE))
			&& !(ent->flags & (RF_WEAPONMODEL | RF_DEPTHHACK))
			&& ent->model && ((model_t *)ent->model)->type == mod_alias)
		{
			any_outline = true;
			break;
		}
	}
	if (!any_outline)
	{
		R_SilCheckIdle ();
		return;
	}

	vx = GL_VR_EyeActive () ? 0 : r_newrefdef.x;
	vw = r_newrefdef.width;
	vh = r_newrefdef.height;
	vy = GL_VR_EyeActive () ? 0 : (vid.height - r_newrefdef.y - vh);
	scene_fbo = (GLuint)POST_SceneFramebuffer ();

	if (!gl_ztrick->value && !gl_state.stereo_enabled && vw > 0 && vh > 0)
	{
		GLenum		saved_sb, saved_db;
		float		inv[2];
		float		rad_px;
		int			pad_px;
		sil_rect_t	rects[64];
		int			nrects = 0;
		int			r, merged;
		glprog_t	*prog;
		int			u_mask, u_inv, u_rad;

		rad_px = 2.6f * ((float)vh / 720.0f);
		if (rad_px < 2.0f)
			rad_px = 2.0f;
		if (rad_px > 5.0f)
			rad_px = 5.0f;
		pad_px = (int)ceilf (rad_px) + 4;

		if (use_opt)
		{
			const float *proj = GLS_Matrix (GL_PROJECTION);
			float mvp[16];
			int col, row, k;

			for (col = 0; col < 4; col++)
			{
				for (row = 0; row < 4; row++)
				{
					float s = 0.0f;
					for (k = 0; k < 4; k++)
						s += proj[k * 4 + row] * r_world_matrix[col * 4 + k];
					mvp[col * 4 + row] = s;
				}
			}

			for (index = 0; index < r_newrefdef.num_entities; index++)
			{
				sil_rect_t rc;
				ent = &r_newrefdef.entities[index];
				if ((ent->renderfx2 & (RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE))
					&& !(ent->flags & (RF_WEAPONMODEL | RF_DEPTHHACK))
					&& ent->model && ((model_t *)ent->model)->type == mod_alias)
				{
					if (R_SilProjectEntityRect (ent, mvp, vw, vh, pad_px, &rc))
					{
						if (nrects < 64)
							rects[nrects++] = rc;
						else
						{
							rects[0].x0 = 0; rects[0].y0 = 0;
							rects[0].x1 = vw; rects[0].y1 = vh;
							nrects = 1;
							break;
						}
					}
				}
			}

			if (nrects == 0)
			{
				R_SilCheckIdle ();
				return;
			}
		}
		else
		{
			rects[0].x0 = 0; rects[0].y0 = 0;
			rects[0].x1 = vw; rects[0].y1 = vh;
			nrects = 1;
		}

		if (!R_SilEnsure (vw, vh, scene_fbo, use_opt))
			goto sil_fallback;

		if (use_opt)
		{
			/* Merge overlapping or near-touching rects so composite quads are strictly disjoint (zero double-blend) */
			do
			{
				int a, b;
				merged = 0;
				for (a = 0; a < nrects; a++)
				{
					for (b = a + 1; b < nrects; b++)
					{
						if (rects[a].x0 - pad_px <= rects[b].x1 && rects[b].x0 - pad_px <= rects[a].x1
							&& rects[a].y0 - pad_px <= rects[b].y1 && rects[b].y0 - pad_px <= rects[a].y1)
						{
							if (rects[b].x0 < rects[a].x0) rects[a].x0 = rects[b].x0;
							if (rects[b].y0 < rects[a].y0) rects[a].y0 = rects[b].y0;
							if (rects[b].x1 > rects[a].x1) rects[a].x1 = rects[b].x1;
							if (rects[b].y1 > rects[a].y1) rects[a].y1 = rects[b].y1;
							rects[b] = rects[--nrects];
							merged = 1;
							break;
						}
					}
					if (merged)
						break;
				}
			} while (merged);
		}

		/* 1. Copy current world+brush depth into our silhouette mask FBO (scissored to disjoint rects when r_sil_opt 1) */
		if (!r_sil.blit_checked)
			while (qglGetError () != GL_NO_ERROR)
				;
		sglBindFramebuffer (SILGL_READ_FRAMEBUFFER, scene_fbo);
		sglBindFramebuffer (SILGL_DRAW_FRAMEBUFFER, r_sil.fbo);
		if (use_opt)
		{
			for (r = 0; r < nrects; r++)
			{
				int bx0 = rects[r].x0 - pad_px;
				int by0 = rects[r].y0 - pad_px;
				int bx1 = rects[r].x1 + pad_px;
				int by1 = rects[r].y1 + pad_px;
				if (bx0 < 0) bx0 = 0;
				if (by0 < 0) by0 = 0;
				if (bx1 > vw) bx1 = vw;
				if (by1 > vh) by1 = vh;
				sglBlitFramebuffer (vx + bx0, vy + by0, vx + bx1, vy + by1,
					bx0, by0, bx1, by1, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
			}
		}
		else
		{
			sglBlitFramebuffer (vx, vy, vx + vw, vy + vh, 0, 0, vw, vh, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
		}
		if (!r_sil.blit_checked)
		{
			r_sil.blit_checked = 1;
			if (qglGetError () != GL_NO_ERROR)
			{
				sglBindFramebuffer (SILGL_FRAMEBUFFER, scene_fbo);
				R_SilFreeTarget ();
				r_sil.state = -1;
				goto sil_fallback;
			}
		}

		/* 2. Render all behind-wall teammate meshes as a unified flat silhouette mask (zero glGetFloatv!) */
		sglBindFramebuffer (SILGL_FRAMEBUFFER, r_sil.fbo);
		qglViewport (0, 0, vw, vh);
		qglClearColor (0.0f, 0.0f, 0.0f, 0.0f);
		if (use_opt)
		{
			qglEnable (GL_SCISSOR_TEST);
			for (r = 0; r < nrects; r++)
			{
				int cx0 = rects[r].x0 - pad_px;
				int cy0 = rects[r].y0 - pad_px;
				int cx1 = rects[r].x1 + pad_px;
				int cy1 = rects[r].y1 + pad_px;
				if (cx0 < 0) cx0 = 0;
				if (cy0 < 0) cy0 = 0;
				if (cx1 > vw) cx1 = vw;
				if (cy1 > vh) cy1 = vh;
				qglScissor (cx0, cy0, cx1 - cx0, cy1 - cy0);
				qglClear (GL_COLOR_BUFFER_BIT);
			}
			qglDisable (GL_SCISSOR_TEST);
		}
		else
		{
			qglClear (GL_COLOR_BUFFER_BIT);
		}
		qglClearColor (r_clear_color[0], r_clear_color[1], r_clear_color[2], r_clear_color[3]);

		qglDepthFunc (reversed_z ? GL_LESS : GL_GREATER);
		qglDepthMask (0);
		qglEnable (GL_POLYGON_OFFSET_FILL);
		qglPolygonOffset (reversed_z ? 2.0f : -2.0f, reversed_z ? 1200.0f : -1200.0f);
		r_outline_mask_mode = 1;

		for (index = 0; index < r_newrefdef.num_entities; index++)
		{
			ent = &r_newrefdef.entities[index];
			if ((ent->renderfx2 & (RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE))
				&& !(ent->flags & (RF_WEAPONMODEL | RF_DEPTHHACK))
				&& ent->model && ((model_t *)ent->model)->type == mod_alias)
			{
				currententity = ent;
				currentmodel = ent->model;
				R_DrawMeshModel (ent, 2);
			}
		}

		r_outline_mask_mode = 0;
		qglDisable (GL_POLYGON_OFFSET_FILL);

		/* 3. Composite the smooth outer-silhouette contour back onto the scene framebuffer */
		sglBindFramebuffer (SILGL_FRAMEBUFFER, scene_fbo);
		if (!scene_fbo)
		{
			qglDrawBuffer (GL_BACK);
			qglReadBuffer (GL_BACK);
		}
		qglViewport (vx, vy, vw, vh);

		GLV_Reset ();
		GLS_BlendFunc (&saved_sb, &saved_db);
		qglDisable (GL_DEPTH_TEST);
		qglDisable (GL_CULL_FACE);
		qglDisable (GL_ALPHA_TEST);
		qglEnable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

		qglSelectTextureSGIS (GL_TEXTURE0_SGIS + 2);
		qglBindTexture (GL_TEXTURE_2D, r_sil.tex);

		inv[0] = 1.0f / (float)vw;
		inv[1] = 1.0f / (float)vh;

		if (use_opt)
		{
			prog = &r_sil.prog_opt;
			u_mask = r_sil.u_opt_mask;
			u_inv = r_sil.u_opt_inv;
			u_rad = r_sil.u_opt_rad;
		}
		else
		{
			prog = &r_sil.prog_legacy;
			u_mask = r_sil.u_leg_mask;
			u_inv = r_sil.u_leg_inv;
			u_rad = r_sil.u_leg_rad;
		}

		GLP_Use (prog);
		GLP_Set1i (prog, u_mask, 2);
		GLP_Set1fv (prog, u_inv, 2, inv);
		GLP_Set1f (prog, u_rad, rad_px);

		qglBegin (GL_QUADS);
		for (r = 0; r < nrects; r++)
		{
			float u0 = (float)rects[r].x0 * inv[0];
			float v0 = (float)rects[r].y0 * inv[1];
			float u1 = (float)rects[r].x1 * inv[0];
			float v1 = (float)rects[r].y1 * inv[1];
			float nx0 = u0 * 2.0f - 1.0f;
			float ny0 = v0 * 2.0f - 1.0f;
			float nx1 = u1 * 2.0f - 1.0f;
			float ny1 = v1 * 2.0f - 1.0f;

			qglTexCoord2f (u0, v0); qglVertex2f (nx0, ny0);
			qglTexCoord2f (u1, v0); qglVertex2f (nx1, ny0);
			qglTexCoord2f (u1, v1); qglVertex2f (nx1, ny1);
			qglTexCoord2f (u0, v1); qglVertex2f (nx0, ny1);
		}
		qglEnd ();

		GLP_Use (NULL);
		qglBindTexture (GL_TEXTURE_2D, 0);
		qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);

		qglDisable (GL_BLEND);
		qglBlendFunc (saved_sb, saved_db);
		if (gl_cull->value)
			qglEnable (GL_CULL_FACE);
		qglEnable (GL_DEPTH_TEST);
		qglDepthFunc (reversed_z ? GL_GEQUAL : GL_LEQUAL);
		qglDepthMask (1);
		return;
	}

sil_fallback:
	/* Fallback when FBOs are unavailable or gl_ztrick/stereo is enabled */
	qglDepthFunc (reversed_z ? GL_LESS : GL_GREATER);
	qglDepthMask (0);
	qglEnable (GL_POLYGON_OFFSET_FILL);
	qglPolygonOffset (reversed_z ? 2.0f : -2.0f, reversed_z ? 2.0f : -2.0f);
	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		ent = &r_newrefdef.entities[index];
		if ((ent->renderfx2 & (RF2_KPX_OUTLINE_RED | RF2_KPX_OUTLINE_BLUE))
			&& !(ent->flags & (RF_WEAPONMODEL | RF_DEPTHHACK))
			&& ent->model && ((model_t *)ent->model)->type == mod_alias)
		{
			currententity = ent;
			currentmodel = ent->model;
			R_DrawMeshModel (ent, 2);
		}
	}
	qglDisable (GL_POLYGON_OFFSET_FILL);
	qglDepthFunc (reversed_z ? GL_GEQUAL : GL_LEQUAL);
	qglDepthMask (1);
}

/*
=============
R_DrawEntitiesOnList

Opaque (and reflective) entities first with depth writes. The beams that are not opaque wait for R_DrawBeams; the models
and sprites left over (translucent, blended) are only listed here, far to near: R_DrawAlphaSurfaces draws them between
the translucent faces of the map by depth.
=============
*/
void R_DrawEntitiesOnList (void)
{
	int			index;
	entity_t	*ent;
	r_transent_t	*te;
	vec3_t		offset;

	r_num_transents = 0;
	if (!r_drawentities->value)
		return;

	spr_ticks = 0;
	R_TimingFlag (&spr_tick_005, 0.05f, 0x1);
	R_TimingFlag (&spr_tick_010, 0.1f, 0x2);
	R_TimingFlag (&spr_tick_020, 0.2f, 0x4);
	R_TimingFlag (&spr_tick_050, 0.5f, 0x8);
	R_TimingFlag (&spr_tick_100, 1.0f, 0x10);

	// Pass 1A: draw opaque brush models first so doors/brush geometry populate depth
	// before the through-wall team outline pass (world BSP is already in depth).
	qglDepthMask (1);
	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		currententity = ent = &r_newrefdef.entities[index];
		if (R_WasEntityMergedInWorld (index))
		{
			ent->drawn = 1;
			continue;
		}
		ent->drawn = 0;

		if (ent->model && RM_ModelReflects (ent->model))
			ent->flags |= RF_REFL_MAP;

		if (ent->renderfx2 & (RF2_SURF_ALPHA | RF2_PASSALPHA))
			continue;
		if ((ent->flags & RF_TRANSLUCENT) && !(ent->flags & RF_REFL_MAP))
			continue;

		currentmodel = ent->model;
		if (currentmodel && currentmodel->type == mod_brush)
		{
			ent->drawn = 1;
			R_DrawBrushModel (ent);
		}
	}

	// Pass 1B: KPX through-wall team-colored outer silhouette outline pass.
	// Runs after world + opaque brushes and BEFORE opaque meshes / first-person weapon:
	// - visible teammates never self-occlude against their own geometry,
	// - opaque meshes and the RF_WEAPONMODEL/RF_DEPTHHACK gun cleanly overdraw behind-wall outlines.
	R_DrawTeamOutlines ();

	// Pass 1C: draw remaining non-transparent entities (meshes, weapons, beams, null models)
	qglDepthMask (1);
	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		currententity = ent = &r_newrefdef.entities[index];
		if (ent->drawn)
			continue;

		if (ent->renderfx2 & (RF2_SURF_ALPHA | RF2_PASSALPHA))
			continue;
		if ((ent->flags & RF_TRANSLUCENT) && !(ent->flags & RF_REFL_MAP))
			continue;
		if (ent->model && ((model_t *)ent->model)->type == mod_alias && RM_ModelBlends (ent->model))
			continue;

		if (ent->flags & RF_BEAM)
		{
			ent->drawn = 1;
			R_DrawBeamEntity (ent);
			continue;
		}

		currentmodel = ent->model;
		if (!currentmodel)
		{
			ent->drawn = 1;
			R_DrawNullModel ();
			continue;
		}
		switch (currentmodel->type)
		{
		case mod_alias:
			ent->drawn = 1;
			if (ent->flags & RF_REFL_MAP)
				R_DrawMeshModel (ent, 1);
			R_DrawMeshModel (ent, 0);
			break;
		case mod_brush:
			ent->drawn = 1;
			R_DrawBrushModel (ent);
			break;
		case mod_sprite:
			break;		// sprites go with the transparent entities
		default:
			ri.Sys_Error (ERR_DROP, "Bad modeltype");
			break;
		}
	}

	// then the rest, without z writes: listed for R_DrawAlphaSurfaces
	qglDepthMask (0);
	for (index = 0; index < r_newrefdef.num_entities; index++)
	{
		currententity = ent = &r_newrefdef.entities[index];

		if (ent->drawn || (ent->flags & RF_BEAM))
			continue;

		// a host with a longer entity list than ours: the ones past the list are drawn now, in list order
		if (r_num_transents == MAX_ENTITIES)
		{
			R_DrawTranslucentEntity (ent);
			continue;
		}

		te = &r_transents[r_num_transents++];
		te->ent = ent;
		VectorCopy (ent->origin, te->center);
		if (ent->model)
		{
			const model_t	*mod = ent->model;
			int				axis;

			for (axis = 0; axis < 3; axis++)
				te->center[axis] += (mod->mins[axis] + mod->maxs[axis]) * 0.5f;
		}
		if (ent->flags & (RF_WEAPONMODEL | RF_DEPTHHACK))
			te->dist = -1.0f;
		else
		{
			VectorSubtract (te->center, r_origin, offset);
			te->dist = DotProduct (offset, offset);
		}
	}

	qglDepthMask (1);		// back to writing

	// far to near
	qsort (r_transents, r_num_transents, sizeof (r_transent_t), R_TransEntCompare);
}


/*
============
R_PolyBlend

The full-screen tint; a bright orange-red tint (burning) draws the flickering fire overlay instead.
============
*/
void R_PolyBlend (void)
{
	if (!gl_polyblend->value)
		return;
	if (!v_blend[3])
		return;

	PROF_COUNT (PROFC_POLYBLEND, 1);

	if (fire_overlay_image && v_blend[0] > 0.8f && v_blend[1] > 0.5f && v_blend[1] < v_blend[0] && v_blend[2] < 0.2f)
	{
		float	offset_s, offset_t;

		qglDisable (GL_ALPHA_TEST);
		qglEnable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE);
		GL_TexEnv (GL_MODULATE);
		qglDisable (GL_DEPTH_TEST);
		GL_Bind (fire_overlay_image->texnum);

		qglLoadIdentity ();
		qglRotatef (-90, 1, 0, 0);	    // put Z going up
		qglRotatef (90, 0, 0, 1);	    // put Z going up

		qglColor4f (1, 1, 1, v_blend[3] * 5);

		// a 0.8 x 0.8 window of the texture, moved at random every frame
		offset_s = frand () * (1 - 0.8f);
		offset_t = frand () * (1 - 0.8f);

		qglBegin (GL_QUADS);
		qglTexCoord2f (offset_s + 0.8f, offset_t + 0.8f);
		qglVertex3f (10, 50, 50);
		qglTexCoord2f (offset_s, offset_t + 0.8f);
		qglVertex3f (10, -50, 50);
		qglTexCoord2f (offset_s, offset_t);
		qglVertex3f (10, -50, -50);
		qglTexCoord2f (offset_s + 0.8f, offset_t);
		qglVertex3f (10, 50, -50);
		qglEnd ();

		qglDisable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		GL_TexEnv (GL_REPLACE);
		qglEnable (GL_TEXTURE_2D);

		qglColor4f (1, 1, 1, 1);
		return;
	}

	qglDisable (GL_ALPHA_TEST);
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglDisable (GL_DEPTH_TEST);
	qglDisable (GL_TEXTURE_2D);

	qglLoadIdentity ();

	qglRotatef (-90, 1, 0, 0);	    // put Z going up
	qglRotatef (90, 0, 0, 1);	    // put Z going up

	qglColor4fv (v_blend);

	qglBegin (GL_QUADS);
	qglVertex3f (10, 100, 100);
	qglVertex3f (10, -100, 100);
	qglVertex3f (10, -100, -100);
	qglVertex3f (10, 100, -100);
	qglEnd ();

	qglDisable (GL_BLEND);
	qglEnable (GL_TEXTURE_2D);

	qglColor4f (1, 1, 1, 1);
}


int SignbitsForPlane (cplane_t *out)
{
	int	bits, j;

	// for fast box on planeside test

	bits = 0;
	for (j=0 ; j<3 ; j++)
	{
		if (out->normal[j] < 0)
			bits |= 1<<j;
	}
	return bits;
}


void R_SetFrustum (void)
{
	int		i;

#if 0
	/*
	** this code is wrong, since it presume a 90 degree FOV both in the
	** horizontal and vertical plane
	*/
	// front side is visible
	VectorAdd (vpn, vright, frustum[0].normal);
	VectorSubtract (vpn, vright, frustum[1].normal);
	VectorAdd (vpn, vup, frustum[2].normal);
	VectorSubtract (vpn, vup, frustum[3].normal);

	// we theoretically don't need to normalize these vectors, but I do it
	// anyway so that debugging is a little easier
	VectorNormalize( frustum[0].normal );
	VectorNormalize( frustum[1].normal );
	VectorNormalize( frustum[2].normal );
	VectorNormalize( frustum[3].normal );
#else
	if (GL_VR_EyeActive ())
	{
		kp_vr_fov_t	vfov;
		float		normals[4][3];

		GL_VR_GetCurrentFov (&vfov);
		KP_VR_BuildAsymmetricFrustumNormals (vpn, vright, vup, &vfov, normals);
		for (i=0 ; i<4 ; i++)
			VectorCopy (normals[i], frustum[i].normal);
	}
	else
	{
		// rotate VPN right by FOV_X/2 degrees
		RotatePointAroundVector( frustum[0].normal, vup, vpn, -(90-r_newrefdef.fov_x / 2 ) );
		// rotate VPN left by FOV_X/2 degrees
		RotatePointAroundVector( frustum[1].normal, vup, vpn, 90-r_newrefdef.fov_x / 2 );
		// rotate VPN up by FOV_X/2 degrees
		RotatePointAroundVector( frustum[2].normal, vright, vpn, 90-r_newrefdef.fov_y / 2 );
		// rotate VPN down by FOV_X/2 degrees
		RotatePointAroundVector( frustum[3].normal, vright, vpn, -( 90 - r_newrefdef.fov_y / 2 ) );
	}
#endif

	for (i=0 ; i<4 ; i++)
	{
		frustum[i].type = PLANE_ANYZ;
		frustum[i].dist = DotProduct (r_origin, frustum[i].normal);
		frustum[i].signbits = SignbitsForPlane (&frustum[i]);
	}
}

//=======================================================================

/*
===============
R_SetupFrame
===============
*/
void R_SetupFrame (void)
{
	int index;
	mleaf_t	*leaf;

	r_framecount++;

// build the transformation matrix for the given view angles
	VectorCopy (r_newrefdef.vieworg, r_origin);

	AngleVectors (r_newrefdef.viewangles, vpn, vright, vup);

// current viewcluster
	if ( !( r_newrefdef.rdflags & ( RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA ) ) )
	{
		r_oldviewcluster = r_viewcluster;
		r_oldviewcluster2 = r_viewcluster2;
		leaf = Mod_PointInLeaf (r_origin, r_worldmodel);
		r_viewcluster = r_viewcluster2 = leaf->cluster;

		// check above and below so crossing solid water doesn't draw wrong
		if (!leaf->contents)
		{	// look down a bit
			vec3_t	probe;

			VectorCopy (r_origin, probe);
			probe[2] -= 16;
			leaf = Mod_PointInLeaf (probe, r_worldmodel);
			if ( !(leaf->contents & CONTENTS_SOLID) &&
				(leaf->cluster != r_viewcluster2) )
				r_viewcluster2 = leaf->cluster;
		}
		else
		{	// look up a bit
			vec3_t	probe;

			VectorCopy (r_origin, probe);
			probe[2] += 16;
			leaf = Mod_PointInLeaf (probe, r_worldmodel);
			if ( !(leaf->contents & CONTENTS_SOLID) &&
				(leaf->cluster != r_viewcluster2) )
				r_viewcluster2 = leaf->cluster;
		}
	}

	for (index=0 ; index<4 ; index++)
		v_blend[index] = r_newrefdef.blend[index];

	c_brush_polys = 0;
	c_alias_polys = 0;

	// the inventory view is drawn over the 2D screen: only the depth of its rectangle is cleared
	if ( r_newrefdef.rdflags & RDF_NOWORLDMODELALPHA )
	{
		int sx = r_newrefdef.x, sy = (int)vid.height - r_newrefdef.height - r_newrefdef.y;
		int sw = r_newrefdef.width, sh = r_newrefdef.height;
		if (GL_VR_UIActive () && vid.width > 0 && vid.height > 0)
		{
			int uw, uh;
			GL_VR_GetUISize (&uw, &uh);
			sx = (int)((double)sx * uw / vid.width);
			sw = (int)((double)sw * uw / vid.width + 0.5);
			sy = (int)((double)sy * uh / vid.height);
			sh = (int)((double)sh * uh / vid.height + 0.5);
		}
		qglEnable( GL_SCISSOR_TEST );
		qglScissor( sx, sy, sw, sh );
		qglClear( GL_DEPTH_BUFFER_BIT );
		qglDisable( GL_SCISSOR_TEST );
		return;
	}

	// clear out the portion of the screen that the NOWORLDMODEL defines
	if ( r_newrefdef.rdflags & RDF_NOWORLDMODEL )
	{
		int sx = r_newrefdef.x, sy = (int)vid.height - r_newrefdef.height - r_newrefdef.y;
		int sw = r_newrefdef.width, sh = r_newrefdef.height;
		if (GL_VR_UIActive () && vid.width > 0 && vid.height > 0)
		{
			int uw, uh;
			GL_VR_GetUISize (&uw, &uh);
			sx = (int)((double)sx * uw / vid.width);
			sw = (int)((double)sw * uw / vid.width + 0.5);
			sy = (int)((double)sy * uh / vid.height);
			sh = (int)((double)sh * uh / vid.height + 0.5);
		}
		qglEnable( GL_SCISSOR_TEST );
		R_SetClearColor( 0.3f, 0.3f, 0.3f, 1.0f );
		qglScissor( sx, sy, sw, sh );
		qglClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
		R_SetClearColor( 1.0f, 0.0f, 0.5f, 0.5f );
		qglDisable( GL_SCISSOR_TEST );
	}
}


// the frustum of MYgluPerspective with the stereo shift given in near-plane units
static void R_PerspectiveShift( GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar, GLdouble shift )
{
   GLdouble xmin, xmax, ymin, ymax;

   ymax = zNear * tan( fovy * M_PI / 360.0 );
   ymin = -ymax;

   xmin = ymin * aspect;
   xmax = ymax * aspect;

   xmin += shift;
   xmax += shift;

   // the frustum matrix built on the CPU and loaded, so GL and the CPU copy (gl_glstate.c) hold the same
   // floats; glFrustum gave a matrix that differed in the last bits between runs of one build
   {
      double	f[16];
      float		m[16];

      GLS_FrustumMatrix (f, xmin, xmax, ymin, ymax, zNear, zFar);
      memcpy (m, GLS_Matrix (GL_PROJECTION), sizeof (m));
      GLS_Mul (m, f);
      qglLoadMatrixf (m);
   }
}

void MYgluPerspective( GLdouble fovy, GLdouble aspect,
		     GLdouble zNear, GLdouble zFar )
{
	R_PerspectiveShift (fovy, aspect, zNear, zFar, -( 2 * gl_state.camera_separation ) / zNear);
}

/*
=============
R_GunNear / R_GunPerspective

The view weapon's projection: the field of view it had (gun_fov_y when the client gives one, else fov_y), far 4096, the near plane given
(r_gunnear for the weapon's own draws, 4 for the muzzle flash). The stereo shift is scaled so that the picture moves between the eyes as
the view's does: -(2 sep) / R_ZNEAR near-plane units at near R_ZNEAR is -(2 sep) n / R_ZNEAR^2 at near n. Multiplies the current (projection)
matrix, as MYgluPerspective does.
=============
*/
cvar_t	*r_gunnear;

float R_GunNear (void)
{
	static float	good = 1.0f;
	char			*end;
	double			v;

	if (r_gunnear->modified)
	{
		r_gunnear->modified = false;
		v = strtod (r_gunnear->string, &end);
		if (end == r_gunnear->string || *end || !(v >= 0.1 && v <= 4.0))
		{
			char	buf[32];

			ri.Con_Printf (PRINT_ALL, "r_gunnear \"%s\" rejected: a number of units from 0.1 to 4 (1999: 4); keeping %g\n", r_gunnear->string, good);
			Com_sprintf (buf, sizeof (buf), "%g", good);
			ri.Cvar_Set ("r_gunnear", buf);
			r_gunnear->modified = false;
		}
		else
			good = (float)v;
	}
	return good;
}

void R_GunPerspective (float zNear)
{
	if (GL_VR_EyeActive ())
	{
		kp_vr_fov_t	vfov;
		double		xmin, xmax, ymin, ymax;
		double		f[16];
		float		m[16];

		GL_VR_GetCurrentFov (&vfov);
		KP_VR_FovToFrustumBounds (&vfov, zNear, &xmin, &xmax, &ymin, &ymax);
		GLS_FrustumMatrix (f, xmin, xmax, ymin, ymax, zNear, R_GetZFar ());
		memcpy (m, GLS_Matrix (GL_PROJECTION), sizeof (m));
		GLS_Mul (m, f);
		qglLoadMatrixf (m);
		return;
	}

	{
		float	fovy = ( r_newrefdef.gun_fov_y > 0 && r_newrefdef.gun_fov_y != r_newrefdef.fov_y ) ? r_newrefdef.gun_fov_y : r_newrefdef.fov_y;

		R_PerspectiveShift (fovy, ( float ) r_newrefdef.width / r_newrefdef.height, zNear, R_GetZFar (),
			-( 2 * gl_state.camera_separation ) / R_ZNEAR * ( zNear / R_ZNEAR ));
	}
}


/*
=============
R_SetupGL
=============
*/
void R_SetupGL (void)
{
	float	screenaspect;
//	float	yfov;

	//
	// set up viewport & projection matrix
	//
	PROF_BEGIN (PROF_SETUP_VPPROJ);
	if (GL_VR_EyeActive ())
	{
		int			ew, eh;
		kp_vr_fov_t	vfov;
		double		xmin, xmax, ymin, ymax;
		double		f[16];
		float		m[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };

		GL_VR_GetEyeSize (&ew, &eh);
		qglViewport (0, 0, ew, eh);
		qglMatrixMode (GL_PROJECTION);
		qglLoadIdentity ();
		GL_VR_GetCurrentFov (&vfov);
		KP_VR_FovToFrustumBounds (&vfov, R_ZNEAR, &xmin, &xmax, &ymin, &ymax);
		GLS_FrustumMatrix (f, xmin, xmax, ymin, ymax, R_ZNEAR, R_GetZFar ());
		GLS_Mul (m, f);
		qglLoadMatrixf (m);
	}
	else
	{
		int vx = r_newrefdef.x, vy = vid.height - r_newrefdef.height - r_newrefdef.y;
		int vw = r_newrefdef.width, vh = r_newrefdef.height;
		if (GL_VR_UIActive () && vid.width > 0 && vid.height > 0)
		{
			int uw, uh;
			GL_VR_GetUISize (&uw, &uh);
			vx = (int)((double)vx * uw / vid.width);
			vw = (int)((double)vw * uw / vid.width + 0.5);
			vy = (int)((double)vy * uh / vid.height);
			vh = (int)((double)vh * uh / vid.height + 0.5);
		}
		qglViewport (vx, vy, vw, vh);

		screenaspect = (float)r_newrefdef.width/r_newrefdef.height;
		qglMatrixMode(GL_PROJECTION);
		qglLoadIdentity ();
		MYgluPerspective (r_newrefdef.fov_y,  screenaspect,  R_ZNEAR,  R_GetZFar ());
	}

	qglCullFace(GL_FRONT);
	PROF_END (PROF_SETUP_VPPROJ);

	PROF_BEGIN (PROF_SETUP_MVBUILD);
	qglMatrixMode(GL_MODELVIEW);
	// the view matrix built on the CPU in the order of the 1999 calls (identity, rotate -90 x, rotate 90 z,
	// roll, pitch, yaw, translate) and loaded; it is r_world_matrix, which used to be read back with glGetFloatv (a driver stall)
	{
		float	m[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };

		GLS_Rotate (m, -90, 1, 0, 0);	    // put Z going up
		GLS_Rotate (m, 90, 0, 0, 1);	    // put Z going up
		GLS_Rotate (m, -r_newrefdef.viewangles[2], 1, 0, 0);
		GLS_Rotate (m, -r_newrefdef.viewangles[0], 0, 1, 0);
		GLS_Rotate (m, -r_newrefdef.viewangles[1], 0, 0, 1);
		GLS_Translate (m, -r_newrefdef.vieworg[0], -r_newrefdef.vieworg[1], -r_newrefdef.vieworg[2]);
		qglLoadMatrixf (m);
		memcpy (r_world_matrix, m, sizeof (r_world_matrix));
	}

//	if ( gl_state.camera_separation != 0 && gl_state.stereo_enabled )
//		qglTranslatef ( gl_state.camera_separation, 0, 0 );

	PROF_END (PROF_SETUP_MVBUILD);


	//
	// set drawing parms
	//
	PROF_BEGIN (PROF_SETUP_GLSTATE);
	if (gl_cull->value)
		qglEnable(GL_CULL_FACE);
	else
		qglDisable(GL_CULL_FACE);

	qglDisable(GL_BLEND);
	qglDisable(GL_ALPHA_TEST);
	qglEnable(GL_DEPTH_TEST);
	PROF_END (PROF_SETUP_GLSTATE);
}

/*
=============
R_Clear
=============
*/
static void R_Clear (void)
{
	// the stencil buffer (the model shadows' once-per-pixel test) is cleared with every frame; without one the bit does nothing
	if (gl_ztrick->value)
	{
		static int trickframe;

		qglClear (gl_clear->value ? (GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) : GL_STENCIL_BUFFER_BIT);

		trickframe++;
		if (trickframe & 1)
		{
			gldepthmin = 0;
			gldepthmax = 0.49999;
			qglDepthFunc (GL_LEQUAL);
		}
		else
		{
			gldepthmin = 1;
			gldepthmax = 0.5;
			qglDepthFunc (GL_GEQUAL);
		}
	}
	else
	{
		if (gl_clear->value)
			qglClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
		else
			qglClear (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
		gldepthmin = 0;
		gldepthmax = 1;
		qglDepthFunc (GL_LEQUAL);
	}

	qglDepthRange (gldepthmin, gldepthmax);

}

void R_Flash( void )
{
	R_PolyBlend ();
}

/*
================
R_RenderView

r_newrefdef must be set before the first call
================
*/
void R_RenderView (refdef_t *refdef)
{
	static float	last_time;
	static double	last_clock;
	float			elapsed;
	int				copy_size;

	if (r_norefresh->value)
		return;

	// the renderer's clock: the game time (timedemo runs faster than real time) or the wall clock. The wall clock is the
	// performance counter: a millisecond clock stands still for whole frames above 1000 frames per second, and the effects
	// take a frame without time for a pause
	if (GL_VR_EyeIndex () <= 0)
	{
		if (r_sfx_gametime->value)
		{
			reftime = refdef->time;
			refclock = reftime;
			refclock_game = 1;
			elapsed = reftime - last_time;
		}
		else
		{
			refclock = Sys_Seconds ();
			reftime = (float)refclock;
			refclock_game = 0;
			elapsed = (float)(refclock - last_clock);
		}
		if (fabs (elapsed) < 2.0)
		{
			if (elapsed != 0)
				framerate = 1.0f / elapsed;
			else if (refclock_game)
				framerate = 1000000.0f;		// the game time stands still: faster than any rate tested for
			// else the rate of the frame before stays
		}
		else
			framerate = 99.0f;
		last_time = reftime;
		last_clock = refclock;
	}

	// the host's refdef may be shorter than ours: the fields it does not have are zero
	copy_size = ri.refdef_size;
	if (copy_size < REFDEF_SIZE_RETAIL)
		copy_size = REFDEF_SIZE_RETAIL;
	if ((size_t)copy_size >= sizeof (r_newrefdef))
		r_newrefdef = *refdef;
	else
	{
		memcpy (&r_newrefdef, refdef, copy_size);
		memset ((byte *)&r_newrefdef + copy_size, 0, sizeof (r_newrefdef) - copy_size);
	}

	if (r_newrefdef.num_dlights > MAX_DLIGHTS)
		r_newrefdef.num_dlights = MAX_DLIGHTS;

	// a host without light styles gets every style at full
	if (!r_newrefdef.lightstyles)
		r_newrefdef.lightstyles = GL_NeutralStyles ();

	if (!r_worldmodel && !( r_newrefdef.rdflags & ( RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA ) ) )
		ri.Sys_Error (ERR_DROP, "R_RenderView: NULL worldmodel");

	if (r_speeds->value)
	{
		c_brush_polys = 0;
		c_alias_polys = 0;
	}

	currententity = NULL;

	PROF_BEGIN (PROF_PUSHDLIGHTS);
	R_PushDlights ();
	if (GL_VR_EyeIndex () <= 0)
		LP_ApplyFrame ();
	PROF_END (PROF_PUSHDLIGHTS);

	if (GL_VR_EyeIndex () <= 0)
		FL_RenderShadowMaps ();

	POST_Begin ();

	PROF_BEGIN (PROF_SETUP);
	PROF_BEGIN (PROF_SETUP_FRAME);
	R_SetupFrame ();
	PROF_END (PROF_SETUP_FRAME);

	PROF_BEGIN (PROF_SETUP_GL);
	R_SetFrustum ();
	R_SetupGL ();
	PROF_END (PROF_SETUP_GL);

	PROF_BEGIN (PROF_SETUP_MARK);
	R_MarkLeaves ();	// done here so we know if we're in water
	PROF_END (PROF_SETUP_MARK);

	PROF_BEGIN (PROF_SETUP_FOG);
	R_SetupFog ();
	PROF_END (PROF_SETUP_FOG);
	PROF_END (PROF_SETUP);

	PROF_BEGIN (PROF_WORLD);
	R_DrawWorld ();
	PROF_END (PROF_WORLD);

	PROF_BEGIN (PROF_REFLECTIONS);
	REFL_DrawWindows ();
	PROF_END (PROF_REFLECTIONS);

	PROF_BEGIN (PROF_ENTITIES);
	R_DrawEntitiesOnList ();
	PROF_END (PROF_ENTITIES);

	PROF_BEGIN (PROF_DLIGHTS);
	R_RenderDlights ();
	PROF_END (PROF_DLIGHTS);

	PROF_BEGIN (PROF_ALPHA);
	R_DrawAlphaSurfaces ();
	PROF_END (PROF_ALPHA);

	if (!(r_newrefdef.rdflags & RDF_NOWORLDMODELALPHA))
	{
		PROF_BEGIN (PROF_SFXSPRITES);
		SPR_DrawAll ();
		PROF_END (PROF_SFXSPRITES);

		PROF_BEGIN (PROF_ALPHA);
		R_DrawBeams ();
		PROF_END (PROF_ALPHA);

		PROF_BEGIN (PROF_PARTICLES);
		R_DrawParticles ();
		DRIP_Draw ();
		WHL_Draw ();
		FL_DrawVolumetricCones ();
		PROF_END (PROF_PARTICLES);

		PROF_BEGIN (PROF_MUZZLE);
		R_DrawViewFlash ();
		PROF_END (PROF_MUZZLE);
	}

	if (GL_VR_EyeActive ())
	{
		GL_VR_DrawControllerVisuals ();
		GL_VR_DrawWorldCrosshair ();
	}

	PROF_BEGIN (PROF_FLASH);
	R_Flash ();
	PROF_END (PROF_FLASH);

	POST_End ();

	if (r_speeds->value && r_detail_alpha->value > 0)
	{
		// the fps is an average over 15 frames, refreshed every 16th
		static float	fps_sum, fps_avg;
		static int		fps_count;
		static char		last[128];		// the line printed last: the same line is not printed again
		char			line[128];

		if (fps_count == 15)
		{
			fps_avg = fps_sum / 15;
			fps_sum = 0;
			fps_count = 0;
		}
		else
		{
			fps_sum += framerate;
			fps_count++;
		}

		Com_sprintf (line, sizeof(line), "%4i wpoly %4i epoly %i tex %i lmaps %i sprt %i fps\n",
			c_brush_polys,
			c_alias_polys,
			c_visible_textures,
			c_visible_lightmaps,
			SPR_Count (),
			(int)fps_avg);
		if (strcmp (line, last))
		{
			ri.Con_Printf (PRINT_ALL, "%s", line);
			strcpy (last, line);
		}
	}
}


void R_ClearDepth (void)
{
	qglClear (GL_DEPTH_BUFFER_BIT);
}


float	r_2dscale = 1;

/*
** R_Set2DScale: the 2D ortho projection covers vid.width/s x vid.height/s units, so everything drawn afterwards
** is s times bigger (the engine's HUD scale). R_SetGL2D / R_BeginFrame set it back to 1.
*/
void R_Set2DScale (float s)
{
	if ( s < 1 )
		s = 1;
	r_2dscale = s;
	qglMatrixMode(GL_PROJECTION);
	qglLoadIdentity ();
	qglOrtho  (0, vid.width / s, vid.height / s, 0, -99999, 99999);
	qglMatrixMode(GL_MODELVIEW);
	qglLoadIdentity ();
}

void	R_SetGL2D (void)
{
	int	vp_w = vid.width;
	int	vp_h = vid.height;

	if (GL_VR_UIActive ())
		GL_VR_GetUISize (&vp_w, &vp_h);

	r_2dscale = 1;
	// set 2D virtual screen size
	qglViewport (0, 0, vp_w, vp_h);
	qglMatrixMode(GL_PROJECTION);
    qglLoadIdentity ();
	qglOrtho  (0, vid.width, vid.height, 0, -99999, 99999);
	qglMatrixMode(GL_MODELVIEW);
    qglLoadIdentity ();

	if (glcaps.entry_points)
		GLV_Reset ();
	GL_EnableMultitexture (false);
	if (qglSelectTextureSGIS)
	{
		int u, max_u = glcaps.max_texture_units > 0 ? glcaps.max_texture_units : 2;
		if (max_u > 4)
			max_u = 4;
		for (u = 1; u < max_u; u++)
		{
			qglSelectTextureSGIS (GL_TEXTURE0_SGIS + u);
			qglDisable (GL_TEXTURE_2D);
			qglBindTexture (GL_TEXTURE_2D, 0);
		}
		qglSelectTextureSGIS (GL_TEXTURE0_SGIS);
	}
	gl_state.currenttmu = 0;
	qglEnable (GL_TEXTURE_2D);
	qglDisable (GL_TEXTURE_GEN_S);
	qglDisable (GL_TEXTURE_GEN_T);
	qglDisable (GL_FOG);
	qglDisable (GL_LIGHTING);
	qglDisable (GL_SCISSOR_TEST);
	qglDisable (GL_DEPTH_TEST);
	qglDisable (GL_CULL_FACE);
	qglDisable (GL_BLEND);
	qglDisable (GL_ALPHA_TEST);
	qglColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglShadeModel (GL_FLAT);
	GL_ResetTexEnv ();
	GL_TexEnv (GL_MODULATE);
	qglColor4f (1,1,1,1);
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
}

void R_OnContextRestore (void)
{
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
	gl_state.currenttmu = 0;
	GL_ResetTexEnv ();
	if (glcaps.entry_points)
	{
		GLV_Invalidate ();
		GLV_Reset ();
	}
	if (qglSelectTextureSGIS)
		qglSelectTextureSGIS (GL_TEXTURE0_SGIS);
	scrap_dirty = true;
	FL_OnContextRestore ();
	if (gl_swapinterval)
	{
		gl_swapinterval->modified = true;
		GL_UpdateSwapInterval ();
	}
}



/*

*/
void R_SetLightLevel (void)
{
	vec3_t		shadelight;
	entity_t	*saved_entity = currententity;
	model_t		*saved_model;

	if (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		return;

	// save off light value for server to look at (BIG HACK!)

	// the light at the view is the map's, whatever model was drawn last, without the dynamic lights
	currententity = NULL;
	saved_model = currentmodel;
	currentmodel = NULL;
	r_lp_dlights = 0;
	R_LightPoint (r_newrefdef.vieworg, shadelight);
	r_lp_dlights = 1;
	currentmodel = saved_model;
	currententity = saved_entity;

	// pick the greatest component, which should be the same
	// as the mono value returned by software
	if (shadelight[0] > shadelight[1])
	{
		if (shadelight[0] > shadelight[2])
			r_lightlevel->value = 150*shadelight[0];
		else
			r_lightlevel->value = 150*shadelight[2];
	}
	else
	{
		if (shadelight[1] > shadelight[2])
			r_lightlevel->value = 150*shadelight[1];
		else
			r_lightlevel->value = 150*shadelight[2];
	}
}


void R_RenderFrame (refdef_t *refdef)
{
	R_RenderView( refdef );
	PROF_BEGIN (PROF_LIGHTLEVEL_2D);
	if (GL_VR_EyeIndex () <= 0)
		R_SetLightLevel ();
	if (!GL_VR_EyeActive ())
		R_SetGL2D ();
	currententity = NULL;
	PROF_END (PROF_LIGHTLEVEL_2D);
}


cvar_t	*r_worldshader;		// 1: the world lighting shader (gl_rworld.c)
cvar_t	*r_finelightmaps;	// 1: a map's fine lightmaps (DECOUPLED_LM, gl_model.c)
cvar_t	*r_worldfast;		// 1: chunked static world renderer (gl_rchunk.c)
cvar_t	*r_worldtexarray;	// 1: pack world textures & lightmaps into 2D texture arrays
cvar_t	*r_sil_opt;			// 1: scissored zero-trig team outline pass + idle FBO release (diagnostic)
cvar_t	*r_watervbo;		// 1: static VBO + GPU warp shader / batched water rendering (diagnostic)
cvar_t	*r_fl_opt;			// 1: unit-cone VBO, dynamic 1-light full atlas, HW PCF, BSP PVS culling (diagnostic)

// every cvar R_Register creates, in the order they are created
static const struct
{
	cvar_t		**var;
	const char	*name;
	const char	*value;
	int			flags;
} r_cvars[] =
{
	// Kingpin: sprite clock, debugging, detail texture, lighting
	{ &r_sfx_gametime,				"r_sfx_gametime",			"0",		0 },
	{ &r_showbbox,					"r_showbbox",				"0",		0 },
	{ &r_detail_alpha,				"r_detail_alpha",			"0.2",		0 },
	{ &r_detail_scale,				"r_detail_scale",			"8.0",		0 },
	{ &r_detail_dist,				"r_detail_dist",			"256",		0 },
	{ &r_directional_lighting,		"r_directional_lighting",	"2",		CVAR_ARCHIVE },
	{ &r_gunflashlight,				"r_gunflashlight",			"1",		CVAR_ARCHIVE },
	{ &r_lightkeephue,				"r_lightkeephue",			"1",		CVAR_ARCHIVE },
	{ &r_glowpulse,					"r_glowpulse",				"1",		CVAR_ARCHIVE },
	{ &r_alphalightmaps,			"r_alphalightmaps",			"1",		CVAR_ARCHIVE },
	{ &r_picblend,					"r_picblend",				"1",		CVAR_ARCHIVE },

	// view and world
	{ &r_lefthand,					"hand",						"0",		CVAR_USERINFO | CVAR_ARCHIVE },
	{ &r_norefresh,					"r_norefresh",				"0",		0 },
	{ &r_fullbright,				"r_fullbright",				"0",		0 },
	{ &r_drawentities,				"r_drawentities",			"1",		0 },
	{ &r_drawworld,					"r_drawworld",				"1",		0 },
	{ &r_novis,						"r_novis",					"0",		0 },
	{ &r_nocull,					"r_nocull",					"0",		0 },
	{ &r_lerpmodels,				"r_lerpmodels",				"1",		0 },
	{ &r_speeds,					"r_speeds",					"0",		0 },
	{ &r_lightlevel,				"r_lightlevel",				"0",		0 },

	{ &gl_nosubimage,				"gl_nosubimage",			"0",		0 },
	{ &gl_allow_software,			"gl_allow_software",		"0",		0 },

	// point-sprite particles
	{ &gl_particle_min_size,		"gl_particle_min_size",		"2",		0 },
	{ &gl_particle_max_size,		"gl_particle_max_size",		"40",		0 },
	{ &gl_particle_size,			"gl_particle_size",			"40",		0 },
	{ &gl_particle_att_a,			"gl_particle_att_a",		"0.01",		0 },
	{ &gl_particle_att_b,			"gl_particle_att_b",		"0.0",		0 },
	{ &gl_particle_att_c,			"gl_particle_att_c",		"0.01",		0 },

	// drawing
	{ &gl_modulate,					"gl_modulate",				"1",		0 },
	{ &gl_log,						"gl_log",					"0",		0 },
	{ &gl_bitdepth,					"gl_bitdepth",				"0",		0 },
	{ &gl_mode,						"gl_mode",					"3",		0 },
	{ &gl_lightmap,					"gl_lightmap",				"0",		0 },
	{ &gl_shadows,					"gl_shadows",				"2",		CVAR_ARCHIVE },
	{ &gl_shadowstyle,				"gl_shadowstyle",			"1",		CVAR_ARCHIVE },
	{ &gl_dynamic,					"gl_dynamic",				"1",		CVAR_ARCHIVE },
	{ &gl_generatemipmap,			"gl_generatemipmap",		"1",		CVAR_ARCHIVE },
	{ &gl_nobind,					"gl_nobind",				"0",		0 },
	{ &gl_round_down,				"gl_round_down",			"0",		0 },
	{ &gl_picmip,					"gl_picmip",				"0",		0 },
	{ &gl_skymip,					"gl_skymip",				"0",		0 },
	{ &gl_showtris,					"gl_showtris",				"0",		0 },
	{ &gl_ztrick,					"gl_ztrick",				"0",		0 },
	{ &r_gunnear,					"r_gunnear",				"4",		CVAR_ARCHIVE },	// the view weapon's near plane (4: as in 1999)
	{ &gl_finish,					"gl_finish",				"0",		0 },
	{ &gl_clear,					"gl_clear",					"0",		0 },
	{ &gl_cull,						"gl_cull",					"1",		0 },
	{ &gl_polyblend,				"gl_polyblend",				"1",		0 },
	{ &gl_flashblend,				"gl_flashblend",			"0",		0 },
	{ &gl_playermip,				"gl_playermip",				"0",		0 },
	{ &gl_monolightmap,				"gl_monolightmap",			"0",		0 },
	{ &gl_driver,					"gl_driver",				"opengl32",	CVAR_ARCHIVE },
	{ &gl_texturemode,				"gl_texturemode",			"GL_LINEAR_MIPMAP_NEAREST",	0 },
	{ &gl_lockpvs,					"gl_lockpvs",				"0",		0 },

	{ &gl_vertex_arrays,			"gl_vertex_arrays",			"0",		0 },

	// OpenGL extensions
	{ &gl_ext_swapinterval,			"gl_ext_swapinterval",		"1",		0 },
	{ &gl_ext_palettedtexture,		"gl_ext_palettedtexture",	"0",		0 },
	{ &gl_ext_multitexture,			"gl_ext_multitexture",		"1",		0 },
	{ &gl_ext_pointparameters,		"gl_ext_pointparameters",	"1",		0 },
	{ &gl_ext_compiled_vertex_array,	"gl_ext_compiled_vertex_array",	"1",	0 },

	// buffers and filtering
	{ &gl_drawbuffer,				"gl_drawbuffer",			"GL_BACK",	0 },
	{ &gl_swapinterval,				"gl_swapinterval",			"0",		CVAR_ARCHIVE },
	{ &gl_anisotropy,				"gl_anisotropy",			"16",		CVAR_ARCHIVE },
	{ &gl_multisample,				"gl_multisample",			"0",		CVAR_ARCHIVE },

	{ &gl_saturatelighting,			"gl_saturatelighting",		"0",		0 },
	{ &gl_3dlabs_broken,			"gl_3dlabs_broken",			"1",		0 },


	// Kingpin: fog, surfaces, sprites, models and images
	{ &gl_fog,						"gl_fog",					"1",		CVAR_ARCHIVE },
	{ &gl_reflections,				"gl_reflections",			"1",		0 },
	{ &gl_specular,					"gl_specular",				"1",		0 },
	{ &gl_test_specular,			"gl_test_specular",			"0",		0 },
	{ &r_sfx_pause,					"r_sfx_pause",				"0",		0 },
	{ &r_gltf,						"r_gltf",					"1",		CVAR_ARCHIVE },				// replacement .glb models, when a model is loaded
	{ &r_dewobble,					"r_dewobble",				"1",		CVAR_ARCHIVE },	// MD2 / MDX positions smoothed in time, when a model is loaded (gl_rmhd.c)
	{ &r_md3,						"r_md3",					"1",		CVAR_ARCHIVE },				// replacement .md3 models, when a model is loaded
	{ &r_finelightmaps,				"r_finelightmaps",			"1",		CVAR_ARCHIVE },		// a map's fine lightmaps (DECOUPLED_LM); 0: its 16-unit lightmaps, when a map is loaded
	{ &r_pbr,						"r_pbr",					"1",		CVAR_ARCHIVE },
	{ &r_worldshader,				"r_worldshader",			"0",		CVAR_ARCHIVE },	// 1: world lighting per pixel in a shader	// PBR materials, when a model is loaded
	{ &r_worldfast,					"r_worldfast",				"1",		CVAR_ARCHIVE },	// 1: chunked static world renderer (gl_rchunk.c)
	{ &r_worldtexarray,				"r_worldtexarray",			"1",		CVAR_ARCHIVE },	// 1: diffuse + lightmap 2D texture arrays
	{ &r_world_normals,				"r_world_normals",			"1",		CVAR_ARCHIVE },	// 1: BSP .tga.props normal maps & water ripples
	{ &r_sil_opt,					"r_sil_opt",				"1",		0 },			// diagnostic A/B: team outline pass optimization
	{ &r_watervbo,					"r_watervbo",				"1",		0 },			// diagnostic A/B: static VBO water rendering
	{ &r_fl_opt,					"r_fl_opt",					"1",		0 },			// diagnostic A/B: flashlight VBO/atlas/PCF/PVS optimizations
	{ &r_debug_lighting,			"r_debug_lighting",			"0",		0 },
	{ &r_painskins,					"r_painskins",				"1",		CVAR_ARCHIVE },
	{ &r_painskins_fallback,		"r_painskins_fallback",		"1",		CVAR_ARCHIVE },
	{ &r_entity_color,				"r_entity_color",			"1",		CVAR_ARCHIVE },
	{ &gl_maxtexsize,				"gl_maxtexsize",			"4096",		CVAR_ARCHIVE },
	{ &kp_extlimits_world,			"kp_extlimits_world",		"0",		CVAR_NOSET },
	{ &kp_zfar,						"kp_zfar",					"57344",	CVAR_ARCHIVE },
	{ &r_hires,						"r_hires",					"1",		CVAR_ARCHIVE },	// the hires/ overlay (vid_restart)
	{ &r_async,						"r_async",					"1",		CVAR_ARCHIVE },	// images (but pictures) decode on a persistent thread, except while a map registers (gl_imgasync.c)
	{ &gl_pow2,						"gl_pow2",					"0",		CVAR_ARCHIVE },	// 0: images at their own size (GL 2.0); 1: every image rescaled to a power of two (vid_restart)

	// Kingpin: burn_pickcolor swatch
	{ &burn_enabled,				"burn_enabled",				"0",		0 },
	{ &burn_r,						"burn_r",					"1.0",		0 },
	{ &burn_g,						"burn_g",					"1.0",		0 },
	{ &burn_b,						"burn_b",					"1.0",		0 },

	// video mode
	{ &vid_fullscreen,				"vid_fullscreen",			"0",		CVAR_ARCHIVE },
	{ &vid_size,					"vid_size",					"",			CVAR_ARCHIVE },
	{ &vid_nativefs,				"vid_nativefs",				"0",		CVAR_ARCHIVE },
	{ &vid_gamma,					"vid_gamma",				"1.0",		CVAR_ARCHIVE },
	{ &vid_ref,						"vid_ref",					"gl",		CVAR_ARCHIVE },
};

void R_Register (void)
{
	int		index;

	// the profiler, effect, post-processing and clarity cvars come first
	Prof_Init ();
	FX_Init ();
	POST_Register ();
	FL_Register ();
	GL_ClarityRegister ();

	for (index = 0; index < (int)(sizeof (r_cvars) / sizeof (r_cvars[0])); index++)
		*r_cvars[index].var = ri.Cvar_Get ((char *)r_cvars[index].name, (char *)r_cvars[index].value, r_cvars[index].flags);
	/* Eagerly register lazy renderer archived cvars so first-run config import never drops them. */
	ri.Cvar_Get ("screenshot_quality", "95", CVAR_ARCHIVE);
	ri.Cvar_Get ("screenshot_name", "0", CVAR_ARCHIVE);
	ri.Cvar_Get ("screenshot_format", "", CVAR_ARCHIVE);
	ri.Cvar_Get ("r_overlay", "1", CVAR_ARCHIVE);
	ri.Cvar_Get ("r_overlay_relief", "1", CVAR_ARCHIVE);
	ri.Cvar_Get ("r_overlay_detail", "1", CVAR_ARCHIVE);
	rm_ext_limits = ( kp_extlimits_world && kp_extlimits_world->value != 0 ) ? 1 : 0;

	ri.Cmd_AddCommand( "burn_pickcolor", R_BurnPickColor_f );
	ri.Cmd_AddCommand( "imagelist", GL_ImageList_f );
	ri.Cmd_AddCommand( "screenshot", GL_ScreenShot_f );
	ri.Cmd_AddCommand( "gl_screenshot", GL_ScreenShot_f );
	ri.Cmd_AddCommand( "modellist", Mod_Modellist_f );
	ri.Cmd_AddCommand( "gl_strings", GL_Strings_f );
}

/*
==================
R_SetDisplayMode

glimp->SetMode, then the mode that took effect goes into r_logstats (gl_logstats.c). The engine's startup /
video.init event carries the first one; a later change of mode (the video menu) is its own wide event, with all the
video fields.
==================
*/
static rserr_t R_SetDisplayMode (int *pwidth, int *pheight, int mode, qboolean fullscreen)
{
	static int	sets;
	rserr_t		err;
	char		fields[1024];

	r_logstats.msaa = 0;
	err = glimp->SetMode (pwidth, pheight, mode, fullscreen);
	if (err == rserr_ok)
	{
		r_logstats.mode_w = *pwidth;
		r_logstats.mode_h = *pheight;
		r_logstats.fullscreen = fullscreen ? 1 : 0;
		if (sets++ && RLOG_ON (LA_VIDEO, LL_INFO))
		{
			R_LogFields (0, fields, sizeof(fields));
			RLOG (LA_VIDEO, LL_INFO, "video.mode", "vid_mode=%d %s", mode, fields);
		}
	}
	else
		RLOG (LA_VIDEO, LL_WARN, "video.mode.failed", "mode=%d fullscreen=%d err=%d", mode, fullscreen ? 1 : 0, (int)err);
	return err;
}

// both window paths: a windowed vid_nativefs window has a new client size w x h. The render size follows it (no new
// context) and vid_size remembers it
void R_WindowResized (int w, int h)
{
	char	buf[32];

	if (w < 320 || h < 240 || (w == vid.width && h == vid.height))
		return;

	vid.width = w;
	vid.height = h;
	ri.Vid_NewWindow (w, h);

	{
		cvar_t *cv_vr = ri.Cvar_Get ("vr_enable", "0", CVAR_ARCHIVE);
		cvar_t *cv_vr_fb = ri.Cvar_Get ("_vr_fallback", "0", 0);
		qboolean vr_mirror_want = (cv_vr && cv_vr->value != 0.0f && !(cv_vr_fb && cv_vr_fb->value != 0.0f));

		if (!GL_VR_IsActive () && !vr_mirror_want)
		{
			Com_sprintf (buf, sizeof(buf), "%dx%d", w, h);
			ri.Cvar_Set ("vid_size", buf);
			vid_size->modified = false;
		}
	}
}

/*
==================
R_SetMode
==================
*/
qboolean R_SetMode (void)
{
	rserr_t err;
	qboolean fullscreen;
	cvar_t *cv_vr = ri.Cvar_Get ("vr_enable", "0", CVAR_ARCHIVE);
	cvar_t *cv_vr_fb = ri.Cvar_Get ("_vr_fallback", "0", 0);
	qboolean vr_mirror_want = (cv_vr && cv_vr->value != 0.0f && !(cv_vr_fb && cv_vr_fb->value != 0.0f));
	qboolean vr_mode_changed = false;

	ri.Cvar_Get ("_vr_mode_applied", "0", 0);
	ri.Cvar_Set ("_vr_mode_applied", "0");

	fullscreen = vid_fullscreen->value;
	if (fullscreen && vr_mirror_want)
	{
		ri.Con_Printf (PRINT_ALL, "VR: forcing windowed desktop mirror (preserving vid_fullscreen for flat-screen)\n");
		fullscreen = false;
		vr_mode_changed = true;
	}

	vid_fullscreen->modified = false;
	gl_mode->modified = false;
	vid_size->modified = false;
	vid_nativefs->modified = false;
	gl_multisample->modified = false;

	if ( ( err = R_SetDisplayMode( &vid.width, &vid.height, gl_mode->value, fullscreen ) ) == rserr_ok )
	{
		if (vr_mode_changed)
			ri.Cvar_Set ("_vr_mode_applied", "1");
		gl_state.prev_mode = gl_mode->value;
	}
	else
	{
		if ( err == rserr_invalid_fullscreen )
		{
			ri.Cvar_SetValue( "vid_fullscreen", 0);
			vid_fullscreen->modified = false;
			ri.Con_Printf( PRINT_ALL, "ref_gl::R_SetMode() - fullscreen unavailable in this mode\n" );
			if ( ( err = R_SetDisplayMode( &vid.width, &vid.height, gl_mode->value, false ) ) == rserr_ok )
				return true;
		}
		else if ( err == rserr_invalid_mode )
		{
			ri.Cvar_SetValue( "gl_mode", gl_state.prev_mode );
			gl_mode->modified = false;
			ri.Con_Printf( PRINT_ALL, "ref_gl::R_SetMode() - invalid mode\n" );
		}

		// try setting it back to something safe
		if ( ( err = R_SetDisplayMode( &vid.width, &vid.height, gl_state.prev_mode, false ) ) != rserr_ok )
		{
			ri.Con_Printf( PRINT_ALL, "ref_gl::R_SetMode() - could not revert to safe mode\n" );
			return false;
		}
	}
	return true;
}

/*
===============
R_Init
===============
*/
qboolean R_Init (void *hinstance, void *hWnd)
{
	static int	r_turbsin_scaled;
	int			gl_error;
	int			index;

	if (!r_turbsin_scaled)
	{
		for ( index = 0; index < 256; index++ )
		{
			r_turbsin[index] *= 0.5;
		}
		r_turbsin_scaled = 1;
	}

	// the problem reports first, so a failure further on is recorded
	CR_Start ();
	ri.Con_Printf (PRINT_ALL, "ref_gl: %s\n", CR_BuildString ());

	Draw_GetPalette ();

	R_Register();

	// initialize our QGL dynamic bindings
	if ( !QGL_Init( gl_driver->string ) )
	{
		QGL_Shutdown();
		ri.Con_Printf (PRINT_ALL, "ref_gl::R_Init() - could not load \"%s\"\n", gl_driver->string );
		return -1;
	}

	// the GL state tracker (wraps the matrix, blend and fog entry points)
	GLS_Install ();
	GLS_Reset ();

	// initialize OS-specific parts of OpenGL
	if ( !glimp->Init( hinstance, hWnd ) )
	{
		QGL_Shutdown();
		return -1;
	}

	// set our "safe" modes
	gl_state.prev_mode = 3;

	// create the window and set up the context
	if ( !R_SetMode () )
	{
		QGL_Shutdown();
		ri.Con_Printf (PRINT_ALL, "ref_gl::R_Init() - could not R_SetMode()\n" );
		return -1;
	}

	ri.Vid_MenuInit();

	/*
	** get our various GL strings
	*/
	gl_config.vendor_string = (const char *)qglGetString (GL_VENDOR);
	ri.Con_Printf (PRINT_DEVELOPER, "GL_VENDOR: %s\n", gl_config.vendor_string );
	gl_config.renderer_string = (const char *)qglGetString (GL_RENDERER);
	ri.Con_Printf (PRINT_DEVELOPER, "GL_RENDERER: %s\n", gl_config.renderer_string );
	gl_config.version_string = (const char *)qglGetString (GL_VERSION);
	ri.Con_Printf (PRINT_DEVELOPER, "GL_VERSION: %s\n", gl_config.version_string );
	CR_SetGLStrings (gl_config.vendor_string, gl_config.renderer_string, gl_config.version_string);
	gl_config.extensions_string = (const char *)qglGetString (GL_EXTENSIONS);
	RLOGF (LA_VIDEO, LL_DEBUG, "GL_EXTENSIONS: %s\n", gl_config.extensions_string ? gl_config.extensions_string : "");

	/*
	** grab extensions: each entry point is fetched only inside its extension test (QGL_Init cleared them)
	*/
#ifdef _WIN32
	*( void ** ) &qwglSwapIntervalEXT = QGL_GetProcAddress( "wglSwapIntervalEXT" );
	if ( qwglSwapIntervalEXT )
	{
		ri.Con_Printf( PRINT_ALL, "...enabling WGL_EXT_swap_control\n" );
		if ( qwglSwapIntervalEXT )
		{
			gl_swapinterval->modified = true;
			GL_UpdateSwapInterval ();
		}
	}
	else
	{
		ri.Con_Printf( PRINT_ALL, "...WGL_EXT_swap_control not found\n" );
	}
#endif

	if ( GLC_NameInList( gl_config.extensions_string, "GL_EXT_point_parameters" ) )
	{
		if ( gl_ext_pointparameters->value )
		{
			*( void ** ) &qglPointParameterfEXT = QGL_GetProcAddress( "glPointParameterfEXT" );
			*( void ** ) &qglPointParameterfvEXT = QGL_GetProcAddress( "glPointParameterfvEXT" );
			ri.Con_Printf( PRINT_ALL, "...using GL_EXT_point_parameters\n" );
		}
		else
		{
			ri.Con_Printf( PRINT_ALL, "...ignoring GL_EXT_point_parameters\n" );
		}
	}
	else
	{
		ri.Con_Printf( PRINT_ALL, "...GL_EXT_point_parameters not found\n" );
	}

	if ( GLC_NameInList( gl_config.extensions_string, "GL_ARB_multitexture" ) )
	{
		if ( gl_ext_multitexture->value )
		{
			ri.Con_Printf( PRINT_ALL, "...using GL_ARB_multitexture\n" );
			*( void ** ) &qglMTexCoord2fSGIS = QGL_GetProcAddress( "glMultiTexCoord2fARB" );
			*( void ** ) &qglSelectTextureSGIS = QGL_GetProcAddress( "glActiveTextureARB" );
			*( void ** ) &qglClientActiveTextureARB = QGL_GetProcAddress( "glClientActiveTextureARB" );
			gl_texture0 = 0x84C0;		// GL_TEXTURE0_ARB
			gl_texture1 = 0x84C1;		// GL_TEXTURE1_ARB
		}
		else
		{
			ri.Con_Printf( PRINT_ALL, "...ignoring GL_ARB_multitexture\n" );
		}
	}
	else
	{
		ri.Con_Printf( PRINT_ALL, "...Multi-Texture support not found\n" );
	}

	// the GL 2.1 core entry points, buffers and programs
	GLC_Init ();
	if ( !GLC_OkForGpuPath () )
	{
		ri.Sys_Error (ERR_FATAL, "%s", GLC_RequirementText ());
		return -1;
	}

	GL_SetDefaultState();

	GL_InitImages ();
	Mod_Init ();
	R_InitParticleTexture ();
	Draw_InitLocal ();
	GL_ImageAsyncRegistering (false);

	gl_error = qglGetError();
	if ( gl_error != GL_NO_ERROR )
		ri.Con_Printf (PRINT_ALL, "glGetError() = 0x%x\n", gl_error);

	return true;
}

/*
===============
R_Shutdown

Models release their GL buffers before the GL layer goes; the context goes last.
===============
*/
void R_Shutdown (void)
{
	GL_VR_Shutdown ();
	Prof_Shutdown ();
	FX_Shutdown ();
	POST_Shutdown ();
	FL_Shutdown ();
	R_ShutdownTeamOutlines ();
	{
		extern void R_ShutdownHandSkins (void);
		R_ShutdownHandSkins ();
	}
	R_ShutdownArmorSkins ();
	R_ShutdownPainSkins ();
	WHL_SetWorldWheels (NULL, 0);
	OVL_Shutdown ();
	WN_Shutdown ();

	ri.Cmd_RemoveCommand ("modellist");
	ri.Cmd_RemoveCommand ("screenshot");
	ri.Cmd_RemoveCommand ("gl_screenshot");
	ri.Cmd_RemoveCommand ("imagelist");
	ri.Cmd_RemoveCommand ("gl_strings");
	ri.Cmd_RemoveCommand ("burn_pickcolor");

	Mod_Shutdown ();			// calls Mod_FreeAll (releases vertex buffers before the GL layer goes)
	RMG_Shutdown ();
	RM_DrawShutdown ();
	R_ShutdownWaterVBO ();
	RW_Shutdown ();
	SPR_Shutdown ();
	RM_FreePoseScratch ();
	REFL_Shutdown ();

	ri.Con_Printf (glb_stats.buffers ? PRINT_ALL : PRINT_DEVELOPER,
		"R_Shutdown: GL buffers still allocated %d (%d static bytes, %d stream bytes)\n",
		glb_stats.buffers, glb_stats.static_bytes, glb_stats.stream_bytes);

	GLC_Shutdown ();

	LM_Shutdown ();
	R_FreeLightBlock ();
	GL_ShutdownImages ();

	/*
	** shut down OS specific OpenGL stuff like contexts, etc.
	*/
	glimp->Shutdown();

	/*
	** shutdown our QGL subsystem
	*/
	QGL_Shutdown();

	gl_config.vendor_string = gl_config.renderer_string = gl_config.version_string = gl_config.extensions_string = NULL;

	CR_Stop ();
}



/*
@@@@@@@@@@@@@@@@@@@@@
R_BeginFrame
@@@@@@@@@@@@@@@@@@@@@
*/
void R_BeginFrame (float camera_separation)
{
	gl_state.camera_separation = camera_separation;

	GL_ClarityCheckCvars ();
	glimp->CheckResize ();
	GL_ImageAsyncUpdate ();
	if (r_sil.fbo)
	{
		r_sil.idle_frames++;
		R_SilCheckIdle ();
	}

	/*
	** change modes if necessary
	*/
	if ( gl_mode->modified || vid_fullscreen->modified || vid_size->modified || vid_nativefs->modified || gl_multisample->modified )
	{	// FIXME: only restart if CDS is required
		vid_ref->modified = true;
	}

	if ( gl_log->modified )
	{
		GLimp_EnableLogging( gl_log->value );
		gl_log->modified = false;
	}

	if ( gl_log->value )
	{
		GLimp_LogNewFrame();
	}

	vid_gamma->modified = false;

	// draw into the back buffer, or one eye's with cl_stereo
	if ( camera_separation < 0 && gl_state.stereo_enabled )
		qglDrawBuffer( GL_BACK_LEFT );
	else if ( camera_separation > 0 && gl_state.stereo_enabled )
		qglDrawBuffer( GL_BACK_RIGHT );
	else
		qglDrawBuffer( GL_BACK );

	/*
	** go into 2D mode
	*/
	r_alpha_surfaces = NULL;
	R_SetGL2D ();
	// no texture bound on unit 0 at the start of a frame: its first picture is always bound
	qglBindTexture (GL_TEXTURE_2D, 0);
	gl_state.currenttextures[0] = 0;

	/*
	** draw buffer stuff
	*/
	if ( gl_drawbuffer->modified )
	{
		gl_drawbuffer->modified = false;

		if ( gl_state.camera_separation == 0 || !gl_state.stereo_enabled )
		{
			if ( Q_stricmp( gl_drawbuffer->string, "GL_FRONT" ) == 0 )
				qglDrawBuffer( GL_FRONT );
			else
				qglDrawBuffer( GL_BACK );
		}
	}

	/*
	** texturemode stuff
	*/
	if ( gl_texturemode->modified )
	{
		GL_TextureMode( gl_texturemode->string );
		gl_texturemode->modified = false;
	}

	if ( gl_anisotropy->modified )
		GL_UpdateAnisotropy ();

	/*
	** swapinterval stuff
	*/
	GL_UpdateSwapInterval();

	//
	// clear screen if desired
	//
	R_Clear ();
}

/*
=============
R_SetPalette
=============
*/
unsigned r_rawpalette[256];

void R_SetPalette ( const unsigned char *palette)
{
	int		i;

	byte *rp = ( byte * ) r_rawpalette;

	if ( palette )
	{
		for ( i = 0; i < 256; i++ )
		{
			rp[i*4+0] = palette[i*3+0];
			rp[i*4+1] = palette[i*3+1];
			rp[i*4+2] = palette[i*3+2];
			rp[i*4+3] = 0xff;
		}
	}
	else
	{
		for ( i = 0; i < 256; i++ )
		{
			rp[i*4+0] = d_8to24table[i] & 0xff;
			rp[i*4+1] = ( d_8to24table[i] >> 8 ) & 0xff;
			rp[i*4+2] = ( d_8to24table[i] >> 16 ) & 0xff;
			rp[i*4+3] = 0xff;
		}
	}

	R_SetClearColor (0.0f, 0.0f, 0.0f, 0.0f);
	qglClear (GL_COLOR_BUFFER_BIT);
	R_SetClearColor (1.0f, 0.0f, 0.5f, 0.5f);
}

/*
** R_DrawBeam
*/
static void R_DrawBeam_ (entity_t *ent);
void R_DrawBeam( entity_t *ent )
{
	PROF_COUNT (PROFC_BEAMS, 1);
	PROF_COUNT (PROFC_FX_OTHER_DRAWS, 1);
	PROF_BEGIN (PROF_BEAM);
	R_DrawBeam_ (ent);
	PROF_END (PROF_BEAM);
}

static void R_DrawBeam_ (entity_t *ent)
{
#define NUM_BEAM_SEGS 6

	int	seg;
	float red, green, blue;
	const fx_props_t	*props = &fx_props[FXE_BEAM];

	vec3_t perpvec;
	vec3_t direction, normalized_direction;
	vec3_t	start_points[NUM_BEAM_SEGS], end_points[NUM_BEAM_SEGS];
	vec3_t oldorigin, origin;

	oldorigin[0] = ent->oldorigin[0];
	oldorigin[1] = ent->oldorigin[1];
	oldorigin[2] = ent->oldorigin[2];

	origin[0] = ent->origin[0];
	origin[1] = ent->origin[1];
	origin[2] = ent->origin[2];

	normalized_direction[0] = direction[0] = oldorigin[0] - origin[0];
	normalized_direction[1] = direction[1] = oldorigin[1] - origin[1];
	normalized_direction[2] = direction[2] = oldorigin[2] - origin[2];

	if ( VectorNormalize( normalized_direction ) == 0 )
		return;

	PerpendicularVector( perpvec, normalized_direction );
	VectorScale( perpvec, ent->frame / 2, perpvec );
	if ( props->differs & FXD_WIDTH )
		VectorScale( perpvec, props->width, perpvec );

	for ( seg = 0; seg < 6; seg++ )
	{
		RotatePointAroundVector( start_points[seg], normalized_direction, perpvec, (360.0/NUM_BEAM_SEGS)*seg );
		VectorAdd( start_points[seg], origin, start_points[seg] );
		VectorAdd( start_points[seg], direction, end_points[seg] );
	}

	FX_Begin( "beam" );
	FX_Disable( GL_TEXTURE_2D );
	FX_Enable( GL_BLEND );
	FX_DepthMask( GL_FALSE );

	red = ( d_8to24table[ent->skinnum & 0xFF] ) & 0xFF;
	green = ( d_8to24table[ent->skinnum & 0xFF] >> 8 ) & 0xFF;
	blue = ( d_8to24table[ent->skinnum & 0xFF] >> 16 ) & 0xFF;

	red *= 1/255.0F;
	green *= 1/255.0F;
	blue *= 1/255.0F;

	{
		vec3_t	beam_tint;

		if (R_EntColor_ForBeam (ent, beam_tint))
		{
			red = beam_tint[0];
			green = beam_tint[1];
			blue = beam_tint[2];
		}
	}

	FX_Color4f( red, green, blue, ent->alpha );
	FX_BlendFunc( GL_SRC_ALPHA, GL_ONE );

	// no blend function of its own: the beam blends with whatever function is in force
	if ( props->differs )
	{
		FX_PropsCurrent( props );
		FX_BlendFromProps( props, 0, 0 );
		FX_PropsShade( props );
	}

	FX_BeginPrim( FXP_STRIP, FXV_F );
	for ( seg = 0; seg < NUM_BEAM_SEGS; seg++ )
	{
		FX_Vertex3fv( start_points[seg] );
		FX_Vertex3fv( end_points[seg] );
		FX_Vertex3fv( start_points[(seg+1)%NUM_BEAM_SEGS] );
		FX_Vertex3fv( end_points[(seg+1)%NUM_BEAM_SEGS] );
	}
	FX_EndPrim();

	FX_Enable( GL_TEXTURE_2D );
	FX_Disable( GL_BLEND );
	FX_DepthMask( GL_TRUE );
	FX_End();
}

//===================================================================


/*
@@@@@@@@@@@@@@@@@@@@@
GetRefAPI

@@@@@@@@@@@@@@@@@@@@@
*/

void R_EndFrame (void)
{
	// the burn_pickcolor colour swatch, in the 2D state of the end of the frame
	if (burn_enabled->value)
	{
		qglDisable (GL_TEXTURE_2D);
		qglColor4f (burn_r->value, burn_g->value, burn_b->value, 1);
		qglBegin (GL_QUADS);
		qglVertex2f (10, 10);
		qglVertex2f (60, 10);
		qglVertex2f (60, 60);
		qglVertex2f (10, 60);
		qglEnd ();
		qglColor4f (1, 1, 1, 1);
		qglEnable (GL_TEXTURE_2D);
	}

	glimp->EndFrame ();
}

/*
@@@@@@@@@@@@@@@@@@@@@
GetRefAPI, GetRefAPIEx (ref_ex.h)

GetRefAPI is the retail entry point: only retail kingpin.exe 1.21 (or an engine falling back) calls it, so the renderer
is in a retail host. It takes the 17 retail imports by value and returns the retail 33-slot table; every extension import
gets a local stand-in, and the host's data carries no extension (refdef_t ends at 0x80, entity_t.anim is ignored).
GetRefAPIEx is the extended entry point: both tables by pointer, each with its size (append-only slots).
@@@@@@@@@@@@@@@@@@@@@
*/
qboolean	ref_retail_host;		// 1 = loaded through GetRefAPI
const glimp_t	*glimp;				// the window path, chosen by the entry point (gl_local.h)

// slot 32: retail kingpin.exe calls it for TE_FOG_BRUSH, but retail ref_gl never set it (its call jumped to stack garbage).
// Fog brushes were never implemented; a no-op makes the message harmless.
static void R_AddFogBrush (void *position, float value)
{
}

// ---- stand-ins for extension imports the host does not provide ----

static unsigned char	refex_log_max[LA_NUM];		// a host without the log: warnings and errors always, info for developer 1

static void RefEx_LogPrintf (int area, int level, const char *fmt, ...)
{
	va_list	argptr;
	char	text[2048];

	va_start (argptr, fmt);
	_vsnprintf (text, sizeof(text) - 1, fmt, argptr);
	text[sizeof(text) - 1] = 0;
	va_end (argptr);
	ri.Con_Printf (level <= LL_WARN ? PRINT_ALL : PRINT_DEVELOPER, "%s", text);
}

static void RefEx_LogEvent (int area, int level, const char *event, const char *fmt, ...)
{
	va_list	argptr;
	char	text[2048];

	va_start (argptr, fmt);
	_vsnprintf (text, sizeof(text) - 1, fmt, argptr);
	text[sizeof(text) - 1] = 0;
	va_end (argptr);
	ri.Con_Printf (level <= LL_WARN ? PRINT_ALL : PRINT_DEVELOPER, "%s %s\n", event, text);
}

// a host without game-directory ranks: every file that exists has the same rank (no mod-over-main preference)
static int RefEx_FileGamedir (char *name)
{
	return ri.FS_LoadFile (name, NULL) == -1 ? -1 : 0;
}

static void RefEx_FillImports (void)
{
	if (!ri.FS_FileGamedir)
		ri.FS_FileGamedir = RefEx_FileGamedir;
	if (!ri.Log_Event || !ri.Log_Printf || !ri.log_max)
	{
		memset (refex_log_max, LL_INFO, sizeof(refex_log_max));
		ri.Log_Event = RefEx_LogEvent;
		ri.Log_Printf = RefEx_LogPrintf;
		ri.log_max = refex_log_max;
	}
	// Con_PrintfArea may stay NULL: R_Printf falls back to Con_Printf
	if (ri.refdef_size < REFDEF_SIZE_RETAIL)
		ri.refdef_size = REFDEF_SIZE_RETAIL;
}

// SetSky slot: the sky name only (R_SetSky does not use the rotation or the axis)
static void R_SetSkyName (char *name)
{
	R_SetSky (name, 0, NULL);
}

// KPX per-frame renderer visual state (driven by client via SetKPXVisuals; defaults 0 for retail hosts)
int				kpx_blood_lighting = 0;
int				kpx_team_grenades = 0;
int				kpx_hmg_muzzle = 0;
static int		kpx_hmg_flash_ms = 0;
static double	kpx_hmg_flash_clock = -1000.0;

static void R_SetKPXVisuals (int blood_lighting, int team_grenades, int hmg_muzzle, int hmg_flash_ms)
{
	kpx_blood_lighting = blood_lighting ? 1 : 0;
	kpx_team_grenades = team_grenades ? 1 : 0;
	kpx_hmg_muzzle = hmg_muzzle ? 1 : 0;
	kpx_hmg_flash_ms = hmg_flash_ms;
	kpx_hmg_flash_clock = Sys_Seconds ();
}

int R_KPXHmgFlashActive (void)
{
	if (!kpx_hmg_muzzle || kpx_hmg_flash_ms <= 0)
		return 0;
	if (Sys_Seconds () - kpx_hmg_flash_clock > 0.25)
		return 0;
	return 1;
}

static void R_ClearNegCaches (void)
{
	GL_ClearImageNegCache ();
	Mod_ClearNegCache ();
}

static void R_FillExports (refexport_t *exports)
{
	exports->Init = R_Init;
	exports->Shutdown = R_Shutdown;
	exports->BeginRegistration = R_BeginRegistration;
	exports->RegisterModel = R_RegisterModel;
	exports->RegisterSkin = R_RegisterSkin;
	exports->RegisterPic = Draw_FindPic;
	exports->SetSky = R_SetSkyName;
	exports->SetEnvironmentMap = R_SetMapEnvironment;
	exports->RegisterModelSkin = R_AddModelSkin;
	exports->EndRegistration = R_EndRegistration;
	exports->RenderFrame = R_RenderFrame;
	exports->ClearDepthBuffer = R_ClearDepth;

	exports->DrawGetPicSize = Draw_GetPicSize;
	exports->DrawPic = Draw_Pic;
	exports->DrawPicAlpha = Draw_PicFaded;
	exports->DrawStretchPic = Draw_StretchPic;
	exports->DrawStretchPicAlpha = Draw_StretchPicFaded;
	exports->DrawChar = Draw_Char;
	exports->DrawNewChar = Draw_AltChar;
	exports->DrawCharNote = Draw_NoteChar;
	exports->DrawCharScoreboard = Draw_ScoreChar;
	exports->DrawTileClear = Draw_TileClear;
	exports->DrawFill = Draw_Fill;
	exports->DrawFillRGBAlpha = Draw_FillColor;
	exports->DrawFadeScreen = Draw_FadeScreen;
	exports->DrawStretchRaw = Draw_StretchRaw;

	exports->CinematicSetPalette = R_SetPalette;
	exports->BeginFrame = R_BeginFrame;
	exports->EndFrame = R_EndFrame;
	exports->AppActivate = glimp->AppActivate;		// glimp is chosen before this runs
	exports->SFXSpritesNew = SPR_Spawn;
	exports->AddFogBrush = R_AddFogBrush;

	// extended hosts only
	{
		extern int RM_ModelFrameBounds (struct model_s *model, int frame, float *out_anchor3, float *out_zmax);
		extern image_t *R_BuildHandSkin (struct model_s *body_model, struct image_s *body_skin, const char *model_dir);
		exports->ModelFrameBounds = RM_ModelFrameBounds;
		exports->BuildHandSkin = R_BuildHandSkin;
	}
	exports->SetWorldWheels = WHL_SetWorldWheels;
	exports->ModelPartBBox = RM_ModelPartBBox;
	exports->BuildArmorWearSkin = R_BuildArmorWearSkin;
	exports->SetKPXVisuals = R_SetKPXVisuals;
	exports->DrawCharColorItalic = Draw_CharColorItalic;
	exports->RegisterRawRGBA = GL_RegisterRawRGBA;
	exports->DrawImageQuad = Draw_ImageQuad;
	exports->GetVRInterface = GL_VR_GetInterface;
	exports->ClearNegCaches = R_ClearNegCaches;
	exports->Set2DScale = R_Set2DScale;
	exports->ModelAnimDef = R_ModelAnimDef;
	exports->SetEntityAnims = R_SetEntityAnims;
	exports->DrawCharColor = Draw_CharColor;
	exports->LogFields = R_LogFields;
	exports->DrawPicColor = Draw_PicColor;
	exports->FreeImages = GL_FreeImages;
	exports->DrawQuadRGBA = Draw_QuadRGBA;
	exports->SetFlashlights = FL_SetFlashlights;

	Swap_Init ();
	memset (spr_lists, 0, sizeof(spr_lists));
	Prof_Wrap (exports);
}

refexport_retail_t GetRefAPI (refimport_retail_t imports )
{
	refexport_t			table;
	refexport_retail_t	exports;

	ref_retail_host = true;
#ifdef _WIN32
	glimp = &glimp_wgl;		// the original kingpin.exe gives Init its instance and window procedure
#else
	glimp = &glimp_sdl;
#endif

	memset (&ri, 0, sizeof(ri));
	memcpy (&ri.Sys_Error, &imports, sizeof(imports));		// the retail slots, same order (REF_IMPORTS_RETAIL)
	ri.size = REFIMPORT_SIZE_RETAIL;
	ri.refdef_size = REFDEF_SIZE_RETAIL;
	RefEx_FillImports ();
	CR_HookImports ();

	memset (&table, 0, sizeof(table));
	R_FillExports (&table);
	CR_WrapExports (&table);

	exports.api_version = REF_API_VERSION_RETAIL;
	memcpy (&exports.Init, &table.Init, sizeof(exports) - offsetof (refexport_retail_t, Init));	// the retail slots (REF_EXPORTS_RETAIL)

	return exports;
}

/*
@@@@@@@@@@@@@@@@@@@@@
GetRefVersion

Exported by name so a host or a loader can identify this renderer without filling in an import table: returns
REF_VERSION_NUMBER ((major << 16) | (minor << 8) | patch) and, when text is not NULL, points it at a string such as
"kp-refgl 1.1.2". The retail ref_gl.dll has no such export.
@@@@@@@@@@@@@@@@@@@@@
*/
int GetRefVersion (const char **text)
{
	if (text)
		*text = REF_PRODUCT_NAME " " REF_VERSION_STRING;
	return REF_VERSION_NUMBER;
}

int GetRefAPIEx (const refimport_t *imports, refexport_t *exports)
{
	refexport_t	table;
	size_t		copy_size;
	qboolean	sdl;

	if (!imports || !exports || imports->abi != REFEX_ABI
		|| (size_t)imports->size < REFIMPORT_SIZE_RETAIL || (size_t)exports->size < REFEXPORT_SIZE_RETAIL)
		return 0;

	ref_retail_host = false;

	memset (&ri, 0, sizeof(ri));
	copy_size = (size_t)imports->size < sizeof(ri) ? (size_t)imports->size : sizeof(ri);
	memcpy (&ri, imports, copy_size);
	RefEx_Clip (&ri, copy_size);
	RefEx_FillImports ();
	CR_HookImports ();

	// an SDL3 window when the host offers it (when built with SDL3 support); otherwise Win32 wgl
#ifdef KP_WITH_SDL
	sdl = (ri.caps & REFEX_HOST_SDL) && GLimp_SDLUsable ();
#ifdef _WIN32
	glimp = sdl ? &glimp_sdl : &glimp_wgl;
#else
	glimp = &glimp_sdl;
#endif
#else
	sdl = false;
	glimp = &glimp_wgl;
#endif

	memset (&table, 0, sizeof(table));
	R_FillExports (&table);
	CR_WrapExports (&table);
	table.abi = REFEX_ABI;
	table.caps = sdl ? REFEX_REF_SDL : 0;

	copy_size = (size_t)exports->size < sizeof(table) ? (size_t)exports->size : sizeof(table);
	table.size = (int)copy_size;
	memcpy (exports, &table, copy_size);
	return REFEX_ABI;
}


#ifndef REF_HARD_LINKED
// this is only here so the functions in q_shared.c and q_shwin.c can link
void Sys_Error (char *error, ...)
{
	va_list		argptr;
	char		text[1024];

	va_start (argptr, error);
	_vsnprintf (text, sizeof(text) - 1, error, argptr);
	text[sizeof(text) - 1] = 0;
	va_end (argptr);

	ri.Sys_Error (ERR_FATAL, "%s", text);
	abort ();
}

void Com_Printf (char *fmt, ...)
{
	va_list		argptr;
	char		text[1024];

	va_start (argptr, fmt);
	_vsnprintf (text, sizeof(text) - 1, fmt, argptr);
	text[sizeof(text) - 1] = 0;
	va_end (argptr);

	ri.Con_Printf (PRINT_ALL, "%s", text);
}

#endif
