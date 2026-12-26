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
// common.c -- misc functions used in client and server
#include "qcommon.h"
#include "kptimescale.h"
#include "kp_features.h"		// joyeuse-kpx
#include "kpx_version.h"		// joyeuse-kpx
#include "kp_build.h"	// build\gen: the commit this build comes from
#include <setjmp.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* data defined in this file */
cvar_t	*deathmatch;
cvar_t	*verbose;

#define	MAXPRINTMSG	4096

#define MAX_NUM_ARGVS	256


int		com_argc;
char	*com_argv[MAX_NUM_ARGVS+1];

int		realtime;

jmp_buf abortframe;		// an ERR_DROP occured, exit the entire frame


FILE	*log_stats_file;

cvar_t	*host_speeds;
cvar_t	*log_stats;
cvar_t	*developer;
cvar_t	*timescale;
cvar_t	*fixedtime;
cvar_t	*logfile_active;	// 1 = buffer log, 2 = flush after each print
cvar_t	*showtrace;
cvar_t	*dedicated;
cvar_t	*kp_extlimits_world;
cvar_t	*kp_extlimits_game;
cvar_t	*kp_zfar;

FILE	*logfile;

int			server_state;

// host_speeds times
int		time_before_game;
int		time_after_game;
int		time_before_ref;
int		time_after_ref;

/*
============================================================================

CLIENT / SERVER interactions

============================================================================
*/

static int	rd_target;
static char	*rd_buffer;
static int	rd_buffersize;
static void	(*rd_flush)(int target, char *buffer);

void Com_BeginRedirect (int target, char *buffer, int buffersize, void (*flush))
{
	if (!target || !buffer || !buffersize || !flush)
		return;
	rd_target = target;
	rd_buffer = buffer;
	rd_buffersize = buffersize;
	rd_flush = flush;

	*rd_buffer = 0;
}

// sends what was printed since Com_BeginRedirect and turns the redirect off; does nothing when none is active, so Com_Error
// and Com_Quit (which do not return to the command that began it) can call it
void Com_EndRedirect (void)
{
	if (!rd_flush)
		return;

	rd_flush(rd_target, rd_buffer);

	rd_target = 0;
	rd_buffer = NULL;
	rd_buffersize = 0;
	rd_flush = NULL;
}

/*
The level of a plain Com_Printf, guessed from its text (the old prints have no level of their own):
"WARNING..." or "...: warning: ..." is a warning, "ERROR..." or "...: error: ..." an error. Quake II's own conventions mark
detail: a line starting with "..." is a sub-step of an init ("...setting mode", "...enabling GL_EXT_x") and one starting with
"-------" a section ruler ("------- sound initialization -------"); both are debug. Anything else is info.
*/
int Com_PrintLevel (const char *msg)
{
	const char	*s = msg;

	while (*s == 1 || *s == 2 || *s == ' ' || *s == '*' || *s == '\n')
		s++;
	if (!Q_strncasecmp ((char *)s, "WARNING", 7) || strstr (msg, ": warning:"))
		return LL_WARN;
	if (!Q_strncasecmp ((char *)s, "ERROR", 5) || strstr (msg, ": error:"))
		return LL_ERROR;
	if (!strncmp (s, "...", 3) || !strncmp (s, "-------", 7))
		return LL_DEBUG;
	return LL_INFO;
}

static void Com_CreatePath (const char *path)
{
	char	buf[MAX_OSPATH + 32];
	char	*ofs;

	if (!path || !path[0])
		return;
	Com_sprintf (buf, sizeof(buf), "%s", path);
	for (ofs = buf + 1; *ofs; ofs++)
	{
		if (*ofs == '/' || *ofs == '\\')
		{
			if (ofs == buf + 2 && buf[1] == ':')
				continue;
			*ofs = 0;
			Sys_Mkdir (buf);
			*ofs = '/';
		}
	}
}

/*
=============
Com_PrintText

Every print ends here. The console and the log file are sinks of the log (kplog.c, console.c).
=============
*/
void Com_PrintText (int area, int level, int flags, char *msg)
{
	if (level >= LL_INFO && SV_DemoRewinding ())
		return;		// a demo being wound back prints only warnings and errors (cl_demoplay.c)

	if (rd_target)
	{
		if ((strlen (msg) + strlen(rd_buffer)) > (rd_buffersize - 1))
		{
			rd_flush(rd_target, rd_buffer);
			*rd_buffer = 0;
		}
		strncat (rd_buffer, msg, rd_buffersize - 1 - strlen (rd_buffer));
		return;
	}

	KPLog_Print (area, level, flags, msg);
		
	// also echo to debugging console
	if (level <= LL_INFO)
		Sys_ConsoleOutput (msg);

	// logfile (Quake II's qconsole.log, kept for old scripts; log_file is the structured log)
	if (logfile_active && logfile_active->value && level <= LL_INFO)
	{
		char	name[MAX_OSPATH + 16];
		
		if (!logfile)
		{
			Com_sprintf (name, sizeof(name), "%s/qconsole.log", FS_Gamedir ());
			Com_CreatePath (name);
			logfile = FS_fopen (name, "w");
		}
		if (logfile)
			fprintf (logfile, "%s", msg);
		if (logfile_active->value > 1)
			fflush (logfile);		// force it to save every time
	}
}

/*
=============
Com_Printf

Both client and server can use this, and it will output
to the apropriate place.
=============
*/
void Com_Printf (char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;

	Com_PrintText (LA_CORE, Com_PrintLevel (msg), 0, msg);
}

void Com_PrintfEx (int area, int level, int flags, char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	if ((unsigned)area < LA_NUM && !KPLOG_ON (area, level) && !rd_target)
		return;
	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;

	Com_PrintText (area, level, flags, msg);
}


/*
================
Com_DPrintf

A Com_Printf that only shows up if the "developer" cvar is set
================
*/
/* a debug record. The console shows it with developer and verbose set (as before) or con_loglevel debug;
   log_keep (default debug) keeps it in memory, so lowering con_loglevel later shows it too. */
void Com_DPrintf (char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];
		
	if (!KPLOG_ON (LA_CORE, LL_DEBUG))
		return;
	if (rd_target && (!developer || !developer->value || !verbose || !verbose->value))
		return;			// a remote console gets them only when they used to show

	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;
	
	Com_PrintText (LA_CORE, LL_DEBUG, 0, msg);
}

// Com_Printf / Com_DPrintf of a file that defines KPLOG_AREA (qcommon.h)
void Com_PrintfArea (int area, char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;

	Com_PrintText (area, Com_PrintLevel (msg), 0, msg);
}

void Com_DPrintfArea (int area, char *fmt, ...)
{
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	if ((unsigned)area >= LA_NUM)
		area = LA_CORE;
	if (!KPLOG_ON (area, LL_DEBUG))
		return;
	if (rd_target && (!developer || !developer->value || !verbose || !verbose->value))
		return;

	va_start (argptr,fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, argptr);
	va_end (argptr);
	msg[sizeof(msg) - 1] = 0;

	Com_PrintText (area, LL_DEBUG, 0, msg);
}


// why the client is being dropped, for its client.disconnect event (cl_main.c): set by the caller before
// Com_Error ("user", "reconnect", ...) or here ("server" for ERR_DISCONNECT, "error" for any other ERR_DROP); NULL after
const char	*com_drop_reason;
char		com_drop_msg[256];

/*
=============
Com_Error

Both client and server can use this, and it will
do the apropriate things.
=============
*/
void Com_Error (int code, char *fmt, ...)
{
	va_list		argptr1;
	static char		msg[MAXPRINTMSG];
	static	qboolean	recursive;

	if (recursive)
		Sys_Error ("recursive error after: %s", msg);
	recursive = true;

	Com_EndRedirect ();		// the error leaves the command that began a redirect; later output is not its reply

#ifdef _WIN32
	// give Alt+Tab back while the error is shown (win32/win_focus.c)
	if (win_allowalttab && !win_allowalttab->value)
		WIN_EnableAltTab ();
#endif

	va_start (argptr1,fmt);
	vsnprintf (msg, sizeof(msg), fmt, argptr1);
	msg[sizeof(msg) - 1] = 0;
	va_end (argptr1);
	
	// no record here of its own: ERR_DROP's banner below is an error record (its text starts with ERROR after
	// the stars), ERR_FATAL's is the crash report line (Sys_CrashReport), and a disconnect is not a problem.
	// The client's disconnect event (client.disconnect, cl_main.c) reads why from com_drop_reason / com_drop_msg.
	Com_sprintf (com_drop_msg, sizeof(com_drop_msg), "%s", msg);
	{
		int	n = (int)strlen (com_drop_msg);

		while (n > 0 && (com_drop_msg[n - 1] == '\n' || com_drop_msg[n - 1] == ' '))
			com_drop_msg[--n] = 0;		// "Server disconnected\n"
	}

	if (code == ERR_DISCONNECT)
	{
		if (!com_drop_reason)
			com_drop_reason = "server";
		CL_Drop ();
		com_drop_reason = NULL;
		recursive = false;
		longjmp (abortframe, -1);
	}
	else if (code == ERR_DROP)
	{
		// a drop the user asked for (the disconnect command unwinds through here) is not an error
		if (com_drop_reason)
			Com_DPrintf ("********************\nERROR: %s\n********************\n", msg);
		else
		{
			com_drop_reason = "error";
			Com_Printf ("********************\nERROR: %s\n********************\n", msg);
		}
		SV_Shutdown (va("Server crashed: %s\n", msg), false);
		CL_Drop ();
		com_drop_reason = NULL;
		recursive = false;
		longjmp (abortframe, -1);
	}
	else
	{
		SV_Shutdown (va("Server fatal crashed: %s\n", msg), false);
		CL_Shutdown ();
	}

	if (logfile)
	{
		fclose (logfile);
		logfile = NULL;
	}

	Sys_CrashReport (msg, NULL);	// the log ring to crash/ (sys_crash.c)

	Sys_Error ("%s", msg);
}


/*
=============
Com_Quit

Both client and server can use this, and it will
do the apropriate things.
=============
*/
void Com_Quit (void)
{
	Com_EndRedirect ();		// quit by rcon: the reply goes out and the shutdown output reaches the console and logs
	CL_LagDump ("quit");
	SV_Shutdown ("Server quit\n", false);
	CL_Shutdown ();

	if (logfile)
	{
		fclose (logfile);
		logfile = NULL;
	}

	KPLOG (LA_CORE, LL_INFO, "quit", "frames=%d seconds=%.1f", KPLog_FrameCount (), KPLog_Time ());
	KPLog_Shutdown ();

	Sys_Quit ();
}


/*
==================
Com_ServerState
==================
*/
int Com_ServerState (void)
{
	return server_state;
}

/*
==================
Com_VersionNumber

This release's major * 100 + minor, from KP_RELEASE: 122 for "1.22.x". The userinfo "ver" is this
number; the version cvar, the GameSpy gamever and the server's wrong-protocol reply are Com_VersionString, "1.22".
==================
*/
int Com_VersionNumber (void)
{
	const char	*dot = strchr (KP_RELEASE, '.');

	return atoi (KP_RELEASE) * 100 + (dot ? atoi (dot + 1) : 0);
}

const char *Com_VersionString (void)
{
	static char	s[16];

	Com_sprintf (s, sizeof(s), "%i.%02i", Com_VersionNumber () / 100, Com_VersionNumber () % 100);
	return s;
}

