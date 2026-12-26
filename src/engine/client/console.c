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
#include "cl_vr.h"
#include "../qcommon/kp_svopts.h"

float	con_notify_color[3] = {1, 1, 1};
float	con_mul;
int		con_chat_top_y = 0;
extern float	SCR_GuiScale (void);


#define CON_TIME(line)	con.times[(line) % con.totallines]	// modulo (the original indexed past the array)
#define CON_COLOR(line)		con.color[(line) % con.totallines]
#define CON_CONT(line)		con.continued[(line) % con.totallines]
#define CON_KIND(line)		con.notify_kind[(line) % con.totallines]
#define CON_SRV_TEAM(line)	con_srv_team[(line) % con.totallines]

console_t	con;
static unsigned char	con_srv_team[CON_MAXLINES];

static unsigned	con_clear_seq;		// records before this one stay cleared when the text is rebuilt
static char		con_status[128];	// the status line (Con_SetStatus)
static void		Con_Rebuild (void);
static void		Con_LogSink (int area, int level, int flags, const char *fragment, unsigned seq);
static const char *Con_LocalPlayerName (void);

cvar_t		*con_notifytime;
cvar_t		*con_history;		// keep the typed lines in conhist.txt between sessions (0, the original game: no)
cvar_t		*con_autosize;
cvar_t		*con_scale;
cvar_t		*con_highres;
// as the community patch's options (names and meanings as its menu; defaults: the original game)
cvar_t		*con_brightness;	// console background brightness, 0..1 (1)
cvar_t		*con_alpha;			// console background opacity in a running game, 0..1 (1)
cvar_t		*con_maxwidth;		// console line width in characters, 0 = full width (126, the community patch's)
cvar_t		*con_notifylines;	// notify lines at the top of the screen (4, Quake II's)
cvar_t		*cl_chatlines;		// chat lines shown at once, wrapped lines counted (8, kingpin.exe's)
cvar_t		*cl_kill_highlight;	// highlight local kills (yellow) and deaths (pink), pinned at top >= 3s
cvar_t		*cl_kill_teamcolor;	// color player names by team in teamplay death messages (except ones involving you)
cvar_t		*cl_kill_stats;		// fold killer health & light/heavy armor inline on death messages
cvar_t		*cl_server_feed;	// route non-death server messages to a feed above chat
cvar_t		*cl_chat_glow;		// subtle dark outer glow behind in-game chat text

#define CON_KILLSTATS_SLOTS	32
typedef struct
{
	int				line;
	cl_kill_stats_t	stats;
} con_killstats_entry_t;

static con_killstats_entry_t	con_killstats[CON_KILLSTATS_SLOTS];
static int						con_killstats_head = 0;

#define CON_OBITCOLOR_SLOTS	64
typedef struct
{
	int				line;
	int				count;
	cl_obit_span_t	spans[2];
} con_obitcolor_entry_t;

static con_obitcolor_entry_t	con_obitcolors[CON_OBITCOLOR_SLOTS];
static int						con_obitcolors_head = 0;

static void Con_ClearObitColors (void)
{
	int i;
	for (i = 0; i < CON_OBITCOLOR_SLOTS; i++)
		con_obitcolors[i].line = -1;
	con_obitcolors_head = 0;
}

static const con_obitcolor_entry_t *Con_FindObitColors (int line)
{
	int i;
	if (line < 0)
		return NULL;
	for (i = 0; i < CON_OBITCOLOR_SLOTS; i++)
	{
		if (con_obitcolors[i].line == line && con_obitcolors[i].count > 0)
			return &con_obitcolors[i];
	}
	return NULL;
}

static void Con_StoreObitColors (int line, const cl_obit_span_t spans[2], int count)
{
	if (line < 0 || !spans || count <= 0)
		return;
	if (count > 2)
		count = 2;
	con_obitcolors[con_obitcolors_head].line = line;
	con_obitcolors[con_obitcolors_head].count = count;
	con_obitcolors[con_obitcolors_head].spans[0] = spans[0];
	if (count > 1)
		con_obitcolors[con_obitcolors_head].spans[1] = spans[1];
	con_obitcolors_head = (con_obitcolors_head + 1) % CON_OBITCOLOR_SLOTS;
}

static const float *Con_TeamSpanColor (int team_color, const float *fallback)
{
	static const float	col_team_red[3]    = { 1.00f, 0.46f, 0.40f };
	static const float	col_team_blue[3]   = { 0.46f, 0.78f, 1.00f };
	static const float	col_team_yellow[3] = { 1.00f, 0.88f, 0.28f };

	if (team_color == KPX_TEAMCOLOR_RED)
		return col_team_red;
	if (team_color == KPX_TEAMCOLOR_BLUE)
		return col_team_blue;
	if (team_color == KPX_TEAMCOLOR_YELLOW)
		return col_team_yellow;
	return fallback;
}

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



/*
The text of the console, the notify lines and DrawString / DrawAltString is drawn as in the community patch: with the scoreboard
font on an 8 pixel advance, the high bit dropped (there is no alternate font).  Console and notify lines have a glyph of 16 pixels
on rows of 13; DrawString / DrawAltString a glyph of 13 pixels, with lowercase letters drawn as capitals.  0x0B, the cursor of the
input line, is a grey underscore and 0x1D..0x1F are '='.
*/
#define CON_ADVANCE			8
#define CON_ROW				13					// (CON_ADVANCE * 19) / 11
#define CON_GLYPH_SCALE		(16.0f / 22)		// DrawCharScoreboard's glyph is 22 pixels at scale 1
#define CON_STRING_SCALE	(13.0f / 22)

// The 12 text colours of the community patch.  A console line carries the index of its colour (Con_LineColor).
const float	con_colors[12][3] =
{
	{ 0.775f, 0.70f, 0.625f },	// 0: the default text; DrawString
	{ 0.9f, 0.9f, 0.9f },		// 1: grey; DrawAltString and the cursor
	{ 1.0f, 1.0f, 0.5f },		// 2: yellow
	{ 0.75f, 0.875f, 1.0f },	// 3: light blue
	{ 1.0f, 0.5f, 0.5f },		// 4: red
	{ 0.5f, 1.0f, 0.5f },		// 5: green
	{ 1.0f, 1.0f, 0.5f },		// 6: yellow
	{ 0.5f, 0.5f, 1.0f },		// 7: blue
	{ 1.0f, 0.5f, 1.0f },		// 8: magenta
	{ 0.5f, 1.0f, 1.0f },		// 9: cyan
	{ 0.9f, 0.9f, 0.9f },		// 10: grey
	{ 0.75f, 0.0f, 0.0f }		// 11: dark red
};
static void Con_DrawGlyph (int x, int y, int c, const float *color, float scale, float alpha)
{
	c &= 127;
	if (c == 11)
	{
		c = '_';
		color = CON_COLOR_ALT;
	}
	else if (c >= 0x1D && c <= 0x1F)
		c = '=';
	re.DrawCharScoreboard (x, y, c, color, scale, alpha);
}

static void Con_BotIconMetrics (float scale, int *xo, int *yo, int *sz, int *adv)
{
	int	xoff = (int)(1.0f * scale + 0.5f);
	int	yoff = (int)(2.0f * scale + 0.5f);
	int	size = (int)(16.0f * scale + 0.5f);
	int	gap  = (int)(2.5f * scale + 0.5f);

	if (size < 6)
		size = 6;
	if (gap < 1)
		gap = 1;
	*xo = xoff;
	*yo = yoff;
	*sz = size;
	*adv = xoff + size + gap;
}

static int Con_MeasureGlyphText (const char *s, int len, int advance, float scale, qboolean detect_bots)
{
	int			i, w = 0;
	int			xo, yo, sz, icon_adv;
	qboolean	bot_on;

	if (!s || len <= 0)
		return 0;
	bot_on = detect_bots && CL_KPX_BotIconEnabled ();
	if (bot_on)
	{
		CL_KPX_RefreshClientCache ();
		Con_BotIconMetrics (scale, &xo, &yo, &sz, &icon_adv);
	}
	for (i = 0; i < len && s[i]; i++)
	{
		if (bot_on && (s[i] & 0x7f) == '+' && CL_KPX_IsBotPlusInText (s, i, len))
			w += icon_adv;
		else
			w += advance;
	}
	return w;
}

static const float *Con_ColorAtIndex (int pos, const float *base_color,
	const cl_obit_span_t *spans, int span_count)
{
	int s;
	for (s = 0; s < span_count; s++)
	{
		if (pos >= spans[s].start && pos < spans[s].start + spans[s].len)
			return Con_TeamSpanColor (spans[s].team_color, base_color);
	}
	return base_color;
}

