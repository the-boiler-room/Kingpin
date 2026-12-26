/*
gl_sprfx.c -- effect sprites: spawning, ageing, blending and drawing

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
#include "gl_vr.h"
#include <xmmintrin.h>	// _mm_prefetch

/*
 * SFX sprites come from blocks of SFX_POOL_BLOCK instead of one malloc each, through a LIFO free list,
 * so a type's list (newest first) sits in a few contiguous blocks and the per-frame walk stays in cache.
 * Blocks are kept until SPR_Shutdown (bounded by the peak sprite count); the first sprite of each block links the
 * blocks and is never handed out.
 */
#define SFX_POOL_BLOCK	4096
static spr_t	*sfx_free_list;
static spr_t	*sfx_blocks;
static double	spr_vr_eye0_clock = -1.0;	// refclock sampled on VR Eye 0 so Eye 1 releases SFX_HELD_LIFE once
static int	spr_vr_eye0_moved = 0;

static spr_t *SFX_Alloc (void)
{
	spr_t	*sp;

	if (!sfx_free_list)
	{
		spr_t	*block = (spr_t *)malloc (SFX_POOL_BLOCK * sizeof(spr_t));
		int			i;

		if (!block)
			return NULL;
		block[0].next = sfx_blocks;
		sfx_blocks = block;
		for (i = SFX_POOL_BLOCK - 1; i >= 1; i--)
		{
			block[i].next = sfx_free_list;
			sfx_free_list = &block[i];
		}
	}
	sp = sfx_free_list;
	sfx_free_list = sp->next;
	return sp;
}


// the image of each sprite type; types not listed draw with r_notexture
static const struct
{
	int			type;
	char		*name;
	imagetype_t	kind;
} sfx_type_images[] =
{
	{ 0x00, "sprites/blood1.tga", it_skin },
	{ 0x01, "sprites/bullet1.tga", it_skin },
	{ 0x02, "sprites/ripple.tga", it_skin },
	{ 0x05, "sprites/bld_pl.tga", it_skin },
	{ 0x06, "sprites/bld_spt.tga", it_skin },
	{ 0x07, "sprites/bld_dr.tga", it_skin },
	{ 0x08, "sprites/smoke_sm.tga", it_skin },
	{ 0x09, "sprites/fire.tga", it_skin },
	{ 0x10, "sprites/fire.tga", it_skin },
	{ 0x0a, "sprites/corona.tga", it_skin },
	{ 0x11, "sprites/corona_a.tga", it_skin },
	{ 0x12, "sprites/corona_r.tga", it_skin },
	{ 0x13, "sprites/corona_g.tga", it_skin },
	{ 0x14, "sprites/corona_b.tga", it_skin },
	{ 0x15, "sprites/rain.tga", it_skin },
	{ 0x16, "sprites/smoke_sm_r.tga", it_skin },
	{ 0x17, "sprites/sniper1c.tga", it_skin },
	{ 0x18, "sprites/sniper2.tga", it_skin },
	{ 0x19, "sprites/ripple.tga", it_skin },
	{ 0x47, "sprites/blood/blood1.tga", it_skin },
	{ 0x48, "sprites/blood/blood1b.tga", it_skin },
	{ 0x49, "sprites/blood/blood1c.tga", it_skin },
	{ 0x4a, "sprites/blood/blood1d.tga", it_skin },
	{ 0x4b, "sprites/blood/blood1e.tga", it_skin },
	{ 0x4c, "sprites/blood/blood1f.tga", it_skin },
	{ 0x4d, "sprites/blood/blood1g.tga", it_skin },
	{ 0x4e, "sprites/blood/blood1h.tga", it_skin },
	{ 0x4f, "sprites/blood/blood1i.tga", it_skin },
	{ 0x50, "sprites/muzz3.tga", it_skin },
	{ 0x67, "sprites/muzz3.tga", it_skin },
	{ 0x64, "sprites/muzzhmg.tga", it_skin },
	{ 0x65, "sprites/muzz1.tga", it_skin },
	{ 0x66, "sprites/muzz2.tga", it_skin },
	{ 0x68, "sprites/muzz4.tga", it_skin },
	{ 0x6a, "sprites/muzz1a.tga", it_skin },
	{ 0x6b, "sprites/muzz2a.tga", it_skin },
	{ 0x6c, "sprites/muzz2b.tga", it_skin },
	{ 0x6e, "sprites/explode/explode1.tga", it_sky },
	{ 0x6f, "sprites/explode/explode2.tga", it_sky },
	{ 0x74, "sprites/smoke/smokeanim1.tga", it_sky },
	{ 0x78, "sprites/fthrow1.tga", it_skin },
	{ 0x7a, "sprites/fthrow_blue4.tga", it_skin },
	{ 0x7c, "sprites/splash1.tga", it_skin },
	{ 0x7d, "sprites/splash2.tga", it_skin },
	{ 0x7e, "sprites/splash3.tga", it_skin },
	{ 0x7f, "sprites/splash4.tga", it_skin },
	{ 0x80, "sprites/firewall.tga", it_skin },
};

// r_modeltest (gl_rmtest.c) records the calls instead of spawning
void (*rm_sprite_hook) (int type, int flags, vec3_t origin, vec3_t dir, int extra, float life, float alpha_start, float alpha_end, float fade_time, float width_start, float width_end, float height_start, float height_end);

#define SFX_HELD_LIFE	0.01f		// a sprite with this life is held: it neither ages out nor fades


