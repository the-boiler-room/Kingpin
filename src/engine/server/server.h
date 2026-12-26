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
// server.h


//define	PARANOID			// speed sapping error checking

#include "../qcommon/qcommon.h"
#include "../game/game.h"

//=============================================================================

#define	MAX_MASTERS	8				// max recipients for heartbeat packets

typedef enum {
	ss_dead,			// no map loaded
	ss_loading,			// spawning level edicts
	ss_game,			// actively running
	ss_cinematic,
	ss_demo,
	ss_pic
} server_state_t;
// some qc commands are only valid before the server has finished
// initializing (precache commands, static sounds / objects, etc)

/* Quake II 3.19's server_t, with Kingpin's object-bounds cache at the end */
typedef struct
{
	server_state_t	state;			// precache commands are only valid during load

	qboolean	attractloop;		// running cinematics and demos for the local system only
	qboolean	loadgame;			// client begins should reuse existing entity

	unsigned	time;				// always sv.framenum * 100 msec
	int			framenum;

	char		name[MAX_QPATH];			// map name, or cinematic name
	struct cmodel_s		**models;

	char		(*configstrings)[MAX_QPATH];
	entity_state_t	*baselines;

	// the multicast buffer is used to send a message to a set of clients
	// it is only used to marshall data until SV_Multicast is called
	sizebuf_t	multicast;
	byte		*multicast_buf;

	// demo server information
	FILE		*demofile;
	qboolean	timedemo;		// don't time sync

	// Kingpin addition: PF_GetObjectBounds keeps its MDX object-bounds cache here (allocated per-server in SV_SpawnServer).
	char		(*objectbounds_names)[MAX_QPATH];
	int			(*objectbounds_index)[8];
	int			num_objectbounds_cached;			// PF_ClearObjectBoundsCached zeroes it
	qboolean	*objectbounds_refused;			// the file is missing or damaged; the part is left as it is (dynamically sized for extended limits)

	// kpded2's download list (SV_ImageIndex, only for a game that set g_features): files the game named with imageindex, sent to a
	// connecting client in place of the image names so that it downloads them; the image names follow at "begin" (SV_Begin_f)
	char		(*dlnames)[MAX_QPATH];
	int			num_dlnames;

	qboolean	*skins_full;					// SV_SkinIndex refused a skin of this model (dynamically sized for extended limits)

	qboolean	kpx_active;
	kpx_caps_t	kpx_caps;
} server_t;

#define EDICT_NUM(n) ((edict_t *)((byte *)ge->edicts + ge->edict_size*(n)))
#define NUM_FOR_EDICT(e) ( ((byte *)(e)-(byte *)ge->edicts ) / ge->edict_size)


typedef enum
{
	cs_free,		// can be reused for a new connection
	cs_zombie,		// client has been disconnected, but don't reuse
					// connection for a couple seconds
	cs_connected,	// has been assigned to a client_t, but not in game yet
	cs_spawned		// client is fully in game
} sv_clientstate_t;

#define	RESEND_WAIT_MAX			1000	// ms of silence before an unacknowledged reliable datagram is sent again
#define	SPAWN_RESEND_MARGIN		100		// ms the client may take to answer after the round trip: a connecting client runs a frame every 100 ms

// the spawn data a client that sent new is sent (SV_PushSpawn)
typedef enum
{
	spawn_none,
	spawn_configstrings,
	spawn_baselines,
	spawn_images,		// the image names that follow kpded2's download list, sent to a client that sent begin
	spawn_begin			// the last datagram of them is written: it ends in cmd begin
} spawn_stage_t;

#ifndef KPX_MAX_AREABITS
#define KPX_MAX_AREABITS		64		/* up to 512 areas (Protocol 33); Protocol 32 clamps to MAX_MAP_AREAS/8 (32) */
#endif

