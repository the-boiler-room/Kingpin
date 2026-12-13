/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_hudfx.h: Client-side HUD feedback effects (hurt direction edge gradient indicator).
 */
#ifndef CL_HUDFX_H
#define CL_HUDFX_H

void CL_Hurt_Init (void);
void CL_Hurt_Clear (void);

/* Combat event recorders (called as messages arrive during CL_ParseMessages) */
void CL_Hurt_RecordExplosion (const vec3_t pos);
void CL_Hurt_RecordMuzzle (int entnum, const vec3_t origin, const vec3_t angles, int weapon, qboolean is_local);
void CL_Hurt_RecordImpact (const vec3_t pos, const vec3_t dir, qboolean has_dir);
void CL_Hurt_RecordSound (int entnum, const vec3_t pos, qboolean has_pos, int channel, const char *sound_name);

/* Frame queue (called in CL_ParseFrame) and packet-end resolver (called after CL_ParseMessages) */
void CL_Hurt_QueueFrame (const frame_t *oldframe, const frame_t *newframe);
void CL_Hurt_FlushPacket (void);

void CL_Hurt_Draw (void);

#endif /* CL_HUDFX_H */
