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
 * gl_fxtest.c: r_fxtest, pixel tiles of the effect paths.
 *
 *   r_fxtest PREFIX [fog] [mix]
 *
 * A synthetic, fixed scene drawn through the real effect paths (SPR_DrawAll, R_DrawParticles, R_DrawBeam, R_DrawSpriteModel,
 * R_DrawViewFlash) into tiles of the back buffer, read back and written as mosaics PREFIX_NNN.tga with PREFIX_index.txt. Sprites are
 * linked into the type lists directly with fixed fields (the game's own sprites are set aside and put back), reftime is fixed, the
 * view is fixed, the world is not drawn (a slanted untextured wall gives the depth test something to cut). Nothing calls rand ().
 * Without "mix" every tile holds one case; "mix" interleaves types and flags in one list (the head-decides rule, the colour
 * modulation latch) and runs the paths in frame order in one tile, so the inherited blend functions of the particles and beams are
 * exercised. Two builds are compared as pictures.
 */
#include "gl_local.h"
#include "gl_imgenc.h"
#include "gl_core.h"
#include "gl_fx.h"

#define FT_W	96
#define FT_H	96
#define FT_COLS	10
#define FT_MAXTILES	240

extern void		R_SetupGL (void);
extern void		R_SetFrustum (void);
extern void		R_SetGL2D (void);

static byte		*ft_mosaic;
static int		ft_ntiles;
static FILE		*ft_index;
static char		ft_prefix[512];
static int		ft_nmosaic;
static int		ft_fog;
static char		ft_group[64];
static spr_t	ft_sp[64];
static int		ft_nsp;
static vec3_t	ft_center;			// the point in front of the view the cases are drawn at

static const vec3_t	ft_vieworg = { 0, 0, 0 };
static const vec3_t	ft_viewangles = { 10, 30, 0 };

static void FT_WriteTGA (const char *path, const byte *rgb, int w, int h)
{
	GL_WriteImage (path, rgb, w, h, 0, GL_IMG_TGA, 0);		// the one writer (gl_imgenc.c); same bytes as before
}

static void FT_FlushMosaic (void)
{
	char	path[600];
	int		rows;

	if (!ft_ntiles)
		return;
	rows = (ft_ntiles + FT_COLS - 1) / FT_COLS;
	Com_sprintf (path, sizeof (path), "%s_%03d.tga", ft_prefix, ft_nmosaic);
	FT_WriteTGA (path, ft_mosaic, FT_COLS * FT_W, rows * FT_H);
	fprintf (ft_index, "%03d %s (%d tiles)\n", ft_nmosaic, ft_group, ft_ntiles);
	ft_nmosaic++;
	ft_ntiles = 0;
	memset (ft_mosaic, 0, FT_COLS * FT_W * ((FT_MAXTILES + FT_COLS - 1) / FT_COLS) * FT_H * 3);
}

static void FT_Group (const char *name)
{
	FT_FlushMosaic ();
	Com_sprintf (ft_group, sizeof (ft_group), "%s", name);
}

// the view, the GL state every tile starts from, the background and the wall
static void FT_Begin (int inheritfunc)
{
	static const float	fc[4] = { 0.45f, 0.50f, 0.60f, 1 };
	vec3_t	p[4], fwd, right, up;
	int		i;

	while (qglGetError () != GL_NO_ERROR)
		;
	memset (&r_newrefdef, 0, sizeof (r_newrefdef));
	VectorCopy (ft_vieworg, r_newrefdef.vieworg);
	VectorCopy (ft_viewangles, r_newrefdef.viewangles);
	r_newrefdef.x = 0;
	r_newrefdef.y = 0;
	r_newrefdef.width = FT_W;
	r_newrefdef.height = FT_H;
	r_newrefdef.fov_x = 90;
	r_newrefdef.fov_y = 90;
	r_newrefdef.time = reftime;
	r_newrefdef.rdflags = RDF_NOWORLDMODEL;		// no PVS cull: the test has no world
	VectorCopy (r_newrefdef.vieworg, r_origin);
	AngleVectors (r_newrefdef.viewangles, vpn, vright, vup);
	R_SetFrustum ();
	gldepthmin = 0;
	gldepthmax = 1;
	if (glcaps.gl21)
	{
		GLP_Use (NULL);
		GLV_Reset ();
	}
	GL_EnableMultitexture (false);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	R_SetupGL ();
	qglEnable (GL_SCISSOR_TEST);
	qglScissor (0, vid.height - FT_H, FT_W, FT_H);
	qglDepthRange (0, 1);
	qglDepthFunc (GL_LEQUAL);
	qglDepthMask (1);
	qglClearColor (0.30f, 0.32f, 0.40f, 1);
	qglClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	if (ft_fog)
	{
		qglEnable (GL_FOG);
		qglFogi (GL_FOG_MODE, GL_EXP);
		qglFogfv (GL_FOG_COLOR, fc);
		qglFogf (GL_FOG_DENSITY, 0.004f);
	}
	else
		qglDisable (GL_FOG);
	VectorMA (r_origin, 64, vpn, ft_center);

	// a slanted wall in the lower half of the tile, through the centre: the left part of a case is in front of it, the right part behind
	AngleVectors (r_newrefdef.viewangles, fwd, right, up);
	for (i = 0; i < 4; i++)
	{
		float	s = (i == 0 || i == 3) ? -200.0f : 200.0f, t = (i < 2) ? -200.0f : -4.0f;

		VectorMA (ft_center, s, right, p[i]);
		VectorMA (p[i], s * 0.35f, fwd, p[i]);
		VectorMA (p[i], t, up, p[i]);
	}
	qglDisable (GL_TEXTURE_2D);
	qglDisable (GL_BLEND);
	qglDisable (GL_CULL_FACE);
	qglColor4f (0.20f, 0.14f, 0.10f, 1);
	qglBegin (GL_QUADS);
	for (i = 0; i < 4; i++)
		qglVertex3fv (p[i]);
	qglEnd ();
	qglEnable (GL_TEXTURE_2D);
	if (gl_cull->value)
		qglEnable (GL_CULL_FACE);
	qglColor4f (1, 1, 1, 1);
	GL_TexEnv (GL_REPLACE);
	qglShadeModel (GL_FLAT);
	qglDisable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.666f);
	// the blend function the next path inherits (the particles and beams never set it)
	if (inheritfunc)
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE);
	else
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglDepthMask (1);
}

