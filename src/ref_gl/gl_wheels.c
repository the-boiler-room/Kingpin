/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wheels.c: Camera-facing world-space item respawn cooldown wheels (R2-A).
 * Renders a soft feathered dark circular backing (42% peak), an understated
 * weathered-brass progress spinner (30% opacity) behind the item, and the
 * authentic retail Pak0.pak item icon (65% opacity) billboarded in front at
 * ~50% of the 3D pickup's real world size.
 * Depth-tested, depth-write off, PVS & frustum culled.
 */
#include "gl_local.h"
#include "gl_fx.h"
#include "gl_wheels.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WHL_SEGMENTS		36
#define WHL_TWO_PI			6.28318530717958647692f
#define WHL_ICON_CACHE_MAX	64

typedef struct
{
	char	name[32];
	image_t	*img;
	float	su0, sv0, su1, sv1;		/* trimmed GPU UVs inside img->sl..sh / tl..th */
	float	aspect;					/* trim_w / trim_h */
	float	target_long_u;			/* ~50% of Kingpin's 3D pickup model extent in world units */
	int		regseq;
	qboolean	resolved;
} whl_icon_t;

typedef struct
{
	const rworldwheel_t	*w;
	const whl_icon_t	*icon;
	vec3_t				center;
	vec3_t				to_eye_dir;
	float				rad;
	float				dist_scale;
	float				icon_half_w;
	float				icon_half_h;
	float				alpha;
	float				progress;
} whl_vis_t;

static rworldwheel_t	whl_list[KP_MAX_WORLD_WHEELS];
static int				whl_count;
static int				whl_regseq;

static whl_icon_t		whl_icons[WHL_ICON_CACHE_MAX];
static int				whl_icon_count;
static int				whl_icon_regseq;

/*
 * Measured 3D MD2 world extents in Kingpin (models/pu_icon/*, models/weapons/g_*)
 * scaled to ~50% so each ghost icon matches half the size of its 3D world pickup.
 */
static float WHL_DefaultIconExtent (const char *name)
{
	static const struct { const char *name; float extent_u; } tbl[] = {
		/* Armor */
		{ "h_helmet_hvy",              11.5f },
		{ "h_helmet_lt",               10.5f },
		{ "h_chest_hvy",               15.5f },
		{ "h_chest_lt",                13.5f },
		{ "h_pants_hvy",               15.0f },
		{ "h_pants_lt",                14.5f },
		/* Health & Powerups */
		{ "h_lmed",                    11.2f },
		{ "h_smed",                     9.0f },
		{ "h_adrenaline",               9.5f },
		{ "h_pmed",                     9.5f },
		{ "h_backpack",                12.5f },
		{ "h_flashl",                   9.5f },
		{ "h_jetpack",                 14.0f },
		/* Weapons (50% of 45..59u 3D ground weapon models) */
		{ "h_bazooka",                 26.0f },
		{ "h_rlauncher",               26.0f },
		{ "h_tgun",                    28.5f },
		{ "h_shotgun",                 24.0f },
		{ "h_hmg",                     27.0f },
		{ "h_barmachinegun",           27.0f },
		{ "h_grenade_l",               27.0f },
		{ "h_glauncher",               27.0f },
		{ "h_flamethrower",            23.0f },
		{ "h_sniper",                  26.0f },
		{ "h_cbar",                    17.5f },
		{ "h_pistol",                  10.5f },
		{ "h_silencer",                11.5f },
		/* Weapon Mods */
		{ "h_pistol_mag",              10.5f },
		{ "h_pistol_rl",               10.5f },
		{ "h_pistol_rof",              10.5f },
		{ "h_heavymachinegun_cooling", 13.5f },
		/* Ammo */
		{ "h_missle",                  10.5f },
		{ "h_tclip",                   10.0f },
		{ "h_hmg_clip",                 9.5f },
		{ "h_shots",                    8.5f },
		{ "h_bullet",                   8.5f },
		{ "h_clip",                     8.5f },
		{ "h_grenade",                  9.0f },
		{ "h_ftank",                   10.5f }
	};
	int i;

	if (!name || !name[0])
		return 11.5f;

	for (i = 0; i < (int)(sizeof(tbl) / sizeof(tbl[0])); i++)
	{
		if (!Q_stricmp (name, tbl[i].name))
			return tbl[i].extent_u;
	}
	return 12.0f;
}

