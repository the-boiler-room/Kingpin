/*
Copyright (C) 1997-2001 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// screen.h

void	SCR_Init (void);

void	SCR_UpdateScreen (void);
void	SCR_ScreenShot_f (void);
extern int	scr_shot_flags;

void	SCR_SizeUp (void);
void	SCR_SizeDown (void);
void	SCR_CenterPrint (char *str);
void	SCR_BeginLoadingPlaque (void);
void	SCR_EndLoadingPlaque (void);

void	SCR_DebugGraph (float value, int color);

void	SCR_TouchPics (void);

void SCR_DrawField (int x, int y, int color, int width, int value, int *offsets);	// 6th parameter = x,y offset pairs per digit (NULL = none)
float SCR_CrosshairSize (void);		// crosshairsize (cl_view.c): the crosshair picture's scale
const float *SCR_CrosshairColor (void);	// crosshaircolor (cl_view.c): the crosshair's tint (rgba), NULL = untinted
void SCR_DrawCrosshairName (void);	// name of the player under the crosshair, team coloured
extern	int			scr_stoprender;	// set by PF_StopRender, cleared by SCR_EndLoadingPlaque; SCR_UpdateScreen then draws the loading plaque

void	SCR_RunConsole (void);

extern	float		scr_con_current;
extern	float		scr_conlines;		// lines of console to display

extern	int			sb_lines;

extern	cvar_t		*scr_viewsize;
extern	cvar_t		*scr_hud;		// Kingpin: Cvar_Get("scr_hud", "2"), cycled by svc_hud
extern	cvar_t		*crosshair;

extern	vrect_t		scr_vrect;		// position of render window

extern	char		crosshair_pic[MAX_QPATH];
extern	int			crosshair_width, crosshair_height;

void SCR_AddDirtyPoint (int x, int y);
void SCR_DirtyScreen (void);

//
// scr_cin.c
//
extern	int			cin_video_playing;	// SCR_PlayCinematic sets 1 for a .cin video, 0 for a still image
int SCR_DrawCinematicImage (void);	// still image from SCR_PlayCinematic (fade, then the main menu for credits.tga); returns 0 (credits.tga / fade finished: main menu drawn) or 1 (image drawn with fade)
void SCR_PlayCinematic (char *name);
qboolean SCR_DrawCinematic (void);
void SCR_RunCinematic (void);
void SCR_StopCinematic (void);
void SCR_FinishCinematic (void);

