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
// client.h -- primary header for client

//define	PARANOID			// speed sapping error checking

#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>

#include "ref.h"

#include "vid.h"
#include "screen.h"
#include "sound.h"
#include "input.h"
#include "keys.h"
#include "console.h"
#include "cdaudio.h"

//=============================================================================

#ifndef KPX_MAX_AREABITS
#define KPX_MAX_AREABITS		64		/* up to 512 areas (Protocol 33); Protocol 32 clamps to MAX_MAP_AREAS/8 (32) */
#endif

typedef struct
{
	qboolean		valid;			// cleared if delta parsing was invalid
	int				serverframe;
	int				servertime;		// server time the message is valid for (in msec)
	int				deltaframe;
	byte			areabits[KPX_MAX_AREABITS];		// portalarea visibility bits
	player_state_t	playerstate;
	int				num_entities;
	int				parse_entities;	// non-masked index into cl_parse_entities array
	int				kpx_pm_origin[3];
	int				kpx_pm_velocity[3];
} frame_t;

typedef struct
{
	entity_state_t	baseline;		// delta from this if not from a previous frame
	entity_state_t	current;
	entity_state_t	prev;			// will always be valid, but might just be a copy of current

	int			serverframe;		// if not current, this ent isn't in the frame

	int			trailcount;			// for diminishing grenade trails
	vec3_t		lerp_origin;		// for trails (variable hz)

	int			fly_stoptime;

	// Kingpin additions, after Quake II's fields: a "last effect" record used by an entity effect function, and 12
	// bytes nothing uses.
	int			kp_last_effect_frame;	// compared with serverframe
	vec3_t		kp_last_effect_pos;		// distance-checked against 12.0 units
	byte		kp_ext[12];				// unused
} centity_t;

#if KP_MSVC_X86
_Static_assert (offsetof (centity_t, trailcount) == 0x9F4, "centity_trailcount_offset");
_Static_assert (sizeof (centity_t) == 0xA24, "centity_size");
#endif

#define MAX_CLIENTWEAPONMODELS		16		// Kingpin 1.21: 16 (Quake II 3.19: 20)
#define DEFAULT_PLAYER_SKINS		"018 016 010"	// the head, body and legs skin numbers of the default player
#define CL_EXTRAS_GROUPS		4
#define CL_EXTRAS_MAX_ITEMS		35		// base-36 single char: '1'..'9' (1..9), 'a'..'z' (10..35)
#define CL_EXTRAS_SLOTS			(CL_EXTRAS_MAX_ITEMS + 1)	// slot 0 = "none", slots 1..35 = items
#define CL_EXTRAS_NAME_LEN		32

typedef struct
{
	qboolean	active;
	qboolean	hide;
	float		scale;
	float		pitch;
	vec3_t		offset;
	vec3_t		pivot;
} cl_extra_fit_t;

typedef struct
{
	qboolean	has_group[CL_EXTRAS_GROUPS];
	char		titles[CL_EXTRAS_GROUPS][CL_EXTRAS_NAME_LEN];
	char		items[CL_EXTRAS_GROUPS][CL_EXTRAS_MAX_ITEMS][CL_EXTRAS_NAME_LEN];
} cl_extras_list_t;

/* Kingpin clientinfo_t: CL_LoadClientinfo fills name, icon / iconname, model[] / skin[] (CL_LoadClientModelParts /
   CL_LoadClientSkins) and clears weaponmodel[]. There is no 'cinfo' copy in Kingpin. */
typedef struct
{
	char	name[MAX_QPATH];
	struct image_s	*icon;				// re.RegisterPic(iconname)
	char	iconname[MAX_QPATH];
	struct model_s	*model[MAX_MODEL_PARTS];
	struct image_s	*skin[MAX_MODEL_PARTS];
	struct model_s	*weaponmodel[MAX_CLIENTWEAPONMODELS];
	char			extra_dir[MAX_QPATH];
	char			extra_head[CL_EXTRAS_NAME_LEN];
	char			extra_name[CL_EXTRAS_GROUPS][CL_EXTRAS_NAME_LEN];
	cl_extra_fit_t	extra_fit[CL_EXTRAS_GROUPS];
	qboolean		extra_is_bandana[CL_EXTRAS_GROUPS];
	struct image_s	*extra_team_skin[CL_EXTRAS_GROUPS][2];
} clientinfo_t;
/* the Q2 weaponmodel[] list is gone: Kingpin weapons are MDX model parts (player_state_t.model_parts) */

extern char cl_weaponmodels[MAX_CLIENTWEAPONMODELS][MAX_QPATH];
extern int num_cl_weaponmodels;

#define	CMD_BACKUP		256	// Wave 2 B2: 256-slot local cmd ring (3.07s @ 83 pps, 2.05s @ 125 pps)

#define	CENT_HIST_SIZE	4

typedef struct
{
	int				serverframe;
	int				servertime;
	unsigned short	reset_gen;
	vec3_t			origin;
	vec3_t			angles;
	int				frame;
	float			scale;
} cent_hist_t;

typedef struct
{
	cent_hist_t		slots[CENT_HIST_SIZE];
	byte			head;
	byte			count;
	unsigned short	reset_gen;
	int				last_serverframe;
} cent_hist_ring_t;

