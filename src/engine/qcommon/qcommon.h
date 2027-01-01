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

// qcommon.h -- definitions common between client and server, but not game.dll

#include "../game/q_shared.h"
#include "kplog.h"
#include "kpx_proto.h"
#include "pmove_rules.h"


// this build's release (SemVer), the one place it is set. Shown in the menus (bottom left), by the `version` console command
// and in the start-up log; its major.minor (Com_VersionNumber) is the version cvar, the userinfo "ver" and the GameSpy gamever.
#define	KP_RELEASE	"1.22.0-rc.3"

#define	BASEDIRNAME	"main"	// Kingpin 1.21 (Quake II: "baseq2")

#ifdef WIN32

#ifdef NDEBUG
#define BUILDSTRING "Win32 RELEASE"
#else
#define BUILDSTRING "Win32 DEBUG"
#endif

#ifdef _M_IX86
#define	CPUSTRING	"x86"
#elif defined _M_X64
#define	CPUSTRING	"x86-64"
#elif defined _M_ALPHA
#define	CPUSTRING	"AXP"
#endif

#elif defined __linux__

#define BUILDSTRING "Linux"

#ifdef __i386__
#define CPUSTRING "i386"
#elif defined __x86_64__
#define CPUSTRING "x86-64"
#elif defined __alpha__
#define CPUSTRING "axp"
#else
#define CPUSTRING "Unknown"
#endif

#elif defined __sun__

#define BUILDSTRING "Solaris"

#ifdef __i386__
#define CPUSTRING "i386"
#else
#define CPUSTRING "sparc"
#endif

#else	// !WIN32

#define BUILDSTRING "NON-WIN32"
#define	CPUSTRING	"NON-WIN32"

#endif

//============================================================================

typedef struct sizebuf_s
{
	qboolean	allowoverflow;	// if false, do a Com_Error
	qboolean	overflowed;		// set to true if the buffer size failed
	byte	*data;
	int		maxsize;
	int		cursize;
	int		readcount;
} sizebuf_t;

void SZ_Init (sizebuf_t *buf, byte *data, int length);
void SZ_Clear (sizebuf_t *buf);
void *SZ_GetSpace (sizebuf_t *buf, int length);
void SZ_Write (sizebuf_t *buf, void *data, int length);
void SZ_Print (sizebuf_t *buf, char *data);	// strcats onto the sizebuf

//============================================================================

struct usercmd_s;
struct entity_state_s;

void MSG_WriteChar (sizebuf_t *sb, int c);
void MSG_WriteByte (sizebuf_t *sb, int c);
void MSG_WriteShort (sizebuf_t *sb, int c);
void MSG_WriteLong (sizebuf_t *sb, int c);
void MSG_WriteFloat (sizebuf_t *sb, float f);
void MSG_WriteString (sizebuf_t *sb, char *s);
void MSG_WriteCoord (sizebuf_t *sb, float f);
void MSG_WritePos (sizebuf_t *sb, vec3_t pos);
void MSG_WriteAngle (sizebuf_t *sb, float f);
void MSG_WriteAngle16 (sizebuf_t *sb, float f);
void MSG_WriteDeltaUsercmd (sizebuf_t *sb, struct usercmd_s *from, struct usercmd_s *cmd);
int MSG_ModelPartChanges (const model_part_t *from, const model_part_t *to);
void MSG_WriteDeltaEntity (struct entity_state_s *from, struct entity_state_s *to, sizebuf_t *msg, qboolean force, qboolean newentity, int closeorigin, int version);
void MSG_WriteDir (sizebuf_t *sb, vec3_t vector);


void	MSG_BeginReading (sizebuf_t *sb);

int		MSG_ReadChar (sizebuf_t *sb);
int		MSG_ReadByte (sizebuf_t *sb);
int		MSG_ReadShort (sizebuf_t *sb);
int		MSG_ReadLong (sizebuf_t *sb);
float	MSG_ReadFloat (sizebuf_t *sb);
char	*MSG_ReadString (sizebuf_t *sb);
char	*MSG_ReadStringLine (sizebuf_t *sb);

float	MSG_ReadCoord (sizebuf_t *sb);
void	MSG_ReadPos (sizebuf_t *sb, vec3_t pos);
float	MSG_ReadAngle (sizebuf_t *sb);
float	MSG_ReadAngle16 (sizebuf_t *sb);
void	MSG_ReadDeltaUsercmd (sizebuf_t *sb, struct usercmd_s *from, struct usercmd_s *cmd);

void	MSG_ReadDir (sizebuf_t *sb, vec3_t vector);

typedef struct
{
	int			flags;
	int			sound_num;
	int			ent;
	int			channel;
	float		volume;
	float		attenuation;
	float		ofs;
	qboolean	has_pos;
	vec3_t		pos;
} msg_sound_t;

/* Consumes all fixed svc_sound fields (preserving stream alignment). Returns false with *bad_field = 1 (bad ent) or 2 (bad sound). */
qboolean MSG_ReadStartSound (sizebuf_t *sb, int max_edicts, int max_sounds, msg_sound_t *out, int *bad_field);
/* Validates svc_cpacket framing and advances sb->readcount past payload. Returns false only on malformed length/overrun. */
qboolean MSG_ReadCompressedPacketFrame (sizebuf_t *sb, qboolean kpx_proto, const byte **payload_out, int *len_out);

void MSG_ReadData (sizebuf_t *sb, void *buffer, int size);

void	MSG_SetReadProtocol (int protocol);
int		MSG_GetReadProtocol (void);
void	MSG_SetWriteProtocol (int protocol);
int		MSG_GetWriteProtocol (void);
void	KPX_WriteCaps (sizebuf_t *sb, const kpx_caps_t *caps);
void	KPX_ReadCaps (sizebuf_t *sb, kpx_caps_t *caps);

//============================================================================

extern	qboolean		bigendien;

extern	short	BigShort (short l);
extern	short	LittleShort (short l);
extern	int		BigLong (int l);
extern	int		LittleLong (int l);
extern	float	BigFloat (float l);
extern	float	LittleFloat (float l);

//============================================================================


int	COM_Argc (void);
char *COM_Argv (int arg);	// range and null checked
void COM_ClearArgv (int arg);
int COM_CheckParm (char *parm);

