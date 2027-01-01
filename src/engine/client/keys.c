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
#include <ctype.h>
#include "client.h"
#include "cl_vote.h"
#include "cl_kpxmenu.h"
#include "cl_httpdl.h"
#include "cl_sys.h"

/*

key up events are sent even if in console mode

*/


char	key_lines[32][MAXCMDLINE];
int		key_linepos;
int		key_edittime;		// cls.realtime of the last edit: the cursor shows for a moment after it
int		shift_down=false;
int	anykeydown;

int		edit_line=0;
int		history_line=0;

char	*keybindings[256];
static char		*key_startup_bindings[256];
static qboolean	key_startup_saved = false;
static qboolean	key_restoring_startup = false;
static qboolean	key_server[256];	// the binding came from text the server sent: it runs as server text and is not saved
static char		*key_player[256];	// where key_server is set, the player's own binding, kept until the server is left
qboolean	consolekeys[256];	// if true, can't be rebound while in console
qboolean	menubound[256];	// if true, can't be rebound while in menu
int		keyshift[256];		// key to map to if shift held down in console
int		key_repeats[256];	// if > 1, it is autorepeating
qboolean	keydown[256];
cvar_t	*cl_sendarrows;	// 1: the arrow keys always send their commands to the game (0: only with a local server)

typedef struct
{
	char	*name;
	int		keynum;
} keyname_t;

keyname_t keynames[] =
{
	{"TAB", K_TAB},
	{"ENTER", K_ENTER},
	{"ESC", K_ESCAPE},
	{"SPACE", K_SPACE},
	{"B_SPACE", K_BACKSPACE},
	{"U_ARROW", K_UPARROW},
	{"D_ARROW", K_DOWNARROW},
	{"L_ARROW", K_LEFTARROW},
	{"R_ARROW", K_RIGHTARROW},

	{"ALT", K_ALT},
	{"CTRL", K_CTRL},
	{"SHIFT", K_SHIFT},
	
	{"F1", K_F1},
	{"F2", K_F2},
	{"F3", K_F3},
	{"F4", K_F4},
	{"F5", K_F5},
	{"F6", K_F6},
	{"F7", K_F7},
	{"F8", K_F8},
	{"F9", K_F9},
	{"F10", K_F10},
	{"F11", K_F11},
	{"F12", K_F12},

	{"INS", K_INS},
	{"DEL", K_DEL},
	{"PGDN", K_PGDN},
	{"PGUP", K_PGUP},
	{"HOME", K_HOME},
	{"END", K_END},

	{"MOUSE1", K_MOUSE1},
	{"MOUSE2", K_MOUSE2},
	{"MOUSE3", K_MOUSE3},
	{"MOUSE4", K_MOUSE4},
	{"MOUSE5", K_MOUSE5},

	{"JOY1", K_JOY1},
	{"JOY2", K_JOY2},
	{"JOY3", K_JOY3},
	{"JOY4", K_JOY4},

	{"AUX1", K_AUX1},
	{"AUX2", K_AUX2},
	{"AUX3", K_AUX3},
	{"AUX4", K_AUX4},
	{"AUX5", K_AUX5},
	{"AUX6", K_AUX6},
	{"AUX7", K_AUX7},
	{"AUX8", K_AUX8},
	{"AUX9", K_AUX9},
	{"AUX10", K_AUX10},
	{"AUX11", K_AUX11},
	{"AUX12", K_AUX12},
	{"AUX13", K_AUX13},
	{"AUX14", K_AUX14},
	{"AUX15", K_AUX15},
	{"AUX16", K_AUX16},
	{"AUX17", K_AUX17},
	{"AUX18", K_AUX18},
	{"AUX19", K_AUX19},
	{"AUX20", K_AUX20},
	{"AUX21", K_AUX21},
	{"AUX22", K_AUX22},
	{"AUX23", K_AUX23},
	{"AUX24", K_AUX24},
	{"AUX25", K_AUX25},
	{"AUX26", K_AUX26},
	{"AUX27", K_AUX27},
	{"AUX28", K_AUX28},
	{"AUX29", K_AUX29},
	{"AUX30", K_AUX30},
	{"AUX31", K_AUX31},
	{"AUX32", K_AUX32},

	{"KP_HOME",			K_KP_HOME },
	{"KP_UPARROW",		K_KP_UPARROW },
	{"KP_PGUP",			K_KP_PGUP },
	{"KP_LEFTARROW",	K_KP_LEFTARROW },
	{"KP_5",			K_KP_5 },
	{"KP_RIGHTARROW",	K_KP_RIGHTARROW },
	{"KP_END",			K_KP_END },
	{"KP_DOWNARROW",	K_KP_DOWNARROW },
	{"KP_PGDN",			K_KP_PGDN },
	{"KP_ENTER",		K_KP_ENTER },
	{"KP_INS",			K_KP_INS },
	{"KP_DEL",			K_KP_DEL },
	{"KP_SLASH",		K_KP_SLASH },
	{"KP_MINUS",		K_KP_MINUS },
	{"KP_PLUS",			K_KP_PLUS },

	{"MWHEEL_U", K_MWHEELUP },
	{"MWHEEL_D", K_MWHEELDOWN },
	{"MWHEEL_L", K_MWHEELLEFT },
	{"MWHEEL_R", K_MWHEELRIGHT },

	{"PAUSE", K_PAUSE},

	{"SEMICOLON", ';'},	// because a raw semicolon seperates commands

	{NULL,0}
};