static const whl_icon_t *WHL_GetIcon (const char *icon_name)
{
	int			i;
	whl_icon_t	*slot;
	char		path[MAX_QPATH];
	image_t		*img;
	byte		*rgba = NULL;
	int			w = 0, h = 0;
	const char	*reason = NULL;
	float		u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
	int			trim_w = 1, trim_h = 1;

	if (!icon_name || !icon_name[0])
		return NULL;

	if (whl_icon_regseq != registration_sequence)
	{
		whl_icon_count = 0;
		whl_icon_regseq = registration_sequence;
	}

	for (i = 0; i < whl_icon_count; i++)
	{
		if (!Q_stricmp (whl_icons[i].name, icon_name))
			return whl_icons[i].img ? &whl_icons[i] : NULL;
	}

	if (whl_icon_count >= WHL_ICON_CACHE_MAX)
		return NULL;

	slot = &whl_icons[whl_icon_count++];
	memset (slot, 0, sizeof(*slot));
	strncpy (slot->name, icon_name, sizeof(slot->name) - 1);
	slot->name[sizeof(slot->name) - 1] = 0;
	slot->regseq = registration_sequence;
	slot->resolved = true;
	slot->target_long_u = WHL_DefaultIconExtent (icon_name);

	Com_sprintf (path, sizeof(path), "pics/%s.tga", icon_name);
	img = GL_FindImage (path, it_pic);
	if (!img || img == r_notexture)
	{
		slot->img = NULL;
		return NULL;
	}

	slot->img = img;
	trim_w = (img->width > 0) ? img->width : 1;
	trim_h = (img->height > 0) ? img->height : 1;

	/* Trim transparent margins once on load so every retail icon scales cleanly */
	rgba = GL_DecodePath (path, &w, &h, &reason);
	if (rgba && w > 0 && h > 0)
	{
		int x, y;
		int minx = w, miny = h, maxx = -1, maxy = -1;

		for (y = 0; y < h; y++)
		{
			const byte *row = rgba + (size_t)y * (size_t)w * 4u;
			for (x = 0; x < w; x++)
			{
				if (row[x * 4 + 3] > 16)
				{
					if (x < minx) minx = x;
					if (x > maxx) maxx = x;
					if (y < miny) miny = y;
					if (y > maxy) maxy = y;
				}
			}
		}
		free (rgba);

		if (maxx >= minx && maxy >= miny)
		{
			u0 = ((float)minx + 0.25f) / (float)w;
			v0 = ((float)miny + 0.25f) / (float)h;
			u1 = ((float)(maxx + 1) - 0.25f) / (float)w;
			v1 = ((float)(maxy + 1) - 0.25f) / (float)h;
			if (u0 < 0.0f) u0 = 0.0f;
			if (v0 < 0.0f) v0 = 0.0f;
			if (u1 > 1.0f) u1 = 1.0f;
			if (v1 > 1.0f) v1 = 1.0f;
			trim_w = maxx - minx + 1;
			trim_h = maxy - miny + 1;
		}
	}
	else if (rgba)
	{
		free (rgba);
	}

	slot->su0 = img->sl + (img->sh - img->sl) * u0;
	slot->sv0 = img->tl + (img->th - img->tl) * v0;
	slot->su1 = img->sl + (img->sh - img->sl) * u1;
	slot->sv1 = img->tl + (img->th - img->tl) * v1;
	slot->aspect = (trim_h > 0) ? ((float)trim_w / (float)trim_h) : 1.0f;
	if (slot->aspect < 0.2f)
		slot->aspect = 0.2f;
	if (slot->aspect > 5.0f)
		slot->aspect = 5.0f;

	return slot;
}

