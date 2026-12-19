/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_painskin.c: Runtime composited pain-skin overlay fallback.
 *
 * When a player or actor skin (such as Crash Squad, Crenshaw Mafia, VIP, or
 * custom skins) does not ship native *p1.tga / *p2.tga texture files on disk,
 * this module alpha-over composites the matching body-part pain graphic from
 * KPPainSkin v2 onto the base texture once and caches the resulting GL texture
 * per (base_texnum, base_registration_sequence, pain_tier).
 *
 * Strictly obeys r_painskins (0 = never show pain overlays) and
 * r_painskins_fallback (0 = disabled, matching stock/Patched presets).
 */
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef KP_PAINSKIN_STANDALONE
#define R_LOG_AREA	LA_MODEL
#include "gl_local.h"
#endif

#include "gl_imgdec.h"
#include "gl_painskin.h"
#include "gl_painskin_data.h"

typedef struct
{
	unsigned char	*rgba;
	int				w;
	int				h;
	int				failed;
} ps_overlay_t;

static ps_overlay_t	ps_overlays[PS_BLOB_COUNT];

static int PS_StrContainsI (const char *hay, const char *needle)
{
	size_t		nlen;
	const char	*p;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k])
		{
			unsigned char a = (unsigned char)tolower ((unsigned char)p[k]);
			unsigned char b = (unsigned char)tolower ((unsigned char)needle[k]);
			if (a == '\\') a = '/';
			if (b == '\\') b = '/';
			if (a != b)
				break;
			k++;
		}
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int PS_StartsWithI (const char *str, const char *prefix)
{
	if (!str || !prefix)
		return 0;
	while (*prefix)
	{
		if (tolower ((unsigned char)*str) != tolower ((unsigned char)*prefix))
			return 0;
		str++;
		prefix++;
	}
	return 1;
}

int R_PainSkinClassify (const char *skin_name, ps_arch_t *out_arch, ps_part_t *out_part)
{
	const char	*base;
	const char	*p;
	ps_part_t	part = PS_PART_NONE;
	ps_arch_t	arch = PS_ARCH_THUG;

	if (!skin_name || !skin_name[0] || skin_name[0] == '*')
		return 0;

	/* Reject clearly non-character asset roots */
	if (PS_StrContainsI (skin_name, "models/weapons/")
		|| PS_StrContainsI (skin_name, "models/items/")
		|| PS_StrContainsI (skin_name, "models/props/")
		|| PS_StrContainsI (skin_name, "textures/")
		|| PS_StrContainsI (skin_name, "pics/"))
		return 0;

	base = skin_name;
	for (p = skin_name; *p; p++)
	{
		if (*p == '/' || *p == '\\')
			base = p + 1;
	}
	if (!base[0])
		return 0;

	if (PS_StartsWithI (base, "head_")
		|| PS_StartsWithI (base, "bald_")
		|| PS_StartsWithI (base, "ski_")
		|| PS_StartsWithI (base, "weld_")
		|| PS_StartsWithI (base, "pony_"))
		part = PS_PART_HEAD;
	else if (PS_StartsWithI (base, "body_"))
		part = PS_PART_BODY;
	else if (PS_StartsWithI (base, "legs_"))
		part = PS_PART_LEGS;
	else
		return 0;

	if (PS_StrContainsI (skin_name, "/bitch/")
		|| PS_StrContainsI (skin_name, "/bitch_sit/")
		|| PS_StrContainsI (skin_name, "/whore/")
		|| PS_StrContainsI (skin_name, "/female_")
		|| PS_StrContainsI (skin_name, "/chick/"))
		arch = PS_ARCH_BITCH;
	else if (PS_StrContainsI (skin_name, "/runt/")
		|| PS_StrContainsI (skin_name, "/shorty/")
		|| PS_StrContainsI (skin_name, "/male_runt/"))
		arch = PS_ARCH_RUNT;
	else
		arch = PS_ARCH_THUG;

	if (out_arch)
		*out_arch = arch;
	if (out_part)
		*out_part = part;
	return 1;
}

