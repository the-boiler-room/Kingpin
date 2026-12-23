/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_kpxmenu.h: Wide, scrollable Options -> KPX Features modal window with
 * dynamic category tabs, live search, preset switcher, italic default labels,
 * restart apply action, and two-way launcher active.cfg profile sync.
 */
#ifndef CL_KPXMENU_H
#define CL_KPXMENU_H

qboolean CL_KPXMenu_IsOpen (void);
void     CL_KPXMenu_Open (void);
void     CL_KPXMenu_Close (void);

/* Input hooks */
qboolean CL_KPXMenu_KeyEvent (int key, qboolean down);
qboolean CL_KPXMenu_CharEvent (int ch);
void     CL_KPXMenu_MousePos (int win_x, int win_y);
void     CL_KPXMenu_VRMousePos (int win_x, int win_y);

/* Rendering hook (called from SCR_UpdateScreen) */
void     CL_KPXMenu_Draw (void);

#endif /* CL_KPXMENU_H */