void WHL_SetWorldWheels (const rworldwheel_t *wheels, int count)
{
	if (!wheels || count <= 0)
	{
		whl_count = 0;
		return;
	}
	if (count > KP_MAX_WORLD_WHEELS)
		count = KP_MAX_WORLD_WHEELS;
	memcpy (whl_list, wheels, (size_t)count * sizeof(rworldwheel_t));
	whl_count = count;
	whl_regseq = registration_sequence;
}

static void WHL_Point (const vec3_t center, const vec3_t right, const vec3_t up,
	float rad, float sin_a, float cos_a, vec3_t out)
{
	float rx = sin_a * rad;
	float uy = cos_a * rad;
	out[0] = center[0] + right[0] * rx + up[0] * uy;
	out[1] = center[1] + right[1] * rx + up[1] * uy;
	out[2] = center[2] + right[2] * rx + up[2] * uy;
}

static void WHL_EmitQuad (const vec3_t p0, const vec3_t p1, const vec3_t p2, const vec3_t p3)
{
	FX_TexCoord2f (0.0f, 0.0f);
	FX_Vertex3fv (p0);
	FX_Vertex3fv (p1);
	FX_Vertex3fv (p2);

	FX_Vertex3fv (p0);
	FX_Vertex3fv (p2);
	FX_Vertex3fv (p3);
}

static qboolean WHL_PrepareVis (const rworldwheel_t *w, whl_vis_t *out)
{
	vec3_t	to_eye;
	float	dist, base_rad, dist_scale, rad, cull_rad;
	float	alpha, progress, extent_u;
	int		plane;

	alpha = w->alpha;
	if (alpha <= 0.001f)
		return false;
	if (alpha > 1.0f)
		alpha = 1.0f;

	progress = w->progress;
	if (progress < 0.0f)
		progress = 0.0f;
	else if (progress > 1.0f)
		progress = 1.0f;

	base_rad = (w->radius > 0.1f) ? w->radius : 6.8f;
	VectorSubtract (r_newrefdef.vieworg, w->origin, to_eye);
	dist = VectorLength (to_eye);
	if (dist < 4.0f)
		return false;

	/* Stay true 50%-of-3D scale up close; only scale gently up to 1.45x at long distance */
	dist_scale = 1.0f;
	if (dist > 450.0f)
	{
		dist_scale = dist / 450.0f;
		if (dist_scale > 1.45f)
			dist_scale = 1.45f;
	}
	rad = base_rad * dist_scale;

	memset (out, 0, sizeof(*out));
	out->w = w;
	out->icon = WHL_GetIcon (w->icon);
	out->rad = rad;
	out->dist_scale = dist_scale;
	out->alpha = alpha;
	out->progress = progress;
	VectorCopy (w->origin, out->center);
	out->to_eye_dir[0] = to_eye[0] / dist;
	out->to_eye_dir[1] = to_eye[1] / dist;
	out->to_eye_dir[2] = to_eye[2] / dist;

	if (out->icon)
	{
		extent_u = (w->icon_extent > 0.5f) ? w->icon_extent : out->icon->target_long_u;
		extent_u *= dist_scale;
		if (out->icon->aspect >= 1.0f)
		{
			out->icon_half_w = extent_u * 0.5f;
			out->icon_half_h = (extent_u / out->icon->aspect) * 0.5f;
		}
		else
		{
			out->icon_half_h = extent_u * 0.5f;
			out->icon_half_w = (extent_u * out->icon->aspect) * 0.5f;
		}
	}

	cull_rad = rad * 1.15f;
	if (out->icon_half_w > cull_rad)
		cull_rad = out->icon_half_w * 1.10f;
	if (out->icon_half_h > cull_rad)
		cull_rad = out->icon_half_h * 1.10f;

	/* View frustum cull */
	for (plane = 0; plane < 4; plane++)
	{
		if (DotProduct (w->origin, frustum[plane].normal) - frustum[plane].dist < -cull_rad)
			return false;
	}

	/* World PVS & area cull */
	if (r_worldmodel && !(r_newrefdef.rdflags & RDF_NOWORLDMODEL))
	{
		mleaf_t *leaf = Mod_PointInLeaf ((float *)w->origin, r_worldmodel);
		if (leaf && leaf->cluster != -1)
		{
			if (leaf->visframe != r_visframecount)
				return false;
			if (r_newrefdef.areabits && !(r_newrefdef.areabits[leaf->area >> 3] & (1 << (leaf->area & 7))))
				return false;
		}
	}

	return true;
}