void COM_Init (void);
void COM_InitArgv (int argc, char **argv);

char *CopyString (char *in);

//============================================================================

void Info_Print (char *s);


/* crc.h */

void CRC_Init(unsigned short *crcvalue);
void CRC_ProcessByte(unsigned short *crcvalue, byte data);
unsigned short CRC_Value(unsigned short crcvalue);
unsigned short CRC_Block (byte *start, int count);



/*
==============================================================

PROTOCOL

==============================================================
*/

// protocol.h -- communications protocols

#define	PROTOCOL_VERSION	32	// Kingpin 1.21: CL_SendConnectPacket sends 32 in "connect %i %i %i \"%s\"";

//=========================================

// CL_ParseServerData compares the serverdata long with 32 ("Server returned version %i, not %i").
// CL_ParseFrame also special-cases an older protocol 26 (no suppress-count byte).
#define	PORT_MASTER	27900
#define	PORT_CLIENT	31501
#define	PORT_SERVER	31510

//=========================================

#define	UPDATE_BACKUP	16	// copies of entity_state_t to keep buffered
							// must be power of two
#define	UPDATE_MASK		(UPDATE_BACKUP-1)
#define	KPX_UPDATE_BACKUP_MAX	64

/* Wave 2 KPX <-> KPXDED2 negotiated wire capabilities (kpxnet=<hex_mask>) */
#define	KPXNET_RING64		0x01u
#define	KPXNET_MCMD			0x02u
#define	KPXNET_SUBTICK		0x04u
#define	KPXNET_ZSNAP		0x08u
#define	KPXNET_EVRED		0x10u
#define	KPXNET_CRDR2		0x20u
#define	KPXNET_HITCONF		0x40u
#define	KPXNET_CLKDIL		0x80u
#define	KPXNET_MOVERS		0x100u

/* Wave 2 KPXNET_MOVERS (svc_movers opcode 31) per-entity flags */
#define	KPX_MOVER_LINEAR		0x01u	/* 3x int16 vel in 1/4 u/s */
#define	KPX_MOVER_ANGULAR		0x02u	/* 3x int16 avel in 1/16 deg/s */
#define	KPX_MOVER_STOPPED		0x04u	/* mover just stopped; zero client extrapolation immediately */
#define	KPX_MOVER_HAS_REMAIN	0x08u	/* uint16 remain_ms travel clamp (optional mod hint) */
#define	KPX_MAX_SVC_MOVERS		32



//==================
// the svc_strings[] array in cl_parse.c should mirror this
//==================

//
// server to client
//
// Kingpin 1.21 server to client opcodes 0-24
enum svc_ops_e
{
	svc_bad = 0,

	// these ops are known to the game dll
	svc_muzzleflash = 1,
	svc_muzzleflash2 = 2,
	svc_muzzleflash3 = 3,		// Kingpin addition
	svc_temp_entity = 4,
	svc_layout = 5,
	svc_inventory = 6,
	svc_hud = 7,				// Kingpin addition

	// the rest are private to the client and server
	svc_nop = 8,
	svc_disconnect = 9,
	svc_reconnect = 10,
	svc_sound = 11,				// <see code>
	svc_print = 12,				// [byte] id (PRINT_LEVEL_MASK) [string] null terminated string
	svc_stufftext = 13,			// [string] stuffed into client's console buffer, should be \n terminated
	svc_serverdata = 14,		// [long] protocol ...
	svc_configstring = 15,		// [short] [string]
	svc_spawnbaseline = 16,
	svc_centerprint = 17,		// [string] to put in center of the screen
	svc_download = 18,			// [short] size [size bytes]
	svc_playerinfo = 19,		// variable
	svc_packetentities = 20,	// [...]
	svc_deltapacketentities = 21,	// [...]
	svc_frame = 22,
	svc_configstring_pointer = 23,	// Kingpin addition
	svc_pushdownload = 24,			// Kingpin addition
	svc_cpacket = 25,				// fast-downloads: kpded2 to "cmp=1" clients, compressed messages (client/cl_xdl.h; community patch name)
	svc_xdownload = 26,				// fast-downloads: kpded2 to "cmp=1" clients, chunked / compressed download (client/cl_xdl.h)
	svc_zsnap = 27,					// KPX Wave 2 (C1a): whole-SNAP Zstd compressed frame (only when KPXNET_ZSNAP negotiated)
	svc_evred = 28,					// KPX Wave 2 (C1b): <=64B selective unreliable-event redundancy
	svc_cradar = 29,				// KPX Wave 2 (E-NEW-2): compact binary Crash radar
	svc_hitconfirm = 30,			// KPX Wave 2 (B5): guaranteed 6B attacker hit confirmation
	svc_movers = 31					// KPX Wave 2 (KPXNET_MOVERS): active SOLID_BSP mover velocity & stop hints
};

#define PRINT_LEVEL_MASK	3		// the print level in svc_print's byte; kpded2 game DLLs put a colour code above it
#define PRINT_COLOR_SHIFT	2		// svc_print's byte above the print level: a colour code 1..7 for the console line (0 and above 7: none)

//==============================================

//
// client to server
//
enum clc_ops_e
{
	clc_bad,
	clc_nop, 		
	clc_move,				// [[usercmd_t]
	clc_userinfo,			// [[userinfo string]
	clc_stringcmd,			// [string] message
	clc_setting,			// R1Q2 reserved (unused on Kingpin)
	clc_multimoves,			// R1Q2 reserved (unused on Kingpin)
	clc_move_ext			// KPX Wave 2 (7): bundled multi-cmd + interp_bias + optional sub-tick fire
};

//==============================================

// plyer_state_t communication

#define	PS_M_TYPE			(1<<0)
#define	PS_M_ORIGIN			(1<<1)
#define	PS_M_VELOCITY		(1<<2)
#define	PS_M_TIME			(1<<3)
#define	PS_M_FLAGS			(1<<4)
#define	PS_M_GRAVITY		(1<<5)
#define	PS_M_DELTA_ANGLES	(1<<6)