/*
==================
Com_SetServerState
==================
*/
void Com_SetServerState (int state)
{
	server_state = state;
}


/*
==============================================================================

			MESSAGE IO FUNCTIONS

Handles byte ordering and avoids alignment errors
==============================================================================
*/

vec3_t	bytedirs[NUMVERTEXNORMALS] =
{
#include "../client/anorms.h"
};

//
// KPX Layer B wire protocol mode (default = PROTOCOL_VERSION 32)
//
int kpx_msg_read_protocol = PROTOCOL_VERSION;
int kpx_msg_write_protocol = PROTOCOL_VERSION;

void MSG_SetReadProtocol (int protocol)
{
	kpx_msg_read_protocol = (protocol == PROTOCOL_KPX) ? PROTOCOL_KPX : PROTOCOL_VERSION;
}

int MSG_GetReadProtocol (void)
{
	return kpx_msg_read_protocol;
}

void MSG_SetWriteProtocol (int protocol)
{
	kpx_msg_write_protocol = (protocol == PROTOCOL_KPX) ? PROTOCOL_KPX : PROTOCOL_VERSION;
}

int MSG_GetWriteProtocol (void)
{
	return kpx_msg_write_protocol;
}

void KPX_WriteCaps (sizebuf_t *sb, const kpx_caps_t *caps)
{
	MSG_WriteShort (sb, (int)caps->version);
	MSG_WriteShort (sb, (int)caps->coord_bits);
	MSG_WriteLong (sb, (int)caps->max_edicts);
	MSG_WriteLong (sb, (int)caps->max_models);
	MSG_WriteLong (sb, (int)caps->max_sounds);
	MSG_WriteLong (sb, (int)caps->max_images);
	MSG_WriteLong (sb, (int)caps->max_lightflares);
	MSG_WriteLong (sb, (int)caps->max_juniors);
	MSG_WriteLong (sb, (int)caps->max_clients);
	MSG_WriteLong (sb, (int)caps->max_msglen);
	MSG_WriteLong (sb, (int)caps->flags);
}

void KPX_ReadCaps (sizebuf_t *sb, kpx_caps_t *caps)
{
	memset (caps, 0, sizeof(*caps));
	caps->version         = (unsigned short)MSG_ReadShort (sb);
	caps->coord_bits      = (unsigned short)MSG_ReadShort (sb);
	caps->max_edicts      = (unsigned int)MSG_ReadLong (sb);
	caps->max_models      = (unsigned int)MSG_ReadLong (sb);
	caps->max_sounds      = (unsigned int)MSG_ReadLong (sb);
	caps->max_images      = (unsigned int)MSG_ReadLong (sb);
	caps->max_lightflares = (unsigned int)MSG_ReadLong (sb);
	caps->max_juniors     = (unsigned int)MSG_ReadLong (sb);
	caps->max_clients     = (unsigned int)MSG_ReadLong (sb);
	caps->max_msglen      = (unsigned int)MSG_ReadLong (sb);
	caps->flags           = (unsigned int)MSG_ReadLong (sb);
	KPX_CapsComputeOffsets (caps);
}

//
// writing functions
//

void MSG_WriteChar (sizebuf_t *sb, int c)
{
	byte	*buf;
	
#ifdef PARANOID
	if (c < -128 || c > 127)
		Com_Error (ERR_FATAL, "MSG_WriteChar: range error");
#endif

	buf = SZ_GetSpace (sb, 1);
	buf[0] = c;
}

void MSG_WriteByte (sizebuf_t *sb, int c)
{
	byte	*buf;
	
#ifdef PARANOID
	if (c < 0 || c > 255)
		Com_Error (ERR_FATAL, "MSG_WriteByte: range error");
#endif

	buf = SZ_GetSpace (sb, 1);
	buf[0] = c;
}

void MSG_WriteShort (sizebuf_t *sb, int c)
{
	byte	*buf;
	
#ifdef PARANOID
	if (c < ((short)0x8000) || c > (short)0x7fff)
		Com_Error (ERR_FATAL, "MSG_WriteShort: range error");
#endif

	buf = SZ_GetSpace (sb, 2);
	buf[0] = c&0xff;
	buf[1] = c>>8;
}

void MSG_WriteLong (sizebuf_t *sb, int c)
{
	byte	*buf;
	
	buf = SZ_GetSpace (sb, 4);
	buf[0] = c&0xff;
	buf[1] = (c>>8)&0xff;
	buf[2] = (c>>16)&0xff;
	buf[3] = c>>24;
}

void MSG_WriteFloat (sizebuf_t *sb, float f)
{
	union
	{
		float	f;
		int	l;
	} dat;
	
	
	dat.f = f;
	dat.l = LittleLong (dat.l);
	
	SZ_Write (sb, &dat.l, 4);
}

void MSG_WriteString (sizebuf_t *sb, char *s)
{
	if (!s)
		SZ_Write (sb, "", 1);
	else
		SZ_Write (sb, s, strlen(s)+1);
}

void MSG_WriteCoord (sizebuf_t *sb, float f)
{
	if (kpx_msg_write_protocol == PROTOCOL_KPX)
		MSG_WriteLong (sb, (int)(f*8));
	else
		MSG_WriteShort (sb, (int)(f*8));
}

void MSG_WritePos (sizebuf_t *sb, vec3_t pos)
{
	if (kpx_msg_write_protocol == PROTOCOL_KPX)
	{
		MSG_WriteLong (sb, (int)(pos[0]*8));
		MSG_WriteLong (sb, (int)(pos[1]*8));
		MSG_WriteLong (sb, (int)(pos[2]*8));
	}
	else
	{
		MSG_WriteShort (sb, (int)(pos[0]*8));
		MSG_WriteShort (sb, (int)(pos[1]*8));
		MSG_WriteShort (sb, (int)(pos[2]*8));
	}
}

void MSG_WriteAngle (sizebuf_t *sb, float f)
{
	MSG_WriteByte (sb, AngleToInt(f*256/360) & 255);
}

void MSG_WriteAngle16 (sizebuf_t *sb, float f)
{
	MSG_WriteShort (sb, ANGLE2SHORT(f));
}


void MSG_WriteDeltaUsercmd (sizebuf_t *buf, usercmd_t *from, usercmd_t *cmd)
{
	int		bits;

//
// send the movement message
//
	bits = 0;
	if (cmd->angles[0] != from->angles[0])
		bits |= CM_ANGLE1;
	if (cmd->angles[1] != from->angles[1])
		bits |= CM_ANGLE2;
	if (cmd->angles[2] != from->angles[2])
		bits |= CM_ANGLE3;
	if (cmd->forwardmove != from->forwardmove)
		bits |= CM_FORWARD;
	if (cmd->sidemove != from->sidemove)
		bits |= CM_SIDE;
	if (cmd->upmove != from->upmove)
		bits |= CM_UP;
	if (cmd->buttons != from->buttons)
		bits |= CM_BUTTONS;
	if (cmd->impulse != from->impulse)
		bits |= CM_IMPULSE;

    MSG_WriteByte (buf, bits);

	if (bits & CM_ANGLE1)
		MSG_WriteShort (buf, cmd->angles[0]);
	if (bits & CM_ANGLE2)
		MSG_WriteShort (buf, cmd->angles[1]);
	if (bits & CM_ANGLE3)
		MSG_WriteShort (buf, cmd->angles[2]);
	
	if (bits & CM_FORWARD)
		MSG_WriteShort (buf, cmd->forwardmove);
	if (bits & CM_SIDE)
	  	MSG_WriteShort (buf, cmd->sidemove);
	if (bits & CM_UP)
		MSG_WriteShort (buf, cmd->upmove);

 	if (bits & CM_BUTTONS)
	  	MSG_WriteByte (buf, cmd->buttons);
 	if (bits & CM_IMPULSE)
	    MSG_WriteByte (buf, cmd->impulse);

    MSG_WriteByte (buf, cmd->msec);
	MSG_WriteByte (buf, cmd->lightlevel);
}


void MSG_WriteDir (sizebuf_t *sb, vec3_t dir)
{
	int		i, best;
	float	d, bestd;
	
	if (!dir)
	{
		MSG_WriteByte (sb, 0);
		return;
	}

	bestd = 0;
	best = 0;
	for (i=0 ; i<NUMVERTEXNORMALS ; i++)
	{
		d = DotProduct (dir, bytedirs[i]);
		if (d > bestd)
		{
			bestd = d;
			best = i;
		}
	}
	MSG_WriteByte (sb, best);
}


void MSG_ReadDir (sizebuf_t *sb, vec3_t dir)
{
	int		b;

	b = MSG_ReadByte (sb);
	if (b < 0 || b >= NUMVERTEXNORMALS)
	{
		static int	last_bad_dir_ms = -10000;
		int			now_ms = Sys_Milliseconds ();

		if (now_ms - last_bad_dir_ms >= 5000 || now_ms < last_bad_dir_ms)
		{
			last_bad_dir_ms = now_ms;
			KPLOG (LA_NET, LL_WARN, "net.bad_dir", "byte=%d max=%d", b, NUMVERTEXNORMALS);
		}
		VectorClear (dir);
		return;
	}
	VectorCopy (bytedirs[b], dir);
}

qboolean MSG_ReadStartSound (sizebuf_t *sb, int max_edicts, int max_sounds, msg_sound_t *out, int *bad_field)
{
	int		flags;
	int		sound_num;
	int		channel, ent;
	float	volume, attenuation, ofs;
	vec3_t	pos_v;
	qboolean has_pos = false;

	if (bad_field)
		*bad_field = 0;

	flags = MSG_ReadByte (sb);
	if (flags & SND_INDEX16)
		sound_num = (unsigned short)MSG_ReadShort (sb);
	else
		sound_num = MSG_ReadByte (sb);

	if (flags & SND_VOLUME)
		volume = MSG_ReadByte (sb) / 255.0f;
	else
		volume = DEFAULT_SOUND_PACKET_VOLUME;

	if (flags & SND_ATTENUATION)
		attenuation = MSG_ReadByte (sb) / 64.0f;
	else
		attenuation = DEFAULT_SOUND_PACKET_ATTENUATION;

	if (flags & SND_OFFSET)
		ofs = MSG_ReadByte (sb) / 1000.0f;
	else if (flags & SND_OFFSET_NEG)
	{
		ofs = MSG_ReadByte (sb) / 64.0f;
		ofs *= -1.0f;
	}
	else
		ofs = 0.0f;

	if (flags & SND_ENT)
	{
		if (flags & SND_ENT32)
			channel = MSG_ReadLong (sb);
		else
			channel = (unsigned short)MSG_ReadShort (sb);
		ent = channel >> 3;
		channel &= 7;
	}
	else
	{
		ent = 0;
		channel = 0;
	}

	if (flags & SND_POS)
	{
		MSG_ReadPos (sb, pos_v);
		has_pos = true;
	}
	else
	{
		VectorClear (pos_v);
	}

	if (out)
	{
		out->flags = flags;
		out->sound_num = sound_num;
		out->ent = ent;
		out->channel = channel;
		out->volume = volume;
		out->attenuation = attenuation;
		out->ofs = ofs;
		out->has_pos = has_pos;
		VectorCopy (pos_v, out->pos);
	}

	if ((flags & SND_ENT) && (ent < 0 || ent >= max_edicts))
	{
		if (bad_field)
			*bad_field = 1;
		return false;
	}
	if (sound_num < 0 || sound_num >= max_sounds)
	{
		if (bad_field)
			*bad_field = 2;
		return false;
	}
	return true;
}