/*
==============================================================================

			LINE TYPING INTO THE CONSOLE

==============================================================================
*/

void CompleteCommand (void)
{
	char	*cmd, *s;

	s = key_lines[edit_line]+1;
	if (*s == '\\' || *s == '/')
		s++;

	cmd = Cmd_CompleteCommand (s);
	if (!cmd)
		cmd = Cvar_CompleteVariable (s);
	if (cmd)
	{
		key_lines[edit_line][1] = '/';
		strcpy (key_lines[edit_line]+2, cmd);
		key_linepos = strlen(cmd)+2;
		key_lines[edit_line][key_linepos] = ' ';
		key_linepos++;
		key_lines[edit_line][key_linepos] = 0;
		return;
	}
}

static cvar_t *key_con_history;

/*
====================
Key_LoadConHistory

Fallback loader for legacy KPX kpx_conhist.txt if Con_Init() did not already load conhist.txt.
====================
*/
void Key_LoadConHistory (void)
{
	static qboolean loaded = false;
	FILE	*f = NULL;
	char	path[MAX_OSPATH];
	const char *gd = FS_Gamedir ();
	const char *rgd = FS_ReadGamedir ();
	const char *bd = FS_Basedir ();
	char	buf[MAXCMDLINE];

	if (loaded || !key_con_history || !key_con_history->value)
		return;
	/* If Con_LoadHistory() already populated history from conhist.txt, keep it as-is. */
	if (key_lines[(edit_line - 1) & 31][1])
	{
		loaded = true;
		return;
	}
	if ((!gd || !gd[0]) && (!rgd || !rgd[0]) && (!bd || !bd[0]))
		return;
	loaded = true;

	if (gd && gd[0])
	{
		Com_sprintf (path, sizeof(path), "%s/kpx_conhist.txt", gd);
		f = FS_fopen (path, "r");
	}
	if (!f && rgd && rgd[0])
	{
		Com_sprintf (path, sizeof(path), "%s/conhist.txt", rgd);
		f = FS_fopen (path, "r");
	}
	if (!f && bd && bd[0])
	{
		Com_sprintf (path, sizeof(path), "%s/conhist.txt", bd);
		f = FS_fopen (path, "r");
	}
	if (!f)
		return;
	while (fgets (buf, sizeof(buf), f))
	{
		size_t len = strlen (buf);
		while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
			buf[--len] = 0;
		if (!buf[0])
			continue;
		Com_sprintf (key_lines[edit_line] + 1, MAXCMDLINE - 1, "%s", buf);
		edit_line = (edit_line + 1) & 31;
	}
	fclose (f);
	history_line = edit_line;
	key_lines[edit_line][0] = ']';
	key_lines[edit_line][1] = 0;
	key_linepos = 1;
}

/*
====================
Key_InsertChar

Types a printable character at the cursor, if the line has room
====================
*/
static void Key_InsertChar (char *line, int *pos, int limit, int key)
{
	int		len;

	if (key < 32 || key > 126)
		return;
	len = strlen (line);
	if (len >= limit)
		return;
	memmove (line + *pos + 1, line + *pos, len - *pos + 1);
	line[*pos] = key;
	(*pos)++;
}

/*
====================
Key_CtrlDown

True when Ctrl is held for a shortcut.  Ctrl with Alt is how Windows reports AltGr (and how a layout types its AltGr
characters), so it is left to the layout.
====================
*/
qboolean Key_CtrlDown (void)
{
	return keydown[K_CTRL] && !keydown[K_ALT];
}

/*
====================
Key_PasteText

Inserts the printable characters of the first line of the clipboard at the cursor
====================
*/
static void Key_PasteText (char *line, int *pos, int limit)
{
	char	*cbd, *c;

	cbd = Sys_GetClipboardData ();
	if (!cbd)
		return;

	strtok (cbd, "\n\r\b");
	for (c = cbd ; *c ; c++)
		Key_InsertChar (line, pos, limit, *c);
	free (cbd);
}

/*
====================
Key_KeypadKey

The keypad's number keys are the cursor keys with NumLock off.  With NumLock on they type their digit (it comes in
through Key_Char) and 0 is returned for them.  Other keys are returned as they are.
====================
*/
static int Key_KeypadKey (int key)
{
	int		cursorkey;

	switch (key)
	{
	case K_KP_HOME:			cursorkey = K_HOME; break;
	case K_KP_UPARROW:		cursorkey = K_UPARROW; break;
	case K_KP_PGUP:			cursorkey = K_PGUP; break;
	case K_KP_LEFTARROW:	cursorkey = K_LEFTARROW; break;
	case K_KP_5:			cursorkey = 0; break;
	case K_KP_RIGHTARROW:	cursorkey = K_RIGHTARROW; break;
	case K_KP_END:			cursorkey = K_END; break;
	case K_KP_DOWNARROW:	cursorkey = K_DOWNARROW; break;
	case K_KP_PGDN:			cursorkey = K_PGDN; break;
	case K_KP_INS:			cursorkey = K_INS; break;
	case K_KP_DEL:			cursorkey = K_DEL; break;
	default:
		return key;
	}

	return Sys_NumLockOn () ? 0 : cursorkey;
}