static int PS_SelectBlob (ps_arch_t arch, ps_part_t part, int level)
{
	int heavy = (level >= 2) ? 1 : 0;

	switch (part)
	{
	case PS_PART_HEAD:
		return (arch == PS_ARCH_BITCH) ? PS_BLOB_BITCH_HEAD : PS_BLOB_MALE_HEAD;
	case PS_PART_BODY:
		if (arch == PS_ARCH_BITCH)
			return heavy ? PS_BLOB_BITCH_BODY_P2 : PS_BLOB_BITCH_BODY_P1;
		if (arch == PS_ARCH_RUNT)
			return heavy ? PS_BLOB_RUNT_BODY_P2 : PS_BLOB_RUNT_BODY_P1;
		return heavy ? PS_BLOB_THUG_BODY_P2 : PS_BLOB_THUG_BODY_P1;
	case PS_PART_LEGS:
		if (arch == PS_ARCH_BITCH)
			return heavy ? PS_BLOB_BITCH_LEGS_P2 : PS_BLOB_BITCH_LEGS_P1;
		return heavy ? PS_BLOB_MALE_LEGS_P2 : PS_BLOB_MALE_LEGS_P1;
	default:
		return -1;
	}
}

static const ps_overlay_t *PS_EnsureOverlay (int blob_idx)
{
	ps_overlay_t	*ov;
	const char		*reason = NULL;

	if (blob_idx < 0 || blob_idx >= PS_BLOB_COUNT)
		return NULL;
	ov = &ps_overlays[blob_idx];
	if (ov->rgba)
		return ov;
	if (ov->failed)
		return NULL;

	ov->rgba = GL_DecodeImage (ps_png_blobs[blob_idx].data, ps_png_blobs[blob_idx].len,
		&ov->w, &ov->h, &reason);
	if (!ov->rgba || ov->w <= 0 || ov->h <= 0)
	{
		if (ov->rgba)
		{
			free (ov->rgba);
			ov->rgba = NULL;
		}
		ov->w = ov->h = 0;
		ov->failed = 1;
		return NULL;
	}
	return ov;
}

void R_PainSkinFreeOverlays (void)
{
	int i;

	for (i = 0; i < PS_BLOB_COUNT; i++)
	{
		if (ps_overlays[i].rgba)
			free (ps_overlays[i].rgba);
		memset (&ps_overlays[i], 0, sizeof(ps_overlays[i]));
	}
}

static unsigned char PS_ClampByte (float v)
{
	int iv = (int)floorf (v + 0.5f);
	if (iv < 0) return 0;
	if (iv > 255) return 255;
	return (unsigned char)iv;
}