static int Con_DrawGlyphTextSpans (int x, int y, const char *s, int len, int advance, float scale,
	const float *color, const cl_obit_span_t *spans, int span_count,
	float alpha, qboolean capitals, qboolean detect_bots, qboolean absorb_pad)
{
	int			i, c, cx = x;
	int			xo = 0, yo = 0, sz = 0, icon_adv = advance;
	int			debt = 0;
	qboolean	bot_on;

	if (!s || len <= 0)
		return 0;
	bot_on = detect_bots && CL_KPX_BotIconEnabled ();
	if (bot_on)
	{
		CL_KPX_RefreshClientCache ();
		Con_BotIconMetrics (scale, &xo, &yo, &sz, &icon_adv);
	}

	for (i = 0; i < len && s[i]; i++)
	{
		const float *gcol;
		c = s[i] & 127;
		if (bot_on && c == '+' && CL_KPX_IsBotPlusInText (s, i, len))
		{
			CL_KPX_DrawBotIcon (cx + xo, y + yo, sz, alpha);
			cx += icon_adv;
			if (absorb_pad && icon_adv > advance)
				debt += icon_adv - advance;
			continue;
		}
		if (absorb_pad && debt > 0 && c == ' ')
		{
			int run = 0;
			while (i + run < len && (s[i + run] & 127) == ' ')
				run++;
			if (run >= 2)
			{
				int avail = (run - 1) * advance;
				int eat = (debt < avail) ? debt : avail;
				cx += run * advance - eat;
				debt -= eat;
				i += run - 1;
				continue;
			}
		}
		if (capitals && c >= 'a' && c <= 'z')
			c -= 'a' - 'A';
		gcol = (spans && span_count > 0) ? Con_ColorAtIndex (i, color, spans, span_count) : color;
		Con_DrawGlyph (cx, y, c, gcol, scale, alpha);
		cx += advance;
	}
	return cx - x;
}

static int Con_DrawGlyphText (int x, int y, const char *s, int len, int advance, float scale,
	const float *color, float alpha, qboolean capitals, qboolean detect_bots, qboolean absorb_pad)
{
	return Con_DrawGlyphTextSpans (x, y, s, len, advance, scale, color, NULL, 0,
		alpha, capitals, detect_bots, absorb_pad);
}

// up to len characters of s in the scoreboard font, one every advance pixels
void Con_DrawText (int x, int y, const char *s, int len, int advance, float scale, const float *color, qboolean capitals)
{
	int		i, c;

	if (!s)
		return;
	for (i = 0 ; i < len && s[i] ; i++, x += advance)
	{
		c = s[i] & 127;
		if (capitals && c >= 'a' && c <= 'z')
			c -= 'a' - 'A';
		Con_DrawGlyph (x, y, c, color, scale, 1.0f);
	}
}

static void Con_DrawTextSpans (int x, int y, const char *s, int len, int advance, float scale,
	const float *color, const cl_obit_span_t *spans, int span_count)
{
	int		i, c;

	if (!s)
		return;
	for (i = 0 ; i < len && s[i] ; i++, x += advance)
	{
		const float *gcol = (spans && span_count > 0) ? Con_ColorAtIndex (i, color, spans, span_count) : color;
		c = s[i] & 127;
		Con_DrawGlyph (x, y, c, gcol, scale, 1.0f);
	}
}

// a console or notify line of con.linewidth characters
static void Con_DrawLine (int y, const char *text, const float *color)
{
	Con_DrawText (CON_ADVANCE, y, text, con.linewidth, CON_ADVANCE, CON_GLYPH_SCALE, color, false);
}

void DrawString (int x, int y, char *s)
{
	if (!s || !s[0])
		return;
	Con_DrawGlyphText (x, y, s, (int)strlen (s), CON_ADVANCE, CON_STRING_SCALE, CON_COLOR_TEXT, 1.0f, true, true, false);
}

void DrawAltString (int x, int y, char *s)
{
	if (!s || !s[0])
		return;
	Con_DrawGlyphText (x, y, s, (int)strlen (s), CON_ADVANCE, CON_STRING_SCALE, CON_COLOR_ALT, 1.0f, true, true, false);
}

void DrawStringScoreboard (int x, int y, char *s, const float *color)
{
	if (!s || !s[0])
		return;
	Con_DrawGlyphText (x, y, s, (int)strlen (s), 10, 1.0f, color, 1.0f, false, true, true);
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

	if (!FS_NameInGame (Cmd_Argv(1)))
		return;

	Com_sprintf (name, sizeof(name), "%s/%s.txt", FS_Gamedir(), Cmd_Argv(1));

	Com_Printf ("Dumped console text to %s.\n", name);
	FS_CreatePath (name);
	f = FS_fopen (name, "w");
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
		for (x=0 ; buffer[x] ; x++)
			buffer[x] &= 0x7f;		// chat and coloured text are saved as plain ASCII

		fprintf (f, "%s\n", buffer);
	}

	fclose (f);
}

						
/*
================
Con_HistoryPath

The history is kept in the base directory (the folder the game is started from, unless basedir is set), not in a game
directory, so mods share it.
================
*/
static void Con_HistoryPath (char *path, int size)
{
	Com_sprintf (path, size, "%s/conhist.txt", Cvar_VariableString ("basedir"));
}

/*
================
Con_LoadHistory

Fills the typed-line history from conhist.txt (newest line first), if there is one, and then keeps con_history on
================
*/
static void Con_LoadHistory (void)
{
	char	path[MAX_OSPATH];
	char	*line;
	FILE	*f;
	int		i, c;

	Con_HistoryPath (path, sizeof(path));
	f = FS_fopen (path, "r");
	if (!f)
		return;

	for (i=1 ; i<32 ; i++)		// the line being edited stays empty
	{
		line = key_lines[(edit_line - i) & 31] + 1;		// after the ] prompt
		if (!fgets (line, MAXCMDLINE-1, f))
			break;
		if (!strchr (line, '\n'))		// longer than a typed line: the rest is dropped
			while ((c = fgetc (f)) != EOF && c != '\n')
				;
		line[strcspn (line, "\r\n")] = 0;
	}
	fclose (f);

	Cvar_Set ("con_history", "1");
}

/*
================
Con_SaveHistory

Writes the typed lines to conhist.txt, newest first, when con_history is set; removes the file when it is not
================
*/
void Con_SaveHistory (void)
{
	char	path[MAX_OSPATH];
	char	*line;
	FILE	*f;
	int		i;

	Con_HistoryPath (path, sizeof(path));
	if (!con_history || !con_history->value)
	{
		FS_remove (path);
		return;
	}

	f = FS_fopen (path, "w");
	if (!f)
		return;
	for (i=1 ; i<32 ; i++)
	{
		line = key_lines[(edit_line - i) & 31] + 1;
		if (*line)
			fprintf (f, "%s\n", line);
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

/*
================
Con_ClearNotifyKeepChat

Clears the notify times of the ordinary lines only.  Chat lines (the high bit of the first character is set) keep theirs and
fade out as usual, so loading a map or opening the console does not wipe the chat.
================
*/
void Con_ClearNotifyKeepChat (void)
{
	int		i;

	for (i=0 ; i<con.totallines ; i++)
	{
		if ((unsigned char)con.text[i*con.linewidth] < 0x80)
		{
			con.times[i] = 0;
			con.notify_kind[i] = CL_NOTIFY_NORMAL;
			con_srv_team[i] = KPX_TEAMCOLOR_NONE;
		}
	}
}

void Con_ClearNotifyNonChat (void)
{
	Con_ClearNotifyKeepChat ();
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
Console scale (con_scale: 0 = automatic from the screen height, 1 = original, larger = that factor; see SCR_ConAdvance).
The text is laid out and drawn in a virtual screen of width/s x height/s (re.Set2DScale, as the HUD); the background
picture is drawn first on the real screen so it still fills it.
*/
static float con_s = 1;		// scale in effect for this frame's console drawing
static int ConVW (void)
{
	return (int)(viddef.width / SCR_ConScale ());
}

static int ConVH (void)
{
	return (int)(viddef.height / SCR_ConScale ());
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
			re.DrawStretchPicAlpha (x, y + 2, 11, 11, (char *)stat_icon_pics[kind], a);
			return;
		}
	}

	y += 3;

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
	int		icon_w = 11;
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

static void Con_DrawStatText (int x, int y, const char *s, int step, const float *color, float alpha)
{
	while (*s)
	{
		Con_DrawGlyph (x, y, (unsigned char)*s, color, CON_GLYPH_SCALE, alpha);
		x += step;
		s++;
	}
}

static void Con_DrawKillerStats (int x, int y, const cl_kill_stats_t *ks, int step, float fade)
{
	static const float	light_text[3] = { 0.94f, 0.96f, 0.98f };
	int					icon_w = 11;
	int					icon_gap = 2;
	int					item_gap = 6;
	int					items = 0;
	int					cx = x;
	char				nbuf[24];

	if (!ks || fade <= 0.05f)
		return;

	if (ks->has_health)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->health);
		Con_DrawStatIcon (cx, y, STAT_ICON_HEALTH, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, light_text, fade);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->head_type != CL_ARMOR_NONE && ks->head_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->head_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->head_type == CL_ARMOR_HEAVY) ? STAT_ICON_HH : STAT_ICON_LH, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, light_text, fade);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->body_type != CL_ARMOR_NONE && ks->body_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->body_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->body_type == CL_ARMOR_HEAVY) ? STAT_ICON_HB : STAT_ICON_LB, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, light_text, fade);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
	if (ks->legs_type != CL_ARMOR_NONE && ks->legs_val > 0)
	{
		Com_sprintf (nbuf, sizeof(nbuf), "%d", ks->legs_val);
		if (items > 0) cx += item_gap;
		Con_DrawStatIcon (cx, y, (ks->legs_type == CL_ARMOR_HEAVY) ? STAT_ICON_HL : STAT_ICON_LL, fade);
		cx += icon_w + icon_gap;
		Con_DrawStatText (cx, y, nbuf, step, light_text, fade);
		cx += (int)strlen (nbuf) * step;
		items++;
	}
}