// Kingpin 1.21 (CL_ParsePlayerstate): bit 7 is unused and every later flag sits one bit higher than in Q2.
// PS_WEAPONINDEX also carries the weapon model_part_t list (gunindex byte, part mask, per-part sub-masks); the stats mask is
// always sent as a long (no flag).  M_* offsets are the pmove_state_t fields, see pmove_state_t.
#define	PS_VIEWOFFSET		(1<<8)
#define	PS_VIEWANGLES		(1<<9)
#define	PS_KICKANGLES		(1<<10)
#define	PS_BLEND			(1<<11)
#define	PS_FOV				(1<<12)
#define	PS_WEAPONINDEX		(1<<13)
#define	PS_WEAPONFRAME		(1<<14)
#define	PS_RDFLAGS			(1<<15)

//==============================================

// user_cmd_t communication

// ms and light always sent, the others are optional
#define	CM_ANGLE1 	(1<<0)
#define	CM_ANGLE2 	(1<<1)
#define	CM_ANGLE3 	(1<<2)
#define	CM_FORWARD	(1<<3)
#define	CM_SIDE		(1<<4)
#define	CM_UP		(1<<5)
#define	CM_BUTTONS	(1<<6)
#define	CM_IMPULSE	(1<<7)

//==============================================

// a sound without an ent or pos will be a local only sound
#define	SND_VOLUME		(1<<0)		// a byte
#define	SND_ATTENUATION	(1<<1)		// a byte
#define	SND_POS			(1<<2)		// three coordinates
#define	SND_ENT			(1<<3)		// a short 0-2: channel, 3-12: entity
#define	SND_OFFSET		(1<<4)		// a byte, msec offset from frame start (value * 0.001, CL_ParseStartSoundPacket)
#define	SND_OFFSET_NEG	(1<<5)		// Kingpin addition: a byte, negative offset, value * 0.015625

#define DEFAULT_SOUND_PACKET_VOLUME	1.0
#define DEFAULT_SOUND_PACKET_ATTENUATION 1.0

//==============================================

// entity_state_t communication

// try to pack the common update flags into the first byte
#define	U_ORIGIN1	(1<<0)
#define	U_ORIGIN2	(1<<1)
#define	U_ANGLE2	(1<<2)
#define	U_ANGLE3	(1<<3)
#define	U_FRAME8	(1<<4)		// frame is a byte
#define	U_ORIGIN_BYTE	(1<<5)	// Kingpin (CL_ParseDelta): origin1/2/3 are bytes, (b-128)*0.25 added to the old origin;
							// without it they are full coordinates.  This bit was Q2's U_EVENT.
#define	U_REMOVE	(1<<6)		// REMOVE this entity, don't add it
#define	U_MOREBITS1	(1<<7)		// read one additional byte
// second byte
#define	U_NUMBER16	(1<<8)		// NUMBER8 is implicit if not set
#define	U_ORIGIN3	(1<<9)
#define	U_ANGLE1	(1<<10)
#define	U_MODEL		(1<<11)
#define U_RENDERFX8	(1<<12)		// fullbright, etc (reads BOTH renderfx and renderfx2 with the same bits)
#define	U_EVENT		(1<<13)		// Kingpin: event byte; Q2 had this at bit 5.  Cleared when not set.
#define	U_EFFECTS8	(1<<14)		// autorotate, trails, etc
#define	U_MOREBITS2	(1<<15)		// read one additional byte
// third byte
#define	U_SKIN8		(1<<16)
#define	U_FRAME16	(1<<17)		// frame is a short
#define	U_RENDERFX16 (1<<18)	// 8 + 16 = 32
#define	U_EFFECTS16	(1<<19)		// 8 + 16 = 32
#define	U_SOUND16	(1<<20)		// Kingpin: sound index as a short (Q2's U_MODEL2 slot)
#define	U_MODEL3	(1<<21)		// Kingpin: a byte stored in model_parts[3].modelindex, meaning odd
							// (bit 22, Q2's U_MODEL4, is not used by CL_ParseDelta)
#define	U_MOREBITS3	(1<<23)		// read one additional byte
// fourth byte
#define	U_OLDORIGIN	(1<<24)		// FIXME: get rid of this
#define	U_SKIN16	(1<<25)
#define	U_SOUND		(1<<26)
#define	U_SOLID		(1<<27)
// Kingpin additions in the fourth byte (CL_ParseDelta)
#define	U_NUMPARTS		(1<<28)	// num_parts (byte)
#define	U_MODELPARTS	(1<<29)	// part mask byte; per part: sub-mask 1 modelindex (byte), 2 invisible_objects (byte), 4 skinnum mask + bytes
#define	U_MODELLIGHTING	(1<<30)	// long with up to three 10-bit (index+1) fields -> model_lighting_t light_indexes/vecs/colors/...
#define	U_SCALE			(1u<<31)	// byte b -> scale = b*0.007874016 - 1.0


/*
==============================================================

CMD

Command text buffering and command execution

==============================================================
*/

/*

Any number of commands can be added in a frame, from several different sources.
Most commands come from either keybindings or console line input, but remote
servers can also send across commands and entire text files can be execed.

The + command line options are also added to the command buffer.

The game starts with a Cbuf_AddText ("exec quake.rc\n"); Cbuf_Execute ();

*/

#define	EXEC_NOW	0		// don't return until completed
#define	EXEC_INSERT	1		// insert at current position, but don't run yet
#define	EXEC_APPEND	2		// add to end of the command buffer

void Cbuf_Init (void);
// allocates an initial text buffer that will grow as needed

extern qboolean cmd_from_server_stufftext;
typedef void (*cvar_archive_hook_t) (const char *name, const char *value, qboolean from_server);
void Cvar_SetArchiveHook (cvar_archive_hook_t hook);
void PM_SetEasyLaddersHook (int (*hook)(void));

void Cbuf_AddText (char *text);
// as new commands are generated from the console or keybindings,
// the text is added to the end of the command buffer.

void Cbuf_AddStuffText (const char *text);
// queues server-stuffed (svc_stufftext) commands so temporary server binds
// stay isolated from user-initiated keybind edits.

void Cbuf_AddServerText (char *text);
// the same for text the server sent (svc_stufftext): it executes as server text, and Cmd_LocalOnly refuses it some
// commands and cvars.

void Cbuf_InsertServerText (char *text);
// Cbuf_InsertText for text that runs as server text (a config file of a downloaded pak).

void Cbuf_AddLocalText (char *text);
// the same for text the engine makes from the player's own files (a game change's binds and autoexec.cfg): it executes
// as the player's text even when server text adds it.