int R_PainSkinCompositeRGBA (unsigned char *base_rgba, int bw, int bh,
	ps_arch_t arch, ps_part_t part, int level)
{
	int					blob_idx;
	const ps_overlay_t	*ov;
	float				alpha_scale;
	int					x, y;

	if (!base_rgba || bw <= 0 || bh <= 0 || (level != 1 && level != 2))
		return 0;

	blob_idx = PS_SelectBlob (arch, part, level);
	ov = PS_EnsureOverlay (blob_idx);
	if (!ov || !ov->rgba)
		return 0;

	/* KPPainSkin v2 ships identical head_p1/head_p2 overlays; scale level 1 slightly
	 * softer so r_painskins 2 displays progressive p1 -> p2 damage on heads while
	 * keeping p2 (and default r_painskins 1) 100% faithful to KPPainSkin v2. */
	alpha_scale = (part == PS_PART_HEAD && level == 1) ? 0.62f : 1.0f;

	if (bw == ov->w && bh == ov->h)
	{
		size_t count = (size_t)bw * (size_t)bh;
		size_t i;
		for (i = 0; i < count; i++)
		{
			const unsigned char *s = ov->rgba + i * 4u;
			unsigned char *d = base_rgba + i * 4u;
			float a;

			if (s[3] == 0)
				continue;
			a = ((float)s[3] * alpha_scale) * (1.0f / 255.0f);
			if (a >= 0.999f)
			{
				d[0] = s[0];
				d[1] = s[1];
				d[2] = s[2];
			}
			else
			{
				float inv = 1.0f - a;
				d[0] = PS_ClampByte ((float)s[0] * a + (float)d[0] * inv);
				d[1] = PS_ClampByte ((float)s[1] * a + (float)d[1] * inv);
				d[2] = PS_ClampByte ((float)s[2] * a + (float)d[2] * inv);
			}
		}
		return 1;
	}

	/* General premultiplied-safe bilinear resampling for 2x Crash / HD / custom sizes.
	 * When base and overlay have substantially different aspect ratios (e.g. 256x256
	 * square male_vip suit textures vs 128x256 thug overlays), preserve circular wound
	 * aspect by using uniform scale and wrapping along the wider axis. */
	{
		float base_aspect = (float)bw / (float)bh;
		float ov_aspect = (float)ov->w / (float)ov->h;
		float ratio = base_aspect / ov_aspect;
		int wrap_x = (ratio > 1.4f) ? 1 : 0;
		int wrap_y = (ratio < 0.7f) ? 1 : 0;
		float step_x = wrap_x ? ((float)ov->h / (float)bh) : ((float)ov->w / (float)bw);
		float step_y = wrap_y ? ((float)ov->w / (float)bw) : ((float)ov->h / (float)bh);

		for (y = 0; y < bh; y++)
		{
			float fy = (((float)y + 0.5f) * step_y) - 0.5f;
			int y0, y1;
			float ty;

			if (wrap_y)
			{
				fy = fmodf (fy, (float)ov->h);
				if (fy < 0.0f) fy += (float)ov->h;
				y0 = (int)fy;
				y1 = (y0 + 1) % ov->h;
				ty = fy - (float)y0;
			}
			else
			{
				if (fy < 0.0f) fy = 0.0f;
				if (fy > (float)(ov->h - 1)) fy = (float)(ov->h - 1);
				y0 = (int)fy;
				y1 = (y0 + 1 < ov->h) ? (y0 + 1) : (ov->h - 1);
				ty = fy - (float)y0;
			}

			for (x = 0; x < bw; x++)
			{
				float fx = (((float)x + 0.5f) * step_x) - 0.5f;
				int x0, x1;
				float tx;
				const unsigned char *p00, *p10, *p01, *p11;
				float w00, w10, w01, w11;
				float a00, a10, a01, a11, sum_a;
				float sr, sg, sb, a, inv;
				unsigned char *d;

				if (wrap_x)
				{
					fx = fmodf (fx, (float)ov->w);
					if (fx < 0.0f) fx += (float)ov->w;
					x0 = (int)fx;
					x1 = (x0 + 1) % ov->w;
					tx = fx - (float)x0;
				}
				else
				{
					if (fx < 0.0f) fx = 0.0f;
					if (fx > (float)(ov->w - 1)) fx = (float)(ov->w - 1);
					x0 = (int)fx;
					x1 = (x0 + 1 < ov->w) ? (x0 + 1) : (ov->w - 1);
					tx = fx - (float)x0;
				}

				p00 = ov->rgba + ((size_t)y0 * (size_t)ov->w + (size_t)x0) * 4u;
				p10 = ov->rgba + ((size_t)y0 * (size_t)ov->w + (size_t)x1) * 4u;
				p01 = ov->rgba + ((size_t)y1 * (size_t)ov->w + (size_t)x0) * 4u;
				p11 = ov->rgba + ((size_t)y1 * (size_t)ov->w + (size_t)x1) * 4u;

				if ((p00[3] | p10[3] | p01[3] | p11[3]) == 0)
					continue;

				w00 = (1.0f - tx) * (1.0f - ty);
				w10 = tx * (1.0f - ty);
				w01 = (1.0f - tx) * ty;
				w11 = tx * ty;

				a00 = w00 * (float)p00[3];
				a10 = w10 * (float)p10[3];
				a01 = w01 * (float)p01[3];
				a11 = w11 * (float)p11[3];
				sum_a = a00 + a10 + a01 + a11;
				if (sum_a <= 0.5f)
					continue;

				sr = (a00 * (float)p00[0] + a10 * (float)p10[0] + a01 * (float)p01[0] + a11 * (float)p11[0]) / sum_a;
				sg = (a00 * (float)p00[1] + a10 * (float)p10[1] + a01 * (float)p01[1] + a11 * (float)p11[1]) / sum_a;
				sb = (a00 * (float)p00[2] + a10 * (float)p10[2] + a01 * (float)p01[2] + a11 * (float)p11[2]) / sum_a;

				a = (sum_a * alpha_scale) * (1.0f / 255.0f);
				if (a > 1.0f) a = 1.0f;
				inv = 1.0f - a;
				d = base_rgba + ((size_t)y * (size_t)bw + (size_t)x) * 4u;
				d[0] = PS_ClampByte (sr * a + (float)d[0] * inv);
				d[1] = PS_ClampByte (sg * a + (float)d[1] * inv);
				d[2] = PS_ClampByte (sb * a + (float)d[2] * inv);
			}
		}
	}
	return 1;
}