static void FT_End (void)
{
	byte	tile[FT_W * FT_H * 3];
	int		col = ft_ntiles % FT_COLS, row = ft_ntiles / FT_COLS, y;

	qglReadBuffer (GL_BACK);
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadPixels (0, vid.height - FT_H, FT_W, FT_H, GL_RGB, GL_UNSIGNED_BYTE, tile);		// bottom row first
	for (y = 0; y < FT_H; y++)
		memcpy (ft_mosaic + (((size_t)(row * FT_H + y)) * FT_COLS * FT_W + col * FT_W) * 3, tile + (size_t)(FT_H - 1 - y) * FT_W * 3, FT_W * 3);
	ft_ntiles++;
	if (ft_ntiles >= FT_MAXTILES)
		FT_FlushMosaic ();
}

/*
 * SFX sprites, linked into the type lists directly. Each case is in front of the view at ft_center + offset; age, life and sizes are
 * chosen so that no case expires (SPR_DrawOne would unlink it and hand the static record to the sprite pool).
 */
static spr_t *FT_Sprite (int type, int flags, float dist, float side, float size, float alpha)
{
	spr_t	*sp;
	vec3_t		o;

	if (ft_nsp >= (int)(sizeof (ft_sp) / sizeof (ft_sp[0])))
		return NULL;
	sp = &ft_sp[ft_nsp++];
	memset (sp, 0, sizeof (*sp));
	VectorMA (r_origin, dist, vpn, o);
	VectorMA (o, side, vright, sp->origin);
	sp->image = spr_images[type];
	sp->type = type;
	sp->flags = flags;
	sp->starttime = reftime - 2;
	sp->lasttime = refclock;		// dt = 0: the age stays what the case sets
	sp->life = 10;
	sp->age = 2;
	sp->size0 = sp->size1 = alpha;
	sp->size = sp->a11 = size;
	sp->a12 = sp->a13 = size;
	sp->rnd = 0;
	// newest first: append at the tail so the cases keep the order they were made in
	{
		spr_t	*t = spr_lists[type];

		if (!t)
			spr_lists[type] = sp;
		else
		{
			while (t->next)
				t = t->next;
			t->next = sp;
			sp->prev = t;
		}
	}
	return sp;
}