qboolean Cmd_FromServer (void);
// true while a line of server text runs

qboolean Cbuf_HasServerText (void);
// true when server text is currently running or queued in the command buffer

void Cmd_PrintableText (char *dst, int size, const char *src);
// src into dst (size characters) without its control characters, cut to fit

qboolean Cmd_LocalOnly (char *name);
// true, with a message, when server text runs and name is a command or cvar only the player may use

void Cbuf_InsertText (char *text);
// when a command wants to issue other commands immediately, the text is
// inserted at the beginning of the buffer, before any remaining unexecuted
// commands.

void Cbuf_ExecuteText (int exec_when, char *text);
// this can be used in place of either Cbuf_AddText or Cbuf_InsertText

void Cbuf_AddEarlyCommands (qboolean clear);
// adds all the +set commands from the command line

qboolean Cbuf_AddLateCommands (void);
// adds all the remaining + commands from the command line
// Returns true if any late commands were added, which
// will keep the demoloop from immediately starting

void Cbuf_Execute (void);
// Pulls off \n terminated lines of text from the command buffer and sends
// them through Cmd_ExecuteString.  Stops when the buffer is empty.
// Normally called once per frame, but may be explicitly invoked.
// Do not call inside a command function!

void Cbuf_CopyToDefer (void);
void Cbuf_InsertFromDefer (void);
// These two functions are used to defer any pending commands while a map
// is being loaded

void Cbuf_Abort (void);
// after an error left a command: the text left keeps its mode, and what runs next is the player's

//===========================================================================

/*

Command execution takes a null terminated string, breaks it into tokens,
then searches for a command or variable that matches the first token.

*/

typedef void (*xcommand_t) (void);

void	Cmd_Init (void);

void	Cmd_AddCommand (char *cmd_name, xcommand_t function);
// called by the init functions of other parts of the program to
// register commands and functions to call for them.
// The cmd_name is referenced later, so it should not be in temp memory
// if function is NULL, the command will be forwarded to the server
// as a clc_stringcmd instead of executed locally
void	Cmd_RemoveCommand (char *cmd_name);

qboolean Cmd_Exists (char *cmd_name);
// used by the cvar code to check for cvar / command name overlap

char 	*Cmd_CompleteCommand (char *partial);
// attempts to match a partial command for automatic command line completion
// returns NULL if nothing fits

int		Cmd_Argc (void);
char	*Cmd_Argv (int arg);
char	*Cmd_Args (void);
// The functions that execute commands get their parameters with these
// functions. Cmd_Argv () will return an empty string, not a NULL
// if arg > argc, so string operations are always safe.

void	Cmd_TokenizeString (char *text, qboolean macroExpand);
// Takes a null terminated string.  Does not need to be /n terminated.
// breaks the string up into arg tokens.

void	Cmd_ExecuteString (char *text);
// Parses a single line of text into arguments and tries to execute it
// as if it was typed at the console

void	Cmd_ForwardToServer (void);
// adds the current command line as a clc_stringcmd to the client message.
// things like godmode, noclip, etc, are commands directed to the server,
// so when they are typed in at the console, they will need to be forwarded.


/*
==============================================================

CVAR

==============================================================
*/

/*

cvar_t variables are used to hold scalar or string variables that can be changed or displayed at the console or prog code as well as accessed directly
in C code.

The user can access cvars from the console in three ways:
r_draworder			prints the current value
r_draworder 0		sets the current value to 0
set r_draworder 0	as above, but creates the cvar if not present
Cvars are restricted from having the same names as commands to keep this
interface from being ambiguous.
*/

extern	cvar_t	*cvar_vars;

cvar_t *Cvar_Get (char *var_name, char *value, int flags);
cvar_t *Cvar_FindVar (char *var_name);	// was file-static
// creates the variable if it doesn't exist, or returns the existing one
// if it exists, the value will not be changed, but flags will be ORed in
// that allows variables to be unarchived without needing bitflags

cvar_t 	*Cvar_Set (char *var_name, char *value);
// will create the variable if it doesn't exist

cvar_t *Cvar_ForceSet (char *var_name, char *value);
// will set the variable even if NOSET or LATCH

cvar_t 	*Cvar_FullSet (char *var_name, char *value, int flags);

void	Cvar_SetValue (char *var_name, float value);
// expands value to a string and calls Cvar_Set

float	Cvar_VariableValue (char *var_name);
// returns 0 if not defined or non numeric

char	*Cvar_VariableString (char *var_name);
// returns an empty string if not defined

char 	*Cvar_CompleteVariable (char *partial);
// attempts to match a partial variable name for command line completion
// returns NULL if nothing fits

void	Cvar_GetLatchedVars (void);
// any CVAR_LATCHED variables that have been set will now take effect

qboolean Cvar_Command (void);
// called by Cmd_ExecuteString when Cmd_Argv(0) doesn't match a known
// command.  Returns true if the command was a variable reference that
// was handled. (print or change)

void 	Cvar_WriteVariables (char *path);
// appends lines containing "set variable value" for all variables
// with the archive flag set to true.

void	Cvar_Init (void);

char	*Cvar_Userinfo (void);
// returns an info string containing all the CVAR_USERINFO cvars

char	*Cvar_Serverinfo (void);
// returns an info string containing all the CVAR_SERVERINFO cvars

extern	qboolean	userinfo_modified;
// this is set each time a CVAR_USERINFO variable is changed
// so that the client knows to send it to the server

/*
==============================================================

NET

==============================================================
*/

// net.h -- quake's interface to the networking layer

#define	PORT_ANY	-1

#define	MAX_MSGLEN		1400		// max length of a message
#define	PACKET_HEADER	10			// two ints and a short

typedef enum {NA_LOOPBACK, NA_BROADCAST, NA_IP, NA_IPX, NA_BROADCAST_IPX} netadrtype_t;

typedef enum {NS_CLIENT, NS_SERVER} netsrc_t;

typedef struct
{
	netadrtype_t	type;

	byte	ip[4];
	byte	ipx[10];

	unsigned short	port;
} netadr_t;

void		NET_Init (void);
void		NET_Shutdown (void);

void		NET_Config (qboolean multiplayer);