/*
================
Con_ClampLines

When a line-count cvar has been changed, brings it to 4..32 (as the community patch): the value itself is set, not only used.
================
*/
static void Con_ClampLines (cvar_t *c)
{
	if (!c->modified)
		return;
	if (c->value < 4)
		Cvar_SetValue (c->name, 4);
	else if (c->value > 32)
		Cvar_SetValue (c->name, 32);
	c->modified = false;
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

	con_mul = 1.0f;

	width = (viddef.width - 16) / SCR_ConAdvance ();		// as many characters as fit with a margin of 16 pixels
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
	con.linewidth = -1;

	con.initialized = true;
	Con_CheckResize ();						// lays out what was printed before the console existed
	KPLog_SetConsoleSink (Con_LogSink);		// the console is a sink of the log (kplog.h)

	Com_DPrintf ("Console initialized.\n");

//
// register our commands
//
	con_notifytime = Cvar_Get ("con_notifytime", "8", 0);
	con_scale = Cvar_Get ("con_scale", "0", CVAR_ARCHIVE);
	con_highres = Cvar_Get ("con_highres", "0", 0);
	con_brightness = Cvar_Get ("con_brightness", "1", CVAR_ARCHIVE);
	con_alpha = Cvar_Get ("con_alpha", "1", CVAR_ARCHIVE);
	con_maxwidth = Cvar_Get ("con_maxwidth", "126", CVAR_ARCHIVE);
	Cvar_Get ("con_start", "0", CVAR_ARCHIVE);
	con_notifylines = Cvar_Get ("con_notifylines", "4", CVAR_ARCHIVE);
	cl_chatlines = Cvar_Get ("cl_chatlines", "8", CVAR_ARCHIVE);
	cl_kill_highlight = Cvar_Get ("cl_kill_highlight", "1", CVAR_ARCHIVE);
	cl_kill_teamcolor = Cvar_Get ("cl_kill_teamcolor", "1", CVAR_ARCHIVE);
	cl_kill_stats = Cvar_Get ("cl_kill_stats", "1", CVAR_ARCHIVE);
	cl_server_feed = Cvar_Get ("cl_server_feed", "1", CVAR_ARCHIVE);
	cl_chat_glow = Cvar_Get ("cl_chat_glow", "1", CVAR_ARCHIVE);
	Con_ClearKillerStats ();
	Con_ClearObitColors ();
	con_autosize = Cvar_Get ("con_autosize", "1", 0);
	con_history = Cvar_Get ("con_history", "1", CVAR_ARCHIVE);

	Cmd_AddCommand ("toggleconsole", Con_ToggleConsole_f);
	Cmd_AddCommand ("togglechat", Con_ToggleChat_f);
	Cmd_AddCommand ("messagemode", Con_MessageMode_f);
	Cmd_AddCommand ("messagemode2", Con_MessageMode2_f);
	Cmd_AddCommand ("clear", Con_Clear_f);
	Cmd_AddCommand ("condump", Con_Dump_f);
	Cmd_AddCommand ("con_killtest", Con_KillTest_f);
	Con_LoadHistory ();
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
/*
The record flags of a print from the server: chat, and the colour of all its lines (an index into con_colors), picked once
for the whole print as the community patch does: the colour code sent with it (1..7: colours 4..10); chat by its first
character (">" yellow, ":name: text" grey, anything else light blue).
*/
int Con_ServerPrintFlags (qboolean chat, int code, const char *text)
{
	int		color = 0;

	if (code >= 1 && code <= 7)
		color = code + 3;
	else if (chat && text[0] == '>')
		color = 2;
	else if (chat && text[0] == ':' && strstr (text + 1, ": "))
		color = 1;
	else if (chat)
		color = 3;
	return (chat ? LF_CHAT : 0) | (color << LF_COLOR_SHIFT);
}

/*
The colour of the line a print starts, an index into con_colors: the colour of a server print (Con_ServerPrintFlags); grey
for every line of a print that starts with \1 or \2 (the alternate characters), as in the community patch. Any other
line has the colour of its log level (the patch's default colour, but errors and warnings stay visible).
*/
static int Con_LineColor (int flags, int level)
{
	if (flags & LF_COLOR_MASK)
		return (flags & LF_COLOR_MASK) >> LF_COLOR_SHIFT;
	if (flags & LF_ALT)
		return 1;
	switch (level)
	{
	case LL_ERROR:	return 4;
	case LL_WARN:	return 2;
	case LL_DEBUG:
	case LL_TRACE:	return 10;
	}
	return 0;
}

/* Quake II's Con_Print, given the record flags, the log level of the line and whether a new line
   shows in the notify area. The log's console sink (Con_LogSink) and Con_Rebuild call it. */
static int	con_cr;
static int	con_wrapped;		// the text wrapped at the line width: the next line carries on this one

static const char *Con_LocalPlayerName (void)
{
	if (cls.state == ca_active && cl.playernum >= 0 && cl.playernum < CL_MAX_CLIENTS ()
		&& cl.clientinfo[cl.playernum].name[0])
		return cl.clientinfo[cl.playernum].name;
	return Cvar_VariableString ("name");
}

static void Con_PrintRaw (const char *txt, int flags, int level, qboolean notify, int notify_kind, int srv_team)
{
	int		y;
	int		c, l;
	int		mask, color;

	if (!con.initialized)
		return;

	mask = (flags & (LF_CHAT | LF_ALT)) ? 128 : 0;
	color = Con_LineColor (flags, level);

	while ( (c = (unsigned char)*txt) )
	{
	// count word length (allow wrapping after a hyphen too)
		for (l=0 ; l< con.linewidth ; l++)
			if ( (unsigned char)txt[l] <= ' ' || (l > 0 && txt[l - 1] == '-') )
				break;

	// word wrap
		if (l != con.linewidth && (con.x + l > con.linewidth) )
		{
			con.x = 0;
			con_wrapped = true;
		}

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
				CON_COLOR(con.current) = (unsigned char)color;
				CON_CONT(con.current) = con_wrapped && c != '\n';
				CON_KIND(con.current) = notify ? (unsigned char)notify_kind : CL_NOTIFY_NORMAL;
				CON_SRV_TEAM(con.current) = (notify && notify_kind == CL_NOTIFY_SERVER)
					? (unsigned char)srv_team : KPX_TEAMCOLOR_NONE;
			}
		}

		switch (c)
		{
		case '\n':
			con.x = 0;
			con_wrapped = false;
			break;

		case '\r':
			con.x = 0;
			con_cr = 1;
			con_wrapped = false;
			break;

		default:	// display character and advance
			y = con.current % con.totallines;
			con.text[y*con.linewidth+con.x] = c | mask;
			con.x++;
			if (con.x >= con.linewidth)
			{
				con.x = 0;
				con_wrapped = true;
			}
			break;
		}

	}
}

// which new lines flash in the notify area: problems, what the game says (chat has its own overlay there), and lines
// printed for it (LF_NOTIFY: cl_stats)
static qboolean Con_Notifies (int area, int level, int flags)
{
	return level <= LL_WARN || area == LA_GAME || (flags & (LF_CHAT | LF_NOTIFY));
}

// the start of a structured event's line: "[area] " (the event text follows)
static void Con_EventPrefix (int area, int level, qboolean notify)
{
	char	pre[24];

	Com_sprintf (pre, sizeof(pre), "[%s] ", kplog_area_names[area]);
	Con_PrintRaw (pre, 0, level, notify, CL_NOTIFY_NORMAL, KPX_TEAMCOLOR_NONE);
}