/*
====================
Key_EditLine

The line editor of the console and of chat input.  line is the text and *pos the cursor in it; the cursor cannot go
before minpos (the console's line starts with a prompt character) and the line is at most limit characters long.
Left and Right move the cursor (by words with Ctrl), Home and End move it to the ends, Backspace (or Ctrl+H) and
Delete remove the character before and at the cursor, Ctrl+V and Shift+Insert paste.  Typed characters do not come
through here: Key_Char inserts them.
====================
*/
static void Key_EditLine (char *line, int *pos, int minpos, int limit, int key)
{
	if ((toupper (key) == 'V' && Key_CtrlDown ()) ||
		(key == K_INS && keydown[K_SHIFT]))
		Key_PasteText (line, pos, limit);
	else if (key == K_LEFTARROW)
	{
		if (Key_CtrlDown ())
		{	// to the start of the word before the cursor
			while (*pos > minpos && line[*pos - 1] == ' ')
				(*pos)--;
			while (*pos > minpos && line[*pos - 1] != ' ')
				(*pos)--;
		}
		else if (*pos > minpos)
			(*pos)--;
	}
	else if (key == K_RIGHTARROW)
	{
		if (Key_CtrlDown ())
		{	// to the start of the next word
			while (line[*pos] && line[*pos] != ' ')
				(*pos)++;
			while (line[*pos] == ' ')
				(*pos)++;
		}
		else if (line[*pos])
			(*pos)++;
	}
	else if (key == K_BACKSPACE || (key == 'h' && Key_CtrlDown ()))
	{
		if (*pos > minpos)
		{
			(*pos)--;
			memmove (line + *pos, line + *pos + 1, strlen (line + *pos + 1) + 1);
		}
	}
	else if (key == K_DEL)
	{
		if (line[*pos])
			memmove (line + *pos, line + *pos + 1, strlen (line + *pos + 1) + 1);
	}
	else if (key == K_HOME)
		*pos = minpos;
	else if (key == K_END)
		*pos = strlen (line);

	key_edittime = cls.realtime;
}

/*
====================
Key_DropRepeatedLine

The line just entered replaces an earlier identical line in the history: the lines between that one and the oldest move
up a place, so every line is kept once, at its latest use.
====================
*/
static void Key_DropRepeatedLine (void)
{
	int		n, c;

	for (n = 1 ; n < 31 ; n++)
	{
		c = (edit_line - n) & 31;
		if (strcmp (key_lines[c], key_lines[edit_line]))
			continue;
		for ( ; c != ((edit_line + 1) & 31) ; c = (c - 1) & 31)
			memcpy (key_lines[c], key_lines[(c - 1) & 31], strlen (key_lines[(c - 1) & 31]) + 1);	// (two different lines)
		return;
	}
}

/*
====================
Key_Console

Interactive line editing and console scrollback
====================
*/
void Key_Console (int key)
{
	key = Key_KeypadKey (key);

	if ( key == 'l' && Key_CtrlDown () )
	{
		Cbuf_AddText ("clear\n");
		return;
	}

	if ( key == K_ENTER || key == K_KP_ENTER )
	{	// backslash text are commands, else chat
		if (key_lines[edit_line][1] == '\\' || key_lines[edit_line][1] == '/')
			Cbuf_AddText (key_lines[edit_line]+2);	// skip the >
		else
			Cbuf_AddText (key_lines[edit_line]+1);	// valid command

		Cbuf_AddText ("\n");
		Com_Printf ("%s\n",key_lines[edit_line]);
		if (key_lines[edit_line][1])
		{
			Key_DropRepeatedLine ();
			edit_line = (edit_line + 1) & 31;
			Con_SaveHistory ();
		}
		history_line = edit_line;
		key_lines[edit_line][0] = ']';
		key_lines[edit_line][1] = 0;
		key_linepos = 1;
		if (cls.state == ca_disconnected)
			SCR_UpdateScreen ();	// force an update, because the command
									// may take some time
		return;
	}

	if (key == K_TAB)
	{	// command completion
		CompleteCommand ();
		key_linepos = (int)strlen (key_lines[edit_line]);
		return;
	}

	if ( ( key == K_UPARROW ) ||
		 ( ( key == 'p' ) && Key_CtrlDown () ) )
	{
		do
		{
			history_line = (history_line - 1) & 31;
		} while (history_line != edit_line
				&& !key_lines[history_line][1]);
		if (history_line == edit_line)
			history_line = (edit_line+1)&31;
		memmove(key_lines[edit_line], key_lines[history_line], strlen(key_lines[history_line]) + 1);	// (two different lines)
		key_linepos = (int)strlen(key_lines[edit_line]);
		return;
	}

	if ( ( key == K_DOWNARROW ) ||
		 ( ( key == 'n' ) && Key_CtrlDown () ) )
	{
		if (history_line == edit_line) return;
		do
		{
			history_line = (history_line + 1) & 31;
		}
		while (history_line != edit_line
			&& !key_lines[history_line][1]);
		if (history_line == edit_line)
		{
			key_lines[edit_line][0] = ']';
			key_lines[edit_line][1] = 0;
			key_linepos = 1;
		}
		else
		{
			memmove(key_lines[edit_line], key_lines[history_line], strlen(key_lines[history_line]) + 1);	// (two different lines)
			key_linepos = (int)strlen(key_lines[edit_line]);
		}
		return;
	}

	if (key == K_PGUP || key == K_MWHEELUP)
	{
		con.display -= 3;
		return;
	}

	if (key == K_PGDN || key == K_MWHEELDOWN)
	{
		con.display += 3;
		if (con.display > con.current)
			con.display = con.current;
		return;
	}

	// Home and End scroll the console when Ctrl is held or the line is empty, else they move the cursor
	if ((key == K_HOME || key == K_END) && (Key_CtrlDown () || !key_lines[edit_line][1]))
	{
		if (key == K_HOME)
			Con_ScrollToTop ();
		else
			con.display = con.current;
		return;
	}

	Key_EditLine (key_lines[edit_line], &key_linepos, 1, MAXCMDLINE-1, key);
}

