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
// cmd.c -- Quake script command processing module

#include <limits.h>
#include "qcommon.h"

#define	MAX_ALIAS_NAME	32

typedef struct cmdalias_s
{
	struct cmdalias_s	*next;
	char	name[MAX_ALIAS_NAME];
	char	*value;
	qboolean	from_server;	// defined by text the server sent: it runs as server text again
} cmdalias_t;

cmdalias_t	*cmd_alias;

qboolean	cmd_wait;

#define	ALIAS_LOOP_COUNT	1024		// alias expansions in one Cbuf_Execute: the one that reaches it and every later one is refused
#define	ALIAS_LOOP_COUNT_SERVER	16		// the same for the expansions that run as server text, counted apart
static int	alias_count[2];		// for detecting runaway loops: the player's text, server text


//=============================================================================

/*
============
Cmd_Wait_f

Causes execution of the remainder of the command buffer to be delayed until
next frame.  This allows commands like:
bind g "impulse 5 ; +attack ; wait ; -attack ; impulse 2"
============
*/
void Cmd_Wait_f (void)
{
	cmd_wait = true;
}


/*
=============================================================================

						COMMAND BUFFER

=============================================================================
*/

#define CMD_TEXT_BUF_SIZE	131072

/*
Text the server sends (svc_stufftext) goes into the buffer between the marker bytes CBUF_SERVER and CBUF_LOCAL, so that Cbuf_Execute
knows which lines came from the server: it sets cmd_from_server while they run, and Cmd_LocalOnly refuses them the commands and cvars
that only the player may use. Only the functions here write the marker bytes: they are dropped from all other text (a file that exec
reads may be one the server sent). Text that a line of server text adds or inserts (an alias, an exec, a command that queues text) is
server text too. The end of the buffer is always the player's text.
*/
#define	CBUF_SERVER		1		// the text after this byte came from the server
#define	CBUF_LOCAL		2		// the text after this byte is the player's own

static qboolean	cmd_from_server;
qboolean	cl_config_exec_failed = false;
qboolean	cmd_from_server_stufftext = false;

sizebuf_t	cmd_text;		// its storage grows with the text it holds (Cbuf_Room)
static char	*defer_text;	// what Cbuf_CopyToDefer kept: the text, the mark before it and the terminating 0 (NULL: none)

/*
============
Cbuf_Init
============
*/
void Cbuf_Init (void)
{
	SZ_Init (&cmd_text, NULL, 0);
	cmd_from_server = false;
	cmd_from_server_stufftext = false;
}

/*
============
Cbuf_Room

Makes room for len more bytes and the mark Cbuf_SetSource may put before the text left; false when the buffer cannot grow
to hold them (its size would pass what an int counts, or there is no memory)
============
*/
static qboolean Cbuf_Room (size_t len)
{
	size_t	need, size;
	byte	*grown;

	if (len >= (size_t)(INT_MAX - cmd_text.cursize))
		return false;
	need = (size_t)cmd_text.cursize + len + 1;
	if (need <= (size_t)cmd_text.maxsize)
		return true;
	size = (size_t)cmd_text.maxsize * 2;
	if (size < need)
		size = need;
	if (size > INT_MAX)
		size = INT_MAX;
	grown = realloc (cmd_text.data, size);
	if (!grown)
		return false;
	cmd_text.data = grown;
	cmd_text.maxsize = (int)size;
	return true;
}

// writes one marker byte at the end of the buffer
static void Cbuf_Mark (byte mark)
{
	SZ_Write (&cmd_text, &mark, 1);
}

/*
============
Cbuf_Write

Writes text at the end of the buffer without the marker bytes in it, between the marks of server text when server is set
============
*/
static void Cbuf_Write (char *text, qboolean server)
{
	if (server)
		Cbuf_Mark (CBUF_SERVER);
	for ( ; *text ; text++)
		if (*text != CBUF_SERVER && *text != CBUF_LOCAL)
			SZ_Write (&cmd_text, text, 1);
	if (server)
		Cbuf_Mark (CBUF_LOCAL);
}