static void Con_LogSink (int area, int level, int flags, const char *fragment, unsigned seq)
{
	qboolean	notify;
	qboolean	is_other_death = false;
	int			notify_kind = CL_NOTIFY_NORMAL;

	if (!KPLog_ConsoleWants (area, level, flags))
		return;
	notify = Con_Notifies (area, level, flags);
	/* Route PRINT_CHAT connection notices ("<name> connected [from <country>]") to the system feed with its dark pill */
	if (notify && area == LA_GAME && (flags & LF_CHAT)
		&& (!cl_server_feed || cl_server_feed->value != 0.0f)
		&& CL_IsServerConnectMessage (fragment))
	{
		flags &= ~(LF_CHAT | LF_COLOR_MASK);
	}
	if (notify && area == LA_GAME && !(flags & LF_CHAT))
	{
		cl_kill_stats_t ks;

		if ((flags & LF_OBIT) && (!cl_kill_stats || cl_kill_stats->value != 0.0f)
			&& CL_ParseKillerStats (fragment, &ks) && Con_AttachKillerStats (&ks))
		{
			/* Folded inline onto the preceding death line: keep in console scrollback, suppress extra HUD line */
			Con_PrintRaw (fragment, flags, level, false, CL_NOTIFY_SUPPRESSED, KPX_TEAMCOLOR_NONE);
			return;
		}

		if (CL_IsDeathMessage (fragment, (flags & LF_OBIT) != 0)
			&& !CL_KPX_IsTeamStatusMessage (fragment))
		{
			notify_kind = CL_ObitClassify (fragment, Con_LocalPlayerName ());
			if (notify_kind == CL_NOTIFY_NORMAL)
				is_other_death = true;
		}
		else
			notify_kind = CL_NOTIFY_SERVER;
	}
	if ((flags & LF_EVENT) && con.x == 0)
		Con_EventPrefix (area, level, notify);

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
			Con_PrintRaw (lbuf, flags, level, true, CL_NOTIFY_SERVER, srv_team);

			p += seg_len;
		}
		return;
	}

	Con_PrintRaw (fragment, flags, level, notify, notify_kind, KPX_TEAMCOLOR_NONE);

	/* Teamplay death messages that do NOT involve the local player: snapshot team-colored name spans */
	if (is_other_death && notify && con.initialized && con.totallines > 0 && con.current >= 0)
	{
		int				line = con.current;
		const char		*row_text = con.text + (line % con.totallines) * con.linewidth;
		int				trim_len = con.linewidth;
		cl_obit_span_t	spans[2];
		int				scount;

		while (trim_len > 0 && (row_text[trim_len - 1] & 0x7f) == ' ')
			trim_len--;
		scount = CL_KPX_ResolveDeathNameSpans (row_text, trim_len, Con_LocalPlayerName (), spans);
		if (scount > 0)
			Con_StoreObitColors (line, spans, scount);
	}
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

	if (!con.initialized || con.linewidth < 1)
		return;
	memset (con.text, ' ', CON_TEXTSIZE);
	memset (con.times, 0, sizeof(con.times));
	memset (con.color, 0, sizeof(con.color));
	memset (con.continued, 0, sizeof(con.continued));
	memset (con.notify_kind, CL_NOTIFY_NORMAL, sizeof(con.notify_kind));
	memset (con_srv_team, KPX_TEAMCOLOR_NONE, sizeof(con_srv_team));
	Con_ClearKillerStats ();
	Con_ClearObitColors ();
	con.current = con.totallines - 1;
	con.display = con.current;
	con.x = 0;
	con_cr = 0;
	con_wrapped = false;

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
			Con_EventPrefix (r.area, r.level, false);
		Con_PrintRaw (r.text, r.flags, r.level, false, CL_NOTIFY_NORMAL, KPX_TEAMCOLOR_NONE);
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
Con_CursorShown

The text cursor shows for a moment after an edit, then blinks
================
*/
static qboolean Con_CursorShown (void)
{
	return (key_edittime && cls.realtime - key_edittime < 50) || ((cls.realtime>>8)&1);
}


/*
================
Con_InputScroll

The first character drawn of an input line that is cols wide: the view moves only as far as the cursor (pos) needs, and
shows the start of the line again when the cursor goes back to minpos
================
*/
static int Con_InputScroll (int scroll, int pos, int minpos, int len, int cols)
{
	if (len < cols)
		return 0;
	if (pos - cols >= scroll)
		return pos - cols + 1;
	if (scroll > pos)
		return pos <= minpos ? 0 : pos;
	return scroll;
}


/*
================
Con_ScrollToTop

Scrolls back to the oldest line that has text, drawn 14 rows above the bottom of the console
================
*/
void Con_ScrollToTop (void)
{
	int		row;

	row = con.current - con.totallines + 1;
	if (row < 0)
		row = 0;
	while (row < con.current && con.text[(row % con.totallines)*con.linewidth] == ' ')
		row++;

	con.display = row + 14;
	if (con.display > con.current)
		con.display = con.current;
}


/*
================
Con_DrawInput

The input line scrolls horizontally to keep the cursor in view.  The cursor is a block over the character it is on,
shown for a moment after an edit and then blinking.
================
*/
void Con_DrawInput (void)
{
	static int	scroll;		// the first character of the line that is drawn
	int		i, c, len;
	char	*text;
	qboolean	shown;

	if (cls.key_dest == key_menu)
		return;
	if (cls.key_dest != key_console && cls.state == ca_active)
		return;		// don't draw anything (always draw if not active)

	text = key_lines[edit_line];
	len = strlen (text);
	scroll = Con_InputScroll (scroll, key_linepos, 1, len, con.linewidth);
	shown = Con_CursorShown ();

	for (i=0 ; i<con.linewidth ; i++)
	{
		c = (scroll+i < len) ? text[scroll+i] : ' ';
		if (scroll+i == key_linepos && shown)
			c = 11;
		Con_DrawGlyph ( (i+1)*CON_ADVANCE, con.vislines - CON_ROW - 12, c, CON_COLOR_TEXT, CON_GLYPH_SCALE, 1.0f);
	}
}


/*
================
Con_DrawChat

Chat lines as the community patch draws them, in a virtual screen 960 units high (825 wide when the screen is too narrow
for 30 columns): bottom left, newest at the bottom, 11 units to the character and 18 to the row. A message (its wrapped
rows joined) is word-wrapped at a number of columns that follows the screen's shape (62 at 16:9, 46 at 4:3), the rows
after the first indented by a character. At most cl_chatlines rows are drawn; the message that crosses the limit is
drawn whole. The colour is the one the message's first line was printed with (Con_LineColor) at 0.75
opacity, fading out between con_notifytime and 2 * con_notifytime.
================
*/
#define CHAT_ADVANCE	11
#define CHAT_ROW		18
#define CHAT_MAXTEXT	300		// characters of a message that are drawn
#define CHAT_MAXROWS	32

typedef struct
{
	int		start, len;
} chatrow_t;

// the text of the message that starts on row (high bits dropped, wrapped rows joined); the length
static int Con_JoinChat (int row, char *text)
{
	int		len = 0, n, i;
	qboolean	full = false;
	const char	*p;
	int		first = row;

	for ( ; row <= con.current && (row == first || CON_CONT (row)) ; row++)
	{
		p = con.text + (row % con.totallines)*con.linewidth;
		for (n = con.linewidth ; n > 0 && (p[n-1] & 127) == ' ' ; n--)
			;
		if (row != first && !full && len < CHAT_MAXTEXT)
			text[len++] = ' ';			// a row that ended at a space carried on in the next one
		full = n == con.linewidth;
		for (i = 0 ; i < n && len < CHAT_MAXTEXT ; i++)
			text[len++] = p[i] & 127;
	}
	text[len] = 0;
	return len;
}

// splits text into rows of at most cols characters (cols - 1 on the rows after the first): after a space or a hyphen,
// or inside a word longer than a row; returns the number of rows
static int Con_WrapChat (const char *text, int len, int cols, chatrow_t *rows)
{
	int		n = 0, start = 0, i = 0, e, end, room;

	while (i < len && n < CHAT_MAXROWS - 1)
	{
		if (text[i] == ' ')
		{
			if (i == start)
				start++;		// no row starts with a space
			i++;
			continue;
		}
		for (e = i ; e < len && text[e] != ' ' && text[e] != '-' ; e++)
			;
		room = n ? cols - 1 : cols;
		if (e - start <= room)
		{
			i = e + 1;
			continue;
		}
		end = i > start ? i : start + room;		// before this word, or in the middle of a word that is longer than a row
		rows[n].start = start;
		for (rows[n].len = end - start ; rows[n].len > 0 && text[start + rows[n].len - 1] == ' ' ; rows[n].len--)
			;
		n++;
		start = end;
		i = end;
	}
	rows[n].start = start;
	rows[n].len = len - start;
	return n + 1;
}