//
// the client_state_t structure is wiped completely at every
// server map change
//
// Kingpin: as Quake II's, but for clientinfo_t and the vec3 at the end.
typedef struct
{
	int			timeoutcount;

	int			timedemo_frames;
	int			timedemo_start;

	qboolean	refresh_prepped;	// false if on new level or new ref dll
	qboolean	sound_prepped;		// ambient sounds can start
	qboolean	force_refdef;		// vid has changed, so we can't use a paused refdef

	int			parse_entities;		// index (not anded off) into cl_parse_entities[]

	usercmd_t	cmd;
	usercmd_t	cmds[CMD_BACKUP];	// each mesage will send several old cmds
	int			cmd_time[CMD_BACKUP];	// time sent, for calculating pings
	short		predicted_origins[CMD_BACKUP][3];	// for debug comparing against server
	int			predicted_origins32[CMD_BACKUP][3];

	float		predicted_step;				// for stair up smoothing
	unsigned	predicted_step_time;

	vec3_t		predicted_origin;	// generated by CL_PredictMovement
	vec3_t		predicted_angles;
	vec3_t		prediction_error;

	frame_t		frame;				// received from server
	int			surpressCount;		// number of messages rate supressed
	frame_t		frames[KPX_UPDATE_BACKUP_MAX];

	// Wave 2 B2: monotonic per-command sequence & packet-to-cmd map (for multi-cmd clc_move_ext bundling)
	unsigned int	cmd_seq;
	unsigned int	first_cmd_seq;
	unsigned int	cmds_sent_on_map;
	unsigned int	pkt_newest_cmd_seq[CMD_BACKUP];
	int				pkt_seq_tag[CMD_BACKUP];
	unsigned int	last_acked_cmd_seq;
	qboolean		has_acked_cmd_seq;

	// the client maintains its own idea of view angles, which are
	// sent to the server each frame.  It is cleared to 0 upon entering each level.
	// the server sends a delta each frame which is added to the locally
	// tracked view angles to account for standing on rotating objects,
	// and teleport direction changes
	vec3_t		viewangles;

	int			time;			// this is the time value that the client
								// is rendering at.  always <= cls.realtime
	float		lerpfrac;		// between oldframe and frame

	refdef_t	refdef;

	vec3_t		v_forward, v_right, v_up;	// set when refdef.angles is set

	//
	// transient data from server
	//
	char		layout[KPX_MAX_LAYOUT];		// general 2D overlay
	int			inventory[MAX_ITEMS];

	//
	// non-gameserver infornamtion
	// FIXME: move this cinematic stuff into the cin_t structure
	FILE		*cinematic_file;
	int			cinematictime;		// cls.realtime for first cinematic frame
	int			cinematicframe;
	char		cinematicpalette[768];
	qboolean	cinematicpalette_active;

	//
	// server state information
	//
	qboolean	attractloop;		// running the attract loop, any key will menu
	int			servercount;	// server identification for prespawns
	char		gamedir[MAX_QPATH];
	int			playernum;

	kpx_caps_t	kpx_caps;
	char		(*configstrings)[MAX_QPATH];

	//
	// locally derived information from server state
	//
	struct model_s	**model_draw;
	qboolean		*model_missing;		// the renderer could not load model_draw[i]: not asked again until it is refilled
	struct cmodel_s	**model_clip;

	struct sfx_s	**sound_precache;
	struct image_s	**image_precache;

	clientinfo_t	*clientinfo;
	clientinfo_t	baseclientinfo;

	// Kingpin addition: CL_PredictMovement writes it from the pmove result when pm_type is PM_HOVERCAR_GROUND or
	// PM_BIKE.
	vec3_t		kp_vehicle_vec;

	// KPX Crash kick air-control lock ("\x7Fp ckicklock <0|1>"): zero airborne WASD/jump in CL_PredictMovement
	// until landing (after leaving ground), death/non-PM_NORMAL, server unlock, or CL_ClearState.
	qboolean	kpx_kick_airlock;
	qboolean	kpx_kick_airlock_airborne;
} client_state_t;

extern	client_state_t	cl;
extern	unsigned		cl_model_clip_gen;

static __inline int CL_MAX_EDICTS (void) { return cl.kpx_caps.max_edicts ? (int)cl.kpx_caps.max_edicts : MAX_EDICTS; }
static __inline int CL_MAX_MODELS (void) { return cl.kpx_caps.max_models ? (int)cl.kpx_caps.max_models : MAX_MODELS; }
static __inline int CL_MAX_SOUNDS (void) { return cl.kpx_caps.max_sounds ? (int)cl.kpx_caps.max_sounds : MAX_SOUNDS; }
static __inline int CL_MAX_IMAGES (void) { return cl.kpx_caps.max_images ? (int)cl.kpx_caps.max_images : MAX_IMAGES; }
static __inline int CL_MAX_LIGHTFLARES (void) { return cl.kpx_caps.max_lightflares ? (int)cl.kpx_caps.max_lightflares : MAX_LIGHTFLARES; }
static __inline int CL_MAX_JUNIORS (void) { return cl.kpx_caps.max_juniors ? (int)cl.kpx_caps.max_juniors : MAX_JUNIOR_STRINGS; }
static __inline int CL_MAX_CLIENTS (void) { return cl.kpx_caps.max_clients ? (int)cl.kpx_caps.max_clients : MAX_CLIENTS; }
static __inline int CL_MAX_CONFIGSTRINGS (void) { return cl.kpx_caps.max_configstrings ? cl.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS; }

static __inline int CL_CS_MODELS (void) { return cl.kpx_caps.cs_models ? cl.kpx_caps.cs_models : CS_MODELS; }
static __inline int CL_CS_SOUNDS (void) { return cl.kpx_caps.cs_sounds ? cl.kpx_caps.cs_sounds : CS_SOUNDS; }
static __inline int CL_CS_IMAGES (void) { return cl.kpx_caps.cs_images ? cl.kpx_caps.cs_images : CS_IMAGES; }
static __inline int CL_CS_MODELSKINS (void) { return cl.kpx_caps.cs_modelskins ? cl.kpx_caps.cs_modelskins : CS_MODELSKINS; }
static __inline int CL_CS_LIGHTS (void) { return cl.kpx_caps.cs_lights ? cl.kpx_caps.cs_lights : CS_LIGHTS; }
static __inline int CL_CS_ITEMS (void) { return cl.kpx_caps.cs_items ? cl.kpx_caps.cs_items : CS_ITEMS; }
static __inline int CL_CS_PLAYERSKINS (void) { return cl.kpx_caps.cs_playerskins ? cl.kpx_caps.cs_playerskins : CS_PLAYERSKINS; }
static __inline int CL_CS_LIGHTFLARES (void) { return cl.kpx_caps.cs_lightflares ? cl.kpx_caps.cs_lightflares : CS_LIGHTFLARES; }
static __inline int CL_CS_JUNIORS (void) { return cl.kpx_caps.cs_juniors ? cl.kpx_caps.cs_juniors : CS_JUNIORS; }
static __inline int CL_CS_GENERAL (void) { return cl.kpx_caps.cs_general ? cl.kpx_caps.cs_general : CS_GENERAL; }

void CL_AllocStatePools (const kpx_caps_t *caps);
void CL_FreeStatePools (void);
void CL_AnimResize (int max_edicts);
void CL_AnimLerpResize (int max_edicts);
void CL_AnimLerpReset (void);

/*
==================================================================

the client_static_t structure is persistant through an arbitrary number
of server connections

==================================================================
*/

typedef enum {
	ca_uninitialized,
	ca_disconnected, 	// not talking to a server
	ca_connecting,		// sending request packets to the server
	ca_connected,		// netchan_t established, waiting for svc_serverdata
	ca_active			// game views should be displayed
} connstate_t;

typedef enum {
	dl_none,
	dl_model,
	dl_sound,
	dl_skin,
	dl_single
} dltype_t;		// download type