//============================================================================

qboolean	chat_team;
char		chat_buffer[MAXCMDLINE];
int			chat_bufferpos = 0;		// the cursor

#define	CHAT_MAXLEN	130		// the longest chat line (as the community patch)

void Key_Message (int key)
{
	key = Key_KeypadKey (key);

	if ( key == K_ENTER || key == K_KP_ENTER )
	{
		if (chat_team)
			Cbuf_AddText ("say_team \"");
		else
			Cbuf_AddText ("say \"");
		Cbuf_AddText(chat_buffer);
		Cbuf_AddText("\"\n");

		cls.key_dest = key_game;
		chat_bufferpos = 0;
		chat_buffer[0] = 0;
		return;
	}

	if (key == K_ESCAPE)
	{
		cls.key_dest = key_game;
		chat_bufferpos = 0;
		chat_buffer[0] = 0;
		return;
	}

	Key_EditLine (chat_buffer, &chat_bufferpos, 0, CHAT_MAXLEN, key);
}

/*
====================
Key_Char

A character typed on the keyboard, as the keyboard layout makes it (the system layer calls this for each one, and does
not tell Key_Event about it).  Printable ASCII is typed into the console's line when the console is shown (or no level
is running) and into the chat line in message mode; the console key's characters are not typed.  In chat a " is stored
as ~, so it cannot end the quoted say text.
====================
*/
void Key_Char (int key)
{
	if (key < 32 || key > 126 || key == '`' || key == '~')
		return;

	if (CL_KPXMenu_CharEvent (key))
		return;

	if (CL_Vote_CharEvent (key))
		return;

	if (cls.key_dest == key_message)
	{
		if (key == '"')
			key = '~';
		Key_InsertChar (chat_buffer, &chat_bufferpos, CHAT_MAXLEN, key);
	}
	else if (cls.key_dest == key_console || (cls.key_dest == key_game && cls.state != ca_active))
		Key_InsertChar (key_lines[edit_line], &key_linepos, MAXCMDLINE-1, key);
	else
		return;

	key_edittime = cls.realtime;
}

void Key_CharEvent (int ch)
{
	Key_Char (ch);
}

//============================================================================


/*
===================
Key_StringToKeynum

Returns a key number to be used to index keybindings[] by looking at
the given string.  Single ascii characters return themselves, while
the K_* names are matched up.
===================
*/
int Key_StringToKeynum (char *str)
{
	keyname_t	*kn;
	
	if (!str || !str[0])
		return -1;
	if (!str[1])
		return str[0];

	for (kn=keynames ; kn->name ; kn++)
	{
		if (!Q_strcasecmp(str,kn->name))
			return kn->keynum;
	}
	return -1;
}

/*
===================
Key_KeynumToString

Returns a string (either a single ascii char, or a K_* name) for the
given keynum.
FIXME: handle quote special (general escape sequence?)
===================
*/
char *Key_KeynumToString (int keynum)
{
	keyname_t	*kn;	
	static	char	tinystr[2];
	
	if (keynum == -1)
		return "<KEY NOT FOUND>";
	if (keynum > 32 && keynum < 127)
	{	// printable ascii
		tinystr[0] = keynum;
		tinystr[1] = 0;
		return tinystr;
	}
	
	for (kn=keynames ; kn->name ; kn++)
		if (keynum == kn->keynum)
			return kn->name;

	return "<UNKNOWN KEYNUM>";
}


static void Key_UpdateStartupBinding (int keynum, const char *binding)
{
	if (!key_startup_saved || keynum < 0 || keynum >= 256)
		return;

	free (key_startup_bindings[keynum]);
	key_startup_bindings[keynum] = NULL;

	if (binding && binding[0])
	{
		size_t len = strlen (binding) + 1;
		key_startup_bindings[keynum] = (char *)malloc (len);
		if (key_startup_bindings[keynum])
			memcpy (key_startup_bindings[keynum], binding, len);
	}
}

/*
===================
Key_StoreBinding
===================
*/
static void Key_StoreBinding (int keynum, char *binding)
{
	char	*new;
	int		l;

// free old bindings
	if (keybindings[keynum])
	{
		Z_Free (keybindings[keynum]);
		keybindings[keynum] = NULL;
	}
			
// allocate memory for new binding
	l = strlen (binding);	
	new = Z_Malloc (l+1);
	strcpy (new, binding);
	new[l] = 0;
	keybindings[keynum] = new;
}

