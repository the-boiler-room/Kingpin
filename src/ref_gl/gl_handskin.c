/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_handskin.c: Runtime synthesis of first-person weapon viewmodel hand skins
 * (256x128 matching models/weapons/v_colt/handskin.tga) from the local player's
 * multiplayer/coop body model + body skin texture.
 */
#define R_LOG_AREA	LA_MODEL
#include "gl_local.h"
#include "gl_rmodel.h"
#include <ctype.h>
#include <math.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE	0x812F
#endif

#define HS_W		256
#define HS_H		128
#define HS_CACHE	8

typedef struct
{
	int			used;
	int			src_texnum;
	int			src_regseq;
	char		model_dir[64];
	image_t		img;
} hs_entry_t;

static hs_entry_t	hs_cache[HS_CACHE];
static int			hs_next_slot;
static float		hs_detail[HS_W * HS_H];
static int			hs_detail_ready;

static int HS_StrContainsI (const char *hay, const char *needle)
{
	size_t nlen;
	const char *p;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k] && tolower ((unsigned char)p[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static void HS_SampleBilinear (const byte *rgba, int w, int h, float u, float v, float out_rgb[3])
{
	float	fx, fy, tx, ty;
	int		x0, y0, x1, y1, c;
	const byte *p00, *p10, *p01, *p11;

	if (u < 0.0f) u = 0.0f; else if (u > 1.0f) u = 1.0f;
	if (v < 0.0f) v = 0.0f; else if (v > 1.0f) v = 1.0f;

	fx = u * (float)(w - 1);
	fy = v * (float)(h - 1);
	x0 = (int)fx;
	y0 = (int)fy;
	x1 = (x0 + 1 < w) ? x0 + 1 : w - 1;
	y1 = (y0 + 1 < h) ? y0 + 1 : h - 1;
	tx = fx - (float)x0;
	ty = fy - (float)y0;

	p00 = rgba + (y0 * w + x0) * 4;
	p10 = rgba + (y0 * w + x1) * 4;
	p01 = rgba + (y1 * w + x0) * 4;
	p11 = rgba + (y1 * w + x1) * 4;

	for (c = 0; c < 3; c++)
	{
		float a = (float)p00[c] * (1.0f - tx) + (float)p10[c] * tx;
		float b = (float)p01[c] * (1.0f - tx) + (float)p11[c] * tx;
		out_rgb[c] = a * (1.0f - ty) + b * ty;
	}
}

static byte *HS_ReadTexRGBA (GLuint texnum, int *out_w, int *out_h)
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

static void HS_EnsureDetailMap (void)
{
	image_t	*ref;
	byte	*src;
	int		sw = 0, sh = 0;
	int		x, y;
	float	hand_sum = 0.0f, hand_n = 0.0f;
	float	wrist_sum = 0.0f, wrist_n = 0.0f;

	if (hs_detail_ready)
		return;

	for (x = 0; x < HS_W * HS_H; x++)
		hs_detail[x] = 1.0f;

	ref = GL_FindImage ("models/weapons/v_colt/handskin.tga", it_skin);
	if (!ref || !ref->texnum)
	{
		hs_detail_ready = 1;
		return;
	}

	src = HS_ReadTexRGBA ((GLuint)ref->texnum, &sw, &sh);
	if (!src)
	{
		hs_detail_ready = 1;
		return;
	}

	/* Compute per-pixel luminance and region means so detail modulates shading around 1.0 */
	for (y = 0; y < HS_H; y++)
	{
		float v = ((float)y + 0.5f) / (float)HS_H;
		for (x = 0; x < HS_W; x++)
		{
			float u = ((float)x + 0.5f) / (float)HS_W;
			float rgb[3], lum;
			HS_SampleBilinear (src, sw, sh, u, v, rgb);
			lum = (0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2]) / 255.0f;
			hs_detail[y * HS_W + x] = lum;
			if (x < 176)
			{
				hand_sum += lum;
				hand_n += 1.0f;
			}
			else
			{
				wrist_sum += lum;
				wrist_n += 1.0f;
			}
		}
	}

	{
		float h_mean = (hand_n > 0.0f && hand_sum > 1e-3f) ? (hand_sum / hand_n) : 0.4f;
		float w_mean = (wrist_n > 0.0f && wrist_sum > 1e-3f) ? (wrist_sum / wrist_n) : 0.4f;
		for (y = 0; y < HS_H; y++)
		{
			for (x = 0; x < HS_W; x++)
			{
				float mean = (x < 176) ? h_mean : w_mean;
				float ratio = hs_detail[y * HS_W + x] / (mean > 0.05f ? mean : 0.05f);
				if (ratio < 0.35f) ratio = 0.35f;
				if (ratio > 1.65f) ratio = 1.65f;
				hs_detail[y * HS_W + x] = ratio;
			}
		}
	}

	free (src);
	hs_detail_ready = 1;
}

/* Estimate arm & hand UV rectangles from a custom body model's lateral-extremity vertices */
static int HS_MeasureCustomArmUV (model_t *body_model,
	float *hu0, float *hv0, float *hu1, float *hv1,
	float *au0, float *av0, float *au1, float *av1)
{
	rmodel_t			*rm;
	const rm_frame_t	*f0;
	const dtrivertx_t	*vf0 = NULL;
	const float			*fp0 = NULL;
	float				max_abs_y = 0.0f;
	float				h_u0 = 1.0f, h_v0 = 1.0f, h_u1 = 0.0f, h_v1 = 0.0f;
	float				a_u0 = 1.0f, a_v0 = 1.0f, a_u1 = 0.0f, a_v1 = 0.0f;
	int					i, h_cnt = 0, a_cnt = 0;

	if (!body_model || body_model->type != mod_alias || !body_model->rm)
		return 0;
	rm = body_model->rm;
	if (rm->num_frames <= 0 || rm->num_verts <= 0 || !rm->verts)
		return 0;
	f0 = &rm->frames[0];
	if (rm->fpos)
		fp0 = rm->fpos;
	else if (rm->vframes)
		vf0 = rm->vframes;
	else
		return 0;

	for (i = 0; i < rm->num_poseverts; i++)
	{
		float y = fp0
			? (fp0[i * 3 + 1] * f0->scale[1] + f0->translate[1])
			: ((float)vf0[i].v[1] * f0->scale[1] + f0->translate[1]);
		float ay = fabsf (y);
		if (ay > max_abs_y)
			max_abs_y = ay;
	}
	if (max_abs_y < 6.0f)
		return 0;

	for (i = 0; i < rm->num_verts; i++)
	{
		unsigned int pv = rm->verts[i].posevert;
		float y, ay, s, t;

		if ((int)pv >= rm->num_poseverts)
			continue;
		y = fp0
			? (fp0[pv * 3 + 1] * f0->scale[1] + f0->translate[1])
			: ((float)vf0[pv].v[1] * f0->scale[1] + f0->translate[1]);
		ay = fabsf (y);
		s = rm->verts[i].st[0];
		t = rm->verts[i].st[1];
		if (s < 0.0f) s = 0.0f; else if (s > 1.0f) s = 1.0f;
		if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;

		if (ay >= max_abs_y * 0.78f)
		{
			if (s < h_u0) h_u0 = s;
			if (s > h_u1) h_u1 = s;
			if (t < h_v0) h_v0 = t;
			if (t > h_v1) h_v1 = t;
			h_cnt++;
		}
		if (ay >= max_abs_y * 0.52f && ay <= max_abs_y * 0.88f)
		{
			if (s < a_u0) a_u0 = s;
			if (s > a_u1) a_u1 = s;
			if (t < a_v0) a_v0 = t;
			if (t > a_v1) a_v1 = t;
			a_cnt++;
		}
	}

	if (h_cnt < 4 || (h_u1 - h_u0) < 0.02f || (h_v1 - h_v0) < 0.02f)
		return 0;
	if (a_cnt < 4 || (a_u1 - a_u0) < 0.02f || (a_v1 - a_v0) < 0.02f)
	{
		a_u0 = h_u0; a_v0 = h_v0; a_u1 = h_u1; a_v1 = h_v1;
	}

	*hu0 = h_u0; *hv0 = h_v0; *hu1 = h_u1; *hv1 = h_v1;
	*au0 = a_u0; *av0 = a_v0; *au1 = a_u1; *av1 = a_v1;
	return 1;
}

image_t *R_BuildHandSkin (struct model_s *body_model, struct image_s *body_skin, const char *model_dir)
{
	int			i, slot = -1;
	byte		*src;
	byte		dst[HS_W * HS_H * 4];
	int			sw = 0, sh = 0;
	float		hu0, hv0, hu1, hv1;
	float		au0, av0, au1, av1;
	int			is_bitch = 0, is_thug_runt = 0;
	const char	*mdir = model_dir ? model_dir : "";
	int			poseverts = 0;
	hs_entry_t	*ent;

	if (!body_skin || !body_skin->texnum || body_skin == r_notexture)
		return NULL;

	/* Cache hit check */
	for (i = 0; i < HS_CACHE; i++)
	{
		if (hs_cache[i].used
			&& hs_cache[i].src_texnum == body_skin->texnum
			&& hs_cache[i].src_regseq == body_skin->registration_sequence
			&& Q_stricmp (hs_cache[i].model_dir, (char *)mdir) == 0)
		{
			hs_cache[i].img.registration_sequence = registration_sequence;
			return &hs_cache[i].img;
		}
	}

	HS_EnsureDetailMap ();

	src = HS_ReadTexRGBA ((GLuint)body_skin->texnum, &sw, &sh);
	if (!src)
		return NULL;

	if (body_model && body_model->type == mod_alias && body_model->rm)
		poseverts = body_model->rm->num_poseverts;

	if (HS_StrContainsI (body_skin->name, "/bitch/") || HS_StrContainsI (body_skin->name, "\\bitch\\")
		|| HS_StrContainsI (mdir, "female_chick") || poseverts == 277)
		is_bitch = 1;
	else if (HS_StrContainsI (body_skin->name, "/thug/") || HS_StrContainsI (body_skin->name, "/runt/")
		|| HS_StrContainsI (mdir, "male_thug") || HS_StrContainsI (mdir, "male_runt")
		|| poseverts == 238 || poseverts == 262)
		is_thug_runt = 1;

	if (is_bitch)
	{
		/* female_chick / bitch: top strip v in [0.04..0.32]; hand [0.04..0.19], cuff+forearm [0.22..0.72] */
		hu0 = 0.04f; hu1 = 0.19f; hv0 = 0.05f; hv1 = 0.30f;
		au0 = 0.22f; au1 = 0.72f; av0 = 0.04f; av1 = 0.32f;
	}
	else if (is_thug_runt)
	{
		/* male_thug / male_runt: bottom strip v in [0.70..0.96]; hand [0.03..0.15], cuff+sleeve [0.18..0.72] */
		hu0 = 0.03f; hu1 = 0.15f; hv0 = 0.70f; hv1 = 0.96f;
		au0 = 0.18f; au1 = 0.72f; av0 = 0.70f; av1 = 0.96f;
	}
	else if (!HS_MeasureCustomArmUV (body_model, &hu0, &hv0, &hu1, &hv1, &au0, &av0, &au1, &av1))
	{
		/* Generic safe fallback: thug/runt bottom arm strip */
		hu0 = 0.03f; hu1 = 0.15f; hv0 = 0.70f; hv1 = 0.96f;
		au0 = 0.18f; au1 = 0.72f; av0 = 0.70f; av1 = 0.96f;
	}

	/* Synthesise 256x128 handskin matching v_colt/handskin.tga layout (hand: x<176, forearm: x>=176) */
	{
		float hand_mean[3] = { 0.0f, 0.0f, 0.0f };
		int sx, sy, x, y;

		/* Compute clean mean hand tone/glove color over the hand swatch to avoid 3rd-person UV seam artifacts */
		for (sy = 0; sy < 8; sy++)
		{
			float sv = hv0 + ((float)sy + 0.5f) / 8.0f * (hv1 - hv0);
			for (sx = 0; sx < 8; sx++)
			{
				float su = hu0 + ((float)sx + 0.5f) / 8.0f * (hu1 - hu0);
				float rgb[3];
				HS_SampleBilinear (src, sw, sh, su, sv, rgb);
				hand_mean[0] += rgb[0];
				hand_mean[1] += rgb[1];
				hand_mean[2] += rgb[2];
			}
		}
		hand_mean[0] /= 64.0f;
		hand_mean[1] /= 64.0f;
		hand_mean[2] /= 64.0f;

		for (y = 0; y < HS_H; y++)
		{
			float ty = ((float)y + 0.5f) / (float)HS_H;
			for (x = 0; x < HS_W; x++)
			{
				float hand_rgb[3], arm_rgb[3], out_rgb[3];
				float detail = hs_detail[y * HS_W + x];
				float blend_arm;
				int c, idx;

				/* Sample hand/finger color: blend clean swatch mean (70%) + local texture (30%) */
				{
					float tx_h = ((float)x + 0.5f) / 176.0f;
					float su, sv;
					if (tx_h > 1.0f) tx_h = 1.0f;
					su = hu0 + tx_h * (hu1 - hu0);
					sv = hv0 + ty * (hv1 - hv0);
					HS_SampleBilinear (src, sw, sh, su, sv, hand_rgb);
					for (c = 0; c < 3; c++)
						hand_rgb[c] = hand_mean[c] * 0.70f + hand_rgb[c] * 0.30f;
				}

				/* Sample wrist cuff & forearm sleeve texture verbatim */
				{
					float tx_a = ((float)(x - 172) + 0.5f) / (float)(HS_W - 172);
					float su, sv;
					if (tx_a < 0.0f) tx_a = 0.0f;
					if (tx_a > 1.0f) tx_a = 1.0f;
					su = au0 + tx_a * (au1 - au0);
					sv = av0 + ty * (av1 - av0);
					HS_SampleBilinear (src, sw, sh, su, sv, arm_rgb);
				}

				/* Smooth 8px transition across exact wrist seam [172..180] */
				if (x <= 172)
					blend_arm = 0.0f;
				else if (x >= 180)
					blend_arm = 1.0f;
				else
					blend_arm = (float)(x - 172) / 8.0f;

				/* Hand region uses crisp finger/knuckle/nail shading; forearm preserves jacket/cuff/tattoo detail */
				{
					float d_hand = 0.35f + 0.65f * detail;
					float d_arm  = 0.82f + 0.18f * detail;
					for (c = 0; c < 3; c++)
					{
						float vh = hand_rgb[c] * d_hand;
						float va = arm_rgb[c] * d_arm;
						float v = vh * (1.0f - blend_arm) + va * blend_arm;
						if (v < 0.0f) v = 0.0f;
						if (v > 255.0f) v = 255.0f;
						out_rgb[c] = v;
					}
				}

				idx = (y * HS_W + x) * 4;
				dst[idx + 0] = (byte)(out_rgb[0] + 0.5f);
				dst[idx + 1] = (byte)(out_rgb[1] + 0.5f);
				dst[idx + 2] = (byte)(out_rgb[2] + 0.5f);
				dst[idx + 3] = 255;
			}
		}
	}

	free (src);

	/* Pick a free or oldest cache slot */
	for (i = 0; i < HS_CACHE; i++)
	{
		if (!hs_cache[i].used)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
	{
		slot = hs_next_slot;
		hs_next_slot = (hs_next_slot + 1) % HS_CACHE;
	}

	ent = &hs_cache[slot];
	if (!ent->img.texnum)
	{
		GLuint tid = 0;
		qglGenTextures (1, &tid);
		ent->img.texnum = (int)tid;
	}
	if (!ent->img.texnum)
	{
		return NULL;
	}

	Com_sprintf (ent->img.name, sizeof(ent->img.name), "*handskin_%d", slot);
	ent->img.type = it_skin;
	ent->img.width = ent->img.upload_width = HS_W;
	ent->img.height = ent->img.upload_height = HS_H;
	ent->img.has_alpha = false;
	ent->img.sl = ent->img.tl = 0.0f;
	ent->img.sh = ent->img.th = 1.0f;
	ent->img.registration_sequence = registration_sequence;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)ent->img.texnum);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, HS_W, HS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, dst);
	gl_state.currenttextures[0] = -1;

	ent->used = 1;
	ent->src_texnum = body_skin->texnum;
	ent->src_regseq = body_skin->registration_sequence;
	strncpy (ent->model_dir, mdir, sizeof(ent->model_dir) - 1);
	ent->model_dir[sizeof(ent->model_dir) - 1] = 0;

	return &ent->img;
}

void R_PruneUnusedHandSkins (void)
{
	int i;

	for (i = 0; i < HS_CACHE; i++)
	{
		if (!hs_cache[i].used)
			continue;
		if (hs_cache[i].img.registration_sequence == registration_sequence)
			continue;
		if (hs_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)hs_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
		memset (&hs_cache[i], 0, sizeof(hs_cache[i]));
	}
}

void R_FlushHandSkinCache (void)
{
	int i;

	for (i = 0; i < HS_CACHE; i++)
	{
		if (hs_cache[i].img.texnum)
		{
			GLuint tid = (GLuint)hs_cache[i].img.texnum;
			qglDeleteTextures (1, &tid);
		}
	}
	memset (hs_cache, 0, sizeof(hs_cache));
	hs_next_slot = 0;
}

void R_ShutdownHandSkins (void)
{
	R_FlushHandSkinCache ();
	hs_detail_ready = 0;
}