/* as Quake II 3.19 */
typedef struct
{
	int					areabytes;
	byte				areabits[KPX_MAX_AREABITS];		// portalarea visibility bits
	player_state_t		ps;
	int					num_entities;
	int					first_entity;		// into the circular sv_packet_entities[]
	int					senttime;			// for ping calculations
	int					kpx_pm_origin[3];
	int					kpx_pm_velocity[3];
} client_frame_t;

#define	LATENCY_COUNTS	16
#define	RATE_MESSAGES	10

/* Quake II 3.19's client_t; Kingpin adds client_version before surpressCount and one int before lastmessage */
typedef struct client_s
{
	sv_clientstate_t	state;

	char			userinfo[MAX_INFO_STRING];		// name, etc

	int				lastframe;			// for delta compression
	usercmd_t		lastcmd;			// for filling in big drops

	int				commandMsec;		// every seconds this is reset, if user
										// commands exhaust it, assume time cheating

	int				frame_latency[LATENCY_COUNTS];
	int				ping;

	int				message_size[RATE_MESSAGES];	// used to rate drop packets
	int				rate;
	int				client_version;		// userinfo "ver" (Kingpin addition), at least 100; SV_UserinfoChanged

	int				surpressCount;		// number of messages rate suppressed (SV_RateDrop increments it when over rate;
										// SV_WriteFrameToClient writes it as a byte and clears it)
	edict_t			*edict;				// EDICT_NUM(clientnum+1)
	char			name[32];			// extracted from userinfo, high bits masked
	int				messagelevel;		// for filtering printed messages

	// The datagram is written to by sound calls, prints, temp ents, etc.
	// It can be harmlessly overflowed.
	sizebuf_t		datagram;
	byte			*datagram_buf;
	int				protocol;

	client_frame_t	frames[UPDATE_BACKUP];	// updates can be delta'd from here

	byte			*download;			// file being downloaded
	int				downloadsize;		// total bytes (can't use EOF because of paks)
	int				downloadcount;		// bytes sent

	int				downloadid;	// Kingpin: the id the client gave this download, sent back with every chunk
	int				lastmessage;		// sv.framenum when packet was last received
	int				lastconnect;

	int				challenge;			// challenge of this user, randomly generated

	netchan_t		netchan;
	qboolean		compress;			// connect word "cmp=1" (kpded2): the spawn data may go in an svc_cpacket
	qboolean		snapfix;			// connect word "snp" (kpded2): positions are rounded to the nearest eighth, as this client predicts
	qboolean		vote_proto;			// connect word "vote=1": client supports KPX "\x7fp" vote messages
	qboolean		vote_mapcat;		// connect word "vmapcat=1" or "vmaps 2": client has baked map catalog & delta wire support
	qboolean		kpx_opts_proto;		// connect word "kpxopts=1": client supports KPX "\x7fp" option sync & visual commands
	qboolean		kpx_capable;		// connect word "kpx=1" or PROTOCOL_KPX: client can upgrade to PROTOCOL_KPX on KPX maps
	qboolean		kpx_advertised;		// one-time KPX upgrade notice already sent to this legacy client
	int				vote_map_cursor;	// next maplist entry to stream to this client (-1 = idle)
	unsigned int	vote_map_req_hash;	// client's cached maplist CRC32 sent with "\x7fp vmaps 2 <hash>" (0 = none)

	spawn_stage_t	spawn_stage;		// what SV_PushSpawn sends next
	int				spawn_next;			// the next configstring or baseline it sends
	int				spawn_sent;			// curtime when the datagram of spawn data now unacknowledged went out; 0: not timed
	int				spawn_rtt;			// milliseconds from a datagram of spawn data to its acknowledgement, smoothed; 0: not known
} client_t;

// a client can leave the server in one of four ways:
// dropping properly by quiting or disconnecting
// timing out if no valid messages are received for timeout.value seconds
// getting kicked off by the server operator
// a program error, like an overflowed reliable buffer

//=============================================================================

// MAX_CHALLENGES is made large to prevent a denial
// of service attack that could cycle all of them
// out before legitimate users connected
#define	MAX_CHALLENGES	1024