qboolean MSG_ReadCompressedPacketFrame (sizebuf_t *sb, qboolean kpx_proto, const byte **payload_out, int *len_out)
{
	int	len;

	len = kpx_proto ? (int)(unsigned short)MSG_ReadShort (sb) : MSG_ReadShort (sb);
	if (len_out)
		*len_out = len;
	if (payload_out)
		*payload_out = NULL;
	if (len < 0 || sb->readcount + len > sb->cursize)
		return false;
	if (payload_out)
		*payload_out = sb->data + sb->readcount;
	sb->readcount += len;
	return true;
}


/*
==================
MSG_ModelPartChanges

What a delta of one model part carries: 1 modelindex, 2 invisible_objects,
4 skinnum. Only these fields are sent, so only they count as a change; the
rest of a model_part_t and its padding never reach the wire. Zero means
there is nothing to send for the part.
==================
*/
int MSG_ModelPartChanges (const model_part_t *from, const model_part_t *to)
{
	int		b;

	b = 0;
	if (to->modelindex != from->modelindex)
		b |= 1;
	if (to->invisible_objects != from->invisible_objects)
		b |= 2;
	if (memcmp (to->skinnum, from->skinnum, MAX_MODELPART_OBJECTS))
		b |= 4;
	return b;
}


/*
==================
MSG_ModelLightingBits

What an entity's lighting is on the wire: up to three light indexes (+1) in
10 bit fields. Only these are sent, so only they count as a change; the other
fields of a model_lighting_t (the client fills them from its own light table)
and its padding never reach the wire.
==================
*/
static int MSG_ModelLightingBits (const model_lighting_t *lighting)
{
	int		n, bits;

	bits = 0;
	for (n=0 ; n<lighting->num_dir_lights ; n++)
		bits += (lighting->light_indexes[n] + 1) << (n*10);
	return bits;
}


/*
==================
MSG_WriteDeltaEntity

Writes part of a packetentities message.
Can delta from either a baseline or a previous packet_entity
==================
*/
void MSG_WriteDeltaEntity (entity_state_t *from, entity_state_t *to, sizebuf_t *msg, qboolean force, qboolean newentity, int closeorigin, int version)
{
	int				partmasko1, im, j, skinmask5o, lightbitsj;
	int				b;
	int	bits1;
	int				partbits[MAX_MODEL_PARTS];

	if (!to->number)
		Com_Error (ERR_FATAL, "Unset entity number");
	if (to->number >= (kpx_msg_write_protocol == PROTOCOL_KPX ? 65535 : MAX_EDICTS))
		Com_Error (ERR_FATAL, "Entity number >= MAX_EDICTS");

// send an update
	bits1 = 0;

	if (to->number >= 256)
		bits1 |= U_NUMBER16;		// number8 is implicit otherwise

	if (to->origin[0] != from->origin[0])
		bits1 |= U_ORIGIN1;
	if (to->origin[1] != from->origin[1])
		bits1 |= U_ORIGIN2;
	if (to->origin[2] != from->origin[2])
		bits1 |= U_ORIGIN3;

	// Kingpin: a small step is sent as three bytes (see U_ORIGIN_BYTE)
	if (closeorigin && (bits1 & (U_ORIGIN1|U_ORIGIN2|U_ORIGIN3)) && VectorDistance (to->origin, from->origin) < 32)
		bits1 |= U_ORIGIN_BYTE;

	if ( to->angles[0] != from->angles[0] )
		bits1 |= U_ANGLE1;		
	if ( to->angles[1] != from->angles[1] )
		bits1 |= U_ANGLE2;
	if ( to->angles[2] != from->angles[2] )
		bits1 |= U_ANGLE3;
		
	if ( to->skinnum != from->skinnum )
	{
		if ((unsigned)to->skinnum < 256)
			bits1 |= U_SKIN8;
		else if ((unsigned)to->skinnum < 0x10000)
			bits1 |= U_SKIN16;
		else
			bits1 |= (U_SKIN8|U_SKIN16);
	}
		
	if ( to->frame != from->frame )
	{
		if (to->frame < 256)
			bits1 |= U_FRAME8;
		else
			bits1 |= U_FRAME16;
	}

	if ( to->effects != from->effects )
	{
		if (to->effects < 256)
			bits1 |= U_EFFECTS8;
		else if (to->effects < 0x8000)
			bits1 |= U_EFFECTS16;
		else
			bits1 |= U_EFFECTS16|U_EFFECTS8;
	}

	if ( to->renderfx != from->renderfx || to->renderfx2 != from->renderfx2 )
	{
		unsigned rf_max = (unsigned)to->renderfx | (unsigned)to->renderfx2;
		if (rf_max < 256)
			bits1 |= U_RENDERFX8;
		else if (rf_max < 0x8000)
			bits1 |= U_RENDERFX16;
		else
			bits1 |= U_RENDERFX8|U_RENDERFX16;
	}

	if ( to->solid != from->solid )
		bits1 |= U_SOLID;

	// event is not delta compressed, just 0 compressed
	if ( to->event  )
		bits1 |= U_EVENT;
	
	if ( to->modelindex != from->modelindex )
		bits1 |= U_MODEL;
	partmasko1 = 0;
	if (!(to->modelindex == 255 && version >= 0x72))
	{
		if ( to->num_parts != from->num_parts)
			bits1 |= U_NUMPARTS;
		for (im=0 ; im<MAX_MODEL_PARTS ; im++)
		{
			partbits[im] = MSG_ModelPartChanges (&from->model_parts[im], &to->model_parts[im]);
			if (partbits[im])
				partmasko1 |= 1<<im;
		}
		if (partmasko1)
			bits1 |= U_MODELPARTS;
	}
	else
	{
		// the custom player model: the weapon part (model_parts[3]) is sent as a single byte;
		// transmit parts 0..2 invisible_objects/skinnum deltas so MP gore replicates cleanly.
		if ( to->model_parts[3].modelindex == 255 ||
			(from->model_parts[3].modelindex == 255 && to->model_parts[3].modelindex != from->model_parts[3].modelindex))
			bits1 |= U_MODEL3;
		for (im=0 ; im<3 ; im++)
		{
			partbits[im] = MSG_ModelPartChanges (&from->model_parts[im], &to->model_parts[im]) & ~1;
			if (partbits[im])
				partmasko1 |= 1<<im;
		}
		if (partmasko1)
			bits1 |= U_MODELPARTS;
	}

	if ( to->sound != from->sound )
	{
		if (to->sound > 255)
			bits1 |= U_SOUND16;
		else
			bits1 |= U_SOUND;
	}

	if (newentity || (to->renderfx & RF_BEAM))
		bits1 |= U_OLDORIGIN;

	//
	// write the message
	//
	lightbitsj = 0;
	if (kpx_msg_write_protocol == PROTOCOL_KPX)
	{
		int cnt = to->model_lighting.num_dir_lights;
		int fcnt = from->model_lighting.num_dir_lights;
		if (cnt < 0)
			cnt = 0;
		else if (cnt > MAX_MODEL_DIR_LIGHTS)
			cnt = MAX_MODEL_DIR_LIGHTS;
		if (fcnt < 0)
			fcnt = 0;
		else if (fcnt > MAX_MODEL_DIR_LIGHTS)
			fcnt = MAX_MODEL_DIR_LIGHTS;
		if (cnt != fcnt)
			bits1 |= U_MODELLIGHTING;
		else
		{
			int n;
			for (n = 0; n < cnt; n++)
			{
				if (to->model_lighting.light_indexes[n] != from->model_lighting.light_indexes[n])
				{
					bits1 |= U_MODELLIGHTING;
					break;
				}
			}
		}
	}
	else
	{
		lightbitsj = MSG_ModelLightingBits (&to->model_lighting);
		if (lightbitsj != MSG_ModelLightingBits (&from->model_lighting))
			bits1 |= U_MODELLIGHTING;
	}

	if (to->scale != from->scale)
		bits1 |= U_SCALE;

	//
	// write the message
	//
	if (!bits1 && !force)
		return;
	{
		if (bits1 & 0xff000000)
			bits1 |= U_MOREBITS3 | U_MOREBITS2 | U_MOREBITS1;
	else if (bits1 & 0x00ff0000)
			bits1 |= U_MOREBITS2 | U_MOREBITS1;
	else if (bits1 & 0x0000ff00)
			bits1 |= U_MOREBITS1;

	MSG_WriteByte (msg,	bits1&255 );

	if (bits1 & 0xff000000)
	{
		MSG_WriteByte (msg,	(bits1>>8)&255 );
		MSG_WriteByte (msg,	(bits1>>16)&255 );
		MSG_WriteByte (msg,	(bits1>>24)&255 );
	}
	else if (bits1 & 0x00ff0000)
	{
		MSG_WriteByte (msg,	(bits1>>8)&255 );
		MSG_WriteByte (msg,	(bits1>>16)&255 );
	}
	else if (bits1 & 0x0000ff00)
	{
		MSG_WriteByte (msg,	(bits1>>8)&255 );
	}

	//----------

	if (bits1 & U_NUMBER16)
		MSG_WriteShort (msg, to->number);
	else
		MSG_WriteByte (msg,	to->number);

	if (bits1 & U_MODEL)
	{
		if (kpx_msg_write_protocol == PROTOCOL_KPX)
			MSG_WriteShort (msg, to->modelindex);
		else
			MSG_WriteByte (msg,	to->modelindex);
	}
	if (bits1 & U_NUMPARTS)
		MSG_WriteByte (msg,	to->num_parts);
	if (bits1 & U_MODELPARTS)
		{
			qboolean custom_player_parts = (to->modelindex == 255 && version >= 0x72);
			int max_part = custom_player_parts ? 3 : MAX_MODEL_PARTS;
			// one mask byte of the parts that changed, then per part a mask of what changed
			MSG_WriteByte (msg, partmasko1);
	
			for (im=0 ; im<max_part ; im++)
			{
				if (!(partmasko1 & (1<<im))) continue;
				b = partbits[im];
					MSG_WriteByte (msg, b);
	
					if (b & 1)
					{
						if (kpx_msg_write_protocol == PROTOCOL_KPX)
							MSG_WriteShort (msg, to->model_parts[im].modelindex);
						else
							MSG_WriteByte (msg, to->model_parts[im].modelindex);
					}
					if (b & 2)
						MSG_WriteByte (msg, to->model_parts[im].invisible_objects);
					if (b & 4)
					{
						skinmask5o = 0;
						for (j=0 ; j<MAX_MODELPART_OBJECTS ; j++)
						{
							if (to->model_parts[im].skinnum[j] != from->model_parts[im].skinnum[j])
								skinmask5o |= 1<<j;
						}
						MSG_WriteByte (msg, skinmask5o);
						for (j=0 ; MAX_MODELPART_OBJECTS>j ; j++)
						{
							if ((skinmask5o & (1<<j)))
								MSG_WriteByte (msg, to->model_parts[im].skinnum[j]);
						}
					}
			}
		}
	
		if (bits1 & U_MODEL3)
		{
			if (kpx_msg_write_protocol == PROTOCOL_KPX)
				MSG_WriteShort (msg, to->model_parts[3].modelindex);
			else
				MSG_WriteByte (msg,	to->model_parts[3].modelindex);
		}
	if (bits1 & U_FRAME8)
		MSG_WriteByte (msg, to->frame);
	if (bits1 & U_FRAME16)
		MSG_WriteShort (msg, to->frame);

	if ((bits1 & U_SKIN8) && (bits1 & U_SKIN16))		//used for laser colors
		MSG_WriteLong (msg, to->skinnum);
	else if (bits1 & U_SKIN8)
		MSG_WriteByte (msg, to->skinnum);
	else if (U_SKIN16 & bits1)
		MSG_WriteShort (msg, to->skinnum);


	if ( (bits1 & (U_EFFECTS8|U_EFFECTS16)) == (U_EFFECTS8|U_EFFECTS16) )
		MSG_WriteLong (msg, to->effects);
	else if (bits1 & U_EFFECTS8)
		MSG_WriteByte (msg, to->effects);
	else if (bits1 & U_EFFECTS16)
		MSG_WriteShort (msg, to->effects);

	if ( (bits1 & (U_RENDERFX8|U_RENDERFX16)) == (U_RENDERFX8|U_RENDERFX16) )
		MSG_WriteLong (msg, to->renderfx);
	else if (bits1 & U_RENDERFX8)
		MSG_WriteByte (msg, to->renderfx);
	else if (bits1 & U_RENDERFX16)
		MSG_WriteShort (msg, to->renderfx);

	if ( (U_RENDERFX8|U_RENDERFX16) == (bits1 & (U_RENDERFX8|U_RENDERFX16)) )
			MSG_WriteLong (msg, to->renderfx2);
		else if (bits1 & U_RENDERFX8)
			MSG_WriteByte (msg, to->renderfx2);
		else if (bits1 & U_RENDERFX16)
			MSG_WriteShort (msg, to->renderfx2);
	
		if (bits1 & U_ORIGIN_BYTE)
		{
			// the difference to the old origin in quarter units, biased by 128
			if (U_ORIGIN1 & bits1)
				MSG_WriteByte (msg, (int)((to->origin[0] - from->origin[0]) * 4.0 + 128.0f));
			if (bits1 & U_ORIGIN2)
				MSG_WriteByte (msg, (int)((to->origin[1] - from->origin[1]) * 4.0 + 128.0f));
			if (bits1 & U_ORIGIN3)
				MSG_WriteByte (msg, (int)((to->origin[2] - from->origin[2]) * 4.0 + 128.0));
		}
		else
		{
			if (bits1 & U_ORIGIN1)
		MSG_WriteCoord (msg, to->origin[0]);		
	if (bits1 & U_ORIGIN2)
		MSG_WriteCoord (msg, to->origin[1]);
	if (bits1 & U_ORIGIN3)
		MSG_WriteCoord (msg, to->origin[2]);
		}
	
		if (bits1 & U_ANGLE1)
		MSG_WriteAngle(msg, to->angles[0]);
	if (bits1 & U_ANGLE2)
		MSG_WriteAngle(msg, to->angles[1]);
	if (bits1 & U_ANGLE3)
		MSG_WriteAngle(msg, to->angles[2]);

	if (bits1 & U_OLDORIGIN)
	{
		MSG_WriteCoord (msg, to->old_origin[0]);
		MSG_WriteCoord (msg, to->old_origin[1]);
		MSG_WriteCoord (msg, to->old_origin[2]);
	}

	if (bits1 & U_SOUND)
		MSG_WriteByte (msg, to->sound);
	if (bits1 & U_SOUND16)
		MSG_WriteShort (msg, to->sound);

	if (bits1 & U_EVENT)
		MSG_WriteByte (msg, to->event);
	if (bits1 & U_SOLID)
		MSG_WriteShort (msg, to->solid);
	if (bits1 & U_SCALE)
	{
		if (kpx_msg_write_protocol == PROTOCOL_KPX)
		{
			MSG_WriteFloat (msg, to->scale);
		}
		else
		{
			int sb = (int)((to->scale + 1.0f) * 127.0f);
			if (sb < 0)
				sb = 0;
			else if (sb > 255)
				sb = 255;
			MSG_WriteByte (msg, sb);
		}
	}

	if (bits1 & U_MODELLIGHTING)
	{
		if (kpx_msg_write_protocol == PROTOCOL_KPX)
		{
			int n;
			int cnt = to->model_lighting.num_dir_lights;
			if (cnt < 0)
				cnt = 0;
			else if (cnt > MAX_MODEL_DIR_LIGHTS)
				cnt = MAX_MODEL_DIR_LIGHTS;
			MSG_WriteByte (msg, cnt);
			for (n = 0; n < cnt; n++)
				MSG_WriteShort (msg, to->model_lighting.light_indexes[n]);
		}
		else
		{
			MSG_WriteLong (msg, lightbitsj);
		}
	}
	}
}