// the flame-thrower and explosion types that keep ageing while r_sfx_pause holds the others
static qboolean SFX_PauseExempt (int type)
{
	return type == 0x78 || type == 0x79 || type == 0x6e || type == 0x6f;
}


// sprite effects: the live sprites and the images they draw with
spr_t	*spr_lists[MAX_SPR_TYPES];		// live sprites, one list per type
image_t		*spr_images[MAX_SPR_TYPES];	// image of each sprite / particle type

// KPX procedural fallback textures (owned here, freed in SPR_Shutdown, independent of gltextures[])
static image_t	spr_proc_dollar;
static image_t	spr_proc_puff;

static qboolean SPR_IsBloodType (int type)
{
	return type == 0x00 || type == 0x05 || type == 0x06 || type == 0x07
		|| (type >= 0x47 && type <= 0x4f);
}

static image_t *SPR_EnsureProcPuff (void)
{
	byte	pix[64 * 64 * 4];
	int		x, y;

	if (spr_proc_puff.texnum)
	{
		spr_proc_puff.registration_sequence = registration_sequence;
		return &spr_proc_puff;
	}

	for (y = 0; y < 64; y++)
	{
		float ny = ((float)y + 0.5f) / 32.0f - 1.0f;
		for (x = 0; x < 64; x++)
		{
			float nx = ((float)x + 0.5f) / 32.0f - 1.0f;
			float r = sqrtf (nx * nx + ny * ny);
			float a = 0.0f;
			int idx = (y * 64 + x) * 4;

			if (r < 1.0f)
			{
				/* Soft cloudy radial puff with subtle organic wispiness */
				float ang = atan2f (ny, nx);
				float wisp = 1.0f + 0.09f * sinf (ang * 3.0f + 0.7f) + 0.06f * cosf (ang * 5.0f - 1.1f);
				float t = 1.0f - r / wisp;
				if (t < 0.0f) t = 0.0f;
				if (t > 1.0f) t = 1.0f;
				a = t * t * (3.0f - 2.0f * t);
			}
			pix[idx + 0] = 242;
			pix[idx + 1] = 236;
			pix[idx + 2] = 224;
			pix[idx + 3] = (byte)(a * 255.0f + 0.5f);
		}
	}

	{
		GLuint tid = 0;
		qglGenTextures (1, &tid);
		spr_proc_puff.texnum = (int)tid;
	}
	Com_sprintf (spr_proc_puff.name, sizeof(spr_proc_puff.name), "*kpx_armor_puff");
	spr_proc_puff.type = it_skin;
	spr_proc_puff.width = spr_proc_puff.upload_width = 64;
	spr_proc_puff.height = spr_proc_puff.upload_height = 64;
	spr_proc_puff.has_alpha = true;
	spr_proc_puff.sl = spr_proc_puff.tl = 0.0f;
	spr_proc_puff.sh = spr_proc_puff.th = 1.0f;
	spr_proc_puff.registration_sequence = registration_sequence;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)spr_proc_puff.texnum);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /* GL_CLAMP_TO_EDGE */);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F /* GL_CLAMP_TO_EDGE */);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
	gl_state.currenttextures[0] = -1;
	return &spr_proc_puff;
}