qboolean	NET_GetPacket (netsrc_t sock, netadr_t *net_from, sizebuf_t *net_message);
void		NET_SendPacket (netsrc_t sock, int length, void *data, netadr_t to);

qboolean	NET_CompareAdr (netadr_t a, netadr_t b);
qboolean	NET_CompareBaseAdr (netadr_t a, netadr_t b);
qboolean	NET_IsLocalAddress (netadr_t adr);
char		*NET_AdrToString (netadr_t a);
qboolean	NET_StringToAdr (char *s, netadr_t *a);
void		NET_Sleep(int msec);

//============================================================================

#define	OLD_AVG		0.99		// total = oldtotal*OLD_AVG + new*(1-OLD_AVG)

#define	MAX_LATENT	32

/* Quake II 3.19's netchan_t; Kingpin appends a second sizebuf */
typedef struct
{
	qboolean	fatal_error;

	netsrc_t	sock;

	int			dropped;			// between last packet and previous

	int			last_received;		// for timeouts
	int			last_sent;			// for retransmits

	netadr_t	remote_address;
	int			qport;				// qport value to write when transmitting

// sequencing variables
	int			incoming_sequence;
	int			incoming_acknowledged;
	int			incoming_reliable_acknowledged;	// single bit

	int			incoming_reliable_sequence;		// single bit, maintained local
	int			incoming_reliable_sent;			// incoming_reliable_sequence in the last packet sent; -1 before the first

	int			outgoing_sequence;
	int			reliable_sequence;			// single bit
	int			last_reliable_sequence;		// sequence number of last send

// reliable staging and holding areas
	sizebuf_t	message;		// writing buffer to send to server
	byte		message_buf[MAX_MSGLEN-16];		// leave space for header

// message is copied to this buffer when it is first transfered
	int			reliable_length;
	byte		reliable_buf[MAX_MSGLEN-16];	// unacked reliable message

	// Kingpin addition: Netchan_Setup clears it and runs SZ_Init on message2 with message2_buf, allowoverflow = 1.
	// Nothing else uses it.
	sizebuf_t	message2;
	byte		message2_buf[MAX_MSGLEN-16];

	// KPX Layer B (PROTOCOL_KPX): dynamic fragmentation & 64 KB buffers
	qboolean	kpx_frag_enabled;
	int			kpx_max_msglen;
	byte		*kpx_message_buf;
	byte		*kpx_reliable_buf;
	byte		*kpx_frag_send_buf;
	byte		*kpx_frag_recv_buf;
	unsigned	kpx_frag_recv_seq;
	int			kpx_frag_recv_len;
	int			kpx_frag_recv_count;
	int			kpx_frag_start_ms;
	qboolean	kpx_frag_recv_reliable;
} netchan_t;

extern	netadr_t	net_from;
extern	sizebuf_t	net_message;
extern	byte		net_message_buffer[MAX_MSGLEN];


void Netchan_Init (void);
void Netchan_Setup (netsrc_t sock, netchan_t *chan, netadr_t adr, int qport);

qboolean Netchan_NeedReliable (netchan_t *chan);
void Netchan_Transmit (netchan_t *chan, int length, byte *data);
void Netchan_OutOfBand (int net_socket, netadr_t adr, int length, byte *data);
void Netchan_OutOfBandPrint (int net_socket, netadr_t adr, char *format, ...) KP_PRINTF (3, 4);
qboolean Netchan_Process (netchan_t *chan, sizebuf_t *msg);

qboolean Netchan_CanReliable (netchan_t *chan);
void Netchan_EnableKPX (netchan_t *chan, int max_msglen);
void Netchan_FreeKPX (netchan_t *chan);
void PmoveEx (pmove_t *pmove, int origin32[3], int velocity32[3]);


/*
==============================================================

CMODEL

==============================================================
*/


#include "../qcommon/qfiles.h"

cmodel_t	*CM_LoadMap (char *name, qboolean clientload, unsigned *checksum);
void		CM_SourcesChanged (void);
cmodel_t	*CM_InlineModel (char *name);	// *1, *2, etc
unsigned	CM_MapGeneration (void);

int			CM_NumClusters (void);
int			CM_NumInlineModels (void);
qboolean	CM_IsQBSP (void);
int			CM_NumAreas (void);
void		CM_WorldBounds (vec3_t mins, vec3_t maxs);
char		*CM_EntityString (void);

// creates a clipping hull for an arbitrary box
int			CM_HeadnodeForBox (vec3_t mins, vec3_t maxs);


// returns an ORed contents mask
int			CM_PointContents (vec3_t p, int headnode);
int			CM_TransformedPointContents (vec3_t p, int headnode, vec3_t origin, vec3_t angles);

trace_t		CM_BoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask);
trace_t		CM_BoxTraceEx (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask, int rejectmask);
trace_t		CM_TransformedBoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask,
						  vec3_t origin, vec3_t angles);
trace_t		CM_TransformedBoxTraceEx (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask, int rejectmask,
						  vec3_t origin, vec3_t angles);

byte		*CM_ClusterPVS (int cluster);
byte		*CM_ClusterPHS (int cluster);

int			CM_PointLeafnum (vec3_t p);

// call with topnode set to the headnode, returns with topnode
// set to the first node that splits the box
int			CM_BoxLeafnums (vec3_t mins, vec3_t maxs, int *list,
							int listsize, int *topnode);

int			CM_LeafContents (int leafnum);
int			CM_LeafCluster (int leafnum);
int			CM_LeafArea (int leafnum);

void		CM_SetAreaPortalState (int portalnum, qboolean open);
qboolean	CM_AreasConnected (int area1, int area2);

int			CM_WriteAreaBits (byte *buffer, int area);
qboolean	CM_HeadnodeVisible (int headnode, byte *visbits);

void		CM_WritePortalState (FILE *f);
void		CM_ReadPortalState (FILE *f);

#ifdef KP_OPTIONAL_RAGDOLL
typedef int (*cm_ragdoll_brush_cb_t)(int contents, const double *planes4, unsigned int side_count, void *user);
int			CM_EnumRagdollModelBrushes (unsigned int model_index, cm_ragdoll_brush_cb_t cb, void *user);
#endif