//============================================================

//
// reading functions
//

void MSG_BeginReading (sizebuf_t *msg)
{
	msg->readcount = 0;
}

// returns -1 if no more characters are available
int MSG_ReadChar (sizebuf_t *msg_read)
{
	int	c;
	
	if (msg_read->readcount+1 > msg_read->cursize)
		c = -1;
	else
		c = (signed char)msg_read->data[msg_read->readcount];
	msg_read->readcount++;
	
	return c;
}

int MSG_ReadByte (sizebuf_t *msg_read)
{
	int	c;
	
	if (msg_read->readcount+1 > msg_read->cursize)
		c = -1;
	else
		c = (unsigned char)msg_read->data[msg_read->readcount];
	msg_read->readcount++;
	
	return c;
}

int MSG_ReadShort (sizebuf_t *msg_read)
{
	int	c;
	
	if (msg_read->readcount+2 > msg_read->cursize)
		c = -1;
	else		
		c = (short)(msg_read->data[msg_read->readcount]
		+ (msg_read->data[msg_read->readcount+1]<<8));
	
	msg_read->readcount += 2;
	
	return c;
}

int MSG_ReadLong (sizebuf_t *msg_read)
{
	int	c;
	
	if (msg_read->readcount+4 > msg_read->cursize)
		c = -1;
	else
		c = (int)(msg_read->data[msg_read->readcount]
		+ (msg_read->data[msg_read->readcount+1]<<8)
		+ (msg_read->data[msg_read->readcount+2]<<16)
		+ ((unsigned)msg_read->data[msg_read->readcount+3]<<24));
	
	msg_read->readcount += 4;
	
	return c;
}

float MSG_ReadFloat (sizebuf_t *msg_read)
{
	union
	{
		byte	b[4];
		float	f;
		int	l;
	} dat;
	
	if (msg_read->readcount+4 > msg_read->cursize)
		dat.f = -1;
	else
	{
		dat.b[0] =	msg_read->data[msg_read->readcount];
		dat.b[1] =	msg_read->data[msg_read->readcount+1];
		dat.b[2] =	msg_read->data[msg_read->readcount+2];
		dat.b[3] =	msg_read->data[msg_read->readcount+3];
	}
	msg_read->readcount += 4;
	
	dat.l = LittleLong (dat.l);

	return dat.f;	
}

char *MSG_ReadString (sizebuf_t *msg_read)
{
	static char	string[2048];
	int		l,c;
	
	l = 0;
	do
	{
		c = MSG_ReadChar (msg_read);
		if (c == -1 || c == 0)
			break;
		string[l] = c;
		l++;
	} while (l < sizeof(string)-1);
	
	string[l] = 0;
	
	return string;
}

char *MSG_ReadStringLine (sizebuf_t *msg_read)
{
	static char	string[2048];
	int		l,c;
	
	l = 0;
	do
	{
		c = MSG_ReadChar (msg_read);
		if (c == -1 || c == 0 || c == '\n')
			break;
		string[l] = c;
		l++;
	} while (l < sizeof(string)-1);
	
	string[l] = 0;
	
	return string;
}

float MSG_ReadCoord (sizebuf_t *msg_read)
{
	if (kpx_msg_read_protocol == PROTOCOL_KPX)
		return MSG_ReadLong(msg_read) * (1.0f/8.0f);
	return MSG_ReadShort(msg_read) * (1.0/8);
}

void MSG_ReadPos (sizebuf_t *msg_read, vec3_t pos)
{
	if (kpx_msg_read_protocol == PROTOCOL_KPX)
	{
		pos[0] = MSG_ReadLong(msg_read) * (1.0f/8.0f);
		pos[1] = MSG_ReadLong(msg_read) * (1.0f/8.0f);
		pos[2] = MSG_ReadLong(msg_read) * (1.0f/8.0f);
	}
	else
	{
		pos[0] = MSG_ReadShort(msg_read) * (1.0/8);
		pos[1] = MSG_ReadShort(msg_read) * (1.0/8);
		pos[2] = MSG_ReadShort(msg_read) * (1.0/8);
	}
}

float MSG_ReadAngle (sizebuf_t *msg_read)
{
	return MSG_ReadChar(msg_read) * (360.0/256);
}

float MSG_ReadAngle16 (sizebuf_t *msg_read)
{
	return SHORT2ANGLE(MSG_ReadShort(msg_read));
}

void MSG_ReadDeltaUsercmd (sizebuf_t *msg_read, usercmd_t *from, usercmd_t *move)
{
	int bits;

	memcpy (move, from, sizeof(*move));

	bits = MSG_ReadByte (msg_read);
		
// read current angles
	if (bits & CM_ANGLE1)
		move->angles[0] = MSG_ReadShort (msg_read);
	if (bits & CM_ANGLE2)
		move->angles[1] = MSG_ReadShort (msg_read);
	if (bits & CM_ANGLE3)
		move->angles[2] = MSG_ReadShort (msg_read);
		
// read movement
	if (bits & CM_FORWARD)
		move->forwardmove = MSG_ReadShort (msg_read);
	if (bits & CM_SIDE)
		move->sidemove = MSG_ReadShort (msg_read);
	if (bits & CM_UP)
		move->upmove = MSG_ReadShort (msg_read);
	
// read buttons
	if (bits & CM_BUTTONS)
		move->buttons = MSG_ReadByte (msg_read);

	if (bits & CM_IMPULSE)
		move->impulse = MSG_ReadByte (msg_read);

// read time to run command
	move->msec = MSG_ReadByte (msg_read);

// read the light level
	move->lightlevel = MSG_ReadByte (msg_read);
}


void MSG_ReadData (sizebuf_t *msg_read, void *data, int len)
{
	int		i;

	for (i=0 ; i<len ; i++)
		((byte *)data)[i] = MSG_ReadByte (msg_read);
}


//===========================================================================

void SZ_Init (sizebuf_t *buf, byte *data, int length)
{
	memset (buf, 0, sizeof(*buf));
	buf->data = data;
	buf->maxsize = length;
}

void SZ_Clear (sizebuf_t *buf)
{
	buf->cursize = 0;
	buf->overflowed = false;
}

void *SZ_GetSpace (sizebuf_t *buf, int length)
{
	void	*data;
	
	if (buf->cursize + length > buf->maxsize)
	{
		if (!buf->allowoverflow)
			Com_Error (ERR_FATAL, "SZ_GetSpace: overflow without allowoverflow set\n(Cursize = %i, Requested = %i, Max = %i)", buf->cursize, length, buf->maxsize);
		
		if (length > buf->maxsize)
			Com_Error (ERR_FATAL, "SZ_GetSpace: %i is > full buffer size", length);
			
		Com_Printf ("SZ_GetSpace: overflow\n");
		SZ_Clear (buf); 
		buf->overflowed = true;
	}

	data = buf->data + buf->cursize;
	buf->cursize += length;
	
	return data;
}