#define CON_CHAT_GLOW_SZ	64

static qboolean Con_ChatGlowEnabled (void)
{
	return (cl_chat_glow && cl_chat_glow->value != 0.0f && KP_OptEnabled ("cl_chat_glow")) ? true : false;
}

static struct image_s *Con_GetChatGlowImage (void)
{
	static byte				s_glow_rgba[CON_CHAT_GLOW_SZ * CON_CHAT_GLOW_SZ * 4];
	static qboolean			s_glow_built = false;
	static struct image_s	*s_glow_img = NULL;
	static cvar_t			*s_glow_gen_cvar = NULL;
	static int				s_glow_gen = -1;
	static char				s_glow_gamedir[MAX_OSPATH];
	static qboolean			s_glow_was_prepped = false;
	static struct image_s	*(*s_glow_reg_fn) (const char *, int, int, const byte *, qboolean) = NULL;
	int						cur_gen;
	const char				*cur_gd;

	if (!re.RegisterRawRGBA || !re.DrawImageQuad)
	{
		s_glow_img = NULL;
		s_glow_gen = -1;
		s_glow_gamedir[0] = 0;
		s_glow_was_prepped = false;
		s_glow_reg_fn = NULL;
		return NULL;
	}

	if (!s_glow_built)
	{
		int x, y;
		const float center = (float)(CON_CHAT_GLOW_SZ - 1) * 0.5f;
		const float inv_rad = 1.0f / (center - 1.0f);

		for (y = 0; y < CON_CHAT_GLOW_SZ; y++)
		{
			float ny = ((float)y - center) * inv_rad;
			for (x = 0; x < CON_CHAT_GLOW_SZ; x++)
			{
				float nx = ((float)x - center) * inv_rad;
				float d2 = nx * nx + ny * ny;
				byte a = 0;
				int idx = (y * CON_CHAT_GLOW_SZ + x) * 4;

				if (d2 < 1.0f)
				{
					float g = (float)exp (-3.0 * (double)d2) * (1.0f - d2);
					int ia = (int)(g * 255.0f + 0.5f);
					if (ia < 0) ia = 0;
					if (ia > 255) ia = 255;
					a = (byte)ia;
				}
				s_glow_rgba[idx + 0] = 0;
				s_glow_rgba[idx + 1] = 0;
				s_glow_rgba[idx + 2] = 0;
				s_glow_rgba[idx + 3] = a;
			}
		}
		s_glow_built = true;
	}

	if (!s_glow_gen_cvar)
		s_glow_gen_cvar = Cvar_Get ("_r_2d_gen", "0", 0);
	cur_gen = s_glow_gen_cvar ? (int)s_glow_gen_cvar->value : 0;
	cur_gd = FS_Gamedir ();
	if (!cur_gd)
		cur_gd = "";

	/* Cache across frames without per-frame RegisterRawRGBA linear scans;
	   re-register cleanly after vid_restart (_r_2d_gen bump), gamedir change,
	   GL_FreeImages (refresh_prepped drop), or ref DLL address change. */
	if (!s_glow_img || s_glow_gen != cur_gen || s_glow_reg_fn != re.RegisterRawRGBA
		|| strcmp (s_glow_gamedir, cur_gd) != 0
		|| (s_glow_was_prepped && !cl.refresh_prepped))
	{
		s_glow_img = re.RegisterRawRGBA ("kpx/chat_glow", CON_CHAT_GLOW_SZ, CON_CHAT_GLOW_SZ, s_glow_rgba, false);
		s_glow_gen = cur_gen;
		s_glow_reg_fn = re.RegisterRawRGBA;
		Com_sprintf (s_glow_gamedir, sizeof(s_glow_gamedir), "%s", cur_gd);
	}
	s_glow_was_prepped = cl.refresh_prepped;
	return s_glow_img;
}

static void Con_DrawChatGlowQuad (struct image_s *img, float x0, float y0, float x1, float y1,
	float u0, float v0, float u1, float v1, float alpha)
{
	float xy[8], uv[8], rgba[4];

	if (x1 <= x0 || y1 <= y0 || alpha <= 0.002f)
		return;
	xy[0] = x0; xy[1] = y0;
	xy[2] = x1; xy[3] = y0;
	xy[4] = x1; xy[5] = y1;
	xy[6] = x0; xy[7] = y1;
	uv[0] = u0; uv[1] = v0;
	uv[2] = u1; uv[3] = v0;
	uv[4] = u1; uv[5] = v1;
	uv[6] = u0; uv[7] = v1;
	rgba[0] = 0.0f; rgba[1] = 0.0f; rgba[2] = 0.0f; rgba[3] = alpha;
	re.DrawImageQuad (img, xy, uv, rgba);
}

static void Con_DrawChatGlowBacking (float x, float y, float w, float glyph_scale, float fade_alpha)
{
	struct image_s	*img;
	float			vis_y0, vis_y1, vis_h;
	float			pad_x, pad_y;
	float			gx0, gx1, gy0, gy1, gw, cap_w;
	float			peak_a;

	if (w <= 0.0f || glyph_scale <= 0.0f || fade_alpha <= 0.002f)
		return;
	if (fade_alpha > 1.0f)
		fade_alpha = 1.0f;

	vis_y0 = y + 2.0f * glyph_scale;
	vis_y1 = y + 18.0f * glyph_scale;
	vis_h = vis_y1 - vis_y0;
	pad_x = 12.0f * glyph_scale;
	pad_y = 5.5f * glyph_scale;

	img = Con_GetChatGlowImage ();
	if (img && re.DrawImageQuad)
	{
		peak_a = 0.34f * fade_alpha;
		gx0 = x - pad_x;
		gx1 = x + w + pad_x;
		gy0 = vis_y0 - pad_y;
		gy1 = vis_y1 + pad_y;
		gw = gx1 - gx0;
		cap_w = pad_x + 4.0f * glyph_scale;

		if (gw <= 2.0f * cap_w)
		{
			Con_DrawChatGlowQuad (img, gx0, gy0, gx1, gy1, 0.0f, 0.0f, 1.0f, 1.0f, peak_a);
		}
		else
		{
			float mid_x0 = gx0 + cap_w;
			float mid_x1 = gx1 - cap_w;
			Con_DrawChatGlowQuad (img, gx0, gy0, mid_x0, gy1, 0.0f, 0.0f, 0.5f, 1.0f, peak_a);
			Con_DrawChatGlowQuad (img, mid_x0, gy0, mid_x1, gy1, 0.5f, 0.0f, 0.5f, 1.0f, peak_a);
			Con_DrawChatGlowQuad (img, mid_x1, gy0, gx1, gy1, 0.5f, 0.0f, 1.0f, 1.0f, peak_a);
		}
	}
	else
	{
		Con_DrawRoundedPill (x - pad_x * 0.85f, vis_y0 - pad_y * 0.85f,
			w + pad_x * 1.70f, vis_h + pad_y * 1.70f, 7.0f * glyph_scale,
			0.0f, 0.0f, 0.0f, 0.14f * fade_alpha);
		Con_DrawRoundedPill (x - pad_x * 0.40f, vis_y0 - pad_y * 0.40f,
			w + pad_x * 0.80f, vis_h + pad_y * 0.80f, 5.0f * glyph_scale,
			0.0f, 0.0f, 0.0f, 0.18f * fade_alpha);
	}
}

static void Con_DrawChatGlyphHalo (int x, int y, int c, float scale, float alpha)
{
	static const float halo_col[3] = { 0.0f, 0.0f, 0.0f };
	int ch = c & 127;
	float halo_a;
	int d;

	if (ch <= ' ')
		return;
	halo_a = 0.36f * alpha;
	if (halo_a <= 0.002f)
		return;
	d = (int)(1.2f * scale + 0.5f);
	if (d < 1)
		d = 1;
	Con_DrawGlyph (x - d, y - d, ch, halo_col, scale, halo_a);
	Con_DrawGlyph (x + d, y - d, ch, halo_col, scale, halo_a);
	Con_DrawGlyph (x - d, y + d, ch, halo_col, scale, halo_a);
	Con_DrawGlyph (x + d, y + d, ch, halo_col, scale, halo_a);
}

static void Con_DrawChatGlyph (int x, int y, int c, const float *color, float scale, float alpha, qboolean glow_on)
{
	if (glow_on)
		Con_DrawChatGlyphHalo (x, y, c, scale, alpha);
	Con_DrawGlyph (x, y, c, color, scale, alpha);
}