/*
===================
Key_SetBinding

The player's binding of a key (a bind, an unbind or a config). It replaces what a server bound to the key, and the player's
own binding the server's was keeping aside.
===================
*/
void Key_SetBinding (int keynum, char *binding)
{
	if (keynum == -1)
		return;

	if (key_server[keynum])
	{
		if (key_player[keynum])
			Z_Free (key_player[keynum]);
		key_player[keynum] = NULL;
		key_server[keynum] = false;
	}
	Key_StoreBinding (keynum, binding);

	/* Persist user-initiated keybind edits (menu, console, local exec):
	 * - While connected remotely to a mod (e.g. main -> crash), save into per-mod
	 *   <mod>/kpx_binds.cfg without polluting main's startup bindings.
	 * - Otherwise update startup bindings / kpx_config.cfg, and also sync per-mod
	 *   <mod>/kpx_binds.cfg when launched directly into a mod (+set game <mod>). */
	if (cl_config_loaded && !key_restoring_startup && !fs_mod_autoexec_active && !cmd_from_server_stufftext && !Cmd_FromServer ())
	{
		if (cl_remote_gamedir_changed)
		{
			CL_ModBinds_OnUserBind (keynum, binding);
			CL_MarkConfigDirty ();
		}
		else
		{
			if (key_startup_saved)
				Key_UpdateStartupBinding (keynum, binding);
			if (CL_ModBinds_Active ())
				CL_ModBinds_OnUserBind (keynum, binding);
			CL_MarkConfigDirty ();
		}
	}
}

/*
===================
Key_SetServerBinding

A binding from text the server sent: it keeps the player's own binding aside, for Key_RestoreServerBindings, and is not
saved in the config file.
===================
*/
static void Key_SetServerBinding (int keynum, char *binding)
{
	if (!key_server[keynum])
	{
		key_player[keynum] = keybindings[keynum];
		keybindings[keynum] = NULL;
		key_server[keynum] = true;
	}
	Key_StoreBinding (keynum, binding);
}

/*
===================
Key_RestoreServerBindings

Gives every key a server bound its player's own binding back (none if it had none): the player has left the server.
===================
*/
void Key_RestoreServerBindings (void)
{
	int		i;

	for (i=0 ; i<256 ; i++)
	{
		if (!key_server[i])
			continue;
		if (keybindings[i])
			Z_Free (keybindings[i]);
		keybindings[i] = key_player[i];
		key_player[i] = NULL;
		key_server[i] = false;
	}
}

void Key_SetBindingTransient (int keynum, char *binding)
{
	qboolean prev = key_restoring_startup;
	key_restoring_startup = true;
	Key_SetBinding (keynum, binding);
	key_restoring_startup = prev;
}

/*
===================
Key_AddBindingText

Adds text of the binding of key to the command buffer, as server text when a server made the binding
===================
*/
static void Key_AddBindingText (int key, char *text)
{
	if (key_server[key])
		Cbuf_AddServerText (text);
	else
		Cbuf_AddText (text);
}

/*
===================
Key_Unbind_f
===================
*/
void Key_Unbind_f (void)
{
	int		b;

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("unbind <key> : remove commands from a key\n");
		return;
	}
	
	b = Key_StringToKeynum (Cmd_Argv(1));
	if (b==-1)
	{
		Com_Printf ("\"%s\" isn't a valid key\n", Cmd_Argv(1));
		return;
	}

	if (Cmd_FromServer () && CL_ModBinds_BlocksServerBind (b, ""))
		return;

	Key_SetBinding (b, "");
}

void Key_Unbindall_f (void)
{
	int		i;
	
	for (i=0 ; i<256 ; i++)
		if (keybindings[i])
			Key_SetBinding (i, "");
}


/*
===================
Key_Bind_f
===================
*/
void Key_Bind_f (void)
{
	int			i, c, b;
	char		cmd[1024];
	
	c = Cmd_Argc();

	if (c < 2)
	{
		Com_Printf ("bind <key> [command] : attach a command to a key\n");
		return;
	}
	b = Key_StringToKeynum (Cmd_Argv(1));
	if (b==-1)
	{
		Com_Printf ("\"%s\" isn't a valid key\n", Cmd_Argv(1));
		return;
	}

	if (c == 2)
	{
		if (keybindings[b])
			Com_Printf ("\"%s\" = \"%s\"\n", Cmd_Argv(1), keybindings[b] );
		else
			Com_Printf ("\"%s\" is not bound\n", Cmd_Argv(1) );
		return;
	}
	
// copy the rest of the command line
	cmd[0] = 0;		// start out with a null string
	for (i=2 ; i< c ; i++)
	{
		strcat (cmd, Cmd_Argv(i));
		if (i != (c-1))
			strcat (cmd, " ");
	}

	if (Cmd_FromServer ())
	{
		char	shown[256];

		if (!cmd[0] || cls.state < ca_connected)
			return;
		if (CL_ModBinds_BlocksServerBind (b, cmd))
		{
			Cmd_PrintableText (shown, sizeof(shown), cmd);
			KPLOG (LA_CLIENT, LL_DEBUG, "bind.server.blocked", "key=%s cmd=%s", KPLog_Q (Key_KeynumToString (b)), KPLog_Q (shown));
			return;
		}
		Key_SetServerBinding (b, cmd);
		Cmd_PrintableText (shown, sizeof(shown), cmd);
		Com_Printf ("Server bound %s to \"%s\"\n", Key_KeynumToString (b), shown);
		KPLOG (LA_CLIENT, LL_INFO, "bind.server", "key=%s cmd=%s", KPLog_Q (Key_KeynumToString (b)), KPLog_Q (shown));
		return;
	}
	Key_SetBinding (b, cmd);
}