/*
============
Cbuf_Add

Adds command text at the end of the buffer, as server text when server is set
============
*/
static void Cbuf_Add (char *text, qboolean server)
{
	if (!Cbuf_Room (strlen (text) + 2))
	{
		Com_Printf ("Cbuf_AddText: overflow\n");
		return;
	}
	Cbuf_Write (text, server);
}

/*
============
Cbuf_AddText

Adds command text at the end of the buffer
============
*/
void Cbuf_AddText (char *text)
{
	Cbuf_Add (text, cmd_from_server);
}

/*
============
Cbuf_AddStuffText

Adds server-stuffed command text at the end of the buffer so keybind
protection and Cmd_LocalOnly isolate server stufftext from user binds.
============
*/
void Cbuf_AddStuffText (const char *text)
{
	Cbuf_Add ((char *)text, true);
}

qboolean Cbuf_HasServerText (void)
{
	if (cmd_from_server || cmd_from_server_stufftext)
		return true;
	if (cmd_text.data && cmd_text.cursize > 0 && memchr (cmd_text.data, CBUF_SERVER, (size_t)cmd_text.cursize))
		return true;
	if (defer_text && defer_text[0] && strchr (defer_text, CBUF_SERVER))
		return true;
	return false;
}

/*
============
Cbuf_AddServerText

Adds command text the server sent at the end of the buffer
============
*/
void Cbuf_AddServerText (char *text)
{
	Cbuf_Add (text, true);
}

/*
============
Cbuf_AddLocalText

Adds command text the engine made from the player's own files at the end of the buffer, as the player's text even while
server text runs
============
*/
void Cbuf_AddLocalText (char *text)
{
	Cbuf_Add (text, false);
}

/*
============
Cbuf_Insert

Adds command text immediately after the current command, as server text when server is set (text inserted while a line of server text
runs is server text). deferred: the text is the deferred buffer, which keeps its marks and ends as the player's text.
============
*/
static void Cbuf_Insert (char *text, qboolean server, qboolean deferred)
{
	byte	*temp = NULL;
	int		templen = cmd_text.cursize;
	int		l = (int)strlen (text);

	if (!Cbuf_Room ((size_t)l + 2))
	{
		Com_Printf ("Cbuf_InsertText: overflow\n");
		return;
	}

// copy off any commands still remaining in the exec buffer
	if (templen)
	{
		temp = Z_Malloc (templen);
		memcpy (temp, cmd_text.data, templen);
		SZ_Clear (&cmd_text);
	}

// add the entire text of the file
	if (!deferred)
		Cbuf_Write (text, server && !cmd_from_server);
	else
	{
		SZ_Write (&cmd_text, text, l);
		if (cmd_from_server)
			Cbuf_Mark (CBUF_SERVER);		// the rest is the current line's server text
	}

// add the copied off data
	if (templen)
	{
		SZ_Write (&cmd_text, temp, templen);
		Z_Free (temp);
	}
}

/*
============
Cbuf_InsertText

Adds command text immediately after the current command
============
*/
void Cbuf_InsertText (char *text)
{
	Cbuf_Insert (text, cmd_from_server, false);
}

/*
============
Cbuf_InsertServerText

Adds command text immediately after the current command, as server text
============
*/
void Cbuf_InsertServerText (char *text)
{
	Cbuf_Insert (text, true, false);
}


/*
============
Cbuf_CopyToDefer

Keeps the text in the buffer for Cbuf_InsertFromDefer, in place of what it kept before, and empties the buffer
============
*/
void Cbuf_CopyToDefer (void)
{
	int		len = 0;

	if (defer_text)
		Z_Free (defer_text);
	defer_text = Z_Malloc (cmd_text.cursize + 2);
	if (cmd_from_server)
		defer_text[len++] = CBUF_SERVER;		// the rest of the current line's server text
	if (cmd_text.cursize)
		memcpy (defer_text + len, cmd_text.data, cmd_text.cursize);
	defer_text[len + cmd_text.cursize] = 0;
	cmd_text.cursize = 0;
}

