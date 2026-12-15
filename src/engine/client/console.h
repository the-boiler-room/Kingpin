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

//
// console
//

// the text grid is a view of the log ring (kplog.h), rebuilt from it when the width or the console's log
// levels change, so it can be larger than the original's 32 KB (which held about 300 lines at 4K) and resizing loses nothing.
#define		CON_TEXTSIZE	262144
#define		CON_MINWIDTH	38
#define		CON_MAXLINES	(CON_TEXTSIZE / CON_MINWIDTH + 1)

// one notify time per line, indexed modulo totallines (the original's index ran past the array after 32768 lines)
#define	NUM_CON_TIMES CON_MAXLINES
typedef struct
{
	qboolean	initialized;

	char	text[CON_TEXTSIZE];
	int		current;		// line where next message will be printed
	int		x;				// offset in current line for next print
	int		display;		// bottom of console displays this line

	int		ormask;			// high bit mask for colored characters (unused, chat is a record flag)

	int 	linewidth;		// characters across screen
	int		totallines;		// total lines in console scrollback

	float	cursorspeed;

	int		vislines;

	float	times[NUM_CON_TIMES];	// cls.realtime time the line was generated
								// for transparent notify lines (0: the line does not show in the notify area)
	unsigned char	color[CON_MAXLINES];	// index into con_colors of the line's colour (set when the line is printed)
	unsigned char	continued[CON_MAXLINES];	// 1: the line carries on the one before it (the text wrapped at the line width)
	unsigned char	notify_kind[CON_MAXLINES];	// CL_NOTIFY_NORMAL / CL_NOTIFY_KILLER / CL_NOTIFY_VICTIM
} console_t;

extern	console_t	con;
extern	cvar_t		*con_scale;		// the console's 2D scale (0 = automatic, 1 = original)

void Con_DrawCharacter (int cx, int line, int num);

void Con_CheckResize (void);
void Con_Init (void);
void Con_DrawConsole (float frac);
void Con_Print (char *txt);
void Con_CenteredPrint (char *text);
void Con_Clear_f (void);
void Con_DrawNotify (void);
void Con_ClearNotify (void);
void Con_ClearNotifyNonChat (void);
void Con_ClearNotifyKeepChat (void);
void Con_SaveHistory (void);			// conhist.txt: the typed lines, when con_history is set
void Con_ScrollToTop (void);
void Con_ToggleConsole_f (void);
void Con_SetStatus (const char *text);		// a transient status line (loading progress); NULL or "" clears it
int Con_ServerPrintFlags (qboolean chat, int code, const char *text);	// svc_print's record flags: chat, the lines' colour