typedef struct
{
	netadr_t	adr;
	int			challenge;
	int			time;
} challenge_t;


/* as Quake II 3.19 */
typedef struct
{
	qboolean	initialized;				// sv_init has completed
	int			realtime;					// always increasing, no clamping, etc

	char		mapcmd[MAX_TOKEN_CHARS];	// ie: *intro.cin+base 

	int			spawncount;					// incremented each server start
											// used to check late spawns

	client_t	*clients;					// [maxclients->value];
	int			num_client_entities;		// maxclients->value*UPDATE_BACKUP*MAX_PACKET_ENTITIES
	int			next_client_entities;		// next client_entity to use
	entity_state_t	*client_entities;		// [num_client_entities]

	int			last_heartbeat;

	challenge_t	challenges[MAX_CHALLENGES];	// to prevent invalid IPs from connecting

	// serverrecord values
	FILE		*demofile;
	sizebuf_t	demo_multicast;
	byte		demo_multicast_buf[16384];
	// KPX Layer B (GetGameAPIEx v4)
	qboolean	kpx_game_ex;
	int			kpx_client_pmove_ex_offset;
	kpx_caps_t	kpx_caps;
	kpx_game_limits_t kpx_ext_limits;
	void		(*kpx_set_level_mode) (qboolean kpx_level_active, const kpx_game_limits_t *limits);

	int			game_features;			// kpded2's game-feature extensions the game DLL asked for (g_features AND SV_FEATURES)
} server_static_t;

/*
kpded2's game-feature extensions: a game DLL reads sv_features (the bits a server has) and sets g_features (cvar_forceset, in its Init) to
the bits it uses. The numbers are kpded2's. A game that sets a bit promises the gclient_s fields below directly after ping; game/game.h is
the interface of the original game DLL and does not list them, so the server reads them through this view, and only under the bit.
*/
#define GMF_CLIENTPOV				1		// gclient_s.pov: the client index whose eyes this client looks through; that player's model is hidden from it
#define GMF_WANT_ALL_DISCONNECTS	8		// ClientDisconnect also for clients that never entered the game (or were between levels)
#define GMF_CLIENTTEAM				0x100	// gclient_s.team: the player's team, in the server browser's player list
#define GMF_CLIENTNOENTS			0x200	// gclient_s.noents: send this client no entities (and no positioned sounds or effects)
#define SV_FEATURES		(GMF_CLIENTPOV | GMF_WANT_ALL_DISCONNECTS | GMF_CLIENTTEAM | GMF_CLIENTNOENTS)

typedef struct
{
	struct gclient_s	base;
	int				pov;				// GMF_CLIENTPOV: client index, -1 none
	int				team;				// GMF_CLIENTTEAM
	qboolean		noents;				// GMF_CLIENTNOENTS
} sv_gclient_ext_t;
#define SV_GCLIENT_EXT(ent)	((sv_gclient_ext_t *)(ent)->client)

//=============================================================================

extern	netadr_t	net_from;
extern	sizebuf_t	net_message;

extern	netadr_t	master_adr[MAX_MASTERS];	// address of the master server

extern	server_static_t	svs;				// persistant server info
extern	server_t		sv;					// local server

extern	cvar_t		*sv_paused;
extern	cvar_t		*sv_timedemo;
extern	cvar_t		*maxclients;
extern	cvar_t		*sv_noreload;			// don't reload level state when reentering
extern	cvar_t		*sv_airaccelerate;		// don't reload level state when reentering
											// development tool
extern	cvar_t		*sv_enforcetime;