/*
============
Cbuf_InsertFromDefer
============
*/
void Cbuf_InsertFromDefer (void)
{
	if (!defer_text)
		return;
	Cbuf_Insert (defer_text, false, true);
	Z_Free (defer_text);
	defer_text = NULL;
}


/*
============
Cbuf_ExecuteText
============
*/
void Cbuf_ExecuteText (int exec_when, char *text)
{
	switch (exec_when)
	{
	case EXEC_NOW:
		Cmd_ExecuteString (text);
		break;
	case EXEC_INSERT:
		Cbuf_InsertText (text);
		break;
	case EXEC_APPEND:
		Cbuf_AddText (text);
		break;
	default:
		Com_Error (ERR_FATAL, "Cbuf_ExecuteText: bad exec_when");
	}
}

/*
============
Cbuf_SetSource

Commands run as server text from here on when server is set; the text left in the buffer starts in the mode it was in (the
size checks leave room for the mark)
============
*/
static void Cbuf_SetSource (qboolean server)
{
	if (cmd_text.cursize && cmd_from_server != server && Cbuf_Room (1))
	{
		memmove (cmd_text.data + 1, cmd_text.data, cmd_text.cursize);
		cmd_text.data[0] = cmd_from_server ? CBUF_SERVER : CBUF_LOCAL;
		cmd_text.cursize++;
	}
	cmd_from_server = server;
	cmd_from_server_stufftext = server;
}