static void FT_ClearSprites (void)
{
	int		i;

	for (i = 0; i < ft_nsp; i++)
		spr_lists[ft_sp[i].type] = NULL;
	ft_nsp = 0;
}

static int FT_SpritesIntact (void)
{
	int		n = 0, t;

	for (t = 0; t < 256; t++)
	{
		spr_t	*sp;

		for (sp = spr_lists[t]; sp; sp = sp->next)
			n++;
	}
	return n == ft_nsp;
}

static int ft_broken;

static void FT_DrawSprites (void)
{
	SPR_DrawAll ();
	if (!FT_SpritesIntact ())
		ft_broken++;
}

// the cases of one SFX type: one tile each
static void FT_TypeCases (int type)
{
	static const struct { int flags; float dist, side, size, alpha; int rnd; const char *name; } v[] =
	{
		{ 4, 48, 0, 36, 0.8f, 0, "plain" },
		{ 4, 700, 0, 36, 0.8f, 0, "far" },
		{ 4, 48, 0, 36, 0.8f, 1, "flip" },
		{ 4 | SFX_FLAG_ADDITIVE_BLEND, 48, 0, 36, 0.8f, 0, "additive" },
		{ 4 | SFX_FLAG_VEL_IS_COLOR_MODULATION, 48, 0, 36, 0.8f, 0, "colour" },
		{ 4 | SFX_FLAG_LIGHTFLARE, 48, 0, 36, 0.8f, 0, "flare" },
		{ 4 | SFX_FLAG_SURFACE_EFFECT, 48, 0, 36, 0.8f, 0, "surface" },
		{ 4 | SFX_FLAG_UPRIGHT, 48, 0, 36, 0.8f, 0, "upright" },
		{ 4 | SFX_FLAG_DEPTHHACK, 48, 0, 36, 0.8f, 0, "depthhack" },
		{ 4 | SFX_FLAG_CLOSE_CULL, 90, 0, 36, 0.8f, 0, "closecull" },
		{ 4, 48, 0, 36, 0.3f, 0, "alpha.3" },
		{ 4 | SFX_FLAG_GRAVITY, 48, 0, 36, 0.8f, 0, "gravity" },
	};
	int		k;

	for (k = 0; k < (int)(sizeof (v) / sizeof (v[0])); k++)
	{
		spr_t	*sp;

		FT_Begin (k & 1);
		sp = FT_Sprite (type, v[k].flags, v[k].dist, v[k].side, v[k].size, v[k].alpha);
		if (sp)
		{
			sp->rnd = v[k].rnd;
			if (v[k].flags & (SFX_FLAG_VEL_IS_COLOR_MODULATION | SFX_FLAG_LIGHTFLARE))
				VectorSet (sp->dir, 0.3f, 0.8f, 0.5f);
			if (v[k].flags & SFX_FLAG_SURFACE_EFFECT)
			{
				vec3_t	n, ang;

				VectorSet (n, -vpn[0] + 0.6f, -vpn[1] - 0.4f, -vpn[2] + 0.3f);
				VectorNormalize (n);
				vectoangles (n, ang);
				AngleVectors (ang, NULL, sp->right, sp->up);
				VectorCopy (n, sp->dir);
			}
			if (v[k].flags & SFX_FLAG_GRAVITY)
				VectorSet (sp->dir, 2, -3, 1);
		}
		FT_DrawSprites ();
		FT_ClearSprites ();
		FT_End ();
	}
}

