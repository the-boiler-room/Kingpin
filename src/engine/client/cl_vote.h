/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_vote.h: Client-side F4 on-demand voting GUI and lower-left slide-in active vote HUD.
 */
#ifndef CL_VOTE_H
#define CL_VOTE_H

void CL_Vote_Init (void);
void CL_Vote_ClearState (void);
void CL_Vote_InvalidateTextures (void);

qboolean CL_Vote_IsMenuOpen (void);
qboolean CL_Vote_IsActive (void);

void CL_Vote_OpenMenu (void);
void CL_Vote_CloseMenu (void);
void CL_Vote_ToggleMenu (void);

/* Input hooks */
qboolean CL_Vote_KeyEvent (int key, qboolean down);
qboolean CL_Vote_CharEvent (int ch);
void CL_Vote_MousePos (int win_x, int win_y);
void CL_Vote_VRMousePos (int win_x, int win_y);
void CL_Vote_MouseDelta (float dx, float dy);

/* Configurable vote keys (defaults F4 menu, F1-F3 situational Yes/No/Abstain) */
int CL_Vote_GetKey (int slot);
qboolean CL_Vote_SetKey (int slot, int keynum, qboolean *out_clear_regular);
void CL_Vote_ClearKey (int slot);
void CL_Vote_OnRegularKeyBound (int keynum);
qboolean CL_Vote_ControlsVisible (void);

/* Network / protocol hooks */
qboolean CL_Vote_HandlePatchCmd (const char *s);
qboolean CL_Vote_ObservePrint (int print_level, const char *msg);
void CL_Vote_ObserveServer (const netadr_t *adr, const char *hostname, const char *mapname,
	const char *gametype, int numplayers, int maxplayers, int ping);

/* Refresh public server browser quietly while in-game (implemented in cl_main.c) */
void CL_RefreshPublicServers (void);

/* Rendering hooks (called from SCR_UpdateScreen) */
void CL_Vote_DrawHud (void);
void CL_Vote_DrawMenu (void);

#endif /* CL_VOTE_H */
