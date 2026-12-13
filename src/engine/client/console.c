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
// console.c

#include <ctype.h>
#include "client.h"
#include "cl_hudcore.h"
#include "cl_vote.h"
#include "cl_kpx_fx.h"

float	con_notify_color[3] = {1, 1, 1};
float	con_mul;
int		con_chat_top_y = 0;


#define CON_TIME(line)	con.times[(line) % con.totallines]	// modulo (the original indexed past the array)
#define CON_LEVEL(line)	con.level[(line) % con.totallines]
#define CON_KIND(line)	con.notify_kind[(line) % con.totallines]
#define CON_SRV_TEAM(line)	con_srv_team[(line) % con.totallines]

console_t	con;
static unsigned char	con_srv_team[CON_MAXLINES];

static unsigned	con_clear_seq;		// records before this one stay cleared when the text is rebuilt
static char		con_status[128];	// the status line (Con_SetStatus)
static void		Con_Rebuild (void);
static void		Con_LogSink (int area, int level, int flags, const char *fragment, unsigned seq);
static const char *Con_LocalPlayerName (void);

cvar_t		*con_notifytime;
cvar_t		*con_autosize;
cvar_t		*con_scale;
cvar_t		*con_highres;
// as the community patch's options (names and meanings as its menu; defaults: the original game)
cvar_t		*con_brightness;	// console background brightness, 0..1 (1)
cvar_t		*con_alpha;			// console background opacity in a running game, 0..1 (1)
cvar_t		*con_maxwidth;		// console line width in characters, 0 = full width (0)
cvar_t		*con_notifylines;	// notify lines at the top of the screen (4, Quake II's)
cvar_t		*cl_chatlines;		// chat lines shown at once, wrapped lines counted (8, kingpin.exe's)
cvar_t		*cl_kill_highlight;	// highlight local kills (yellow) and deaths (pink), pinned at top >= 3s
cvar_t		*cl_kill_stats;		// fold killer health & light/heavy armor inline on death messages
cvar_t		*cl_server_feed;	// route non-death server messages to a feed above chat

#define CON_KILLSTATS_SLOTS	32
typedef struct
{
	int				line;
	cl_kill_stats_t	stats;
} con_killstats_entry_t;

static con_killstats_entry_t	con_killstats[CON_KILLSTATS_SLOTS];
static int						con_killstats_head = 0;

static void Con_ClearKillerStats (void)
{
	int i;
	for (i = 0; i < CON_KILLSTATS_SLOTS; i++)
		con_killstats[i].line = -1;
	con_killstats_head = 0;
}

static const cl_kill_stats_t *Con_FindKillerStats (int line)
{
	int i;
	if (line < 0)
		return NULL;
	for (i = 0; i < CON_KILLSTATS_SLOTS; i++)
	{
		if (con_killstats[i].line == line)
			return &con_killstats[i].stats;
	}
	return NULL;
}

static qboolean Con_LineContainsCI (int line, const char *needle)
{
	char		buf[256];
	const char	*src;
	int			len, i;
	size_t		nlen;

	if (!needle || !needle[0] || line < 0 || con.totallines <= 0 || con.linewidth <= 0)
		return false;
	src = con.text + (line % con.totallines) * con.linewidth;
	len = con.linewidth;
	if (len >= (int)sizeof(buf))
		len = (int)sizeof(buf) - 1;
	for (i = 0; i < len; i++)
		buf[i] = (char)(src[i] & 0x7f);
	while (len > 0 && buf[len - 1] == ' ')
		len--;
	buf[len] = 0;

	nlen = strlen (needle);
	for (i = 0; buf[i]; i++)
	{
		size_t k = 0;
		while (k < nlen && buf[i + k] && tolower ((unsigned char)buf[i + k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return true;
	}
	return false;
}

static qboolean Con_AttachKillerStats (const cl_kill_stats_t *ks)
{
	int	min_line;
	int	line;
	int	best_victim_match = -1;
	int	best_victim_any = -1;
	int	best_obit_match = -1;
	int	checked = 0;

	if (!ks || !con.initialized || con.totallines <= 0)
		return false;

	min_line = con.current - con.totallines + 1;
	if (min_line < 0)
		min_line = 0;

	for (line = con.current; line >= min_line && checked < 10; line--, checked++)
	{
		int t = (int)CON_TIME(line);
		int k = (int)CON_KIND(line);
		int age;

		if (t == 0)
			continue;
		if (k == CL_NOTIFY_SERVER || k == CL_NOTIFY_SUPPRESSED)
			continue;
		if (Con_FindKillerStats (line))
			continue;

		age = cls.realtime - t;
		if (age < 0 || age > 2000)
			continue;

		if (k == CL_NOTIFY_VICTIM)
		{
			if (best_victim_any < 0)
				best_victim_any = line;
			if (best_victim_match < 0 && Con_LineContainsCI (line, ks->killer_name))
				best_victim_match = line;
		}
		else if (best_obit_match < 0 && Con_LineContainsCI (line, ks->killer_name))
		{
			best_obit_match = line;
		}
	}

	line = (best_victim_match >= 0) ? best_victim_match
		: (best_victim_any >= 0) ? best_victim_any : best_obit_match;
	if (line < 0)
		return false;

	con_killstats[con_killstats_head].line = line;
	con_killstats[con_killstats_head].stats = *ks;
	con_killstats_head = (con_killstats_head + 1) % CON_KILLSTATS_SLOTS;
	return true;
}


#define		MAXCMDLINE	256
extern	char	key_lines[32][MAXCMDLINE];
extern	int		edit_line;
extern	int		key_linepos;
		

void DrawString (int x, int y, char *s)
{
	if (!s || !s[0])
		return;
	CL_KPX_DrawConText (x, y, s, (int)strlen (s), 8, 0, NULL, 1.0f, false, true);
}

void DrawAltString (int x, int y, char *s)
{
	if (!s || !s[0])
		return;
	CL_KPX_DrawConText (x, y, s, (int)strlen (s), 8, 0x80, NULL, 1.0f, false, true);
}

void DrawStringScoreboard (int x, int y, char *s, int arg4)
{
	CL_KPX_DrawScoreText (x, y, s, (const float *)arg4, 1.0f, 1.0f, false, true, true);
}


void Key_ClearTyping (void)
{
	key_lines[edit_line][1] = 0;	// clear any typing
	key_linepos = 1;
}

/*
================
Con_ToggleConsole_f
================
*/
void Con_ToggleConsole_f (void)
{
	CL_Vote_CloseMenu ();
	SCR_EndLoadingPlaque ();	// get rid of loading plaque

	if (cls.state == ca_disconnected && cls.key_dest != key_menu)
	{
		M_Menu_Main_f ();
		return;
	}

	Key_ClearTyping ();
	Con_ClearNotify ();

	if (cls.key_dest == key_console)
	{
		M_ForceMenuOff ();
		Cvar_Set ("paused", "0");
	}
	else
	{
		M_ForceMenuOff ();
		cls.key_dest = key_console;	

		if (Cvar_VariableValue ("maxclients") == 1 
			&& Com_ServerState () && !cl.attractloop)
			Cvar_Set ("paused", "1");
	}
}

/*
================
Con_ToggleChat_f
================
*/
void Con_ToggleChat_f (void)
{
	Key_ClearTyping ();

	if (cls.key_dest == key_console)
	{
		if (cls.state == ca_active)
		{
			M_ForceMenuOff ();
			cls.key_dest = key_game;
		}
	}
	else
		cls.key_dest = key_console;
	
	Con_ClearNotify ();
}

/*
================
Con_Clear_f
================
*/
void Con_Clear_f (void)
{
	con_clear_seq = KPLog_Next ();		// a rebuild leaves the cleared records out
	Con_Rebuild ();
}

static void Con_KillTest_f (void)
{
	const char *me = Con_LocalPlayerName ();
	if (!me || !me[0])
		me = "Player";
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, va ("Blunt bows to %s's Tommygun\n", me));
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, va ("%s was maimed by Rossi's H.M.G.\n", me));
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, "Rossi had + 90  LH 100  HB 10  HL 50\n");
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, va ("%s couldn't escape Thug's blast\n", me));
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, "Thug had + 42  HH 80  LB 50  LL 25\n");
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, "Fingers accepted Kingpin's load\n");
	Com_PrintText (LA_GAME, LL_INFO, 0, "You got the Tommygun\n");
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, "Rossi deposited $180\n");
	Com_PrintText (LA_GAME, LL_INFO, LF_OBIT, "Blunt stole $50 from Dragons's safe!\n");
	Com_PrintText (LA_GAME, LL_INFO, 0, "Lamont entered the game\n");
}

						
/*
================
Con_Dump_f

Save the console contents out to a file
================
*/
void Con_Dump_f (void)
{
	int		l, x;
	char	*line;
	FILE	*f;
	char	buffer[1024];
	char	name[MAX_OSPATH];

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("usage: condump <filename>\n");
		return;
	}

	Com_sprintf (name, sizeof(name), "%s/%s.txt", FS_Gamedir(), Cmd_Argv(1));

	Com_Printf ("Dumped console text to %s.\n", name);
	FS_CreatePath (name);
	f = fopen (name, "w");
	if (!f)
	{
		Com_Printf ("ERROR: couldn't open.\n");
		return;
	}

	// skip empty lines
	for (l = con.current - con.totallines + 1 ; l <= con.current ; l++)
	{
		line = con.text + (l%con.totallines)*con.linewidth;
		for (x=0 ; x<con.linewidth ; x++)
			if (line[x] != ' ')
				break;
		if (x != con.linewidth)
			break;
	}

	// write the remaining lines
	buffer[con.linewidth] = 0;
	for ( ; l <= con.current ; l++)
	{
		line = con.text + (l%con.totallines)*con.linewidth;
		for (x = 0; x < con.linewidth; x++)
			buffer[x] = (char)(line[x] & 0x7f);
		for (x=con.linewidth-1 ; x>=0 ; x--)
		{
			if (buffer[x] == ' ')
				buffer[x] = 0;
			else
				break;
		}

		fprintf (f, "%s\n", buffer);
	}

	fclose (f);
}

						
/*
================
Con_ClearNotify
================
*/
void Con_ClearNotify (void)
{
	int		i;
	
	for (i=0 ; i<NUM_CON_TIMES ; i++)
	{
		con.times[i] = 0;
		con.notify_kind[i] = CL_NOTIFY_NORMAL;
		con_srv_team[i] = KPX_TEAMCOLOR_NONE;
	}
}