// Kingpin additions (created in SV_Init)
extern	cvar_t		*g_vehicle_test;
extern	cvar_t		*net_origin_offset;
extern	cvar_t		*voice_test;
extern	cvar_t		*sv_features;			// kpded2's game-feature extensions: what this server has (read only)
extern	cvar_t		*g_features;			// set by the game DLL: what it uses
extern	cvar_t		*g_idle;				// set to 1 by the game DLL: suspend the game while the server is empty
extern	cvar_t		*sv_compress;			// 1: the spawn data of a client that sent "cmp=1" is compressed
extern	cvar_t		*sv_snap_nearest;		// 1: positions of clients that sent "snp" are rounded to the nearest eighth
extern	cvar_t		*sv_uptime;				// 1: the server's uptime in the server browser replies
extern	cvar_t		*sv_kpx_force;			// 1: force KPX-only protocol on all maps (even standard IBSP maps)
extern	cvar_t		*sv_require_kpx;		// 1: require Full KPX clients at connect time without forcing Protocol 33
extern	cvar_t		*sv_kpx_advertise;		// 1: send one-time KPX upgrade notice to legacy clients joining multiplayer servers

extern	client_t	*sv_client;
extern	edict_t		*sv_player;
extern	char		sv_demopath[MAX_OSPATH];

//===========================================================

//
// sv_main.c
//
void SV_FinalMessage (char *message, qboolean reconnect);
void SV_DropClient (client_t *drop);
void SV_FreeDownload (client_t *cl);
int SV_Rand (void);
void SV_StepClientRand (void);

// sv_gamespy.c: GameSpy reporting (public dedicated servers)
qboolean SV_GameSpyInit (int queryport, char *ip);
void SV_GameSpyFrame (void);
void SV_GameSpyShutdown (void);
void SV_GameSpyBasic (char *out);		// sv_main.c: the key/value text of the GameSpy query sections
void SV_GameSpyInfo (char *out);
void SV_GameSpyRules (char *out);
void SV_GameSpyPlayers (char *out);
extern	cvar_t	*public_server;			// sv_main.c

extern char	index_name[MAX_QPATH];	// scratch copy of the name SV_ModelIndex/SoundIndex/ImageIndex lower-case
int SV_FindIndex (char *name, int start, int max, qboolean create);
int SV_ModelIndex (char *name);
int SV_SkinIndex (int modelindex, char *name);	// Kingpin addition: sv.configstrings[CS_MODELSKINS+modelindex] holds the model's skin names
void SV_CreateBaseline (void);
int SV_SoundIndex (char *name);
int SV_ImageIndex (char *name);

void SV_WriteClientdataToMessage (client_t *client, sizebuf_t *msg);

void SV_ExecuteUserCommand (char *s);
void SV_InitOperatorCommands (void);

void SV_SendServerinfo (client_t *client);
void SV_UserinfoChanged (client_t *cl);


void Master_Heartbeat (void);
void Master_Packet (void);

//
// sv_init.c
//
void SV_InitGame (qboolean nogame);
void SV_Map (qboolean attractloop, char *levelstring, qboolean loadgame);
void SV_FreeLevelBuffers (void);
void SV_AllocLevelBuffers (qboolean kpx_active);
void SV_CleanupClientKPX (client_t *cl);
void SV_GetClientPmoveEx (const edict_t *ent, int out_origin[3], int out_velocity[3]);


//
// sv_phys.c
//
void SV_PrepWorldFrame (void);

//
// sv_send.c
//
typedef enum {RD_NONE, RD_CLIENT, RD_PACKET} redirect_t;
#define	SV_OUTPUTBUF_LENGTH	(MAX_MSGLEN - 16)

// the room the command that ends a datagram of spawn data takes: its svc_stufftext and its longest text
#define	SPAWN_CLOSE			(1 + (int)sizeof("precache -2147483648\n"))
// the longest configstring that fits an empty reliable message beside that command, with svc_configstring, a 2-byte
// index and the NUL
#define	SV_MAX_CONFIGSTRING	(MAX_MSGLEN - 16 - SPAWN_CLOSE - 4)

extern	char	sv_outputbuf[SV_OUTPUTBUF_LENGTH];

void SV_FlushRedirect (int sv_redirected, char *outputbuf);

void SV_DemoCompleted (void);

// sv_demo.c
void SV_DemoInit (void);
void SV_DemoBegin (int length);
qboolean SV_DemoHold (void);
void SV_DemoCount (void);
int SV_DemoFramesDue (void);
qboolean SV_DemoWait (void);