static void Con_ClassicRowSpan (const char *text, int start_x, int trim_len, int start_cnt,
	int lim1, int lim2, qboolean bot_icon_on, int chat_pitch, int chat_icon_adv,
	int *out_start_ofs, int *out_vis_w)
{
	int k, sim_cnt = start_cnt, cur_w = 0, first_ofs = -1, last_end = 0;

	for (k = start_x; k < trim_len; k++)
	{
		int ch = text[k] & 0x7f;

		if (k > start_x)
		{
			sim_cnt++;
			if (k < trim_len - 1)
			{
				if (((text[k + 1] & 0x7f) != ' ' && sim_cnt > lim2)
					|| (sim_cnt > lim1 && ch == ' ' && (text[k + 1] & 0x7f) != ' '))
					break;
			}
		}
		if (ch == ':' && k == 0)
		{
			if (k > start_x)
				sim_cnt--;
			continue;
		}
		if (bot_icon_on && ch == '+' && CL_KPX_IsBotPlusInText (text, k, trim_len))
		{
			if (first_ofs < 0)
				first_ofs = cur_w;
			cur_w += chat_icon_adv;
			last_end = cur_w;
		}
		else
		{
			if (ch > ' ' && first_ofs < 0)
				first_ofs = cur_w;
			cur_w += chat_pitch;
			if (ch > ' ')
				last_end = cur_w;
		}
	}

	if (first_ofs < 0 || last_end <= first_ofs)
	{
		*out_start_ofs = 0;
		*out_vis_w = 0;
	}
	else
	{
		*out_start_ofs = first_ofs;
		*out_vis_w = last_end - first_ofs;
	}
}

#define CHAT_DRAW_MAX_MSGS	64
#define CHAT_DRAW_MAX_ICONS	64

typedef struct
{
	char		text[CHAT_MAXTEXT + 1];
	chatrow_t	rows[CHAT_MAXROWS];
	const float	*color;
	float		fade;
	float		alpha;
	int			len;
	int			skip;
	int			nrows;
	int			base_y;
} chat_draw_msg_t;

typedef struct
{
	int			x, y;
	float		alpha;
} chat_bot_icon_t;

static qboolean Con_DrawChat (void)
{
	static chat_draw_msg_t	msgs[CHAT_DRAW_MAX_MSGS];
	chat_bot_icon_t			icons[CHAT_DRAW_MAX_ICONS];
	int						nmsgs = 0, nicons = 0, m;
	float					k, vh, age, fade, alpha, notifytime;
	int						j, i, r, x0, cols, left, base, orig_base, adv_px;
	qboolean				bot_icon_on;
	qboolean				glow_on;
	int						ico_xo = 0, ico_yo = 0, ico_sz = 0, ico_adv_px = 0;

	int						vr_ix_px = 0, vr_iy_px = 0;

	notifytime = con_notifytime->value * 1000;
	if (notifytime <= 0)
		return false;
	left = (int)cl_chatlines->value;

	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix_px, &vr_iy_px);
	k = viddef.height * (1.0f/960);			// pixels to a unit of the virtual screen
	vh = 960;
	cols = (int)((viddef.width - 2 * vr_ix_px) / k * (1.0f/27.5f));
	if (cols < 30)
	{
		cols = 30;
		k = (viddef.width - 2 * vr_ix_px) * (1.0f/825);
		if (k < 0.25f)
			k = 0.25f;
		vh = viddef.height / k;
	}
	base = (int)(vh * 31 / 40) - (int)((float)vr_iy_px / k);		// the bottom of the lowest row, 0.775 of the way down
	orig_base = base;
	adv_px = (int)(k * CHAT_ADVANCE);

	bot_icon_on = CL_KPX_BotIconEnabled ();
	glow_on = Con_ChatGlowEnabled ();
	if (bot_icon_on)
	{
		CL_KPX_RefreshClientCache ();
		Con_BotIconMetrics (k, &ico_xo, &ico_yo, &ico_sz, &ico_adv_px);
	}

	for (j = con.current ; j >= 0 && j > con.current - con.totallines && left > 0 && nmsgs < CHAT_DRAW_MAX_MSGS ; j--)	// newest first
	{
		chat_draw_msg_t *msg;

		if (CON_TIME (j) == 0)
			continue;
		age = cls.realtime - CON_TIME (j);
		if (age > 2 * notifytime)
			break;
		if (CON_CONT (j) || (unsigned char)con.text[(j % con.totallines)*con.linewidth] < 0x80)
			continue;				// the rest of a message, or not chat

		msg = &msgs[nmsgs];
		msg->len = Con_JoinChat (j, msg->text);
		msg->color = con_colors[CON_COLOR (j)];
		msg->skip = msg->text[0] == ':';		// the marker of a player's message is not drawn
		msg->nrows = Con_WrapChat (msg->text + msg->skip, msg->len - msg->skip, cols, msg->rows);
		fade = 2 - age / notifytime;
		if (fade > 1.0f)
			fade = 1.0f;
		else if (fade < 0.0f)
			fade = 0.0f;
		alpha = fade * 0.75f;
		msg->fade = fade;
		msg->alpha = alpha;

		base -= CHAT_ROW * msg->nrows;
		msg->base_y = base;
		left -= msg->nrows;
		nmsgs++;
	}

	/* Pass 1: emit all glow backdrop quads together under one texture/state (1 batched draw call) */
	if (glow_on && nmsgs > 0)
	{
		for (m = 0; m < nmsgs; m++)
		{
			const chat_draw_msg_t *msg = &msgs[m];
			for (r = 0; r < msg->nrows; r++)
			{
				int cx_px;
				int cy_px = (int)(k * (msg->base_y + CHAT_ROW * r));
				int row_w = 0, vis_w = 0;

				x0 = r ? 2 * CHAT_ADVANCE : CHAT_ADVANCE;
				cx_px = vr_ix_px + (int)(k * x0);
				for (i = 0; i < msg->rows[r].len; i++)
				{
					int pos = msg->rows[r].start + i;
					int ch = msg->text[msg->skip + pos];
					if (bot_icon_on && ch == '+' && CL_KPX_IsBotPlusInText (msg->text + msg->skip, pos, msg->len - msg->skip))
					{
						row_w += ico_adv_px;
						vis_w = row_w;
					}
					else
					{
						row_w += adv_px;
						if ((ch & 127) > ' ')
							vis_w = row_w;
					}
				}
				if (vis_w > 0)
					Con_DrawChatGlowBacking ((float)cx_px, (float)cy_px, (float)vis_w, k, msg->fade);
			}
		}
	}

	/* Pass 2a: emit all glyph halos first, then Pass 2b: all foreground glyphs (both share font_score -> 1 batched draw call) */
	if (glow_on && nmsgs > 0)
	{
		for (m = 0; m < nmsgs; m++)
		{
			const chat_draw_msg_t *msg = &msgs[m];
			for (r = 0; r < msg->nrows; r++)
			{
				int cx_px;
				int cy_px = (int)(k * (msg->base_y + CHAT_ROW * r));

				x0 = r ? 2 * CHAT_ADVANCE : CHAT_ADVANCE;
				cx_px = vr_ix_px + (int)(k * x0);
				for (i = 0; i < msg->rows[r].len; i++)
				{
					int pos = msg->rows[r].start + i;
					int ch = msg->text[msg->skip + pos];

					if (bot_icon_on && ch == '+' && CL_KPX_IsBotPlusInText (msg->text + msg->skip, pos, msg->len - msg->skip))
					{
						cx_px += ico_adv_px;
					}
					else
					{
						Con_DrawChatGlyphHalo (cx_px, cy_px, ch, k, msg->alpha);
						cx_px += adv_px;
					}
				}
			}
		}
	}

	for (m = 0; m < nmsgs; m++)
	{
		const chat_draw_msg_t *msg = &msgs[m];
		for (r = 0; r < msg->nrows; r++)
		{
			int cx_px;
			int cy_px = (int)(k * (msg->base_y + CHAT_ROW * r));

			x0 = r ? 2 * CHAT_ADVANCE : CHAT_ADVANCE;
			cx_px = vr_ix_px + (int)(k * x0);
			for (i = 0; i < msg->rows[r].len; i++)
			{
				int pos = msg->rows[r].start + i;
				int ch = msg->text[msg->skip + pos];

				if (bot_icon_on && ch == '+' && CL_KPX_IsBotPlusInText (msg->text + msg->skip, pos, msg->len - msg->skip))
				{
					if (nicons < CHAT_DRAW_MAX_ICONS)
					{
						float icon_a = msg->alpha * 1.35f;
						if (icon_a > 1.0f)
							icon_a = 1.0f;
						icons[nicons].x = cx_px + ico_xo;
						icons[nicons].y = cy_px + ico_yo;
						icons[nicons].alpha = icon_a;
						nicons++;
					}
					cx_px += ico_adv_px;
				}
				else
				{
					Con_DrawGlyph (cx_px, cy_px, ch, msg->color, k, msg->alpha);
					cx_px += adv_px;
				}
			}
		}
	}

	/* Pass 3: emit any bot icons together after glyphs so they never split the font_score batch */
	for (i = 0; i < nicons; i++)
		CL_KPX_DrawBotIcon (icons[i].x, icons[i].y, ico_sz, icons[i].alpha);

	con_chat_top_y = (int)(k * base);
	return base < orig_base;
}