/*
============
Key_WriteBindings

Writes lines containing "bind key value" for the player's own bindings, never a server's
============
*/
void Key_WriteBindings (FILE *f)
{
	int		i;
	char	*binding;

	for (i=0 ; i<256 ; i++)
	{
		binding = key_server[i] ? key_player[i] : keybindings[i];
		if (binding && binding[0])
			fprintf (f, "bind %s \"%s\"\n", Key_KeynumToString(i), binding);
	}
}

void Key_SaveStartupBindings (void)
{
	int		i;

	if (key_startup_saved)
		return;

	for (i = 0; i < 256; i++)
	{
		if (keybindings[i])
		{
			size_t len = strlen (keybindings[i]) + 1;
			key_startup_bindings[i] = (char *)malloc (len);
			if (key_startup_bindings[i])
				memcpy (key_startup_bindings[i], keybindings[i], len);
		}
		else
		{
			key_startup_bindings[i] = NULL;
		}
	}
	key_startup_saved = true;
}

void Key_RestoreStartupBindings (qboolean discard)
{
	int		i;

	if (!key_startup_saved)
		return;

	key_restoring_startup = true;
	for (i = 0; i < 256; i++)
	{
		Key_SetBinding (i, key_startup_bindings[i] ? key_startup_bindings[i] : "");
		if (discard)
		{
			free (key_startup_bindings[i]);
			key_startup_bindings[i] = NULL;
		}
	}
	key_restoring_startup = false;
	if (discard)
		key_startup_saved = false;
}

qboolean Key_HasStartupBindings (void)
{
	return key_startup_saved;
}

char *const *Key_GetStartupBindings (void)
{
	return key_startup_saved ? key_startup_bindings : NULL;
}

void Key_WriteStartupBindings (FILE *f)
{
	int		i;

	if (!key_startup_saved)
	{
		Key_WriteBindings (f);
		return;
	}

	for (i = 0; i < 256; i++)
		if (key_startup_bindings[i] && key_startup_bindings[i][0])
			fprintf (f, "bind %s \"%s\"\n", Key_KeynumToString(i), key_startup_bindings[i]);
}


/*
============
Key_QueueBindings

Adds unbindall and the bind lines of the config file at path to the end of the command buffer; false when the file
cannot be read
============
*/
qboolean Key_QueueBindings (const char *path)
{
	FILE	*f;
	char	*text, *line, *end;
	int		len;

	f = FS_fopen (path, "rb");
	if (!f)
		return false;
	len = FS_filelength (f);
	if (len < 0)
	{
		fclose (f);
		return false;
	}
	text = Z_Malloc (len + 1);
	len = (int)fread (text, 1, len, f);
	fclose (f);
	text[len] = 0;

	Cbuf_AddLocalText ("unbindall\n");
	for (line = text; line; line = end ? end + 1 : NULL)
	{
		end = strchr (line, '\n');
		if (end)
			*end = 0;
		if (!strncmp (line, "bind ", 5))
		{
			Cbuf_AddLocalText (line);
			Cbuf_AddLocalText ("\n");
		}
	}
	Z_Free (text);
	return true;
}

/*
============
Key_Bindlist_f

============
*/
void Key_Bindlist_f (void)
{
	int		i;

	for (i=0 ; i<256 ; i++)
		if (keybindings[i] && keybindings[i][0])
			Com_Printf ("%s \"%s\"%s\n", Key_KeynumToString(i), keybindings[i], key_server[i] ? " (server)" : "");
}