/*
 * Pass 1 (untextured): R2-A soft feathered dark backing (42% peak),
 * subtle track (19%), and understated weathered-brass spinner (30%).
 */
static void WHL_DrawBackingAndSpinner (const whl_vis_t *v)
{
	float	rad = v->rad;
	float	alpha = v->alpha;
	float	progress = v->progress;
	float	r_bg_in, r_bg_out, r_ring_in, r_ring_out;
	float	r_col, g_col, b_col;
	float	ang0, ang1, s0, c0, s1, c1;
	int		seg, filled_segs;

	r_bg_in    = rad * 0.84f;
	r_bg_out   = rad * 1.14f;
	r_ring_in  = rad * 0.85f;
	r_ring_out = rad * 0.96f;

	/* Weathered-brass/warm-ivory R2-A spinner color (uses caller tint if provided) */
	r_col = v->w->color[0];
	g_col = v->w->color[1];
	b_col = v->w->color[2];
	if (r_col <= 0.001f && g_col <= 0.001f && b_col <= 0.001f)
	{
		r_col = 0.886f; g_col = 0.808f; b_col = 0.604f;
	}

	/* 1. R2-A soft dark circular backing (42% opaque center + feathered outer falloff) */
	FX_Color4f (0.031f, 0.031f, 0.035f, alpha * 0.42f);
	for (seg = 0; seg < WHL_SEGMENTS; seg++)
	{
		vec3_t p0, p1;
		ang0 = (float)seg * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		ang1 = (float)(seg + 1) * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		WHL_Point (v->center, vright, vup, r_bg_in, sinf (ang0), cosf (ang0), p0);
		WHL_Point (v->center, vright, vup, r_bg_in, sinf (ang1), cosf (ang1), p1);
		FX_TexCoord2f (0.0f, 0.0f);
		FX_Vertex3fv (v->center);
		FX_Vertex3fv (p0);
		FX_Vertex3fv (p1);
	}

	for (seg = 0; seg < WHL_SEGMENTS; seg++)
	{
		vec3_t a0, a1, b0, b1;
		ang0 = (float)seg * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		ang1 = (float)(seg + 1) * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		s0 = sinf (ang0); c0 = cosf (ang0);
		s1 = sinf (ang1); c1 = cosf (ang1);
		WHL_Point (v->center, vright, vup, r_bg_in,  s0, c0, a0);
		WHL_Point (v->center, vright, vup, r_bg_out, s0, c0, b0);
		WHL_Point (v->center, vright, vup, r_bg_out, s1, c1, b1);
		WHL_Point (v->center, vright, vup, r_bg_in,  s1, c1, a1);

		FX_TexCoord2f (0.0f, 0.0f);
		FX_Color4f (0.031f, 0.031f, 0.035f, alpha * 0.42f);
		FX_Vertex3fv (a0);
		FX_Color4f (0.031f, 0.031f, 0.035f, 0.0f);
		FX_Vertex3fv (b0);
		FX_Vertex3fv (b1);

		FX_Color4f (0.031f, 0.031f, 0.035f, alpha * 0.42f);
		FX_Vertex3fv (a0);
		FX_Color4f (0.031f, 0.031f, 0.035f, 0.0f);
		FX_Vertex3fv (b1);
		FX_Color4f (0.031f, 0.031f, 0.035f, alpha * 0.42f);
		FX_Vertex3fv (a1);
	}

	/* 2. Subtle full-circle track hairline (19% opaque) */
	FX_Color4f (0.08f, 0.075f, 0.067f, alpha * 0.19f);
	for (seg = 0; seg < WHL_SEGMENTS; seg++)
	{
		vec3_t a0, a1, b0, b1;
		ang0 = (float)seg * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		ang1 = (float)(seg + 1) * (WHL_TWO_PI / (float)WHL_SEGMENTS);
		s0 = sinf (ang0); c0 = cosf (ang0);
		s1 = sinf (ang1); c1 = cosf (ang1);
		WHL_Point (v->center, vright, vup, r_ring_in,  s0, c0, a0);
		WHL_Point (v->center, vright, vup, r_ring_out, s0, c0, b0);
		WHL_Point (v->center, vright, vup, r_ring_out, s1, c1, b1);
		WHL_Point (v->center, vright, vup, r_ring_in,  s1, c1, a1);
		WHL_EmitQuad (a0, b0, b1, a1);
	}

	/* 3. Understated weathered-brass progress spinner (30% opaque, clockwise from 12 o'clock) */
	if (progress > 0.002f)
	{
		float total_ang = progress * WHL_TWO_PI;
		filled_segs = (int)ceilf (progress * (float)WHL_SEGMENTS);
		if (filled_segs < 1)
			filled_segs = 1;
		if (filled_segs > WHL_SEGMENTS)
			filled_segs = WHL_SEGMENTS;

		FX_Color4f (r_col, g_col, b_col, alpha * 0.30f);
		for (seg = 0; seg < filled_segs; seg++)
		{
			vec3_t a0, a1, b0, b1;
			ang0 = total_ang * (float)seg / (float)filled_segs;
			ang1 = total_ang * (float)(seg + 1) / (float)filled_segs;
			s0 = sinf (ang0); c0 = cosf (ang0);
			s1 = sinf (ang1); c1 = cosf (ang1);
			WHL_Point (v->center, vright, vup, r_ring_in,  s0, c0, a0);
			WHL_Point (v->center, vright, vup, r_ring_out, s0, c0, b0);
			WHL_Point (v->center, vright, vup, r_ring_out, s1, c1, b1);
			WHL_Point (v->center, vright, vup, r_ring_in,  s1, c1, a1);
			WHL_EmitQuad (a0, b0, b1, a1);
		}

		/* Subtle bright brass pip at the leading edge of the arc */
		if (progress > 0.02f && progress < 0.98f)
		{
			vec3_t a0, a1, b0, b1;
			float tip0 = total_ang - 0.06f;
			float tip1 = total_ang + 0.025f;
			if (tip0 < 0.0f)
				tip0 = 0.0f;
			s0 = sinf (tip0); c0 = cosf (tip0);
			s1 = sinf (tip1); c1 = cosf (tip1);
			FX_Color4f (0.980f, 0.941f, 0.808f, alpha * 0.41f);
			WHL_Point (v->center, vright, vup, rad * 0.83f, s0, c0, a0);
			WHL_Point (v->center, vright, vup, rad * 0.98f, s0, c0, b0);
			WHL_Point (v->center, vright, vup, rad * 0.98f, s1, c1, b1);
			WHL_Point (v->center, vright, vup, rad * 0.83f, s1, c1, a1);
			WHL_EmitQuad (a0, b0, b1, a1);
		}
	}
}