/*
================
Con_DrawClassicChat

The chat lines of the original game (hudsize -1): scaled by width / 640, word-wrapped at fixed columns, bottom anchored.
================
*/
static qboolean Con_DrawClassicChat (void)
{
	char	*text;
	int		x, i, j;
	int		time;
	float	scale;
	float	age, alpha1;
	int		lim1, lim2;
	int		lines = 0, first = 0, cnt, y;
	int		maxlines = (int)cl_chatlines->value;

	int		vr_ix_px = 0, vr_iy_px = 0;

	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix_px, &vr_iy_px);
	scale = viddef.width * (1.0f/640);		// as kingpin.exe

	lim1 = (int)(scale * 24.0);
	lim2 = (int)(scale * 30.0);

	// count the wrapped lines of the chat lines that are still visible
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

	y = (int)(scale * 360.0f) - vr_iy_px - (int)(scale * 9.0) * lines;
	con_chat_top_y = y;
	if (lines > 0)
	{
		qboolean	bot_icon_on = CL_KPX_BotIconEnabled ();
		qboolean	glow_on = Con_ChatGlowEnabled ();
		int			chat_pitch = (int)(scale * 6.0f);
		int			chat_icon_sz = (int)(scale * 8.0f + 0.5f);
		int			chat_icon_xoff = (int)(scale * 0.5f + 0.5f);
		int			chat_icon_yoff = (int)(scale * 1.0f + 0.5f);
		int			chat_icon_adv = chat_icon_xoff + chat_icon_sz + (int)(scale * 1.5f + 0.5f);

		int				base_y = y;
		int				pass;
		chat_bot_icon_t	icons[CHAT_DRAW_MAX_ICONS];
		int				nicons = 0;

		if (chat_pitch < 1)
			chat_pitch = 1;
		if (chat_icon_sz < 6)
			chat_icon_sz = 6;
		if (bot_icon_on)
			CL_KPX_RefreshClientCache ();

		/* Pass 0 (when glow_on): all glow backing quads together -> 1 batched draw call.
		   Pass 1 (when glow_on): all glyph halos, then Pass 2: all foreground glyphs ->
		   1 batched draw call; bot icons emitted last. */
		for (pass = (glow_on ? 0 : 2); pass <= 2; pass++)
		{
			y = base_y;
			for (i = first ; i <= con.current ; i++)
			{
				int			trim_len;
				int			cx;
				qboolean	row_glow_drawn = false;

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

				trim_len = con.linewidth;
				while (trim_len > 0 && (text[trim_len - 1] & 0x7f) == ' ')
					trim_len--;
				cx = vr_ix_px + chat_pitch;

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
							cx = vr_ix_px + chat_pitch;
							row_glow_drawn = false;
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
					if (pass == 0 && !row_glow_drawn)
					{
						int start_ofs = 0, vis_w = 0;
						float fade_a = (alpha1 > 0.001f) ? (calpha / alpha1) : 0.0f;
						Con_ClassicRowSpan (text, x, trim_len, cnt, lim1, lim2,
							bot_icon_on, chat_pitch, chat_icon_adv, &start_ofs, &vis_w);
						if (vis_w > 0)
							Con_DrawChatGlowBacking ((float)(cx + start_ofs), (float)y, (float)vis_w, scale * 0.5f, fade_a);
						row_glow_drawn = true;
					}
					if (bot_icon_on && (text[x] & 0x7f) == '+'
						&& CL_KPX_IsBotPlusInText (text, x, trim_len))
					{
						if (pass == 2 && nicons < CHAT_DRAW_MAX_ICONS)
						{
							float icon_a = calpha * 1.35f;
							if (icon_a > 1.0f)
								icon_a = 1.0f;
							icons[nicons].x = cx + chat_icon_xoff;
							icons[nicons].y = y + chat_icon_yoff;
							icons[nicons].alpha = icon_a;
							nicons++;
						}
						cx += chat_icon_adv;
					}
					else
					{
						if (pass == 1)
							Con_DrawChatGlyphHalo (cx, y, (unsigned char)text[x], scale * 0.5f, calpha);
						else if (pass == 2)
							re.DrawCharScoreboard (cx, y, (unsigned char)text[x], con_notify_color, scale * 0.5f, calpha);
						cx += chat_pitch;
					}
				}
				y += (int)(scale * 9.0);
			}
		}

		for (i = 0; i < nicons; i++)
			CL_KPX_DrawBotIcon (icons[i].x, icons[i].y, chat_icon_sz, icons[i].alpha);
	}
	return lines > 0;
}

/*
================
Con_DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
/* Kingpin: unless cl_oldchat is set, chat lines (first character has the high bit set, marked by the server) are drawn
   separately in the scoreboard font: word-wrapped, bottom anchored, fading out over 2 * con_notifytime (Con_DrawChat; with
   hudsize -1, as kingpin.exe 1.21 did: scaled by width/640, grey).  The say: prompt is also drawn in that font, on a
   step that follows the console's. */
