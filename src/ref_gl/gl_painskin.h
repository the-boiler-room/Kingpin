/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_painskin.h: Runtime composited pain-skin overlay fallback for player/actor
 * skins that do not ship native *_p1.tga / *_p2.tga files (including Crash Squad,
 * Crenshaw Mafia, VIP, and custom skins).
 *
 * Uses deduplicated RGBA overlays from AliasConradColdwood's KPPainSkin v2
 * (embedded in gl_painskin_data.h), decoded lazily and cached per
 * (base_texnum, registration_sequence, pain_tier).
 */
#ifndef GL_PAINSKIN_H
#define GL_PAINSKIN_H

typedef enum
{
	PS_ARCH_THUG = 0,
	PS_ARCH_RUNT = 1,
	PS_ARCH_BITCH = 2
} ps_arch_t;

typedef enum
{
	PS_PART_NONE = 0,
	PS_PART_HEAD = 1,
	PS_PART_BODY = 2,
	PS_PART_LEGS = 3
} ps_part_t;

/* Pure standalone helpers (also unit-tested in tools/validate/painskin_test.c) */
int		R_PainSkinClassify (const char *skin_name, ps_arch_t *out_arch, ps_part_t *out_part);
int		R_PainSkinCompositeRGBA (unsigned char *base_rgba, int bw, int bh,
			ps_arch_t arch, ps_part_t part, int level);
void	R_PainSkinFreeOverlays (void);

#ifndef KP_PAINSKIN_STANDALONE
struct image_s	*R_BuildPainSkinOverlay (struct image_s *base_skin, int level);
struct image_s	*R_PainSkinBaseImage (struct image_s *img);
void			R_PruneUnusedPainSkins (void);
void			R_FlushPainSkinCache (void);
void			R_ShutdownPainSkins (void);
#endif

#endif /* GL_PAINSKIN_H */
