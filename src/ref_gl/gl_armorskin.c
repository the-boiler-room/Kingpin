/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_armorskin.c: Runtime synthesis & caching of damaged / heavily worn
 * armor skins from a base armor texture (wear_state 0=intact, 1=damaged, 2=heavy).
 * Checks optional *_w1.tga / *_w2.tga asset overrides first, then falls back
 * to deterministic procedural scuff/dent/darkening generation.
 */
#define R_LOG_AREA	LA_MODEL
#include "gl_local.h"
#include "gl_armorskin.h"
#include <math.h>
#include <string.h>

#define AS_CACHE	96

typedef struct
{
	int			used;
	int			src_texnum;
	int			src_regseq;
	int			skin_key;		/* packed wear + team + zone + heavy key */
	image_t		*override_img;	/* non-NULL when neutral *_w1.tga / *_w2.tga was found on disk */
	image_t		img;			/* procedurally generated GL texture */
} as_entry_t;

static as_entry_t	as_cache[AS_CACHE];
static int			as_next_slot;

static unsigned int AS_HashStr (const char *s)
{
	unsigned int h = 2166136261u;
	if (!s)
		return h;
	while (*s)
	{
		unsigned char c = (unsigned char)*s++;
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c + ('a' - 'A'));
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

static unsigned int AS_NextRand (unsigned int *state)
{
	*state = (*state) * 1664525u + 1013904223u;
	return *state;
}

static float AS_Rand01 (unsigned int *state)
{
	return (float)((AS_NextRand (state) >> 8) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

static float AS_Hash2D (int x, int y, unsigned int seed)
{
	unsigned int h = (unsigned int)x * 374761393u + (unsigned int)y * 668265263u + seed * 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= (h >> 16);
	return (float)(h & 0xFFFFu) * (1.0f / 65535.0f);
}

static float AS_ValueNoise (float fx, float fy, unsigned int seed)
{
	int x0 = (int)floorf (fx);
	int y0 = (int)floorf (fy);
	float tx = fx - (float)x0;
	float ty = fy - (float)y0;
	float a, b, c, d, ab, cd;

	tx = tx * tx * (3.0f - 2.0f * tx);
	ty = ty * ty * (3.0f - 2.0f * ty);

	a = AS_Hash2D (x0,     y0,     seed);
	b = AS_Hash2D (x0 + 1, y0,     seed);
	c = AS_Hash2D (x0,     y0 + 1, seed);
	d = AS_Hash2D (x0 + 1, y0 + 1, seed);

	ab = a + (b - a) * tx;
	cd = c + (d - c) * tx;
	return ab + (cd - ab) * ty;
}

static byte *AS_ReadTexRGBA (GLuint texnum, int *out_w, int *out_h)
{
	GLint	w = 0, h = 0;
	byte	*buf;

	if (!texnum)
		return NULL;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, texnum);
	gl_state.currenttextures[0] = -1;
	qglGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
	qglGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
	if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
		return NULL;

	buf = (byte *)malloc ((size_t)w * (size_t)h * 4u);
	if (!buf)
		return NULL;
	while (qglGetError () != GL_NO_ERROR)
		;
	qglGetTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
	if (qglGetError () != GL_NO_ERROR)
	{
		free (buf);
		return NULL;
	}
	*out_w = (int)w;
	*out_h = (int)h;
	return buf;
}

/* Try optional <base>_w1.tga / <base>_w2.tga asset override on disk */
static image_t *AS_FindWearOverride (const char *base_name, int wear_state)
{
	char		path[MAX_QPATH];
	const char	*dot, *slash;
	size_t		stem_len;
	image_t		*img;

	if (!base_name || !base_name[0] || base_name[0] == '*')
		return NULL;

	slash = strrchr (base_name, '/');
	dot = strrchr (base_name, '.');
	if (dot && (!slash || dot > slash))
		stem_len = (size_t)(dot - base_name);
	else
		stem_len = strlen (base_name);

	if (stem_len == 0 || stem_len + 8 >= sizeof(path))
		return NULL;

	memcpy (path, base_name, stem_len);
	Com_sprintf (path + stem_len, sizeof(path) - stem_len, "_w%d.tga", wear_state);

	img = GL_FindImage (path, it_skin);
	if (img && img != r_notexture && img->texnum)
		return img;
	return NULL;
}

typedef struct
{
	float	u, v;
	float	rad;
	float	depth;
} as_dent_t;

typedef struct
{
	float	u0, v0;
	float	u1, v1;
	float	width;
	float	bright;
} as_scuff_t;

static void AS_ApplyProceduralWear (byte *rgba, int w, int h, int wear_state, unsigned int seed)
{
	as_dent_t		dents[12];
	as_scuff_t		scuffs[18];
	int				num_dents, num_scuffs;
	int				i, x, y;
	unsigned int	rng = seed ^ (unsigned int)(wear_state * 0x9E3779B9u);
	float			darken = (wear_state >= 2) ? 0.67f : 0.84f;
	float			desat  = (wear_state >= 2) ? 0.36f : 0.18f;
	float			grime_str = (wear_state >= 2) ? 0.34f : 0.16f;

	num_dents = (wear_state >= 2) ? 10 : 4;
	num_scuffs = (wear_state >= 2) ? 16 : 7;

	for (i = 0; i < num_dents; i++)
	{
		dents[i].u = 0.08f + AS_Rand01 (&rng) * 0.84f;
		dents[i].v = 0.08f + AS_Rand01 (&rng) * 0.84f;
		dents[i].rad = (wear_state >= 2)
			? (0.040f + AS_Rand01 (&rng) * 0.055f)
			: (0.026f + AS_Rand01 (&rng) * 0.032f);
		dents[i].depth = (wear_state >= 2)
			? (0.72f + AS_Rand01 (&rng) * 0.23f)
			: (0.50f + AS_Rand01 (&rng) * 0.25f);
	}

	for (i = 0; i < num_scuffs; i++)
	{
		float ang = (AS_Rand01 (&rng) - 0.5f) * 3.14159f;
		float len = (wear_state >= 2)
			? (0.10f + AS_Rand01 (&rng) * 0.22f)
			: (0.07f + AS_Rand01 (&rng) * 0.14f);
		scuffs[i].u0 = 0.05f + AS_Rand01 (&rng) * 0.90f;
		scuffs[i].v0 = 0.05f + AS_Rand01 (&rng) * 0.90f;
		scuffs[i].u1 = scuffs[i].u0 + cosf (ang) * len;
		scuffs[i].v1 = scuffs[i].v0 + sinf (ang) * len;
		scuffs[i].width = (wear_state >= 2)
			? (0.009f + AS_Rand01 (&rng) * 0.012f)
			: (0.006f + AS_Rand01 (&rng) * 0.008f);
		scuffs[i].bright = (AS_Rand01 (&rng) > 0.35f) ? 1.0f : 0.0f;
	}

	for (y = 0; y < h; y++)
	{
		float v = ((float)y + 0.5f) / (float)h;
		for (x = 0; x < w; x++)
		{
			float u = ((float)x + 0.5f) / (float)w;
			int idx = (y * w + x) * 4;
			float r = (float)rgba[idx + 0];
			float g = (float)rgba[idx + 1];
			float b = (float)rgba[idx + 2];
			float lum, n1, n2, grime;

			/* Base darkening + soot/grime desaturation */
			lum = 0.299f * r + 0.587f * g + 0.114f * b;
			r = (r * (1.0f - desat) + (lum * 0.92f + 8.0f) * desat) * darken;
			g = (g * (1.0f - desat) + (lum * 0.88f + 6.0f) * desat) * darken;
			b = (b * (1.0f - desat) + (lum * 0.80f + 4.0f) * desat) * darken;

			/* Patchy grime / soot mottling */
			n1 = AS_ValueNoise (u * 7.0f, v * 7.0f, seed + 17u);
			n2 = AS_ValueNoise (u * 19.0f, v * 19.0f, seed + 53u);
			grime = n1 * 0.65f + n2 * 0.35f;
			if (grime > 0.48f)
			{
				float k = (grime - 0.48f) / 0.52f * grime_str;
				r = r * (1.0f - k) + 26.0f * k;
				g = g * (1.0f - k) + 23.0f * k;
				b = b * (1.0f - k) + 20.0f * k;
			}

			/* Scuff scratches / gouges */
			for (i = 0; i < num_scuffs; i++)
			{
				float dx = scuffs[i].u1 - scuffs[i].u0;
				float dy = scuffs[i].v1 - scuffs[i].v0;
				float l2 = dx * dx + dy * dy;
				float t = (l2 > 1e-6f) ? (((u - scuffs[i].u0) * dx + (v - scuffs[i].v0) * dy) / l2) : 0.0f;
				float px, py, dist, sw = scuffs[i].width;

				if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
				px = scuffs[i].u0 + dx * t;
				py = scuffs[i].v0 + dy * t;
				dist = sqrtf ((u - px) * (u - px) + (v - py) * (v - py));
				if (dist < sw * 2.0f)
				{
					float edge = 1.0f - dist / (sw * 2.0f);
					if (dist < sw * 0.65f && scuffs[i].bright > 0.5f)
					{
						/* Bright metallic scrape core */
						float k = (1.0f - dist / (sw * 0.65f)) * ((wear_state >= 2) ? 0.58f : 0.42f);
						r = r * (1.0f - k) + 196.0f * k;
						g = g * (1.0f - k) + 192.0f * k;
						b = b * (1.0f - k) + 184.0f * k;
					}
					else
					{
						/* Dark tear / crease flanking the scrape */
						float k = edge * ((wear_state >= 2) ? 0.52f : 0.34f);
						r *= (1.0f - k);
						g *= (1.0f - k);
						b *= (1.0f - k);
					}
				}
			}

			/* Bullet impact dents & charred pockmarks */
			for (i = 0; i < num_dents; i++)
			{
				float du = u - dents[i].u;
				float dv = v - dents[i].v;
				float dist = sqrtf (du * du + dv * dv);
				float rad = dents[i].rad;

				if (dist < rad * 1.45f)
				{
					float nr = dist / rad;
					if (nr < 0.65f)
					{
						/* Dark charred impact crater core */
						float k = (1.0f - nr / 0.65f) * dents[i].depth;
						r = r * (1.0f - k) + 14.0f * k;
						g = g * (1.0f - k) + 12.0f * k;
						b = b * (1.0f - k) + 11.0f * k;
					}
					else if (nr < 1.05f)
					{
						/* Chipped rim highlight (directional bevel from top-left) */
						float rim = 1.0f - fabsf (nr - 0.85f) / 0.20f;
						float bevel = (-du - dv) / (dist + 1e-4f);
						if (rim > 0.0f)
						{
							if (bevel > 0.0f)
							{
								float k = rim * bevel * ((wear_state >= 2) ? 0.55f : 0.38f);
								r = r * (1.0f - k) + 210.0f * k;
								g = g * (1.0f - k) + 205.0f * k;
								b = b * (1.0f - k) + 196.0f * k;
							}
							else
							{
								float k = rim * (-bevel) * 0.40f;
								r *= (1.0f - k);
								g *= (1.0f - k);
								b *= (1.0f - k);
							}
						}
					}
					else
					{
						/* Subtle scorch halo */
						float halo = (1.0f - (nr - 1.05f) / 0.40f) * ((wear_state >= 2) ? 0.32f : 0.18f);
						r = r * (1.0f - halo) + 32.0f * halo;
						g = g * (1.0f - halo) + 26.0f * halo;
						b = b * (1.0f - halo) + 20.0f * halo;
					}
				}
			}

			if (r < 0.0f) r = 0.0f; else if (r > 255.0f) r = 255.0f;
			if (g < 0.0f) g = 0.0f; else if (g > 255.0f) g = 255.0f;
			if (b < 0.0f) b = 0.0f; else if (b > 255.0f) b = 255.0f;

			rgba[idx + 0] = (byte)(r + 0.5f);
			rgba[idx + 1] = (byte)(g + 0.5f);
			rgba[idx + 2] = (byte)(b + 0.5f);
		}
	}
}

static float AS_Clamp01 (float v)
{
	if (v < 0.0f) return 0.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

static float AS_Smoothstep (float e0, float e1, float x)
{
	float t = AS_Clamp01 ((x - e0) / (e1 - e0));
	return t * t * (3.0f - 2.0f * t);
}

/*
 * Variation 2 ("Muted Gritty Plating"):
 *   - Team 1 (Dragons): Weathered crimson plating, crimson light-helmet goggles
 *   - Team 2 (Nikki's Boyz): Weathered ochre-gold plating, gold light-helmet goggles
 *   - Preserves dark charcoal straps/crevices, smoky heavy visor glass, and bare steel rivets/buckles.
 *   - Applied BEFORE procedural wear so scuffs/dents/soot chip through the painted plates cleanly.
 */
static void AS_ApplyTeamPlating (byte *rgba, int w, int h, int team, int zone, int heavy)
{
	float	*lums;
	float	max_l = 1e-4f;
	float	inv_max_l;
	float	muted_r, muted_g, muted_b;
	float	gog_r, gog_g, gog_b;
	int		x, y;

	if (team != 1 && team != 2)
		return;
	if (w <= 0 || h <= 0)
		return;

	lums = (float *)malloc ((size_t)w * (size_t)h * sizeof(float));
	if (!lums)
		return;

	for (y = 0; y < h; y++)
	{
		for (x = 0; x < w; x++)
		{
			int idx = (y * w + x) * 4;
			float l = (0.299f * (float)rgba[idx + 0]
				+ 0.587f * (float)rgba[idx + 1]
				+ 0.114f * (float)rgba[idx + 2]) * (1.0f / 255.0f);
			lums[y * w + x] = l;
			if (l > max_l)
				max_l = l;
		}
	}

	inv_max_l = 1.0f / ((max_l > 0.18f) ? max_l : 0.18f);

	if (team == 1)
	{
		/* Dragons: weathered crimson */
		muted_r = 0.94f; muted_g = 0.26f; muted_b = 0.20f;
		gog_r   = 1.00f; gog_g   = 0.20f; gog_b   = 0.14f;
	}
	else
	{
		/* Nikki's Boyz: weathered ochre-gold */
		muted_r = 0.96f; muted_g = 0.78f; muted_b = 0.20f;
		gog_r   = 1.00f; gog_g   = 0.86f; gog_b   = 0.18f;
	}

	for (y = 0; y < h; y++)
	{
		int ym = (y > 0) ? (y - 1) : 0;
		int yp = (y + 1 < h) ? (y + 1) : (h - 1);
		float v = ((float)y + 0.5f) / (float)h;

		for (x = 0; x < w; x++)
		{
			int xm = (x > 0) ? (x - 1) : 0;
			int xp = (x + 1 < w) ? (x + 1) : (w - 1);
			int idx = (y * w + x) * 4;
			float u = ((float)x + 0.5f) / (float)w;
			float rf = (float)rgba[idx + 0] * (1.0f / 255.0f);
			float gf = (float)rgba[idx + 1] * (1.0f / 255.0f);
			float bf = (float)rgba[idx + 2] * (1.0f / 255.0f);
			float l = lums[y * w + x];
			float nl = l * inv_max_l;
			float dx = lums[y * w + xp] - lums[y * w + xm];
			float dy = lums[yp * w + x] - lums[ym * w + x];
			float grad = sqrtf (dx * dx + dy * dy) * inv_max_l;
			int is_goggle = (zone == 0 && heavy == 0 && (rf - bf) > 0.035f && rf > 0.06f);
			int is_hv_visor = (zone == 0 && heavy == 1 && u >= 0.34f && u <= 0.66f && v >= 0.44f && v <= 0.86f);
			int is_hardware = (nl > 0.64f && grad > 0.18f);
			float nr, ng, nb;

			if (is_goggle)
			{
				float base_l = (l * 1.15f > 0.06f) ? (l * 1.15f) : 0.06f;
				nr = base_l * gog_r * 1.38f;
				ng = base_l * gog_g * 1.38f;
				nb = base_l * gog_b * 1.38f;
			}
			else if (is_hv_visor)
			{
				/* Keep heavy helmet visor smoky dark glass */
				nr = rf * 0.85f;
				ng = gf * 0.88f;
				nb = bf * 0.92f;
			}
			else if (is_hardware)
			{
				/* Keep metallic buckles / rivets clean bare steel */
				nr = l * 1.05f;
				ng = l * 1.05f;
				nb = l * 1.08f;
			}
			else
			{
				/* Dye mid-tone padded plates in weathered team color; crevices stay dark charcoal */
				float plate_w = AS_Smoothstep (0.09f, 0.28f, nl) * (1.0f - 0.55f * AS_Smoothstep (0.68f, 0.95f, nl));
				float k = AS_Clamp01 (plate_w * 0.72f);
				float tl = l * (1.0f + plate_w * 0.32f);
				float tr = tl * muted_r * 1.34f;
				float tg = tl * muted_g * 1.34f;
				float tb = tl * muted_b * 1.34f;

				if (k > 0.76f)
					k = 0.76f;
				nr = rf * (1.0f - k) + tr * k;
				ng = gf * (1.0f - k) + tg * k;
				nb = bf * (1.0f - k) + tb * k;
			}

			rgba[idx + 0] = (byte)(AS_Clamp01 (nr) * 255.0f + 0.5f);
			rgba[idx + 1] = (byte)(AS_Clamp01 (ng) * 255.0f + 0.5f);
			rgba[idx + 2] = (byte)(AS_Clamp01 (nb) * 255.0f + 0.5f);
		}
	}

	free (lums);
}

struct image_s *R_BuildArmorWearSkin (struct image_s *base_skin, int packed_key)
{
	int			i, slot = -1;
	int			sw = 0, sh = 0;
	int			wear_state = KPX_AS_WEAR (packed_key);
	int			team = KPX_AS_TEAM (packed_key);
	int			zone = KPX_AS_ZONE (packed_key);
	int			heavy = KPX_AS_HEAVY (packed_key);
	int			canon_key;
	byte		*pix;
	image_t		*ovr = NULL;
	image_t		*src_img;
	as_entry_t	*ent;

	if (!base_skin)
		return base_skin;
	if (!base_skin->texnum || base_skin == r_notexture)
		return base_skin;
	if (wear_state < 0)
		wear_state = 0;
	if (wear_state > 2)
		wear_state = 2;
	if (team != 1 && team != 2)
		team = 0;
	if (wear_state == 0 && team == 0)
		return base_skin;

	canon_key = wear_state | (team << 8) | (zone << 10) | (heavy << 12);

	/* Cache hit check */
	for (i = 0; i < AS_CACHE; i++)
	{
		if (as_cache[i].used
			&& as_cache[i].src_texnum == base_skin->texnum
			&& as_cache[i].src_regseq == base_skin->registration_sequence
			&& as_cache[i].skin_key == canon_key)
		{
			if (as_cache[i].override_img)
			{
				as_cache[i].override_img->registration_sequence = registration_sequence;
				return as_cache[i].override_img;
			}
			as_cache[i].img.registration_sequence = registration_sequence;
			return &as_cache[i].img;
		}
	}

	/* Pick a free or round-robin cache slot */
	for (i = 0; i < AS_CACHE; i++)
	{
		if (!as_cache[i].used)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
	{
		slot = as_next_slot;
		as_next_slot = (as_next_slot + 1) % AS_CACHE;
	}
	ent = &as_cache[slot];

	/* 1. Check optional artist wear override (*_w1.tga / *_w2.tga) when worn */
	if (wear_state > 0)
		ovr = AS_FindWearOverride (base_skin->name, wear_state);
	if (ovr && team == 0)
	{
		if (ent->img.texnum)
		{
			GLuint tid = (GLuint)ent->img.texnum;
			qglDeleteTextures (1, &tid);
			memset (&ent->img, 0, sizeof(ent->img));
		}
		ent->used = 1;
		ent->src_texnum = base_skin->texnum;
		ent->src_regseq = base_skin->registration_sequence;
		ent->skin_key = canon_key;
		ent->override_img = ovr;
		return ovr;
	}

	/* 2. Read base (or disk wear override) texture and synthesize team plating + wear */
	src_img = ovr ? ovr : base_skin;
	pix = AS_ReadTexRGBA ((GLuint)src_img->texnum, &sw, &sh);
	if (!pix)
		return ovr ? ovr : base_skin;

	if (team != 0)
		AS_ApplyTeamPlating (pix, sw, sh, team, zone, heavy);
	if (wear_state > 0 && !ovr)
		AS_ApplyProceduralWear (pix, sw, sh, wear_state, AS_HashStr (base_skin->name));

	if (!ent->img.texnum)
	{
		GLuint tid = 0;
		qglGenTextures (1, &tid);
		ent->img.texnum = (int)tid;
	}
	if (!ent->img.texnum)
	{
		free (pix);
		return ovr ? ovr : base_skin;
	}

	Com_sprintf (ent->img.name, sizeof(ent->img.name), "*armorskin_%d_t%d_w%d", slot, team, wear_state);
	ent->img.type = it_skin;
	ent->img.width = ent->img.upload_width = sw;
	ent->img.height = ent->img.upload_height = sh;
	ent->img.has_alpha = src_img->has_alpha;
	ent->img.sl = ent->img.tl = 0.0f;
	ent->img.sh = ent->img.th = 1.0f;
	ent->img.registration_sequence = registration_sequence;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)ent->img.texnum);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, sw, sh, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
	gl_state.currenttextures[0] = -1;

	free (pix);

	ent->used = 1;
	ent->src_texnum = base_skin->texnum;
	ent->src_regseq = base_skin->registration_sequence;
	ent->skin_key = canon_key;
	ent->override_img = NULL;
	return &ent->img;
}

void R_PruneUnusedArmorSkins (void)
{
	int i;

	for (i = 0; i < AS_CACHE; i++)
	{
		int seq;

		if (!as_cache[i].used)
			continue;
		seq = as_cache[i].override_img
			? as_cache[i].override_img->registration_sequence
			: as_cache[i].img.registration_sequence;
		if (seq == registration_sequence)
			continue;
		if (as_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)as_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
		memset (&as_cache[i], 0, sizeof(as_cache[i]));
	}
}

void R_FlushArmorSkinCache (void)
{
	int i;

	for (i = 0; i < AS_CACHE; i++)
	{
		if (as_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)as_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
	}
	memset (as_cache, 0, sizeof(as_cache));
	as_next_slot = 0;
}

void R_ShutdownArmorSkins (void)
{
	R_FlushArmorSkinCache ();
}