typedef enum {key_game, key_console, key_message, key_menu} keydest_t;

/* Kingpin: Quake II's client_static_t with 7 download fields after downloadpercent */
typedef struct
{
	connstate_t	state;
	keydest_t	key_dest;

	int			framecount;
	int			realtime;			// always increasing, no clamping, etc
	float		frametime;			// seconds since last frame

// screen rendering information
	float		disable_screen;		// showing loading plaque between levels
									// or changing rendering dlls
									// if time gets > 30 seconds ahead, break it
	int			disable_servercount;	// when we receive a frame and cl.servercount
									// > cls.disable_servercount, clear disable_screen

// connection information
	char		servername[MAX_OSPATH];	// name of server from original connect
	float		connect_time;		// for connection retransmits

	int			quakePort;			// a 16 bit value that allows quake servers
									// to work around address translating routers
	netchan_t	netchan;
	int			serverProtocol;		// in case we are doing some kind of version hack

	int			challenge;			// from the server to use for connecting

	FILE		*download;			// file transfer from server
	char		downloadtempname[MAX_OSPATH];
	char		downloadname[MAX_OSPATH];
	int			downloadnumber;
	dltype_t	downloadtype;
	int			downloadpercent;

	// Kingpin addition: 7 fields between downloadpercent and demorecording, used by CL_CheckOrDownloadFile,
	// CL_Download_f, the download progress code and Con_DrawConsole -- extra download state (progress/size/timing).  Fields: dl_nblocks = number of 1 KB blocks (negative while resuming: minus the blocks already on disk), dl_got = malloc'd byte per block (non-zero once received), dl_reqtime = malloc'd int per block (realtime of the last nextdl2 request), dl_data = malloc'd whole-file buffer, dl_written = last block flushed to disk (-1 none), dl_recvd = blocks received, dl_start = realtime at the request (download5 id).
	int			dl_nblocks;
	char		*dl_got;
	int			*dl_reqtime;
	char		*dl_data;
	int			dl_written;
	int			dl_recvd;
	int			dl_start;

// demo recording info must be here, so it isn't cleared on level change
	qboolean	demorecording;
	qboolean	demowaiting;	// don't record until a non-delta message is received
	FILE		*demofile;

	// kpded2's update rate and snap rounding ("\x7Fp fps / upd / snp", cl_xdl.h). Kept for the connection: the server's rate for this
	// client survives map changes, cl does not. CL_ResetServerRate sets the 10 Hz values at every new connection.
	int			sv_fps;				// the server's frames a second ("\x7Fp fps"); 0 = not announced (a 10 Hz server)
	int			update_fps;			// snapshots a second sent to this client ("\x7Fp upd"); 10 until told
	int			frame_msec;			// milliseconds between two snapshots (XDL_UpdateMsec); 100 until told
	qboolean	snapfix;			// "\x7Fp snp": prediction rounds the position to the nearest eighth, as the server does
	qboolean	kpded2_proto;		// kpded2/kpxded2 wire features seen ("\x7Fp dlr/fps/cmp")
	qboolean	pm_rules_explicit;	// server explicitly sent sv_pmove_rules via "\x7Fp opts"
	unsigned	pm_rules_remote;	// explicit remote pm_rules_mask

	// KPX auto-reconnect backoff (Step 6.2)
	qboolean	autoreconnect_active;
	int			autoreconnect_attempt;
	int			autoreconnect_max;
	int			autoreconnect_next_ms;
	int			autoreconnect_banner_ms;

	// KPX Wave 2 negotiated wire extensions & clock dilation
	unsigned int	kpxnet_mask;
	int				kpxnet_dict_id;
	int				update_mask;
	int				clk_dil_ppm;
	int				last_sent_ilrp;
	int				last_ilrp_rt;
} client_static_t;

extern client_static_t	cls;

static __inline int CL_UpdateMask (void)
{
	return (cls.update_mask == (KPX_UPDATE_BACKUP_MAX - 1)) ? (KPX_UPDATE_BACKUP_MAX - 1) : UPDATE_MASK;
}

#define CL_FRAME_SCALE	(1.0 / cls.frame_msec)

//=============================================================================

//
// cvars
//
extern	cvar_t	*cl_stereo_separation;
extern	cvar_t	*cl_stereo;

extern	cvar_t	*cl_gun;
extern	cvar_t	*cl_gunalpha;
extern	cvar_t	*cl_add_blend;
extern	cvar_t	*cl_add_lights;
extern	cvar_t	*cl_add_particles;
extern	cvar_t	*cl_add_entities;
extern	cvar_t	*cl_predict;
extern	cvar_t	*cl_footsteps;
extern	cvar_t	*cl_noskins;
extern	cvar_t	*cl_autoskins;

extern	cvar_t	*cl_upspeed;
extern	cvar_t	*cl_forwardspeed;
extern	cvar_t	*cl_sidespeed;

extern	cvar_t	*cl_yawspeed;
extern	cvar_t	*cl_pitchspeed;

extern	cvar_t	*cl_run;

extern	cvar_t	*cl_anglespeedkey;

extern	cvar_t	*cl_shownet;
extern	cvar_t	*cl_showmiss;
extern	cvar_t	*cl_showclamp;

extern	cvar_t	*lookspring;
extern	cvar_t	*lookstrafe;
extern	cvar_t	*sensitivity;

extern	cvar_t	*m_pitch;
extern	cvar_t	*m_yaw;
extern	cvar_t	*m_forward;
extern	cvar_t	*m_side;

extern	cvar_t	*in_script;

extern	cvar_t	*freelook;

extern	cvar_t	*cl_lightlevel;	// FIXME HACK

extern	cvar_t	*cl_paused;
extern	cvar_t	*cl_timedemo;

extern	cvar_t	*cl_vwep;

extern	cvar_t	*cl_rearviewmirror;	// Kingpin: V_Init, Cvar_Get("cl_rearviewmirror")