static void WHL_EmitTexturedQuad (const vec3_t center, float hw, float hh,
	float u0, float v0, float u1, float v1)
{
	vec3_t	tl, tr, br, bl;
	int		k;

	for (k = 0; k < 3; k++)
	{
		float rx = vright[k] * hw;
		float uy = vup[k] * hh;
		tl[k] = center[k] - rx + uy;
		tr[k] = center[k] + rx + uy;
		br[k] = center[k] + rx - uy;
		bl[k] = center[k] - rx - uy;
	}

	FX_TexCoord2f (u0, v0); FX_Vertex3fv (tl);
	FX_TexCoord2f (u1, v0); FX_Vertex3fv (tr);
	FX_TexCoord2f (u1, v1); FX_Vertex3fv (br);

	FX_TexCoord2f (u0, v0); FX_Vertex3fv (tl);
	FX_TexCoord2f (u1, v1); FX_Vertex3fv (br);
	FX_TexCoord2f (u0, v1); FX_Vertex3fv (bl);
}

/*
 * Pass 2 (textured): Billboarded retail Pak0.pak item icon at 50% of 3D pickup
 * size (65% opacity) with a soft dark drop-shadow behind it.
 */
static void WHL_DrawIcon (const whl_vis_t *v)
{
	const whl_icon_t	*ic = v->icon;
	vec3_t				icon_ctr, sh_ctr;
	float				nudge = 0.45f * v->dist_scale;
	float				sh_off = 0.35f * v->dist_scale;
	int					k;

	if (!ic || !ic->img)
		return;

	for (k = 0; k < 3; k++)
	{
		icon_ctr[k] = v->center[k] + v->to_eye_dir[k] * nudge;
		sh_ctr[k]   = icon_ctr[k] + vright[k] * sh_off - vup[k] * sh_off;
	}

	FX_Bind (ic->img->texnum);
	FX_BeginPrim (FXP_TRIS, FXV_F);

	/* Subtle silhouette drop shadow */
	FX_Color4f (0.02f, 0.02f, 0.02f, v->alpha * 0.24f);
	WHL_EmitTexturedQuad (sh_ctr, v->icon_half_w, v->icon_half_h,
		ic->su0, ic->sv0, ic->su1, ic->sv1);

	/* Main R2-A ghost item icon (65% opaque) */
	FX_Color4f (1.0f, 1.0f, 1.0f, v->alpha * 0.65f);
	WHL_EmitTexturedQuad (icon_ctr, v->icon_half_w, v->icon_half_h,
		ic->su0, ic->sv0, ic->su1, ic->sv1);

	FX_EndPrim ();
}