static image_t *SPR_EnsureProcDollar (void)
{
	byte	pix[64 * 32 * 4];
	int		x, y;

	if (spr_proc_dollar.texnum)
	{
		spr_proc_dollar.registration_sequence = registration_sequence;
		return &spr_proc_dollar;
	}

	for (y = 0; y < 32; y++)
	{
		for (x = 0; x < 64; x++)
		{
			int idx = (y * 64 + x) * 4;
			int r, g, b, a = 255;

			/* 1px transparent outer anti-alias edge so fluttering bills stay crisp */
			if (x == 0 || x == 63 || y == 0 || y == 31)
			{
				r = 168; g = 186; b = 150; a = 0;
			}
			else if (x == 1 || x == 62 || y == 1 || y == 30)
			{
				/* Pale parchment margin */
				r = 212; g = 218; b = 192;
			}
			else if (x <= 4 || x >= 59 || y <= 4 || y >= 27)
			{
				/* Dark engraved green border frame */
				int chk = ((x + y) & 1);
				r = chk ? 38 : 54;
				g = chk ? 86 : 108;
				b = chk ? 46 : 58;
			}
			else
			{
				/* Paper green interior with fine horizontal guilloche lines */
				float dx = ((float)x - 31.5f) / 10.5f;
				float dy = ((float)y - 15.5f) / 9.0f;
				float oval = dx * dx + dy * dy;
				int line = (y & 1) ? -8 : 8;

				r = 148 + line;
				g = 178 + line;
				b = 132 + line;

				/* Inner hairline frame */
				if (x == 6 || x == 57 || y == 6 || y == 25)
				{
					r = 66; g = 112; b = 68;
				}
				/* Corner denomination ovals */
				if ((x >= 7 && x <= 12 && (y >= 7 && y <= 11 || y >= 20 && y <= 24))
					|| (x >= 51 && x <= 56 && (y >= 7 && y <= 11 || y >= 20 && y <= 24)))
				{
					r = 46; g = 92; b = 52;
				}
				/* Central engraved portrait oval medallion */
				if (oval <= 1.0f)
				{
					if (oval >= 0.72f)
					{
						/* Dark oval ring */
						r = 42; g = 86; b = 48;
					}
					else
					{
						/* Portrait silhouette + highlight */
						float hd = ((float)x - 31.5f) / 4.2f;
						float hy = ((float)y - 13.5f) / 4.5f;
						float bd = ((float)x - 31.5f) / 7.0f;
						float by = ((float)y - 21.0f) / 5.0f;
						if (hd * hd + hy * hy < 1.0f || bd * bd + by * by < 1.0f)
						{
							r = 62; g = 96; b = 62;
						}
						else
						{
							r = 186; g = 204; b = 168;
						}
					}
				}
				/* Left & right treasury seal accents */
				{
					float s1 = ((float)x - 16.5f) * ((float)x - 16.5f) + ((float)y - 16.0f) * ((float)y - 16.0f);
					float s2 = ((float)x - 46.5f) * ((float)x - 46.5f) + ((float)y - 16.0f) * ((float)y - 16.0f);
					if (s1 < 12.0f || s2 < 12.0f)
					{
						r = 56; g = 118; b = 64;
					}
				}
			}

			pix[idx + 0] = (byte)r;
			pix[idx + 1] = (byte)g;
			pix[idx + 2] = (byte)b;
			pix[idx + 3] = (byte)a;
		}
	}

	{
		GLuint tid = 0;
		qglGenTextures (1, &tid);
		spr_proc_dollar.texnum = (int)tid;
	}
	Com_sprintf (spr_proc_dollar.name, sizeof(spr_proc_dollar.name), "*kpx_dollar");
	spr_proc_dollar.type = it_skin;
	spr_proc_dollar.width = spr_proc_dollar.upload_width = 64;
	spr_proc_dollar.height = spr_proc_dollar.upload_height = 32;
	spr_proc_dollar.has_alpha = true;
	spr_proc_dollar.sl = spr_proc_dollar.tl = 0.0f;
	spr_proc_dollar.sh = spr_proc_dollar.th = 1.0f;
	spr_proc_dollar.registration_sequence = registration_sequence;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)spr_proc_dollar.texnum);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /* GL_CLAMP_TO_EDGE */);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F /* GL_CLAMP_TO_EDGE */);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
	gl_state.currenttextures[0] = -1;
	return &spr_proc_dollar;
}

// unlinks a sprite from its type's list and puts it back in the pool
void SPR_Free (spr_t *sprite)
{
	if (sprite->prev)
		sprite->prev->next = sprite->next;
	else
		spr_lists[sprite->type] = sprite->next;
	if (sprite->next)
		sprite->next->prev = sprite->prev;

	sprite->next = sfx_free_list;
	sfx_free_list = sprite;
}

/*
=================
SPR_Init

Every live sprite goes, then each type gets its image (r_notexture when it has none) and the effect properties are
resolved against the new images.
=================
*/
void SPR_Init (void)
{
	int		type, entry;

	for (type = 0; type < MAX_SPR_TYPES; type++)
		while (spr_lists[type])
			SPR_Free (spr_lists[type]);

	for (type = 0; type < MAX_SPR_TYPES; type++)
		spr_images[type] = NULL;

	for (entry = 0; entry < (int)(sizeof (sfx_type_images) / sizeof (sfx_type_images[0])); entry++)
		spr_images[sfx_type_images[entry].type] = GL_FindImage (sfx_type_images[entry].name, sfx_type_images[entry].kind);

	/* KPX: KP_SPR_DOLLAR (0x1A) — sprites/dollar.tga -> retail Pak0 pics/h_money.tga -> procedural bill
	 * (Do NOT fall back to models/props/cash/cash.tga, which is an opaque white square skin for a 3D cash roll.) */
	{
		char	path_buf[MAX_QPATH];
		image_t	*img;

		strcpy (path_buf, "sprites/dollar.tga");
		img = GL_FindImage (path_buf, it_skin);
		if (!img)
		{
			strcpy (path_buf, "pics/h_money.tga");
			img = GL_FindImage (path_buf, it_pic);
		}
		if (!img)
			img = SPR_EnsureProcDollar ();
		spr_images[KP_SPR_DOLLAR] = img;
	}

	/* KPX: KP_SPR_ARMOR_PUFF (0x1B) — sprites/smoke_sm.tga -> procedural soft puff */
	{
		image_t *img = spr_images[0x08];
		if (!img)
		{
			char path_buf[MAX_QPATH];
			strcpy (path_buf, "sprites/smoke_sm.tga");
			img = GL_FindImage (path_buf, it_skin);
		}
		if (!img)
			img = SPR_EnsureProcPuff ();
		spr_images[KP_SPR_ARMOR_PUFF] = img;
	}

	for (type = 0; type < MAX_SPR_TYPES; type++)
		if (!spr_images[type])
			spr_images[type] = r_notexture;

	spr_vr_eye0_clock = -1.0;
	spr_vr_eye0_moved = 0;
	FX_ResolveEffects ();
}

// GL_FreeImages: drop all live sprites and cached sprite image pointers into gltextures[]
void SPR_ClearImages (void)
{
	int	type;

	for (type = 0; type < MAX_SPR_TYPES; type++)
	{
		while (spr_lists[type])
			SPR_Free (spr_lists[type]);
		spr_images[type] = NULL;
	}
	view_flash.image = NULL;
	view_flash.active = 0;
}