void Con_ClearNotifyNonChat (void)
{
	int		i;

	for (i = 0; i < NUM_CON_TIMES; i++)
	{
		if (!(con.level[i] & 0x80))
		{
			con.times[i] = 0;
			con.notify_kind[i] = CL_NOTIFY_NORMAL;
			con_srv_team[i] = KPX_TEAMCOLOR_NONE;
		}
	}
}

						
/*
================
Con_MessageMode_f
================
*/
void Con_MessageMode_f (void)
{
	chat_team = false;
	cls.key_dest = key_message;
}

/*
================
Con_MessageMode2_f
================
*/
void Con_MessageMode2_f (void)
{
	chat_team = true;
	cls.key_dest = key_message;
}

/*
Console scale (con_scale: 0 = automatic from the screen height, 1 = original, larger = that factor).
The text is laid out and drawn in a virtual screen of width/s x height/s (re.Set2DScale, as the HUD); the background
picture is drawn first on the real screen so it still fills it.
*/
extern float SCR_ConScale (void);
static float con_s = 1;		// scale in effect for this frame's console drawing
static int ConVW (void)
{
	return (int)(viddef.width / SCR_ConScale ());
}

static int ConVH (void)
{
	return (int)(viddef.height / SCR_ConScale ());
}

static int ConCharStep (void)
{
	return (Cvar_VariableValue ("r_conchar_high") != 0.0f) ? 5 : 8;
}

static void Con_DrawSolidQuad (float x0, float y0, float x1, float y1,
	float x2, float y2, float x3, float y3,
	float cr, float cg, float cb, float ca)
{
	float xy[8];
	float rgba[16];
	int i;

	xy[0] = x0; xy[1] = y0;
	xy[2] = x1; xy[3] = y1;
	xy[4] = x2; xy[5] = y2;
	xy[6] = x3; xy[7] = y3;
	for (i = 0; i < 4; i++)
	{
		rgba[i * 4 + 0] = cr;
		rgba[i * 4 + 1] = cg;
		rgba[i * 4 + 2] = cb;
		rgba[i * 4 + 3] = ca;
	}
	re.DrawQuadRGBA (xy, rgba);
}

static void Con_DrawRoundedPill (float x, float y, float w, float h, float r,
	float cr, float cg, float cb, float ca)
{
	static const float c[5] = { 1.00000f, 0.92388f, 0.70711f, 0.38268f, 0.00000f };
	static const float s[5] = { 0.00000f, 0.38268f, 0.70711f, 0.92388f, 1.00000f };
	float cx, cy;

	if (w <= 0.0f || h <= 0.0f || ca <= 0.002f)
		return;
	if (r > w * 0.5f)
		r = w * 0.5f;
	if (r > h * 0.5f)
		r = h * 0.5f;

	if (re.DrawQuadRGBA)
	{
		/* Center full-height body + left/right inner bands (zero overlap) */
		Con_DrawSolidQuad (x + r, y, x + w - r, y, x + w - r, y + h, x + r, y + h, cr, cg, cb, ca);
		if (h > r * 2.0f)
		{
			Con_DrawSolidQuad (x, y + r, x + r, y + r, x + r, y + h - r, x, y + h - r, cr, cg, cb, ca);
			Con_DrawSolidQuad (x + w - r, y + r, x + w, y + r, x + w, y + h - r, x + w - r, y + h - r, cr, cg, cb, ca);
		}

		/* Top-left corner arc */
		cx = x + r; cy = y + r;
		Con_DrawSolidQuad (cx, cy, cx - r * c[0], cy - r * s[0], cx - r * c[1], cy - r * s[1], cx - r * c[2], cy - r * s[2], cr, cg, cb, ca);
		Con_DrawSolidQuad (cx, cy, cx - r * c[2], cy - r * s[2], cx - r * c[3], cy - r * s[3], cx - r * c[4], cy - r * s[4], cr, cg, cb, ca);

		/* Top-right corner arc */
		cx = x + w - r; cy = y + r;
		Con_DrawSolidQuad (cx, cy, cx + r * s[0], cy - r * c[0], cx + r * s[1], cy - r * c[1], cx + r * s[2], cy - r * c[2], cr, cg, cb, ca);
		Con_DrawSolidQuad (cx, cy, cx + r * s[2], cy - r * c[2], cx + r * s[3], cy - r * c[3], cx + r * s[4], cy - r * c[4], cr, cg, cb, ca);

		/* Bottom-right corner arc */
		cx = x + w - r; cy = y + h - r;
		Con_DrawSolidQuad (cx, cy, cx + r * c[0], cy + r * s[0], cx + r * c[1], cy + r * s[1], cx + r * c[2], cy + r * s[2], cr, cg, cb, ca);
		Con_DrawSolidQuad (cx, cy, cx + r * c[2], cy + r * s[2], cx + r * c[3], cy + r * s[3], cx + r * c[4], cy + r * s[4], cr, cg, cb, ca);

		/* Bottom-left corner arc */
		cx = x + r; cy = y + h - r;
		Con_DrawSolidQuad (cx, cy, cx - r * s[0], cy + r * c[0], cx - r * s[1], cy + r * c[1], cx - r * s[2], cy + r * c[2], cr, cg, cb, ca);
		Con_DrawSolidQuad (cx, cy, cx - r * s[2], cy + r * c[2], cx - r * s[3], cy + r * c[3], cx - r * s[4], cy + r * c[4], cr, cg, cb, ca);
	}
	else if (re.DrawFillRGBAlpha)
	{
		/* Legacy ref_gl fallback: stepped rounded corners */
		int ix = (int)x, iy = (int)y, iw = (int)w, ih = (int)h;
		if (ih >= 5 && iw >= 6)
		{
			re.DrawFillRGBAlpha (ix + 2, iy, iw - 4, 1, cr, cg, cb, ca);
			re.DrawFillRGBAlpha (ix + 1, iy + 1, iw - 2, 1, cr, cg, cb, ca);
			re.DrawFillRGBAlpha (ix, iy + 2, iw, ih - 4, cr, cg, cb, ca);
			re.DrawFillRGBAlpha (ix + 1, iy + ih - 2, iw - 2, 1, cr, cg, cb, ca);
			re.DrawFillRGBAlpha (ix + 2, iy + ih - 1, iw - 4, 1, cr, cg, cb, ca);
		}
		else
		{
			re.DrawFillRGBAlpha (ix, iy, iw, ih, cr, cg, cb, ca);
		}
	}
}