extern int			numtexinfo;
extern mapsurface_t	*map_surfaces;					// the loaded map's surfaces, by texinfo number (dynamically sized for extended limits)
extern int			c_traces, c_brush_traces;		// box traces and brush traces counted since the "showtrace" line last printed them
extern int			c_pointcontents;				// point contents tests counted the same way

/*
==============================================================

PLAYER MOVEMENT CODE

Common between server and client so prediction matches

==============================================================
*/

extern float pm_airaccelerate;
extern qboolean pm_snap_nearest;	// Pmove rounds the final position to the nearest eighth instead of towards 0 (kpded2's "snp")

void Pmove (pmove_t *pmove);
float PM_ClampPitch (float pitch);		// a pitch (-180 to 180, negative looks up) limited to +-89, the limit of Pmove, the client's view and its prediction

extern int pm_trace_clip_ents;	// nonzero: CL_PMTrace clips against entities and SV_PointContents counts non-BSP entities
extern vec3_t pm_vehicle_vec;	// vehicle pitch (0) and roll (2) from the ground probes; the client copies it to cl.kp_vehicle_vec

/*
==============================================================

FILESYSTEM

==============================================================
*/

void	FS_InitFilesystem (void);
void	FS_SetGamedir (char *dir);
void	FS_AddPackDirs (void);
qboolean	FS_ModDirSafe (const char *dir);
const char	*FS_Basedir (void);
const char	*FS_WriteBasedir (void);
const char	*FS_DownloadBasedir (void);
const char	*FS_DownloadBaseGamedir (void);
const char	*FS_DownloadGamedir (void);
void	FS_MountDownloadedPak (const char *packfile);
void	FS_SetServerModStack (const char *stack_list);
void	FS_SetRemoteModActive (qboolean active, qboolean rebuild_now);
qboolean	FS_CrashTeamArmsPackAvailable (void);
qboolean	FS_CrashTeamArmsActive (void);
int			FS_CrashWeaponArmsGroup (const char *mname);
qboolean	FS_CrashWeaponUsesTeamArms (const char *mname);
qboolean	FS_CrashWeaponIsCustom (const char *mname);
qboolean	FS_CrashGmanPackAvailable (void);
qboolean	FS_CrashGmanActive (void);
void	FS_SyncCrashOptionalPacks (void);
qboolean	FS_DownloadFileExists (const char *filename);
const char	*FS_GamedirProblem (const char *dir);	// why dir cannot be the game directory (a path, control characters, a leading dot or trailing dot or space, a Windows device name, too long), NULL when it can
char	*FS_Gamedir (void);
const char	*FS_ReadGamedir (void);
extern qboolean fs_exec_autoexec_as_stufftext;
extern qboolean fs_mod_autoexec_active;
qboolean	FS_MarkDownloadedPak (const char *path);	// a pak that arrived by download: its files are filtered by FS_DownloadAllowed when it is mounted (false: not marked)
qboolean	FS_NameInGame (const char *name);	// a name from a command that stays in the game folders (no "..", ":" or leading slash); prints why when not
qboolean	FS_NameInGameUnder (const char *prefix, const char *name);	// the same for a name read under a folder (prefix, with its slash): ".." is allowed while the joined name stays in the game folders
qboolean	FS_DownloadAllowed (const char *name);	// the type of file the game downloads (not a program library, script or the like); client and server both check it
extern	qboolean	fs_gamedir_changed;	// the game directory has changed since the game started: config.cfg is no longer written (the menus say so)
char	*FS_BaseGamedir (void);		// where files for main are written
int		FS_FileGamedir (char *filename);	// game directory rank of the file, -1 if absent
qboolean	FS_HasFiles (char *dir, char *ext);	// a file DIR*EXT exists in some game directory (loose or .pak)
char	*FS_NextPath (char *prevpath);
char	**FS_ListSubdirs (const char *relpath, int *numdirs);
char	**FS_ListFilesAll (const char *reldir, const char *prefix, const char *ext, int *numfiles);
qboolean FS_ReadBspMeta (const char *bspname, char *out_title, int title_size, int *out_flags);
qboolean FS_ReadBspMetaEx (const char *bspname, char *out_title, int title_size, int *out_flags, unsigned int *out_mtime);
qboolean FS_StatBsp (const char *bspname, unsigned int *out_size, unsigned int *out_mtime);
void	FS_ExecAutoexec (void);
extern	cvar_t	*fs_basedir;	// the folder the game directories are in
extern	int		file_from_pak;	// the last file FS_FOpenFile found was in a PAK
char	**FS_ListFiles (char *findname, int *numfiles, unsigned musthave, unsigned canthave);

int		FS_FOpenFile (char *filename, FILE **file, int warn);
void	FS_FCloseFile (FILE *f);
int		FS_filelength (FILE *f);
// note: this can't be called from another DLL, due to MS libc issues

int		FS_LoadFile (char *path, void **buffer);
// a null buffer will just return the file length without loading
// a -1 length is not present
int		FS_LoadExecFile (char *path, void **buffer, qboolean *fromserver);	// the file exec reads; *fromserver: from a downloaded pak, run as server text
int		FS_LoadFileThread (char *path, void **buffer);	// FS_LoadFile for the sound loader thread: malloc'ed, silent
void	S_AsyncWait (void);	// client/snd_async.c: waits until the sound loader thread is idle (it reads the search path)

void	FS_Read (void *buffer, int len, FILE *f);
// properly handles partial reads

void	FS_FreeFile (void *buffer);

void	FS_CreatePath (char *path);

/*
FS_fopen, FS_rename and FS_remove take paths the engine names in the file system (a game directory, the folder
FS_Gamedir gives, a log). A '\' in the path is a '/', and below the folders the game directories are in (basedir,
cddir, the home folder) and in a relative path, names are matched without regard to case, as Windows matches them.
FS_fopen opens a path to read as given and, when that fails, with the names on disk (FS_CasePath) if they differ;
other modes, FS_rename and FS_remove use the names on disk.
FS_CasePath changes path in place to the names on disk, as far as they exist, and says whether the whole path exists.
On Windows only a basedir or cddir at its start takes that cvar's spelling, and it returns true.
*/
FILE	*FS_fopen (const char *path, const char *mode);
int		FS_rename (const char *from, const char *to);
int		FS_remove (const char *path);
qboolean	FS_CasePath (char *path);


/*
==============================================================

MISC

==============================================================
*/