void SZ_Write (sizebuf_t *buf, void *data, int length)
{
	if (length == 0)		// memcpy needs valid pointers even for no bytes; callers may pass no data
		return;
	memcpy (SZ_GetSpace(buf,length),data,length);		
}

void SZ_Print (sizebuf_t *buf, char *data)
{
	int		len;
	
	len = strlen(data)+1;

	if (buf->cursize)
	{
		if (buf->data[buf->cursize-1])
			memcpy ((byte *)SZ_GetSpace(buf, len),data,len); // no trailing 0
		else
			memcpy ((byte *)SZ_GetSpace(buf, len-1)-1,data,len); // write over trailing 0
	}
	else
		memcpy ((byte *)SZ_GetSpace(buf, len),data,len);
}


//============================================================================


/*
================
COM_CheckParm

Returns the position (1 to argc-1) in the program's argument list
where the given parameter apears, or 0 if not present
================
*/
int COM_CheckParm (char *parm)
{
	int		i;
	
	for (i=1 ; i<com_argc ; i++)
	{
		if (!strcmp (parm,com_argv[i]))
			return i;
	}
		
	return 0;
}

int COM_Argc (void)
{
	return com_argc;
}

char *COM_Argv (int arg)
{
	if (arg < 0 || arg >= com_argc || !com_argv[arg])
		return "";
	return com_argv[arg];
}

void COM_ClearArgv (int arg)
{
	if (arg < 0 || arg >= com_argc || !com_argv[arg])
		return;
	com_argv[arg] = "";
}


/*
================
COM_InitArgv
================
*/
void COM_InitArgv (int argc, char **argv)
{
	int		i;

	if (argc > MAX_NUM_ARGVS)
		Com_Error (ERR_FATAL, "argc > MAX_NUM_ARGVS");
	com_argc = argc;
	for (i=0 ; i<argc ; i++)
	{
		if (!argv[i])
			com_argv[i] = "";
		else if (strlen(argv[i]) >= MAX_STRING_CHARS)
			// allow deep Steam/Flatpak/kp_writedir/kp_packdirs CLI tokens up to MAX_STRING_CHARS (1024)
			Sys_Error ("command line argument %i is too long (%i characters, the limit is %i): %.40s... Shorten it (a long folder name for basedir or cddir, a long path in +exec).",
				i, (int)strlen (argv[i]), MAX_STRING_CHARS - 1, argv[i]);
		else
			com_argv[i] = argv[i];
	}
}

/*
================
COM_AddParm

Adds the given string at the end of the current argument list
================
*/
void COM_AddParm (char *parm)
{
	if (com_argc == MAX_NUM_ARGVS)
		Com_Error (ERR_FATAL, "COM_AddParm: MAX_NUM)ARGS");
	com_argv[com_argc++] = parm;
}




/// just for debugging
int	memsearch (byte *start, int count, int search)
{
	int		i;
	
	for (i=0 ; i<count ; i++)
		if (start[i] == search)
			return i;
	return -1;
}


char *CopyString (char *in)
{
	char	*out;
	
	out = Z_Malloc (strlen(in)+1);
	strcpy (out, in);
	return out;
}



void Info_Print (char *s)
{
	char	key[512];
	char	value[512];
	char	*o;
	int		l;

	if (*s == '\\')
		s++;
	while (*s)
	{
		o = key;
		while (*s && *s != '\\')
			*o++ = *s++;

		l = o - key;
		if (l < 20)
		{
			memset (o, ' ', 20-l);
			key[20] = 0;
		}
		else
			*o = 0;
		Com_Printf ("%s", key);

		if (!*s)
		{
			Com_Printf ("MISSING VALUE\n");
			return;
		}

		o = value;
		s++;
		while (*s && *s != '\\')
			*o++ = *s++;
		*o = 0;

		if (*s)
			s++;
		Com_Printf ("%s\n", value);
	}
}


/*
==============================================================================

						ZONE MEMORY ALLOCATION

just cleared malloc with counters now...

==============================================================================
*/

#define	Z_MAGIC		0x1d1d

/* spare bytes after each block: the original game DLL's spawn command writes a
   few bytes past the block it allocates (e.g. 'spawn cast_punk' copies 10 bytes
   into 5); the slack keeps that inside our allocation */
#define	Z_SLACK		32


typedef struct zhead_s
{
	struct zhead_s	*prev, *next;
	short	magic;
	short	tag;			// for group free
	int		size;
} zhead_t;

zhead_t		z_chain;
int		z_count, z_bytes;

/*
========================
Z_Free
========================
*/
void Z_Free (void *ptr)
{
	zhead_t	*z;

	z = ((zhead_t *)ptr) - 1;

	if (z->magic != Z_MAGIC)
		Com_Error (ERR_FATAL, "Z_Free: bad magic");

	z->prev->next = z->next;
	z->next->prev = z->prev;

	z_count--;
	z_bytes -= z->size;
	free (z);
}


/*
========================
Z_Stats_f
========================
*/
void Z_Stats_f (void)
{
	Com_Printf ("%i bytes in %i blocks\n", z_bytes, z_count);
}

/*
========================
Z_FreeTags
========================
*/
void Z_FreeTags (int tag)
{
	zhead_t	*z, *next;

	for (z=z_chain.next ; z != &z_chain ; z=next)
	{
		next = z->next;
		if (z->tag == tag)
			Z_Free ((void *)(z+1));
	}
}

/*
========================
Z_TagMalloc
========================
*/
void *Z_TagMalloc (int size, int tag)
{
	zhead_t	*z;
	
	size = size + sizeof(zhead_t) + Z_SLACK;
	z = malloc(size);
	if (!z)
		Com_Error (ERR_FATAL, "Z_Malloc: failed on allocation of %i bytes",size);
	memset (z, 0, size);
	z_count++;
	z_bytes += size;
	z->magic = Z_MAGIC;
	z->tag = tag;
	z->size = size;

	z->next = z_chain.next;
	z->prev = &z_chain;
	z_chain.next->prev = z;
	z_chain.next = z;

	return (void *)(z+1);
}

/*
========================
Z_Malloc
========================
*/
void *Z_Malloc (int size)
{
	return Z_TagMalloc (size, 0);
}

/* Quake II 3.19 has a 1024-byte chktbl[] here for COM_BlockSequenceCRCByte; Kingpin's COM_BlockSequenceCRCByte below uses
   bytedirs instead, so it is gone. */

//============================================================================


/*
====================
COM_BlockSequenceCRCByte

For proxy protecting

// THIS IS MASSIVELY BROKEN!  CHALLENGE MAY BE NEGATIVE
// DON'T USE THIS FUNCTION!!!!!

====================
*/
byte	COM_BlockSequenceCRCByte (byte *base, int length, int sequence, int challenge)
{
	int		checksum;
	byte	buf[68];
	byte	*p;
	float temp;
	unsigned	dir;

	dir = sequence;
	temp = bytedirs[(dir/3) % NUMVERTEXNORMALS][dir % 3];
	temp = LittleFloat(temp);
	p = ((byte *)&temp);

	if (length > 60)
		length = 60;
	memcpy (buf, base, length);

	buf[length] = (sequence & 0xff) ^ p[0];
	buf[length+1] = p[1];
	buf[length+2] = ((sequence>>8) & 0xff) ^ p[2];
	buf[length+3] = p[3];

	dir = (unsigned)sequence + (unsigned)challenge;
	temp = bytedirs[(dir/3) % NUMVERTEXNORMALS][dir % 3];
	temp = LittleFloat(temp);
	p = ((byte *)&temp);

	buf[length+4] = (sequence & 0xff) ^ p[3];
	buf[length+5] = (challenge & 0xff) ^ p[2];
	buf[length+6] = ((sequence>>8) & 0xff) ^ p[1];
	buf[length+7] = ((challenge >> 7) & 0xff) ^ p[0];

	length += 8;

	checksum = LittleLong(Com_BlockChecksum (buf, length));

	checksum &= 0xff;

	return checksum;
}

//========================================================

float	frand(void)
{
	return Q_rand() * (1.0 / Q_RAND_MAX);
}

float	crand(void)
{
	return Q_rand() * (2.0 / Q_RAND_MAX) - 1;
}

/*
=============
Com_Error_f

Just throw a fatal error to
test error shutdown procedures
=============
*/
void Com_Error_f (void)
{
	Com_Error (ERR_FATAL, "%s", Cmd_Argv(1));
}

static void KP_Features_f (void)
{
	int		i, count = KP_FeatureCount ();

	for (i = 0; i < count; i++)
	{
		const kp_feature_t	*f = KP_FeatureGet (i);
		cvar_t				*v = Cvar_FindVar ((char *)f->cvar);
		const char			*val = v ? v->string : "(unset)";

		if (KP_FeatureIsNumeric (f))
			Com_Printf ("  %-22s %-8s [NUM] (%s)\n", f->cvar, val, KP_ApplyLabel (f->apply));
		else
		{
			int	is_on = v && !Q_stricmp (val, f->val_on);
			Com_Printf ("  %-22s %-8s [%s] (%s)\n", f->cvar, val, is_on ? "ON" : "OFF", KP_ApplyLabel (f->apply));
		}
	}
}

static void KP_Preset_f (void)
{
	const char	*arg;
	kp_preset_t	preset;
	kp_profile_t	prof;
	int			i, count;

	if (Cmd_Argc () != 2)
	{
		Com_Printf ("Usage: kp_preset <vanilla|patched|kpx>\n");
		return;
	}
	arg = Cmd_Argv (1);
	if (!Q_stricmp ((char *)arg, "vanilla"))
		preset = KP_PRESET_VANILLA;
	else if (!Q_stricmp ((char *)arg, "patched") || !Q_stricmp ((char *)arg, "modern"))
		preset = KP_PRESET_MODERN_ONLINE;
	else if (!Q_stricmp ((char *)arg, "kpx") || !Q_stricmp ((char *)arg, "fullkpx")
		|| !Q_stricmp ((char *)arg, "extfull") || !Q_stricmp ((char *)arg, "extworld"))
		preset = KP_PRESET_EXT_FULL;
	else
	{
		Com_Printf ("Unknown preset \"%s\" (expected vanilla|patched|kpx)\n", arg);
		return;
	}

	KP_ProfileInitPreset (&prof, preset, KP_TARGET_CLIENT);
	count = KP_FeatureCount ();
	{
		const char *cur_game = (fs_gamedirvar && fs_gamedirvar->string) ? fs_gamedirvar->string : "";
		qboolean is_mmod = (!Q_stricmp ((char *)cur_game, "mmod")) ? true : false;
		qboolean is_ded = (dedicated && dedicated->value != 0.0f) ? true : false;

		for (i = 0; i < count; i++)
		{
			const kp_feature_t	*f = KP_FeatureGet (i);
			cvar_t				*v;
			char				valbuf[64];

			if (!f || f->apply == KP_APPLY_STARTUP)
				continue;
			v = Cvar_FindVar ((char *)f->cvar);
			if (f->scope == KP_SCOPE_KPDED2 && !is_ded && !v)
				continue;
			if (f->scope == KP_SCOPE_MMOD && !is_mmod && !v)
				continue;
			if (v && (v->flags & CVAR_NOSET))
				continue;

			KP_ProfileGetValue (&prof, i, valbuf, sizeof(valbuf));
			if (!v)
				v = Cvar_Get ((char *)f->cvar, valbuf, CVAR_ARCHIVE);
			else
				v->flags |= CVAR_ARCHIVE;
			Cvar_Set ((char *)f->cvar, valbuf);
		}
	}
	Com_Printf ("Applied live preset \"%s\" (startup-latched limits require restart or launcher).\n", KP_PresetName (preset));
}