extern	cvar_t	*hand;
extern	cvar_t	*name, *skin, *extras;		// the player's userinfo
extern	cvar_t	*cam_zofs, *cam_speed, *cam_dist;	// the chase camera
extern	cvar_t	*hudtalk, *hudguys;
extern	cvar_t	*r_sfx_pause, *r_lightflares;
extern	cvar_t	*cl_fireworks, *cl_bloodtime;
extern	cvar_t	*cl_captions, *cl_oldchat;
extern	cvar_t	*cl_parental_lock, *cl_parental_override;
extern	cvar_t	*cl_gunanyfov;			// cl_view.c
extern	cvar_t	*cl_interp_auto;		// cl_main.c (Step 5a 1.3)
extern	cvar_t	*cl_kpxnet;				// cl_main.c (Wave 2 wire negotiation)
extern	cvar_t	*cl_interp_ring;		// cl_ents.c (Wave 2 B1 4-slot entity interp ring)
extern	cvar_t	*cl_pred_movers;		// cl_pred.c (Wave 2 B6 P32 SOLID_BSP door/lift prediction)
extern	cvar_t	*cl_pred_crouch;		// cl_pred.c (KPX client-side crouch eye-height prediction)
extern	cvar_t	*cl_phys_smooth;		// cl_main.c / cl_pred.c (Ablation 6b: smooth 12ms physics interpolation)
extern	cvar_t	*cl_hitconfirm_hud;		// cl_kpx_fx.c (Wave 2 B5 crosshair hit confirm flash)
extern	cvar_t	*cl_hitconfirm_sound;	// cl_kpx_fx.c (Wave 2 B5 optional hit confirm tick sound)
extern	cvar_t	*cl_autoreconnect;		// cl_main.c (Step 6.2)
extern	cvar_t	*cl_autoreconnect_max;	// cl_main.c (Step 6.2)

typedef struct
{
	int		key;				// so entities can reuse same entry
	vec3_t	color;
	vec3_t	origin;
	float	radius;
	float	die;				// stop lighting after this time
	float	decay;				// drop this each second
	float	minlight;			// don't add when contributing less
} cdlight_t;

extern	centity_t			*cl_entities;
extern	cent_hist_ring_t	*cl_ent_hist;
extern	int					cl_max_entities;

// Kingpin client globals (CL_ClearState resets the first three)
extern	int			cl_num_lightflares;	// lightflares[] fill count, from CS_LIGHTFLARES strings ("%i %i %f %f %f %f", in cl_lightflare_pool)
extern	int			cl_num_juniors;		// entries parsed from CS_JUNIORS strings ("%f %f %f %f %f %f %i %i")

// a light flare (cl_lightflare_pool, from the CS_LIGHTFLARES strings; dynamically allocated in CL_AllocStatePools)
typedef struct
{
	byte	flags;		// the string's first number; then V_RenderView's state for it: bit 0 occluded last frame, bit 1 fixed size
	char	type;		// FLARE_* (cl_view.c), signed
	vec3_t	pos;
	float	size;
} kp_lightflare_t;
extern	kp_lightflare_t	*cl_lightflare_pool;

// a light the server gives the models (cl_junior_pool, from the CS_JUNIORS strings; dynamically allocated in CL_AllocStatePools)
typedef struct
{
	vec3_t	org;
	vec3_t	color;
	float	intensity;
	byte	style;
} kp_junior_t;
extern	kp_junior_t	*cl_junior_pool;

// the clock (cl_main.c: CL_Frame sets these; cl_ents.c, cl_pred.c and cl_view.c read them)
extern	float		cl_time_frac;		// milliseconds to add to cl.time for the exact time of this frame (see CL_Frame); 0 = cl.time is all there is
extern	float		cl_move_frac;		// the same for the predicted movement: not reset when cl.time is clamped to a snapshot (the commands' time runs on)
extern	int			cl_clock_smooth;	// this frame the clock is run this way (no clamps to the snapshot)
extern	int			cl_clock_new;		// a snapshot came in this frame
extern	float		cl_clock_err;		// ms the clock is ahead of the newest snapshot's interval start, less what has been taken out since
extern	int			cl_lag_clamp;		// cl.time was clamped to the snapshot this frame (-1 low, 1 high)
extern	int			cl_async_on;		// this frame took the cl_async path
extern	int			cl_pending_msec;	// the time the pending command covers; 0 = none
extern	double		cl_predicted_step_exact_ms;	// Ablation 6b: sub-ms stair smooth timestamp (keeps client_state_t ABI intact)
extern	double		cl_predicted_step_now_ms;	// Ablation 6b: per-frame prediction timestamp shared with CL_CalcViewValues (exact 0ms trigger + VR stereo parity)
extern	entity_t	*cl_player_entity_ptr;	// entity_t built for the local player in CL_AddPacketEntities (view code reads it)

void		CL_InterpAuto_Reset (void);
void		CL_InterpAuto_ObserveFrame (int serverframe, int netchan_dropped);
float		CL_InterpAuto_BiasMs (void);
float		CL_InterpAuto_LossPct (void);
unsigned int CL_KpxNetSupportedMask (void);
void		CL_SyncKPXUserinfo (void);
qboolean	CL_IsConnectedForSleep (void);
float		CL_PhysSched_StepFrac (void);
double		CL_PhysSched_VisualBankedMs (void);
int			CL_PhysSched_VisualStepMsec (void);
qboolean	CL_PhysSmoothActive (void);
void		CL_PredictReset (void);
float		CL_PredCrouchOffsetZ (const player_state_t *ps, const player_state_t *ops, float lerp, qboolean teleported);

typedef struct
{
	int		entnum;
	byte	mflags;
	vec3_t	vel;
	vec3_t	avel;
	unsigned short remain_ms;
} cl_sv_mover_entry_t;

void		CL_PredMovers_ClearServer (void);
void		CL_PredMovers_SetServerBatch (int serverframe, int count, const cl_sv_mover_entry_t *entries);
qboolean	CL_PredMovers_ApplyVisualPose (int entnum, const vec3_t snap_org, const vec3_t snap_ang,
										   vec3_t io_org, vec3_t io_ang);
int			CL_CurrentRenderOffsetMs (void);
void		CL_SyncPmoveRules (void);
void		CL_AutoReconnect_Start (const char *server, qboolean immediate_probe);
void		CL_AutoReconnect_Cancel (void);
qboolean	CL_AutoReconnect_BannerVisible (void);
void		CL_ParseResetConnection (void);

extern	int			pm_trace_mask_extra;	// nonzero: CL_PMTrace also stops at water, slime and lava

extern	int			precache_check;		// download/precache state machine (CL_RequestNextDownload, CL_Precache_f)
extern	int			precache_spawncount;	// spawncount sent with "precache <n>"
extern	cdlight_t	cl_dlights[MAX_DLIGHTS];

// the cl_parse_entities must be large enough to hold UPDATE_BACKUP frames of
// entities, so that when a delta compressed message arives from the server
// it can be un-deltad from the original 
#define	MAX_PARSE_ENTITIES	2048		// 1024 in the original game; 2048 as the community patch (v11): busy servers overran 1024 ("Delta parse_entities too old")
extern	entity_state_t	*cl_parse_entities;
extern	int				cl_max_parse_entities;
extern	int				cl_parse_entities_mask;
void CL_EnsureParseEntities (void);
void CL_FreeParticles (void);
void V_ShutdownPools (void);