// R_Shutdown: every sprite and the pool's blocks go
void SPR_Shutdown (void)
{
	spr_t	*next;

	memset (spr_lists, 0, sizeof (spr_lists));
	for ( ; sfx_blocks; sfx_blocks = next)
	{
		next = sfx_blocks->next;
		free (sfx_blocks);
	}
	sfx_free_list = NULL;

	if (spr_proc_dollar.texnum)
	{
		GLuint tid = (GLuint)spr_proc_dollar.texnum;
		qglDeleteTextures (1, &tid);
	}
	memset (&spr_proc_dollar, 0, sizeof(spr_proc_dollar));

	if (spr_proc_puff.texnum)
	{
		GLuint tid = (GLuint)spr_proc_puff.texnum;
		qglDeleteTextures (1, &tid);
	}
	memset (&spr_proc_puff, 0, sizeof(spr_proc_puff));
}
/*
=================
SPR_Spawn

A new sprite at the head of its type's list. Surface marks (decals) of the same type that are still alive and close
enough suppress the new one; bullet holes and blood decals are capped (the oldest live one is told to die).
=================
*/
void SPR_Spawn (int type, int flags, vec3_t origin, vec3_t dir, int extra, float life, float alpha_start, float alpha_end, float fade_time, float width_start, float width_end, float height_start, float height_end)
{
	spr_t	*sprite;

	if (rm_sprite_hook)
	{
		rm_sprite_hook (type, flags, origin, dir, extra, life, alpha_start, alpha_end, fade_time, width_start, width_end, height_start, height_end);
		return;
	}
	FXD_Spawn (type, flags, origin, dir, extra, life, alpha_start, alpha_end, fade_time, width_start, width_end, height_start, height_end);

	if ((unsigned)type >= MAX_SPR_TYPES)
		return;

	if ((flags & SFX_FLAG_SURFACE_EFFECT) && width_start > 2
		&& type != 0x7a && type != 0x17 && type != 0x18 && type != 0x19 && type != 0x78 && type != KP_SPR_DOLLAR)
	{
		spr_t	*oldest = NULL;
		int			count = 0;
		vec3_t		offset;

		for (sprite = spr_lists[type]; sprite; sprite = sprite->next)
		{
			if (!(sprite->flags & SFX_FLAG_SURFACE_EFFECT))
				continue;
			if (type == 0 || type == 1)
			{
				count++;
				if (sprite->life != 0)
					oldest = sprite;
			}
			if (sprite->life > SFX_HELD_LIFE)
			{
				VectorSubtract (sprite->origin, origin, offset);
				if (VectorLength (offset) < (width_start + sprite->size) * 0.125f)
					return;		// one is already there
			}
		}

		if (oldest && ((type == 1 && count >= 200) || (type == 0 && count >= 400)))
			oldest->life = 0;
	}

	sprite = SFX_Alloc ();
	if (!sprite)
		return;

	sprite->image = spr_images[type];
	sprite->type = type;
	sprite->flags = flags;
	VectorCopy (origin, sprite->origin);
	VectorCopy (dir, sprite->dir);
	sprite->fallspeed = 0;
	sprite->starttime = reftime;
	sprite->lasttime = refclock;
	sprite->age = 0;
	sprite->flip = 0;

	if (flags & SFX_FLAG_SURFACE_EFFECT)
	{
		if (!(flags & SFX_FLAG_VEL_IS_ANGLES))
		{
			vec3_t	normal_angles;

			// dir is the surface normal
			vectoangles (dir, normal_angles);
			AngleVectors (normal_angles, NULL, sprite->right, sprite->up);
		}
		else
		{
			// dir is a set of angles: the quad lies in the plane of
			// their forward and right directions
			AngleVectors (dir, sprite->right, sprite->up, NULL);
			VectorClear (sprite->dir);
		}
	}

	if (life == SFX_HELD_LIFE)
	{
		if (alpha_end > alpha_start)
			alpha_start = alpha_end;
		else
			alpha_end = alpha_start;
	}
	else if (fx_props[type].differs & FXD_LIFETIME)
		life *= fx_props[type].lifetime;

	sprite->life = life;
	sprite->size0 = alpha_start;
	sprite->size1 = alpha_end;
	sprite->a9 = fade_time;
	sprite->size = width_start;
	sprite->a11 = width_end;
	sprite->a12 = height_start;
	sprite->a13 = height_end;
	sprite->leaf = NULL;
	sprite->leafseq = 0;
	sprite->lit_valid = 0;
	VectorSet (sprite->lit_rgb, 1.0f, 1.0f, 1.0f);
	sprite->ent_tinted = 0;
	VectorSet (sprite->ent_tint, 1.0f, 1.0f, 1.0f);
	if (!(flags & (SFX_FLAG_VEL_IS_COLOR_MODULATION | SFX_FLAG_LIGHTFLARE)))
	{
		int is_fire = (type == 9 || type == 0x10 || type == 0x80) ? 1 : 0;
		int is_smoke = (type == 8 || type == 0x16) ? 1 : 0;

		if ((is_fire || is_smoke) && R_EntColor_ForEmitter (origin, is_fire, sprite->ent_tint))
			sprite->ent_tinted = 1;
	}
	sprite->rnd = (flags & SFX_FLAG_NO_FLIP) ? 0 : (Q_rand () & 1);

	sprite->prev = NULL;
	sprite->next = spr_lists[type];
	if (sprite->next)
		sprite->next->prev = sprite;
	spr_lists[type] = sprite;
}