/*
 * Surface sprites made by SPR_Spawn itself (the cases above set their axes by hand): the surface-normal path, then dir as
 * angles. With angles the quad lies in the plane of their forward and right directions, so angles equal to the view's draw it
 * edge-on (a thin line at most). Each spawned sprite is drawn alone, its axes are checked against AngleVectors, and it goes
 * back to the pool. Returns the number of sprites with wrong axes.
 */
extern void		(*rm_sprite_hook) (int type, int flags, vec3_t origin, vec3_t dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13);
extern void		SPR_Free (spr_t *sprite);

static int FT_SpawnedSurface (int type)
{
	static const struct { int angles; float d[3]; } v[] =
	{
		{ 0, { 0, 0, 0 } },				// normal: towards the view, slanted (set below)
		{ 1, { 10, 30, 0 } },			// the view's own angles: edge-on
		{ 1, { -60, 30, 0 } },			// pitched up
		{ 1, { 60, 120, 0 } },			// pitched down, turned a quarter
	};
	int		k, wrong = 0;

	for (k = 0; k < (int)(sizeof (v) / sizeof (v[0])); k++)
	{
		vec3_t		o, d, f, r, u;
		int			flags = 4 | SFX_FLAG_SURFACE_EFFECT;
		spr_t	*sp;

		FT_Begin (k & 1);
		VectorMA (r_origin, 48, vpn, o);
		if (v[k].angles)
		{
			flags |= SFX_FLAG_VEL_IS_ANGLES;
			VectorCopy (v[k].d, d);
		}
		else
		{
			VectorSet (d, -vpn[0] + 0.6f, -vpn[1] - 0.4f, -vpn[2] + 0.3f);
			VectorNormalize (d);
		}
		SPR_Spawn (type, flags, o, d, 0, 10, 0.8f, 0.8f, 0, 36, 36, 36, 36);
		sp = spr_lists[type];
		if (!sp)
		{
			wrong++;
			FT_End ();
			continue;
		}
		if (v[k].angles)
		{
			AngleVectors (d, f, r, NULL);
			if (!VectorCompare (sp->right, f) || !VectorCompare (sp->up, r) || sp->dir[0] || sp->dir[1] || sp->dir[2])
				wrong++;
		}
		else
		{
			vec3_t	a;

			vectoangles (d, a);
			AngleVectors (a, NULL, r, u);
			if (!VectorCompare (sp->right, r) || !VectorCompare (sp->up, u) || !VectorCompare (sp->dir, d))
				wrong++;
		}
		SPR_DrawAll ();
		if (spr_lists[type] != sp)
			ft_broken++;
		else
			SPR_Free (sp);
		FT_End ();
	}
	return wrong;
}

static void FT_Ages (int type, int n, float life, int frameflag)
{
	int		k;

	for (k = 0; k < n; k++)
	{
		spr_t	*sp;

		FT_Begin (0);
		sp = FT_Sprite (type, 4 | frameflag, 48, 0, 40, 0.9f);
		if (sp)
		{
			sp->life = life;
			sp->age = life * (k + 0.5f) / n;
			sp->starttime = reftime - sp->age;
			if (frameflag)
				sp->size0 = sp->size1 = (k + 0.5f) / n;		// ALPHA_IS_FRAME: the alpha is the frame fraction
		}
		FT_DrawSprites ();
		FT_ClearSprites ();
		FT_End ();
	}
}