//=============================================================================

extern	netadr_t	net_from;
extern	sizebuf_t	net_message;

void DrawString (int x, int y, char *s);
void DrawAltString (int x, int y, char *s);	// toggle high bit
qboolean	CL_CheckOrDownloadFile (char *filename);

void CL_AddNetgraph (void);

//ROGUE
typedef struct cl_sustain
{
	int			id;
	int			type;
	int			endtime;
	int			nextthink;
	int			thinkinterval;
	vec3_t		org;
	vec3_t		dir;
	int			color;
	int			count;
	int			magnitude;
	void		(*think)(struct cl_sustain *self);
} cl_sustain_t;

#define MAX_SUSTAINS		32
void CL_ParticleSteamEffect2(cl_sustain_t *self);

void CL_TeleporterParticles (entity_state_t *ent);
void CL_ParticleEffect (vec3_t org, vec3_t dir, int color, int count);
void CL_ParticleEffect2 (vec3_t org, vec3_t dir, int color, int count);

// RAFAEL
void CL_ParticleEffect3 (vec3_t org, vec3_t dir, int color, int count);


//=================================================

// ========
// PGM
typedef struct particle_s
{
	struct particle_s	*next;

	float		time;

	vec3_t		org;
	vec3_t		vel;
	vec3_t		accel;
	float		color;
	float		colorvel;
	float		alpha;
	float		alphavel;
	int			type;		// Kingpin (CL_AddParticles tests it >= 50 and passes it to V_AddParticle)
	float		life;		// Kingpin (counted down in seconds when type >= 50)
} cparticle_t;

// Second Kingpin particle list (head active_weather_particles, walked by CL_AddParticles2): the same prefix up to
// type, then top z and floor z: drops that fall from top to floorz and respawn.
typedef struct particle2_s
{
	struct particle2_s	*next;
	float		time;
	vec3_t		org;
	vec3_t		vel;
	vec3_t		accel;
	float		color;
	float		colorvel;
	float		alpha;
	float		alphavel;
	int			type;
	float		top;
	float		floorz;
} cparticle2_t;


#define	PARTICLE_GRAVITY	40
#define BLASTER_PARTICLE_COLOR		0xe0
// PMM
#define INSTANT_PARTICLE	-10000.0
// PGM
// ========

void CL_ClearEffects (void);
void CL_ClearParticles (void);
void CL_ClearDlights (void);
void CL_ClearTEnts (void);
void CL_CasingsClear (void);	// cl_casings.c
void CL_CasingsRemove (void);	// cl_casings.c
void CL_FlamesClear (void);		// cl_ents.c
void CL_ViewEaseClear (void);	// cl_ents.c
void CL_BlasterTrail (vec3_t start, vec3_t end);
void CL_QuadTrail (vec3_t start, vec3_t end);
void CL_RailTrail (vec3_t start, vec3_t end);
void CL_BubbleTrail (vec3_t start, vec3_t end);
void CL_FlagTrail (vec3_t start, vec3_t end, float color);

// RAFAEL
void CL_IonripperTrail (vec3_t start, vec3_t end);

// ========
// PGM
void CL_BlasterParticles2 (vec3_t org, vec3_t dir, unsigned int color);
void CL_BlasterTrail2 (vec3_t start, vec3_t end);
void CL_DebugTrail (vec3_t start, vec3_t end);
void CL_SmokeTrail (vec3_t start, vec3_t end, int colorStart, int colorRun, int spacing);
void CL_Flashlight (int ent, vec3_t pos);
void CL_ForceWall (vec3_t start, vec3_t end, int color);
void CL_FlameEffects (centity_t *ent, vec3_t origin);
void CL_GenericParticleEffect (vec3_t org, vec3_t dir, int color, int count, int numcolors, int dirspread, float alphavel);
void CL_BubbleTrail2 (vec3_t start, vec3_t end, int dist);
void CL_FlameThrowerTrail (centity_t *cent, vec3_t org);
void CL_GrenadeTrailSprite (vec3_t org);
void CL_Heatbeam (vec3_t start, vec3_t end);
void CL_ParticleSteamEffect (vec3_t org, vec3_t dir, int color, int count, int magnitude);
void CL_TrackerTrail (vec3_t start, vec3_t end, int particleColor);
void CL_Tracker_Explode(vec3_t origin);
void CL_TagTrail (vec3_t start, vec3_t end, float color);
void CL_ColorFlash (vec3_t pos, int ent, int intensity, float r, float g, float b);
void CL_Tracker_Shell(vec3_t origin);
void CL_MonsterPlasma_Shell(vec3_t origin);
void CL_ColorExplosionParticles (vec3_t org, int color, int run);
void CL_ParticleSmokeEffect (vec3_t org, vec3_t dir, int color, int count, int magnitude);
void CL_Widowbeamout (cl_sustain_t *self);
void CL_Nukeblast (cl_sustain_t *self);
void CL_WidowSplash (vec3_t org);
// PGM
// ========

int CL_ParseEntityBits (unsigned *bits);
void CL_ParseDelta (entity_state_t *from, entity_state_t *to, int number, int bits);
void CL_LiftGrenadeFromSolid (entity_state_t *from, entity_state_t *to);
void CL_ParseFrame (void);

void CL_ParseTEnt (void);
void CL_ParseConfigString (void);
struct image_s *CL_RegisterConfigImage (char *name);	// registers an image configstring if it starts with '/'
void CL_ParseConfigStringPointer (void);	// Kingpin: svc_configstring_pointer
void CL_ParsePushDownload (void);		// Kingpin: svc_pushdownload: chunked download
void CL_ParseMuzzleFlash (void);
void CL_ParseMuzzleFlash2 (void);
void CL_ParseMuzzleFlash3 (void);		// Kingpin: svc_muzzleflash3
void SmokeAndFlash(vec3_t origin);

void CL_SetLightstyle (int i);

void CL_RunParticles (void);
void CL_RunDLights (void);
void CL_RunLightStyles (void);

void CL_AddEntities (void);
void CL_AddDLights (void);
void CL_AddTEnts (void);
void CL_AddLightStyles (void);

//=================================================

void CL_PrepRefresh (void);
void CL_RegisterSounds (void);