/*
=================
KP_HealBloatedStockConfig

Previous KPX builds wrote 250+ cl_ragdoll_* cvars into stock config.cfg,
pushing it near/past vanilla Kingpin's 16 KB cmd_text_buf limit.
When legacy KPX bloat is detected in config.cfg, seed kpx_config.cfg if
absent and strip only "set cl_ragdoll_*" lines back out of config.cfg.
Clean stock configs are left completely untouched.
=================
*/
static qboolean Com_AtomicReplaceFile (const char *tmp_path, const char *dst_path)
{
#ifdef _WIN32
	int attempt;
	for (attempt = 0; attempt < 5; attempt++)
	{
		if (MoveFileExA (tmp_path, dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			return true;
		{
			DWORD err = GetLastError ();
			if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION)
				break;
		}
		Sleep (20);
	}
	return false;
#else
	return (rename (tmp_path, dst_path) == 0) ? true : false;
#endif
}

static qboolean Com_RestoreFileFromBak (const char *dst_path, const char *bak_path, long min_bytes)
{
	char	tmp_path[MAX_OSPATH + 96];
	FILE	*src, *dst;
	long	dst_sz = -1, bak_sz = -1;
	char	buf[4096];
	size_t	nr;
	int		copy_ok = 1;

	if (!dst_path || !dst_path[0] || !bak_path || !bak_path[0])
		return false;

	src = fopen (dst_path, "rb");
	if (src)
	{
		if (fseek (src, 0, SEEK_END) == 0)
			dst_sz = ftell (src);
		fclose (src);
	}
	if (dst_sz > min_bytes)
		return false;

	src = fopen (bak_path, "rb");
	if (!src)
		return false;
	if (fseek (src, 0, SEEK_END) == 0)
		bak_sz = ftell (src);
	if (bak_sz <= min_bytes || fseek (src, 0, SEEK_SET) != 0)
	{
		fclose (src);
		return false;
	}

	Com_sprintf (tmp_path, sizeof(tmp_path), "%s.restore.tmp", dst_path);
	Com_CreatePath (tmp_path);
	dst = fopen (tmp_path, "wb");
	if (!dst)
	{
		fclose (src);
		return false;
	}
	while ((nr = fread (buf, 1, sizeof(buf), src)) > 0)
	{
		if (fwrite (buf, 1, nr, dst) != nr)
		{
			copy_ok = 0;
			break;
		}
	}
	if (ferror (src) || fflush (dst) != 0 || ferror (dst))
		copy_ok = 0;
	if (fclose (dst) != 0)
		copy_ok = 0;
	fclose (src);

	if (!copy_ok || !Com_AtomicReplaceFile (tmp_path, dst_path))
	{
		remove (tmp_path);
		return false;
	}
	return true;
}

static void KP_HealBloatedStockConfig (const char *gamedir)
{
	char	cfg_path[MAX_OSPATH + 32], kpx_path[MAX_OSPATH + 32], tmp_path[MAX_OSPATH + 32];
	FILE	*f, *out;
	long	orig_sz = -1, kpx_sz = -1, new_sz = -1;
	char	*buf;
	const char *p;

	if (!gamedir || !gamedir[0])
		return;

	Com_sprintf (cfg_path, sizeof(cfg_path), "%s/config.cfg", gamedir);
	f = fopen (cfg_path, "rb");
	if (!f)
		return;
	if (fseek (f, 0, SEEK_END) == 0)
		orig_sz = ftell (f);
	if (orig_sz <= 10240 || orig_sz > 262144 || fseek (f, 0, SEEK_SET) != 0)
	{
		fclose (f);
		return;
	}

	buf = (char *)malloc ((size_t)orig_sz + 1);
	if (!buf)
	{
		fclose (f);
		return;
	}
	if ((long)fread (buf, 1, (size_t)orig_sz, f) != orig_sz)
	{
		free (buf);
		fclose (f);
		return;
	}
	fclose (f);
	buf[orig_sz] = 0;

	if (!strstr (buf, "set cl_ragdoll_impulse_"))
	{
		free (buf);
		return;
	}

	Com_sprintf (kpx_path, sizeof(kpx_path), "%s/kpx_config.cfg", gamedir);
	f = fopen (kpx_path, "rb");
	if (f)
	{
		if (fseek (f, 0, SEEK_END) == 0)
			kpx_sz = ftell (f);
		fclose (f);
	}
	if (kpx_sz <= 64)
	{
		out = fopen (kpx_path, "wb");
		if (out)
		{
			if ((long)fwrite (buf, 1, (size_t)orig_sz, out) != orig_sz || fclose (out) != 0)
				remove (kpx_path);
		}
	}

	Com_sprintf (tmp_path, sizeof(tmp_path), "%s/config.cfg.heal.tmp", gamedir);
	out = fopen (tmp_path, "wb");
	if (!out)
	{
		free (buf);
		return;
	}

	p = buf;
	while (*p)
	{
		const char *line_start = p;
		const char *trim = p;
		const char *nl = strchr (p, '\n');
		size_t line_len = nl ? (size_t)(nl - p + 1) : strlen (p);

		while (trim < p + line_len && (*trim == ' ' || *trim == '\t'))
			trim++;

		if ((size_t)(p + line_len - trim) < 15 || Q_strncasecmp ((char *)trim, "set cl_ragdoll_", 15) != 0)
		{
			if (fwrite (line_start, 1, line_len, out) != line_len)
			{
				fclose (out);
				remove (tmp_path);
				free (buf);
				return;
			}
		}
		p += line_len;
	}

	if (fclose (out) != 0)
	{
		remove (tmp_path);
		free (buf);
		return;
	}
	free (buf);

	f = fopen (tmp_path, "rb");
	if (f)
	{
		if (fseek (f, 0, SEEK_END) == 0)
			new_sz = ftell (f);
		fclose (f);
	}
	if (new_sz <= 64 || new_sz >= orig_sz)
	{
		remove (tmp_path);
		return;
	}

	if (Com_AtomicReplaceFile (tmp_path, cfg_path))
		Com_Printf ("KPX: cleaned legacy cl_ragdoll_* entries from config.cfg (preserved in kpx_config.cfg).\n");
	else
		remove (tmp_path);
}

#ifdef _WIN32
/*
=================
KP_ImportVirtualStoreConfig

Retail Kingpin 1.21 (unmanifested) writes main/config.cfg under Windows UAC
VirtualStore when installed in Program Files (x86). KPX embeds an asInvoker
manifest (bypassing VirtualStore), so on first run before kpx_config.cfg exists,
check whether a newer/valid VirtualStore config.cfg exists and import it.
Returns 1 if kpx_config.cfg was seeded, 2 if loaded directly into *out_inline
(read-only gamedir), or 0 if not needed.
=================
*/
static int KP_ImportVirtualStoreConfig (const char *read_gamedir, const char *write_gamedir, char **out_inline)
{
	char	stock_rel[MAX_OSPATH + 32], stock_full[MAX_OSPATH + 64], local_app[MAX_OSPATH], vs_path[MAX_OSPATH * 2], kpx_path[MAX_OSPATH + 32];
	WIN32_FILE_ATTRIBUTE_DATA vs_attr, real_attr;
	int		has_real = 0;
	FILE	*src, *dst;
	char	*buf;
	size_t	sz, nr;

	if (out_inline)
		*out_inline = NULL;
	if (!read_gamedir || !read_gamedir[0])
		return 0;

	Com_sprintf (stock_rel, sizeof(stock_rel), "%s/config.cfg", read_gamedir);
	if (!GetFullPathNameA (stock_rel, sizeof(stock_full), stock_full, NULL))
		return 0;
	if (!stock_full[0] || stock_full[1] != ':' || (stock_full[2] != '\\' && stock_full[2] != '/'))
		return 0;
	if (!GetEnvironmentVariableA ("LOCALAPPDATA", local_app, sizeof(local_app)) || !local_app[0])
		return 0;

	Com_sprintf (vs_path, sizeof(vs_path), "%s\\VirtualStore\\%s", local_app, stock_full + 3);
	if (!GetFileAttributesExA (vs_path, GetFileExInfoStandard, &vs_attr))
		return 0;
	if ((vs_attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
		vs_attr.nFileSizeHigh != 0 || vs_attr.nFileSizeLow <= 64 || vs_attr.nFileSizeLow > 262144)
		return 0;

	if (GetFileAttributesExA (stock_full, GetFileExInfoStandard, &real_attr) &&
		!(real_attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
		real_attr.nFileSizeHigh == 0 && real_attr.nFileSizeLow > 64)
	{
		has_real = 1;
	}
	if (has_real && CompareFileTime (&vs_attr.ftLastWriteTime, &real_attr.ftLastWriteTime) <= 0)
		return 0;

	src = fopen (vs_path, "rb");
	if (!src)
		return 0;
	sz = (size_t)vs_attr.nFileSizeLow;
	buf = (char *)malloc (sz + 2);
	if (!buf)
	{
		fclose (src);
		return 0;
	}
	nr = fread (buf, 1, sz, src);
	fclose (src);
	if (nr <= 64)
	{
		free (buf);
		return 0;
	}
	buf[nr] = '\n';
	buf[nr + 1] = 0;

	if (write_gamedir && write_gamedir[0])
	{
		Com_sprintf (kpx_path, sizeof(kpx_path), "%s/kpx_config.cfg", write_gamedir);
		Com_CreatePath (kpx_path);
		dst = fopen (kpx_path, "wb");
		if (dst)
		{
			int ok = (fwrite (buf, 1, nr, dst) == nr && fclose (dst) == 0);
			if (ok)
			{
				free (buf);
				Com_Printf ("KPX: imported VirtualStore config.cfg into kpx_config.cfg.\n");
				return 1;
			}
			remove (kpx_path);
		}
	}

	if (out_inline)
	{
		*out_inline = buf;
		Com_Printf ("KPX: loaded VirtualStore config.cfg.\n");
		return 2;
	}
	free (buf);
	return 0;
}
#endif

static char *Com_ReadConfigFile (const char *path, long *out_sz)
{
	FILE	*f;
	long	sz = -1;
	char	*buf;
	size_t	nr;

	if (out_sz)
		*out_sz = -1;
	if (!path || !path[0])
		return NULL;
	f = fopen (path, "rb");
	if (!f)
		return NULL;
	if (fseek (f, 0, SEEK_END) == 0)
		sz = ftell (f);
	if (sz <= 64 || sz > 262144 || fseek (f, 0, SEEK_SET) != 0)
	{
		fclose (f);
		return NULL;
	}
	buf = (char *)malloc ((size_t)sz + 2);
	if (!buf)
	{
		fclose (f);
		return NULL;
	}
	nr = fread (buf, 1, (size_t)sz, f);
	fclose (f);
	if ((long)nr <= 64)
	{
		free (buf);
		return NULL;
	}
	buf[nr] = '\n';
	buf[nr + 1] = 0;
	if (out_sz)
		*out_sz = (long)nr;
	return buf;
}

static int Com_CountBindLines (const char *buf)
{
	const char	*p = buf;
	int			count = 0;

	if (!buf)
		return 0;
	while (*p)
	{
		const char *nl = strchr (p, '\n');
		size_t line_len = nl ? (size_t)(nl - p + 1) : strlen (p);
		const char *t = p;
		while (t < p + line_len && (*t == ' ' || *t == '\t'))
			t++;
		if ((size_t)(p + line_len - t) >= 5 && Q_strncasecmp ((char *)t, "bind ", 5) == 0)
			count++;
		p += line_len;
	}
	return count;
}

static char *Com_FilterImportedConfig (const char *buf, qboolean strip_autoexec, qboolean strip_unbindall)
{
	size_t		cap;
	char		*out;
	size_t		olen = 0;
	const char	*p = buf;

	if (!buf)
		return NULL;
	cap = strlen (buf) + 2;
	out = (char *)malloc (cap);
	if (!out)
		return NULL;

	while (*p)
	{
		const char *nl = strchr (p, '\n');
		size_t line_len = nl ? (size_t)(nl - p + 1) : strlen (p);
		const char *t = p;
		const char *e = p + line_len;
		qboolean skip = false;

		while (t < e && (*t == ' ' || *t == '\t'))
			t++;
		while (e > t && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t' || e[-1] == ';'))
			e--;

		if (strip_unbindall && (size_t)(e - t) == 9 && Q_strncasecmp ((char *)t, "unbindall", 9) == 0)
			skip = true;
		else if (strip_autoexec && (size_t)(e - t) >= 16 && Q_strncasecmp ((char *)t, "exec", 4) == 0
			&& (t[4] == ' ' || t[4] == '\t'))
		{
			const char *arg = t + 4;
			const char *aend = e;
			while (arg < aend && (*arg == ' ' || *arg == '\t'))
				arg++;
			if (arg < aend && *arg == '"' && aend > arg + 1 && aend[-1] == '"')
			{
				arg++;
				aend--;
			}
			if ((size_t)(aend - arg) == 12 && Q_strncasecmp ((char *)arg, "autoexec.cfg", 12) == 0)
				skip = true;
		}

		if (!skip)
		{
			memcpy (out + olen, p, line_len);
			olen += line_len;
		}
		p += line_len;
	}
	if (olen == 0 || out[olen - 1] != '\n')
		out[olen++] = '\n';
	out[olen] = 0;
	return out;
}

/*
=================
Qcommon_Init
=================
*/
void Qcommon_Init (int argc, char **argv)
{
	char	*s;

	if (setjmp (abortframe) )
		Sys_Error ("Error during initialization");

	z_chain.next = z_chain.prev = &z_chain;

	KPLog_Init ();		// the log ring and clock, before anything prints

	// prepare enough of the subsystems to handle
	// cvar and command buffer management
	COM_InitArgv (argc, argv);

	Swap_Init ();
	Cbuf_Init ();

	Cmd_Init ();
	Cvar_Init ();

	Key_Init ();

	// we need to add the early commands twice, because
	// a basedir or cddir needs to be set before execing
	// config files, but we want other parms to override
	// the settings of the config files
	Cbuf_AddEarlyCommands (false);
	Cbuf_Execute ();

	FS_InitFilesystem ();

	KP_HealBloatedStockConfig (FS_Gamedir ());
	if (Cvar_VariableString ("gamedir")[0] == 0 && KPX_HealPollutedMainKpxConfig (FS_Gamedir ()))
		Com_Printf ("KPX: restored regular Kingpin weapon binds in kpx_config.cfg (cleaned leaked Crash mod binds).\n");

	{
		char		kpx_cfg_path[MAX_OSPATH + 32], kpx_bak_path[MAX_OSPATH + 32], try_path[MAX_OSPATH + 32];
		const char	*gd = FS_Gamedir ();
		const char	*rgd = FS_ReadGamedir ();
		const char	*wbd = FS_WriteBasedir ();
		const char	*bd = FS_Basedir ();
		const char	*game_str = (fs_gamedirvar && fs_gamedirvar->string) ? fs_gamedirvar->string : "";
		qboolean	is_mod = (game_str[0] && Q_stricmp ((char *)game_str, BASEDIRNAME) != 0) ? true : false;
		long		kpx_cfg_sz = -1;
		FILE		*chk;
		char		*base_cfg_buf = NULL;
		char		*mod_cfg_buf = NULL;
		char		*vs_inline_cfg = NULL;
		qboolean	loaded_existing_kpx_cfg = false;
		qboolean	base_from_stock = false;
		qboolean	used_exec_fallback = false;

		Com_sprintf (kpx_cfg_path, sizeof(kpx_cfg_path), "%s/kpx_config.cfg", gd);
		Com_sprintf (kpx_bak_path, sizeof(kpx_bak_path), "%s/kpx_config.cfg.bak", gd);
		if (Com_RestoreFileFromBak (kpx_cfg_path, kpx_bak_path, 64))
			Com_Printf ("Restored empty/missing kpx_config.cfg from kpx_config.cfg.bak.\n");
		chk = fopen (kpx_cfg_path, "rb");
		if (chk)
		{
			if (fseek (chk, 0, SEEK_END) == 0)
				kpx_cfg_sz = ftell (chk);
			fclose (chk);
		}

		if (kpx_cfg_sz > 64)
		{
			loaded_existing_kpx_cfg = true;
			base_cfg_buf = Com_ReadConfigFile (kpx_cfg_path, NULL);
		}
		else if (!is_mod)
		{
#ifdef _WIN32
			int vs_res = KP_ImportVirtualStoreConfig (rgd, gd, &vs_inline_cfg);
			if (vs_res == 1)
			{
				base_cfg_buf = Com_ReadConfigFile (kpx_cfg_path, NULL);
				base_from_stock = true;
			}
			else if (vs_inline_cfg)
			{
				base_cfg_buf = vs_inline_cfg;
				vs_inline_cfg = NULL;
				base_from_stock = true;
			}
#endif
			if (!base_cfg_buf && rgd && rgd[0])
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg", rgd);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (!base_cfg_buf)
				{
					Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg.bak", rgd);
					base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				}
				if (base_cfg_buf)
					base_from_stock = true;
			}
			if (!base_cfg_buf && gd && gd[0] && (!rgd || Q_stricmp ((char *)gd, (char *)rgd) != 0))
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg", gd);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (!base_cfg_buf)
				{
					Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg.bak", gd);
					base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				}
				if (base_cfg_buf)
					base_from_stock = true;
			}
			if (!base_cfg_buf && bd && bd[0])
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/%s/config.cfg", bd, BASEDIRNAME);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (base_cfg_buf)
					base_from_stock = true;
			}
			if (!base_cfg_buf)
				used_exec_fallback = true;
		}
		else
		{
			/* Mod first-run (+set game <mod> without <mod>/kpx_config.cfg):
			 * 1. Inherit the player's main/kpx_config.cfg first (falling back to main/config.cfg).
			 * 2. Layer <mod>/config.cfg on top only if present, without wiping binds if partial
			 *    and without resetting missing cvars to 1999 default.cfg. */
			if (wbd && wbd[0])
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/%s/kpx_config.cfg", wbd, BASEDIRNAME);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (!base_cfg_buf)
				{
					Com_sprintf (try_path, sizeof(try_path), "%s/%s/kpx_config.cfg.bak", wbd, BASEDIRNAME);
					base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				}
				if (base_cfg_buf)
					loaded_existing_kpx_cfg = true;
			}
			if (!base_cfg_buf && bd && bd[0] && (!wbd || Q_stricmp ((char *)wbd, (char *)bd) != 0))
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/%s/kpx_config.cfg", bd, BASEDIRNAME);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (!base_cfg_buf)
				{
					Com_sprintf (try_path, sizeof(try_path), "%s/%s/kpx_config.cfg.bak", bd, BASEDIRNAME);
					base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				}
				if (base_cfg_buf)
					loaded_existing_kpx_cfg = true;
			}
			if (!base_cfg_buf && bd && bd[0])
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/%s/config.cfg", bd, BASEDIRNAME);
				base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				if (!base_cfg_buf)
				{
					Com_sprintf (try_path, sizeof(try_path), "%s/%s/config.cfg.bak", bd, BASEDIRNAME);
					base_cfg_buf = Com_ReadConfigFile (try_path, NULL);
				}
				if (base_cfg_buf)
					base_from_stock = true;
			}

			if (rgd && rgd[0])
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg", rgd);
				mod_cfg_buf = Com_ReadConfigFile (try_path, NULL);
			}
			if (!mod_cfg_buf && gd && gd[0] && (!rgd || Q_stricmp ((char *)gd, (char *)rgd) != 0))
			{
				Com_sprintf (try_path, sizeof(try_path), "%s/config.cfg", gd);
				mod_cfg_buf = Com_ReadConfigFile (try_path, NULL);
			}

			if (!base_cfg_buf && !mod_cfg_buf)
				used_exec_fallback = true;
		}

		Cbuf_AddText ("exec default.cfg\n");
		Cbuf_Execute ();
		/* Stock 1999 default.cfg sets gl_mode "0" (640x480); restore KPX's 1024x768 default
		 * before user configs and CLI +set args execute so blank vid_size never drops to 640x480
		 * while explicit gl_mode 0 in config.cfg/autoexec/+set still works. Clear modified so
		 * VID_CheckChanges() never treats default.cfg as an explicit user gl_mode override. */
		{
			cvar_t *glm = Cvar_Set ("gl_mode", "3");
			if (glm)
				glm->modified = false;
		}

		if (base_cfg_buf)
		{
			if (base_from_stock)
			{
				char *filtered = Com_FilterImportedConfig (base_cfg_buf, true, false);
				Cbuf_AddText (filtered ? filtered : base_cfg_buf);
				free (filtered);
			}
			else
			{
				Cbuf_AddText (base_cfg_buf);
			}
			free (base_cfg_buf);
			base_cfg_buf = NULL;
		}
		else if (loaded_existing_kpx_cfg)
		{
			Cbuf_AddText ("exec kpx_config.cfg\n");
		}
		else if (used_exec_fallback)
		{
			Cbuf_AddText ("exec config.cfg\n");
		}
		Cbuf_Execute ();

		/* One-time migration for pre-fix KPX kpx_config.cfg where gl_dynamic 1 (partial)
		 * and 2 (full) were swapped relative to MH Community Patch v12 (1=full, 2=partial). */
		{
			cvar_t *gldyn_mh = Cvar_Get ("kpx_gldyn_mh", "0", CVAR_ARCHIVE);
			if (!gldyn_mh->value)
			{
				if (loaded_existing_kpx_cfg)
				{
					cvar_t *gldyn = Cvar_FindVar ("gl_dynamic");
					if (gldyn)
					{
						int iv = (int)gldyn->value;
						if (iv == 2)
							Cvar_Set ("gl_dynamic", "1");
						else if (iv == 1)
							Cvar_Set ("gl_dynamic", "2");
					}
				}
				Cvar_Set ("kpx_gldyn_mh", "1");
			}
		}

		/* One-time migration for pre-fix KPX kpx_config.cfg where crosshairnames used
		 * 0=above, 1=below, 2=bottom instead of MH Patch v12's 0=off, 1=bottom, 2=below, 3=above.
		 * Do NOT remap when importing stock/MH config.cfg (already in MH numbering).
		 * CL_CheckSystem() handles cfg_version < 1/2 migrations and bumps cfg_version to 4. */
		{
			cvar_t *cfgver = Cvar_Get ("cfg_version", "0", CVAR_ARCHIVE);
			if (loaded_existing_kpx_cfg && cfgver->value < 4)
			{
				cvar_t *chn = Cvar_FindVar ("crosshairnames");
				if (chn)
				{
					int iv = (int)chn->value;
					if (iv == 0)
						Cvar_Set ("crosshairnames", "3");
					else if (iv == 1)
						Cvar_Set ("crosshairnames", "2");
					else if (iv == 2)
						Cvar_Set ("crosshairnames", "1");
				}
			}
		}

		if (mod_cfg_buf)
		{
			qboolean partial_mod = (Com_CountBindLines (mod_cfg_buf) < 5) ? true : false;
			char *filtered = Com_FilterImportedConfig (mod_cfg_buf, true, partial_mod);
			Cbuf_AddText (filtered ? filtered : mod_cfg_buf);
			free (filtered);
			free (mod_cfg_buf);
			mod_cfg_buf = NULL;
			Cbuf_Execute ();
			/* Let CL_CheckSystem() rescue stock 1.21 gl_maxtexsize/audio values from mod config.cfg once. */
			Cvar_Set ("cfg_version", "0");
		}
		free (vs_inline_cfg);
	}

	{
		cvar_t	*kp_profile = Cvar_Get ("kp_profile", "", 0);
		if (kp_profile && kp_profile->string[0])
		{
			if (strstr (kp_profile->string, "..") || strchr (kp_profile->string, ':'))
				Com_Printf ("WARNING: ignoring unsafe kp_profile path \"%s\"\n", kp_profile->string);
			else
			{
				char		prof_path[MAX_OSPATH + 64], prof_bak[MAX_OSPATH + 72];
				const char	*gd = FS_Gamedir ();
				const char	*wbd = FS_WriteBasedir ();

				if (gd && gd[0])
				{
					Com_sprintf (prof_path, sizeof(prof_path), "%s/%s", gd, kp_profile->string);
					Com_sprintf (prof_bak, sizeof(prof_bak), "%s.bak", prof_path);
					if (Com_RestoreFileFromBak (prof_path, prof_bak, 16))
						Com_Printf ("KPX: recovered empty/missing %s from %s.bak.\n", kp_profile->string, kp_profile->string);
				}
				if (wbd && wbd[0])
				{
					Com_sprintf (prof_path, sizeof(prof_path), "%s/%s/%s", wbd, BASEDIRNAME, kp_profile->string);
					Com_sprintf (prof_bak, sizeof(prof_bak), "%s.bak", prof_path);
					if (Com_RestoreFileFromBak (prof_path, prof_bak, 16))
						Com_Printf ("KPX: recovered empty/missing %s/%s from backup.\n", BASEDIRNAME, kp_profile->string);
				}
				Cbuf_AddText (va ("exec \"%s\"\n", kp_profile->string));
			}
		}
	}

	Cbuf_AddEarlyCommands (true);
	Cbuf_Execute ();
	Cvar_Get ("kp_profile", "", CVAR_NOSET);

	FS_AddPackDirs ();

	// Startup-latched extended limit switches (read once here before subsystem init)
	kp_extlimits_world = Cvar_Get ("kp_extlimits_world", "0", CVAR_NOSET);
	kp_extlimits_game = Cvar_Get ("kp_extlimits_game", "0", CVAR_NOSET);
	kp_zfar = Cvar_Get ("kp_zfar", "4096", CVAR_ARCHIVE);

	//
	// init commands and vars
	//
    Cmd_AddCommand ("z_stats", Z_Stats_f);
    Cmd_AddCommand ("error", Com_Error_f);
	Cmd_AddCommand ("kp_features", KP_Features_f);
	Cmd_AddCommand ("kp_preset", KP_Preset_f);

	host_speeds = Cvar_Get ("host_speeds", "0", 0);
	log_stats = Cvar_Get ("log_stats", "0", 0);
	developer = Cvar_Get ("developer", "0", 0);
	verbose = Cvar_Get ("verbose", "0", 0);
	timescale = Cvar_Get ("timescale", "1", 0);
	fixedtime = Cvar_Get ("fixedtime", "0", 0);
	logfile_active = Cvar_Get ("logfile", "0", 0);
	KPLog_InitCvars ();	// log_file / log_level / log_keep / con_loglevel (the configs and +set have run)
	Perf_Init ();		// perf_window / perf_hitch_ms (kpperf.c)
	showtrace = Cvar_Get ("showtrace", "0", 0);