enum
{
	STAT_ICON_HEALTH = 0,
	STAT_ICON_LH,
	STAT_ICON_HH,
	STAT_ICON_LB,
	STAT_ICON_HB,
	STAT_ICON_LL,
	STAT_ICON_HL
};

static void Con_DrawStatIcon (int x, int y, int kind, float fade)
{
	/* Crisp 9x9 monochrome micro-icons with dark outlines matching Kingpin's gritty HUD aesthetic.
	   Health = bright white medical cross; Light armor = clean silver slim silhouettes;
	   Heavy armor = bold bright-white reinforced silhouettes with pure-white highlight accents. */
	static const float dk = 0.07f;
	static const float hp = 0.96f;
	static const float lt = 0.78f;
	static const float hv = 0.94f;
	static const float hi = 1.00f;
	float a = 0.98f * fade;

	if (a <= 0.01f)
		return;

	/* Prefer embedded supersampled 32x32 RGBA monochrome icons (Option 1 Health + Option A Armor) */
	if (re.DrawStretchPicAlpha)
	{
		static const char *const stat_icon_pics[7] = {
			"/pics/kpx_hp_icon.tga",
			"/pics/kpx_armor_lh.tga",
			"/pics/kpx_armor_hh.tga",
			"/pics/kpx_armor_lb.tga",
			"/pics/kpx_armor_hb.tga",
			"/pics/kpx_armor_ll.tga",
			"/pics/kpx_armor_hl.tga"
		};
		if (kind >= STAT_ICON_HEALTH && kind <= STAT_ICON_HL)
		{
			re.DrawStretchPicAlpha (x, y, 9, 9, (char *)stat_icon_pics[kind], a);
			return;
		}
	}

	if (!re.DrawFillRGBAlpha)
		return;

	switch (kind)
	{
	case STAT_ICON_HEALTH:
		/* Fallback 9x9 dark cross halo + crisp monochrome white medical cross */
		re.DrawFillRGBAlpha (x + 2, y + 0, 5, 9, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 0, y + 2, 9, 5, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 3, y + 1, 3, 7, hp, hp, hp, a);
		re.DrawFillRGBAlpha (x + 1, y + 3, 7, 3, hp, hp, hp, a);
		break;

	case STAT_ICON_LH:
		/* Light Helmet: sleek open-face cap/dome + small brim (silver monochrome) */
		re.DrawFillRGBAlpha (x + 1, y + 1, 7, 5, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 0, y + 4, 9, 3, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 2, y + 2, 5, 3, lt, lt, lt, a);
		re.DrawFillRGBAlpha (x + 1, y + 5, 7, 1, lt, lt, lt, a);
		break;

	case STAT_ICON_HH:
		/* Heavy Helmet: full combat/riot helmet with dark visor slit & cheek guards (bright monochrome) */
		re.DrawFillRGBAlpha (x + 1, y + 0, 7, 2, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 0, y + 1, 9, 8, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 2, y + 1, 5, 2, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 3, y + 1, 3, 1, hi, hi, hi, a);
		re.DrawFillRGBAlpha (x + 1, y + 3, 7, 1, hv, hv, hv, a);
		/* Dark visor band across y+4..5 with armored cheek plates */
		re.DrawFillRGBAlpha (x + 1, y + 4, 1, 4, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 7, y + 4, 1, 4, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 2, y + 6, 5, 2, hv, hv, hv, a);
		break;

	case STAT_ICON_LB:
		/* Light Body: slim sleeveless vest/shirt with neck cutout (silver monochrome) */
		re.DrawFillRGBAlpha (x + 1, y + 0, 7, 9, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 2, y + 1, 1, 2, lt, lt, lt, a);
		re.DrawFillRGBAlpha (x + 6, y + 1, 1, 2, lt, lt, lt, a);
		re.DrawFillRGBAlpha (x + 2, y + 3, 5, 5, lt, lt, lt, a);
		break;

	case STAT_ICON_HB:
		/* Heavy Body: broad tactical plate armor with shoulder pauldrons & chest plate (bright monochrome) */
		re.DrawFillRGBAlpha (x + 0, y + 0, 9, 4, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 1, y + 3, 7, 6, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 1, y + 1, 2, 2, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 6, y + 1, 2, 2, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 2, y + 3, 5, 5, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 3, y + 3, 3, 1, hi, hi, hi, a);
		re.DrawFillRGBAlpha (x + 2, y + 5, 5, 1, dk, dk, dk, a);
		break;

	case STAT_ICON_LL:
		/* Light Legs: slim pair of pants (silver monochrome) */
		re.DrawFillRGBAlpha (x + 1, y + 0, 7, 4, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 1, y + 3, 3, 6, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 5, y + 3, 3, 6, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 2, y + 1, 5, 2, lt, lt, lt, a);
		re.DrawFillRGBAlpha (x + 2, y + 3, 1, 5, lt, lt, lt, a);
		re.DrawFillRGBAlpha (x + 6, y + 3, 1, 5, lt, lt, lt, a);
		break;

	case STAT_ICON_HL:
		/* Heavy Legs: wide armored greaves with heavy belt & knee plates (bright monochrome) */
		re.DrawFillRGBAlpha (x + 0, y + 0, 9, 4, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 0, y + 3, 4, 6, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 5, y + 3, 4, 6, dk, dk, dk, a);
		re.DrawFillRGBAlpha (x + 1, y + 1, 7, 2, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 1, y + 3, 2, 5, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 6, y + 3, 2, 5, hv, hv, hv, a);
		re.DrawFillRGBAlpha (x + 1, y + 5, 2, 1, hi, hi, hi, a);
		re.DrawFillRGBAlpha (x + 6, y + 5, 2, 1, hi, hi, hi, a);
		break;
	}
}

static int Con_MeasureKillerStats (const cl_kill_stats_t *ks, int step)
{
	int		w = 0;
	int		items = 0;
	char	nbuf[24];
	int		icon_w = 9;
	int		icon_gap = 2;
	int		item_gap = 6;

	if (!ks)
		return 0;

	if (ks->has_health)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->health);
		w += icon_w + icon_gap + (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->head_type != CL_ARMOR_NONE && ks->head_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->head_val);
		if (items > 0) w += item_gap;
		w += icon_w + icon_gap + (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->body_type != CL_ARMOR_NONE && ks->body_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->body_val);
		if (items > 0) w += item_gap;
		w += icon_w + icon_gap + (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->legs_type != CL_ARMOR_NONE && ks->legs_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->legs_val);
		if (items > 0) w += item_gap;
		w += icon_w + icon_gap + (int)strlen (nbuf) * step;
		items++;
	}
	return (items > 0) ? w : 0;
}

static void Con_DrawStatText (int x, int y, const char *s, int step, const float *color)
{
	while (*s)
	{
		if (color && re.DrawCharColor)
			re.DrawCharColor (x, y, (unsigned char)*s, color);
		else
			re.DrawChar (x, y, (unsigned char)*s);
		x += step;
		s++;
	}
}