void SV_Multicast (vec3_t origin, multicast_t to);
void SV_StartSound (vec3_t origin, edict_t *entity, int channel,
					int soundindex, float volume,
					float attenuation, float timeofs);
void SV_ClientPrintf (client_t *cl, int level, char *fmt, ...) KP_PRINTF (3, 4);
void SV_BroadcastPrintf (int level, char *fmt, ...) KP_PRINTF (2, 3);
void SV_BroadcastCommand (char *fmt, ...) KP_PRINTF (1, 2);
qboolean SV_IsKPXPatchMsg (const byte *data, int len);
qboolean SV_ClientAcceptsKPXPatch (const client_t *cl);
void SV_SendKPXOptionsToClient (client_t *cl);
void SV_CheckKPXOptionsSync (void);
void SV_ItemTimers_Reset (void);
void SV_ItemTimers_RunFrame (void);
void SV_ItemTimers_SyncClient (client_t *cl);

//
// sv_user.c
//
void SV_Nextserver (void);
void SV_ExecuteClientMessage (client_t *cl);
void SV_PushSpawn (client_t *cl);
int  SV_ResendWait (const client_t *cl);		// milliseconds without a datagram after which an unacknowledged reliable datagram is sent again

// sv_deflate.c
int SV_Deflate (const byte *in, int inlen, byte *out, int outmax);

//
// sv_ccmds.c
//
void SV_ReadLevelFile (void);
void SV_Status_f (void);
void SV_KickBan_f (void);	// "kickban"
void SV_AutoRecordOnMapStart (void);
void SV_AutoRecordCheckHumans (void);

//
// sv_ents.c
//
void SV_WriteFrameToClient (client_t *client, sizebuf_t *msg);
void SV_RecordDemoMessage (void);
void SV_BuildClientFrame (client_t *client);


void SV_Error (char *error, ...) KP_PRINTF (1, 2);

//
// sv_game.c
//
extern	game_export_t	*ge;

void SV_InitGameProgs (qboolean nogame);
qboolean SV_GameLoaded (void);
void SV_ShutdownGameProgs (void);
// game_import_t slots Kingpin added (filled in SV_InitGameProgs)
void PF_GetObjectBounds (char *mdx_filename, model_part_t *model_part);
void PF_ClearObjectBoundsCached (void);
void PF_StopRender (void);
void PF_SaveCurrentGame (void);
void SV_InitEdict (edict_t *e);



//============================================================

//
// high level object sorting to reduce interaction tests
//

void SV_ClearWorld (void);
// called after the world model has been loaded, before linking any entities

void SV_UnlinkEdict (edict_t *ent);
// call before removing an entity, and before trying to move one,
// so it doesn't clip against itself

void SV_LinkEdict (edict_t *ent);
// Needs to be called any time an entity changes origin, mins, maxs,
// or solid.  Automatically unlinks if needed.
// sets ent->v.absmin and ent->v.absmax
// sets ent->leafnums[] for pvs determination even if the entity
// is not solid

int SV_AreaEdicts (vec3_t mins, vec3_t maxs, edict_t **list, int maxcount, int areatype);
// fills in a table of edict pointers with edicts that have bounding boxes
// that intersect the given area.  It is possible for a non-axial bmodel
// to be returned that doesn't actually intersect the area on an exact
// test.
// returns the number of pointers filled in
// ??? does this always return the world?

//===================================================================

//
// functions that interact with everything apropriate
//
int SV_PointContents (vec3_t p);
// returns the CONTENTS_* value from the world at the given point.
// Quake 2 extends this to also check entities, to allow moving liquids


trace_t SV_Trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, edict_t *passedict, int contentmask);
// mins and maxs are relative

// if the entire move stays in a solid volume, trace.allsolid will be set,
// trace.startsolid will be set, and trace.fraction will be 0

// if the starting point is in a solid, it will be allowed to move out
// to an open area

// passedict is explicitly excluded from clipping checks (normally NULL)

