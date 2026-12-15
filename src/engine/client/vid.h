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
// vid.h -- video driver defs

typedef struct vrect_s
{
	int				x,y,width,height;
} vrect_t;

typedef struct
{
	int		width;		
	int		height;
} viddef_t;

extern	viddef_t	viddef;				// global video state
extern	cvar_t		*vid_ref, *vid_fullscreen, *vid_gamma, *vid_nativefs;	// the video menu's settings (win32/vid_dll.c, sdl/vid_sdl.c)

// Video module initialisation etc
void	VID_Init (void);
void	VID_Shutdown (void);
void	VID_CheckChanges (void);
void	VID_PumpEvents (void);

// the video modes the menu offers (classic modes + the display's modes + the current size)
typedef struct
{
	int		width, height;
	int		classic;		// classic gl_mode number (0-6), or -1
} vidlistmode_t;

int		VID_BuildModeList( void );
const vidlistmode_t *VID_ListMode( int i );
qboolean VID_ParseSize( const char *s, int *width, int *height );
qboolean VID_DesktopSize( int *width, int *height );

void	VID_MenuInit( void );
void	VID_MenuDraw( void );
const char *VID_MenuKey( int );