/*
===================
Key_Init
===================
*/
void Key_Init (void)
{
	int		i;

	for (i=0 ; i<32 ; i++)
	{
		key_lines[i][0] = ']';
		key_lines[i][1] = 0;
	}
	key_linepos = 1;
	
//
// init ascii characters in console mode
//
	for (i=32 ; i<128 ; i++)
		consolekeys[i] = true;
	consolekeys[K_ENTER] = true;
	consolekeys[K_KP_ENTER] = true;
	consolekeys[K_TAB] = true;
	consolekeys[K_LEFTARROW] = true;
	consolekeys[K_KP_LEFTARROW] = true;
	consolekeys[K_RIGHTARROW] = true;
	consolekeys[K_KP_RIGHTARROW] = true;
	consolekeys[K_UPARROW] = true;
	consolekeys[K_KP_UPARROW] = true;
	consolekeys[K_DOWNARROW] = true;
	consolekeys[K_KP_DOWNARROW] = true;
	consolekeys[K_BACKSPACE] = true;
	consolekeys[K_HOME] = true;
	consolekeys[K_KP_HOME] = true;
	consolekeys[K_END] = true;
	consolekeys[K_KP_END] = true;
	consolekeys[K_PGUP] = true;
	consolekeys[K_KP_PGUP] = true;
	consolekeys[K_PGDN] = true;
	consolekeys[K_KP_PGDN] = true;
	consolekeys[K_SHIFT] = true;
	consolekeys[K_INS] = true;
	consolekeys[K_DEL] = true;
	consolekeys[K_KP_INS] = true;
	consolekeys[K_DEL] = true;
	consolekeys[K_KP_DEL] = true;
	consolekeys[K_MWHEELUP] = true;
	consolekeys[K_MWHEELDOWN] = true;
	consolekeys[K_KP_SLASH] = true;
	consolekeys[K_KP_PLUS] = true;
	consolekeys[K_KP_MINUS] = true;
	consolekeys[K_KP_5] = true;

	consolekeys['`'] = false;
	consolekeys['~'] = false;

	for (i=0 ; i<256 ; i++)
		keyshift[i] = i;
	for (i='a' ; i<='z' ; i++)
		keyshift[i] = i - 'a' + 'A';
	keyshift['1'] = '!';
	keyshift['2'] = '@';
	keyshift['3'] = '#';
	keyshift['4'] = '$';
	keyshift['5'] = '%';
	keyshift['6'] = '^';
	keyshift['7'] = '&';
	keyshift['8'] = '*';
	keyshift['9'] = '(';
	keyshift['0'] = ')';
	keyshift['-'] = '_';
	keyshift['='] = '+';
	keyshift[','] = '<';
	keyshift['.'] = '>';
	keyshift['/'] = '?';
	keyshift[';'] = ':';
	keyshift['\''] = '"';
	keyshift['['] = '{';
	keyshift[']'] = '}';
	keyshift['`'] = '~';
	keyshift['\\'] = '|';

	menubound[K_ESCAPE] = true;
	for (i=0 ; i<12 ; i++)
		menubound[K_F1+i] = true;

//
// register our functions
//
	cl_sendarrows = Cvar_Get ("cl_sendarrows", "0", CVAR_ARCHIVE);
	key_con_history = Cvar_Get ("con_history", "1", CVAR_ARCHIVE);
	/* Key_LoadConHistory() runs from CL_Init() after Con_Init() as a legacy kpx_conhist.txt fallback. */
	Cmd_AddCommand ("bind",Key_Bind_f);
	Cmd_AddCommand ("unbind",Key_Unbind_f);
	Cmd_AddCommand ("unbindall",Key_Unbindall_f);
	Cmd_AddCommand ("bindlist",Key_Bindlist_f);
}