#define	ERR_FATAL	0		// exit the entire game with a popup window
#define	ERR_DROP	1		// print to console and disconnect from game
#define	ERR_QUIT	2		// not an error, just a normal exit

#define	EXEC_NOW	0		// don't return until completed
#define	EXEC_INSERT	1		// insert at current position, but don't run yet
#define	EXEC_APPEND	2		// add to end of the command buffer

#define	PRINT_ALL		0
#define PRINT_DEVELOPER	1	// only print when "developer 1"

void		Com_BeginRedirect (int target, char *buffer, int buffersize, void (*flush));
void		Com_EndRedirect (void);
void 		Com_Printf (char *fmt, ...) KP_PRINTF (1, 2);
void 		Com_DPrintf (char *fmt, ...) KP_PRINTF (1, 2);
void		Com_PrintfEx (int area, int level, int flags, char *fmt, ...) KP_PRINTF (4, 5);	// a print with its log area and level (kplog.h)
void		Com_PrintText (int area, int level, int flags, char *msg);
int			Com_PrintLevel (const char *msg);		// a plain print's level, guessed from its text
// what the server half of a map load did (sv_init.c fills it); the client's one map.load event carries it
// when it loads the map this process's server spawned (cl_view.c): one wide event per thing that happened.
typedef struct
{
	char		map[64];
	const char	*kind;					// game, cinematic, demo, pic
	int			savegame;
	double		t_begin, t_end;			// KPLog_Time
	int			collision_ms, entities_ms, brush_models, edicts;
	unsigned	warn0, err0;			// KPLog_Count at the start
	int			valid;
} sv_loadinfo_t;
extern sv_loadinfo_t	sv_loadinfo;

// the perf area's window events (kpperf.c)
extern int		perf_on;					// perf windows are being collected this frame
extern double	perf_game_s, perf_ref_s;	// this frame's game / renderer seconds, added by sv_main.c / cl_main.c while perf_on
void		Perf_Init (void);
void		Perf_Reset (void);				// a fresh window (cl_view.c after a map load)
void		Perf_FrameStart (void);
void		Perf_FrameParts (double sv, double cl);
extern double	perf_real_ms, perf_clock_ms;	// cl_main.c, frames of a running game at the real clock: their time by the performance counter, and by the client's clock
extern double	perf_cmd_real_ms, perf_cmd_ms;	// the same for the frames that send commands, and the time the commands cover
void		Perf_Present (double ms);		// the screen's buffer swap is over (cl_scrn.c); ms: a performance counter time
// the message pumps' time (microseconds) and the window messages seen, as running totals since the start (sys_win.c,
// vid_dll.c); the frame trace and the perf window take their own differences
extern double	perf_pump_us, perf_pump2_us;	// the main loop's pump; the pumps inside a frame (Sys_SendKeyEvents), timed only while the trace or the perf window runs
extern unsigned	perf_msgs, perf_msgs_raw, perf_msgs_move, perf_msgs_key;	// dispatched by the pumps; WM_INPUT; WM_MOUSEMOVE; key and character messages

void		Com_PrintfArea (int area, char *fmt, ...) KP_PRINTF (2, 3);		// Com_Printf in an area (level from the text)
void		Com_DPrintfArea (int area, char *fmt, ...) KP_PRINTF (2, 3);		// Com_DPrintf in an area

// a source file that defines KPLOG_AREA (before its first #include) prints in that log area: its plain
// Com_Printf / Com_DPrintf calls become the ...Area versions. common.c does not define it (it defines the functions).
#ifdef KPLOG_AREA
#define Com_Printf(...)		Com_PrintfArea (KPLOG_AREA, __VA_ARGS__)
#define Com_DPrintf(...)	Com_DPrintfArea (KPLOG_AREA, __VA_ARGS__)
#endif
_Noreturn void	Com_Error (int code, char *fmt, ...) KP_PRINTF (2, 3);
extern const char	*com_drop_reason;	// why the client is dropped (client.disconnect); see Com_Error
extern char			com_drop_msg[256];	// the last Com_Error message
void 		Com_Quit (void);

int			Com_ServerState (void);		// this should have just been a cvar...
int			Com_VersionNumber (void);	// major * 100 + minor of KP_RELEASE: 122 for "1.22.x"
const char	*Com_VersionString (void);	// the same as text: "1.22"
void		Com_SetServerState (int state);

unsigned	Com_BlockChecksum (void *buffer, int length);
byte		COM_BlockSequenceCRCByte (byte *base, int length, int sequence, int challenge);

float	frand(void);	// 0 ti 1
float	crand(void);	// -1 to 1

extern	cvar_t	*developer;
extern	cvar_t	*verbose;		// Kingpin: with developer, enables Com_Dprintf output
extern	cvar_t	*dedicated;
extern	cvar_t	*timescale;		// common.c
extern	cvar_t	*allow_download;		// sv_main.c: what the server sends, and what a client asks for
extern	cvar_t	*allow_download_players;
extern	cvar_t	*allow_download_models;
extern	cvar_t	*allow_download_sounds;
extern	cvar_t	*allow_download_maps;
extern	cvar_t	*fixedtime;
extern	cvar_t	*deathmatch;	// Qcommon_Init Cvar_Get
extern	cvar_t	*fs_gamedirvar;	// files.c, Cvar_Get("game")
extern	cvar_t	*host_speeds;
extern	cvar_t	*log_stats;
extern	cvar_t	*kp_extlimits_world;
extern	cvar_t	*kp_extlimits_game;
extern	cvar_t	*kp_zfar;

extern	FILE *log_stats_file;

// host_speeds times
extern	int		time_before_game;
extern	int		time_after_game;
extern	int		time_before_ref;
extern	int		time_after_ref;

void Z_Free (void *ptr);
void *Z_Malloc (int size);			// returns 0 filled memory
void *Z_TagMalloc (int size, int tag);
void Z_FreeTags (int tag);

void Qcommon_Init (int argc, char **argv);
void Qcommon_Frame (int msec);
void Qcommon_Shutdown (void);

#define NUMVERTEXNORMALS	162
extern	vec3_t	bytedirs[NUMVERTEXNORMALS];

// this is in the client code, but can be used for debugging from server
void SCR_DebugGraph (float value, int color);


