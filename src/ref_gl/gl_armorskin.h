/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_armorskin.h: Visual armor wear-state & Bagman/TDM team-colored plating
 * skin overrides and procedural texture synthesis.
 *
 * The packed integer passed to R_BuildArmorWearSkin encodes:
 *   bits  0..3 : wear_state (0 = intact, 1 = damaged, 2 = heavily worn)
 *   bits  8..9 : team       (0 = neutral charcoal, 1 = Dragons crimson, 2 = Nikki ochre-gold)
 *   bits 10..11: zone       (0 = head, 1 = body, 2 = legs)
 *   bit  12    : heavy      (0 = light armor, 1 = heavy armor)
 * Plain values 0..2 remain fully backward-compatible (neutral team).
 */
#ifndef GL_ARMORSKIN_H
#define GL_ARMORSKIN_H

#define KPX_AS_WEAR(k)		((k) & 0x0F)
#define KPX_AS_TEAM(k)		(((k) >> 8) & 0x03)
#define KPX_AS_ZONE(k)		(((k) >> 10) & 0x03)
#define KPX_AS_HEAVY(k)		(((k) >> 12) & 0x01)

struct image_s	*R_BuildArmorWearSkin (struct image_s *base_skin, int wear_state);
void			R_PruneUnusedArmorSkins (void);
void			R_FlushArmorSkinCache (void);
void			R_ShutdownArmorSkins (void);

#endif	/* GL_ARMORSKIN_H */