// the client's steps of a map load before CL_PrepRefresh, for the map.load event (cl_parse.c fills, cl_view.c
// uses once): the handshake (server data, then the configstrings and baselines, one round trip per batch) and the sound
// registration
typedef struct
{
	double	t_serverdata;	// KPLog_Time when the server data arrived (the handshake's start)
	int		trips;			// configstring / baseline batches since then
	double	t0;				// KPLog_Time at the sound registration's start
	int		count, ms;
	int		valid;
} cl_soundload_t;
extern cl_soundload_t	cl_soundload;
extern int				cl_log_reconnect;	// cl_main.c: a map change's reconnect is under way (its events are debug)
extern char				cl_startup_gamedir[MAX_QPATH];
extern qboolean			cl_remote_gamedir_changed;
qboolean CL_SameGamedir (const char *a, const char *b);
extern qboolean			cl_config_loaded;
void Key_LoadConHistory (void);
void CL_SaveStartupCvars (void);
void CL_RestoreStartupCvars (qboolean discard);
qboolean CL_HasStartupCvars (void);
void CL_MarkConfigDirty (void);
void CL_MarkStuffedQueued (void);
void CL_ExecuteCbuf (void);
void CL_MarkServerExtended (void);
void CL_Vote_ObserveServerInfo (const char *info);
qboolean CL_IsCrashGamedir (void);
qboolean CL_CrashControlsEnabled (void);
void CL_ApplyCrashDefaultBinds (qboolean reset_defaults);
void CL_ModBinds_LoadAndApply (const char *mod_name);
void CL_ModBinds_OnUserBind (int keynum, const char *binding);
void CL_ModBinds_OnCommandRelocated (int old_keynum, const char *command);
void CL_ModBinds_OnCrashCmdCleared (const char *cmd);
qboolean CL_ModBinds_BlocksServerBind (int keynum, const char *server_cmd);
qboolean CL_ModBinds_Active (void);
void CL_ModBinds_Flush (void);
void CL_ModBinds_Clear (void);

void CL_Quit_f (void);

void IN_Accumulate (void);

void CL_ParseLayout (void);


//
// cl_anim.c: the animation layer (see ranim.h)
//
void CL_AnimInit (void);
void CL_AnimClear (void);
void CL_AnimBeginScene (void);			// the animation requests of the last scene go with its entities
void CL_AnimSend (void);				// the animation requests that go with the entities (also when the last refdef is re-rendered)
void CL_AnimObserveFrame (void);		// the animation tracker watches the frame stream
void CL_AnimEventsFrame (void);			// the view weapon's predicted events
int CL_AnimEntityHandle (const entity_state_t *s1);
int CL_AnimPartHandle (int handle, struct model_s *model);
int CL_AnimViewWeaponHandle (void);		// the animation layer's request of the view weapon
const ranim_req_t *CL_AnimReqOf (int handle);
const ranim_def_t *CL_AnimViewWeaponDef (void);

//
// cl_casings.c
//
void CL_CasingsInit (void);
void CL_CasingsLoad (void);				// the X.eject files of the map's weapons, with the map
void CL_CasingEvent (const char *eject_name, int t_ms);
void CL_CasingsGun (const float *origin, const float *angles, int anim_handle, const player_state_t *ps, const player_state_t *ops);
void CL_CasingsHideBegin (void);
extern	int		ej_hide_active;			// a model index to skip (0: none)
int CL_CasingHidden (int modelindex);
void CL_AddCasings (void);				// after the fovs are known, last in the entity list

//
// cl_main
//
extern	refexport_t	re;		// interface to refresh .dll

void CL_Init (void);
char *CL_Userinfo (void);

void CL_FixUpGender(void);
void CL_Disconnect (void);
void CL_Disconnect_f (void);
void CL_GetChallengePacket (void);
void CL_PingServers_f (void);
void CL_RefreshServerPings (void);

#define CL_SEARCH_INTERVAL	60000		// ms: the master server is asked, and the Join Server list cleared, at most this often
void CL_Snd_Restart_f (void);
void CL_RequestNextDownload (void);
void CL_DownloadClearNewModels (void);	// CL_Disconnect: the player models downloaded in this connection are forgotten
void CL_LagPresent (double t0);			// around the renderer's end of frame (the buffer swap) for the frame trace: t0 is the time before it

//
// cl_input
//
typedef struct kbutton_s
{
	int			down[2];		// key nums holding it down
	unsigned	downtime;		// msec timestamp
	unsigned	msec;			// msec down this frame
	int			state;
} kbutton_t;

extern	kbutton_t	in_mlook, in_klook;
extern 	kbutton_t 	in_strafe;
extern 	kbutton_t 	in_speed;

extern	cvar_t	*cl_physical_memory;	// defined in cl_main.c (CL_CheckSystem)

extern	cvar_t	*rate;	// cl_main.c
void CL_CopyString (char *dst, const char *src, int size);	// cl_main.c: strncpy (dst, src, size - 1), terminated at size - 1
float CalcFov (float fov_x, float width, float height);	// cl_view.c
float V_DemoFov (float recorded);	// cl_view.c, cl_demofov
void DrawStringScoreboard (int x, int y, char *s, const float *color);	// console.c
void Con_DrawText (int x, int y, const char *s, int len, int advance, float scale, const float *color, qboolean capitals);
extern const float	con_colors[12][3];		// console.c: the community patch's text colours
#define CON_COLOR_TEXT		(con_colors[0])
#define CON_COLOR_ALT		(con_colors[1])
#define CON_COLOR_YELLOW	(con_colors[2])

void SCR_DrawLayoutModel (int x, int y, struct model_s *model, int width, int height);	// cl_scrn.c
int CL_FindFreeDownloadSlot (void);	// cl_parse.c
/* the download loop (cl_parse.c), see cl_dlsched.h */
qboolean CL_DownloadPump (void);
qboolean CL_UdpDownloadActive (void);
qboolean CL_KPXClientOptsAllowed (void);
qboolean IN_IsAppActive (void);
void CL_DownloadSetPending (qboolean on);
void CL_DownloadClearRefreshed (void);
/* fast-downloads (cl_parse.c, protocol in cl_xdl.h): a new connection; the download's progress in KB for the console bar */
void CL_DownloadNewConnection (void);
void CL_DownloadProgressKB (int *have, int *total);
extern	cvar_t	*max_download_rate;
extern	cvar_t	*download_rate;
extern	cvar_t	*download_pps;
extern	cvar_t	*net_compress;
extern	cvar_t	*cl_httpdl;
/* kpded2's update rate (cl_parse.c, cl_xdl.h) */
extern	cvar_t	*cl_updaterate;
void CL_ResetServerRate (void);		// a new connection or a disconnect: 10 updates a second, no snap rounding
void CL_SetUpdateRate (int fps);	// "\x7Fp upd N"
void CL_RequestUpdateRate (void);	// asks the server for cl_updaterate (only a server that announced its rate)
void CL_CheckUpdateRate (void);		// once a frame: cl_updaterate changed
extern	cvar_t	*cl_redownload_cvar;
extern	int		cl_redownload_active;
extern	char	cl_redl_map[];
extern	char	cl_redl_force_file[];
extern	qboolean	cl_redl_saw_pak_kick;
extern	qboolean	cl_redl_auto_tried;
extern	float	con_mul;	// console scale factor, Con_CheckResize sets 1.0f, Con_DrawConsole divides by it