static void Con_DrawKillerStats (int x, int y, const cl_kill_stats_t *ks, int step, float fade)
{
	static const float	light_text[3] = { 0.94f, 0.96f, 0.98f };
	float				faded_col[3];
	const float			*txt_col = NULL;
	int					icon_w = 9;
	int					icon_gap = 2;
	int					item_gap = 6;
	int					items = 0;
	int					cx = x;
	char				nbuf[24];

	if (!ks || fade <= 0.05f)
		return;

	if (re.DrawCharColor)
	{
		faded_col[0] = light_text[0] * fade;
		faded_col[1] = light_text[1] * fade;
		faded_col[2] = light_text[2] * fade;
		txt_col = faded_col;
	}

	if (ks->has_health)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->health);
		Con_DrawStatIcon (cx, y, STAT_ICON_HEALTH, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, txt_col);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->head_type != CL_ARMOR_NONE && ks->head_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->head_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->head_type == CL_ARMOR_HEAVY) ? STAT_ICON_HH : STAT_ICON_LH, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, txt_col);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->body_type != CL_ARMOR_NONE && ks->body_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->body_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->body_type == CL_ARMOR_HEAVY) ? STAT_ICON_HB : STAT_ICON_LB, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, txt_col);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->legs_type != CL_ARMOR_NONE && ks->legs_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->legs_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->legs_type == CL_ARMOR_HEAVY) ? STAT_ICON_HL : STAT_ICON_LL, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, txt_col);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
}

/*
================
Con_CheckResize

If the line width has changed, reformat the buffer.
the text is laid out again from the log ring at the new width (the original copied the old grid and cut lines).
================
*/
void Con_CheckResize (void)
{
	int		width;
	int		step;

	con_mul = 1.0f;
	step = ConCharStep ();

	width = (ConVW () - 12) / step;
	if (con_maxwidth && con_maxwidth->value >= CON_MINWIDTH && width > (int)con_maxwidth->value)
		width = (int)con_maxwidth->value;		// con_maxwidth (as the community patch's "console line width"): 0 = the full width

	if (width > 240)
		width = 240;

	if (width < CON_MINWIDTH)			// video hasn't been initialized yet (or a tiny window)
		width = CON_MINWIDTH;
	if (width == con.linewidth)
		return;

	con.linewidth = width;
	con.totallines = CON_TEXTSIZE / con.linewidth;
	Con_Rebuild ();
}


/*
================
Con_Init
================
*/
void Con_Init (void)
{
	cvar_t	*gl_driver;

	con.linewidth = -1;

	con.initialized = true;
	Con_CheckResize ();						// lays out what was printed before the console existed
	KPLog_SetConsoleSink (Con_LogSink);		// the console is a sink of the log (kplog.h)

	Com_DPrintf ("Console initialized.\n");

//
// register our commands
//
	con_notifytime = Cvar_Get ("con_notifytime", "8", 0);
	gl_driver = Cvar_Get ("gl_driver", "", 0);
	con_scale = Cvar_Get ("con_scale", "0", CVAR_ARCHIVE);
	con_highres = Cvar_Get ("con_highres", "0", 0);
	con_brightness = Cvar_Get ("con_brightness", "1", CVAR_ARCHIVE);
	con_alpha = Cvar_Get ("con_alpha", "1", CVAR_ARCHIVE);
	con_maxwidth = Cvar_Get ("con_maxwidth", "0", CVAR_ARCHIVE);
	Cvar_Get ("con_start", "0", CVAR_ARCHIVE);
	con_notifylines = Cvar_Get ("con_notifylines", "4", CVAR_ARCHIVE);
	cl_chatlines = Cvar_Get ("cl_chatlines", "8", CVAR_ARCHIVE);
	cl_kill_highlight = Cvar_Get ("cl_kill_highlight", "1", CVAR_ARCHIVE);
	cl_kill_stats = Cvar_Get ("cl_kill_stats", "1", CVAR_ARCHIVE);
	cl_server_feed = Cvar_Get ("cl_server_feed", "1", CVAR_ARCHIVE);
	Con_ClearKillerStats ();
	if (gl_driver->string[0] == '3')
		con_autosize = Cvar_Get ("con_autosize", "0", 0);
	else
		con_autosize = Cvar_Get ("con_autosize", "1", 0);

	Cmd_AddCommand ("toggleconsole", Con_ToggleConsole_f);
	Cmd_AddCommand ("togglechat", Con_ToggleChat_f);
	Cmd_AddCommand ("messagemode", Con_MessageMode_f);
	Cmd_AddCommand ("messagemode2", Con_MessageMode2_f);
	Cmd_AddCommand ("clear", Con_Clear_f);
	Cmd_AddCommand ("condump", Con_Dump_f);
	Cmd_AddCommand ("con_killtest", Con_KillTest_f);
	con.initialized = true;
}


/*
===============
Con_Linefeed
===============
*/
void Con_Linefeed (void)
{
	con.x = 0;
	if (con.display == con.current)
		con.display++;
	con.current++;
	memset (&con.text[(con.current%con.totallines)*con.linewidth]
	, ' ', con.linewidth);
}


/*
================
Con_Print

Handles cursor positioning, line wrapping, etc
All console printing must go through this in order to be logged to disk
If no console is visible, the text will appear at the top of the game window
================
*/
/* Quake II's Con_Print, given the mask, the log level of the line (its colour) and whether a new line
   shows in the notify area. The log's console sink (Con_LogSink) and Con_Rebuild call it. */
static int	con_cr;

static const char *Con_LocalPlayerName (void)
{
	if (cls.state == ca_active && cl.playernum >= 0 && cl.playernum < CL_MAX_CLIENTS ()
		&& cl.clientinfo[cl.playernum].name[0])
		return cl.clientinfo[cl.playernum].name;
	return Cvar_VariableString ("name");
}

static void Con_PrintRaw (const char *txt, int mask, int level, qboolean notify, int notify_kind, int srv_team)
{
	int		y;
	int		c, l;

	if (!con.initialized)
		return;

	if (txt[0] == 1 || txt[0] == 2)
	{
		mask = 128;		// go to colored text
		txt++;
	}

	while ( (c = (unsigned char)*txt) )
	{
	// count word length (allow wrapping after a hyphen too)
		for (l=0 ; l< con.linewidth ; l++)
			if ( (unsigned char)txt[l] <= ' ' || (l > 0 && txt[l - 1] == '-') )
				break;

	// word wrap
		if (l != con.linewidth && (con.x + l > con.linewidth) )
			con.x = 0;

		txt++;

		if (con_cr)
		{
			con.current--;
			con_cr = false;
		}


		if (!con.x)
		{
			Con_Linefeed ();
		// mark time for transparent overlay
			if (con.current >= 0)
			{
				CON_TIME(con.current) = notify ? cls.realtime : 0;
				CON_LEVEL(con.current) = (unsigned char)level;
				CON_KIND(con.current) = notify ? (unsigned char)notify_kind : CL_NOTIFY_NORMAL;
				CON_SRV_TEAM(con.current) = (notify && notify_kind == CL_NOTIFY_SERVER)
					? (unsigned char)srv_team : KPX_TEAMCOLOR_NONE;
			}
		}

		switch (c)
		{
		case '\n':
			con.x = 0;
			break;

		case '\r':
			con.x = 0;
			con_cr = 1;
			break;

		default:	// display character and advance
			y = con.current % con.totallines;
			con.text[y*con.linewidth+con.x] = c | mask;
			con.x++;
			if (con.x >= con.linewidth)
				con.x = 0;
			break;
		}

	}
}

// which new lines flash in the notify area: problems, and what the game says (chat has its own overlay there)
static qboolean Con_Notifies (int area, int level, int flags)
{
	return level <= LL_WARN || area == LA_GAME || (flags & LF_CHAT);
}

// the colour of a line of the given log level; NULL for info (drawn as before)
static const float *Con_LevelColor (int level)
{
	static const float	err[3] = { 1.0f, 0.38f, 0.32f }, warn[3] = { 1.0f, 0.78f, 0.30f }, dbg[3] = { 0.62f, 0.62f, 0.62f }, trace[3] = { 0.48f, 0.48f, 0.48f };

	switch (level)
	{
	case LL_ERROR:	return err;
	case LL_WARN:	return warn;
	case LL_DEBUG:	return dbg;
	case LL_TRACE:	return trace;
	}
	return NULL;
}

// the start of a structured event's line: "[area] " (the event text follows)
static void Con_EventPrefix (int area)
{
	char	pre[24];

	Com_sprintf (pre, sizeof(pre), "[%s] ", kplog_area_names[area]);
	Con_PrintRaw (pre, 0, LL_INFO, false, CL_NOTIFY_NORMAL, KPX_TEAMCOLOR_NONE);
}