static particle_t	ft_part[64];

static void FT_Particles (int type, int weather, float alpha, int inherit)
{
	int		i, n = 0;

	FT_Begin (inherit);
	for (i = 0; i < 9; i++)
	{
		particle_t	*p = &ft_part[n++];
		vec3_t		o;

		memset (p, 0, sizeof (*p));
		VectorMA (r_origin, 22 + (i % 3) * 3, vpn, o);
		VectorMA (o, ((i % 3) - 1) * 5.0f, vright, o);
		VectorMA (o, ((i / 3) - 1) * 5.0f, vup, p->origin);
		p->color = 0xd0 + i * 3;
		p->alpha = alpha;
		p->kp_type = type;
		p->kp_extra = (int)((reftime - 1.5f) * 1000);		// type 5 grows for 4 s from this time
	}
	if (weather)
	{
		r_newrefdef.weather_particles = ft_part;
		r_newrefdef.num_weather_particles = n;
	}
	else
	{
		r_newrefdef.particles = ft_part;
		r_newrefdef.num_particles = n;
	}
	R_DrawParticles ();
	FT_End ();
}

static entity_t		ft_ent;
static model_t		ft_model;
static struct { dsprite_t s; } ft_spr;

static void FT_Beam (float alpha, int width, int color, int inherit)
{
	FT_Begin (inherit);
	memset (&ft_ent, 0, sizeof (ft_ent));
	VectorMA (ft_center, -30, vright, ft_ent.origin);
	VectorMA (ft_center, 30, vright, ft_ent.oldorigin);
	VectorMA (ft_ent.oldorigin, 12, vup, ft_ent.oldorigin);
	ft_ent.frame = width;
	ft_ent.skinnum = color;
	ft_ent.alpha = alpha;
	ft_ent.flags = RF_BEAM | RF_TRANSLUCENT;
	currententity = &ft_ent;
	R_DrawBeam (&ft_ent);
	FT_End ();
}

static void FT_SpriteModel (int flags, float alpha)
{
	FT_Begin (0);
	memset (&ft_ent, 0, sizeof (ft_ent));
	memset (&ft_model, 0, sizeof (ft_model));
	memset (&ft_spr, 0, sizeof (ft_spr));
	ft_spr.s.ident = IDSPRITEHEADER;
	ft_spr.s.version = SPRITE_VERSION;
	ft_spr.s.numframes = 1;
	ft_spr.s.frames[0].width = 32;
	ft_spr.s.frames[0].height = 40;
	ft_spr.s.frames[0].origin_x = 16;
	ft_spr.s.frames[0].origin_y = 20;
	Com_sprintf (ft_model.name, sizeof (ft_model.name), "*fxtest.sp2");
	ft_model.type = mod_sprite;
	ft_model.numframes = 1;
	ft_model.extradata = &ft_spr;
	ft_model.skins[0] = spr_images[9] ? spr_images[9] : r_notexture;		// the sprite images exist only once a map is loaded
	VectorCopy (ft_center, ft_ent.origin);
	VectorSet (ft_ent.angles, 20, 60, 10);
	ft_ent.flags = flags;
	ft_ent.alpha = alpha;
	ft_ent.model = &ft_model;
	currententity = &ft_ent;
	currentmodel = &ft_model;
	R_DrawSpriteModel (&ft_ent);
	FT_End ();
}

static void FT_Muzzle (int type, float alpha, int lefthand)
{
	float	saved = r_lefthand->value;

	FT_Begin (0);
	memset (&view_flash, 0, sizeof (view_flash));
	memcpy (view_flash.matrix, r_world_matrix, sizeof (view_flash.matrix));
	view_flash.image = spr_images[type];
	view_flash.alpha = alpha;
	VectorCopy (vright, view_flash.right);
	VectorCopy (vup, view_flash.up);
	VectorMA (ft_center, -6, vright, view_flash.origin);
	view_flash.halfwidth = 10;
	view_flash.halfheight = 7;
	view_flash.active = 1;
	r_lefthand->value = (float)lefthand;
	R_DrawViewFlash ();
	r_lefthand->value = saved;
	FT_End ();
}