void CL_InitInput (void);
void CL_ScriptFrame (void);
void CL_SendCmd (void);
void CL_SendCmdFixed (int msec, qboolean is_substep, qboolean zero_input);
void CL_SendCmdBundleFixed (int idle_pad_msec, int num_steps, int step_msec);
void CL_SendMove (usercmd_t *cmd);
unsigned int CL_AckedCmdSeq (int ack_pkt);
void CL_RecordSubtickFire (void);
void CL_Input_ResetPhysics (void);
void CL_Input_ClearActivate (void);
void CL_Input_OnPredictedJump (void);
qboolean CL_Input_JumpLatchActive (void);

void CL_ClearState (void);

int  CL_ReadFromServer (void);
void CL_WriteToServer (usercmd_t *cmd);
void CL_BaseMove (usercmd_t *cmd);

void IN_CenterView (void);

float CL_KeyState (kbutton_t *key);
void CL_PendingCmd (usercmd_t *cmd, int msec);	// the command as it would be built now, covering msec milliseconds (cl_async); consumes nothing
void CL_AsyncInput (void);				// cl_async: a render frame reads the mouse
qboolean CL_AsyncFirePressed (void);	// the fire button went down since the last command was built
qboolean CL_InputIdle (void);			// nothing to tell the server: no movement, turning, button or impulse
extern	int		in_moveleft_down, in_moveright_down;	// 0/1 copies of the move left / move right button state
void CL_ViewDrag (qboolean down);	// cl_ents.c, from Key_Event: the left mouse button went down / up (turns a demo's view by hand)
qboolean CL_ViewDragging (void);
char *Key_KeynumToString (int keynum);

//
// cl_demo.c
//
void CL_WriteDemoMessage (void);
void CL_Stop_f (void);
void CL_Record_f (void);

//
// cl_demoplay.c
//
void CL_DemoWheel (int dir, qboolean shift, qboolean ctrl);	// from Key_Event, while a demo plays
void CL_DemoFrame (void);

//
// cl_parse.c
//
extern	char *svc_strings[256];

void CL_ParseServerMessage (void);
void CL_LoadClientinfo (clientinfo_t *ci, char *s);
void SHOWNET(char *s);
void CL_ParseClientinfo (int player);
void CL_Download_f (void);
void CL_ParseRestore (void);	// net_message back to the received packet after an error left the parse inside an svc_cpacket
void CL_DownloadClearMissing (void);	// the files the server said it does not have are forgotten (CL_Disconnect)
void CL_GetSkinFolders (char *dir, char **parts);	// reads <dir>skinfolder.txt; parts[0..2] = body / head / legs folder names
int CL_ExtrasDecodeChar (char ch);					// '0'->0, '1'..'9'->1..9, 'a'..'z'/'A'..'Z'->10..35, else -1
char CL_ExtrasEncodeIdx (int idx);					// 0->'0', 1..9->'1'..'9', 10..35->'a'..'z'
qboolean CL_ReadExtras (const char *dir, cl_extras_list_t *out);	// reads <dir>extras_kpx.txt (fallback <dir>extras.txt)
qboolean CL_LookupExtraFit (const char *dir, const char *head_stem, const char *item_name, cl_extra_fit_t *out);
void CL_ApplyExtraFitTransform (entity_t *ent, const cl_extra_fit_t *fit);
void CL_ParseClearMetaCache (void);	// clears cached extras*.txt / skinfolder.txt on map/gamedir change
#define	CL_MAX_DLRANGES	32
extern	int		cl_dlranges[CL_MAX_DLRANGES][2], cl_numdlranges;	// the parts of the current server packet excluded from recorded demos
#define	CL_DEMO_EVRED_MAX	512
extern	byte	cl_demo_evred_tail[CL_DEMO_EVRED_MAX];				// Wave 2 KPX-3: unseen P32 inner events extracted from svc_evred for .dm2 playback
extern	int		cl_demo_evred_len;
extern	byte	cl_demo_cpacket_tail[];								// E-02: sanitized uncompressed inner bytes from svc_cpacket when recording .dm2
extern	int		cl_demo_cpacket_len;

//
// cl_scrn.c (Kingpin additions)
//
void SCR_DrawFieldScaled (int x, int y, int color, int width, int value, float scale);	// SCR_DrawField with a float scale (DrawStretchPicAlpha)
void SCR_ExecuteLayoutString (char *s, int hud);	// second arg is (int)scr_hud->value
void SCR_DrawStats (void);		// layout = cl.configstrings[CS_STATUSBAR] when scr_hud is set
void SCR_DrawLayout (void);		// layout = cl.layout when STAT_LAYOUTS is set
int entitycmpfnc (const entity_t *a, const entity_t *b);	// the order the entities are drawn in (qsort)

//
// cl_view.c
//
extern	int			gun_frame;
extern	struct model_s	*gun_model;