static void Con_LogSink (int area, int level, int flags, const char *fragment, unsigned seq)
{
	qboolean	notify;
	int			notify_kind = CL_NOTIFY_NORMAL;
	int			raw_mask;
	int			raw_level;

	if (!KPLog_ConsoleWants (area, level, flags))
		return;
	notify = Con_Notifies (area, level, flags);
	if (notify && area == LA_GAME && !(flags & LF_CHAT))
	{
		cl_kill_stats_t ks;

		if ((flags & LF_OBIT) && (!cl_kill_stats || cl_kill_stats->value != 0.0f)
			&& CL_ParseKillerStats (fragment, &ks) && Con_AttachKillerStats (&ks))
		{
			/* Folded inline onto the preceding death line: keep in console scrollback, suppress extra HUD line */
			Con_PrintRaw (fragment, (flags & LF_ALT) ? 128 : 0, (level & 0x07), false, CL_NOTIFY_SUPPRESSED, KPX_TEAMCOLOR_NONE);
			return;
		}

		if (CL_IsDeathMessage (fragment, (flags & LF_OBIT) != 0)
			&& !CL_KPX_IsTeamStatusMessage (fragment))
			notify_kind = CL_ObitClassify (fragment, Con_LocalPlayerName ());
		else
			notify_kind = CL_NOTIFY_SERVER;
	}
	if ((flags & LF_EVENT) && con.x == 0)
	{
		Con_EventPrefix (area);
		CON_LEVEL(con.current) = (unsigned char)((level & 0x07) | ((flags & LF_CHAT) ? 0x80 : 0));
		CON_KIND(con.current) = CL_NOTIFY_NORMAL;
		CON_SRV_TEAM(con.current) = KPX_TEAMCOLOR_NONE;
		if (notify)
			CON_TIME(con.current) = cls.realtime;
	}

	raw_mask = (flags & (LF_CHAT | LF_ALT)) ? 128 : 0;
	raw_level = (level & 0x07) | ((flags & LF_CHAT) ? 0x80 : 0);

	if (notify && notify_kind == CL_NOTIFY_SERVER && fragment && fragment[0])
	{
		const char	*p = fragment;
		char		lbuf[512];

		while (*p)
		{
			const char	*nl = strchr (p, '\n');
			size_t		seg_len = nl ? (size_t)(nl - p + 1) : strlen (p);
			int			srv_team;

			if (seg_len >= sizeof(lbuf))
				seg_len = sizeof(lbuf) - 1;
			memcpy (lbuf, p, seg_len);
			lbuf[seg_len] = 0;

			srv_team = CL_KPX_ClassifyServerLineTeam (lbuf);
			CL_KPX_ObserveServerLine (lbuf);
			Con_PrintRaw (lbuf, raw_mask, raw_level, true, CL_NOTIFY_SERVER, srv_team);

			p += seg_len;
		}
		return;
	}

	Con_PrintRaw (fragment, raw_mask, raw_level, notify, notify_kind, KPX_TEAMCOLOR_NONE);
}

/*
================
Con_Rebuild

Lays the console text out again from the log ring: after a width change, a con_loglevel change or "clear".
Lines laid out again do not flash in the notify area.
================
*/
static void Con_Rebuild (void)
{
	static char	text[4096 + 2];
	logrecord_t	r;
	unsigned	seq, first, next;
	int			mask;

	if (!con.initialized || con.linewidth < 1)
		return;
	memset (con.text, ' ', CON_TEXTSIZE);
	memset (con.times, 0, sizeof(con.times));
	memset (con.level, LL_INFO, sizeof(con.level));
	memset (con.notify_kind, CL_NOTIFY_NORMAL, sizeof(con.notify_kind));
	memset (con_srv_team, KPX_TEAMCOLOR_NONE, sizeof(con_srv_team));
	Con_ClearKillerStats ();
	con.current = con.totallines - 1;
	con.display = con.current;
	con.x = 0;
	con_cr = 0;

	first = KPLog_First ();
	if (first < con_clear_seq)
		first = con_clear_seq;
	next = KPLog_Next ();
	for (seq = first ; seq != next ; seq++)
	{
		if (!KPLog_Record (seq, &r, text, sizeof(text) - 2))
			continue;
		if (!KPLog_ConsoleWants (r.area, r.level, r.flags))
			continue;
		r.text[r.len] = '\n';
		r.text[r.len + 1] = 0;
		if ((r.flags & LF_EVENT) && con.x == 0)
			Con_EventPrefix (r.area);
		mask = (r.flags & (LF_CHAT | LF_ALT)) ? 128 : 0;
		Con_PrintRaw (r.text, mask, (r.level & 0x07) | ((r.flags & LF_CHAT) ? 0x80 : 0), false, CL_NOTIFY_NORMAL, KPX_TEAMCOLOR_NONE);
	}
}

void Con_LogLevelsChanged (void)
{
	Con_Rebuild ();
}

void Con_SetStatus (const char *text)
{
	Com_sprintf (con_status, sizeof(con_status), "%s", text ? (char *)text : "");
}

/*
================
Con_Print

Handles cursor positioning, line wrapping, etc
prints go through the log (Com_Printf); this is kept for callers that print straight to the console.
================
*/
void Con_Print (char *txt)
{
	Con_PrintRaw (txt, 0, LL_INFO, true, CL_NOTIFY_NORMAL, KPX_TEAMCOLOR_NONE);
}

/*
==============================================================================

DRAWING

==============================================================================
*/


/*
================
Con_DrawInput

The input line scrolls horizontally if typing goes beyond the right edge
================
*/
void Con_DrawInput (void)
{
	int		i, len, start, cur, step;
	char	*text;

	if (cls.key_dest == key_menu)
		return;
	if (cls.key_dest != key_console && cls.state == ca_active)
		return;		// don't draw anything (always draw if not active)

	text = key_lines[edit_line];
	len = (int)strlen (text);
	start = 0;
	if (key_linepos >= con.linewidth)
		start = 1 + key_linepos - con.linewidth;
	if (start > len)
		start = len;
	cur = key_linepos - start;
	step = ConCharStep ();

	for (i = 0; i < con.linewidth && start + i < len; i++)
		re.DrawChar (6 + i * step, con.vislines - 22, (unsigned char)text[start + i]);
	for (; i < con.linewidth; i++)
		re.DrawChar (6 + i * step, con.vislines - 22, ' ');
	if (cur >= 0 && cur < con.linewidth && ((int)(cls.realtime >> 8) & 1))
		re.DrawChar (6 + cur * step, con.vislines - 22, 11);
}


/*
================
Con_DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
/* Kingpin: the notify area is scaled by width/640 and, unless cl_oldchat is set, chat lines (first character has the high bit
   set, marked by the server) are drawn separately in the scoreboard font: word-wrapped, bottom anchored, fading out over
   2 * con_notifytime.  The say: prompt is also drawn in that font (6 pixel columns). */