static int	spr_depthhack;		// the depth range is narrowed for DEPTHHACK sprites in this pass

/*
=================
SPR_DrawOne

Advances one sprite by the frame time and draws it as a quad facing the view (or lying on its surface), or removes it
once its life is over. The caller binds the texture and chooses the blend function.
=================
*/
void SPR_DrawOne (spr_t *sprite)
{
	const fx_props_t	*props = &fx_props[sprite->type];
	int			differs = props->differs;
	int			type = sprite->type;
	int			paused = r_sfx_pause->value != 0;
	int			vr_eye = GL_VR_EyeIndex ();
	int			flip_s, flip_t, plane;
	float		elapsed, life_frac, width, height, alpha, alpha_scale, frame_life, distance;
	float		color[4];
	float		*right, *up;
	vec3_t		center, to_view, corner_bl, corner_tl, corner_tr, corner_br;
	vec3_t		bill_right, bill_up;
	static vec3_t	upright = { 0, 0, 1 };

	PROF_COUNT (PROFC_SPRITES_VISITED, 1);

	// time and expiry: in stereo VR, advance/expire sprites once on Eye 0 and draw the exact same state on Eye 1.
	// Deferring the SFX_HELD_LIFE -> 0 release until Eye 1 prevents Eye 1's frozen clock (elapsed == 0) from
	// resurrecting dying lightflares forever and stacking additive corona quads every frame.
	if (vr_eye <= 0)
	{
		elapsed = R_ClockSince (sprite->lasttime);
		if (sprite->life == 0)
		{
			if (elapsed == 0 || (paused && !SFX_PauseExempt (type)))
				sprite->life = SFX_HELD_LIFE;
		}
		sprite->lasttime = refclock;

		if (!paused)
			sprite->age += elapsed;
		else if (elapsed != 0 && (SFX_PauseExempt (type) || type == 0x7b))
			sprite->age += elapsed;

		if (sprite->starttime > reftime)
		{
			SPR_Free (sprite);
			return;
		}
		if (sprite->age >= sprite->life && sprite->life != SFX_HELD_LIFE)
		{
			SPR_Free (sprite);
			return;
		}
	}
	else
	{
		elapsed = 0.0f;
		if (sprite->life == 0)
			return;
	}

	// size, position and colour
	life_frac = sprite->age / sprite->life;
	width = sprite->size + (sprite->a11 - sprite->size) * life_frac;
	height = sprite->a12 + (sprite->a13 - sprite->a12) * life_frac;
	if (type == KP_SPR_DOLLAR && sprite->image
		&& sprite->image->width > 0 && sprite->image->width == sprite->image->height)
	{
		/* Retail pics/h_money.tga is 32x32 with vertical alpha padding around the wavy dollar bill */
		height *= 1.35f;
	}
	if (differs & FXD_SIZE)
	{
		width *= props->size[0];
		height *= props->size[1];
	}
	if (differs & FXD_FLIP)
		sprite->rnd = 0;

	if (type == 5 && reftime - sprite->starttime < 4)
	{
		// the blood plop grows over four seconds (from the next update on)
		float	grow = 12 * (reftime - sprite->starttime);

		sprite->size = sprite->a11 = sprite->a12 = sprite->a13 = grow;
	}

	color[0] = color[1] = color[2] = color[3] = 1;
	if (sprite->flags & SFX_FLAG_VEL_IS_COLOR_MODULATION)
		VectorCopy (sprite->dir, color);
	else if (type == KP_SPR_ARMOR_PUFF)
	{
		/* Warm tan / off-white kevlar impact puff */
		color[0] = 0.85f;
		color[1] = 0.78f;
		color[2] = 0.68f;
	}
	if (sprite->ent_tinted)
	{
		color[0] *= sprite->ent_tint[0];
		color[1] *= sprite->ent_tint[1];
		color[2] *= sprite->ent_tint[2];
	}

	if (sprite->flags & SFX_FLAG_LIGHTFLARE)
	{
		VectorCopy (sprite->origin, center);
		if (sprite->dir[0] + sprite->dir[1] + sprite->dir[2] > 0.01f)
			VectorCopy (sprite->dir, color);
	}
	else if (sprite->flags & SFX_FLAG_SURFACE_EFFECT)
		VectorCopy (sprite->origin, center);
	else if (type == KP_SPR_DOLLAR)
		/* Airborne dollar bills pass smooth roll-tilt angle in dir[0]; position is driven client-side */
		VectorCopy (sprite->origin, center);
	else
	{
		VectorMA (sprite->origin, sprite->age, sprite->dir, center);
		if (sprite->flags & SFX_FLAG_GRAVITY)
		{
			sprite->fallspeed += elapsed * 100;
			center[2] -= sprite->fallspeed * sprite->age;
		}
	}

	alpha_scale = 1;
	if (differs & (FXD_COLOR | FXD_ALPHA))
	{
		FX_PropsRGBA (props, color);
		alpha_scale = color[3];
	}

	// opacity
	if (sprite->a9 == 0)
		alpha = sprite->size0 + (sprite->size1 - sprite->size0) * sprite->age / sprite->life;
	else
	{
		float		fade = (float)fabs (sprite->a9);
		qboolean	past_life = fade > sprite->life;

		if (past_life)
			fade -= sprite->life;
		if (sprite->age > fade)
			alpha = sprite->size0 + (sprite->size1 - sprite->size0) * (sprite->age - fade) / (sprite->life - fade);
		else if (sprite->a9 > 0 && !(sprite->flags & SFX_FLAG_SURFACE_EFFECT))
			alpha = sprite->size0 * sprite->age / fade;		// fading in
		else
		{
			if (past_life)
				return;
			alpha = sprite->size0;
		}
	}

	// a held sprite is released again as soon as time moves (and held again on the next pass while paused)
	frame_life = sprite->life;
	if (vr_eye < 0)
	{
		if (elapsed != 0 && sprite->life == SFX_HELD_LIFE)
			sprite->life = 0;
	}
	else if (vr_eye > 0)
	{
		if (spr_vr_eye0_moved && sprite->life == SFX_HELD_LIFE)
			sprite->life = 0;
	}

	if (alpha > 1)
		alpha = 1;
	if (alpha <= 0)
		return;

	if (differs & (FXD_ALPHA | FXD_FADENEAR | FXD_FADEFAR))
	{
		alpha *= alpha_scale;
		VectorSubtract (center, r_newrefdef.vieworg, to_view);
		distance = VectorLength (to_view);
		if (props->fade_near == FXN_RANGE)
		{
			if (distance <= props->near_d[0])
				return;
			if (distance < props->near_d[1])
				alpha *= (distance - props->near_d[0]) / (props->near_d[1] - props->near_d[0]);
		}
		if (props->fade_far == FXN_RANGE)
		{
			if (distance >= props->far_d[1])
				return;
			if (distance > props->far_d[0])
				alpha *= (props->far_d[1] - distance) / (props->far_d[1] - props->far_d[0]);
		}
		if (alpha <= 0)
			return;
	}

	if ((sprite->flags & SFX_FLAG_CLOSE_CULL) && !(differs & FXD_FADENEAR))
	{
		VectorSubtract (center, r_newrefdef.vieworg, to_view);
		distance = VectorLength (to_view);
		if (distance < 32 || distance < width + 32)
			return;
	}

	// orientation
	if (sprite->flags & SFX_FLAG_SURFACE_EFFECT)
	{
		right = sprite->right;
		up = sprite->up;
	}
	else if (type == KP_SPR_DOLLAR && sprite->dir[0] != 0.0f)
	{
		/* Paper-like fluttering roll tilt synced with sinusoidal lateral sway */
		float	c = cosf (sprite->dir[0]);
		float	s = sinf (sprite->dir[0]);

		VectorScale (vright, c, bill_right);
		VectorMA (bill_right, s, vup, bill_right);
		VectorScale (vup, c, bill_up);
		VectorMA (bill_up, -s, vright, bill_up);
		right = bill_right;
		up = bill_up;
	}
	else
	{
		right = vright;
		up = (sprite->flags & SFX_FLAG_UPRIGHT) ? upright : vup;
	}
	if (type >= 0x78 && type <= 0x7b)
		center[2] += height * 0.25f;

	// culling: the view frustum, then the PVS for fixed sprites
	for (plane = 0; plane < 4; plane++)
		if (DotProduct (center, frustum[plane].normal) - frustum[plane].dist < -((float)fabs (width) + (float)fabs (height)))
			return;

	if ((sprite->flags & (SFX_FLAG_SURFACE_EFFECT | SFX_FLAG_LIGHTFLARE)) && r_worldmodel && !(r_newrefdef.rdflags & RDF_NOWORLDMODEL))
	{
		if (sprite->leafseq != registration_sequence)
		{
			sprite->leaf = Mod_PointInLeaf (sprite->origin, r_worldmodel);
			sprite->leafseq = registration_sequence;
		}
		if (sprite->leaf && sprite->leaf->cluster != -1 && sprite->leaf->visframe != r_visframecount)
			return;
	}

	/* KPX world/dynamic/flashlight lighting for blood decals & puffs, armor puffs, and dollar bills */
	if ((kpx_blood_lighting && SPR_IsBloodType (type)) || type == KP_SPR_DOLLAR || type == KP_SPR_ARMOR_PUFF)
	{
		vec3_t		lit, surf_n;
		const float	*nptr = NULL;

		if (sprite->flags & SFX_FLAG_SURFACE_EFFECT)
		{
			if (!(sprite->flags & SFX_FLAG_VEL_IS_ANGLES)
				&& (sprite->dir[0] || sprite->dir[1] || sprite->dir[2]))
			{
				VectorCopy (sprite->dir, surf_n);
				VectorNormalize (surf_n);
				nptr = surf_n;
			}
			else
			{
				CrossProduct (sprite->up, sprite->right, surf_n);
				if (VectorNormalize (surf_n) > 0.01f)
					nptr = surf_n;
			}
			if (!sprite->lit_valid)
			{
				R_LightPointFXStatic (sprite->origin, nptr, sprite->lit_rgb);
				sprite->lit_valid = 1;
			}
			VectorCopy (sprite->lit_rgb, lit);
			R_LightPointFXDynamic (sprite->origin, nptr, lit);
			R_LightFXFinish (lit);
		}
		else
		{
			R_LightPointFX (center, NULL, lit);
		}
		color[0] *= lit[0];
		color[1] *= lit[1];
		color[2] *= lit[2];
	}

	PROF_COUNT (PROFC_SPRITES_DRAWN, 1);

	// depth hack: the sprite is drawn in the front part of the depth range
	if (((sprite->flags & SFX_FLAG_DEPTHHACK) != 0) != spr_depthhack)
	{
		spr_depthhack = !spr_depthhack;
		if (spr_depthhack)
			FX_DepthRange (gldepthmin, gldepthmin + 0.3 * (gldepthmax - gldepthmin));
		else
			FX_DepthRange (gldepthmin, gldepthmax);
		FX_PropsShade (props);
	}

	flip_s = sprite->rnd != 0;
	flip_t = sprite->flip != 0;

	// the four corners of the quad, from the bottom left round to the bottom right
	VectorMA (center, -height * 0.5f, up, corner_bl);
	VectorMA (corner_bl, -width * 0.5f, right, corner_bl);
	VectorMA (corner_bl, height, up, corner_tl);
	VectorMA (corner_tl, width, right, corner_tr);
	VectorMA (corner_tr, -height, up, corner_br);

	if (differs & FXD_FRAMES)
	{
		// a sheet of cols x rows frames
		int		cols = props->frames[0] > 0 ? props->frames[0] : 1;
		int		rows = props->frames[1] > 0 ? props->frames[1] : 1;
		int		cell;
		float	frame, cell_s, cell_t, cell_w = 1.0f / cols, cell_h = 1.0f / rows;

		if (sprite->flags & SFX_FLAG_ALPHA_IS_FRAME)
		{
			frame = alpha;
			alpha = 1;
		}
		else
			frame = sprite->age / frame_life;

		frame = frame * cols * rows;
		if (!(frame >= 0))
			frame = 0;
		else if (frame > cols * rows - 1)
			frame = (float)(cols * rows - 1);
		cell = (int)floor (frame);
		cell_s = (float)(cell % cols) / cols;
		cell_t = (float)(cell / cols) / rows;

		FX_Color4f (color[0], color[1], color[2], alpha);
		FX_BeginPrim (FXP_QUADIDX, FXV_F);
		FX_TexCoord2f (cell_s + flip_s * cell_w, cell_t + !flip_t * cell_h);
		FX_Vertex3fv (corner_bl);
		FX_TexCoord2f (cell_s + flip_s * cell_w, cell_t + flip_t * cell_h);
		FX_Vertex3fv (corner_tl);
		FX_TexCoord2f (cell_s + !flip_s * cell_w, cell_t + flip_t * cell_h);
		FX_Vertex3fv (corner_tr);
		FX_TexCoord2f (cell_s + !flip_s * cell_w, cell_t + !flip_t * cell_h);
		FX_Vertex3fv (corner_br);
		FX_EndPrim ();
		return;
	}

	if (type == 0x78 || type == 0x79 || type == 0x7b)
	{
		// flame: the far end of the quad fades out and shortens as the sprite fades
		float	shorten, tex_cut, shorten2, tex_cut2, far_alpha;
		vec3_t	corner;

		if (alpha > 0.5f)
			shorten = tex_cut = 0;
		else
		{
			shorten = (0.5f - alpha) * height;
			tex_cut = 0.5f - alpha;
		}
		shorten2 = shorten * 2;
		tex_cut2 = tex_cut * 2;
		far_alpha = (alpha - 0.5f) * 2;

		FX_BeginPrim (FXP_QUADIDX, FXV_F);

		VectorMA (center, shorten2 - height * 0.5f, up, corner);
		VectorMA (corner, -width * 0.5f, right, corner);
		FX_Color4f (color[0], color[1], color[2], far_alpha);
		FX_TexCoord2f ((float)flip_s, 1 - tex_cut2);
		FX_Vertex3fv (corner);

		VectorMA (center, height * 0.5f, up, corner);
		VectorMA (corner, -width * 0.5f, right, corner);
		FX_Color4f (color[0], color[1], color[2], alpha);
		FX_TexCoord2f ((float)flip_s, 0);
		FX_Vertex3fv (corner);

		VectorMA (corner, width, right, corner);
		FX_TexCoord2f ((float)!flip_s, 0);
		FX_Vertex3fv (corner);

		VectorMA (corner, shorten2 - height, up, corner);
		FX_Color4f (color[0], color[1], color[2], far_alpha);
		FX_TexCoord2f ((float)!flip_s, 1 - tex_cut2);
		FX_Vertex3fv (corner);

		FX_EndPrim ();
		return;
	}

	if (type == 0x6e || type == 0x6f || type == 0x74)
	{
		// explosion and smoke: 4 x 4 animation sheets
		float	frame, row, col;

		if (sprite->flags & SFX_FLAG_ALPHA_IS_FRAME)
		{
			frame = alpha;
			alpha = 1;
		}
		else
			frame = sprite->age / frame_life;

		row = (float)floor (frame * 4) * 0.25f;
		col = (float)fmod (floor (frame * 16), 4) * 0.25f;
		if (type == 0x6e && row > 0.7f && col > 0.4f)
			return;		// the last two cells of this sheet are empty

		FX_Color4f (color[0], color[1], color[2], alpha);
		FX_BeginPrim (FXP_QUADIDX, FXV_F);
		FX_TexCoord2f (col + flip_s * 0.25f, row + !flip_t * 0.25f);
		FX_Vertex3fv (corner_bl);
		FX_TexCoord2f (col + flip_s * 0.25f, row + flip_t * 0.25f);
		FX_Vertex3fv (corner_tl);
		FX_TexCoord2f (col + !flip_s * 0.25f, row + flip_t * 0.25f);
		FX_Vertex3fv (corner_tr);
		FX_TexCoord2f (col + !flip_s * 0.25f, row + !flip_t * 0.25f);
		FX_Vertex3fv (corner_br);
		FX_EndPrim ();
		return;
	}

	FX_Color4f (color[0], color[1], color[2], alpha);
	FX_BeginPrim (FXP_QUADIDX, FXV_F);
	FX_TexCoord2f ((float)flip_s, (float)!flip_t);
	FX_Vertex3fv (corner_bl);
	FX_TexCoord2f ((float)flip_s, (float)flip_t);
	FX_Vertex3fv (corner_tl);
	FX_TexCoord2f ((float)!flip_s, (float)flip_t);
	FX_Vertex3fv (corner_tr);
	FX_TexCoord2f ((float)!flip_s, (float)!flip_t);
	FX_Vertex3fv (corner_br);
	FX_EndPrim ();
}