// the mixed tiles: several types and flags in one list, then the paths in frame order
static void FT_Mix (int variant)
{
	static const int	types[] = { 8, 9, 0x10, 0x16, 0x80, 0x6e, 0x78, 0x0a, 0x11, 0x05 };
	int		k, n = 4 + variant % 5;

	FT_Begin (variant & 1);
	for (k = 0; k < n; k++)
	{
		int			type = types[(k * 3 + variant) % 10];
		int			flags = 4;
		spr_t	*sp;

		if ((k + variant) % 3 == 1)
			flags |= SFX_FLAG_ADDITIVE_BLEND;
		if ((k + variant) % 4 == 2)
			flags |= SFX_FLAG_VEL_IS_COLOR_MODULATION;
		if (variant >= 5 && k == 1)
			flags |= SFX_FLAG_DEPTHHACK;
		sp = FT_Sprite (type, flags, 56 + k * 9, (k - n * 0.5f) * 7, 18 + k * 2, 0.5f + 0.05f * k);
		if (sp && (flags & SFX_FLAG_VEL_IS_COLOR_MODULATION))
			VectorSet (sp->dir, 0.9f, 0.4f, 0.2f);
		// a second sprite of the same type after it: the head decides its blend function; a colour latch makes it its own
		sp = FT_Sprite (type, 4 | ((k & 1) ? SFX_FLAG_ADDITIVE_BLEND : 0), 60 + k * 9, (k - n * 0.5f) * 7 + 5, 16, 0.6f);
	}
	FT_DrawSprites ();
	FT_ClearSprites ();
	for (k = 0; k < 9; k++)
	{
		particle_t	*p = &ft_part[k];
		vec3_t		o;

		memset (p, 0, sizeof (*p));
		VectorMA (r_origin, 50 + k * 2, vpn, o);
		VectorMA (o, (k - 4) * 5.0f, vright, p->origin);
		p->color = 0xe0 + k;
		p->alpha = 0.3f + 0.07f * k;
		p->kp_type = (k % 3 == 0) ? 0 : (k % 3 == 1) ? 8 : 51;
	}
	r_newrefdef.particles = ft_part;
	r_newrefdef.num_particles = 9;
	R_DrawParticles ();
	if (variant & 2)
	{
		memset (&view_flash, 0, sizeof (view_flash));
		memcpy (view_flash.matrix, r_world_matrix, sizeof (view_flash.matrix));
		view_flash.image = spr_images[0x66];
		view_flash.alpha = 0.7f;
		VectorCopy (vright, view_flash.right);
		VectorCopy (vup, view_flash.up);
		VectorMA (ft_center, 10, vup, view_flash.origin);
		view_flash.halfwidth = 8;
		view_flash.halfheight = 8;
		view_flash.active = 1;
		R_DrawViewFlash ();
	}
	FT_End ();
}