#ifdef DEDICATED_ONLY
	dedicated = Cvar_Get ("dedicated", "1", CVAR_NOSET);
#else
	dedicated = Cvar_Get ("dedicated", "0", CVAR_NOSET);
#endif
	deathmatch = Cvar_Get ("deathmatch", "0", CVAR_LATCH);

	s = va("%s %s %s %s", Com_VersionString (), CPUSTRING, "Sep  5 1999", BUILDSTRING);
	Cvar_Get ("version", s, CVAR_SERVERINFO|CVAR_NOSET);
	Cvar_Get ("kpx_version", KPX_VERSION_STR, CVAR_SERVERINFO|CVAR_NOSET);
	Com_Printf ("Kingpin release %s+%s (version %s)\n", KP_RELEASE, KP_BUILD_REVISION, s);


	Cvar_Get ("sv_easy_ladders", "1", CVAR_ARCHIVE);

	if (dedicated->value)
		Cmd_AddCommand ("quit", Com_Quit);

	Sys_Init ();

	NET_Init ();
	Netchan_Init ();

	SV_Init ();
	CL_Init ();

	// add + commands from command line
	if (!Cbuf_AddLateCommands ())
	{	// if the user didn't give any commands, run default action
		if (dedicated->value)
			Cbuf_AddText ("dedicated_start\n");
		else if (Cvar_VariableValue ("con_start"))
			SCR_EndLoadingPlaque ();
		else
			Cbuf_AddText ("d1\n");
		Cbuf_Execute ();
	}
	else
	{	// the user asked for something explicit
		// so drop the loading plaque
		SCR_EndLoadingPlaque ();
	}

	// startup is one wide event: how long it took and what it came up with
	Com_DPrintf ("====== Kingpin Initialized ======\n\n");
	if (KPLOG_ON (LA_CORE, LL_INFO))
	{
		char		fields[2048];

		CL_LogFields (fields, sizeof(fields));
		KPLOG (LA_CORE, LL_INFO, "startup", "release=%s build=%s ms=%d game=%s dedicated=%d %s warnings=%u errors=%u", KP_RELEASE, KP_BUILD_REVISION, (int)(KPLog_Time () * 1000.0 + 0.5),
			KPLog_Q (fs_gamedirvar && fs_gamedirvar->string[0] ? fs_gamedirvar->string : "main"), dedicated->value ? 1 : 0, fields,
			KPLog_Count (LL_WARN), KPLog_Count (LL_ERROR));
	}
}