void Con_DrawNotify (void)
{
	int		x, v;
	char	*text;
	int		i;
	int		skip;
	int		y;
	static int	chat_scroll;	// the first character of the chat line that is drawn
	int		cols, len, c;
	qboolean	shown;
	qboolean	had_chat = false;

	int		vr_ix_con = 0, vr_iy_con = 0;
	int		vr_ix_px = 0, vr_iy_px = 0;

	if (scr_shot_flags & 1)
		return;

	Con_ClampLines (con_notifylines);
	Con_ClampLines (cl_chatlines);

	con_s = SCR_ConScale ();
	CL_VR_GetHudInset (viddef.width, viddef.height, &vr_ix_px, &vr_iy_px);
	CL_VR_GetHudInset ((int)((float)viddef.width / con_s), (int)((float)viddef.height / con_s), &vr_ix_con, &vr_iy_con);
	v = vr_iy_con;
	if (con_s > 1.0f)
		re.Set2DScale (con_s);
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
		qboolean		use_hl = (!cl_kill_highlight || cl_kill_highlight->value != 0.0f);
		qboolean		use_team_obit = (!cl_kill_teamcolor || cl_kill_teamcolor->value != 0.0f);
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
			int stats_w = ks ? Con_MeasureKillerStats (ks, CON_ADVANCE) : 0;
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

				text_w = Con_MeasureGlyphText (text, trim_len, CON_ADVANCE, CON_GLYPH_SCALE, true);
				box_w = text_w + 10;
				if (box_w < 24)
					box_w = 24;

				Con_DrawRoundedPill ((float)(vr_ix_con + 3), (float)(v + 1), (float)box_w, 14.0f, 3.6f,
					bg_r, bg_g, bg_b, 0.90f * fade);

				Con_DrawGlyphText (vr_ix_con + 8, v, text, trim_len, CON_ADVANCE, CON_GLYPH_SCALE,
					dark_text, fade, false, true, false);
				if (ks && stats_w > 0)
					Con_DrawKillerStats (vr_ix_con + 3 + box_w + 6, v, ks, CON_ADVANCE, fade);
				v += 16;
			}
			else
			{
				const con_obitcolor_entry_t *oc = (use_team_obit && raw_kind == CL_NOTIFY_NORMAL)
					? Con_FindObitColors (line) : NULL;
				int text_w = Con_DrawGlyphTextSpans (vr_ix_con + CON_ADVANCE, v, text, trim_len, CON_ADVANCE, CON_GLYPH_SCALE,
					con_colors[CON_COLOR(line)], oc ? oc->spans : NULL, oc ? oc->count : 0,
					1.0f, false, true, false);
				if (ks && stats_w > 0)
					Con_DrawKillerStats (vr_ix_con + CON_ADVANCE + text_w + CON_ADVANCE, v, ks, CON_ADVANCE, 1.0f);
				v += CON_ROW;
			}
		}
	}
	if (con_s > 1.0f)
		re.Set2DScale (1);


	con_chat_top_y = (int)(viddef.height * 0.775f) - vr_iy_px;
	if (cl_oldchat->value == 0)
	{
		if (SCR_HudClassic ())
			had_chat = Con_DrawClassicChat ();
		else
			had_chat = Con_DrawChat ();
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
			/* Scale system messages with GUI scale (hudsize / menusize) to match chat glyph sizing */
			float	sys_s = re.Set2DScale ? (SCR_GuiScale () * 0.86f) : 1.0f;
			int		sys_vw;
			int		feed_bottom_px = had_chat ? (con_chat_top_y - (int)(viddef.height * 0.012f)) : con_chat_top_y;
			int		row_h = 15;
			int		feed_bottom_v;
			int		kill_bot_v;
			int		min_top_v;
			int		avail_rows;
			int		y_top_v;
			int		k;

			int		vr_ix_sys = 0, vr_iy_sys = 0;

			if (sys_s < 1.0f)
				sys_s = 1.0f;
			sys_vw = (int)((float)viddef.width / sys_s);
			CL_VR_GetHudInset (sys_vw, (int)((float)viddef.height / sys_s), &vr_ix_sys, &vr_iy_sys);
			feed_bottom_v = (int)((float)feed_bottom_px / sys_s);
			kill_bot_v = (int)(((float)v * con_s) / sys_s) + 4;
			min_top_v = (kill_bot_v > 42) ? kill_bot_v : 42;
			avail_rows = (feed_bottom_v - min_top_v) / row_h;

			/* Never overlap the chat block below or the kill feed above, even at max cl_chatlines */
			if (avail_rows < 0)
				avail_rows = 0;
			if (srv_count > avail_rows)
				srv_count = avail_rows;
			y_top_v = feed_bottom_v - srv_count * row_h;

			if (srv_count > 0)
			{
				if (sys_s > 1.0f && re.Set2DScale)
					re.Set2DScale (sys_s);

				for (k = 0; k < srv_count; k++)
				{
					int			line = srv_lines[srv_count - 1 - k];
					int			sy = y_top_v + k * row_h;
					int			line_age = cls.realtime - (int)CON_TIME(line);
					int			trim_len = con.linewidth;
					int			max_chars = (sys_vw - 2 * vr_ix_sys - 20) / CON_ADVANCE;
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

					text_w = Con_MeasureGlyphText (text, trim_len, CON_ADVANCE, CON_GLYPH_SCALE, true);
					box_w = text_w + 10;
					max_box_w = sys_vw - 2 * vr_ix_sys - 8;
					if (max_box_w > 24 && box_w > max_box_w)
						box_w = max_box_w;

					Con_DrawRoundedPill ((float)(vr_ix_sys + 4), (float)(sy + 1), (float)box_w, 14.0f, 3.0f,
						pill_r, pill_g, pill_b, pill_a * fade);

					Con_DrawGlyphText (vr_ix_sys + 9, sy, text, trim_len, CON_ADVANCE, CON_GLYPH_SCALE,
						col, fade, false, true, false);
				}

				if (sys_s > 1.0f && re.Set2DScale)
					re.Set2DScale (1);

				con_chat_top_y = (int)((float)y_top_v * sys_s);
			}
		}
	}

	y = (int)(v * con_s);		// the bottom of the notify lines on the real screen
	if (cls.key_dest == key_message)
	{
		// the say: prompt as the community patch draws it, on the real screen: the console's advance + 2 (at least 11)
		// for the text and one less for the prompt, 2 pixels below the notify lines
		const char	*prompt = chat_team ? "say_team:" : "say:";
		int		adv, x0;
		float	glyph;
		qboolean glow_on = Con_ChatGlowEnabled ();

		adv = SCR_ConAdvance () + 2;
		if (adv < 11)
			adv = 11;
		glyph = adv * (CON_GLYPH_SCALE / CON_ADVANCE);
		if (y)
			y += 2;
		con_notify_color[0] = 1;
		con_notify_color[1] = 1;
		con_notify_color[2] = 1;
		skip = (int)strlen (prompt) + 1;
		x0 = vr_ix_px + 7 + skip * (adv - 1);

		// the line scrolls sideways to keep the cursor in view; the cursor is an underscore over the character it is on
		len = strlen (chat_buffer);
		cols = (viddef.width - vr_ix_px - x0 - 8) / adv;
		if (cols < 8)
			cols = 8;
		chat_scroll = Con_InputScroll (chat_scroll, chat_bufferpos, 0, len, cols);
		shown = Con_CursorShown ();

		if (glow_on)
		{
			int vis_cols = len - chat_scroll;
			int cur_col = chat_bufferpos - chat_scroll + 1;
			int end_x;

			if (cur_col > vis_cols)
				vis_cols = cur_col;
			if (vis_cols > cols)
				vis_cols = cols;
			if (vis_cols < 1)
				vis_cols = 1;
			end_x = x0 + vis_cols * adv;
			Con_DrawChatGlowBacking ((float)(vr_ix_px + 7), (float)y, (float)(end_x - (vr_ix_px + 7)), glyph, 1.0f);

			for (x = 0 ; x < skip && prompt[x] ; x++)
				Con_DrawChatGlyph (vr_ix_px + 7 + x * (adv - 1), y, prompt[x], con_notify_color, glyph, 1.0f, true);
			for (x = 0 ; x < cols && chat_scroll + x <= len ; x++)
			{
				c = (unsigned char)chat_buffer[chat_scroll + x];
				if (chat_scroll + x == chat_bufferpos && shown)
					c = '_';
				if (c)
					Con_DrawChatGlyph (x0 + x * adv, y, c, con_notify_color, glyph, 1.0f, true);
			}
		}
		else
		{
			Con_DrawText (vr_ix_px + 7, y, prompt, skip, adv - 1, glyph, con_notify_color, false);
			for (x=0 ; x<cols && chat_scroll+x <= len ; x++)
			{
				c = (unsigned char)chat_buffer[chat_scroll+x];
				if (chat_scroll+x == chat_bufferpos && shown)
					c = '_';
				if (c)
					re.DrawCharScoreboard (x0 + x*adv, y, c, con_notify_color, glyph, 1.0f);
			}
		}
		y += 2 * adv;		// the glyph's height
	}

	if (y)
	{
		SCR_AddDirtyPoint (0,0);
		SCR_AddDirtyPoint (viddef.width-1, y);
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
	int				x, y;
	int				row;
	char			version[64];
	char			dltext[sizeof(cls.downloadname) + 64];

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
	Com_sprintf (version, sizeof(version), "v%s", KP_RELEASE);
	for (x=0 ; x<strlen(version) ; x++)
		Con_DrawGlyph ((int)(ConVW()*(1.0/con_mul) - con_mul*20 + 8 - 8*(int)strlen(version) +x*8), (int)(lines*(1.0/con_mul) - con_mul*4 - 8), version[x], CON_COLOR_ALT, CON_GLYPH_SCALE, 1.0f);

// draw the text from the bottom up, above the input line
	con.vislines = (int)((1.0/con_mul)*lines);
	y = con.vislines - CON_ROW - 12;

	if (cls.download)
	{
		int		have, total;

		CL_DownloadProgressKB (&have, &total);		// fast-downloads: a kpded2 transfer counts its own way
		Com_sprintf (dltext, sizeof(dltext), "%s: %dk / %dk (%d%%)", cls.downloadname, have, total, cls.downloadpercent);
		y -= CON_ROW;
		Con_DrawLine (y, dltext, CON_COLOR_ALT);
	}
	else if (CL_DownloadActive () && cls.downloadname[0])
	{
		Com_sprintf (dltext, sizeof(dltext), "Requesting %s...", cls.downloadname);
		y -= CON_ROW;
		Con_DrawLine (y, dltext, CON_COLOR_ALT);
	}

	if (con.display != con.current)
	{
	// draw arrows to show the buffer is backscrolled
		y -= CON_ROW;
		for (x=0 ; x<ConVW() ; x+=CON_ADVANCE)
			Con_DrawGlyph (x, y+1, '^', CON_COLOR_YELLOW, CON_GLYPH_SCALE, 0.5f);
	}
	else if (con_status[0] && !cl.refresh_prepped)		// (a load that failed leaves it set; the next load replaces it)
	{
	// the status line (loading progress) sits under the newest text
		y -= CON_ROW;
		Con_DrawLine (y, con_status, CON_COLOR_TEXT);
	}

	for (row = con.display ; y > 0 && row >= 0 && con.current - row < con.totallines ; row--)
	{
		const con_obitcolor_entry_t *oc = ((!cl_kill_teamcolor || cl_kill_teamcolor->value != 0.0f)
			&& CON_KIND(row) == CL_NOTIFY_NORMAL) ? Con_FindObitColors (row) : NULL;
		y -= CON_ROW;
		if (oc)
			Con_DrawTextSpans (CON_ADVANCE, y, con.text + (row % con.totallines)*con.linewidth,
				con.linewidth, CON_ADVANCE, CON_GLYPH_SCALE, con_colors[CON_COLOR(row)], oc->spans, oc->count);
		else
			Con_DrawLine (y, con.text + (row % con.totallines)*con.linewidth, con_colors[CON_COLOR(row)]);
	}

// draw the input prompt, user text, and cursor if desired
	Con_DrawInput ();

	if (con_s > 1.0f)
		re.Set2DScale (1);
}