/*
==============================================================

NON-PORTABLE SYSTEM SERVICES

==============================================================
*/

void	Sys_Init (void);
void	Sys_StopCompatThreads (const char *when);	// ends Windows' Alt+Tab-blocking compatibility thread (win32)

void	Sys_AppActivate (void);
qboolean	Sys_IsMinimized (void);

struct game_import_s;
struct game_export_s;

void	Sys_UnloadGame (void);
struct game_export_s	*Sys_GetGameAPI (struct game_import_s *parms);
void	*Sys_GetGameAPIEx (void *parms, qboolean *found_ex);
// loads the game dll and calls the api init function

char	*Sys_ConsoleInput (void);
qboolean	Sys_CasePath (char *path, int keep);	// FS_CasePath's work after the first keep characters (-1: none)
const char	*Sys_HomeDir (void);	// the folder for the player's own files (~/.kingpin), "" when there is none
const char	*Sys_LogDir (void);		// the folder of the log file and of crash/
void		Sys_SetLogDir (const char *dir);	// anchor Sys_LogDir (e.g. to kp_writedir) before log/crash I/O
void	Sys_ConsoleOutput (char *string);
void	Sys_SendKeyEvents (void);
_Noreturn void	Sys_Error (char *error, ...) KP_PRINTF (1, 2);
void	Sys_CrashReport (const char *why, void *exception_pointers);	// (sys_crash.c): log ring (+ minidump) to crash/
void	Sys_InstallCrashHandler (void);		// (sys_crash.c): the unhandled-exception filter
#ifdef _WIN32
void	Sys_SetCrashUnlockHook (void (*fn)(void));
void	Sys_CrashUnlockDisplay (void);
#endif
void	Sys_Quit (void);
char	*Sys_GetClipboardData( void );
qboolean	Sys_FileExists (const char *path);	// path names a file or a directory
FILE	*Sys_FOpenShared (const char *path, const char *mode);	// fopen that lets other programs read the file meanwhile (Windows: not write it)
void	Sys_RandomBytes (void *buffer, size_t size);	// fills buffer from the system's random source
void	Sys_CopyProtect (void);
void	WIN_EnableAltTab (void);	// win32/win_focus.c; Com_Error calls it unless win_allowalttab is set
extern	cvar_t	*win_allowalttab;	// the options menu's Alt+Tab setting (win32/win_focus.c, unix/sys_unix.c)
extern	unsigned	sys_frame_time;	// the time of the message pump's latest pass, in milliseconds

/*
==============================================================

CLIENT / SERVER SYSTEMS

==============================================================
*/

extern qboolean cl_config_loaded;
extern qboolean cl_config_exec_failed;

void CL_Init (void);
void CL_WriteConfiguration (void);	// config.cfg of the game directory the game started with
void CL_GamedirChange (void);		// before FS_SetGamedir changes the search path
void CL_SearchPathsChanged (void);	// after search path rebuild / pack mount (clears meta & neg caches)
void CL_Drop (void);
void CL_Shutdown (void);
void CL_Frame (int msec);
void CL_ReadPackets (void);
void Con_Print (char *text);
void SCR_BeginLoadingPlaque (void);
void SCR_EndLoadingPlaque (void);
void SCR_UpdateScreen (void);
void Key_Init (void);
void CDAudio_Stop (void);
extern	int	scr_stoprender;	// set by PF_StopRender, cleared by SCR_EndLoadingPlaque; SCR_UpdateScreen then draws the loading plaque
void Con_LogLevelsChanged (void);			// con_loglevel changed; redraw the text from the log ring
int CL_LogFields (char *buf, int size);		// the client's logfmt fields for the startup event
qboolean CL_DownloadActive (void);		// cl_parse.c: a download is running (the frame loop is then not paced)
float CL_FrameRateLimit (void);			// the frame rate the main loop paces at (sys_win.c); 0 = no limit
extern	cvar_t	*cl_maxfps;

// the frame trace (cl_main.c), marked by the main loop, the server and the platform layer
extern	int		cl_lag_on;				// the trace is recording
extern	double	cl_lag_game_ms;			// the game's time in this frame, added by SV_Frame
double CL_LagMs (void);					// the trace's clock: the performance counter in milliseconds
void CL_LagEvent (const char *kind, const char *name, double ms);	// a mark in the trace
void CL_LagFrameBegin (int msec);
void CL_LagMarkSv (void);
void CL_LagFrameEnd (void);
void CL_LagDump (const char *why);

// the "+activate" / "-activate" button (cl_input.c); the server's user commands press it for the listen server's client
struct kbutton_s;
extern	struct kbutton_s	in_activate;
void KeyDown (struct kbutton_s *b);
void KeyUp (struct kbutton_s *b);

void SV_Init (void);
void SV_Shutdown (char *finalmsg, qboolean reconnect);
void SV_Frame (int msec);
qboolean PF_inPVS (vec3_t p1, vec3_t p2);	// sv_game.c: the game's inPVS, also used by the client's light flares
qboolean SV_CopyConfigstrings (char dest[MAX_CONFIGSTRINGS][MAX_QPATH]);	// the local server's table into the client's; false when no server runs

// playing a demo back (server/sv_demo.c, client/cl_demoplay.c)
qboolean	SV_DemoPlaying (void);			// the server is playing a demo file
float		SV_DemoSpeed (void);			// 1 normal, 0 stopped (1 when no demo plays)
float		SV_DemoTimeScale (void);		// by what the main loop's time runs for it
void		SV_DemoSetSpeed (float speed);
void		SV_DemoStep (void);				// plays one message and stops
qboolean	SV_DemoStopped (void);			// stopped, or about to step
qboolean	SV_DemoRewinding (void);		// being read up to an earlier frame
int			SV_DemoFrames (void);			// messages played since the demo began
int			SV_DemoFrameMsec (void);		// the time a message covers
void		SV_DemoSetFrameMsec (int msec);
int			SV_DemoPercent (void);			// how far into the file
void		SV_DemoMark (int sequence);		// "precache" arrived in that packet: the demo's frames begin after it
int			SV_DemoRewindStart (int back);	// goes back that many messages; returns the count to send up to (0: none)
void		SV_DemoRewindEnd (void);
void		SV_DemoRestart (void);
void		SV_SendClientMessages (void);