// the blend function a sprite is drawn with
void SPR_SetBlend (spr_t *sprite)
{
	const fx_props_t	*props = &fx_props[sprite->type];
	int					type = sprite->type;

	if (props->differs & FXD_BLEND)
		FX_BlendFromProps (props, 0, 0);
	else if (type == 9 || type == 0x80 || type == 0x10 || type == 0x6e || type == 0x6f
		|| (sprite->flags & (SFX_FLAG_LIGHTFLARE | SFX_FLAG_ADDITIVE_BLEND)))
		FX_BlendFunc (GL_SRC_ALPHA, GL_ONE);
	else
		FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}







/*
=================
SPR_Count

The number of live sprites (r_speeds, and the engine's cl_stats through LogFields)
=================
*/
int SPR_Count (void)
{
	int		type, count = 0;
	spr_t	*sprite;

	for (type = 0; type < MAX_SPR_TYPES; type++)
		for (sprite = spr_lists[type]; sprite; sprite = sprite->next)
			count++;
	return count;
}

/*
=================
SPR_DrawAll

Every live sprite, type by type: one texture and blend function per type.
=================
*/
void SPR_DrawAll (void)
{
	int			type, masked = 0;
	int			vr_eye = GL_VR_EyeIndex ();
	spr_t	*sprite, *next_sprite;

	if (vr_eye == 0)
	{
		spr_vr_eye0_moved = (refclock != spr_vr_eye0_clock) ? 1 : 0;
		spr_vr_eye0_clock = refclock;
	}
	spr_depthhack = 0;
	if (fx_props_any & FXD_SOFT)
		FX_SoftCopy ();

	FX_Begin ("sfx");
	FX_Disable (GL_ALPHA_TEST);
	FX_Disable (GL_CULL_FACE);
	FX_DepthMask (0);
	FX_Enable (GL_BLEND);
	FX_TexEnv (GL_MODULATE);
	FX_ShadeModel (GL_SMOOTH);

	for (type = 0; type < MAX_SPR_TYPES; type++)
	{
		const fx_props_t	*props = &fx_props[type];

		sprite = spr_lists[type];
		if (!sprite)
			continue;

		FX_Bind (sprite->image ? sprite->image->texnum : r_notexture->texnum);
		SPR_SetBlend (sprite);
		FX_PropsShade (props);
		if (fx_mask_any)
		{
			FX_PropsMask (props);
			if ((props->differs & FXD_ALPHA) && props->alpha == FXA_MASK)
				masked = 1;
		}

		for ( ; sprite; sprite = next_sprite)
		{
			int		blended = 0;

			next_sprite = sprite->next;		// rendering may remove the sprite
#if defined(_MSC_VER) && _MSC_VER >= 1300
			if (next_sprite)
				_mm_prefetch ((const char *)next_sprite, _MM_HINT_T0);
#endif
			if (sprite->flags & SFX_FLAG_LIGHTFLARE)
				sprite->flags |= SFX_FLAG_DEPTHHACK;
			if ((sprite->flags & SFX_FLAG_VEL_IS_COLOR_MODULATION) && !(props->differs & FXD_BLEND))
			{
				FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
				blended = 1;
			}
			if (prof_enabled || fxd_on)
			{
				fxs_type = type;
				fxs_flare = (sprite->flags & SFX_FLAG_LIGHTFLARE) != 0;
				if (fxd_on)
					FXD_Visit (type);
			}

			SPR_DrawOne (sprite);

			if (blended && next_sprite)
			{
				FX_Color4f (1, 1, 1, 1);
				SPR_SetBlend (next_sprite);
			}
		}
	}

	fxs_type = -1;
	if (masked)
	{
		FX_Disable (GL_ALPHA_TEST);
		FX_AlphaFunc (GL_GREATER, 0.666f);
	}
	FX_DepthRange (gldepthmin, gldepthmax);
	FX_ShadeModel (GL_FLAT);
	FX_TexEnv (GL_REPLACE);
	FX_Disable (GL_BLEND);
	FX_Enable (GL_CULL_FACE);
	FX_DepthMask (1);
	FX_Color4f (1, 1, 1, 1);
	FX_End ();
}

// sprite-effect timers: the reftime at which each interval last elapsed (see R_DrawEntitiesOnList)
float	spr_tick_005;
float	spr_tick_010;
float	spr_tick_020;
float	spr_tick_050;
float	spr_tick_100;

// the intervals that elapsed this frame: 1 = 0.05 s, 2 = 0.1 s, 4 = 0.2 s, 8 = 0.5 s, 0x10 = 1 s
int		spr_ticks;