/*
============
Cbuf_Execute
============
*/
void Cbuf_Execute (void)
{
	int		i;
	char	*text;
	char	line[MAX_STRING_CHARS];
	int		quotes;
	qboolean	outer = cmd_from_server;

	alias_count[0] = alias_count[1] = 0;		// don't allow infinite alias loops

	while (cmd_text.cursize)
	{
		text = (char *)cmd_text.data;

// a marker byte: the text after it has another source
		if (text[0] == CBUF_SERVER || text[0] == CBUF_LOCAL)
		{
			cmd_from_server = (text[0] == CBUF_SERVER);
			cmd_from_server_stufftext = cmd_from_server;
			cmd_text.cursize--;
			memmove (text, text+1, cmd_text.cursize);
			continue;
		}

// find a \n or ; line break
		quotes = 0;
		for (i=0 ; i< cmd_text.cursize ; i++)
		{
			if (text[i] == CBUF_SERVER || text[i] == CBUF_LOCAL)
				break;	// it stays in the buffer: what the line inserts goes before it, in the line's mode
			if (text[i] == '"')
				quotes++;
			if ( !(quotes&1) &&  text[i] == ';')
				break;	// don't break if inside a quoted string
			if (text[i] == '\n')
				break;
		}
			
				
		if (i < MAX_STRING_CHARS)
		{
			memcpy (line, text, i);
			line[i] = 0;
		}
		else
		{
			Com_Printf ("Line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
			line[0] = 0;
		}
		
// delete the text from the command buffer and move remaining commands down
// this is necessary because commands (exec, alias) can insert data at the
// beginning of the text buffer

		if (i == cmd_text.cursize)
			cmd_text.cursize = 0;
		else
		{
			if (text[i] != CBUF_SERVER && text[i] != CBUF_LOCAL)
				i++;
			cmd_text.cursize -= i;
			memmove (text, text+i, cmd_text.cursize);
		}

// execute the command line
		cmd_from_server_stufftext = cmd_from_server;
		Cmd_ExecuteString (line);
		
		if (cmd_wait)
		{
			// skip out while text still remains in buffer, leaving it
			// for next frame
			cmd_wait = false;
			break;
		}
	}

	Cbuf_SetSource (outer);
}

/*
============
Cbuf_Abort

After an error left a command (Com_Error): the text left in the buffer keeps its mode, and what runs next is the player's
============
*/
void Cbuf_Abort (void)
{
	fs_mod_autoexec_active = false;
	Cbuf_SetSource (false);
}


/*
===============
Cbuf_AddEarlyCommands

Adds command line parameters as script statements
Commands lead with a +, and continue until another +

Set commands are added early, so they are guaranteed to be set before
the client and server initialize for the first time.

Other commands are added late, after all initialization is complete.
===============
*/
void Cbuf_AddEarlyCommands (qboolean clear)
{
	int		i;
	char	*s;

	for (i=0 ; i<COM_Argc() ; i++)
	{
		const char *var, *val;
		s = COM_Argv(i);
		if (strcmp (s, "+set"))
			continue;
		var = COM_Argv(i+1);
		val = COM_Argv(i+2);
		if (var[0] && val[0] && strchr(val, ';') && !strchr(val, '"'))
			Cbuf_AddText (va("set %s \"%s\"\n", var, val));
		else
			Cbuf_AddText (va("set %s %s\n", var, val));
		if (clear)
		{
			COM_ClearArgv(i);
			COM_ClearArgv(i+1);
			COM_ClearArgv(i+2);
		}
		i+=2;
	}
}

/*
=================
Cbuf_AddLateCommands

Adds command line parameters as script statements
Commands lead with a + and continue until a + that starts a word
quake +vid_ref gl +map amlev1

Returns true if any late commands were added, which
will keep the demoloop from immediately starting
=================
*/
qboolean Cbuf_AddLateCommands (void)
{
	int		i, j;
	int		s;
	char	*text, *build, c;
	int		argc;
	qboolean	ret;

// build the combined string to parse from
	s = 0;
	argc = COM_Argc();
	for (i=1 ; i<argc ; i++)
	{
		s += strlen (COM_Argv(i)) + 1;
	}
	if (!s)
		return false;
		
	text = Z_Malloc (s+1);
	text[0] = 0;
	for (i=1 ; i<argc ; i++)
	{
		strcat (text,COM_Argv(i));
		if (i != argc-1)
			strcat (text, " ");
	}
	
// pull out the commands
	build = Z_Malloc (s+1);
	build[0] = 0;
	
	for (i=0 ; i<s-1 ; i++)
	{
		if (text[i] == '+')
		{
			i++;

			for (j=i ; (text[j] != '+' || text[j-1] != ' ') && (text[j] != 0) ; j++)
				;

			c = text[j];
			text[j] = 0;
			
			strcat (build, text+i);
			strcat (build, "\n");
			text[j] = c;
			i = j-1;
		}
	}

	ret = (build[0] != 0);
	if (ret)
		Cbuf_AddText (build);
	
	Z_Free (text);
	Z_Free (build);

	return ret;
}


/*
==============================================================================

						SCRIPT COMMANDS

==============================================================================
*/


/*
===============
Cmd_Exec_f
===============
*/
void Cmd_Exec_f (void)
{
	char	*f, *f2;
	int		len;
	const char *arg = Cmd_Argv(1);
	qboolean is_main_cfg = (!Q_stricmp (arg, "config.cfg") ||
							!Q_stricmp (arg, "kpx_config.cfg") ||
							!Q_stricmp (arg, "config.cfg.bak"));
	qboolean	fromserver = false;

	if (Cmd_Argc () != 2)
	{
		Com_Printf ("exec <filename> : execute a script file\n");
		return;
	}

	if (!FS_NameInGame (Cmd_Argv(1)))
		return;

	len = FS_LoadExecFile (Cmd_Argv(1), (void **)&f, &fromserver);
	if (!f)
	{
		if (is_main_cfg)
		{
			char disk_path[512];
			FILE *chk;
			Com_sprintf (disk_path, sizeof(disk_path), "%s/%s", FS_Gamedir(), arg);
			chk = FS_fopen (disk_path, "rb");
			if (chk)
			{
				fclose (chk);
				cl_config_exec_failed = true;
			}
		}
		Com_Printf ("couldn't exec %s\n",Cmd_Argv(1));
		return;
	}
	Com_DPrintf ("execing %s\n",Cmd_Argv(1));
	
	// the file doesn't have a trailing 0 or newline, so append both
	{
		const char *default_suffix = (!fromserver && cl_config_loaded && !Q_stricmp (arg, "default.cfg"))
			? "cl_crash_default_binds\n" : "";
		int suffix_len = (int)strlen (default_suffix);

		f2 = Z_Malloc(len + 2 + suffix_len);
		memcpy (f2, f, len);
		f2[len] = '\n';
		if (suffix_len > 0)
			memcpy (f2 + len + 1, default_suffix, (size_t)suffix_len);
		f2[len + 1 + suffix_len] = 0;

		if (!Cbuf_Room ((size_t)len + (size_t)suffix_len + 3))
		{
			Com_Printf ("Cmd_Exec_f: %s (%d bytes) exceeds command buffer (%d bytes); not executed\n",
				Cmd_Argv(1), len, cmd_text.maxsize);
			if (is_main_cfg)
				cl_config_exec_failed = true;
		}
		else if (fromserver)
		{
			Cbuf_InsertServerText (f2);		// a config file of a downloaded pak runs as the server's text
		}
		else
		{
			Cbuf_InsertText (f2);
		}
	}

	Z_Free (f2);
	FS_FreeFile (f);
}


/*
===============
Cmd_Echo_f

Just prints the rest of the line to the console
===============
*/
void Cmd_Echo_f (void)
{
	int		i;
	
	for (i=1 ; i<Cmd_Argc() ; i++)
		Com_Printf ("%s ",Cmd_Argv(i));
	Com_Printf ("\n");
}

/*
===============
Cmd_Alias_f

Creates a new command that executes a command string (possibly ; seperated)
===============
*/
void Cmd_Alias_f (void)
{
	cmdalias_t	*a;
	char		cmd[1024];
	int			i, c;
	char		*s;

	if (Cmd_Argc() == 1)
	{
		Com_Printf ("Current alias commands:\n");
		for (a = cmd_alias ; a ; a=a->next)
			Com_Printf ("%s : %s\n", a->name, a->value);
		return;
	}

	s = Cmd_Argv(1);
	if (strlen(s) >= MAX_ALIAS_NAME)
	{
		Com_Printf ("Alias name is too long\n");
		return;
	}

	// if the alias already exists, reuse it
	for (a = cmd_alias ; a ; a=a->next)
	{
		if (!strcmp(s, a->name))
		{
			Z_Free (a->value);
			break;
		}
	}

	if (!a)
	{
		a = Z_Malloc (sizeof(cmdalias_t));
		a->next = cmd_alias;
		cmd_alias = a;
	}
	strcpy (a->name, s);	
	a->from_server = cmd_from_server;

// copy the rest of the command line
	cmd[0] = 0;		// start out with a null string
	c = Cmd_Argc();
	for (i=2 ; i< c ; i++)
	{
		strcat (cmd, Cmd_Argv(i));
		if (i != (c - 1))
			strcat (cmd, " ");
	}
	strcat (cmd, "\n");
	
	a->value = CopyString (cmd);
}

/*
=============================================================================

					COMMAND EXECUTION

=============================================================================
*/

typedef struct cmd_function_s
{
	struct cmd_function_s	*next;
	char					*name;
	xcommand_t				function;
} cmd_function_t;


static	int			cmd_argc;
static	char		*cmd_argv[MAX_STRING_TOKENS];
static	char		*cmd_null_string = "";
static	char		cmd_args[MAX_STRING_CHARS];

static	cmd_function_t	*cmd_functions;		// possible commands to execute

/*
============
Cmd_Argc
============
*/
int		Cmd_Argc (void)
{
	return cmd_argc;
}

/*
============
Cmd_Argv
============
*/
char	*Cmd_Argv (int arg)
{
	if ( (unsigned)arg >= cmd_argc )
		return cmd_null_string;
	return cmd_argv[arg];	
}

/*
============
Cmd_Args

Returns a single string containing argv(1) to argv(argc()-1)
============
*/
char		*Cmd_Args (void)
{
	return cmd_args;
}


/*
======================
Cmd_MacroExpandString
======================
*/
static qboolean Cmd_IsLocalOnlyName (const char *name);

char *Cmd_MacroExpandString (char *text)
{
	int		i, j, count, len;
	qboolean	inquote;
	char	*scan;
	static	char	expanded[MAX_STRING_CHARS];
	char	temporary[MAX_STRING_CHARS];
	char	*token, *start;

	inquote = false;
	scan = text;

	len = strlen (scan);
	if (len >= MAX_STRING_CHARS)
	{
		Com_Printf ("Line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
		return NULL;
	}

	count = 0;

	for (i=0 ; i<len ; i++)
	{
		if (scan[i] == '"')
			inquote ^= 1;
		if (inquote)
			continue;	// don't expand inside quotes
		if (scan[i] != '$')
			continue;
		// scan out the complete macro
		start = scan+i+1;
		token = COM_Parse (&start);
		if (!start)
			continue;
	
		if (Cmd_FromServer () && (Cmd_IsLocalOnlyName (token) || !Q_strcasecmp (token, "password")))
			token = "";
		else
			token = Cvar_VariableString (token);

		j = strlen(token);
		len = i + j + strlen (start);
		if (len >= MAX_STRING_CHARS)
		{
			Com_Printf ("Expanded line exceeded %i chars, discarded.\n", MAX_STRING_CHARS);
			return NULL;
		}

		strncpy (temporary, scan, i);
		strcpy (temporary+i, token);
		strcpy (temporary+i+j, start);

		strcpy (expanded, temporary);
		scan = expanded;
		i--;

		if (++count == 100)
		{
			Com_Printf ("Macro expansion loop, discarded.\n");
			return NULL;
		}
	}

	if (inquote)
	{
		Com_Printf ("Line has unmatched quote, discarded.\n");
		return NULL;
	}

	return scan;
}


/*
============
Cmd_TokenizeString

Parses the given string into command line tokens.
$Cvars will be expanded unless they are in a quoted token
============
*/
void Cmd_TokenizeString (char *text, qboolean macroExpand)
{
	int		i;
	char	*com_token;

// clear the args from the last string
	for (i=0 ; i<cmd_argc ; i++)
		Z_Free (cmd_argv[i]);
		
	cmd_argc = 0;
	cmd_args[0] = 0;
	
	// macro expand the text
	if (macroExpand)
		text = Cmd_MacroExpandString (text);
	if (!text)
		return;

	while (1)
	{
// skip whitespace up to a /n
		while (*text && *text <= ' ' && *text != '\n')
		{
			text++;
		}
		
		if (*text == '\n')
		{	// a newline seperates commands in the buffer
			text++;
			break;
		}

		if (!*text)
			return;

		// set cmd_args to everything after the first arg
		if (cmd_argc == 1)
		{
			int		l;

			strncpy (cmd_args, text, sizeof(cmd_args) - 1);
			cmd_args[sizeof(cmd_args) - 1] = 0;

			// strip off any trailing whitespace
			l = strlen(cmd_args) - 1;
			for ( ; l >= 0 ; l--)
				if (cmd_args[l] <= ' ')
					cmd_args[l] = 0;
				else
					break;
		}
			
		com_token = COM_ParseLong (&text);
		if (!text)
			return;

		if (cmd_argc < MAX_STRING_TOKENS)
		{
			cmd_argv[cmd_argc] = Z_Malloc (strlen(com_token)+1);
			strcpy (cmd_argv[cmd_argc], com_token);
			cmd_argc++;
		}
	}
	
}


/*
============
Cmd_AddCommand
============
*/
void	Cmd_AddCommand (char *cmd_name, xcommand_t function)
{
	cmd_function_t	*cmd;
	
// fail if the command is a variable name
	if (Cvar_VariableString(cmd_name)[0])
	{
		Com_Printf ("WARNING: Cmd_AddCommand: %s already defined as a var\n", cmd_name);
		return;
	}
	
// fail if the command already exists
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
	{
		if (!strcmp (cmd_name, cmd->name))
		{
			Com_Printf ("WARNING: Cmd_AddCommand: %s already defined\n", cmd_name);
			return;
		}
	}

	cmd = Z_Malloc (sizeof(cmd_function_t));
	cmd->name = cmd_name;
	cmd->function = function;
	cmd->next = cmd_functions;
	cmd_functions = cmd;
}

/*
============
Cmd_RemoveCommand
============
*/
void	Cmd_RemoveCommand (char *cmd_name)
{
	cmd_function_t	*cmd, **back;

	back = &cmd_functions;
	while (1)
	{
		cmd = *back;
		if (!cmd)
		{
			Com_Printf ("Cmd_RemoveCommand: %s not added\n", cmd_name);
			return;
		}
		if (!strcmp (cmd_name, cmd->name))
		{
			*back = cmd->next;
			Z_Free (cmd);
			return;
		}
		back = &cmd->next;
	}
}

/*
============
Cmd_CompleteCommand
============
*/
char *Cmd_CompleteCommand (char *partial)
{
	cmd_function_t	*cmd;
	int				len;
	cmdalias_t		*a;
	
	len = strlen(partial);
	
	if (!len)
		return NULL;
		
// check for exact match
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
		if (!strcmp (partial,cmd->name))
			return cmd->name;
	for (a=cmd_alias ; a ; a=a->next)
		if (!strcmp (partial, a->name))
			return a->name;

// check for partial match
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
		if (!strncmp (partial,cmd->name, len))
			return cmd->name;
	for (a=cmd_alias ; a ; a=a->next)
		if (!strncmp (partial, a->name, len))
			return a->name;

	return NULL;
}


#define	CMD_REFUSED_ARGS	256		// the most of a refused command's arguments a refusal shows

// src into dst (size characters) without its control characters, cut to fit
void Cmd_PrintableText (char *dst, int size, const char *src)
{
	int		n = 0;

	for ( ; *src && n < size - 1 ; src++)
		if ((unsigned char)*src >= ' ' && *src != 127)
			dst[n++] = *src;
	dst[n] = 0;
}

/*
============
Cmd_FromServer

True while a line of server text runs
============
*/
qboolean Cmd_FromServer (void)
{
	return cmd_from_server || cmd_from_server_stufftext;
}

/*
============
Cmd_LocalOnly

True, with a message, when a line of server text names a command or cvar that only the player may use: the libraries the engine loads,
the files it writes under a name the command or cvar gives, a file read in place of another (link), the player's key bindings (unbind,
unbindall), a local game (map, gamemap, demomap: demomap plays a demo from any full path) and text the engine runs later
(nextserver). The console, the config files and the command line use them as before.
============
*/
static qboolean Cmd_IsLocalOnlyName (const char *name)
{
	static char *const local_only[] = {
		"gl_driver", "vid_ref", "basedir", "cddir", "kp_writedir", "kp_packdirs",
		"log_file", "cl_animlog", "cl_casinglog", "s_capture", "r_lightlevel_log", "r_fxdigest", "patch_snapshotfile",
		"r_modeldigest", "r_modeltest", "r_fxtest", "r_pbrtest", "patch_snapshot", "patch_create",
		"condump", "record", "screenshot", "gl_screenshot", "logfile", "log_stats", "gl_log",
		"r_crashtest", "r_bugreport", "r_shot", "r_framecap", "r_sample", "r_frametrace", "r_lagdump", "cl_lagtrace",
		"cl_lagdump", "gl_selftest", "log_private", "log_level", "log_flush", "log_keep",
		"setenv", "cl_serverlist", "cl_master", "link", "nextserver", "unbind", "unbindall", "map", "gamemap", "demomap",
		"crash", "rcon", "rcon_password", "rcon_address", "parental_password",
		"kp_preset", "cl_crash_default_binds", "cl_apply_mod_binds"
	};
	int		i;

	for (i = 0 ; i < (int)(sizeof(local_only) / sizeof(local_only[0])) ; i++)
		if (!Q_strcasecmp (name, local_only[i]))
			return true;
	return false;
}

qboolean Cmd_LocalOnly (char *name)
{
	char	cmd[MAX_QPATH], args[CMD_REFUSED_ARGS];

	if (!Cmd_FromServer ())
		return false;
	if (Cmd_IsLocalOnlyName (name))
	{
		Cmd_PrintableText (cmd, sizeof(cmd), cmd_argv[0]);
		Cmd_PrintableText (args, sizeof(args), cmd_args);
		Com_Printf ("%s can only be used locally: %s%s%s\n", name, cmd, args[0] ? " " : "", args);
		KPLOG (LA_CORE, LL_INFO, "cmd.refused", "cmd=%s args=%s", KPLog_Q (cmd), KPLog_Q (args));
		return true;
	}
	return false;
}

/*
============
Cmd_AliasAllowed

Counts an alias expansion against the budget of its text, the player's or the server's: false, with a message, once it is spent
============
*/
static qboolean Cmd_AliasAllowed (qboolean server)
{
	if (++alias_count[server] >= (server ? ALIAS_LOOP_COUNT_SERVER : ALIAS_LOOP_COUNT))
	{
		Com_Printf ("ALIAS_LOOP_COUNT\n");
		return false;
	}
	return true;
}

/*
============
Cmd_ExecuteString

A complete command line has been parsed, so try to execute it
FIXME: lookupnoadd the token to speed search?
============
*/
void	Cmd_ExecuteString (char *text)
{	
	cmd_function_t	*cmd;
	cmdalias_t		*a;

	Cmd_TokenizeString (text, true);
			
	// execute the command line
	if (!Cmd_Argc())
		return;		// no tokens

	if (Cmd_LocalOnly (cmd_argv[0]))
		return;

	// a first word longer than a token comes back empty: the line goes out whole as chat
	if (!cmd_argv[0][0] && !cmd_from_server)
	{
		char	*s = text;
		char	line[MAX_STRING_CHARS];

		while (*s && *s <= ' ')
			s++;
		if (*s && *s != '\"')
		{
			Com_sprintf (line, sizeof(line), "say %s", s);
			Cmd_ExecuteString (line);
			return;
		}
	}

	// check functions
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
	{
		if (!Q_strcasecmp (cmd_argv[0],cmd->name))
		{
			if (!cmd->function)
			{	// forward to server command
				Cmd_ExecuteString (va("cmd %s", text));
			}
			else
				cmd->function ();
			return;
		}
	}

	// check alias
	for (a=cmd_alias ; a ; a=a->next)
	{
		if (!Q_strcasecmp (cmd_argv[0], a->name))
		{
			qboolean	server = a->from_server || cmd_from_server;		// what the server defined runs as server text

			if (Cmd_AliasAllowed (server))
				Cbuf_Insert (a->value, server, false);
			return;
		}
	}
	
	// check cvars
	if (Cvar_Command ())
		return;

	// send it as a server command if we are connected
	Cmd_ForwardToServer ();
}

/*
============
Cmd_List_f
============
*/
void Cmd_List_f (void)
{
	cmd_function_t	*cmd;
	int				i;

	i = 0;
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next, i++)
		Com_Printf ("%s\n", cmd->name);
	Com_Printf ("%i commands\n", i);
}

/*
============
Cmd_Init
============
*/
void Cmd_Init (void)
{
//
// register our commands
//
	Cmd_AddCommand ("cmdlist",Cmd_List_f);
	Cmd_AddCommand ("exec",Cmd_Exec_f);
	Cmd_AddCommand ("echo",Cmd_Echo_f);
	Cmd_AddCommand ("alias",Cmd_Alias_f);
	Cmd_AddCommand ("wait", Cmd_Wait_f);
}