static void FxTest_f (void)
{
	spr_t		*saved_heads[256];
	refdef_t		saved_rd = r_newrefdef;
	viewflash_t	saved_muzzle = view_flash;
	entity_t		*saved_ent = currententity;
	model_t			*saved_model = currentmodel;
	float			saved_reftime = reftime, saved_dmin = gldepthmin, saved_dmax = gldepthmax;
	double			saved_refclock = refclock;
	char			path[600];
	int				i, mix = 0, k;

	if (ri.Cmd_Argc () < 2)
	{
		ri.Con_Printf (PRINT_ALL, "usage: r_fxtest PREFIX [fog] [mix]\n");
		return;
	}
	if (vid.width < FT_W || vid.height < FT_H)
		return;
	Com_sprintf (ft_prefix, sizeof (ft_prefix), "%s", ri.Cmd_Argv (1));
	ft_fog = 0;
	for (i = 2; i < ri.Cmd_Argc (); i++)
	{
		if (!strcmp (ri.Cmd_Argv (i), "fog"))
			ft_fog = 1;
		if (!strcmp (ri.Cmd_Argv (i), "mix"))
			mix = 1;
	}
	Com_sprintf (path, sizeof (path), "%s_index.txt", ft_prefix);
	ft_index = fopen (path, "wb");
	if (!ft_index)
	{
		ri.Con_Printf (PRINT_ALL, "r_fxtest: can't write %s\n", path);
		return;
	}
	ft_mosaic = (byte *)calloc (1, FT_COLS * FT_W * ((FT_MAXTILES + FT_COLS - 1) / FT_COLS) * FT_H * 3);
	ft_ntiles = ft_nmosaic = ft_nsp = ft_broken = 0;
	memcpy (saved_heads, spr_lists, sizeof (saved_heads));
	memset (spr_lists, 0, sizeof (spr_lists));
	reftime = 100.0f;
	refclock = reftime;

	if (!mix)
	{
		// every type with an image of its own, and the light-flare types the client spawns (11, 13, 14, 15: no case in the image switch)
		for (k = 0; k < 256; k++)
		{
			if (spr_images[k] == r_notexture && k != 11 && k != 13 && k != 14 && k != 15 && k != 0x79 && k != 0x7b)
				continue;
			Com_sprintf (path, sizeof (path), "sfx type 0x%02x (%s): plain far flip additive colour flare surface upright depthhack closecull alpha.3 gravity",
				k, spr_images[k] ? spr_images[k]->name : "-");
			FT_Group (path);
			FT_TypeCases (k);
		}
		{
			// self-check of the lag trace's projected-pixel estimate: a 24 x 24 quad facing the view 64 units ahead covers 18 x 18 = 324
			// pixels of a 96 x 96 tile at 90 degrees; half of it moved behind the near plane, about half that
			float	q[4][3];
			int		c;

			FT_Begin (0);
			for (c = 0; c < 4; c++)
			{
				VectorMA (ft_center, (c == 0 || c == 1) ? -12.0f : 12.0f, vright, q[c]);
				VectorMA (q[c], (c == 0 || c == 3) ? -12.0f : 12.0f, vup, q[c]);
			}
			ri.Con_Printf (PRINT_ALL, "r_fxtest: pixel estimate of a 24 x 24 quad at 64 units: %.1f (expected 324)\n", FXS_Pixels (q[0], sizeof (q[0])));
			for (c = 0; c < 4; c++)
				VectorMA (q[c], (c < 2) ? -64.0f : 0.0f, vpn, q[c]);
			ri.Con_Printf (PRINT_ALL, "r_fxtest: the same with its left edge at the eye: %.1f\n", FXS_Pixels (q[0], sizeof (q[0])));
			qglDisable (GL_SCISSOR_TEST);
		}
		FT_Group ("fade quads 0x78 / 0x79 / 0x7b, 5 ages each");
		FT_Ages (0x78, 5, 4, 0);
		FT_Ages (0x79, 5, 4, 0);
		FT_Ages (0x7b, 5, 4, 0);
		FT_Group ("sprite sheets 0x6e / 0x6f / 0x74, 16 ages each; then 0x74 with ALPHA_IS_FRAME");
		FT_Ages (0x6e, 16, 3, 0);
		FT_Ages (0x6f, 16, 3, 0);
		FT_Ages (0x74, 16, 3, 0);
		FT_Ages (0x74, 8, 3, SFX_FLAG_ALPHA_IS_FRAME);
		FT_Group ("particles kp_type 0 5 7 8 50 51 52 x alpha 1 .8 .5 .3 .1 (inherited blend alternates)");
		{
			static const int	pt[] = { 0, 5, 7, 8, 50, 51, 52 };
			static const float	pa[] = { 1, 0.8f, 0.5f, 0.3f, 0.1f };
			int		a, t;

			for (t = 0; t < 7; t++)
				for (a = 0; a < 5; a++)
					FT_Particles (pt[t], 0, pa[a], (t + a) & 1);
		}
		FT_Group ("weather kp_type 0 0x15 0x7c x alpha 1 .5 .2");
		{
			static const int	wt[] = { 0, 0x15, 0x7c };
			static const float	wa[] = { 1, 0.5f, 0.2f };
			int		a, t;

			memset (&ft_ent, 0, sizeof (ft_ent));
			VectorSet (ft_ent.angles, 0, 30, 0);
			currententity = &ft_ent;		// the weather quads take their orientation from the last entity drawn
			for (t = 0; t < 3; t++)
				for (a = 0; a < 3; a++)
					FT_Particles (wt[t], 1, wa[a], a & 1);
		}
		FT_Group ("spawned surface sprites 0x7a / 0x01, normal then 3 angles");
		{
			void	(*saved_hook) (int, int, vec3_t, vec3_t, int, float, float, float, float, float, float, float, float) = rm_sprite_hook;
			int		wrong;

			rm_sprite_hook = NULL;
			wrong = FT_SpawnedSurface (0x7a) + FT_SpawnedSurface (0x01);
			rm_sprite_hook = saved_hook;
			ri.Con_Printf (PRINT_ALL, "r_fxtest: spawned surface sprite axes: %s\n", wrong ? "WRONG" : "ok");
		}
		FT_Group ("beams (alpha, width, colour, inherited blend); sprite models (plain, translucent, facing, facingup); muzzle (4 types, left hand)");
		FT_Beam (1, 4, 0xd0, 0);
		FT_Beam (0.5f, 8, 0x70, 1);
		FT_Beam (0.3f, 2, 0xf0, 0);
		FT_SpriteModel (0, 1);
		FT_SpriteModel (RF_TRANSLUCENT, 0.5f);
		FT_SpriteModel (RF_FACING, 1);
		FT_SpriteModel (RF_FACINGUP | RF_TRANSLUCENT, 0.7f);
		FT_Muzzle (0x65, 0.9f, 0);
		FT_Muzzle (0x66, 0.6f, 0);
		FT_Muzzle (100, 1, 0);
		FT_Muzzle (0x50, 0.8f, 1);
	}
	else
	{
		FT_Group ("mixed lists: head decides, colour latch, depth hack, then particles and the muzzle flash (frame order)");
		for (k = 0; k < 20; k++)
			FT_Mix (k);
	}
	FT_FlushMosaic ();
	fclose (ft_index);
	free (ft_mosaic);
	ft_mosaic = NULL;

	memcpy (spr_lists, saved_heads, sizeof (saved_heads));
	r_newrefdef = saved_rd;
	view_flash = saved_muzzle;
	currententity = saved_ent;
	currentmodel = saved_model;
	reftime = saved_reftime;
	refclock = saved_refclock;
	gldepthmin = saved_dmin;
	gldepthmax = saved_dmax;
	qglDepthRange (gldepthmin, gldepthmax);
	qglDisable (GL_SCISSOR_TEST);
	qglDisable (GL_FOG);
	R_SetGL2D ();
	ri.Con_Printf (PRINT_ALL, "r_fxtest: %d pictures %s_NNN.tga%s%s%s\n", ft_nmosaic, ft_prefix, ft_fog ? " (fog)" : "", mix ? " (mix)" : "",
		ft_broken ? " -- WARNING: a test sprite was unlinked" : "");
}

void FXT_Init (void)
{
	ri.Cmd_AddCommand ("r_fxtest", FxTest_f);
}

void FXT_Shutdown (void)
{
	ri.Cmd_RemoveCommand ("r_fxtest");
}