/*
=================
Qcommon_Frame
=================
*/
// After a longjmp to abortframe, Qcommon_Frame returns without reading a local. GCC cannot see that and warns that
// the ones set after the setjmp may be clobbered; for other compilers they are volatile, as C asks for such locals.
#ifdef _MSC_VER
#define FRAME_LOCAL
#else
#define FRAME_LOCAL	volatile
#endif

void Qcommon_Frame (FRAME_LOCAL int msec)
{
	char	*s;
	FRAME_LOCAL int	time_before, time_between;
	int		time_after;
	static double	perf_t0, perf_t1;	// (kpperf.c); static: set after the setjmp
	static ts_clock_t	ts_clock;			// the timescale clock (kptimescale.c)
	FRAME_LOCAL int	ts_skip = 0;
	float	ts_scale;						// timescale (0: none) and a demo's playback speed (sv_demo.c)

	if (setjmp (abortframe) )
	{
		Cbuf_Abort ();
		cmd_from_server_stufftext = false;
		return;			// an ERR_DROP was thrown
	}

	Perf_FrameStart ();		// the last frame's time into the perf window (kpperf.c)
	CL_LagFrameBegin (msec);

	if ( log_stats->modified )
	{
		log_stats->modified = false;
		if ( log_stats->value )
		{
			if ( log_stats_file )
			{
				fclose( log_stats_file );
				log_stats_file = 0;
			}
			{
				char stats_path[MAX_OSPATH + 16];
				Com_sprintf (stats_path, sizeof(stats_path), "%s/stats.log", FS_Gamedir ());
				Com_CreatePath (stats_path);
				log_stats_file = FS_fopen (stats_path, "w");
			}
			if ( log_stats_file )
				fprintf( log_stats_file, "entities,dlights,parts,frame time\n" );
		}
		else
		{
			if ( log_stats_file )
			{
				fclose( log_stats_file );
				log_stats_file = 0;
			}
		}
	}

	ts_scale = (timescale->value ? timescale->value : 1) * SV_DemoTimeScale ();
	if (fixedtime->value)
	{
		msec = fixedtime->value;
		TS_Reset (&ts_clock);
	}
	else if (ts_scale != 1)
	{
		// the fraction is carried (kptimescale.c), so slow motion runs at exactly timescale whatever the frame rate;
		// Quake II's msec *= timescale (at least 1) ran any timescale below 0.12 at 0.12 at 120 fps. 0: this frame is held back.
		msec = TS_Scale (&ts_clock, msec, ts_scale);
		ts_skip = !msec;
	}
	else
	{
		TS_Reset (&ts_clock);
		// timescale 0 or 1: the time as it is. Quake II made it at least 1 ms here, when its main loop never passed
		// less. With precise pacing a frame may see 0 ms pass (over 1000 frames a second, sys_win.c); each of those
		// counted as 1, and the server, the client's clock and the commands all ran that much too fast (3 times at
		// 3000 frames a second).
	}

	if (showtrace->value)
	{
		Com_Printf ("%4i traces  %4i points\n", c_traces, c_pointcontents);
		c_traces = 0;
		c_brush_traces = 0;
		c_pointcontents = 0;
	}

	do
	{
		s = Sys_ConsoleInput ();
		if (s)
			Cbuf_AddText (va("%s\n",s));
	} while (s);
	Cbuf_Execute ();

	if (ts_skip)
		return;			// timescale: less than one game millisecond so far (kptimescale.c)

	if (host_speeds->value)
		time_before = Sys_Milliseconds ();
	if (perf_on)
		perf_t0 = KPLog_Time ();		// the perf window's parts (kpperf.c)

	SV_Frame (msec);
	CL_LagMarkSv ();

	if (host_speeds->value)
		time_between = Sys_Milliseconds ();
	if (perf_on)
		perf_t1 = KPLog_Time ();

	CL_Frame (msec);
	CL_LagFrameEnd ();
	if (perf_on)
		Perf_FrameParts (perf_t1 - perf_t0, KPLog_Time () - perf_t1);

	if (host_speeds->value)
		time_after = Sys_Milliseconds ();		


	if (host_speeds->value)
	{
		int			all, rf, sv, cl, gm;

		all = time_after - time_before;
		sv = time_between - time_before;
		cl = time_after - time_between;
		gm = time_after_game - time_before_game;
		rf = time_after_ref - time_before_ref;
		sv -= gm;
		cl -= rf;
		if (all > 0)
			Com_Printf ("all:%3i sv:%3i gm:%3i cl:%3i rf:%3i\n", all, sv, gm, cl, rf);
	}

	KPLog_Frame ();		// log cvar changes, the log file buffer to disk
}

/*
=================
Qcommon_Shutdown
=================
*/
void Qcommon_Shutdown (void)
{
}