/*
===================
Key_Event

Called by the system between frames for both key up and key down events
Should NOT be called during an interrupt!
===================
*/
void Key_Event (int key, qboolean down, unsigned time)
{
	char	*kb;
	char	cmd[1024];

	if (in_script->value)
		return;

	// the wheel scrolls the console like PgUp and PgDn whenever the console is shown
	if ((key == K_MWHEELUP || key == K_MWHEELDOWN)
		&& !CL_KPXMenu_IsOpen ()
		&& (cls.key_dest == key_console || (cls.key_dest == key_game && cls.state != ca_active)))
	{
		if (down)
			Key_Console (key == K_MWHEELUP ? K_PGUP : K_PGDN);
		return;
	}

	// while a demo plays the wheel controls it (cl_demoplay.c)
	if ((key == K_MWHEELUP || key == K_MWHEELDOWN) && cls.key_dest == key_game && !CL_Vote_IsMenuOpen () && !CL_KPXMenu_IsOpen () && SV_DemoPlaying ())
	{
		if (down)
			CL_DemoWheel (key == K_MWHEELUP ? 1 : -1, keydown[K_SHIFT], keydown[K_CTRL]);
		return;
	}

	// update auto-repeat status
	if (down)
	{
		key_repeats[key]++;
		// autorepeats are ignored in the game; menus, the console, the vote menu, KPX features and the chat prompt take them all
		if (cls.key_dest == key_game && cls.state == ca_active && !CL_Vote_IsMenuOpen () && !CL_KPXMenu_IsOpen ()
			&& key_repeats[key] > 1)
			return;
			
		if (key >= 200 && !keybindings[key] && key_repeats[key] == 1)
			Com_Printf ("%s is unbound, hit F4 to set.\n", Key_KeynumToString (key) );
	}
	else
	{
		key_repeats[key] = 0;
	}

	if (key == K_MOUSE1)
		CL_ViewDrag (down);		// a demo's view is turned by hand while the left button is held

	if (key == K_SHIFT)
		shift_down = down;

	// console key is hardcoded, so the user can never unbind it
	if (key == '`' || key == '~')
	{
		if (!down)
			return;
		CL_KPXMenu_Close ();
		Con_ToggleConsole_f ();
		return;
	}

	// win_f12quit: 0 = disabled, 1 = confirm within 3s, 2 = quit immediately
	if (key == K_F12 && down)
	{
		static cvar_t	*win_f12quit;
		static int		f12_confirm_time;

		if (!win_f12quit)
			win_f12quit = Cvar_Get ("win_f12quit", "0", CVAR_ARCHIVE);
		if (win_f12quit->value >= 2)
		{
			Cbuf_AddText ("quit\n");
			return;
		}
		if (win_f12quit->value >= 1)
		{
			int now = Sys_Milliseconds ();
			if (f12_confirm_time && now - f12_confirm_time < 3000)
			{
				Cbuf_AddText ("quit\n");
				return;
			}
			f12_confirm_time = now;
			SCR_CenterPrint ("Press F12 again to quit");
			return;
		}
	}

	// the arrow keys reach the game as commands when cl_sendarrows is set or a server runs in this process
	if (down && key_repeats[key] == 1 && !CL_KPXMenu_IsOpen () && (cl_sendarrows->value || Com_ServerState ()))
	{
		if (key == K_LEFTARROW)
			Cbuf_AddText ("cmd leftarrow\n");
		else if (key == K_RIGHTARROW)
			Cbuf_AddText ("cmd rightarrow\n");
		else if (key == K_UPARROW)
			Cbuf_AddText ("cmd uparrow\n");
		else if (key == K_DOWNARROW)
			Cbuf_AddText ("cmd downarrow\n");
	}

	// wide scrollable Options -> KPX Features modal window
	if (CL_KPXMenu_KeyEvent (key, down))
		return;

	// on-demand F4 voting GUI and F1/F2/F3 active vote shortcuts
	if (CL_Vote_KeyEvent (key, down))
		return;

	// menu key is hardcoded, so the user can never unbind it
	if (key == K_ESCAPE)
	{
		if (!down)
			return;

		if (cls.autoreconnect_active)
		{
			CL_AutoReconnect_Cancel ();
			cls.state = ca_disconnected;
			Com_Printf ("Auto-reconnect cancelled.\n");
			return;
		}

		if (cls.state == ca_connected && CL_HttpDL_IsActive ())
		{
			CL_HttpDL_Cancel ();
			CL_Disconnect ();
			Com_Printf ("Download cancelled.\n");
			return;
		}

		// layout bit 1 is the scoreboard; 2 and 4 are the inventory and the help computer
		if ((cl.frame.playerstate.stats[STAT_LAYOUTS] & (2 | 4)) && cls.key_dest == key_game)
		{	// put away help computer / inventory
			Cbuf_AddText ("cmd putaway\n");
			return;
		}
		switch (cls.key_dest)
		{
		case key_message:
			Key_Message (key);
			break;
		case key_menu:
			M_Keydown (key);
			break;
		case key_game:
		case key_console:
			M_Menu_Main_f ();
			break;
		default:
			Com_Error (ERR_FATAL, "Bad cls.key_dest");
		}
		return;
	}

	// track if any key is down for BUTTON_ANY
	keydown[key] = down;
	if (down)
	{
		if (key_repeats[key] == 1)
			anykeydown++;
	}
	else
	{
		anykeydown--;
		if (anykeydown < 0)
			anykeydown = 0;
	}

//
// key up events only generate commands if the game key binding is
// a button command (leading + sign).  These will occur even in console mode,
// to keep the character from continuing an action started before a console
// switch.  Button commands include the kenum as a parameter, so multiple
// downs can be matched with ups
//
	if (!down)
	{
		kb = keybindings[key];
		if (kb && kb[0] == '+')
		{
			Com_sprintf (cmd, sizeof(cmd), "-%s %i %i\n", kb+1, key, time);
			Key_AddBindingText (key, cmd);
		}
		if (keyshift[key] != key)
		{
			kb = keybindings[keyshift[key]];
			if (kb && kb[0] == '+')
			{
				Com_sprintf (cmd, sizeof(cmd), "-%s %i %i\n", kb+1, key, time);
				Key_AddBindingText (keyshift[key], cmd);
			}
		}
		return;
	}

//
// if not a consolekey, send to the interpreter no matter what mode is
//
	if ( (cls.key_dest == key_menu && menubound[key])
	|| (cls.key_dest == key_console && !consolekeys[key])
	|| (cls.key_dest == key_game && ( cls.state == ca_active || !consolekeys[key] ) ) )
	{
		kb = keybindings[key];
		if (kb)
		{
			if (kb[0] == '+')
			{	// button commands add keynum and time as a parm
				Com_sprintf (cmd, sizeof(cmd), "%s %i %i\n", kb, key, time);
				Key_AddBindingText (key, cmd);
				if (!strncmp (kb, "+attack", 7) && cls.key_dest == key_game)
					CL_NetStats_FirePressed (true);		// net.shot times the press from the key event (cl_netstats.c)
			}
			else
			{
				Key_AddBindingText (key, kb);
				Key_AddBindingText (key, "\n");
			}
		}
		return;
	}

	if (!down)
		return;		// other systems only care about key down events

	if (shift_down)
		key = keyshift[key];

	switch (cls.key_dest)
	{
	case key_message:
		Key_Message (key);
		break;
	case key_menu:
		M_Keydown (key);
		break;

	case key_game:
	case key_console:
		Key_Console (key);
		break;
	default:
		Com_Error (ERR_FATAL, "Bad cls.key_dest");
	}
}

/*
===================
Key_ClearStates
===================
*/
void Key_ClearStates (void)
{
	int		i;

	anykeydown = false;

	for (i=0 ; i<256 ; i++)
	{
		if ( keydown[i] || key_repeats[i] )
			Key_Event( i, false, 0 );
		keydown[i] = 0;
		key_repeats[i] = 0;
	}
	CL_Input_ClearActivate ();
}