void Con_DrawNotify (void)
{
	extern int		scr_shot_flags;
	extern float	con_notify_color[3];	/* text colour handed to DrawCharScoreboard */
	extern cvar_t	*cl_oldchat;

	if (scr_shot_flags & 1)
		return;
	int		x, v;
	char	*text;
	int		i, j;
	int		time;
	char	*s;
	int		skip;
	float	scale;
	float	age, alpha1;
	int		lim1, lim2;
	int		lines, first, cnt, y;

	{
		extern qboolean SCR_HudClassic (void);

		if (SCR_HudClassic ())
			scale = viddef.width * (1.0f/640);		// as kingpin.exe
		else
			scale = viddef.height * (1.0f/480);	// by height the chat sits in the same place at every aspect ratio
	}
	lines = 0;

	v = 0;
	con_s = SCR_ConScale ();
	if (con_s > 1.0f)
		re.Set2DScale (con_s);
	{
		int		n = con_notifylines ? (int)con_notifylines->value : 4;		// Quake II: the last 4 lines

		if (n > 32)
			n = 32;
		first = con.current - n + 1;
		if (first <= con.current - con.totallines)
			first = con.current - con.totallines + 1;		// not past the scrollback
	}
	if (cls.key_dest != key_console)
	{
		int				n = con_notifylines ? (int)con_notifylines->value : 4;
		int				normal_life_ms = (int)(con_notifytime->value * 1000.0f);
		int				highlight_life_ms;
		cl_notify_cand_t rev_cands[256];
		cl_notify_cand_t cands[256];
		int				rev_count = 0;
		int				vis_lines[32];
		int				vis_count, idx, min_line;
		int				step = ConCharStep ();
		qboolean		use_hl = (!cl_kill_highlight || cl_kill_highlight->value != 0.0f);
		qboolean		use_kill_stats = (!cl_kill_stats || cl_kill_stats->value != 0.0f);
		qboolean		use_server_feed = (!cl_server_feed || cl_server_feed->value != 0.0f);

		if (n < 1)
			n = 1;
		else if (n > 32)
			n = 32;
		if (normal_life_ms < 1000)
			normal_life_ms = 1000;
		highlight_life_ms = normal_life_ms + 4000;
		if (highlight_life_ms < 12000)
			highlight_life_ms = 12000;

		min_line = con.current - con.totallines + 1;
		if (min_line < 0)
			min_line = 0;

		for (i = con.current; i >= min_line && rev_count < 256; i--)
		{
			int line_time = (int)CON_TIME(i);
			int line_age;
			int raw_kind, kind;

			if (line_time == 0)
				continue;
			raw_kind = (int)CON_KIND(i);
			if (raw_kind == CL_NOTIFY_SUPPRESSED)
				continue;
			if (use_server_feed && raw_kind == CL_NOTIFY_SERVER)
				continue;
			text = con.text + (i % con.totallines) * con.linewidth;
			if (cl_oldchat->value == 0 && (unsigned char)text[0] >= 0x80)
				continue;
			line_age = cls.realtime - line_time;
			kind = (raw_kind == CL_NOTIFY_SERVER) ? CL_NOTIFY_NORMAL : raw_kind;
			if (!use_hl)
				kind = CL_NOTIFY_NORMAL;
			if (line_age > highlight_life_ms)
				break;
			if (kind == CL_NOTIFY_NORMAL && line_age > normal_life_ms)
				continue;

			rev_cands[rev_count].line_id = i;
			rev_cands[rev_count].age_ms = line_age;
			rev_cands[rev_count].kind = kind;
			rev_count++;
		}

		for (idx = 0; idx < rev_count; idx++)
			cands[idx] = rev_cands[rev_count - 1 - idx];

		vis_count = CL_NotifySelectLines (cands, rev_count, n, normal_life_ms, highlight_life_ms,
			CL_NOTIFY_PIN_MIN_MS, vis_lines);

		for (idx = 0; idx < vis_count; idx++)
		{
			int line = vis_lines[idx];
			int raw_kind = (int)CON_KIND(line);
			int kind = (use_hl && (raw_kind == CL_NOTIFY_KILLER || raw_kind == CL_NOTIFY_VICTIM))
				? raw_kind : CL_NOTIFY_NORMAL;
			int line_age = cls.realtime - (int)CON_TIME(line);
			const cl_kill_stats_t *ks = use_kill_stats ? Con_FindKillerStats (line) : NULL;
			int stats_w = ks ? Con_MeasureKillerStats (ks, step) : 0;
			int trim_len = con.linewidth;

			text = con.text + (line % con.totallines) * con.linewidth;
			while (trim_len > 0 && (text[trim_len - 1] & 0x7f) == ' ')
				trim_len--;

			if (kind == CL_NOTIFY_KILLER || kind == CL_NOTIFY_VICTIM)
			{
				static const float dark_text[3] = { 0.06f, 0.05f, 0.05f };
				float bg_r, bg_g, bg_b;
				float fade = 1.0f;
				int text_w, box_w;

				if (line_age > highlight_life_ms - 800)
				{
					fade = (float)(highlight_life_ms - line_age) / 800.0f;
					if (fade < 0.0f) fade = 0.0f;
					if (fade > 1.0f) fade = 1.0f;
				}

				if (kind == CL_NOTIFY_KILLER)
				{
					/* Darker muted gold-yellow pill with dark text */
					bg_r = 0.74f; bg_g = 0.63f; bg_b = 0.20f;
				}
				else
				{
					/* Darker dusty rose-pink pill with dark text */
					bg_r = 0.76f; bg_g = 0.40f; bg_b = 0.49f;
				}

				text_w = CL_KPX_MeasureConText (text, trim_len, step, false, true);
				box_w = text_w + 10;
				if (box_w < 24)
					box_w = 24;

				Con_DrawRoundedPill (3.0f, (float)v, (float)box_w, 11.0f, 3.4f,
					bg_r, bg_g, bg_b, 0.90f * fade);

				CL_KPX_DrawConText (8, v + 1, text, trim_len, step, 0,
					re.DrawCharColor ? dark_text : NULL, fade, false, true);
				if (ks && stats_w > 0)
					Con_DrawKillerStats (3 + box_w + 6, v + 1, ks, step, fade);
				v += 13;
			}
			else
			{
				int text_w = CL_KPX_DrawConText (6, v, text, trim_len, step, 0, NULL, 1.0f, false, true);
				if (ks && stats_w > 0)
					Con_DrawKillerStats (6 + text_w + step + 3, v, ks, step, 1.0f);
				v += (ks && stats_w > 0) ? 11 : 8;
			}
		}
	}
	if (con_s > 1.0f)
		re.Set2DScale (1);


	con_chat_top_y = (int)(scale * 360.0f);
	if (cl_oldchat->value == 0)
	{
		lim1 = (int)(scale * 24.0);
		lim2 = (int)(scale * 30.0);

		// count the wrapped lines of the chat lines that are still visible
		int		maxlines = cl_chatlines ? (int)cl_chatlines->value : 8;		// kingpin.exe: 8

		if (maxlines < 1)
			maxlines = 1;
		for (j = con.current ; j >= 0 && j > con.current - con.totallines && lines < maxlines ; j--)	// stops at the scrollback (the original walked to line 0)
		{
			if (j < 0)
				continue;
			time = (int)CON_TIME(j);
			if (time == 0)
				continue;
			text = con.text + (j % con.totallines)*con.linewidth;
			if (cls.realtime - time > 1000 * (((unsigned char)text[0] < 0x80 ? 1 : 2) * con_notifytime->value))
				continue;
			if ((unsigned char)text[0] < 0x80)
				continue;
			first = j;
			lines++;
			cnt = 0;
			for (x = 0 ; x < con.linewidth ; x++)
			{
				cnt++;
				if (x < con.linewidth-1)
				{
					if (((text[x+1] & 0x7f) != ' ' && cnt > lim2)
						|| (cnt > lim1 && (text[x] & 0x7f) == ' ' && (text[x+1] & 0x7f) != ' '))
					{
						lines++;
						cnt = 1;
					}
				}
			}
		}

		y = (int)(scale * 360.0f) - (int)(scale * 9.0) * lines;
		con_chat_top_y = y;
		if (lines > 0)
		{
			qboolean	bot_icon_on = CL_KPX_BotIconEnabled ();
			int			chat_pitch = (int)(scale * 6.0f);
			int			chat_icon_sz = (int)(scale * 8.0f + 0.5f);
			int			chat_icon_xoff = (int)(scale * 0.5f + 0.5f);
			int			chat_icon_yoff = (int)(scale * 1.0f + 0.5f);
			int			chat_icon_adv = chat_icon_xoff + chat_icon_sz + (int)(scale * 1.5f + 0.5f);

			if (chat_pitch < 1)
				chat_pitch = 1;
			if (chat_icon_sz < 6)
				chat_icon_sz = 6;
			if (bot_icon_on)
				CL_KPX_RefreshClientCache ();

			for (i = first ; i <= con.current ; i++)
			{
				int	trim_len;
				int	cx;

				if (i < 0)
					continue;
				time = (int)CON_TIME(i);
				if (time == 0)
					continue;
				time = cls.realtime - time;
				age = time;
				text = con.text + (i % con.totallines)*con.linewidth;
				if (age > con_notifytime->value * 2000)
					continue;
				if ((unsigned char)text[0] < 0x80)
					continue;

				con_notify_color[0] = 1;
				con_notify_color[1] = 1;
				con_notify_color[2] = 1;
				cnt = 0;
				alpha1 = 0.5f;
				if ((text[0] & 0x7f) == '>')
				{
					con_notify_color[0] = 1;
					con_notify_color[1] = 1;
					con_notify_color[2] = 0.5f;
					alpha1 = 1.0f;
				}
				else if (!(CON_LEVEL(i) & 0x80))
				{
					con_notify_color[0] = 0.55f;
					con_notify_color[1] = 0.78f;
					con_notify_color[2] = 1.0f;
				}

				trim_len = con.linewidth;
				while (trim_len > 0 && (text[trim_len - 1] & 0x7f) == ' ')
					trim_len--;
				cx = chat_pitch;

				for (x = 0 ; x < trim_len ; x++)
				{
					float	calpha;

					cnt++;
					if (x < trim_len - 1)
					{
						if (((text[x+1] & 0x7f) != ' ' && cnt > lim2)
							|| (cnt > lim1 && (text[x] & 0x7f) == ' ' && (text[x+1] & 0x7f) != ' '))
						{
							y += (int)(scale * 9.0);
							cnt = 1;
							cx = chat_pitch;
						}
					}
					if ((text[x] & 0x7f) == ':' && x == 0)
					{
						cnt--;
						continue;
					}
					calpha = (con_notifytime->value * 1000 > age)
						? alpha1
						: (float)((1.0 - (time / (con_notifytime->value * 2000.0) - 0.5) * 2.0) * alpha1);
					if (bot_icon_on && (text[x] & 0x7f) == '+'
						&& CL_KPX_IsBotPlusInText (text, x, trim_len))
					{
						float icon_a = calpha * 1.35f;
						if (icon_a > 1.0f)
							icon_a = 1.0f;
						CL_KPX_DrawBotIcon (cx + chat_icon_xoff, y + chat_icon_yoff, chat_icon_sz, icon_a);
						cx += chat_icon_adv;
					}
					else
					{
						re.DrawCharScoreboard (cx, y, (unsigned char)text[x], (int)con_notify_color, scale * 0.5f, calpha);
						cx += chat_pitch;
					}
				}
				y += (int)(scale * 9.0);
			}
		}
	}


	/* Non-death server message feed directly above lower-left chat */
	if (cls.key_dest != key_console && (!cl_server_feed || cl_server_feed->value != 0.0f))
	{
		static const float	col_srv_default[3] = { 0.86f, 0.86f, 0.86f };
		static const float	col_srv_vote[3]    = { 0.56f, 0.88f, 0.98f };
		static const float	col_srv_red[3]     = { 1.00f, 0.46f, 0.40f };
		static const float	col_srv_blue[3]    = { 0.46f, 0.78f, 1.00f };
		static const float	col_srv_yellow[3]  = { 1.00f, 0.88f, 0.28f };
		int					srv_lines[6];
		int					srv_count = 0;
		int					max_srv = 5;
		int					srv_life_ms = (int)(con_notifytime->value * 1000.0f);
		int					min_line = con.current - con.totallines + 1;
		int					step = ConCharStep ();

		if (srv_life_ms < 1000)
			srv_life_ms = 1000;
		if (min_line < 0)
			min_line = 0;

		for (i = con.current; i >= min_line && srv_count < max_srv; i--)
		{
			int line_time = (int)CON_TIME(i);
			int line_age;

			if (line_time == 0)
				continue;
			if (CON_KIND(i) != CL_NOTIFY_SERVER)
				continue;
			text = con.text + (i % con.totallines) * con.linewidth;
			if (cl_oldchat->value == 0 && (unsigned char)text[0] >= 0x80)
				continue;
			line_age = cls.realtime - line_time;
			if (line_age < 0 || line_age > srv_life_ms)
				break;
			srv_lines[srv_count++] = i;
		}

		if (srv_count > 0)
		{
			int	feed_bottom_px = (lines > 0) ? (con_chat_top_y - (int)(scale * 6.0f)) : (int)(scale * 360.0f);
			int	row_h = 11;
			int	feed_bottom_v = (int)((float)feed_bottom_px / con_s);
			int	min_top_v = (v + 4 > 52) ? (v + 4) : 52;
			int	avail_rows = (feed_bottom_v - min_top_v) / row_h;
			int	y_top_v;
			int	k;

			/* Never overlap the chat block below or the kill feed above, even at max cl_chatlines */
			if (avail_rows < 0)
				avail_rows = 0;
			if (srv_count > avail_rows)
				srv_count = avail_rows;
			y_top_v = feed_bottom_v - srv_count * row_h;

			if (srv_count > 0)
			{
				if (con_s > 1.0f)
					re.Set2DScale (con_s);

				for (k = 0; k < srv_count; k++)
				{
					int			line = srv_lines[srv_count - 1 - k];
					int			sy = y_top_v + k * row_h;
					int			line_age = cls.realtime - (int)CON_TIME(line);
					int			trim_len = con.linewidth;
					int			max_chars = (ConVW () - 20) / step;
					float		fade = 1.0f;
					const float	*col = col_srv_default;
					/* Always uncolored neutral dark charcoal pill behind system messages;
					 * colored pills are reserved for personal kill/death messages only. */
					float		pill_r = 0.05f, pill_g = 0.05f, pill_b = 0.06f, pill_a = 0.56f;
					int			srv_team;
					int			text_w, box_w, max_box_w;
					char		clean_buf[256];

					text = con.text + (line % con.totallines) * con.linewidth;
					while (trim_len > 0 && (text[trim_len - 1] & 0x7f) == ' ')
						trim_len--;
					if (max_chars > 4 && trim_len > max_chars)
						trim_len = max_chars;
					if (trim_len <= 0)
						continue;

					if (line_age > srv_life_ms - 900)
					{
						fade = (float)(srv_life_ms - line_age) / 900.0f;
						if (fade < 0.0f) fade = 0.0f;
						if (fade > 1.0f) fade = 1.0f;
					}

					srv_team = (int)CON_SRV_TEAM(line);
					if (srv_team == KPX_TEAMCOLOR_NONE)
					{
						int ci, clen = trim_len;
						if (clen >= (int)sizeof(clean_buf))
							clen = (int)sizeof(clean_buf) - 1;
						for (ci = 0; ci < clen; ci++)
							clean_buf[ci] = (char)(text[ci] & 0x7f);
						clean_buf[clen] = 0;
						srv_team = CL_KPX_ClassifyServerLineTeam (clean_buf);
						if (srv_team != KPX_TEAMCOLOR_NONE)
							CON_SRV_TEAM(line) = (unsigned char)srv_team;
					}

					if (srv_team == KPX_TEAMCOLOR_RED)
						col = col_srv_red;
					else if (srv_team == KPX_TEAMCOLOR_BLUE)
						col = col_srv_blue;
					else if (srv_team == KPX_TEAMCOLOR_YELLOW)
						col = col_srv_yellow;
					else if (Con_LineContainsCI (line, "vote") || Con_LineContainsCI (line, "voting"))
						col = col_srv_vote;

					text_w = CL_KPX_MeasureConText (text, trim_len, step, false, true);
					box_w = text_w + 10;
					max_box_w = ConVW () - 8;
					if (max_box_w > 24 && box_w > max_box_w)
						box_w = max_box_w;

					Con_DrawRoundedPill (4.0f, (float)sy, (float)box_w, 10.0f, 2.5f,
						pill_r, pill_g, pill_b, pill_a * fade);

					if (re.DrawCharColor)
					{
						float faded_col[3];
						faded_col[0] = col[0] * fade;
						faded_col[1] = col[1] * fade;
						faded_col[2] = col[2] * fade;
						CL_KPX_DrawConText (9, sy + 1, text, trim_len, step, 0, faded_col, fade, false, true);
					}
					else
					{
						CL_KPX_DrawConText (9, sy + 1, text, trim_len, step, 0, NULL, fade, false, true);
					}
				}

				if (con_s > 1.0f)
					re.Set2DScale (1);

				con_chat_top_y = (int)((float)y_top_v * con_s);
			}
		}
	}


	if (cls.key_dest == key_message)
	{
		extern int chat_cursor;
		int maxchars, start, curpos, pi;
		const char *prompt = chat_team ? "say_team:" : "say:";

		if (con_s > 1.0f)
			re.Set2DScale (con_s);
		con_notify_color[0] = 1;
		con_notify_color[1] = 1;
		con_notify_color[2] = 1;
		for (pi = 0; prompt[pi]; pi++)
			re.DrawCharScoreboard (8 + pi * 6, v, (unsigned char)prompt[pi], (int)con_notify_color, 0.5f, 1.0f);
		skip = pi + 1;
		maxchars = (ConVW () - 8) / 6 - (skip + 1);
		if (maxchars < 1)
			maxchars = 1;
		start = 0;
		if (chat_cursor > maxchars)
			start = chat_cursor - maxchars;
		s = chat_buffer + start;
		x = 0;
		while (s[x] && x < maxchars + 1)
		{
			re.DrawCharScoreboard (8 + (x + skip) * 6, v, (unsigned char)s[x], (int)con_notify_color, 0.5f, 1.0f);
			x++;
		}
		curpos = chat_cursor - start;
		if (curpos < 0)
			curpos = 0;
		re.DrawChar (8 + (curpos + skip) * 6, v + 1, 10 + ((cls.realtime >> 8) & 1));
		v += 11;
		if (con_s > 1.0f)
			re.Set2DScale (1);
	}
	
	if (v)
	{
		SCR_AddDirtyPoint (0,0);
		SCR_AddDirtyPoint (viddef.width-1, (int)(v * con_s));
	}
}