#ifndef KP_PAINSKIN_STANDALONE

#define PS_CACHE	128

typedef struct
{
	int			used;
	int			src_texnum;
	int			src_regseq;
	int			level;
	image_t		*base_img;
	image_t		img;
} ps_entry_t;

static ps_entry_t	ps_cache[PS_CACHE];
static int			ps_next_slot;

static byte *PS_ReadTexRGBA (GLuint texnum, int *out_w, int *out_h)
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

image_t *R_BuildPainSkinOverlay (image_t *base_skin, int level)
{
	int			i, slot = -1;
	ps_arch_t	arch;
	ps_part_t	part;
	byte		*pix;
	int			sw = 0, sh = 0;
	ps_entry_t	*ent;

	if (!base_skin || !base_skin->texnum || base_skin == r_notexture)
		return NULL;
	if (level != 1 && level != 2)
		return NULL;

	/* Strictly observe both the Visuals Pain Skins slider and KPX fallback toggle */
	if (!r_painskins || !(r_painskins->value > 0.0f))
		return NULL;
	if (!r_painskins_fallback || !(r_painskins_fallback->value > 0.0f))
		return NULL;

	/* Cache hit check: zero per-frame allocations or GL uploads */
	for (i = 0; i < PS_CACHE; i++)
	{
		if (ps_cache[i].used
			&& ps_cache[i].src_texnum == base_skin->texnum
			&& ps_cache[i].src_regseq == base_skin->registration_sequence
			&& ps_cache[i].level == level)
		{
			ps_cache[i].img.registration_sequence = registration_sequence;
			return &ps_cache[i].img;
		}
	}

	if (!R_PainSkinClassify (base_skin->name, &arch, &part))
		return NULL;

	pix = PS_ReadTexRGBA ((GLuint)base_skin->texnum, &sw, &sh);
	if (!pix)
		return NULL;

	if (!R_PainSkinCompositeRGBA (pix, sw, sh, arch, part, level))
	{
		free (pix);
		return NULL;
	}

	for (i = 0; i < PS_CACHE; i++)
	{
		if (!ps_cache[i].used)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
	{
		slot = ps_next_slot;
		ps_next_slot = (ps_next_slot + 1) % PS_CACHE;
	}
	ent = &ps_cache[slot];

	if (!ent->img.texnum)
	{
		GLuint tid = 0;
		qglGenTextures (1, &tid);
		ent->img.texnum = (int)tid;
	}
	if (!ent->img.texnum)
	{
		free (pix);
		return NULL;
	}

	Com_sprintf (ent->img.name, sizeof(ent->img.name), "*painskin_%d_p%d", slot, level);
	ent->img.type = it_sprite;
	ent->img.width = ent->img.upload_width = sw;
	ent->img.height = ent->img.upload_height = sh;
	ent->img.has_alpha = base_skin->has_alpha;
	ent->img.sl = base_skin->sl;
	ent->img.tl = base_skin->tl;
	ent->img.sh = base_skin->sh;
	ent->img.th = base_skin->th;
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
	ent->level = level;
	ent->base_img = base_skin;
	return &ent->img;
}

image_t *R_PainSkinBaseImage (image_t *img)
{
	int i;

	if (!img || img->name[0] != '*' || strncmp (img->name, "*painskin_", 10) != 0)
		return NULL;
	for (i = 0; i < PS_CACHE; i++)
	{
		if (ps_cache[i].used && &ps_cache[i].img == img)
			return ps_cache[i].base_img;
	}
	return NULL;
}

void R_PruneUnusedPainSkins (void)
{
	int i;

	for (i = 0; i < PS_CACHE; i++)
	{
		if (!ps_cache[i].used)
			continue;
		if (ps_cache[i].img.registration_sequence == registration_sequence)
			continue;
		if (ps_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)ps_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
		memset (&ps_cache[i], 0, sizeof(ps_cache[i]));
	}
}

void R_FlushPainSkinCache (void)
{
	int i;

	for (i = 0; i < PS_CACHE; i++)
	{
		if (ps_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)ps_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
	}
	memset (ps_cache, 0, sizeof(ps_cache));
	ps_next_slot = 0;
}

void R_ShutdownPainSkins (void)
{
	R_FlushPainSkinCache ();
	R_PainSkinFreeOverlays ();
}

#endif /* !KP_PAINSKIN_STANDALONE */