void WHL_Draw (void)
{
	whl_vis_t	vis[KP_MAX_WORLD_WHEELS];
	int			vis_count = 0;
	int			i;
	qboolean	any_icons = false;

	if (whl_count <= 0)
		return;
	if (whl_regseq != registration_sequence)
	{
		whl_count = 0;
		return;
	}
	if (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		return;

	for (i = 0; i < whl_count; i++)
	{
		if (WHL_PrepareVis (&whl_list[i], &vis[vis_count]))
		{
			if (vis[vis_count].icon)
				any_icons = true;
			vis_count++;
		}
	}
	if (vis_count <= 0)
		return;

	FX_Begin ("wheels");
	FX_Disable (GL_ALPHA_TEST);
	FX_Disable (GL_CULL_FACE);
	FX_DepthMask (0);
	FX_Enable (GL_BLEND);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	/* Pass 1: Untextured R2-A feathered backing + subtle track + brass spinner */
	FX_Disable (GL_TEXTURE_2D);
	FX_ShadeModel (GL_SMOOTH);
	FX_BeginPrim (FXP_TRIS, FXV_F);
	for (i = 0; i < vis_count; i++)
		WHL_DrawBackingAndSpinner (&vis[i]);
	FX_EndPrim ();

	/* Pass 2: Billboarded retail item icons in front of the wheels */
	if (any_icons)
	{
		FX_Enable (GL_TEXTURE_2D);
		FX_TexEnv (GL_MODULATE);
		FX_ShadeModel (GL_FLAT);
		for (i = 0; i < vis_count; i++)
		{
			if (vis[i].icon)
				WHL_DrawIcon (&vis[i]);
		}
	}

	FX_Color4f (1, 1, 1, 1);
	FX_ShadeModel (GL_FLAT);
	FX_Disable (GL_BLEND);
	FX_Enable (GL_CULL_FACE);
	FX_Enable (GL_TEXTURE_2D);
	FX_DepthMask (1);
	FX_End ();
}