/*
================
Con_DrawConsole

Draws the console with the solid background
================
*/
void Con_DrawConsole (float frac)
{
	int				lines;
	int				i, j, x, y, n;
	int				rows;
	char			*text;
	int				row;
	char			version[64];
	char			dlbar[1024];

	lines = viddef.height * frac;
	if (lines <= 0)
		return;

	if (lines > viddef.height)
		lines = viddef.height;

// draw the background (real screen)
	{
		// con_brightness and con_alpha (as the community patch): the picture is drawn at opacity a * b over black of an opacity chosen
		// so the game behind shows through by 1 - a, i.e. picture * a * b + game * (1 - a). The opacity applies in a running game only
		// (elsewhere nothing is behind the console).
		float	b = con_brightness ? con_brightness->value : 1;
		float	a = (con_alpha && cls.state == ca_active) ? con_alpha->value : 1;

		if (b < 0) b = 0;
		if (b > 1) b = 1;
		if (a < 0) a = 0;
		if (a > 1) a = 1;
		if (a * b >= 1)
			re.DrawStretchPic (0, -viddef.height+lines, viddef.width, viddef.height, "/pics/conback.tga");
		else
		{
			float	under = 1 - (1 - a) / (1 - a * b);	// the black under the picture

			if (under > 0)
				re.DrawFillRGBAlpha (0, 0, viddef.width, lines, 0, 0, 0, under);
			if (a * b > 0)
				re.DrawStretchPicAlpha (0, -viddef.height+lines, viddef.width, viddef.height, "/pics/conback.tga", a * b);
		}
	}
	SCR_AddDirtyPoint (0,0);
	SCR_AddDirtyPoint (viddef.width-1,lines-1);

// the text is drawn in the virtual screen (con_scale); lines and the width are in its units from here on
	con_s = SCR_ConScale ();
	if (con_s > 1.0f)
	{
		re.Set2DScale (con_s);
		lines = (int)(ConVH () * frac);
		if (lines > ConVH ())
			lines = ConVH ();
	}

	// the release (qcommon.h KP_RELEASE), right-aligned where the original's five-character "v1.21" ended
	{
		int		step = ConCharStep ();
		int		ver_x;
		Com_sprintf (version, sizeof(version), "v%s", KP_RELEASE);
		ver_x = (int)(ConVW()*(1.0/con_mul) - con_mul*16 - (int)strlen(version) * step);
		for (x=0 ; x<strlen(version) ; x++)
			re.DrawChar (ver_x + x * step, (int)(lines*(1.0/con_mul) - con_mul*4 - 8), 128 + version[x] );
	}

// draw the text
	con.vislines = (int)((1.0/con_mul)*lines);
	
#if 0
	rows = (lines-8)>>3;		// rows of text to draw

	y = lines - 24;
#else
	rows = (con.vislines-22)>>3;		// rows of text to draw

	y = con.vislines - 30;
#endif

// draw from the bottom up
	if (con.display != con.current)
	{
		int		step = ConCharStep ();
	// draw arrows to show the buffer is backscrolled
		for (x=0 ; x<con.linewidth ; x+=4)
			re.DrawChar (6 + x * step, y, '^');

		y -= 8;
		rows--;
	}
	else if (con_status[0] && !cl.refresh_prepped)		// (a load that failed leaves it set; the next load replaces it)
	{
		int		step = ConCharStep ();
	// the status line (loading progress) sits under the newest text
		for (x=0 ; con_status[x] && x<con.linewidth ; x++)
			re.DrawChar (6 + x * step, y, con_status[x]);
		y -= 8;
		rows--;
	}

	row = con.display;
	{
		int		step = ConCharStep ();
		for (i=0 ; i<rows ; i++, y-=8, row--)
		{
			const float	*color;

			if (row < 0)
				break;
			if (con.current - row >= con.totallines)
				break;		// past scrollback wrap point

			text = con.text + (row % con.totallines)*con.linewidth;

			// the line's log level picks its colour (info and the coloured characters as before)
			color = re.DrawCharColor ? Con_LevelColor (CON_LEVEL(row) & 0x07) : NULL;
			if (color)
			{
				for (x=0 ; x<con.linewidth ; x++)
					re.DrawCharColor (6 + x * step, y, text[x] & 0x7f, color);
			}
			else
			{
				static const float nonchat_blue[3] = { 0.55f, 0.78f, 1.0f };
				qboolean is_chat = (CON_LEVEL(row) & 0x80) != 0;

				for (x=0 ; x<con.linewidth ; x++)
				{
					if ((unsigned char)text[x] & 128)
					{
						if (!is_chat && re.DrawCharColor)
							re.DrawCharColor (6 + x * step, y, text[x] & 0x7f, nonchat_blue);
						else
							re.DrawChar (6 + x * step, y, text[x]);
					}
					else
						re.DrawChar (6 + x * step, y, text[x]);
				}
			}
		}
	}

//ZOID
	// draw the download bar
	// figure out width
	if (cls.download) {
		if ((text = strrchr(cls.downloadname, '/')) != NULL)
			text++;
		else
			text = cls.downloadname;

		x = con.linewidth - ((con.linewidth * 7) / 40);
		y = x - strlen(text) - 8;
		i = con.linewidth/3;
		if (strlen(text) > i) {
			y = x - i - 11;
			strncpy(dlbar, text, i);
			dlbar[i] = 0;
			strcat(dlbar, "...");
		} else
			strcpy(dlbar, text);
		strcat(dlbar, ": ");
		i = strlen(dlbar);
		dlbar[i++] = '\x80';
		// where's the dot go?
		if (cls.downloadpercent == 0)
			n = 0;
		else
			n = y * cls.downloadpercent / 100;
			
		for (j = 0; j < y; j++)
			if (j == n)
				dlbar[i++] = '\x83';
			else
				dlbar[i++] = '\x81';
		dlbar[i++] = '\x82';
		dlbar[i] = 0;

		{
			int		have, total;

			CL_DownloadProgressKB (&have, &total);		// fast-downloads: a kpded2 transfer counts its own way
			sprintf(dlbar + strlen(dlbar), " %dk / %dk", have, total);
		}

		// draw it
		y = con.vislines-12;
		{
			int		step = ConCharStep ();
			for (i = 0; i < strlen(dlbar); i++)
				re.DrawChar (6 + i * step, y, dlbar[i]);
		}
	}
//ZOID

// draw the input prompt, user text, and cursor if desired
	Con_DrawInput ();

	if (con_s > 1.0f)
		re.Set2DScale (1);
}