void V_Init (void);
void cam_pos_f (void);			// command "cam_pos", prints view origin / angles
void V_RenderView( float stereo_separation );
qboolean V_PrepareSceneVR (void);
void V_RenderEyesVR (qboolean have_scene);
void V_RenderViewVR (void);
void V_AddEntity (entity_t *ent);
void V_AddParticle (vec3_t org, int color, float alpha, int type, int param5);	// 5 args in Kingpin
void V_AddParticle2 (vec3_t org, int color, float alpha, int type, int param5);	// same args, second particle array (6000 entries, r_weather_particles)
void CL_UpdateSparks (void);			// Kingpin flame update, called first by CL_AddParticles
#define	MAX_SPARKS	256		// the size of the cl_sparks pool
/* Kingpin spark element (cl_sparks pool) */
typedef struct cspark_s
{
	int		active;
	int		time;
	int		age;			// seconds since the spark started, stored as a float
	float	life;
	float	alpha_start, alpha_end;	// trail particle alpha at the start and the end of the life
	vec3_t	vel;
	vec3_t	dir;
	vec3_t	org;
	float	fade;			// trail fade time
	vec3_t	spin;			// radius, radius change per second, angle
	float	spinspeed;
	vec3_t	right;
	vec3_t	up;
	float	gravity;
	int		ptype;			// trail particle type
	float	size, bounce;
	int		spinflags;
	float	light;			// dlight intensity
	float	spritegrow;
	vec3_t	oldorg;
} cspark_t;
extern cspark_t	cl_sparks[MAX_SPARKS];		// the spark pool (cl_cin.c defines it): filled by CL_SpawnSpark, walked by CL_UpdateSparks, cleared with the particle lists
cspark_t *CL_SpawnSpark (vec3_t pos, vec3_t vel, float a, float b);	// fills the first free element of cl_sparks, returns it or NULL
void CL_AddParticles2 (void);			// Kingpin second particle list pass
void CL_SetEntityModel (entity_t *ent, int modelindex);	// lazy model + skin registration for an entity_t
extern cparticle2_t	*active_weather_particles;	// head of the second particle list
extern model_lighting_t	view_lighting;	// copied into the view weapon by CL_AddViewWeapon
extern int		r_numlightpaints;		// count of that list, cleared by V_ClearScene
extern int		r_numweatherparticles;	// count of V_AddParticle2's array (refdef num_weather_particles), cleared by V_ClearScene
void V_AddLight (vec3_t org, float intensity, float r, float g, float b);
void V_AddLightPaint (vec3_t org, float radius, float p3, float p4, float p5, float p6);	// a lightpaint source for the renderer at org: the radius and four more values
void V_AddLightStyle (int style, float r, float g, float b);

//
// cl_tent.c
//
void CL_RegisterTEntSounds (void);
void CL_RegisterTEntModels (void);
void CL_SmokeAndFlash(vec3_t origin);
void CL_Reload_ObserveSound (int entnum, const char *soundname);
void CL_Reload_ObserveMuzzleFlash (int entnum);
void CL_Reload_Clear (void);
#ifdef KP_OPTIONAL_RAGDOLL
void CL_SpawnLocalGibs (const vec3_t pos, const vec3_t dir, int count, int k, int r, float w);
#endif
extern	struct model_s	*cl_mod_powerscreen, *cl_mod_smoke, *cl_mod_flash, *cl_mod_money;
extern	struct sfx_s	*cl_sfx_falls[9];
extern	struct sfx_s	*cl_sfx_footsteps[9][4];
extern int	cl_rail_color;		// the railgun's colour, three decimal digits (red, green, blue) of 0 to 9 each; svc_muzzleflash3 sets it for one frame
void CL_RailColor (vec3_t color);	// cl_rail_color as 0 to 1 components


//
// cl_pred.c
//
void CL_InitPrediction (void);
void CL_PredictMove (void);
void CL_CheckPredictionError (void);

//
// cl_netstats.c (net.window / net.shot)
//
extern int cl_netstats_early;
void CL_NetStats_Reset (void);
void CL_NetStats_Frame (void);
void CL_NetStats_Received (void);
void CL_NetStats_ServerFrame (int serverframe);
void CL_NetStats_Sent (int lastframe, int buttons);
void CL_NetStats_FirePressed (qboolean from_key);
void CL_NetStats_PredictionMiss (int len);
void CL_NetStats_Idle (int ms);

//
// cl_fx.c
//
cdlight_t *CL_AllocDlight (int key);
void CL_BigTeleportParticles (vec3_t org);
void CL_RocketTrail (vec3_t start, vec3_t end, centity_t *old);
void CL_DiminishingTrail (vec3_t start, vec3_t end, centity_t *old, int flags);
void CL_FlyEffect (centity_t *ent, vec3_t origin);
void CL_BfgParticles (entity_t *ent);
void CL_AddParticles (void);
void CL_BloodImpact (vec3_t org, vec3_t dir, int type, int count);
void CL_BlasterParticles (vec3_t org, vec3_t dir);
void CL_ExplosionParticles (vec3_t org);
void CL_BFGExplosionParticles (vec3_t org);
void CL_MetalSparks (vec3_t org, vec3_t dir, int count);
void CL_ExplosionSparks (vec3_t org, vec3_t dir, int count, float speed, float lifea, float lifeb, float gravity, float spritegrow);
void CL_AddSnowParticle (vec3_t org, float top, float floorz);
void CL_AddRainParticle (vec3_t org, float top, float floorz, int unused);
void MakeNormalVectors (vec3_t forward, vec3_t right, vec3_t up);
void CL_EntityEvent (entity_state_t *ent);
// RAFAEL
void CL_TrapParticles (entity_t *ent);

//
// menus
//
void M_Init (void);
void M_Keydown (int key);
void M_Draw (void);
int M_VW (void);	// menu screen size (virtual, see menusize)
int M_VH (void);
void M_Menu_Main_f (void);
void M_ForceMenuOff (void);
qboolean M_IsServerBrowserOpen (void);
void M_PopMenu (void);
void M_Main_Draw (void);		// the animated menu backdrop, drawn under every menu
void M_Menu_Credits_f (void);
void CL_DrawInventoryPlayerModel (void);	// the player-model preview, drawn last by CL_DrawInventory
void PlayerConfig_ClearSkinSelection (void);	// clears the per-model skin selection (CL_InitLocal)
// non-zero while the Kingpin main menu is drawn (M_Main_Draw sets 1; M_ForceMenuOff / M_PopMenu clear it; V_RenderView
// skips the game view while it is set)
extern int m_mainmenu_active;
void M_AddToServerList (netadr_t adr, char *info, int ping, const char *gametype);	// ping in ms, -1 unknown

//
// cl_inv.c
//
void CL_ParseInventory (void);
void CL_KeyInventory (int key);
void CL_DrawInventory (void);

//
// cl_pred.c
//
void CL_PredictMovement (void);
void CL_JumpPredictReset (void);
qboolean CL_JumpSfx_ConsumeServerEcho (const char *soundname);
int CL_PredJumpHeld (void);
trace_t CL_PMTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end);	// (cl_pred.c)
trace_t CL_FlareTrace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end);	// (cl_pred.c)
trace_t CL_TraceThroughAlpha (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int mask, int ignore);	// (cl_pred.c)
void CL_ClipMoveToEntities (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, trace_t *tr, int mask, int ignore);	// (cl_pred.c)
void CL_FL_SetAuthoritativeLocal (int on);	// (cl_ents.c)
