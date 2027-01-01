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
// cl_main.c  -- client main loop

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_sys.h"
#include "cl_srvlist.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
#include "../qcommon/kpx_version.h"
#endif
#include "cl_dlsched.h"
#include "cl_httpdl.h"
#include "cl_xdl.h"
#include "cl_master.h"
#include "cl_vote.h"
#include "../qcommon/cl_votecore.h"
#include "cl_kpx_fx.h"
#include "cl_movecore.h"
#include "cl_vr.h"
#include "cl_modbinds.h"
#include "../qcommon/kp_svopts.h"
static void CL_PhysSched_Clear (void);
#include <errno.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

char	parental_buf[32];
cvar_t	*cam_dist;
cvar_t	*cam_speed;
cvar_t	*cam_zofs;
cvar_t	*cl_bloodtime;
cvar_t	*cl_captions;
cvar_t	*cl_fireworks;
cvar_t	*cl_oldchat;
cvar_t	*cl_parental_lock;
cvar_t	*cl_parental_override;
cvar_t	*cl_parental_password;
cvar_t	*cl_physical_memory;
cvar_t	*extras;
cvar_t	*hudguys;
cvar_t	*hudtalk;
cvar_t	*props;
/* the cvar string is "r_directional_lighting"; menu.c says r_directional_lighting, see the #define in client.h */
cvar_t	*directional_lighting;
cvar_t	*r_lightflares;
cvar_t	*r_sfx_pause;

cvar_t	*freelook;

cvar_t	*adr0;
cvar_t	*adr1;
cvar_t	*adr2;
cvar_t	*adr3;
cvar_t	*adr4;
cvar_t	*adr5;
cvar_t	*adr6;
cvar_t	*adr7;
cvar_t	*adr8;

cvar_t	*cl_stereo_separation;
cvar_t	*cl_stereo;

cvar_t	*rcon_client_password;
cvar_t	*rcon_address;

cvar_t	*cl_noskins;
cvar_t	*cl_autoskins;
cvar_t	*cl_demowait;
float	cl_demo_look_angles[2];
cvar_t	*cl_footsteps;
cvar_t	*cl_timeout;
cvar_t	*cl_predict;
//cvar_t	*cl_minfps;
cvar_t	*cl_maxfps;
cvar_t	*cl_master;			// the master server of the Join Server list, "host[:port]"; empty = none
cvar_t	*cl_async;		// as the community patch
cvar_t	*cl_async_smooth;	// 0 = with cl_async the view moves only when a command is sent, as before (for comparison)
cvar_t	*r_maxfps;
cvar_t	*cl_fps_physics;	// KPX: fixed 12ms physics command cadence & zero-drop jump input latch
cvar_t	*cl_phys_smooth;	// KPX Ablation 6b: smooth committed 12ms physics interpolation & live aim angles
cvar_t	*cl_interp_auto;	// KPX Step 5a 1.3: adaptive snapshot interpolation smoothing
cvar_t	*cl_autoreconnect;	// KPX Step 6.2: automatic reconnect on svc_reconnect / live-match timeout
cvar_t	*cl_autoreconnect_max;	// KPX Step 6.2: maximum auto-reconnect retries (2s, 4s, 6s)
cvar_t	*cl_gun;
cvar_t	*cl_gunalpha;

cvar_t	*cl_add_particles;
cvar_t	*cl_add_lights;
cvar_t	*cl_add_entities;
cvar_t	*cl_add_blend;

cvar_t	*cl_shownet;
cvar_t	*cl_showmiss;
cvar_t	*cl_showclamp;

cvar_t	*cl_paused;
cvar_t	*cl_timedemo;

cvar_t	*lookspring;
cvar_t	*lookstrafe;
cvar_t	*sensitivity;

cvar_t	*m_pitch;
cvar_t	*m_yaw;
cvar_t	*m_forward;
cvar_t	*m_side;

cvar_t	*in_script;			// console scripts play without input devices, on the fixedtime clock (cl_input.c)

cvar_t	*cl_lightlevel;

//
// userinfo
//
cvar_t	*info_password;
cvar_t	*info_spectator;
cvar_t	*name;
cvar_t	*skin;
cvar_t	*rate;
cvar_t	*fov;
cvar_t	*msg;
cvar_t	*hand;
cvar_t	*gender;
cvar_t	*gender_auto;

cvar_t	*cl_vwep;

client_static_t	cls;
client_state_t	cl;
unsigned		cl_model_clip_gen;

centity_t			*cl_entities = NULL;
cent_hist_ring_t	*cl_ent_hist = NULL;
int					cl_max_entities = 0;

cvar_t	*cl_kpxnet;
cvar_t	*cl_interp_ring;
cvar_t	*cl_pred_movers;
cvar_t	*cl_pred_crouch;
cvar_t	*cl_hitconfirm_hud;
cvar_t	*cl_hitconfirm_sound;

entity_state_t	*cl_parse_entities = NULL;
int				cl_max_parse_entities = MAX_PARSE_ENTITIES;
int				cl_parse_entities_mask = MAX_PARSE_ENTITIES - 1;

void CL_EnsureParseEntities (void)
{
	int min_want = 8192; /* Wave 2 B2: always >= 8192 so KPXNET_RING64 (64-slot ring) needs no mid-connect realloc */
	int edicts_want = CL_MAX_EDICTS () * 2;
	int want = 1;

	if (min_want < MAX_PARSE_ENTITIES)
		min_want = MAX_PARSE_ENTITIES;

	if (kp_extlimits_world && kp_extlimits_world->value != 0 && min_want < 32768)
		min_want = 32768;
	if (edicts_want > min_want)
		min_want = edicts_want;
	while (want < min_want && want < (1 << 20))
		want <<= 1;

	if (cl_parse_entities && cl_max_parse_entities == want)
		return;
	free (cl_parse_entities);
	cl_parse_entities = (entity_state_t *)calloc ((size_t)want, sizeof(entity_state_t));
	if (!cl_parse_entities)
		Com_Error (ERR_FATAL, "CL_EnsureParseEntities: out of memory (%i)", want);
	cl_max_parse_entities = want;
	cl_parse_entities_mask = want - 1;
}

void CL_FreeStatePools (void)
{
	extern void			**flame_heads;
	extern void			**flame_juncs2;
	extern void			CL_FreeFlameChains (void);

	CL_FreeFlameChains ();

	free (cl.configstrings);
	cl.configstrings = NULL;
	free (cl.model_draw);
	cl.model_draw = NULL;
	free (cl.model_missing);
	cl.model_missing = NULL;
	free (cl.model_clip);
	cl.model_clip = NULL;
	free (cl.sound_precache);
	cl.sound_precache = NULL;
	free (cl.image_precache);
	cl.image_precache = NULL;
	free (cl.clientinfo);
	cl.clientinfo = NULL;

	free (cl_entities);
	cl_entities = NULL;
	free (cl_ent_hist);
	cl_ent_hist = NULL;
	cl_max_entities = 0;

	free (cl_lightflare_pool);
	cl_lightflare_pool = NULL;
	free (cl_junior_pool);
	cl_junior_pool = NULL;
	free (flame_heads);
	flame_heads = NULL;
	free (flame_juncs2);
	flame_juncs2 = NULL;

	CL_AnimResize (0);
	CL_AnimLerpResize (0);
}

void CL_AllocStatePools (const kpx_caps_t *caps_in)
{
	extern void			**flame_heads;
	extern void			**flame_juncs2;
	kpx_caps_t			caps;

	CL_FreeStatePools ();

	if (caps_in)
	{
		caps = *caps_in;
		KPX_CapsComputeOffsets (&caps);
	}
	else
	{
		KPX_CapsInitStock (&caps);
	}
	cl.kpx_caps = caps;

	cl.configstrings = (char (*)[MAX_QPATH])calloc ((size_t)caps.max_configstrings, MAX_QPATH);
	cl.model_draw = (struct model_s **)calloc ((size_t)caps.max_models, sizeof(struct model_s *));
	cl.model_missing = (qboolean *)calloc ((size_t)caps.max_models, sizeof(qboolean));
	cl.model_clip = (struct cmodel_s **)calloc ((size_t)caps.max_models, sizeof(struct cmodel_s *));
	cl.sound_precache = (struct sfx_s **)calloc ((size_t)caps.max_sounds, sizeof(struct sfx_s *));
	cl.image_precache = (struct image_s **)calloc ((size_t)caps.max_images, sizeof(struct image_s *));
	cl.clientinfo = (clientinfo_t *)calloc ((size_t)caps.max_clients, sizeof(clientinfo_t));

	cl_entities = (centity_t *)calloc ((size_t)caps.max_edicts, sizeof(centity_t));
	cl_ent_hist = (cent_hist_ring_t *)calloc ((size_t)caps.max_edicts, sizeof(cent_hist_ring_t));
	cl_max_entities = (int)caps.max_edicts;

	cl_lightflare_pool = (kp_lightflare_t *)calloc ((size_t)caps.max_lightflares, sizeof(kp_lightflare_t));
	cl_junior_pool = (kp_junior_t *)calloc ((size_t)caps.max_juniors, sizeof(kp_junior_t));
	flame_heads = (void **)calloc ((size_t)caps.max_edicts, sizeof(void *));
	flame_juncs2 = (void **)calloc ((size_t)caps.max_edicts, sizeof(void *));

	if (!cl.configstrings || !cl.model_draw || !cl.model_missing || !cl.model_clip || !cl.sound_precache
		|| !cl.image_precache || !cl.clientinfo || !cl_entities || !cl_ent_hist
		|| !cl_lightflare_pool || !cl_junior_pool || !flame_heads || !flame_juncs2)
	{
		Com_Error (ERR_FATAL, "CL_AllocStatePools: out of memory");
	}

	CL_AnimResize ((int)caps.max_edicts);
	CL_AnimLerpResize ((int)caps.max_edicts);
	CL_EnsureParseEntities ();
}

//======================================================================


/*
====================
CL_WriteDemoMessage

Dumps the current net message, prefixed by the length
====================
*/
void CL_WriteDemoMessage (void)
{
	int		len, swlen, i, pos;
	int		hdr = (cls.netchan.kpx_frag_recv_buf && net_message.data == cls.netchan.kpx_frag_recv_buf) ? 0 : 8;

	if (cl_numdlranges || cl_demo_cpacket_len || cl_demo_evred_len)
	{
		// (the community patch's "downloads excluded from demos" + Wave 2 KPX-3 + E-02): strip svc_download / svc_zsnap /
		// svc_evred / svc_cradar / svc_hitconfirm (and dirty svc_cpacket wrappers) and emit sanitized inner bytes +
		// deduplicated unseen P32 inner events extracted from svc_evred.
		len = net_message.cursize - hdr;
		for (i = 0; i < cl_numdlranges; i++)
			len -= cl_dlranges[i][1] - cl_dlranges[i][0];
		len += cl_demo_cpacket_len + cl_demo_evred_len;
		if (len <= 0)
			return;
		swlen = LittleLong(len);
		fwrite (&swlen, 4, 1, cls.demofile);
		pos = hdr;
		for (i = 0; i < cl_numdlranges; i++)
		{
			if (cl_dlranges[i][0] > pos)
				fwrite (net_message.data + pos, cl_dlranges[i][0] - pos, 1, cls.demofile);
			pos = cl_dlranges[i][1];
		}
		if (net_message.cursize > pos)
			fwrite (net_message.data + pos, net_message.cursize - pos, 1, cls.demofile);
		if (cl_demo_cpacket_len > 0)
			fwrite (cl_demo_cpacket_tail, cl_demo_cpacket_len, 1, cls.demofile);
		if (cl_demo_evred_len > 0)
			fwrite (cl_demo_evred_tail, cl_demo_evred_len, 1, cls.demofile);
		return;
	}

	// the first eight bytes are just packet sequencing stuff (omitted on reassembled KPX packets)
	len = net_message.cursize - hdr;
	swlen = LittleLong(len);
	fwrite (&swlen, 4, 1, cls.demofile);
	fwrite (net_message.data + hdr, len, 1, cls.demofile);
}

/*
====================
CL_CopyString

What strncpy (dst, src, size - 1) followed by dst[size - 1] = 0 does: at most size - 1 characters, the rest of dst
zeroed. Names longer than the buffer are cut on purpose here.
====================
*/
void CL_CopyString (char *dst, const char *src, int size)
{
	int		i;

	for (i = 0; i < size - 1 && src[i]; i++)
		dst[i] = src[i];
	for ( ; i < size; i++)
		dst[i] = 0;
}


/*
====================
CL_Stop_f

stop recording a demo
====================
*/
// the recording in progress, for its one demo.record event when it stops
static char		cl_demo_name[MAX_OSPATH];
static double	cl_demo_t0;
static int		cl_demo_frame0;
static qboolean	cl_autorecord_active = false;
static cvar_t	*cl_autorecord = NULL;

static void CL_PruneAutoDemos (const char *dir, const char *prefix, int max_keep)
{
#ifdef _WIN32
	char pattern[MAX_OSPATH];
	WIN32_FIND_DATAA fd;
	HANDLE h;
	typedef struct { char name[MAX_PATH]; FILETIME ft; } auto_file_t;
	auto_file_t *list = NULL;
	int count = 0, cap = 0, i, j;

	if (max_keep < 1)
		max_keep = 1;
	Com_sprintf (pattern, sizeof(pattern), "%s/%s*.dm2", dir, prefix);
	h = FindFirstFileA (pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
		if (count >= cap)
		{
			int ncap = cap ? cap * 2 : 32;
			auto_file_t *nl = (auto_file_t *)realloc (list, (size_t)ncap * sizeof(auto_file_t));
			if (!nl)
				break;
			list = nl;
			cap = ncap;
		}
		strncpy (list[count].name, fd.cFileName, sizeof(list[count].name) - 1);
		list[count].name[sizeof(list[count].name) - 1] = 0;
		list[count].ft = fd.ftLastWriteTime;
		count++;
	} while (FindNextFileA (h, &fd));
	FindClose (h);

	if (count >= max_keep && list)
	{
		for (i = 0; i < count - 1; i++)
		{
			for (j = i + 1; j < count; j++)
			{
				if (CompareFileTime (&list[i].ft, &list[j].ft) > 0)
				{
					auto_file_t tmp = list[i];
					list[i] = list[j];
					list[j] = tmp;
				}
			}
		}
		for (i = 0; i <= count - max_keep; i++)
		{
			char full[MAX_OSPATH];
			Com_sprintf (full, sizeof(full), "%s/%s", dir, list[i].name);
			remove (full);
		}
	}
	free (list);
#else
	(void)dir; (void)prefix; (void)max_keep;
#endif
}

// finishes the recording and closes its file; says so when the file could not be written
static void CL_RecordEnd (void)
{
	int			len;
	long		bytes;
	qboolean	failed;

	len = -1;
	if (!ferror (cls.demofile))
		fwrite (&len, 4, 1, cls.demofile);
	bytes = ftell (cls.demofile);
	failed = ferror (cls.demofile) != 0;
	if (fclose (cls.demofile))
		failed = true;
	cls.demofile = NULL;
	cls.demorecording = false;
	cl_autorecord_active = false;
	if (failed)
		Com_Printf ("The recording ended: %s could not be written\n", cl_demo_name);
	else
		Com_DPrintf ("Stopped demo.\n");
	KPLOG (LA_CLIENT, LL_INFO, "demo.record", "file=%s seconds=%.1f server_frames=%d bytes=%ld map=%s", KPLog_Q (cl_demo_name),
		KPLog_Time () - cl_demo_t0, cl.frame.serverframe - cl_demo_frame0, bytes, KPLog_Q (cl.configstrings ? cl.configstrings[CL_CS_MODELS()+1] : ""));
}

// each client frame: a recording whose file could not be written ends
static void CL_RecordFrame (void)
{
	if (cls.demorecording && cls.demofile && ferror (cls.demofile))
		CL_RecordEnd ();
}

void CL_Stop_f (void)
{
	if (!cls.demorecording)
	{
		Com_Printf ("Not recording a demo.\n");
		return;
	}

	CL_RecordEnd ();
}

/*
====================
CL_RecordStart / CL_Record_f / CL_AutoRecordMaybeStart

Begins recording a demo from the current position
====================
*/
static void CL_RecordStart (const char *demoname, qboolean is_auto)
{
	char	name[MAX_OSPATH];
	static byte	buf_data[KPX_MAX_MSGLEN];
	sizebuf_t	buf;
	int		i;
	int		len;
	int		max_cs = CL_MAX_CONFIGSTRINGS ();
	int		max_edicts = CL_MAX_EDICTS ();
	int		prev_proto;
	entity_state_t	*ent;
	entity_state_t	nullstate;
	const char *subdir = (cls.serverProtocol == PROTOCOL_KPX) ? "kpx_demos" : "demos";

	if (cls.demorecording)
	{
		if (!is_auto)
			Com_Printf ("Already recording.\n");
		return;
	}

	if (cls.state != ca_active)
	{
		if (!is_auto)
			Com_Printf ("You must be in a level to record.\n");
		return;
	}

	if (is_auto)
	{
		int cap = cl_autorecord ? (int)cl_autorecord->value : 0;
		if (cap > 0)
		{
			char demdir[MAX_OSPATH];
			Com_sprintf (demdir, sizeof(demdir), "%s/%s", FS_Gamedir (), subdir);
			CL_PruneAutoDemos (demdir, "auto_", cap);
		}
		/* cap < 0 (-1): unlimited / no cap -- keep all auto-recorded demos */
	}

	if (!FS_NameInGame (demoname))
		return;

	//
	// open the demo file (Protocol 33 demos go into kpx_demos/ so classic kingpin.exe never sees incompatible P33 demos)
	//
	Com_sprintf (name, sizeof(name), "%s/%s/%s.dm2",
		FS_Gamedir(),
		subdir,
		demoname);

	Com_Printf ("%srecording to %s.\n", is_auto ? "Auto-" : "", name);		// the command's answer (the demo.record event comes when it stops)
	FS_CreatePath (name);
	cls.demofile = FS_fopen (name, "wb");
	if (!cls.demofile)
	{
		if (!is_auto)
			Com_Printf ("ERROR: couldn't open.\n");
		return;
	}
	cls.demorecording = true;
	cl_autorecord_active = is_auto;
	Com_sprintf (cl_demo_name, sizeof(cl_demo_name), "%s", name);
	cl_demo_t0 = KPLog_Time ();
	cl_demo_frame0 = cl.frame.serverframe;

	// don't start saving messages until a non-delta compressed message is received
	cls.demowaiting = true;

	//
	// write out messages to hold the startup information
	//
	SZ_Init (&buf, buf_data, (cls.serverProtocol == PROTOCOL_KPX) ? KPX_MAX_MSGLEN : MAX_MSGLEN);

	// send the serverdata
	MSG_WriteByte (&buf, svc_serverdata);
	MSG_WriteLong (&buf, (cls.serverProtocol == PROTOCOL_KPX) ? PROTOCOL_KPX : PROTOCOL_VERSION);
	if (cls.serverProtocol == PROTOCOL_KPX)
		KPX_WriteCaps (&buf, &cl.kpx_caps);
	MSG_WriteLong (&buf, 0x10000 + cl.servercount);
	MSG_WriteByte (&buf, 1);	// demos are always attract loops
	MSG_WriteString (&buf, cl.gamedir);
	MSG_WriteShort (&buf, cl.playernum);

	MSG_WriteString (&buf, cl.configstrings[CS_NAME]);

	// a kpded2 update rate other than 10: the demo says it first, as kpded2's own demos do (cl_xdl.h "upd N 1")
	if (cls.frame_msec != 100)
	{
		if (cls.sv_fps)
		{	// the server's own rate first, so playback takes the same time step (XDL_UpdateMsec)
			MSG_WriteByte (&buf, svc_stufftext);
			MSG_WriteString (&buf, va ("\x7fp fps %i\n", cls.sv_fps));
		}
		MSG_WriteByte (&buf, svc_stufftext);
		MSG_WriteString (&buf, va ("\x7fp upd %i 1\n", cls.update_fps));
	}

	// Wave 2 KPX-2: advertise KPXNET_RING64 in the demo header so playdemo/timedemo enables the
	// 64-slot frame ring before replaying frames delta-compressed 16..63 frames back.
	if (cls.kpxnet_mask & KPXNET_RING64)
	{
		MSG_WriteByte (&buf, svc_stufftext);
		MSG_WriteString (&buf, "\x7fp kpxnet 1 0\n");
	}

	// configstrings
	for (i=0 ; i<max_cs ; i++)
	{
		if (cl.configstrings[i][0])
		{
			if (buf.cursize + strlen (cl.configstrings[i]) + 32 > buf.maxsize)
			{	// write it out
				len = LittleLong (buf.cursize);
				fwrite (&len, 4, 1, cls.demofile);
				fwrite (buf.data, buf.cursize, 1, cls.demofile);
				buf.cursize = 0;
			}

			MSG_WriteByte (&buf, svc_configstring);
			MSG_WriteShort (&buf, i);
			MSG_WriteString (&buf, cl.configstrings[i]);
		}

	}

	// baselines
	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (cls.serverProtocol);
	memset (&nullstate, 0, sizeof(nullstate));
	for (i=0; i<max_edicts ; i++)
	{
		ent = &cl_entities[i].baseline;
		if (!ent->number)
			continue;

		if (buf.cursize + 256 > buf.maxsize)
		{	// write it out
			len = LittleLong (buf.cursize);
			fwrite (&len, 4, 1, cls.demofile);
			fwrite (buf.data, buf.cursize, 1, cls.demofile);
			buf.cursize = 0;
		}

		MSG_WriteByte (&buf, svc_spawnbaseline);		
		MSG_WriteDeltaEntity (&nullstate, &cl_entities[i].baseline, &buf, true, true, 0, 100);
	}
	MSG_SetWriteProtocol (prev_proto);

	MSG_WriteByte (&buf, svc_stufftext);
	MSG_WriteString (&buf, "precache\n");

	// write it to the demo file

	len = LittleLong (buf.cursize);
	fwrite (&len, 4, 1, cls.demofile);
	fwrite (buf.data, buf.cursize, 1, cls.demofile);

	// the rest of the demo file will be individual frames
}

void CL_Record_f (void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf ("record <demoname>\n");
		return;
	}
	CL_RecordStart (Cmd_Argv (1), false);
}

void CL_AutoRecordMaybeStart (void)
{
	time_t now;
	struct tm *tmv;
	const char *rawmap = "";
	const char *p, *dot;
	char mapclean[64], dname[128];
	int i, o = 0;

	if (!cl_autorecord || (int)cl_autorecord->value == 0)
		return;
	if (cl.attractloop || cls.demorecording || cls.state != ca_active)
		return;

	if (cl.configstrings && cl.configstrings[CL_CS_MODELS () + 1][0])
		rawmap = cl.configstrings[CL_CS_MODELS () + 1];
	else if (cl.configstrings && cl.configstrings[CS_NAME][0])
		rawmap = cl.configstrings[CS_NAME];

	p = rawmap;
	if (!Q_strncasecmp ((char *)p, "maps/", 5) || !Q_strncasecmp ((char *)p, "maps\\", 5))
		p += 5;
	dot = strrchr (p, '.');
	for (i = 0; p[i] && (!dot || p + i < dot) && o < (int)sizeof(mapclean) - 1; i++)
	{
		char c = p[i];
		mapclean[o++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ? c : '_';
	}
	mapclean[o] = 0;

	now = time (NULL);
	tmv = localtime (&now);
	if (tmv)
		Com_sprintf (dname, sizeof(dname), "auto_%04d%02d%02d_%02d%02d%02d_%s",
			tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday,
			tmv->tm_hour, tmv->tm_min, tmv->tm_sec, mapclean[0] ? mapclean : "map");
	else
		Com_sprintf (dname, sizeof(dname), "auto_%s", mapclean[0] ? mapclean : "map");

	CL_RecordStart (dname, true);
}

//======================================================================

/*
===================
Cmd_ForwardToServer

adds the current command line as a clc_stringcmd to the client message.
things like godmode, noclip, etc, are commands directed to the server,
so when they are typed in at the console, they will need to be forwarded.
===================
*/
void Cmd_ForwardToServer (void)
{
	char	*cmd;

	cmd = Cmd_Argv(0);
	if (cls.state <= ca_connected || *cmd == '-' || *cmd == '+')
	{
		Com_Printf ("Unknown command \"%s\"\n", cmd);
		return;
	}

	if (!Q_stricmp (cmd, "flashlight"))
	{
		extern void CL_FL_NotifyLocalToggle (void);
		CL_FL_NotifyLocalToggle ();
	}

	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	SZ_Print (&cls.netchan.message, cmd);
	if (Cmd_Argc() > 1)
	{
		SZ_Print (&cls.netchan.message, " ");
		SZ_Print (&cls.netchan.message, Cmd_Args());
	}
}

void CL_Setenv_f( void )
{
	int argc = Cmd_Argc();

	if ( argc > 2 )
	{
		char buffer[1000];
		int i;
		size_t len = 0;

		for ( i = 2; i < argc; i++ )
			len += strlen( Cmd_Argv( i ) ) + 1;

		if ( len >= sizeof(buffer) )
		{
			Com_Printf( "setenv: value too long (%d characters, at most %d)\n", (int)len, (int)sizeof(buffer) - 1 );
			return;
		}

		buffer[0] = 0;

		for ( i = 2; i < argc; i++ )
		{
			strcat( buffer, Cmd_Argv( i ) );
			strcat( buffer, " " );
		}

		Sys_Setenv( Cmd_Argv(1), buffer );
	}
	else if ( argc == 2 )
	{
		char *env = getenv( Cmd_Argv(1) );

		if ( env )
		{
			Com_Printf( "%s=%s\n", Cmd_Argv(1), env );
		}
		else
		{
			Com_Printf( "%s undefined\n", Cmd_Argv(1) );
		}
	}
}


/*
==================
CL_ForwardToServer_f
==================
*/
void CL_ForwardToServer_f (void)
{
	if (cls.state != ca_connected && cls.state != ca_active)
		return;

	// don't forward the first argument
	if (Cmd_Argc() > 1)
	{
		if (!Q_stricmp (Cmd_Argv(1), "flashlight"))
		{
			extern void CL_FL_NotifyLocalToggle (void);
			CL_FL_NotifyLocalToggle ();
		}
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		SZ_Print (&cls.netchan.message, Cmd_Args());
	}
}


/*
==================
CL_Pause_f
==================
*/
void CL_Pause_f (void)
{
	// never pause in multiplayer
	if (Cvar_VariableValue ("maxclients") > 1 || !Com_ServerState ())
	{
		Cvar_SetValue ("paused", 0);
		return;
	}

	Cvar_SetValue ("paused", !cl_paused->value);
}

/*
==================
CL_Quit_f
==================
*/
void CL_Quit_f (void)
{
	CL_Disconnect ();
	Com_Quit ();
}

/*
================
CL_Drop

Called after an ERR_DROP was thrown
================
*/
void CL_Drop (void)
{
	qboolean	try_redl;

	if (cls.state == ca_uninitialized)
		return;
	if (cls.state == ca_disconnected)
		return;

	try_redl = (cl_redownload_cvar && cl_redownload_cvar->value != 0 &&
		(cl_redl_map[0] || cl_redl_saw_pak_kick) && !cl_redl_auto_tried && cls.servername[0]);

	CL_Disconnect ();

	// drop loading plaque unless this is the initial game start
	if (cls.disable_servercount != -1)
		SCR_EndLoadingPlaque ();	// get rid of loading plaque

	cl_redl_saw_pak_kick = false;
	if (try_redl)
	{
		cl_redl_auto_tried = true;
		Cbuf_AddText ("redownload\n");
	}
}


/* Remote server archived-cvar snapshot & KPX/kpded2 capability tracking */
typedef struct cl_cvar_snap_s
{
	char		*name;
	char		*saved_value;
	char		*live_shadow;
	qboolean	server_modified;
} cl_cvar_snap_t;

static cl_cvar_snap_t	*cl_cvar_snaps = NULL;
static int				cl_cvar_snap_count = 0;
static qboolean			cl_cvar_snap_active = false;
static qboolean			cl_cvar_internal_set = false;
static qboolean			cl_stuffed_queued = false;
static qboolean			cl_server_is_extended = false;
static qboolean			cl_config_dirty = false;
static int				cl_config_dirty_time = 0;

static char *CL_DupStr (const char *s)
{
	size_t	len;
	char	*out;

	if (!s)
		s = "";
	len = strlen (s) + 1;
	out = (char *)malloc (len);
	if (out)
		memcpy (out, s, len);
	return out;
}

void CL_MarkConfigDirty (void)
{
	extern qboolean	cl_config_loaded;

	if (!cl_config_loaded || cl_config_exec_failed || cl_cvar_internal_set)
		return;
	cl_config_dirty = true;
	cl_config_dirty_time = cls.realtime;
}

static void CL_OnArchiveCvarSet (const char *name, const char *value, qboolean from_server)
{
	int	i;
	qboolean transient;

	if (!name || !name[0] || cl_cvar_internal_set)
		return;

	transient = (from_server || fs_mod_autoexec_active) ? true : false;

	if (cl_cvar_snap_active)
	{
		for (i = 0; i < cl_cvar_snap_count; i++)
		{
			if (!strcmp (cl_cvar_snaps[i].name, name))
				break;
		}
		if (i == cl_cvar_snap_count)
		{
			cl_cvar_snap_t *grown = (cl_cvar_snap_t *)realloc (cl_cvar_snaps,
				(size_t)(cl_cvar_snap_count + 1) * sizeof(cl_cvar_snap_t));
			if (grown)
			{
				cl_cvar_snaps = grown;
				cl_cvar_snaps[i].name = CL_DupStr (name);
				cl_cvar_snaps[i].saved_value = CL_DupStr (value ? value : "");
				cl_cvar_snaps[i].live_shadow = CL_DupStr (value ? value : "");
				cl_cvar_snaps[i].server_modified = transient ? true : false;
				if (cl_cvar_snaps[i].name && cl_cvar_snaps[i].saved_value && cl_cvar_snaps[i].live_shadow)
					cl_cvar_snap_count++;
				else
				{
					free (cl_cvar_snaps[i].name);
					free (cl_cvar_snaps[i].saved_value);
					free (cl_cvar_snaps[i].live_shadow);
					i = -1;
				}
			}
			else
			{
				i = -1;
			}
		}
		else if (transient)
		{
			char *n_live = CL_DupStr (value ? value : "");
			if (n_live)
			{
				free (cl_cvar_snaps[i].live_shadow);
				cl_cvar_snaps[i].live_shadow = n_live;
			}
			cl_cvar_snaps[i].server_modified = true;
		}
		else
		{
			char *n_saved = CL_DupStr (value ? value : "");
			char *n_live = CL_DupStr (value ? value : "");
			if (n_saved && n_live)
			{
				free (cl_cvar_snaps[i].saved_value);
				free (cl_cvar_snaps[i].live_shadow);
				cl_cvar_snaps[i].saved_value = n_saved;
				cl_cvar_snaps[i].live_shadow = n_live;
				cl_cvar_snaps[i].server_modified = false;
			}
			else
			{
				free (n_saved);
				free (n_live);
			}
		}
	}

	if (!transient)
		CL_MarkConfigDirty ();
}

void CL_MarkServerExtended (void)
{
	if (!cl_server_is_extended)
	{
		cl_server_is_extended = true;
		if (cls.state >= ca_connected)
			userinfo_modified = true;
	}
}

void CL_MarkStuffedQueued (void)
{
	cl_stuffed_queued = true;
}

static qboolean CL_CmdBufHasStuffed (void)
{
	return Cbuf_HasServerText ();
}

void CL_SaveStartupCvars (void)
{
	cvar_t	*var;
	int		count = 0, idx = 0;

	if (cl_cvar_snap_active)
		return;

	for (var = cvar_vars; var; var = var->next)
		if (var->flags & CVAR_ARCHIVE)
			count++;

	if (count > 0)
	{
		cl_cvar_snaps = (cl_cvar_snap_t *)calloc ((size_t)count, sizeof(cl_cvar_snap_t));
		if (!cl_cvar_snaps)
			return;
		for (var = cvar_vars; var && idx < count; var = var->next)
		{
			if (!(var->flags & CVAR_ARCHIVE))
				continue;
			cl_cvar_snaps[idx].name = CL_DupStr (var->name);
			cl_cvar_snaps[idx].saved_value = CL_DupStr (var->string);
			cl_cvar_snaps[idx].live_shadow = CL_DupStr (var->string);
			cl_cvar_snaps[idx].server_modified = false;
			if (!cl_cvar_snaps[idx].name || !cl_cvar_snaps[idx].saved_value || !cl_cvar_snaps[idx].live_shadow)
			{
				free (cl_cvar_snaps[idx].name);
				free (cl_cvar_snaps[idx].saved_value);
				free (cl_cvar_snaps[idx].live_shadow);
				continue;
			}
			idx++;
		}
		cl_cvar_snap_count = idx;
	}
	cl_cvar_snap_active = true;
}

void CL_RestoreStartupCvars (qboolean discard)
{
	int	i;

	if (!cl_cvar_snap_active)
		return;

	cl_cvar_internal_set = true;
	for (i = 0; i < cl_cvar_snap_count; i++)
	{
		if (cl_cvar_snaps[i].server_modified)
		{
			cvar_t *var = Cvar_FindVar (cl_cvar_snaps[i].name);
			if (var && !(var->flags & CVAR_NOSET) && strcmp (var->string, cl_cvar_snaps[i].saved_value) != 0)
				Cvar_Set (var->name, cl_cvar_snaps[i].saved_value);
			if (!discard)
			{
				char *n_live = CL_DupStr (cl_cvar_snaps[i].saved_value);
				if (n_live)
				{
					free (cl_cvar_snaps[i].live_shadow);
					cl_cvar_snaps[i].live_shadow = n_live;
				}
			}
			cl_cvar_snaps[i].server_modified = false;
		}
		if (discard)
		{
			free (cl_cvar_snaps[i].name);
			free (cl_cvar_snaps[i].saved_value);
			free (cl_cvar_snaps[i].live_shadow);
		}
	}
	cl_cvar_internal_set = false;
	if (discard)
	{
		free (cl_cvar_snaps);
		cl_cvar_snaps = NULL;
		cl_cvar_snap_count = 0;
		cl_cvar_snap_active = false;
	}
}

qboolean CL_HasStartupCvars (void)
{
	return cl_cvar_snap_active;
}

static void CL_WriteStartupCvars (FILE *f)
{
	cvar_t	*var;
	char	buffer[1024];

	for (var = cvar_vars; var; var = var->next)
	{
		const char *val;
		int i;

		if (!(var->flags & CVAR_ARCHIVE))
			continue;
		val = var->string;
		if (cl_cvar_snap_active)
		{
			for (i = 0; i < cl_cvar_snap_count; i++)
			{
				if (!strcmp (cl_cvar_snaps[i].name, var->name))
				{
					if (cl_cvar_snaps[i].server_modified)
						val = cl_cvar_snaps[i].saved_value;
					break;
				}
			}
		}
		Com_sprintf (buffer, sizeof(buffer), "set %s \"%s\"\n", var->name, val);
		fprintf (f, "%s", buffer);
	}
}

void CL_ExecuteCbuf (void)
{
	cl_stuffed_queued = false;
	Cbuf_Execute ();
}

static void CL_FlushStuffedCommands (void)
{
	if (!cl_stuffed_queued && !CL_CmdBufHasStuffed ())
		return;
	CL_ExecuteCbuf ();
}

static cvar_t	*cl_pistol_no_autoswitch;	// KPX client feature, sent as userinfo key "pnas" on KPX/mod servers
static cvar_t	*cl_pnas_userinfo;
static cvar_t	*cl_zoom_sens_ui;			// KPX client feature, sent as userinfo key "clzs" on KPX/mod servers
static cvar_t	*cl_clzs_userinfo;
static cvar_t	*cl_crash_radar_ui;			// KPX client feature, sent as userinfo key "crdr" on KPX/mod servers
static cvar_t	*cl_crdr_userinfo;
static cvar_t	*cl_crash_team_arms_ui;		// KPX Crash team/model 1st-person arms toggle, sent as userinfo key "ctrm"
static cvar_t	*cl_ctrm_userinfo;

qboolean CL_KPXClientOptsAllowed (void)
{
	cvar_t *cv = Cvar_FindVar ("kp_client_kpx_opts");
	return (!cv || cv->value != 0.0f) ? true : false;
}

static void CL_UserinfoAppendFit (char *info, const char *key, const char *val, size_t max_len)
{
	size_t	cur, add;

	if (!key || !key[0] || !val || !val[0])
		return;
	cur = strlen (info);
	add = 1 + strlen (key) + 1 + strlen (val);
	if (cur + add > max_len)
		return;
	Info_SetValueForKey (info, (char *)key, (char *)val);
}

static qboolean CL_UserinfoIsPriorityKey (const char *k)
{
	return (!strcmp (k, "password") || !strcmp (k, "name") || !strcmp (k, "skin")
		|| !strcmp (k, "extras") || !strcmp (k, "rate") || !strcmp (k, "fov")
		|| !strcmp (k, "msg") || !strcmp (k, "hand") || !strcmp (k, "ver")) ? true : false;
}

char *CL_Userinfo (void)
{
	static const char * const prio_keys[] = {
		"password", "name", "skin", "extras", "rate", "fov", "msg", "hand", "ver", NULL
	};
	static char	info[MAX_INFO_STRING];
	cvar_t		*var;
	qboolean	connected_extended;
	size_t		max_len;
	int			i;

	info[0] = 0;

	/* Stock 1.21 kingpin.exe parses the connect packet's userinfo through COM_Parse
	 * (MAX_TOKEN_CHARS = 128), so keep connect userinfo <= 126 bytes with core keys first.
	 * Once connected (clc_userinfo), all servers accept up to MAX_INFO_STRING (512 bytes). */
	connected_extended = (cls.state >= ca_connected
		&& (cl_server_is_extended || Com_ServerState () || cl.gamedir[0])) ? true : false;
	max_len = connected_extended ? (MAX_INFO_STRING - 1) : 126;

	for (i = 0; prio_keys[i]; i++)
	{
		var = Cvar_FindVar ((char *)prio_keys[i]);
		if (!var || !(var->flags & CVAR_USERINFO))
			continue;
		if ((!strcmp (var->name, "msg") || !strcmp (var->name, "hand")) && !strcmp (var->string, "0"))
			continue;
		CL_UserinfoAppendFit (info, var->name, var->string, MAX_INFO_STRING - 1);
	}

	for (var = cvar_vars; var; var = var->next)
	{
		if (!(var->flags & CVAR_USERINFO))
			continue;
		if (CL_UserinfoIsPriorityKey (var->name))
			continue;
		if (!strcmp (var->name, "pnas") || !strcmp (var->name, "clzs") || !strcmp (var->name, "crdr")
			|| !strcmp (var->name, "ctrm"))
			continue;
		CL_UserinfoAppendFit (info, var->name, var->string, max_len);
	}

	/* KPX-only mod feature keys: send over clc_userinfo once connected to a KPX/kpded2/mod server
	 * so vanilla 1.21 connect tokens stay well under 120 bytes. Never sent in Vanilla / Patched presets. */
	if (connected_extended && CL_KPXClientOptsAllowed ())
	{
		if (cl_pistol_no_autoswitch && cl_pistol_no_autoswitch->value)
			CL_UserinfoAppendFit (info, "pnas", "1", max_len);
		if (cl_zoom_sens_ui && cl_zoom_sens_ui->value)
			CL_UserinfoAppendFit (info, "clzs", "1", max_len);
		if (cl_crash_radar_ui && cl_crash_radar_ui->value)
			CL_UserinfoAppendFit (info, "crdr", (cls.kpxnet_mask & KPXNET_CRDR2) ? "2" : "1", max_len);
		if (cl_crash_team_arms_ui && cl_crash_team_arms_ui->value
			&& ((cls.state >= ca_active) ? FS_CrashTeamArmsActive () : FS_CrashTeamArmsPackAvailable ()))
			CL_UserinfoAppendFit (info, "ctrm", "1", max_len);
	}

	/* Report actual viewport dimensions in gl_mode (matching MH Patch's "<mode> (<W>x<H>)"
	 * convention) without mutating the archived gl_mode cvar, only when it fits within max_len. */
	if (viddef.width > 0 && viddef.height > 0)
	{
		char		modebuf[48];
		const char	*gm = Cvar_VariableString ("gl_mode");
		Com_sprintf (modebuf, sizeof(modebuf), "%s (%dx%d)", (gm && gm[0]) ? gm : "0", viddef.width, viddef.height);
		CL_UserinfoAppendFit (info, "gl_mode", modebuf, max_len);
	}
	return info;
}

static netadr_t	cl_connect_adr;		// the server being connected to (the address its replies must come from)

/*
=======================
CL_SendConnectPacket

We have gotten a challenge from the server, so try and
connect.
======================
*/
unsigned int CL_KpxNetSupportedMask (void)
{
	cvar_t	*cv_kpx_opts = Cvar_FindVar ("kp_client_kpx_opts");
	if (cv_kpx_opts && cv_kpx_opts->value == 0.0f)
		return 0;
	if (cl_kpxnet && cl_kpxnet->value == 0.0f)
		return 0;
	/* Advertise all Wave 2 extensions supported by this client (omit KPXNET_ZSNAP 0x08 since zstd is not linked). */
	return KPXNET_RING64 | KPXNET_MCMD | KPXNET_SUBTICK | KPXNET_EVRED | KPXNET_CRDR2 | KPXNET_HITCONF | KPXNET_CLKDIL | KPXNET_MOVERS;
}

qboolean CL_IsConnectedForSleep (void)
{
	return (cls.state == ca_connected || cls.state == ca_active) ? true : false;
}

void CL_SendConnectPacket (void)
{
	netadr_t	adr;
	int		port;

	if (!NET_StringToAdr (cls.servername, &adr))
	{
		Com_Printf ("Bad server address\n");
		cls.connect_time = 0;
		return;
	}
	if (adr.port == 0)
		adr.port = BigShort (PORT_SERVER);
	cl_connect_adr = adr;

	port = Cvar_VariableValue ("qport");
	userinfo_modified = false;

	CL_DownloadNewConnection ();
	// words after the userinfo tell a kpded2 server what this client takes (cl_xdl.h): " fps" a server update rate other than 10,
	// " snp" positions rounded to the nearest eighth, " cmp=1" (fast-downloads) svc_cpacket and svc_xdownload. From the community
	// patch's client; the 1999 server reads only the first four arguments of connect.
	// KPX protocol words ("modstack=1", "vote=1", "kpxopts=1", "kpxnet=<hex>") are omitted in Vanilla / Patched presets (kp_client_kpx_opts 0)
	// so Patched connects identically to Monkey Harris's Community Patch 1.21.
	{
		cvar_t		*cv_kpx_opts = Cvar_FindVar ("kp_client_kpx_opts");
		cvar_t		*cv_vote_menu = Cvar_FindVar ("cl_vote_menu");
		qboolean	allow_kpx = (!cv_kpx_opts || cv_kpx_opts->value != 0.0f) ? true : false;
		qboolean	allow_vote = (allow_kpx && (!cv_vote_menu || cv_vote_menu->value != 0.0f)) ? true : false;
		unsigned int kpxnet_mask = CL_KpxNetSupportedMask ();
		char		kpxnet_tok[24];

		if (kpxnet_mask != 0)
			Com_sprintf (kpxnet_tok, sizeof(kpxnet_tok), " kpxnet=%x", kpxnet_mask);
		else
			kpxnet_tok[0] = 0;

		Netchan_OutOfBandPrint (NS_CLIENT, adr, "connect %i %i %i \"%s\"%s%s%s%s%s%s%s%s\n",
			PROTOCOL_VERSION, port, cls.challenge, CL_Userinfo(),
			XDL_CONNECT_FPS, XDL_CONNECT_SNP,
			net_compress && net_compress->value ? XDL_CONNECT_CAP : " cmp=0",
			(allow_kpx && kp_extlimits_game && kp_extlimits_game->value) ? " kpx=1" : "",
			allow_kpx ? " modstack=1" : "",
			allow_vote ? " vote=1 vmapcat=1" : "",
			allow_kpx ? " kpxopts=1" : "",
			kpxnet_tok );
	}
}

// the connection's facts for its client.connect / client.disconnect events
static double	cl_conn_t0;			// KPLog_Time of the first connect attempt
static int		cl_conn_attempts;	// connect / getchallenge packets sent for this connection
static double	cl_connected_t;		// KPLog_Time when the server accepted (0: not connected)
int				cl_log_reconnect;	// set by a map change's reconnect (cl_parse.c svc_reconnect, CL_Reconnect_f): its events are debug
char			cl_startup_gamedir[MAX_QPATH];
qboolean		cl_remote_gamedir_changed = false;

qboolean CL_SameGamedir (const char *a, const char *b)
{
	const char *na = (a && a[0] && Q_stricmp ((char *)a, BASEDIRNAME) != 0) ? a : "";
	const char *nb = (b && b[0] && Q_stricmp ((char *)b, BASEDIRNAME) != 0) ? b : "";
	return (Q_stricmp ((char *)na, (char *)nb) == 0) ? true : false;
}
cvar_t			*cl_redownload_cvar;
cvar_t			*download_rate;
qboolean		cl_redl_saw_pak_kick = false;
qboolean		cl_redl_auto_tried = false;
#ifdef KP_OPTIONAL_RAGDOLL
static cvar_t	*kpx_version_cvar;
static cvar_t	*kpx_latest_version_cvar;
static netadr_t	cl_vercheck_adr;
static qboolean	cl_vercheck_pending = false;
static int		cl_vercheck_time = 0;
#endif

static int CL_AutoReconnectMaxCount (void)
{
	int m = cl_autoreconnect_max ? (int)cl_autoreconnect_max->value : 3;
	if (m < 1)
		m = 1;
	if (m > 10)
		m = 10;
	return m;
}

void CL_AutoReconnect_Cancel (void)
{
	cls.autoreconnect_active = false;
	cls.autoreconnect_attempt = 0;
	cls.autoreconnect_max = 0;
	cls.autoreconnect_next_ms = 0;
	cls.autoreconnect_banner_ms = 0;
}

void CL_AutoReconnect_Start (const char *server, qboolean immediate_probe)
{
	if (!server || !server[0])
		return;
	if (server != cls.servername)
	{
		strncpy (cls.servername, server, sizeof(cls.servername) - 1);
		cls.servername[sizeof(cls.servername) - 1] = 0;
	}
	cls.autoreconnect_active = true;
	cls.autoreconnect_max = CL_AutoReconnectMaxCount ();
	cls.state = ca_connecting;
	if (immediate_probe)
	{
		cls.autoreconnect_attempt = 0;
		cls.autoreconnect_next_ms = 0;
		cls.autoreconnect_banner_ms = cls.realtime + 500;
		cls.connect_time = -99999;
	}
	else
	{
		cls.autoreconnect_attempt = 1;
		cls.autoreconnect_next_ms = cls.realtime + 2000;
		cls.autoreconnect_banner_ms = cls.realtime;
		cls.connect_time = cls.realtime;
	}
}

qboolean CL_AutoReconnect_BannerVisible (void)
{
	if (!cls.autoreconnect_active || cls.state != ca_connecting)
		return false;
	if (cls.autoreconnect_attempt == 0)
		return false;
	return (cls.realtime >= cls.autoreconnect_banner_ms) ? true : false;
}

void CL_SyncPmoveRules (void)
{
	if (Com_ServerState ())
	{
		cvar_t *cv = Cvar_FindVar ("sv_pmove_rules");
		PM_SetRulesMask (cv && cv->string ? (uint32_t)strtoul (cv->string, NULL, 0) : PM_RULES_STOCK_121);
	}
	else if (cls.pm_rules_explicit)
	{
		PM_SetRulesMask (cls.pm_rules_remote);
	}
	else if (cls.kpded2_proto || (cls.snapfix && !KP_OptIsRemoteKPX ()))
	{
		PM_SetRulesMask (PM_RULES_KPDED2_DEFAULT);
	}
	else
	{
		PM_SetRulesMask (PM_RULES_STOCK_121);
	}
}

/*
=================
CL_CheckForResend

Resend a connect message if the last one has timed out
=================
*/
void CL_CheckForResend (void)
{
	netadr_t	adr;

	// if the local server is running and we aren't
	// then connect
	if (cls.state == ca_disconnected && Com_ServerState() )
	{
		cls.state = ca_connecting;
		strncpy (cls.servername, "localhost", sizeof(cls.servername)-1);
		if (!cl_conn_attempts++)
			cl_conn_t0 = KPLog_Time ();		// the client.connect event
		// we don't need a challenge on the localhost
		CL_SendConnectPacket ();
		return;
//		cls.connect_time = -99999;	// CL_CheckForResend() will fire immediately
	}

	// resend if we haven't gotten a reply yet
	if (cls.state != ca_connecting)
		return;

	if (cls.autoreconnect_active)
	{
		if (cls.autoreconnect_attempt == 0)
		{
			/* Immediate probe after svc_reconnect (normal map change: zero added delay) */
			cls.autoreconnect_attempt = 1;
			cls.autoreconnect_next_ms = cls.realtime + 2000;
			cls.autoreconnect_banner_ms = cls.realtime + 500;
		}
		else
		{
			if (cls.realtime < cls.autoreconnect_next_ms)
				return;
			if (cls.autoreconnect_attempt > cls.autoreconnect_max)
			{
				Com_Printf ("Auto-reconnect failed after %d attempt%s.\n",
					cls.autoreconnect_max, cls.autoreconnect_max == 1 ? "" : "s");
				CL_AutoReconnect_Cancel ();
				cls.state = ca_disconnected;
				return;
			}
			cls.autoreconnect_attempt++;
			if (cls.autoreconnect_attempt <= cls.autoreconnect_max)
				cls.autoreconnect_next_ms = cls.realtime + 2000 * cls.autoreconnect_attempt;
			else
				cls.autoreconnect_next_ms = cls.realtime + 3000;
		}
	}
	else if (cls.realtime - cls.connect_time < 3000)
		return;

	if (!NET_StringToAdr (cls.servername, &adr))
	{
		Com_Printf ("Bad server address\n");
		cls.state = ca_disconnected;
		return;
	}
	if (adr.port == 0)
		adr.port = BigShort (PORT_SERVER);

	cl_connect_adr = adr;
	cls.connect_time = cls.realtime;	// for retransmit requests

	// the first attempt answers the connect command; retries and the reconnects of a map change are debug
	// (the client.connect event says how it went)
	if (!cl_conn_attempts++)
		cl_conn_t0 = KPLog_Time ();
	if (cl_conn_attempts == 1 && !cl_log_reconnect)
		Com_Printf ("Connecting to %s...\n", cls.servername);
	else
		Com_DPrintf ("Connecting to %s... (attempt %d)\n", cls.servername, cl_conn_attempts);

	Netchan_OutOfBandPrint (NS_CLIENT, adr, "getchallenge\n");
#ifdef KP_OPTIONAL_RAGDOLL
	if (adr.type != NA_LOOPBACK && cl_conn_attempts == 1)
	{
		cl_vercheck_adr = adr;
		cl_vercheck_pending = true;
		cl_vercheck_time = cls.realtime;
		Netchan_OutOfBandPrint (NS_CLIENT, adr, "status\n");
	}
#endif
}


/*
================
CL_Connect_f

================
*/
void CL_Connect_f (void)
{
	char	*server;

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("usage: connect <server>\n");
		return;	
	}
	
	M_ForceMenuOff ();
	if (Com_ServerState ())
	{	// if running a local server, kill it and reissue
		SV_Shutdown ("Server quit\n", false);
	}
	else
	{
		CL_Disconnect ();
	}

	server = Cmd_Argv (1);

	NET_Config (true);		// allow remote

	CL_Disconnect ();
	CL_AutoReconnect_Cancel ();

	cls.state = ca_connecting;
	cl_connect_adr.type = NA_BROADCAST;		// no reply is accepted until CL_CheckForResend has resolved the name
	strncpy (cls.servername, server, sizeof(cls.servername)-1);
	cl_redl_auto_tried = false;
	cl_redl_saw_pak_kick = false;
	cls.connect_time = -99999;	// CL_CheckForResend() will fire immediately
}


/*
=====================
CL_Rcon_f

  Send the rest of the command line over as
  an unconnected command.
=====================
*/
void CL_Rcon_f (void)
{
	char	message[1024];
	int		i;
	netadr_t	to;

	if (!rcon_client_password->string)
	{
		Com_Printf ("You must set 'rcon_password' before\n"
					"issuing an rcon command.\n");
		return;
	}

	message[0] = (char)255;
	message[1] = (char)255;
	message[2] = (char)255;
	message[3] = (char)255;
	message[4] = 0;

	NET_Config (true);		// allow remote

	strcat (message, "rcon ");

	strcat (message, rcon_client_password->string);
	strcat (message, " ");

	for (i=1 ; i<Cmd_Argc() ; i++)
	{
		strcat (message, Cmd_Argv(i));
		strcat (message, " ");
	}

	if (cls.state >= ca_connected)
		to = cls.netchan.remote_address;
	else
	{
		if (!strlen(rcon_address->string))
		{
			Com_Printf ("You must either be connected,\n"
						"or set the 'rcon_address' cvar\n"
						"to issue rcon commands\n");

			return;
		}
		NET_StringToAdr (rcon_address->string, &to);
		if (to.port == 0)
			to.port = BigShort (PORT_SERVER);
	}
	
	NET_SendPacket (NS_CLIENT, strlen(message)+1, message, to);
}


/*
=====================
CL_ClearState

=====================
*/
void CL_ClearState (void)
{
	extern void CL_FreeFlameChains (void);
	extern void CL_ClearFlashlightSmooth (void);
	extern void CL_Hurt_Clear (void);
	extern void CL_Vote_ClearState (void);
	extern void CL_EntColor_Clear (void);
	S_StopAllSounds ();
	CL_ClearEffects ();
	CL_FreeFlameChains ();
	CL_ClearFlashlightSmooth ();
	CL_VR_OnMapClear ();
	CL_Reload_Clear ();
	CL_Hurt_Clear ();
	CL_Vote_ClearState ();
	CL_EntColor_Clear ();
	CL_KPX_FX_Clear ();		// item timers, Protocol 32 entity scales, dollar bills, Bagman banner: per map and connection
	CL_JumpPredictReset ();	// KPX s_jump_timing: reset predicted jump audio & server-echo dedup queue
	CL_PredictReset ();		// KPX Ablation 6b: reset committed origin sequence ring & step smoothing statics
	CL_Input_ResetPhysics ();	// KPX cl_fps_physics: reset jump input latch across map/disconnect transitions
	CL_Input_ClearActivate ();	// KPX: never carry held +activate across map/disconnect transitions
	CL_PhysSched_Clear ();	// KPX cl_fps_physics: reset fixed-timestep physics accumulator
	CL_InterpAuto_Reset ();	// KPX Step 5a 1.3: reset adaptive snapshot interp EWMA/target
	CL_ParseResetConnection ();	// KPX Step 6.3: reset per-connection inflate fallback flag & Wave 2 evred dedup
	cls.kpxnet_mask = 0;		// KPX Wave 2 WC-1: reset per-map until server re-offers "\x7Fp kpxnet"
	cls.kpxnet_dict_id = 0;
	cls.update_mask = UPDATE_MASK;
	cls.clk_dil_ppm = 0;
	cls.last_sent_ilrp = -1;
	cls.last_ilrp_rt = 0;
	KP_OptReset ();			// remote server options: a KPX server sends them again after each serverdata (sv_user.c SV_New_f)
	CL_SyncPmoveRules ();	// KPX Step 5a 1.2: keep pmove_rules synchronized with server/local state
	cl_demo_look_angles[0] = 0.0f;
	cl_demo_look_angles[1] = 0.0f;
	CL_ClearTEnts ();

// wipe the entire cl structure
	CL_FreeStatePools ();
	cl_num_lightflares = 0;
	cl_num_juniors = 0;

// wipe the entire cl structure
	memset (&cl, 0, sizeof(cl));
	cl_model_clip_gen = 0;
	CL_AllocStatePools (NULL);
	if (cl_entities && cl_max_entities > 0)
		memset (cl_entities, 0, sizeof(centity_t) * (size_t)cl_max_entities);
	if (cl_ent_hist && cl_max_entities > 0)
		memset (cl_ent_hist, 0, sizeof(cent_hist_ring_t) * (size_t)cl_max_entities);
	CL_AnimClear ();
	CL_AnimLerpReset ();
	CL_FlamesClear ();
	CL_ViewEaseClear ();
	CL_CasingsClear ();

	SZ_Clear (&cls.netchan.message);

	cl_server_is_extended = false;
	cl_player_entity_ptr = NULL;
}

/*
=====================
CL_Disconnect

Goes from a connected state to full screen console state
Sends a disconnect message to the server
This is also called on Com_Error, so it shouldn't cause any errors
=====================
*/
static int	cl_redl_reconnecting;	// `redownload` is reconnecting: CL_Disconnect keeps cl_redownload

void CL_Disconnect (void)
{
	byte	final[32];

	fs_mod_autoexec_active = false;
#ifdef KP_OPTIONAL_RAGDOLL
	cl_vercheck_pending = false;
#endif
	CL_AutoReconnect_Cancel ();
	if (cls.state == ca_disconnected)
		return;

	// one client.disconnect event: why (com_drop_reason: user, server, error, reconnect;
	// "other" for a quit or a new connect), from where, how long the connection lasted. A map change's reconnect is debug.
	{
		const char	*reason = com_drop_reason ? com_drop_reason : cl_log_reconnect ? "reconnect" : "other";
		int			level = !strcmp (reason, "reconnect") ? LL_DEBUG : LL_INFO;

		if (KPLOG_ON (LA_CLIENT, level))
		{
			char	err[300] = "";

			if (!strcmp (reason, "error") || !strcmp (reason, "server"))
				Com_sprintf (err, sizeof(err), " msg=%s", KPLog_Q (com_drop_msg));
			KPLOG (LA_CLIENT, level, "client.disconnect", "reason=%s server=%s map=%s seconds=%.1f demo=%d%s", reason,
				KPLog_Q (cls.servername[0] ? cls.servername : "-"),
				KPLog_Q ((cl.configstrings && cl.configstrings[CL_CS_MODELS()+1][0]) ? cl.configstrings[CL_CS_MODELS()+1] : "-"),
				cl_connected_t > 0 ? KPLog_Time () - cl_connected_t : 0.0, cl.attractloop ? 1 : 0, err);
		}
		cl_connected_t = 0;
		cl_conn_attempts = 0;
	}

	if (cl_timedemo && cl_timedemo->value)
	{
		int	time;
		
		time = Sys_Milliseconds () - cl.timedemo_start;
		if (time > 0)
			Com_Printf ("%i frames, %3.1f seconds: %3.1f fps\n", cl.timedemo_frames,
			time/1000.0, cl.timedemo_frames*1000.0 / time);
	}

	VectorClear (cl.refdef.blend);
	re.CinematicSetPalette(NULL);

	if (!M_IsServerBrowserOpen ())
		M_ForceMenuOff ();

	Key_RestoreServerBindings ();

	cls.connect_time = 0;

	SCR_StopCinematic ();

	if (cls.demorecording)
		CL_Stop_f ();

	CL_DownloadClearMissing ();		// the next server may have those files
	CL_DownloadClearNewModels ();

	// send a disconnect message to the server
	final[0] = clc_stringcmd;
	strcpy ((char *)final+1, "disconnect");
	Netchan_Transmit (&cls.netchan, strlen((char *)final), final);
	Netchan_Transmit (&cls.netchan, strlen((char *)final), final);
	Netchan_Transmit (&cls.netchan, strlen((char *)final), final);

	CL_ClearState ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_disconnect ();
#endif
	{
		extern char cl_server_rgt[MAX_QPATH];
		cl_server_rgt[0] = 0;
	}
	if (!Com_ServerState ())
	{
		qboolean restoring_local = (!cl_redl_reconnecting &&
			(!cl_log_reconnect || (com_drop_reason && !strcmp (com_drop_reason, "user")))) ? true : false;
		qboolean will_switch_game = (restoring_local && cl_remote_gamedir_changed && fs_gamedirvar
			&& !CL_SameGamedir (fs_gamedirvar->string, cl_startup_gamedir)) ? true : false;

		if (restoring_local)
			FS_SetRemoteModActive (false, !will_switch_game);
		FS_SetServerModStack (NULL);
		if (restoring_local)
		{
			CL_ModBinds_Flush ();
			if (cl_remote_gamedir_changed)
			{
				if (will_switch_game)
					Cvar_Set ("game", cl_startup_gamedir);
				cl_remote_gamedir_changed = false;
			}
			if (Key_HasStartupBindings ())
				Key_RestoreStartupBindings (true);
			if (CL_HasStartupCvars ())
				CL_RestoreStartupCvars (true);
			if (cl_config_dirty)
				CL_WriteConfiguration ();
		}
	}
	Netchan_FreeKPX (&cls.netchan);
	CL_ResetServerRate ();

	// stop download
	if (cls.download) {
		fclose(cls.download);
		cls.download = NULL;
	}
	CL_DownloadSetPending (false);
	CL_DownloadNewConnection ();		// fast-downloads: forget the kpded2 transfer and the request pacing (also calls CL_ResetServerRate)
	CL_DownloadClearRefreshed ();
	if (!cl_redl_reconnecting)
	{
		cl_redownload_active = 0;
		cl_redl_force_file[0] = 0;
	}

	cls.state = ca_disconnected;
}

void CL_Disconnect_f (void)
{
	com_drop_reason = "user";	// the drop below is the user's choice, not an error (Com_Error, client.disconnect)
	Com_Error (ERR_DROP, "Disconnected from server");
}


/*
=================
CL_Changing_f

Just sent as a hint to the client that they should
drop to full console
=================
*/
void CL_Changing_f (void)
{
	//ZOID
	//if we are downloading, we don't change!  This so we don't suddenly stop downloading a map
	if (cls.download)
		return;

	if (cls.demorecording && cl_autorecord_active)
		CL_Stop_f ();

	SCR_BeginLoadingPlaque ();
	cls.state = ca_connected;	// not active anymore, but not disconnected
	Com_DPrintf ("\nChanging map...\n");		// the map.load event says how it went
	cl_log_reconnect = 1;
}


/*
=================
CL_Reconnect_f

The server is changing levels
=================
*/
void CL_Reconnect_f (void)
{
	//ZOID
	//if we are downloading, we don't change!  This so we don't suddenly stop downloading a map
	if (cls.download)
		return;

	S_StopAllSounds ();
	SCR_StopCinematic ();
	cl_log_reconnect = 1;		// a reconnect's disconnect/connect events are debug (map.load tells how it went)
	if (cls.state == ca_connected) {
		Com_DPrintf ("reconnecting...\n");
		cls.state = ca_connected;
		cls.serverProtocol = PROTOCOL_VERSION;
		if ((kp_extlimits_game && kp_extlimits_game->value)
			|| (cls.netchan.remote_address.type == NA_LOOPBACK && SV_DemoPlaying ()))
			Netchan_EnableKPX (&cls.netchan, KPX_MAX_MSGLEN);
		MSG_WriteChar (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message, "new");
		return;
	}

	if (*cls.servername) {
		if (cls.state >= ca_connected) {
			CL_Disconnect();
			cls.connect_time = cls.realtime - 1500;
		} else
			cls.connect_time = -99999; // fire immediately

		cls.state = ca_connecting;
		Com_DPrintf ("reconnecting...\n");
	}
}

/*
=================
Server pings: the time each "info" packet was sent, so a reply shows its round trip in the Join Server menu.
A reply from an address not in the table (a broadcast answer) is timed from the broadcast.
=================
*/
#define CL_MAX_SERVERLIST	256				// servers.txt entries pinged at most
#define CL_MAX_ADDRESSBOOK	127				// address book cvars adr0 .. adr126 pinged (the menu edits the first few)
#define CL_MAX_PINGSENT		(CL_MAX_ADDRESSBOOK + CL_MAX_SERVERLIST + 4)

static struct
{
	netadr_t	adr;		// the address the packet went to (for a GameSpy query: the query address)
	int			time;		// when it was sent
	int			gs;			// a GameSpy "\info\" query (servers.txt), not a Quake II info packet
	int			players_queried;	// 1 after sending lightweight "\players\" follow-up to exclude bots
	int			ping;		// round trip of the first reply, -1 until one came
	srvl_gs_t	acc;		// what the reply datagrams said so far
}	cl_pingsent[CL_MAX_PINGSENT];
static int		cl_numpingsent;
static int		cl_broadcast_time;
static qboolean	cl_vote_quiet_ping;

// While the Join Server menu is open, the addresses of the last search that have not answered are asked again: at most
// CL_PING_REFRESHES times after a search, CL_PING_REFRESH_MS apart, among the first CL_PING_REFRESH_MAX addresses pinged.
#define CL_PING_REFRESHES		2
#define CL_PING_REFRESH_MS		1000
#define CL_PING_REFRESH_MAX		50
static int		cl_refreshes_done;
static int		cl_refresh_time;

static void CL_NotePingSent (netadr_t adr, int gs)
{
	if (cl_numpingsent < CL_MAX_PINGSENT)
	{
		cl_pingsent[cl_numpingsent].adr = adr;
		cl_pingsent[cl_numpingsent].time = Sys_Milliseconds ();
		cl_pingsent[cl_numpingsent].gs = gs;
		cl_pingsent[cl_numpingsent].players_queried = 0;
		cl_pingsent[cl_numpingsent].ping = -1;
		SRVL_GSInit (&cl_pingsent[cl_numpingsent].acc);
		cl_numpingsent++;
	}
}

// servers.txt lists GameSpy query ports: a plain datagram "\info\" with no 0xffffffff header (see cl_srvlist.h).
// \info\ returns hostname, hostport, mapname, gametype, numplayers, maxplayers in ~170 bytes; \status\ packs the
// full player list into a single datagram that exceeds MAX_MSGLEN (1400 bytes) on busy servers and drops with WSAEMSGSIZE.
static void CL_SendQuery (netadr_t adr, int gs)
{
	if (gs)
		NET_SendPacket (NS_CLIENT, 6, "\\info\\", adr);
	else
		Netchan_OutOfBandPrint (NS_CLIENT, adr, "info %i", PROTOCOL_VERSION);
}

static void CL_SendInfoPing (netadr_t adr)
{
	CL_SendQuery (adr, 0);
	CL_NotePingSent (adr, 0);
}

static void CL_SendGameSpyQuery (netadr_t adr)
{
	CL_SendQuery (adr, 1);
	CL_NotePingSent (adr, 1);
}

/*
=================
CL_GameSpyReply

A datagram that does not start with 0xffffffff, from an address we sent a GameSpy query to: merge it into that
server's record and show the server in the Join Server menu at its game address (hostport, else query port + 10).
Returns false when the packet is not such a reply.
=================
*/
static qboolean CL_GameSpyReply (void)
{
	int			i, now, queryport, gameport;
	char		info[96], hostbuf[64];
	netadr_t	gadr;
	srvl_gs_t	*gs;

	if (net_message.cursize < 2 || net_message.data[0] != '\\')
		return false;
	for (i = 0; i < cl_numpingsent; i++)
		if (cl_pingsent[i].gs && NET_CompareAdr (cl_pingsent[i].adr, net_from))
			break;
	if (i == cl_numpingsent)
		return false;

	now = Sys_Milliseconds ();
	gs = &cl_pingsent[i].acc;
	if (SRVL_GSParse (gs, (char *)net_message.data, net_message.cursize) <= 0 || !gs->gotany)
		return true;			// ours, but nothing usable in it

	if (cl_pingsent[i].ping < 0)	// the first datagram times the round trip; the later parts of a split reply do not
	{
		cl_pingsent[i].ping = now - cl_pingsent[i].time;
		if (cl_pingsent[i].ping < 0)
			cl_pingsent[i].ping = 0;
	}

	gadr = net_from;
	queryport = (unsigned short)BigShort (net_from.port);
	gameport = SRVL_GSGamePort (gs, queryport);
	gadr.port = BigShort ((short)gameport);

	{
		int humans = SRVL_GSHumanPlayers (gs);

		/* If a legacy server reported players in \info\ without \numhumans\, query \players\
		 * once (~55 B/player, well under MAX_MSGLEN) so '+' / 0xAB bots are excluded cleanly. */
		if (gs->numplayers > 0 && gs->numhumans < 0 && gs->seen_players == 0 && !cl_pingsent[i].players_queried)
		{
			cl_pingsent[i].players_queried = 1;
			NET_SendPacket (NS_CLIENT, 9, "\\players\\", net_from);
		}

		Com_sprintf (hostbuf, sizeof(hostbuf), "%s", gs->hostname[0] ? gs->hostname : NET_AdrToString (gadr));
		Com_sprintf (info, sizeof(info), "%s %s %2i/%2i", hostbuf, gs->mapname[0] ? gs->mapname : "-",
			humans < 0 ? 0 : humans, gs->maxplayers < 0 ? 0 : gs->maxplayers);
		M_AddToServerList (gadr, info, cl_pingsent[i].ping, gs->gametype);
		CL_Vote_ObserveServer (&gadr, hostbuf, gs->mapname, gs->gametype,
			humans, gs->maxplayers, cl_pingsent[i].ping);
	}
	return true;
}

static qboolean CL_PingAlreadySent (netadr_t adr)
{
	int		i;

	for (i = 0; i < cl_numpingsent; i++)
		if (NET_CompareAdr (cl_pingsent[i].adr, adr))
			return true;
	return false;
}

/*
=================
CL_ParseStatusMessage

Handle a reply from a ping
=================
*/
void CL_ParseStatusMessage (void)
{
	char	*s;
	char	name[64], map[32];
	int		i, ping = -1, t0 = 0, num = -1, max = -1;

	s = MSG_ReadString(&net_message);

	if (!cl_vote_quiet_ping)
		Com_Printf ("%s\n", s);

	for (i = 0; i < cl_numpingsent; i++)
		if (NET_CompareAdr (cl_pingsent[i].adr, net_from))
		{
			t0 = cl_pingsent[i].time;
			break;
		}
	if (!t0)
		t0 = cl_broadcast_time;
	if (t0)
	{
		ping = Sys_Milliseconds () - t0;
		if (ping < 0)
			ping = 0;
	}
	if (i < cl_numpingsent && cl_pingsent[i].ping < 0)
		cl_pingsent[i].ping = ping;
	M_AddToServerList (net_from, s, ping, NULL);
	SRVL_SplitInfo (s, name, sizeof(name), map, sizeof(map), &num, &max);
	CL_Vote_ObserveServer (&net_from, name[0] ? name : NET_AdrToString (net_from), map, "", num, max, ping);
}


/*
=================
The list file (cvar cl_serverlist, default kpx_servers.txt in the write base directory): where KPX saves the master's list without
touching regular Kingpin / MH Patch's servers.txt. On read, falls back read-only to <basedir>/servers.txt if kpx_servers.txt is absent.
Returns false when the list is turned off (empty value).
=================
*/
static qboolean CL_ServerListWritePath (char *path, int size)
{
	cvar_t	*cv = Cvar_Get ("cl_serverlist", "kpx_servers.txt", 0);

	if (!cv->string[0])
		return false;
	if (cv->string[0] == '/' || cv->string[0] == '\\' || (cv->string[0] && cv->string[1] == ':'))
		Com_sprintf (path, size, "%s", cv->string);
	else
		Com_sprintf (path, size, "%s/%s", FS_WriteBasedir (), cv->string);
	return true;
}

static qboolean CL_ServerListReadPath (char *path, int size)
{
	cvar_t	*cv = Cvar_Get ("cl_serverlist", "kpx_servers.txt", 0);
	FILE	*f;

	if (!CL_ServerListWritePath (path, size))
		return false;
	f = fopen (path, "rb");
	if (f)
	{
		fclose (f);
		return true;
	}
	if (!Q_stricmp (cv->string, "kpx_servers.txt"))
	{
		char legacy[MAX_OSPATH];
		Com_sprintf (legacy, sizeof(legacy), "%s/servers.txt", FS_Basedir ());
		f = fopen (legacy, "rb");
		if (f)
		{
			fclose (f);
			Com_sprintf (path, size, "%s", legacy);
			return true;
		}
	}
	else if (!(cv->string[0] == '/' || cv->string[0] == '\\' || (cv->string[0] && cv->string[1] == ':'))
		&& Q_stricmp ((char *)FS_WriteBasedir (), (char *)FS_Basedir ()) != 0)
	{
		char basepath[MAX_OSPATH];
		Com_sprintf (basepath, sizeof(basepath), "%s/%s", FS_Basedir (), cv->string);
		f = fopen (basepath, "rb");
		if (f)
		{
			fclose (f);
			Com_sprintf (path, size, "%s", basepath);
			return true;
		}
	}
	return true;
}

/*
=================
CL_ServerListReport

A bad or ignored line of servers.txt: said once on the console (not again while the file keeps its contents)
=================
*/
static void CL_ServerListReport (void *ctx, int line, const char *msg)
{
	if (*(int *)ctx)
		Com_Printf ("%s:%i: %s\n", ((char *)ctx) + sizeof(int), line, msg);
}

/*
=================
CL_PingServerList

Sends a GameSpy status query (the list holds query ports) to every address of the list file (cvar cl_serverlist, default servers.txt, in the base directory;
empty = off), except those already pinged (address book, earlier lines).
=================
*/
static void CL_PingServerList (void)
{
	static srvl_entry_t	entries[CL_MAX_SERVERLIST];
	static unsigned		reported_sig;
	static int			reported_once;
	struct { int say; char name[MAX_OSPATH + 8]; } rctx;
	cvar_t		*cv;
	char		path[MAX_OSPATH];
	FILE		*f;
	char		*buf;
	long		len;
	int			n, total, i, sent = 0, dup = 0, bad = 0;
	unsigned	sig;
	cv = Cvar_Get ("cl_serverlist", "kpx_servers.txt", 0);
	if (!CL_ServerListReadPath (path, sizeof(path)))
		return;

	f = FS_fopen (path, "rb");
	if (!f)
	{
		if (Q_stricmp (cv->string, "kpx_servers.txt"))		// the default file is optional; a name the player chose must exist
			Com_Printf ("cl_serverlist: cannot open %s\n", path);
		return;
	}
	fseek (f, 0, SEEK_END);
	len = ftell (f);
	fseek (f, 0, SEEK_SET);
	if (len < 0 || len > 1024 * 1024)
	{
		fclose (f);
		Com_Printf ("%s: %s (limit 1 MB); no servers from the list\n", path, len < 0 ? "unreadable" : "file too large");
		return;
	}
	buf = Z_Malloc (len + 1);
	if ((long)fread (buf, 1, len, f) != len)
	{
		fclose (f);
		Z_Free (buf);
		Com_Printf ("%s: read error; no servers from the list\n", path);
		return;
	}
	fclose (f);
	buf[len] = 0;

	// report bad lines only when the file's contents changed since the last report
	sig = 2166136261u;
	for (i = 0; i < len; i++)
		sig = (sig ^ (unsigned char)buf[i]) * 16777619u;
	sig ^= (unsigned)len;
	rctx.say = !reported_once || sig != reported_sig;
	reported_once = 1;
	reported_sig = sig;
	Com_sprintf (rctx.name, sizeof(rctx.name), "%s", cv->string);

	n = SRVL_Parse (buf, (int)len, entries, CL_MAX_SERVERLIST, &total, CL_ServerListReport, &rctx);
	Z_Free (buf);
	if (total > n && rctx.say)
		Com_Printf ("%s: %i entries, only the first %i are used\n", cv->string, total, n);

	for (i = 0; i < n; i++)
	{
		netadr_t	adr;

		if (!NET_StringToAdr (entries[i].text, &adr))
		{
			bad++;
			if (rctx.say)
				Com_Printf ("%s:%i: cannot resolve %s\n", cv->string, entries[i].line, entries[i].text);
			continue;
		}
		if (!adr.port)
			adr.port = BigShort(PORT_SERVER);
		if (CL_PingAlreadySent (adr))
		{
			dup++;
			continue;
		}
		CL_SendGameSpyQuery (adr);
		sent++;
	}
	if (!cl_vote_quiet_ping)
		Com_Printf ("querying %i servers from %s (%i already pinged, %i unresolved)\n", sent, cv->string, dup, bad);
}


/*
=================
The master server (community patch readme "Internet server browsing"): "Join server" asks cl_master (default master.kingpin.info) for the live
list, in a background thread (cl_master.c). The servers of servers.txt are queried at once, so the menu fills while the master is asked; when the
list arrives it is saved to servers.txt and the servers not queried yet are queried. A master that does not answer leaves servers.txt as it is.
=================
*/
static int CL_FileSame (const char *path, const char *text, int len)
{
	FILE	*f = FS_fopen (path, "rb");
	char	*buf;
	int		same = 0;

	if (!f)
		return 0;
	buf = Z_Malloc (len + 2);
	same = ((int)fread (buf, 1, len + 1, f) == len) && !memcmp (buf, text, len);
	Z_Free (buf);
	fclose (f);
	return same;
}

/*
Writes the list atomically: a temp file first, the old file kept as <path>.bak (the one before it is dropped), then the rename. An unchanged list is
not written. Returns 1 when written, 0 when unchanged, -1 on an error (said on the console; the old file is left in place or restored).
*/
static int CL_WriteServerListFile (const char *path, const char *text, int len)
{
	char	tmp[MAX_OSPATH + 8], bak[MAX_OSPATH + 8];
	FILE	*f;
	int		ok, err;

	if (strlen (path) + 5 >= sizeof(tmp))
	{
		Com_Printf ("%s: the path is too long to save the list\n", path);
		return -1;
	}
	if (CL_FileSame (path, text, len))
		return 0;
	FS_CreatePath ((char *)path);
	sprintf (tmp, "%s.tmp", path);
	sprintf (bak, "%s.bak", path);
	errno = 0;
	f = FS_fopen (tmp, "wb");
	ok = f && (int)fwrite (text, 1, len, f) == len && !fflush (f);
	err = errno;
	if (f && fclose (f) && ok)
	{
		ok = 0;
		err = errno;
	}
	if (!ok)
	{
		Com_Printf ("%s: cannot write the server list (%s); the old file is kept\n", tmp, err ? strerror (err) : "write failed");
		FS_remove (tmp);
		return -1;
	}
	f = FS_fopen (path, "rb");
	if (f)
	{
		fclose (f);
		FS_remove (bak);
		if (FS_rename (path, bak))
		{
			Com_Printf ("%s: cannot keep the old list as %s; the new list is not saved\n", path, bak);
			FS_remove (tmp);
			return -1;
		}
	}
	if (FS_rename (tmp, path))
	{
		Com_Printf ("%s: cannot put the new list in place (%s)\n", path, strerror (errno));
		FS_rename (bak, path);		// put the old one back
		FS_remove (tmp);
		return -1;
	}
	return 1;
}

static void CL_MasterReport (void *ctx, int line, const char *msg)
{
	Com_Printf ("master list, entry %i: %s\n", line, msg);
}

static void CL_MasterPoll (void)
{
	static srvl_entry_t	entries[CL_MAX_SERVERLIST];
	const char	*data, *spec;
	char		err[200], path[MAX_OSPATH], text[CL_MAX_SERVERLIST * (SRVL_MAX_ADDR + 2) + 512];
	int			len, r, n, total, final, i, sent = 0, dup = 0, bad = 0, w;

	r = CL_MasterResult (&data, &len, err, sizeof(err));
	if (!r)
		return;
	spec = CL_MasterSpec ();
	if (r < 0)
	{
		if (!cl_vote_quiet_ping)
			Com_Printf ("master server %s: %s; the saved list is used\n", spec, err);
		return;
	}
	n = SRVL_MasterParseList (data, len, entries, CL_MAX_SERVERLIST, &total, &final, CL_MasterReport, NULL);
	CL_MasterDone ();
	if (n == 0)
	{
		if (!cl_vote_quiet_ping)
			Com_Printf ("master server %s: no servers in the reply; the saved list is used\n", spec);
		return;
	}
	if (!cl_vote_quiet_ping)
		Com_Printf ("master server %s: %i servers%s\n", spec, total, final ? "" : " (the reply was cut off)");
	if (total > n && !cl_vote_quiet_ping)
		Com_Printf ("master server: only the first %i are used\n", n);

	// save it as the fallback copy, only a complete reply
	if (final && CL_ServerListWritePath (path, sizeof(path)))
	{
		w = SRVL_FormatList (text, sizeof(text), entries, n, spec);
		if (w > 0)
		{
			r = CL_WriteServerListFile (path, text, w);
			if (r > 0 && !cl_vote_quiet_ping)
				Com_Printf ("saved the list to %s (the previous one is %s.bak)\n", path, path);
		}
	}

	// query the ones not queried yet (servers.txt may have had them)
	for (i = 0; i < n; i++)
	{
		netadr_t	adr;

		if (!NET_StringToAdr (entries[i].text, &adr))
		{
			bad++;
			continue;
		}
		if (!adr.port)
			adr.port = BigShort(PORT_SERVER);
		if (CL_PingAlreadySent (adr))
		{
			dup++;
			continue;
		}
		CL_SendGameSpyQuery (adr);
		sent++;
	}
	if (!cl_vote_quiet_ping)
		Com_Printf ("querying %i more servers from the master (%i already pinged, %i unresolved)\n", sent, dup, bad);
}

static void CL_MasterRefresh (void)
{
	static int	last_start;
	int			now = Sys_Milliseconds ();

	if (!cl_master || !cl_master->string[0])
		return;
	if (last_start && now - last_start < CL_SEARCH_INTERVAL)
		return;				// asked a moment ago
	if (CL_MasterStart (cl_master->string, Com_VersionString ()))
	{
		last_start = now;
		if (!cl_vote_quiet_ping)
			Com_Printf ("asking the master server %s for the server list...\n", cl_master->string);
	}
}

/*
=================
CL_PingServersInternal
=================
*/
static void CL_PingServersInternal (qboolean quiet)
{
	int			i;
	netadr_t	adr;
	char		name[32];
	char		*adrstring;
	cvar_t		*noudp;
	cvar_t		*noipx;

	cl_vote_quiet_ping = quiet;
	NET_Config (true);		// allow remote

	cl_numpingsent = 0;
	cl_broadcast_time = Sys_Milliseconds ();
	cl_refreshes_done = 0;
	cl_refresh_time = cl_broadcast_time;

	// send a broadcast packet
	if (!quiet)
		Com_Printf ("pinging broadcast...\n");

	noudp = Cvar_Get ("noudp", "0", CVAR_NOSET);
	if (!noudp->value)
	{
		adr.type = NA_BROADCAST;
		adr.port = BigShort(PORT_SERVER);
		Netchan_OutOfBandPrint (NS_CLIENT, adr, "info %i", PROTOCOL_VERSION);
	}

	noipx = Cvar_Get ("noipx", "0", CVAR_NOSET);
	if (!noipx->value)
	{
		adr.type = NA_BROADCAST_IPX;
		adr.port = BigShort(PORT_SERVER);
		Netchan_OutOfBandPrint (NS_CLIENT, adr, "info %i", PROTOCOL_VERSION);
	}

	// send a packet to each address book entry
	for (i=0 ; i<CL_MAX_ADDRESSBOOK ; i++)
	{
		Com_sprintf (name, sizeof(name), "adr%i", i);
		adrstring = Cvar_VariableString (name);
		if (!adrstring || !adrstring[0])
			continue;

		if (!NET_StringToAdr (adrstring, &adr))
		{
			if (!quiet)
				Com_Printf ("Bad address: %s\n", adrstring);
			continue;
		}
		if (!adr.port)
			adr.port = BigShort(PORT_SERVER);
		if (CL_PingAlreadySent (adr))
			continue;
		if (!quiet)
			Com_Printf ("pinging %s...\n", adrstring);
		CL_SendInfoPing (adr);
	}

	// and to each address of servers.txt
	CL_PingServerList ();

	// and the master server's list, when it arrives (in the background)
	CL_MasterRefresh ();
}

void CL_PingServers_f (void)
{
	CL_PingServersInternal (false);
}

void CL_RefreshPublicServers (void)
{
	CL_PingServersInternal (true);
}


/*
=================
CL_RefreshServerPings

Called while the Join Server menu is drawn: sends the query of the last search again (an "info" packet, or the "\status\"
query of a servers.txt entry) to each address that has not answered yet, once a second, twice after each search. Its reply
is timed from this send.
=================
*/
void CL_RefreshServerPings (void)
{
	int		i, n, now;

	if (cl_refreshes_done >= CL_PING_REFRESHES || !cl_numpingsent)
		return;
	now = Sys_Milliseconds ();
	if (now - cl_refresh_time < CL_PING_REFRESH_MS)
		return;
	cl_refresh_time = now;
	cl_refreshes_done++;

	n = cl_numpingsent < CL_PING_REFRESH_MAX ? cl_numpingsent : CL_PING_REFRESH_MAX;
	for (i = 0; i < n; i++)
	{
		if (cl_pingsent[i].ping >= 0)
			continue;
		CL_SendQuery (cl_pingsent[i].adr, cl_pingsent[i].gs);
		SRVL_GSInit (&cl_pingsent[i].acc);
		cl_pingsent[i].time = now;
	}
}


/*
=================
CL_Skins_f

List the players' skins
=================
*/
void CL_Skins_f (void)
{
	int		i;
	int		cs_playerskins = CL_CS_PLAYERSKINS ();
	int		max_clients = CL_MAX_CLIENTS ();

	for (i=0 ; i<max_clients ; i++)
	{
		if (!cl.configstrings[cs_playerskins+i][0])
			continue;
		Com_Printf ("client %i: %s\n", i, cl.configstrings[cs_playerskins+i]);
	}
}




/*
=================
CL_FromServerConnecting

True when the packet being read comes from the server this client is connecting to.
=================
*/
static qboolean CL_FromServerConnecting (void)
{
	if (cls.state == ca_connecting && NET_CompareAdr (net_from, cl_connect_adr))
		return true;

	Com_DPrintf ("%s: reply ignored, not from the server being connected to\n", NET_AdrToString (net_from));
	return false;
}

/*
=================
CL_ConnectionlessPacket

Responses to broadcasts, etc
=================
*/
void CL_ConnectionlessPacket (void)
{
	char	*s;
	char	*c;
	
	MSG_BeginReading (&net_message);
	MSG_ReadLong (&net_message);	// skip the -1

	s = MSG_ReadStringLine (&net_message);

	Cmd_TokenizeString (s, false);

	c = Cmd_Argv(0);

	Com_DPrintf ("%s: %s\n", NET_AdrToString (net_from), c);

	// server connection
	if (!strcmp(c, "client_connect"))
	{
		if (cls.state == ca_connected)
		{
			Com_Printf ("Dup connect received.  Ignored.\n");
			return;
		}
		if (!CL_FromServerConnecting ())
			return;
		Netchan_FreeKPX (&cls.netchan);
		Netchan_Setup (NS_CLIENT, &cls.netchan, net_from, cls.quakePort);
		cls.serverProtocol = PROTOCOL_VERSION;
		if ((kp_extlimits_game && kp_extlimits_game->value)
			|| (net_from.type == NA_LOOPBACK && SV_DemoPlaying ()))
			Netchan_EnableKPX (&cls.netchan, KPX_MAX_MSGLEN);
		MSG_WriteChar (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message, "new");
		cls.state = ca_connected;
		CL_AutoReconnect_Cancel ();
		// one client.connect event when the server accepts (a map change's reconnect: debug)
		cl_connected_t = KPLog_Time ();
		KPLOG (LA_CLIENT, cl_log_reconnect ? LL_DEBUG : LL_INFO, "client.connect", "server=%s address=%s loopback=%d attempts=%d ms=%d",
			KPLog_Q (cls.servername), KPLog_Q (NET_AdrToString (net_from)), net_from.type == NA_LOOPBACK ? 1 : 0, cl_conn_attempts,
			cl_conn_t0 > 0 ? (int)((cl_connected_t - cl_conn_t0) * 1000.0 + 0.5) : 0);
		cl_log_reconnect = 0;
		cl_conn_attempts = 0;
		cl_conn_t0 = 0;
		return;
	}

	// server responding to a status broadcast
	if (!strcmp(c, "info"))
	{
		CL_ParseStatusMessage ();
		return;
	}

	// remote command from gui front end
	if (!strcmp(c, "cmd"))
	{
		if (!NET_IsLocalAddress(net_from))
		{
			Com_Printf ("Command packet from remote host.  Ignored.\n");
			return;
		}
		Sys_AppActivate ();
		s = MSG_ReadString (&net_message);
		Cbuf_AddText (s);
		Cbuf_AddText ("\n");
		return;
	}
	// print command from somewhere
	if (!strcmp(c, "print"))
	{
		s = MSG_ReadString (&net_message);
#ifdef KP_OPTIONAL_RAGDOLL
		if (cl_vercheck_pending)
		{
			if (cls.realtime - cl_vercheck_time > 8000)
			{
				cl_vercheck_pending = false;
			}
			else if (NET_CompareAdr (net_from, cl_vercheck_adr) && s[0] == '\\')
			{
				char		info[MAX_INFO_STRING];
				char		minver_buf[64], minmsg_buf[192], errbuf[384];
				const char	*nl, *val;
				size_t		len;

				cl_vercheck_pending = false;
				nl = strchr (s, '\n');
				len = nl ? (size_t)(nl - s) : strlen (s);
				if (len >= sizeof(info))
					len = sizeof(info) - 1;
				memcpy (info, s, len);
				info[len] = 0;

				CL_Vote_ObserveServerInfo (info);
				{
					const char *sv_ver = Info_ValueForKey (info, "version");
					const char *sv_kpx = Info_ValueForKey (info, "kpx_version");
					if ((sv_kpx && sv_kpx[0]) || (sv_ver && (strstr (sv_ver, "kpded") || strstr (sv_ver, "KPX"))))
						CL_MarkServerExtended ();
				}

				val = Info_ValueForKey (info, "kpx_minversion");
				strncpy (minver_buf, val ? val : "", sizeof(minver_buf) - 1);
				minver_buf[sizeof(minver_buf) - 1] = 0;

				val = Info_ValueForKey (info, "kpx_minversion_msg");
				strncpy (minmsg_buf, val ? val : "", sizeof(minmsg_buf) - 1);
				minmsg_buf[sizeof(minmsg_buf) - 1] = 0;

				if (minver_buf[0] && KPX_CheckMinVersion (KPX_VERSION_STR, minver_buf,
						kpx_latest_version_cvar ? kpx_latest_version_cvar->string : ""))
				{
					_snprintf (errbuf, sizeof(errbuf),
						"KPX update required: this server requires KPX v%s or newer (you have v%s).\n"
						"Open the KPX Launcher and click Update.%s%s",
						minver_buf, KPX_VERSION_STR,
						minmsg_buf[0] ? "\nServer note: " : "", minmsg_buf);
					errbuf[sizeof(errbuf) - 1] = 0;
					Com_Error (ERR_DROP, "%s", errbuf);
				}
				return;
			}
		}
#endif
		Com_Printf ("%s", s);
		return;
	}

	// ping from somewhere
	if (!strcmp(c, "ping"))
	{
		Netchan_OutOfBandPrint (NS_CLIENT, net_from, "ack");
		return;
	}

	// challenge from the server we are connecting to
	if (!strcmp(c, "challenge"))
	{
		if (!CL_FromServerConnecting ())
			return;
		cls.challenge = atoi(Cmd_Argv(1));
		CL_SendConnectPacket ();
		return;
	}

	// echo request from server
	if (!strcmp(c, "echo"))
	{
		Netchan_OutOfBandPrint (NS_CLIENT, net_from, "%s", Cmd_Argv(1) );
		return;
	}

	Com_Printf ("Unknown command.\n");
}

/*
=================
CL_ReadPackets
=================
*/
static void CL_MasterPoll (void);

void CL_ReadPackets (void)
{
	CL_MasterPoll ();
	CL_ParseRestore ();		// fast-downloads: an error inside an svc_cpacket left net_message on its content

	for (;;)
	{
		net_message.data = net_message_buffer;
		net_message.maxsize = sizeof(net_message_buffer);
		if (!NET_GetPacket (NS_CLIENT, &net_from, &net_message))
			break;
//	Com_Printf ("packet\n");
		//
		// remote command packet
		//
		if (net_message.cursize >= 4 && *(int *)net_message.data == -1)
		{
			CL_ConnectionlessPacket ();
			continue;
		}

		// a GameSpy status reply from a server of servers.txt (a plain datagram, no 0xffffffff header)
		if (CL_GameSpyReply ())
			continue;

		if (cls.state == ca_disconnected || cls.state == ca_connecting)
			continue;		// dump it if not connected

		if (net_message.cursize < 8)
		{
			Com_Printf ("%s: Runt packet\n",NET_AdrToString(net_from));
			continue;
		}

		//
		// packet from server
		//
		if (!NET_CompareAdr (net_from, cls.netchan.remote_address))
		{
			Com_DPrintf ("%s:sequenced packet without connection\n"
				,NET_AdrToString(net_from));
			continue;
		}
		if (!Netchan_Process(&cls.netchan, &net_message))
			continue;		// wasn't accepted for some reason
		CL_NetStats_Received ();		// net.window (cl_netstats.c)
		MSG_SetReadProtocol (cls.serverProtocol);
		CL_ParseServerMessage ();
	}

	//
	// check timeout
	//
	if (cls.state >= ca_connected
	 && cls.realtime - cls.netchan.last_received > cl_timeout->value*1000)
	{
		if (++cl.timeoutcount > 5)	// timeoutcount saves debugger
		{
			qboolean	was_live_remote = (cls.state == ca_active && !Com_ServerState ()
				&& !cl.attractloop && cl_autoreconnect && cl_autoreconnect->value
				&& CL_KPXClientOptsAllowed () && cls.servername[0]) ? true : false;
			char		saved_server[MAX_OSPATH];

			Com_Printf ("\nServer connection timed out.\n");
			if (was_live_remote)
			{
				strncpy (saved_server, cls.servername, sizeof(saved_server) - 1);
				saved_server[sizeof(saved_server) - 1] = 0;
			}
			CL_Disconnect ();
			if (was_live_remote)
				CL_AutoReconnect_Start (saved_server, false);
			return;
		}
	}
	else
		cl.timeoutcount = 0;
	
}


//=============================================================================

/*
==============
CL_FixUpGender

Kingpin has no gender fix-up: the userinfo goes out as it is
==============
*/
void CL_FixUpGender (void)
{
}

/*
==============
CL_Userinfo_f
==============
*/
void CL_Userinfo_f (void)
{
	Com_Printf ("User info settings:\n");
	Info_Print (CL_Userinfo());
}

/*
=================
CL_Snd_Restart_f

Restart the sound subsystem so it can pick up
new parameters and flush all sounds
=================
*/
void CL_Snd_Restart_f (void)
{
	CL_JumpPredictReset ();
	S_Shutdown ();
	S_Init ();
	CL_RegisterSounds ();
}

int precache_check; // for autodownload of precache items
int precache_spawncount;
int precache_tex;
int precache_model_skin;

byte *precache_model; // used for skin checking in alias models

#define PLAYER_MULT 17	// Kingpin: 3 mdx parts + 8 weapon mdx + 3 skins; + skinfolder.txt, extras.txt, the extras models (17, was 14)

// ENV_CNT is map load, ENV_CNT+1 is first env map
#define ENV_CNT (CL_CS_PLAYERSKINS() + CL_MAX_CLIENTS() * PLAYER_MULT)
#define TEXTURE_CNT (ENV_CNT+13)

/* Quake II's static env_suf[6] (the skybox download suffixes) is not here: Kingpin's CL_RequestNextDownload has no skybox step. */




/*
As the community patch: more of what a map and its players need is downloaded, all over the stock "download" /
"download5" requests (no protocol change): sounds with the "sound/" prefix, the sky's six sides and its window reflection, the skins named
inside every .md2 / .mdx (downloaded or not), and a new player model's skinfolder.txt, extras.txt and the extras its variant uses.
*/
static int	dl_skin_model;		// models phase: the CS_MODELS index whose skins are being checked
static int	dl_skin_index;		// and the next skin in it
static int	dl_modelskin_model;	// models phase: the CS_MODELSKINS index whose actor skins are being checked
static int	dl_modelskin_index;	// and the next 3-char skin code in it
static int	dl_sky;				// sky phase: next of the 7 files
static int	dl_fixed;			// sounds phase: the next of dl_fixed_files to ask for
static int	dl_gender;			// sounds phase: which gender (0 male, 1 female) of a "*" player sound is asked for next
static char	dl_paks[64][64];	// the .pak files the server's configstrings name (cl_dlsched.h), downloaded first
static int	dl_num_paks;
static int	dl_pak_next;
static char	dl_modfiles[128][64];	// non-.pak @<moddir>/<relpath> files downloaded per mod folder
static int	dl_num_modfiles;
static int	dl_modfile_next;
static int	dl_player_new;		// the current player's model was downloaded in this connection (so its skinfolder.txt / extras.txt are asked for)
static char	dl_newmodels[KPX_DEFAULT_MAX_CLIENTS][MAX_QPATH];	// those models ("name/"); cleared by CL_Disconnect (CL_DownloadClearNewModels)
static int	dl_numnewmodels;
static char	dl_extras_probed[KPX_DEFAULT_MAX_CLIENTS][MAX_QPATH];	// models whose extras_kpx/extras_fit were already probed this connection
static int	dl_num_extras_probed;

void CL_DownloadClearNewModels (void)
{
	dl_numnewmodels = 0;
	dl_num_extras_probed = 0;
}

static qboolean CL_DownloadNewModel (const char *model, qboolean add)
{
	int		i;

	for (i = 0; i < dl_numnewmodels; i++)
		if (!strcmp (dl_newmodels[i], model))
			return true;
	if (add && dl_numnewmodels < KPX_DEFAULT_MAX_CLIENTS)
	{
		CL_CopyString (dl_newmodels[dl_numnewmodels++], model, MAX_QPATH);
		return true;
	}
	return false;
}

static qboolean CL_DownloadExtrasProbed (const char *model, qboolean add)
{
	int		i;

	for (i = 0; i < dl_num_extras_probed; i++)
		if (!Q_stricmp (dl_extras_probed[i], (char *)model))
			return true;
	if (add && dl_num_extras_probed < KPX_DEFAULT_MAX_CLIENTS)
	{
		CL_CopyString (dl_extras_probed[dl_num_extras_probed++], model, MAX_QPATH);
		return true;
	}
	return false;
}
static int	dl_extra_meta;		// 0=extras_kpx.txt, 1=extras_fit.txt, 2=extras.txt
static int	dl_extra;			// the current player's next extras entry
static int	dl_extra_step;		// 0=.mdx, 1=embedded .mdx skins, 2=bandana_dragons.tga, 3=bandana_nikkis.tga
static int	dl_extra_skin_index;

// As the community patch: files every game needs (armour and health pictures, player sounds, weapon sounds and models)
// that a server does not list, asked for at the start of the sounds phase.
static char	*dl_fixed_files[] = {
	"pics/armor.tga",
	"pics/armor_bg.tga",
	"pics/armor_br.tga",
	"pics/armor_br2.tga",
	"pics/armor_by.tga",
	"pics/armor_hg.tga",
	"pics/armor_hr.tga",
	"pics/armor_hr2.tga",
	"pics/armor_hv_b.tga",
	"pics/armor_hv_h.tga",
	"pics/armor_hv_l.tga",
	"pics/armor_hy.tga",
	"pics/armor_lg.tga",
	"pics/armor_lr.tga",
	"pics/armor_lr2.tga",
	"pics/armor_lt_b.tga",
	"pics/armor_lt_h.tga",
	"pics/armor_lt_l.tga",
	"pics/armor_ly.tga",
	"pics/h_backpack.tga",
	"pics/h_bazooka.tga",
	"pics/h_chest_hvy.tga",
	"pics/h_chest_lt.tga",
	"pics/h_grenade_l.tga",
	"pics/h_heavymachinegun_cooling.tga",
	"pics/h_helmet_hvy.tga",
	"pics/h_helmet_lt.tga",
	"pics/h_hmg.tga",
	"pics/h_hmg_clip.tga",
	"pics/h_pants_hvy.tga",
	"pics/h_pants_lt.tga",
	"pics/net.tga",
	"pics/note.tga",
	"pics/team1_icon.tga",
	"pics/team2_icon.tga",
	"sound/actors/player/bodyfalls/jibs.wav",
	"sound/actors/player/lava_in.wav",
	"sound/actors/player/male/watr_in.wav",
	"sound/actors/player/male/watr_out.wav",
	"sound/actors/player/male/watr_un.wav",
	"sound/actors/player/step water/watr_in.wav",
	"sound/misc/talk.wav",
	"sound/misc/tele1.wav",
	"sound/weapons/bullethit_armor1.wav",
	"sound/weapons/bullethit_armor2.wav",
	"sound/weapons/bullethit_armor3.wav",
	"sound/weapons/bullethit_wood1.wav",
	"sound/weapons/bullethit_wood2.wav",
	"sound/weapons/bullethit_wood3.wav",
	"sound/weapons/grenade_launcher/gl_fire.wav",
	"sound/weapons/grenade_launcher/grenade bounce1.wav",
	"sound/weapons/grenade_launcher/grenade bounce2.wav",
	"sound/weapons/grenade_launcher/grenade bounce3.wav",
	"sound/weapons/grenade_launcher/reload.wav",
	"sound/weapons/hmg/hmg.wav",
	"sound/weapons/hmg/hmgcock.wav",
	"sound/weapons/hmg/single.wav",
	"sound/weapons/noammo.wav",
	"sound/weapons/rocket_launcher/reload.wav",
	"sound/weapons/rocket_launcher/rl_fire.wav",
	"sound/weapons/rocket_launcher/rl_rocket.wav",
	"sound/weapons/rocket_launcher/rocklf1a.wav",
	"sound/world/explosion2.wav",
	"sound/world/shock.wav",
	"models/weapons/grenade/grenade.tga",
	"models/weapons/grenade/tris.md2",
	"models/weapons/shella/tris.md2",
	"models/weapons/v_grenade_launcher/clip.mdx",
	"models/weapons/v_grenade_launcher/lhand.mdx",
	"models/weapons/v_hmg/clip.mdx",
	"models/weapons/v_hmg/lhand.mdx",
	"models/weapons/v_hmgcool/hmgcool.mdx",
	"models/weapons/v_rocket_launcher/clip.mdx",
	"models/weapons/v_rocket_launcher/hand.mdx",
	"models/weapons/v_rocket_launcher/shell_a.mdx",
	"models/weapons/v_tomgun/lhand.mdx",
	"models/weapons/v_tomgun/rhand.mdx"
};
static const char	*dl_sky_suf[7] = { "rt", "bk", "lf", "ft", "up", "dn", "winrefl" };

// the skins named in model file `name` (.md2 / .mdx); false when a download was started (*idx is the next skin to check)
static qboolean CL_CheckModelSkins (const char *name, int *idx)
{
	byte	*buf;
	int		len, n, num, ofs, k;
	char	skin[MAX_QPATH];

	n = strlen (name);
	if (n < 5 || name[0] == '*' || name[0] == '#' || (Q_stricmp ((char *)name + n - 4, ".md2") && Q_stricmp ((char *)name + n - 4, ".mdx")))
		return true;
	if (DLS_IsActorBodyPartMdx (name))
		return true;
	len = FS_LoadFile ((char *)name, (void **)&buf);
	if (!buf)
		return true;

	num = 0;
	ofs = 0;
	if (len >= (int)sizeof(dmdl_t) && LittleLong (((dmdl_t *)buf)->ident) == IDALIASHEADER)
	{
		num = LittleLong (((dmdl_t *)buf)->num_skins);
		ofs = LittleLong (((dmdl_t *)buf)->ofs_skins);
	}
	else if (len >= (int)sizeof(dmdx_t) && LittleLong (((dmdx_t *)buf)->ident) == IDMDXHEADER)
	{
		num = LittleLong (((dmdx_t *)buf)->num_skins);
		ofs = LittleLong (((dmdx_t *)buf)->ofs_skins);
	}
	if (num < 0 || num > MAX_MD2SKINS || ofs < 0 || ofs > len - num * MAX_SKINNAME)
		num = 0;

	for (k = *idx; k < num; k++)
	{
		memcpy (skin, buf + ofs + k * MAX_SKINNAME, sizeof(skin) - 1);
		skin[sizeof(skin) - 1] = 0;
		*idx = k + 1;
		if (skin[0] && !CL_CheckOrDownloadFile (skin))
		{
			FS_FreeFile (buf);
			return false;
		}
	}
	FS_FreeFile (buf);
	return true;
}

void CL_RequestNextDownload (void)
{
	unsigned	map_checksum;		// for detecting cheater maps
	char fn[MAX_OSPATH];
	char *parts[3];
	int		n;
	int		cs_models = CL_CS_MODELS ();
	int		cs_modelskins = CL_CS_MODELSKINS ();
	int		cs_sounds = CL_CS_SOUNDS ();
	int		cs_images = CL_CS_IMAGES ();
	int		cs_playerskins = CL_CS_PLAYERSKINS ();
	int		max_models = CL_MAX_MODELS ();
	int		max_sounds = CL_MAX_SOUNDS ();
	int		max_images = CL_MAX_IMAGES ();
	int		max_clients = CL_MAX_CLIENTS ();
	int		env_cnt = cs_playerskins + max_clients * PLAYER_MULT;
	int		texture_cnt = env_cnt + 13;

	CL_DownloadSetPending (false);		// CL_CheckOrDownloadFile sets it again when it starts a download

	// PAK files first (patch readme "PAK downloading tweaks"): every configstring naming a .pak, before anything else
	while (dl_pak_next < dl_num_paks)
	{
		if (!CL_CheckOrDownloadFile (dl_paks[dl_pak_next++]))
			return; // started a download
	}

	// Joyeuse: non-.pak per-mod files (loose maps, configs, ragdoll.rgt) downloaded into <moddir>/
	while (dl_modfile_next < dl_num_modfiles)
	{
		if (!CL_CheckOrDownloadFile (dl_modfiles[dl_modfile_next++]))
			return; // started a download
	}

//ZOID
	// Kingpin: the allow_download* cvars are gone, everything is checked
	if (precache_check == cs_models) { // confirm map
		precache_check = cs_models+2; // 0 isn't used
		if (!CL_CheckOrDownloadFile(cl.configstrings[cs_models+1]))
				return; // started a download
	}
	if (precache_check >= cs_models && precache_check < cs_models+max_models) {
			while (precache_check < cs_models+max_models &&
				cl.configstrings[precache_check][0]) {
				if (cl.configstrings[precache_check][0] == '*' ||
					cl.configstrings[precache_check][0] == '#') {
					precache_check++;
					continue;
				}
				if (!CL_CheckOrDownloadFile(cl.configstrings[precache_check++]))
				return; // started a download
		}
		// then the skins every model names (Quake II 3.20 did the same in a second pass)
		while (dl_skin_model < max_models && cl.configstrings[cs_models+dl_skin_model][0]) {
			if (!CL_CheckModelSkins (cl.configstrings[cs_models+dl_skin_model], &dl_skin_index))
				return; // started a download
			dl_skin_model++;
			dl_skin_index = 0;
		}
		// KPX: also fetch actor skins declared in CS_MODELSKINS (e.g. map-placed NPC/snowman skins)
		while (dl_modelskin_model < max_models) {
			int			m = dl_modelskin_model;
			const char	*mname = cl.configstrings[cs_models + m];
			const char	*mskins = cl.configstrings[cs_modelskins + m];

			if (mname[0] && mskins[0] &&
				!(m == KPX_RESERVED_PLAYER_MODEL_INDEX && strcmp (mname, KPX_RESERVED_PLAYER_MODEL_NAME) == 0))
			{
				int		count = (int)strlen (mskins) / 3;

				while (dl_modelskin_index < count)
				{
					char	code[4];
					int		si = dl_modelskin_index++;

					code[0] = mskins[si * 3 + 0];
					code[1] = mskins[si * 3 + 1];
					code[2] = mskins[si * 3 + 2];
					code[3] = 0;
					if (DLS_FormatModelSkinPath (mname, code, fn, sizeof(fn)) && !CL_CheckOrDownloadFile (fn))
						return; // started a download
				}
			}
			dl_modelskin_model++;
			dl_modelskin_index = 0;
		}
		precache_check = cs_sounds;
	}
	if (precache_check >= cs_sounds && precache_check < cs_sounds+max_sounds) {
		if (precache_check == cs_sounds) {
			while (dl_fixed < (int)(sizeof(dl_fixed_files) / sizeof(dl_fixed_files[0])))
				if (!CL_CheckOrDownloadFile (dl_fixed_files[dl_fixed++]))
					return; // started a download
			precache_check++;	// 0 isn't used
		}
		while (precache_check < cs_sounds+max_sounds &&
				cl.configstrings[precache_check][0]) {
			// sounds live under sound/ (the original asked for the bare name, which no server has, every time); "*" names are
			// per-gender player sounds (sound/actors/player/male/ and female/, as S_RegisterSexedSound looks them up), "#" names
			// are full paths (S_RegisterSound)
			char	*s = cl.configstrings[precache_check];
			char	snd_raw[MAX_OSPATH];
			char	snd_norm[MAX_OSPATH];
			char	*name;

			if (s[0] == '*') {
				Com_sprintf (snd_raw, sizeof(snd_raw), "sound/actors/player/%s/%s", dl_gender ? "female" : "male", s + 1);
				if (++dl_gender == 2) {
					dl_gender = 0;
					precache_check++;
				}
			} else {
				if (s[0] == '#')
					Com_sprintf (snd_raw, sizeof(snd_raw), "%s", s + 1);
				else
					Com_sprintf (snd_raw, sizeof(snd_raw), "sound/%s", s);
				precache_check++;
			}
			name = snd_raw;
			// Extensionless sound configstrings (e.g. "killa/oldelev") resolve to ".wav"
			// so they download cleanly without weakening FS_DownloadAllowed's extension check.
			if (FS_LoadFile (snd_raw, NULL) == -1 && DLS_NormalizeSoundPath (snd_raw, snd_norm, sizeof(snd_norm)))
				name = snd_norm;
			if (!CL_CheckOrDownloadFile(name))
				return; // started a download
		}
		precache_check = cs_images;
	}
	if (precache_check >= cs_images && precache_check < cs_images+max_images) {
		while (precache_check < cs_images+max_images &&
			cl.configstrings[precache_check][0]) {
			// an image name is a path from the game folder after a '/' ("/pics/...")
			char	*s = cl.configstrings[precache_check++];

			if (s[0] == '@')
				continue;
			if (!CL_CheckOrDownloadFile(s[0] == '/' ? s + 1 : s))
				return; // started a download
		}
		precache_check = cs_playerskins;
	}
	// skins are special, since a player has three things to download:
	// model, weapon model and skin
	// so precache_check is now *3
	// player files: a player has PLAYER_MULT things to download (the three .mdx parts, eight weapon .mdx and three skins)
	if (precache_check >= cs_playerskins && precache_check < cs_playerskins + max_clients * PLAYER_MULT) {
		while (precache_check < cs_playerskins + max_clients * PLAYER_MULT) {
				int i;
				char model[MAX_QPATH], skin[MAX_QPATH] = "", *p;

				i = (precache_check - cs_playerskins)/PLAYER_MULT;
				n = (precache_check - cs_playerskins)%PLAYER_MULT;

				if (!cl.configstrings[cs_playerskins+i][0]) {
					precache_check = cs_playerskins + (i + 1) * PLAYER_MULT;
					continue;
				}

				if ((p = strchr(cl.configstrings[cs_playerskins+i], '\\')) != NULL)
					p++;
				else
					p = cl.configstrings[cs_playerskins+i];
				strcpy(model, p);
				p = strchr(model, '/');
				if (!p)
					p = strchr(model, '\\');
				if (p) {
					*p++ = 0;
					strcpy(skin, p);
				} else
					*skin = 0;
				if (strlen (skin) < 11)
					strcpy (skin, DEFAULT_PLAYER_SKINS);
			strcat (model, "/");

			switch (n) {
				case 0: // model
					Com_sprintf(fn, sizeof(fn), "players/%shead.mdx", model);
					// a model whose parts have to be downloaded is "new": its skinfolder.txt / extras.txt are asked for too
					dl_player_new = CL_DownloadNewModel (model, FS_LoadFile (fn, NULL) == -1
						|| FS_LoadFile (va ("players/%slegs.mdx", model), NULL) == -1 || FS_LoadFile (va ("players/%sbody.mdx", model), NULL) == -1);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 1;
						return; // started a download
					}
					/*FALL THROUGH*/

				case 1: // weapon model
					Com_sprintf(fn, sizeof(fn), "players/%slegs.mdx", model);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 2;
						return; // started a download
					}
					/*FALL THROUGH*/

				case 2: // weapon skin
					Com_sprintf(fn, sizeof(fn), "players/%sbody.mdx", model);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 3;
						return; // started a download
					}
					/*FALL THROUGH*/

				case 3: // skin
					Com_sprintf(fn, sizeof(fn), "players/%sw_bazooka.mdx", model);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 4;
						return; // started a download
					}
					/*FALL THROUGH*/

				case 4: // skin_i
					Com_sprintf(fn, sizeof(fn), "players/%sw_flamethrower.mdx", model);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 5;
						return; // started a download
					}
				/* fall through */
			case 5:
				Com_sprintf(fn, sizeof(fn), "players/%sw_grenade launcher.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 6;
					return; // started a download
				}
				/* fall through */
			case 6:
				Com_sprintf(fn, sizeof(fn), "players/%sw_heavy machinegun.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 7;
					return; // started a download
				}
				/* fall through */
			case 7:
				Com_sprintf(fn, sizeof(fn), "players/%sw_pipe.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 8;
					return; // started a download
				}
				/* fall through */
			case 8:
				Com_sprintf(fn, sizeof(fn), "players/%sw_pistol.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 9;
					return; // started a download
				}
				/* fall through */
			case 9:
				Com_sprintf(fn, sizeof(fn), "players/%sw_shotgun.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 10;
					return; // started a download
				}
				/* fall through */
			case 10:
				Com_sprintf(fn, sizeof(fn), "players/%sw_tommygun.mdx", model);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 11;
					return; // started a download
				}
				/* fall through */
			case 11:
				// a model the client did not have: its skinfolder.txt (where its skins are) and extras*.txt (its accessories);
				// both are optional, so a server without them answers "not found" once
				if (dl_player_new) {
					Com_sprintf(fn, sizeof(fn), "players/%sskinfolder.txt", model);
					if (!CL_CheckOrDownloadFile(fn)) {
						precache_check = cs_playerskins + i * PLAYER_MULT + 12;
						dl_extra_meta = 0;
						return; // started a download
					}
				}
				dl_extra_meta = 0;
				/* fall through */
			case 12:
				{
					qboolean want_kpx_extras = false;
					if (!CL_DownloadExtrasProbed (model, false)) {
						if (dl_player_new || cl_server_is_extended) {
							want_kpx_extras = true;
						} else if (strlen (skin) > 12) {
							const char *vp = skin + 12;
							int vi;
							for (vi = 0; vi < CL_EXTRAS_GROUPS && vp[vi]; vi++) {
								/* Vanilla Kingpin only defines slots '1'..'8'; only probe KPX extras on non-KPX servers for extended slots */
								if (CL_ExtrasDecodeChar (vp[vi]) > 8) {
									want_kpx_extras = true;
									break;
								}
							}
						}
					}
					while (dl_extra_meta < 3) {
						int em = dl_extra_meta++;
						if (em == 0 && want_kpx_extras)
							Com_sprintf(fn, sizeof(fn), "players/%sextras_kpx.txt", model);
						else if (em == 1 && want_kpx_extras)
							Com_sprintf(fn, sizeof(fn), "players/%sextras_fit.txt", model);
						else if (em == 2 && dl_player_new)
							Com_sprintf(fn, sizeof(fn), "players/%sextras.txt", model);
						else
							continue;
						if (!CL_CheckOrDownloadFile(fn)) {
							precache_check = cs_playerskins + i * PLAYER_MULT + 12;
							return; // started a download
						}
					}
					if (want_kpx_extras)
						CL_DownloadExtrasProbed (model, true);
				}
				dl_extra = 0;
				dl_extra_step = 0;
				dl_extra_skin_index = 0;
				/* fall through */
			case 13:
				// the extras models the player's variant (the characters after the three skin numbers) selects, as CL_LoadClientModelParts
				if (strlen (skin) > 12) {
					cl_extras_list_t	ex;
					char				*vp = skin + 12;

					if (CL_ReadExtras (va ("players/%s", model), &ex)) {
						while (dl_extra < CL_EXTRAS_GROUPS && vp[dl_extra]) {
							int			e = dl_extra;
							int			idx = CL_ExtrasDecodeChar (vp[e]);
							const char	*item;

							if (idx < 1 || idx > CL_EXTRAS_MAX_ITEMS) {
								dl_extra++;
								dl_extra_step = 0;
								dl_extra_skin_index = 0;
								continue;
							}
							item = ex.items[e][idx - 1];
							if (!item[0]) {
								dl_extra++;
								dl_extra_step = 0;
								dl_extra_skin_index = 0;
								continue;
							}
							Com_sprintf(fn, sizeof(fn), "players/%s%s.mdx", model, item);
							if (dl_extra_step == 0) {
								dl_extra_step = 1;
								dl_extra_skin_index = 0;
								if (!CL_CheckOrDownloadFile(fn)) {
									precache_check = cs_playerskins + i * PLAYER_MULT + 13;
									return; // started a download
								}
							}
							if (dl_extra_step == 1) {
								if (!CL_CheckModelSkins (fn, &dl_extra_skin_index)) {
									precache_check = cs_playerskins + i * PLAYER_MULT + 13;
									return; // started a download
								}
								dl_extra_step = (Q_stricmp ((char *)item, "bandana") == 0) ? 2 : 4;
							}
							if (dl_extra_step == 2) {
								dl_extra_step = 3;
								if (!CL_CheckOrDownloadFile ("models/props/bandana/bandana_dragons.tga")) {
									precache_check = cs_playerskins + i * PLAYER_MULT + 13;
									return; // started a download
								}
							}
							if (dl_extra_step == 3) {
								dl_extra_step = 4;
								if (!CL_CheckOrDownloadFile ("models/props/bandana/bandana_nikkis.tga")) {
									precache_check = cs_playerskins + i * PLAYER_MULT + 13;
									return; // started a download
								}
							}
							dl_extra++;
							dl_extra_step = 0;
							dl_extra_skin_index = 0;
						}
					}
				}
				/* fall through */
			case 14:
				CL_GetSkinFolders (va ("players/%s", model), parts);
				Com_sprintf(fn, sizeof(fn), "%shead_%c%c%c.tga", parts[1], skin[0], skin[1], skin[2]);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 15;
					return; // started a download
				}
				/* fall through */
			case 15:
				CL_GetSkinFolders (va ("players/%s", model), parts);
				Com_sprintf(fn, sizeof(fn), "%sbody_%c%c%c.tga", parts[0], skin[4], skin[5], skin[6]);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 16;
					return; // started a download
				}
				/* fall through */
			case 16:
				CL_GetSkinFolders (va ("players/%s", model), parts);
				Com_sprintf(fn, sizeof(fn), "%slegs_%c%c%c.tga", parts[2], skin[8], skin[9], skin[10]);
				if (!CL_CheckOrDownloadFile(fn)) {
					precache_check = cs_playerskins + i * PLAYER_MULT + 17;
					return; // started a download
				}
				// move on to next model
				precache_check = cs_playerskins + (i + 1) * PLAYER_MULT;
			}
		}
		// precache phase completed
		precache_check = env_cnt;
	}

	if (precache_check == env_cnt) {
		precache_check = env_cnt + 1;
		precache_tex = 0;

		CM_LoadMap (cl.configstrings[cs_models+1], true, &map_checksum);
#ifdef KP_OPTIONAL_RAGDOLL
		rd_joy_client_map (cl.configstrings[cs_models+1]);
#endif

		if (map_checksum != atoi(cl.configstrings[CS_MAPCHECKSUM])) {
			strncpy (cl_redl_map, cl.configstrings[cs_models+1], MAX_QPATH - 1);	// for the "redownload" command
			cl_redl_map[MAX_QPATH - 1] = 0;
			Com_Error (ERR_DROP, "Local map version differs from server: %i != '%s'\n",
				map_checksum, cl.configstrings[CS_MAPCHECKSUM]);
		}
	}

	if (precache_check == env_cnt+1) {
		// the sky (CS_SKY): its six sides and the window reflection map (gl_warp.c R_SetSky); Kingpin had no sky step
		while (dl_sky < 7 && cl.configstrings[CS_SKY][0]) {
			Com_sprintf(fn, sizeof(fn), "env/%s%s.tga", cl.configstrings[CS_SKY], dl_sky_suf[dl_sky]);
			dl_sky++;
			if (!CL_CheckOrDownloadFile(fn))
				return; // started a download
		}
		precache_check = texture_cnt;
	}

	if (precache_check == texture_cnt) {
			// pick up the textures of the map
			while (precache_tex < numtexinfo) {
			sprintf(fn, "textures/%s.tga", map_surfaces[precache_tex++].rname);
				if (!CL_CheckOrDownloadFile(fn))
					return; // started a download
			}
		precache_check = env_cnt+999;
	}

//ZOID
	CL_RegisterSounds ();
	CL_PrepRefresh ();

#ifdef KP_OPTIONAL_RAGDOLL
	{
		extern char cl_server_rgt[MAX_QPATH];
		if (cl_server_rgt[0])
			rd_joy_apply_server_rgt (cl_server_rgt);
	}
#endif

	cl_redownload_active = 0;			// the refresh of `redownload` is done
	cl_redl_map[0] = 0;
	cl_redl_force_file[0] = 0;
	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	MSG_WriteString (&cls.netchan.message, va("begin %i\n", precache_spawncount) );
}

/*
=================
CL_Redownload_f

Behaviour from the community patch's readme ( "PAK update downloading", "Map redownloading"). After being kicked for an old
PAK or a different map version: moves the stale file to a backup (".bak", never deleted, always said on the console) and reconnects to the
same server, which downloads it again. "redownload" alone refreshes the map that failed the version check (cl_redl_map) and every PAK the
server offers; "redownload <file>" also refreshes that file (a path below the game directory, such as maps/foo.bsp).
The server's own wording of the kick is not known without a wire capture, so this does not read it.
=================
*/
static int CL_RedlExists (void *ctx, const char *name)
{
	FILE	*f = FS_fopen (name, "rb");

	if (!f)
		return 0;
	fclose (f);
	return 1;
}

static int CL_RedlMove (const char *relname)
{
	char		path[MAX_OSPATH], bak[MAX_OSPATH + 8];
	const char	*cand[4];
	int			dirs, j, found = 0;

	cand[0] = FS_DownloadGamedir ();
	cand[1] = FS_DownloadBaseGamedir ();
	cand[2] = FS_Gamedir ();
	cand[3] = FS_BaseGamedir ();

	for (dirs = 0; dirs < 4; dirs++)
	{
		qboolean dup = false;
		if (!cand[dirs] || !cand[dirs][0])
			continue;
		for (j = 0; j < dirs; j++)
		{
			if (cand[j] && !Q_stricmp ((char *)cand[j], (char *)cand[dirs]))
			{
				dup = true;
				break;
			}
		}
		if (dup)
			continue;
		Com_sprintf (path, sizeof(path), "%s/%s", cand[dirs], relname);
		if (!CL_RedlExists (NULL, path))
			continue;
		found = 1;
		if (!DLS_BackupName (bak, sizeof(bak), path, CL_RedlExists, NULL))
		{
			Com_Printf ("redownload: no free backup name for %s\n", path);
			continue;
		}
		if (FS_rename (path, bak))
			Com_Printf ("redownload: cannot move %s (in use?)\n", path);
		else
			Com_Printf ("redownload: %s kept as %s\n", path, bak);
	}
	if (!found)
	{
		if (FS_LoadFile ((char *)relname, NULL) != -1)
			Com_Printf ("redownload: %s is inside a .pak file; downloading a loose override copy\n", relname);
		else
			Com_Printf ("redownload: %s is not on disk\n", relname);
	}
	return found;
}

void CL_Redownload_f (void)
{
	if (!cls.servername[0])
	{
		Com_Printf ("redownload: no server to reconnect to; connect to one first\n");
		return;
	}
	if (Cmd_Argc () > 2)
	{
		Com_Printf ("usage: redownload [file]\n");
		return;
	}
	cl_redl_force_file[0] = 0;
	if (Cmd_Argc () == 2)
	{
		if (strstr (Cmd_Argv (1), "..") || Cmd_Argv (1)[0] == '/' || Cmd_Argv (1)[0] == '\\' || strchr (Cmd_Argv (1), ':'))
		{
			Com_Printf ("redownload: not a path below the game directory: %s\n", Cmd_Argv (1));
			return;
		}
		strncpy (cl_redl_force_file, Cmd_Argv (1), MAX_QPATH - 1);
		cl_redl_force_file[MAX_QPATH - 1] = 0;
		CL_RedlMove (Cmd_Argv (1));
	}
	else if (cl_redl_map[0])
	{
		strncpy (cl_redl_force_file, cl_redl_map, MAX_QPATH - 1);
		cl_redl_force_file[MAX_QPATH - 1] = 0;
		CL_RedlMove (cl_redl_map);
	}
	else
		Com_Printf ("redownload: no map version error was seen; the PAK files the server offers are refreshed\n");
	cl_redl_map[0] = 0;

	cl_redownload_active = 1;
	cl_redl_reconnecting = 1;
	CL_Reconnect_f ();
	cl_redl_reconnecting = 0;
}

/*
=================
CL_Precache_f

The server will send this command right
before allowing the client into the server
=================
*/
void CL_Precache_f (void)
{
	//Yet another hack to let old demos work
	//the old precache sequence
	if (Cmd_Argc() < 2) {
		unsigned	map_checksum;		// for detecting cheater maps

		CM_LoadMap (cl.configstrings[CL_CS_MODELS()+1], true, &map_checksum);
#ifdef KP_OPTIONAL_RAGDOLL
		rd_joy_client_map (cl.configstrings[CL_CS_MODELS()+1]);
#endif
		// the demo path's collision map (a demo's server loads none), for the trace
		KPLOG (LA_MAP, LL_DEBUG, "map.clientcm", "map=%s brush_models=%d checksum=%u", KPLog_Q (cl.configstrings[CL_CS_MODELS()+1]),
			CM_NumInlineModels (), map_checksum);
		CL_RegisterSounds ();
		CL_PrepRefresh ();
		return;
	}

	{
		// PAK files first: the .pak names among all configstrings (models, sounds, images ... any slot; how a server announces them is not known
		// from the 1999 protocol, so every slot is looked at)
		dl_num_paks = DLS_CollectPaks (cl.configstrings, CL_MAX_CONFIGSTRINGS(), dl_paks, 64);
		dl_pak_next = 0;
		dl_num_modfiles = DLS_CollectModFiles (cl.configstrings, CL_MAX_CONFIGSTRINGS(), dl_modfiles, 128);
		dl_modfile_next = 0;
	}
	precache_check = CL_CS_MODELS ();
	precache_spawncount = atoi(Cmd_Argv(1));
	dl_skin_model = 1;		// (0 isn't used)
	dl_skin_index = 0;
	dl_modelskin_model = 1;
	dl_modelskin_index = 0;
	dl_sky = 0;
	dl_gender = 0;
	dl_fixed = 0;
	dl_extra_meta = 0;
	dl_extra = 0;
	dl_extra_step = 0;
	dl_extra_skin_index = 0;

	CL_RequestNextDownload();
}

void CL_ReadParentalLock (void)	/* the installer's parental lock and its password, from the platform layer (called by CL_InitLocal) */
{
	if (Sys_ParentalLock (parental_buf, sizeof(parental_buf)))
		Cvar_ForceSet ("cl_parental_lock", "1");
}

void CL_CheckSystem (void)
{
	char			mem[256];
	int				megs;
	cvar_t			*cfgver;

	Com_Printf ("\n------- Checking System ------------\n");
	megs = (int)ceil (Sys_PhysicalMemory () * (1.0 / 1048576.0));
	Com_sprintf (mem, sizeof(mem), "%i", megs);
	cl_physical_memory = Cvar_Get ("cl_physical_memory", "0", CVAR_NOSET);
	Cvar_ForceSet ("cl_physical_memory", mem);
	if (cl_physical_memory->value < 128)
	{
		Cvar_Get ("gl_maxtexsize", "128", 0);
		Cvar_ForceSet ("gl_maxtexsize", "128");
	}
	else
		Cvar_Get ("gl_maxtexsize", "4096", 0);	// 4096 as the community patch (the original: 256)

	// a config.cfg written by the original game or an older build archives gl_maxtexsize 128 or 256 (and on >2GB RAM
	// stock 1.21 wrote s_loadas8bit 1 / s_khz 11). Migrate once; cfg_version records that the config has been through this.
	cfgver = Cvar_Get ("cfg_version", "0", CVAR_ARCHIVE);
	if (cfgver->value < 1)
	{
		cvar_t	*mts = Cvar_Get ("gl_maxtexsize", "4096", 0);

		if (cl_physical_memory->value >= 128 && (mts->value == 128 || mts->value == 256))
		{
			Com_Printf ("gl_maxtexsize %s from config.cfg ignored once: the default is now 4096. Set it again to keep a limit.\n", mts->string);
			Cvar_Set ("gl_maxtexsize", "4096");
		}
	}
	if (cfgver->value < 2)
	{
		if (cl_physical_memory->value >= 128)
		{
			cvar_t	*l8 = Cvar_FindVar ("s_loadas8bit");
			cvar_t	*khz = Cvar_FindVar ("s_khz");

			if (l8 && khz && (int)l8->value == 1 && (int)khz->value == 11)
			{
				Com_Printf ("s_loadas8bit 1 / s_khz 11 from stock 1.21 config.cfg migrated once to 16-bit 22 kHz.\n");
				Cvar_Set ("s_loadas8bit", "0");
				Cvar_Set ("s_khz", "22");
			}
		}
	}
	if (cfgver->value < 4)
		Cvar_Set ("cfg_version", "4");
	Com_DPrintf ("%smb Physical Memory detected.\n", mem);
	Com_Printf ("------------------------------------\n\n ");
}

/* the "time" command: prints the local time */
void CL_PrintTime (void)
{
	char	timebuf[128];
	time_t	now;

	time (&now);
	strftime (timebuf, sizeof(timebuf), "%H:%M:%S", localtime (&now));
	Com_Printf ("The current time is: %s\n", timebuf);
}


/*
=================
CL_InitLocal
=================
*/
	/* CL_SyncKPXUserinfo declared in client.h */

static int CL_EasyLaddersHook (void)
{
	return KP_OptEnabled ("sv_easy_ladders");
}

static void CL_DemoNextMap_f (void);
static void CL_DemoPrevMap_f (void);
static void CL_DemoMapJump_f (void);
static void CL_DemoMapsList_f (void);
static void CL_DemoPause_f (void);
static void CL_DemoRewind_f (void);
static void CL_DemoFastForward_f (void);
static void CL_DemoSpeed_f (void);
static void CL_CrashDefaultBinds_f (void);
static void CL_ApplyModBinds_f (void);
static void CL_ModAutoexecBegin_f (void);
static void CL_ModAutoexecEnd_f (void);

void CL_InitLocal (void)
{
	cls.state = ca_disconnected;
	cls.realtime = Sys_Milliseconds ();
	if (fs_gamedirvar && fs_gamedirvar->string[0])
	{
		strncpy (cl_startup_gamedir, fs_gamedirvar->string, sizeof(cl_startup_gamedir) - 1);
		cl_startup_gamedir[sizeof(cl_startup_gamedir) - 1] = 0;
	}
	else
		cl_startup_gamedir[0] = 0;
	cl_remote_gamedir_changed = false;
	CL_AnimInit ();
	CL_CasingsInit ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_init ();
	kpx_version_cvar = Cvar_Get ("kpx_version", KPX_VERSION_STR, CVAR_NOSET);
	kpx_latest_version_cvar = Cvar_Get ("kpx_latest_version", "", CVAR_ARCHIVE);
#endif

	CL_InitInput ();

	adr0 = Cvar_Get( "adr0", "", CVAR_ARCHIVE );
	adr1 = Cvar_Get( "adr1", "", CVAR_ARCHIVE );
	adr2 = Cvar_Get( "adr2", "", CVAR_ARCHIVE );
	adr3 = Cvar_Get( "adr3", "", CVAR_ARCHIVE );
	adr4 = Cvar_Get( "adr4", "", CVAR_ARCHIVE );
	adr5 = Cvar_Get( "adr5", "", CVAR_ARCHIVE );
	adr6 = Cvar_Get( "adr6", "", CVAR_ARCHIVE );
	adr7 = Cvar_Get( "adr7", "", CVAR_ARCHIVE );
	adr8 = Cvar_Get( "adr8", "", CVAR_ARCHIVE );

//
// register our variables
//
	cl_stereo_separation = Cvar_Get( "cl_stereo_separation", "0.4", CVAR_ARCHIVE );
	cl_stereo = Cvar_Get( "cl_stereo", "0", 0 );

	cl_add_blend = Cvar_Get ("cl_blend", "1", 0);
	cl_add_lights = Cvar_Get ("cl_lights", "1", 0);
	cl_add_particles = Cvar_Get ("cl_particles", "1", 0);
	cl_add_entities = Cvar_Get ("cl_entities", "1", 0);
	cl_gun = Cvar_Get ("cl_gun", "1", 0);
	cl_gunalpha = Cvar_Get ("cl_gunalpha", "1", CVAR_ARCHIVE);		// community patch: the view weapon's opacity, 0 = not drawn
	cl_demowait = Cvar_Get ("cl_demowait", "1", CVAR_ARCHIVE);
	cl_footsteps = Cvar_Get ("cl_footsteps", "1", 0);
	cl_noskins = Cvar_Get ("cl_noskins", "0", 0);
	cl_autoskins = Cvar_Get ("cl_autoskins", "0", 0);
	cl_predict = Cvar_Get ("cl_predict", "1", 0);
//	cl_minfps = Cvar_Get ("cl_minfps", "5", 0);
	cl_maxfps = Cvar_Get ("cl_maxfps", "90", 0);
	max_download_rate = Cvar_Get ("max_download_rate", "0", CVAR_ARCHIVE);		// bytes per second for downloads, 0 = unlimited (patch readme: "Faster downloading")
	download_rate = Cvar_Get ("download_rate", "0", CVAR_ARCHIVE);			// community patch KB/s download cap, 0 = unlimited
	download_pps = Cvar_Get ("download_pps", "100", CVAR_ARCHIVE);		// fast-downloads: packets per second the client sends while downloading (kpded2's sv_maxpps kicks above its limit)
	net_compress = Cvar_Get ("net_compress", "1", CVAR_ARCHIVE);		// fast-downloads (community patch name and default): 0 = do not announce "cmp=1" to kpded2 servers
	cl_httpdl = Cvar_Get ("cl_httpdl", "1", CVAR_ARCHIVE);		// KPX Step 5a: native HTTP/HTTPS FastDL ("\x7Fp httpdl") with automatic UDP fallback
	cl_updaterate = Cvar_Get ("cl_updaterate", "0", CVAR_ARCHIVE);		// kpded2: snapshots a second to ask a server above 10 for; 0 = its rate
	Cvar_Get ("nocurse", "0", CVAR_ARCHIVE);	// kpded2 reads it (with the parental lock): 1 = no cursing sounds from mods that have them
	CL_ResetServerRate ();
	cl_redownload_cvar = Cvar_Get ("cl_redownload", "1", CVAR_ARCHIVE);	// 1: automatically issue redownload after map/PAK mismatch kick
	cl_master = Cvar_Get ("cl_master", "master.kingpin.info", CVAR_ARCHIVE);		// the master server for the Join Server list ("host[:port]", default port 28900); empty = none
	cl_async = Cvar_Get ("cl_async", "1", CVAR_ARCHIVE);		// 0 = one command per frame, as the original game
	// 1: with cl_async the view and the other players move in every frame drawn (a clock finer than a millisecond, the
	// movement predicted between commands, a clock that follows the snapshots without jumps). 0: the view moves only
	// when a command is sent, as before; for comparison and troubleshooting. Not saved, so a 0 cannot be left behind
	cl_async_smooth = Cvar_Get ("cl_async_smooth", "1", 0);
	r_maxfps = Cvar_Get ("r_maxfps", "120", CVAR_ARCHIVE);		// frame rate limit with cl_async 1; 0 = none (vertical sync still applies). 120 as the community patch (retail.cfg: 0)
	cl_fps_physics = Cvar_Get ("cl_fps_physics", "1", CVAR_ARCHIVE);	// KPX: framerate-independent 12 ms physics step & zero-drop jump inputs
	cl_phys_smooth = Cvar_Get ("cl_phys_smooth", "1", 0);				// KPX Ablation 6b: diagnostic toggle (1=smooth fixed-step interp, 0=legacy pending PmoveEx)
	cl_interp_auto = Cvar_Get ("cl_interp_auto", "1", CVAR_ARCHIVE);	// KPX Step 5a 1.3: adaptive snapshot interpolation smoothing
	cl_kpxnet = Cvar_Get ("cl_kpxnet", "1", CVAR_ARCHIVE);				// KPX Wave 2: opt-in negotiated netcode extensions (kpxnet=<hex>)
	cl_interp_ring = Cvar_Get ("cl_interp_ring", "1", CVAR_ARCHIVE);	// KPX Wave 2 B1: 4-slot entity interpolation ring with reset_gen
	cl_pred_movers = Cvar_Get ("cl_pred_movers", "1", CVAR_ARCHIVE);	// KPX Wave 2 B6: SOLID_BSP moving door/lift prediction
	cl_pred_crouch = Cvar_Get ("cl_pred_crouch", "1", CVAR_ARCHIVE);	// KPX: client-side crouch eye-height prediction
	cl_hitconfirm_hud = Cvar_Get ("cl_hitconfirm_hud", "1", CVAR_ARCHIVE);		// KPX Wave 2 B5: crosshair hit-confirm tick flash
	cl_hitconfirm_sound = Cvar_Get ("cl_hitconfirm_sound", "0", CVAR_ARCHIVE);	// KPX Wave 2 B5: optional hit-confirm audio tick
	cl_autoreconnect = Cvar_Get ("cl_autoreconnect", "1", CVAR_ARCHIVE);	// KPX Step 6.2: seamless reconnect retries on restart/timeout
	cl_autoreconnect_max = Cvar_Get ("cl_autoreconnect_max", "3", CVAR_ARCHIVE);
	Cvar_Get ("sv_pmove_rules", "0", 0);								// KPX Step 5a 1.2: pmove parity rules bitmask (0 = stock 1.21)

	cl_upspeed = Cvar_Get ("cl_upspeed", "200", 0);
	cl_forwardspeed = Cvar_Get ("cl_forwardspeed", "160", 0);
	cl_sidespeed = Cvar_Get ("cl_sidespeed", "160", 0);
	cl_yawspeed = Cvar_Get ("cl_yawspeed", "140", 0);
	cl_pitchspeed = Cvar_Get ("cl_pitchspeed", "150", 0);
	cl_anglespeedkey = Cvar_Get ("cl_anglespeedkey", "1.5", 0);

	cl_run = Cvar_Get ("cl_run", "0", CVAR_ARCHIVE);
	freelook = Cvar_Get( "freelook", "0", CVAR_ARCHIVE );
	hudtalk = Cvar_Get( "hudtalk", "1", CVAR_ARCHIVE );
	hudguys = Cvar_Get( "hudguys", "1", CVAR_ARCHIVE );
	props = Cvar_Get( "props", "1", CVAR_ARCHIVE );
	lookspring = Cvar_Get ("lookspring", "0", CVAR_ARCHIVE);
	lookstrafe = Cvar_Get ("lookstrafe", "0", CVAR_ARCHIVE);
	sensitivity = Cvar_Get ("sensitivity", "3", CVAR_ARCHIVE);

	m_pitch = Cvar_Get ("m_pitch", "0.022", CVAR_ARCHIVE);
	m_yaw = Cvar_Get ("m_yaw", "0.022", 0);
	m_forward = Cvar_Get ("m_forward", "1", 0);
	m_side = Cvar_Get ("m_side", "1", 0);

	cl_shownet = Cvar_Get ("cl_shownet", "0", 0);
	cl_showmiss = Cvar_Get ("cl_showmiss", "0", 0);
	cl_showclamp = Cvar_Get ("showclamp", "0", 0);
	cl_timeout = Cvar_Get ("cl_timeout", "120", 0);
	cl_paused = Cvar_Get ("paused", "0", 0);
	cl_timedemo = Cvar_Get ("timedemo", "0", 0);

	rcon_client_password = Cvar_Get ("rcon_password", "", 0);
	rcon_address = Cvar_Get ("rcon_address", "", 0);

	cl_lightlevel = Cvar_Get ("r_lightlevel", "0", 0);

	// Kingpin: third person camera, light flares, blood, captions, parental lock
	cam_zofs = Cvar_Get ("cam_zofs", "30", 0);
	cam_speed = Cvar_Get ("cam_speed", "4", 0);
	cam_dist = Cvar_Get ("cam_dist", "45", 0);
	r_sfx_pause = Cvar_Get ("r_sfx_pause", "0", 0);
	r_lightflares = Cvar_Get ("r_lightflares", "1", CVAR_ARCHIVE);
	cl_fireworks = Cvar_Get ("cl_fireworks", "1", CVAR_ARCHIVE);
	cl_bloodtime = Cvar_Get ("cl_bloodtime", "1", CVAR_ARCHIVE);
	cl_captions = Cvar_Get ("cl_captions", "0", CVAR_ARCHIVE);
	directional_lighting = Cvar_Get ("r_directional_lighting", "2", CVAR_ARCHIVE);	/* 2 as the community patch: with an ambient floor (the original game: 1; see retail.cfg) */

	cl_parental_lock = Cvar_Get ("cl_parental_lock", "0", CVAR_NOSET);
	CL_ReadParentalLock ();
	cl_parental_password = Cvar_Get ("parental_password", "", 0);
	cl_parental_password->modified = (strlen (cl_parental_password->string) > 0);
	cl_parental_override = Cvar_Get ("cl_parental_override", "0", CVAR_NOSET);
	cl_oldchat = Cvar_Get ("cl_oldchat", "0", CVAR_ARCHIVE);

	//
	// userinfo
	//
	info_password = Cvar_Get ("password", "", CVAR_USERINFO);
	name = Cvar_Get ("name", "unnamed", CVAR_USERINFO | CVAR_ARCHIVE);
	skin = Cvar_Get ("skin", "male_thug/001 001 001", CVAR_USERINFO | CVAR_ARCHIVE);
	extras = Cvar_Get ("extras", "0", CVAR_USERINFO | CVAR_ARCHIVE);
	rate = Cvar_Get ("rate", "25000", CVAR_USERINFO);	// the original: 4000; 25000 as the community patch (the menu's "T1/LAN")
	msg = Cvar_Get ("msg", "0", CVAR_USERINFO);
	hand = Cvar_Get ("hand", "0", CVAR_USERINFO | CVAR_ARCHIVE);
	fov = Cvar_Get ("fov", "90", CVAR_USERINFO | CVAR_ARCHIVE);	// the 4:3 angle; Hor+ makes it 106 x 74 at 16:9. The game DLL sees it
#ifdef KP_OPTIONAL_RAGDOLL
	Cvar_Get ("ver", "122kpx" KPX_VERSION_STR, CVAR_USERINFO | CVAR_NOSET); // KPX native ver (atoi=122 for kpded2 >121 features & 1.22 status/players; full ver in userdump)
#else
	Cvar_Get ("ver", va("%i", Com_VersionNumber ()), CVAR_USERINFO);	// the client's version for servers and game DLLs
#endif

	cl_vwep = Cvar_Get ("cl_vwep", "1", CVAR_ARCHIVE);
	Cvar_Get ("download_main", "1", CVAR_ARCHIVE);
	Cvar_Get ("win_f12quit", "0", CVAR_ARCHIVE);
	Cvar_Get ("r_brightteam", "0", CVAR_ARCHIVE);
	Cvar_Get ("cl_reload_anim", "1", CVAR_ARCHIVE);
	Cvar_Get ("kp_client_kpx_opts", "1", CVAR_ARCHIVE);
	Cvar_Get ("cl_flashlight_model", "1", CVAR_ARCHIVE);
	Cvar_Get ("cl_flashlight_smooth", "1", CVAR_ARCHIVE);
	Cvar_Get ("cl_mp_hands", "1", CVAR_ARCHIVE);
	cl_autorecord = Cvar_Get ("cl_autorecord", "0", CVAR_ARCHIVE);

	// KPX: pnas, clzs, crdr are tracked without CVAR_USERINFO and appended by CL_Userinfo() on KPX/kpded2/mod servers
	cl_pistol_no_autoswitch = Cvar_Get ("cl_pistol_no_autoswitch", "1", CVAR_ARCHIVE);
	cl_pnas_userinfo = Cvar_Get ("pnas", (CL_KPXClientOptsAllowed () && cl_pistol_no_autoswitch->value) ? "1" : "", CVAR_NOSET);
	cl_zoom_sens_ui = Cvar_Get ("cl_zoom_sens", "1", CVAR_ARCHIVE);
	cl_clzs_userinfo = Cvar_Get ("clzs", (CL_KPXClientOptsAllowed () && cl_zoom_sens_ui->value) ? "1" : "", CVAR_NOSET);
	cl_crash_radar_ui = Cvar_Get ("cl_crash_radar", "1", CVAR_ARCHIVE);
	cl_crdr_userinfo = Cvar_Get ("crdr", (CL_KPXClientOptsAllowed () && cl_crash_radar_ui->value) ? "1" : "", CVAR_NOSET);
	cl_crash_team_arms_ui = Cvar_Get ("cl_crash_team_arms", "1", CVAR_ARCHIVE);
	cl_ctrm_userinfo = Cvar_Get ("ctrm", (CL_KPXClientOptsAllowed () && cl_crash_team_arms_ui->value && FS_CrashTeamArmsPackAvailable ()) ? "1" : "", CVAR_NOSET);
	Cvar_Get ("cl_crash_gman_vip", "0", CVAR_ARCHIVE);
	Cvar_Get ("cl_crash_scope", "1", CVAR_ARCHIVE);
	Cvar_Get ("cl_crash_controls", "1", CVAR_ARCHIVE);
	CL_SyncKPXUserinfo ();
	Cvar_SetArchiveHook (CL_OnArchiveCvarSet);
	PM_SetEasyLaddersHook (CL_EasyLaddersHook);


	//
	// register our commands
	//
	Cmd_AddCommand ("cmd", CL_ForwardToServer_f);
	Cmd_AddCommand ("pause", CL_Pause_f);
	Cmd_AddCommand ("pingservers", CL_PingServers_f);
	Cmd_AddCommand ("skins", CL_Skins_f);

	Cmd_AddCommand ("userinfo", CL_Userinfo_f);
	Cmd_AddCommand ("snd_restart", CL_Snd_Restart_f);

	Cmd_AddCommand ("changing", CL_Changing_f);
	Cmd_AddCommand ("disconnect", CL_Disconnect_f);
	Cmd_AddCommand ("record", CL_Record_f);
	Cmd_AddCommand ("stop", CL_Stop_f);
	Cmd_AddCommand ("demo_nextmap", CL_DemoNextMap_f);
	Cmd_AddCommand ("demo_prevmap", CL_DemoPrevMap_f);
	Cmd_AddCommand ("demo_map", CL_DemoMapJump_f);
	Cmd_AddCommand ("demo_maps", CL_DemoMapsList_f);
	Cmd_AddCommand ("demo_pause", CL_DemoPause_f);
	Cmd_AddCommand ("demo_rewind", CL_DemoRewind_f);
	Cmd_AddCommand ("demo_ff", CL_DemoFastForward_f);
	Cmd_AddCommand ("demo_speed", CL_DemoSpeed_f);

	Cmd_AddCommand ("quit", CL_Quit_f);

	Cmd_AddCommand ("connect", CL_Connect_f);
	Cmd_AddCommand ("reconnect", CL_Reconnect_f);

	Cmd_AddCommand ("rcon", CL_Rcon_f);

// 	Cmd_AddCommand ("packet", CL_Packet_f); // this is dangerous to leave in

	Cmd_AddCommand ("setenv", CL_Setenv_f );

	Cmd_AddCommand ("precache", CL_Precache_f);

	Cmd_AddCommand ("download", CL_Download_f);
	Cmd_AddCommand ("redownload", CL_Redownload_f);
	Cmd_AddCommand ("cl_crash_default_binds", CL_CrashDefaultBinds_f);
	Cmd_AddCommand ("cl_apply_mod_binds", CL_ApplyModBinds_f);
	Cmd_AddCommand ("cl_mod_autoexec_begin", CL_ModAutoexecBegin_f);
	Cmd_AddCommand ("cl_mod_autoexec_end", CL_ModAutoexecEnd_f);

	//
	// forward to server commands
	//
	// the only thing this does is allow command completion
	// to work -- all unknown commands are automatically
	// forwarded to the server
	Cmd_AddCommand ("time", CL_PrintTime);

	//
	// forward to server commands
	//
	// the only thing this does is allow command completion
	// to work -- all unknown commands are automatically
	// forwarded to the server
	Cmd_AddCommand ("wave", NULL);
	Cmd_AddCommand ("inven", NULL);
	Cmd_AddCommand ("kill", NULL);
	Cmd_AddCommand ("use", NULL);
	Cmd_AddCommand ("drop", NULL);
	Cmd_AddCommand ("say", NULL);
	Cmd_AddCommand ("say_team", NULL);
	Cmd_AddCommand ("info", NULL);
	Cmd_AddCommand ("prog", NULL);
	Cmd_AddCommand ("give", NULL);
	Cmd_AddCommand ("immortal", NULL);
	Cmd_AddCommand ("notarget", NULL);
	Cmd_AddCommand ("noclip", NULL);
	Cmd_AddCommand ("invuse", NULL);
	Cmd_AddCommand ("invprev", NULL);
	Cmd_AddCommand ("invnext", NULL);
	Cmd_AddCommand ("invdrop", NULL);
	Cmd_AddCommand ("weapnext", NULL);
	Cmd_AddCommand ("weapprev", NULL);
	Cmd_AddCommand ("hud", NULL);
	Cmd_AddCommand ("extracrispy", NULL);

	PlayerConfig_ClearSkinSelection ();
}



/*
===============
CL_IsCrashGamedir / CL_CrashControlsEnabled / CL_ApplyCrashDefaultBinds

Crash-only weapon control defaults (Q -> +kick, Z -> scope, G -> quicknade),
gated by the KPX cl_crash_controls feature. Never modifies non-Crash configs
and never overwrites existing user custom binds (except on explicit reset).
===============
*/
qboolean CL_IsCrashGamedir (void)
{
	const char *gvar = Cvar_VariableString ("game");

	if (KP_Vote_IsCrashGamedir (FS_Gamedir ()))
		return true;
	if (gvar && gvar[0] && KP_Vote_IsCrashGamedir (gvar))
		return true;
	if (cl.gamedir[0] && KP_Vote_IsCrashGamedir (cl.gamedir))
		return true;
	return false;
}

qboolean CL_CrashControlsEnabled (void)
{
	if (!CL_IsCrashGamedir ())
		return false;
	return KP_OptEnabled ("cl_crash_controls") ? true : false;
}

static qboolean CL_CrashBindMatchesAny (const char *binding, const char *const *cmds)
{
	int i;

	if (!binding || !binding[0] || !cmds)
		return false;
	for (i = 0; cmds[i]; i++)
	{
		if (Q_stricmp ((char *)binding, (char *)cmds[i]) == 0)
			return true;
	}
	return false;
}

static qboolean CL_CrashAnyKeyBoundTo (const char *const *cmds)
{
	int i;

	for (i = 0; i < 256; i++)
	{
		if (keybindings[i] && CL_CrashBindMatchesAny (keybindings[i], cmds))
			return true;
	}
	return false;
}

static qboolean s_crash_remote_seeded = false;
static kp_modbinds_t cl_modbinds;
static qboolean cl_modbinds_inited = false;

static int CL_ModBinds_StrToKey (const char *name)
{
	return Key_StringToKeynum ((char *)name);
}

static const char *CL_ModBinds_KeyToStr (int keynum)
{
	return Key_KeynumToString (keynum);
}

static void CL_ModBinds_EnsureInit (void)
{
	if (!cl_modbinds_inited)
	{
		KP_ModBinds_Init (&cl_modbinds);
		cl_modbinds_inited = true;
	}
}

qboolean CL_ModBinds_Active (void)
{
	return (cl_modbinds_inited && cl_modbinds.mod_name[0]) ? true : false;
}

void CL_ModBinds_Flush (void)
{
	if (!cl_modbinds_inited || !cl_modbinds.mod_name[0] || !cl_modbinds.dirty)
		return;
	KP_ModBinds_Save (&cl_modbinds, CL_ModBinds_KeyToStr);
}

void CL_ModBinds_Clear (void)
{
	if (!cl_modbinds_inited)
		return;
	KP_ModBinds_Reset (&cl_modbinds);
}

void CL_ModBinds_LoadAndApply (const char *mod_name)
{
	int i;

	CL_ModBinds_EnsureInit ();
	KP_ModBinds_Load (&cl_modbinds, mod_name, FS_WriteBasedir (), FS_Basedir (), CL_ModBinds_StrToKey);
	if (!cl_modbinds.mod_name[0])
		return;

	if (!cl_modbinds.loaded_from_file)
		KP_ModBinds_SeedFromLegacyStartup (&cl_modbinds, Key_GetStartupBindings ());

	for (i = 0; i < KP_MODBINDS_KEYS; i++)
	{
		if (cl_modbinds.state[i] == KP_MODBINDS_BIND && cl_modbinds.cmd[i])
			Key_SetBindingTransient (i, cl_modbinds.cmd[i]);
		else if (cl_modbinds.state[i] == KP_MODBINDS_UNBIND)
			Key_SetBindingTransient (i, "");
	}

	s_crash_remote_seeded = false;
	CL_ApplyCrashDefaultBinds (false);
}

void CL_ModBinds_OnUserBind (int keynum, const char *binding)
{
	CL_ModBinds_EnsureInit ();
	if (!cl_modbinds.mod_name[0])
	{
		const char *mod = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : cl.gamedir;
		if (KP_ModBinds_IsModGamedir (mod))
			KP_ModBinds_Load (&cl_modbinds, mod, FS_WriteBasedir (), FS_Basedir (), CL_ModBinds_StrToKey);
	}
	if (!cl_modbinds.mod_name[0])
		return;
	KP_ModBinds_RecordBind (&cl_modbinds, keynum, binding);
}

void CL_ModBinds_OnCommandRelocated (int old_keynum, const char *command)
{
	char *const *startup;

	if (old_keynum < 0 || old_keynum >= KP_MODBINDS_KEYS)
		return;

	if (!cl_remote_gamedir_changed)
	{
		Key_SetBinding (old_keynum, "");
		return;
	}

	/* When moving a command off a key that was only transiently bound by mod defaults
	 * or server pak.cfg (e.g. moving scope from z to x), restore main's original bind
	 * on that key (e.g. z -> weapprev) rather than recording an unbind in kpx_binds.cfg. */
	startup = Key_GetStartupBindings ();
	if (startup && startup[old_keynum] && startup[old_keynum][0]
		&& Q_stricmp (startup[old_keynum], (char *)command) != 0)
	{
		if (CL_ModBinds_Active ())
			KP_ModBinds_ClearKeyOverride (&cl_modbinds, old_keynum);
		Key_SetBindingTransient (old_keynum, startup[old_keynum]);
	}
	else if (startup && startup[old_keynum] && startup[old_keynum][0]
		&& Q_stricmp (startup[old_keynum], (char *)command) == 0)
	{
		/* Main's startup config had this exact command on old_keynum: explicitly unbind
		 * it in the mod so it does not remain doubly bound on reconnect. */
		Key_SetBinding (old_keynum, "");
	}
	else
	{
		if (CL_ModBinds_Active ())
			KP_ModBinds_ClearKeyOverride (&cl_modbinds, old_keynum);
		Key_SetBindingTransient (old_keynum, "");
	}
}

void CL_ModBinds_OnCrashCmdCleared (const char *cmd)
{
	if (!CL_ModBinds_Active ())
		return;
	KP_ModBinds_MarkCrashCmdCleared (&cl_modbinds, cmd);
}

qboolean CL_ModBinds_BlocksServerBind (int keynum, const char *server_cmd)
{
	if (CL_ModBinds_Active () && KP_ModBinds_BlocksServerBind (&cl_modbinds, keynum, server_cmd))
		return true;
	if (CL_CrashControlsEnabled () && keynum == 'g' && keybindings['g']
		&& KP_ModBinds_CrashCmdBit (keybindings['g']) == KP_CRASH_BIT_QUICKNADE
		&& server_cmd && Q_stricmp ((char *)server_cmd, "use projectile") == 0)
		return true;
	return false;
}

static void CL_ModAutoexecBegin_f (void)
{
	if (Cmd_LocalOnly ("cl_mod_autoexec_begin"))
		return;
	fs_mod_autoexec_active = true;
}

static void CL_ModAutoexecEnd_f (void)
{
	if (Cmd_LocalOnly ("cl_mod_autoexec_end"))
		return;
	fs_mod_autoexec_active = false;
}

static void CL_ApplyModBinds_f (void)
{
	const char *mod = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : cl.gamedir;
	if (KP_ModBinds_IsModGamedir (mod))
		CL_ModBinds_LoadAndApply (mod);
	else
		CL_ApplyCrashDefaultBinds (false);
}

void CL_ApplyCrashDefaultBinds (qboolean reset_defaults)
{
	static const char *const kick_cmds[]      = { "+kick", "legkick", "doorkick", "meleekick", NULL };
	static const char *const scope_cmds[]     = { "scope", NULL };
	static const char *const quicknade_cmds[] = { "quicknade", "+quicknade", "throwgrenade", NULL };
	static const char *const q_stock[]        = { "key2", NULL };
	static const char *const z_stock[]        = { NULL };
	static const char *const g_stock[]        = { "holster", "use projectile", NULL };
	struct {
		int                 key;
		const char          *cmd;
		const char *const   *aliases;
		const char *const   *stock_defaults;
		unsigned int        crash_bit;
	} defaults[3] = {
		{ 'q', "+kick",     kick_cmds,      q_stock, KP_CRASH_BIT_KICK },
		{ 'z', "scope",     scope_cmds,     z_stock, KP_CRASH_BIT_SCOPE },
		{ 'g', "quicknade", quicknade_cmds, g_stock, KP_CRASH_BIT_QUICKNADE }
	};
	qboolean persist;
	int i;

	if (!CL_CrashControlsEnabled ())
		return;

	persist = !cl_remote_gamedir_changed;
	if (reset_defaults && CL_ModBinds_Active ())
		KP_ModBinds_ClearCrashClearedMask (&cl_modbinds);

	if (!reset_defaults)
	{
		if (persist)
		{
			cvar_t *seeded = Cvar_Get ("cl_crash_controls_init", "0", CVAR_ARCHIVE);
			if (seeded && seeded->value != 0.0f)
				return;
		}
		else if (s_crash_remote_seeded)
		{
			return;
		}
	}

	for (i = 0; i < 3; i++)
	{
		int k = defaults[i].key;
		const char *cur = keybindings[k];

		if (!reset_defaults)
		{
			if (CL_ModBinds_Active () && KP_ModBinds_IsCrashBitCleared (&cl_modbinds, defaults[i].crash_bit))
				continue;
			if (CL_CrashAnyKeyBoundTo (defaults[i].aliases))
				continue;
			if (CL_ModBinds_Active () && KP_ModBinds_IsKeyProtected (&cl_modbinds, k))
				continue;
			if (cur && cur[0] && !CL_CrashBindMatchesAny (cur, defaults[i].stock_defaults))
				continue;
		}

		if (persist)
			Key_SetBinding (k, (char *)defaults[i].cmd);
		else
			Key_SetBindingTransient (k, (char *)defaults[i].cmd);
	}

	if (persist)
	{
		Cvar_Get ("cl_crash_controls_init", "0", CVAR_ARCHIVE);
		Cvar_Set ("cl_crash_controls_init", "1");
	}
	else
	{
		s_crash_remote_seeded = true;
	}
}

static void CL_CrashDefaultBinds_f (void)
{
	CL_ApplyCrashDefaultBinds (true);
}

/*
===============
CL_WriteConfiguration

Writes key bindings and archived cvars to kpx_config.cfg (never overwriting vanilla config.cfg)
===============
*/
qboolean cl_config_loaded = false;

void CL_WriteConfiguration (void)
{
	FILE	*f;
	char	cfg_dir[512];
	char	path[512];
	char	tmp[512];
	char	bak[512];
	long	sz = -1;
	int		ok = 1;
	qboolean remote_mod = cl_remote_gamedir_changed;

	if (cls.state == ca_uninitialized || !cl_config_loaded || cl_config_exec_failed)
		return;

	CL_ModBinds_Flush ();
	Con_SaveHistory ();

	if (remote_mod)
	{
		const char *base_sub = cl_startup_gamedir[0] ? cl_startup_gamedir : BASEDIRNAME;
		Com_sprintf (cfg_dir, sizeof(cfg_dir), "%s/%s", FS_WriteBasedir(), base_sub);
	}
	else
	{
		Com_sprintf (cfg_dir, sizeof(cfg_dir), "%s", FS_Gamedir());
	}

	Com_sprintf (path, sizeof(path), "%s/kpx_config.cfg", cfg_dir);
	Com_sprintf (bak, sizeof(bak), "%s/kpx_config.cfg.bak", cfg_dir);
#ifdef _WIN32
	Com_sprintf (tmp, sizeof(tmp), "%s/kpx_config.cfg.tmp-%lu", cfg_dir, (unsigned long)GetCurrentProcessId());
#else
	Com_sprintf (tmp, sizeof(tmp), "%s/kpx_config.cfg.tmp", cfg_dir);
#endif

	FS_CreatePath (tmp);
	f = fopen (tmp, "w");
	if (!f)
	{
		Com_Printf ("Couldn't write kpx_config.cfg.\n");
		return;
	}

	fprintf (f, "// generated by kingpin, do not modify\n");
	if (Key_HasStartupBindings ())
		Key_WriteStartupBindings (f);
	else
		Key_WriteBindings (f);
	if (cl_cvar_snap_active)
		CL_WriteStartupCvars (f);
	if (fflush (f) != 0)
		ok = 0;
	if (ferror (f))
		ok = 0;
	if (fclose (f) != 0)
		ok = 0;

	if (ok && !cl_cvar_snap_active)
		Cvar_WriteVariables (tmp);

	if (ok)
	{
		FILE *chk = fopen (tmp, "rb");
		if (chk)
		{
			if (fseek (chk, 0, SEEK_END) == 0)
				sz = ftell (chk);
			fclose (chk);
		}
		if (sz <= 64)
			ok = 0;
	}

	if (!ok)
	{
		remove (tmp);
		Com_Printf ("Couldn't write kpx_config.cfg (previous file retained).\n");
		return;
	}

#ifdef _WIN32
	{
		int moved = 0, attempt;
		FILE *cur = fopen (path, "rb");
		if (cur)
		{
			long cur_sz = -1;
			if (fseek (cur, 0, SEEK_END) == 0)
				cur_sz = ftell (cur);
			fclose (cur);
			if (cur_sz > 64)
				CopyFileA (path, bak, FALSE);
		}
		for (attempt = 0; attempt < 5; attempt++)
		{
			if (MoveFileExA (tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				moved = 1;
				break;
			}
			Sleep (15);
		}
		if (!moved)
		{
			remove (tmp);
			Com_Printf ("Couldn't write kpx_config.cfg (previous file retained).\n");
		}
		else
		{
			cl_config_dirty = false;
		}
	}
#else
	{
		/* F-11: Save valid backup then atomically rename tmp -> path (never remove(path) first). */
		FILE *cur = fopen (path, "rb");
		if (cur)
		{
			long cur_sz = -1;
			if (fseek (cur, 0, SEEK_END) == 0)
				cur_sz = ftell (cur);
			if (cur_sz > 64)
			{
				FILE *bf = fopen (bak, "wb");
				if (bf)
				{
					char cbuf[4096];
					size_t nr;
					rewind (cur);
					while ((nr = fread (cbuf, 1, sizeof(cbuf), cur)) > 0)
						fwrite (cbuf, 1, nr, bf);
					fflush (bf);
					fclose (bf);
				}
			}
			fclose (cur);
		}
		if (rename (tmp, path) != 0)
		{
			remove (tmp);
			Com_Printf ("Couldn't write kpx_config.cfg (previous file retained).\n");
		}
		else
		{
			cl_config_dirty = false;
		}
	}
#endif
}

/*
===============
CL_GamedirChange

Before the game directory changes: the binds go back to those of main's config.cfg (after the commands already in
the buffer), the sounds stop, and the sounds and images are freed so that they load again from the new game
directory (the fonts stay); a map in play is registered again before it is next drawn
===============
*/
void CL_GamedirChange (void)
{
	if (cls.state == ca_uninitialized)
		return;

	CL_ModBinds_Flush ();
	CL_ModBinds_Clear ();
	s_crash_remote_seeded = false;

	if (Key_HasStartupBindings ())
	{
		Key_RestoreStartupBindings (false);
		Com_Printf ("Reloaded binds\n");
	}
	else if (Key_QueueBindings (va ("%s/kpx_config.cfg", FS_BaseGamedir ()))
		|| Key_QueueBindings (va ("%s/config.cfg", FS_BaseGamedir ())))
	{
		Com_Printf ("Reloaded binds\n");
	}
	S_StopAllSounds ();
	S_FreeSounds ();
	CL_ParseClearMetaCache ();
	CL_Vote_InvalidateTextures ();
	if (re.FreeImages)
		re.FreeImages ();
	cl.refresh_prepped = false;
}

void CL_SearchPathsChanged (void)
{
	FS_SyncCrashOptionalPacks ();
	CM_SourcesChanged ();
	CL_ParseClearMetaCache ();
	if (re.ClearNegCaches)
		re.ClearNegCaches ();
}


/*
==================
CL_FixCvarCheats

==================
*/

typedef struct
{
	char	*name;
	char	*value;
	cvar_t	*var;
} cheatvar_t;

cheatvar_t	cheatvars[] = {
	{"timescale", "1"},
	{"timedemo", "0"},
	{"r_drawworld", "1"},
	{"cl_testlights", "0"},
	{"r_fullbright", "0"},
	{"r_drawflat", "0"},
	{"paused", "0"},
	{"fixedtime", "0"},
	{"gl_lightmap", "0"},
	{"gl_modulate", "1"},
	{"gl_saturatelighting", "0"},
	{NULL, NULL}
};

int		numcheatvars;

void CL_FixCvarCheats (void)
{
	int			i;
	cheatvar_t	*var;

	if ( !strcmp(cl.configstrings[CS_MAXCLIENTS], "1") 
		|| !cl.configstrings[CS_MAXCLIENTS][0]
		|| Com_ServerState () == 4 )	// ss_demo: local demo playback
		return;		// single player and local demo playback can cheat

	// find all the cvars if we haven't done it yet
	if (!numcheatvars)
	{
		while (cheatvars[numcheatvars].name)
		{
			cheatvars[numcheatvars].var = Cvar_Get (cheatvars[numcheatvars].name,
					cheatvars[numcheatvars].value, 0);
			numcheatvars++;
		}
	}

	// make sure they are all set to the proper values
	cl_cvar_internal_set = true;
	for (i=0, var = cheatvars ; i<numcheatvars ; i++, var++)
	{
		if ( strcmp (var->var->string, var->value) )
		{
			Cvar_Set (var->name, var->value);
		}
	}
	cl_cvar_internal_set = false;
}

/*
==================
CL_IsRemoteConnected

kp_svopts.c: true while connected to a server this process does not run (not single player, a listen server, or demo playback),
so KP_SYNC_SERVER_OPT features obey that server's "\x7Fp opts" or, on a non-KPX server, their stock values.
==================
*/
int CL_IsRemoteConnected (void)
{
	if (dedicated && dedicated->value)
		return 0;
	if (Com_ServerState ())
		return 0;
	return cls.state >= ca_connected ? 1 : 0;
}

/*
==================
CL_SyncKPXUserinfo

cl_pistol_no_autoswitch (a KPX client feature) reaches the game DLL as the userinfo key "pnas" ("1", or absent when off; an empty
userinfo value is not sent), so a KPX server honours it per player and a 1999 server ignores it.
==================
*/
void CL_SyncKPXUserinfo (void)
{
	const char	*want;
	qboolean	allow_kpx = CL_KPXClientOptsAllowed ();

	if (cl_pistol_no_autoswitch && cl_pnas_userinfo)
	{
		want = (allow_kpx && cl_pistol_no_autoswitch->value) ? "1" : "";
		if (strcmp (cl_pnas_userinfo->string, want))
		{
			Cvar_ForceSet ("pnas", (char *)want);
			userinfo_modified = true;
		}
	}
	if (cl_zoom_sens_ui && cl_clzs_userinfo)
	{
		want = (allow_kpx && cl_zoom_sens_ui->value) ? "1" : "";
		if (strcmp (cl_clzs_userinfo->string, want))
		{
			Cvar_ForceSet ("clzs", (char *)want);
			userinfo_modified = true;
		}
	}
	if (cl_crash_radar_ui && cl_crdr_userinfo)
	{
		want = (allow_kpx && cl_crash_radar_ui->value)
			? ((cls.kpxnet_mask & KPXNET_CRDR2) ? "2" : "1") : "";
		if (strcmp (cl_crdr_userinfo->string, want))
		{
			Cvar_ForceSet ("crdr", (char *)want);
			userinfo_modified = true;
		}
	}
	if (cl_crash_team_arms_ui && cl_ctrm_userinfo)
	{
		qboolean want_ctrm = (allow_kpx && cl_crash_team_arms_ui->value != 0.0f
			&& ((cls.state >= ca_active) ? FS_CrashTeamArmsActive () : FS_CrashTeamArmsPackAvailable ())) ? true : false;
		want = want_ctrm ? "1" : "";
		if (strcmp (cl_ctrm_userinfo->string, want))
		{
			Cvar_ForceSet ("ctrm", (char *)want);
			userinfo_modified = true;
		}
	}
}

//============================================================================

/*
==================
CL_SendCommand

==================
*/
void CL_SendCommand (void)
{
	// get new key events
	Sys_SendKeyEvents ();

	// allow mice or other external controllers to add commands
	IN_Commands ();

	// process console commands
	CL_ExecuteCbuf ();

	// fix any cheating cvars
	CL_FixCvarCheats ();

	// KPX userinfo keys that follow client features
	CL_SyncKPXUserinfo ();

	// send intentions now
	CL_SendCmd ();

	// resend a connection request if necessary
	CL_CheckForResend ();
}




//============================================================================



int		CL_UpdateReverb_count = 0;

// s_reverb 1: traces up from the view origin; a high open ceiling turns on the reverb (s_reverb_test) and sets its delay / count / volume.
// Any other s_reverb leaves the echoes off; 2 and up measure the room for the reverb of snd_reverb.c
void CL_UpdateReverb (void)
{
	vec3_t	end;
	trace_t	tr;
	float	h;
	double	f;
	static vec3_t	last_loc;

	S_ReverbListener (s_reverb->value >= 2 && cls.state == ca_active, cl.refdef.vieworg, cl.frame.playerstate.rdflags & RDF_UNDERWATER);
	if (s_reverb->value != 1)
	{
		s_reverb_test->value = 0;
		return;
	}

	if (s_khz->value != 22)
	{
		s_reverb_test->value = 0;
		return;
	}
	if (VectorDistance (cl.refdef.vieworg, last_loc) > 8)
	{
		VectorCopy (cl.refdef.vieworg, last_loc);
		VectorCopy (cl.refdef.vieworg, end);
		end[2] += 2048;
		tr = CL_PMTrace (cl.refdef.vieworg, vec3_origin, vec3_origin, end);
		if (tr.fraction >= 1 || (h = tr.endpos[2] - cl.refdef.vieworg[2]) <= 64 || (tr.surface->flags & SURF_SKY))
		{
			CL_UpdateReverb_count -= 2;
			if (CL_UpdateReverb_count <= 0)
			{
				if (s_reverb_test->value != 0)
					s_reverb_test->value = 0;
				CL_UpdateReverb_count = 0;
			}
		}
		else
		{
			if (s_reverb_test->value == 0 && ++CL_UpdateReverb_count >= 10)
				s_reverb_test->value = 1;
			if (s_reverb_test->value != 0)
			{
				if (h < 256)
					s_reverb_delay->value = 1000;
				else if (h > 512)
					s_reverb_delay->value = 1500;
				else
				{
					f = (h - 256.0) * 0.00390625;
					s_reverb_delay->value = f * 500.0 + 1000.0;
				}
				if (h < 512)
				{
					f = (h - 64) * 0.002232142857142857;
					s_reverb_count->value = 4.0 - ceil (f * 3.0);
					s_reverb_volscale->value = 0.55 - f * 0.3;
					return;
				}
				if (h > 800)
				{
					s_reverb_count->value = 1;
					s_reverb_volscale->value = 0.7;
					s_reverb_delay->value = 2000;
					return;
				}
				s_reverb_count->value = 1;
				s_reverb_volscale->value = 0.25;
			}
		}
	}
}


/*
==================
CL_Frame

==================
*/
float	cl_time_frac;		// milliseconds to add to cl.time for the exact time of this frame (see CL_Frame); 0 = cl.time is all there is
float	cl_move_frac;		// the same for the predicted movement: not reset when cl.time is clamped to a snapshot (the commands' time runs on)

// The client's clock against the snapshots (cl_async live play). The snapshots are 100 ms apart, and the entities are drawn
// between the last two: cl.time has to run from servertime - 100 to servertime while the next one is on its way. Quake II
// held it there by force: stopped at servertime until the next snapshot came, and put forward to servertime - 100 when that
// one came early. On a connection with jitter one or the other happened at about every snapshot, and everything on screen
// that is not the player's own view stood still or skipped that long, ten times a second.
// Here the clock runs on, and its distance to the snapshots is taken out slowly instead: each snapshot is measured as it
// comes in (how far the clock is from the start of its interval; zero is the aim, the middle of the jitter), and the frames
// after it run the clock faster or slower by a part of that, never more than CL_CLOCK_RATE of a frame's time. What is left
// outside the two snapshots (a few milliseconds of jitter) is drawn by carrying the movement on in a straight line, up to
// CL_CLOCK_EXTRAP ms (cl_ents.c). The clock is only set, as before, when it is far off: over CL_CLOCK_HARD ms, or over
// CL_CLOCK_SOFT ms the same way in two snapshots running (the server's time has really moved, as after a stall).
// cl.time stays the one client clock, in whole milliseconds: the whole milliseconds of the correction go into it.
#define CL_CLOCK_TAU	300.0f		// ms in which about two thirds of a measured distance are taken out
#define CL_CLOCK_RATE	0.08f		// the most the clock is made faster or slower
#define CL_CLOCK_SOFT	50.0f
#define CL_CLOCK_HARD	200.0f

int		cl_clock_smooth;	// this frame the clock is run this way (no clamps to the snapshot)
int		cl_clock_new;		// cl_ents.c: a snapshot came in this frame
float	cl_clock_err;		// ms the clock is ahead of the newest snapshot's interval start, less what has been taken out since

/*
 * wip-lag frame trace (cl_lagtrace N): one record per main-loop iteration with the time spent in each part of the frame, plus
 * sound load events. Written to <gamedir>/kplag_eng.csv / kplag_eng_events.csv when N frames are recorded, when the demo
 * (or map) stops being active, on cl_lagdump and at quit. Off by default; reads the performance counter only.
 */
#define LAG_MAX_EVENTS	20000
#define LAG_MAX_FRAMES	1000000
typedef struct
{
	double	t0, t_sv, t_cl0, t_net, t_scr0, t_scr1, t_snd1, t1;
	float	game;
	int		msec, ran, state, framecount, cltime, sndloads, ents;
	float	sndload_ms, msg_ms, late_ms;
	int		waited;
	int		sent, pend_ms, cmd_msec, clamp;		// the command: 0 none, 1 sent, 2 sent early (instant shot); time since the last one; its msec; cl.time clamped to the snapshot (-1 low, 1 high)
	float	time_frac, lerp;
	float	yaw, pitch, org[3];					// the view angles drawn and the predicted origin
	float	slew, clock_err;					// the clock: ms added to it this frame to follow the snapshots; ms it was ahead of the snapshot that came in this frame
	int		snapshot, resync;					// a snapshot came in; the clock was set to it
	double	t_swap0, t_present;					// before and after the renderer's end of frame (the buffer swap); 0 = none this frame
	double	t_top, t_pump0, t_pump1, t_wait;	// the main loop before this frame: its top, the message pump's start and end, the end of the wait for the frame's time
	float	pump2_ms;							// the message pumps inside the frame
	int		msgs, raw_msgs, move_msgs, key_msgs;	// window messages since the frame before: dispatched by the pumps, WM_INPUT, WM_MOUSEMOVE, key and character
} lagfrec_t;
typedef struct { double t; int frame; float ms; char kind[8]; char name[64]; } lagfev_t;

cvar_t			*cl_lagtrace;
int				cl_lag_on;
int				cl_lag_clamp;		// cl_ents.c: cl.time was clamped to the snapshot this frame (-1 low, 1 high)
double			cl_lag_game_ms;
static int		lag_max, lag_n, lag_nev, lag_active_frames, lag_inactive_run;
static lagfrec_t	*lag_rec, lag_cur;
static lagfev_t	*lag_ev;
static int		lag_sndloads;
static float	lag_sndload_ms;
static double	lag_pump2_us;		// perf_pump2_us at the frame's start
static unsigned	lag_msgs[4];		// the message totals at the end of the frame before

double CL_LagMs (void)
{
	return Sys_MicroSeconds () * 0.001;
}

#define LAG_T(x)	do { if (cl_lag_on) lag_cur.x = CL_LagMs (); } while (0)

// around the renderer's end of frame, where the buffers are swapped (SCR_UpdateScreen): t0 before the call, now it is over
void CL_LagPresent (double t0)
{
	double	t1 = CL_LagMs ();

	if (cl_lag_on)
	{
		lag_cur.t_swap0 = t0;
		lag_cur.t_present = t1;
	}
	Perf_Present (t1);
}

void CL_LagEvent (const char *kind, const char *name, double ms)
{
	lagfev_t	*ev;

	if (!cl_lag_on)
		return;
	if (!strcmp (kind, "sound"))
	{
		lag_sndloads++;
		lag_sndload_ms += (float)ms;
	}
	if (lag_nev >= LAG_MAX_EVENTS)
		return;
	ev = &lag_ev[lag_nev++];
	ev->t = CL_LagMs ();
	ev->frame = lag_n;
	ev->ms = (float)ms;
	strncpy (ev->kind, kind, sizeof (ev->kind) - 1);
	ev->kind[sizeof (ev->kind) - 1] = 0;
	strncpy (ev->name, name, sizeof (ev->name) - 1);
	ev->name[sizeof (ev->name) - 1] = 0;
}

void CL_LagDump (const char *why)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		k;
	double	last_present = 0;

	if (!lag_rec || lag_n < 1)
	{
		cl_lag_on = 0;
		return;
	}
	cl_lag_on = 0;
	Com_sprintf (path, sizeof (path), "%s/kplag_eng.csv", FS_Gamedir ());
	f = FS_fopen (path, "w");
	if (f)
	{
		fprintf (f, "frame,t0_ms,t1_ms,period_ms,work_ms,msec,ran,state,framecount,cl_time,sv_ms,game_ms,net_ms,prep_ms,scr_ms,snd_ms,tail_ms,ents,snd_loads,snd_load_ms,msg_ms,late_ms,waited,sent,pend_ms,cmd_msec,time_frac,lerp,clamp,yaw,pitch,dyaw,org_x,org_y,org_z,dorg,slew_ms,snapshot,clock_err_ms,resync,swap_ms,t_present_ms,present_period_ms,post_ms,pump_ms,wait_ms,pre_ms,pump2_ms,msgs,raw_msgs,move_msgs,key_msgs\n");
		for (k = 0; k < lag_n; k++)
		{
			lagfrec_t	*r = &lag_rec[k];

			if (r->ran)
				fprintf (f, "%i,%.4f,%.4f,%.4f,%.4f,%i,1,%i,%i,%i,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%i,%i,%.4f,%.4f,%.4f,%i", k, r->t0, r->t1,
					k ? r->t0 - lag_rec[k-1].t0 : 0.0, r->t1 - r->t0, r->msec, r->state, r->framecount, r->cltime,
					r->t_sv - r->t0, r->game, r->t_net - r->t_cl0, r->t_scr0 - r->t_net, r->t_scr1 - r->t_scr0, r->t_snd1 - r->t_scr1,
					r->t1 - r->t_snd1, r->ents, r->sndloads, r->sndload_ms, r->msg_ms, r->late_ms, r->waited);
			else
				fprintf (f, "%i,%.4f,%.4f,%.4f,%.4f,%i,0,%i,%i,%i,%.4f,%.4f,0,0,0,0,0,%i,%i,%.4f,%.4f,%.4f,%i", k, r->t0, r->t1,
					k ? r->t0 - lag_rec[k-1].t0 : 0.0, r->t1 - r->t0, r->msec, r->state, r->framecount, r->cltime,
					r->t_sv - r->t0, r->game, r->ents, r->sndloads, r->sndload_ms, r->msg_ms, r->late_ms, r->waited);
			{
				// the command and the view of this frame; dyaw and dorg are the change from the frame before
				float	dyaw = 0, dorg = 0;

				if (k)
				{
					vec3_t	d;

					dyaw = r->yaw - lag_rec[k-1].yaw;
					if (dyaw > 180)
						dyaw -= 360;
					else if (dyaw < -180)
						dyaw += 360;
					VectorSubtract (r->org, lag_rec[k-1].org, d);
					dorg = VectorLength (d);
				}
				fprintf (f, ",%i,%i,%i,%.4f,%.4f,%i,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f,%.4f", r->sent, r->pend_ms, r->cmd_msec, r->time_frac, r->lerp,
					r->clamp, r->yaw, r->pitch, dyaw, r->org[0], r->org[1], r->org[2], dorg);
			}
			{
				// the clock against the snapshots, and the buffer swap: the time spent in it, the time right after it and
				// the time since the swap before. With vsync the swap waits for the display, so the period is close to the
				// display's cadence; without it, it is when the frames were handed over
				double	period = 0;

				if (r->t_present)
				{
					if (last_present)
						period = r->t_present - last_present;
					last_present = r->t_present;
				}
				fprintf (f, ",%.4f,%i,%.4f,%i,%.4f,%.4f,%.4f", r->slew, r->snapshot, r->clock_err, r->resync,
					r->t_present ? r->t_present - r->t_swap0 : 0.0, r->t_present, period);
			}
			// the time between the frames: period_ms = the work_ms of the frame before + post_ms + pump_ms + wait_ms + pre_ms.
			// post: from the end of the frame before to the top of the main loop (the log's flush; a pass of the loop that
			// ran no frame is in here too); pump: the main loop's message pump; wait: the wait for the frame's time (and the
			// sleep of a minimized window); pre: from there to this frame's start (the perf window's report). pump2 is the
			// message pumps inside this frame (part of net_ms), and the messages are those since the end of the frame before
			fprintf (f, ",%.4f,%.4f,%.4f,%.4f,%.4f,%i,%i,%i,%i\n", k ? r->t_top - lag_rec[k-1].t1 : 0.0, r->t_pump1 - r->t_pump0,
				(r->t_pump0 - r->t_top) + (r->t_wait - r->t_pump1), r->t0 - r->t_wait, r->pump2_ms,
				r->msgs, r->raw_msgs, r->move_msgs, r->key_msgs);
		}
		fclose (f);
	}
	Com_sprintf (path, sizeof (path), "%s/kplag_eng_events.csv", FS_Gamedir ());
	f = FS_fopen (path, "w");
	if (f)
	{
		fprintf (f, "t_ms,frame,kind,ms,name\n");
		for (k = 0; k < lag_nev; k++)
			fprintf (f, "%.4f,%i,%s,%.4f,%s\n", lag_ev[k].t, lag_ev[k].frame, lag_ev[k].kind, lag_ev[k].ms, lag_ev[k].name);
		fclose (f);
	}
	Com_Printf ("KPLAG_ENG_DONE %i frames, %i events (%s)\n", lag_n, lag_nev, why);
	free (lag_rec);
	lag_rec = NULL;
	free (lag_ev);
	lag_ev = NULL;
	lag_n = lag_nev = 0;
	if (cl_lagtrace)
		Cvar_Set ("cl_lagtrace", "0");
}

void CL_LagDump_f (void)
{
	CL_LagDump ("cl_lagdump");
}

// Qcommon_Frame entry (msec: what the main loop passed)
void CL_LagFrameBegin (int msec)
{
	if (!cl_lagtrace)
	{
		cl_lagtrace = Cvar_Get ("cl_lagtrace", "0", 0);
		Cmd_AddCommand ("cl_lagdump", CL_LagDump_f);
	}
	if (!cl_lag_on && cl_lagtrace->value >= 1 && !lag_rec)
	{
		lag_max = cl_lagtrace->value > LAG_MAX_FRAMES ? LAG_MAX_FRAMES : (int)cl_lagtrace->value;	// (a float above INT_MAX is no int)
		lag_rec = (lagfrec_t *)calloc (lag_max, sizeof (lagfrec_t));
		lag_ev = (lagfev_t *)calloc (LAG_MAX_EVENTS, sizeof (lagfev_t));
		if (!lag_rec || !lag_ev)
		{
			// out of memory: free what was got (the next frame would allocate again) and switch the trace off
			free (lag_rec);
			free (lag_ev);
			lag_rec = NULL;
			lag_ev = NULL;
			Com_Printf ("kplag: no memory for a trace of %i frames\n", lag_max);
			Cvar_Set ("cl_lagtrace", "0");
		}
		else
		{
			lag_n = lag_nev = lag_active_frames = lag_inactive_run = 0;
			lag_msgs[0] = perf_msgs;
			lag_msgs[1] = perf_msgs_raw;
			lag_msgs[2] = perf_msgs_move;
			lag_msgs[3] = perf_msgs_key;
			cl_lag_on = 1;
			Com_Printf ("kplag: engine trace of up to %i frames\n", lag_max);
		}
	}
	if (!cl_lag_on)
		return;
	memset (&lag_cur, 0, sizeof (lag_cur));
	lag_cur.t0 = CL_LagMs ();
	lag_cur.msec = msec;
	{
		lag_cur.t_top = cl_lag_loop_us[0] * 0.001;
		lag_cur.t_pump0 = cl_lag_loop_us[1] * 0.001;
		lag_cur.t_pump1 = cl_lag_loop_us[2] * 0.001;
		lag_cur.t_wait = cl_lag_loop_us[3] * 0.001;
		lag_pump2_us = perf_pump2_us;
		lag_cur.msg_ms = (float)cl_lag_msg_ms;
		lag_cur.late_ms = (float)cl_lag_late_ms;
		lag_cur.waited = cl_lag_waited;
	}
	lag_sndloads = 0;
	lag_sndload_ms = 0;
	cl_lag_game_ms = 0;
	cl_lag_clamp = 0;
}

void CL_LagMarkSv (void)
{
	LAG_T (t_sv);
}

void CL_LagFrameEnd (void)
{
	if (!cl_lag_on)
		return;
	lag_cur.t1 = CL_LagMs ();
	lag_cur.game = (float)cl_lag_game_ms;
	lag_cur.state = cls.state;
	lag_cur.framecount = cls.framecount;
	lag_cur.cltime = cl.time;
	lag_cur.ents = cls.state == ca_active ? cl.frame.num_entities : 0;
	lag_cur.sndloads = lag_sndloads;
	lag_cur.sndload_ms = lag_sndload_ms;
	lag_cur.clamp = cl_lag_clamp;
	lag_cur.pump2_ms = (float)((perf_pump2_us - lag_pump2_us) * 0.001);
	lag_cur.msgs = (int)(perf_msgs - lag_msgs[0]);
	lag_cur.raw_msgs = (int)(perf_msgs_raw - lag_msgs[1]);
	lag_cur.move_msgs = (int)(perf_msgs_move - lag_msgs[2]);
	lag_cur.key_msgs = (int)(perf_msgs_key - lag_msgs[3]);
	lag_msgs[0] = perf_msgs;
	lag_msgs[1] = perf_msgs_raw;
	lag_msgs[2] = perf_msgs_move;
	lag_msgs[3] = perf_msgs_key;
	lag_cur.time_frac = cl_time_frac;
	if (cls.state == ca_active)
	{
		lag_cur.lerp = cl.lerpfrac;
		lag_cur.yaw = cl.refdef.viewangles[YAW];
		lag_cur.pitch = cl.refdef.viewangles[PITCH];
		VectorCopy (cl.predicted_origin, lag_cur.org);
	}
	lag_rec[lag_n++] = lag_cur;
	if (lag_cur.ran && cls.state == ca_active)
	{
		lag_active_frames++;
		lag_inactive_run = 0;
	}
	else if (cls.state != ca_active)
		lag_inactive_run++;
	if (lag_n >= lag_max)
		CL_LagDump ("buffer full");
	else if (lag_active_frames >= 100 && lag_inactive_run >= 30)
		CL_LagDump ("demo ended");
	else if (cl_lagtrace->value < 1)
		CL_LagDump ("cl_lagtrace 0");
}

/*
As the community patch: asynchronous render and network. With cl_async 1 (the default) and a running game, the frame
rate is r_maxfps (0 = no limit) and commands go to the server at cl_maxfps, as the patch describes; a command is sent at once when the
fire button goes down ("instant shots"), and only about 20 times a second while nothing is pressed, moved or turned ("reduced idle
bandwidth"): at once when a snapshot arrives, because the server takes the time to its acknowledgement as the ping, and once in between.
cl_async 0, timedemos, and every state before the game runs take the synchronous path: one command per frame at cl_maxfps, as before.
*/
#define CL_IDLE_MS		60		// idle: the command between two snapshots 100 ms apart; past the middle, so a late snapshot brings no third

static qboolean CL_AsyncActive (void)
{
	return cl_async && cl_async->value && !cl_timedemo->value && cls.state == ca_active;
}

// Between two commands the view follows the input: the time since the last command is predicted as a pending command
// (cl_pred.c). Only in live play at the real clock: demo playback, fixedtime and timescale keep the view of the commands sent.
int				cl_async_on;			// this frame took the cl_async path
int				cl_pending_msec;		// the time the pending command covers; 0 = none

static qboolean CL_SmoothActive (void)
{
	return CL_AsyncActive () && cl_async_smooth->value && !cl.attractloop && !fixedtime->value && (!timescale->value || timescale->value == 1);
}

static cl_phys_sched_t	cl_phys_sched;
static cl_interp_auto_t	cl_interp_state;

static void CL_PhysSched_Clear (void)
{
	CL_PhysSched_Reset (&cl_phys_sched);
}

static qboolean CL_InterpAutoActive (void)
{
	return (cl_interp_auto && cl_interp_auto->value && KP_OptEnabled ("cl_interp_auto")
		&& cl_clock_smooth && cls.state == ca_active && !cl.attractloop) ? true : false;
}

void CL_InterpAuto_Reset (void)
{
	CL_InterpAuto_ResetState (&cl_interp_state, (float)(cls.frame_msec > 0 ? cls.frame_msec : 100));
}

void CL_InterpAuto_ObserveFrame (int serverframe, int netchan_dropped)
{
	if (cls.state != ca_active || cl.attractloop)
		return;
	CL_InterpAuto_OnSnapshot (&cl_interp_state, serverframe, Sys_MicroSeconds () * 0.001,
		(float)(cls.frame_msec > 0 ? cls.frame_msec : 100), netchan_dropped);
}

float CL_InterpAuto_BiasMs (void)
{
	return CL_InterpAuto_ExtraDelayMs (&cl_interp_state,
		(float)(cls.frame_msec > 0 ? cls.frame_msec : 100),
		CL_InterpAutoActive () ? 1 : 0);
}

float CL_InterpAuto_LossPct (void)
{
	return cl_interp_state.snap_loss_pct;
}

float CL_PhysSched_StepFrac (void)
{
	int step = CL_PhysStepMsec (cl_maxfps ? cl_maxfps->value : 0.0f);
	if (step <= 0)
		step = CL_PHYS_STEP_MSEC;
	if (cl_phys_sched.in_idle)
		return 0.0f;
	return (float)(cl_phys_sched.accum_ms / (double)step);
}

double CL_PhysSched_VisualBankedMs (void)
{
	return CL_PhysSched_BankedMs (&cl_phys_sched);
}

int CL_PhysSched_VisualStepMsec (void)
{
	int step = CL_PhysStepMsec (cl_maxfps ? cl_maxfps->value : 0.0f);
	return (step > 0) ? step : CL_PHYS_STEP_MSEC;
}

static qboolean CL_FpsPhysicsActive (void);

qboolean CL_PhysSmoothActive (void)
{
	return (cl_phys_smooth && cl_phys_smooth->value != 0.0f
		&& cl_async_smooth && cl_async_smooth->value != 0.0f
		&& CL_FpsPhysicsActive ()) ? true : false;
}

int CL_CurrentRenderOffsetMs (void)
{
	double render_ms;
	int ofs;

	if (!cl.frame.valid)
		return -(cls.frame_msec > 0 ? cls.frame_msec : 100);
	render_ms = (double)cl.time + (double)cl_time_frac;
	ofs = (int)floor (render_ms - (double)cl.frame.servertime + 0.5);
	if (ofs < -300)
		ofs = -300;
	else if (ofs > 50)
		ofs = 50;
	return ofs;
}

static qboolean CL_FpsPhysicsActive (void)
{
	return (cl_fps_physics && cl_fps_physics->value && KP_OptEnabled ("cl_fps_physics")
		&& cls.state == ca_active && !cl_paused->value && !cl_timedemo->value
		&& !cl.attractloop && !fixedtime->value
		&& (!timescale->value || timescale->value == 1.0f)) ? true : false;
}

/*
==================
CL_ClockSync

After the packets of a frame are read: the newest snapshot against the clock (cl_clock_err, measured by CL_ParseFrame).
Small distances are left to the frames (CL_Frame takes them out slowly); a clock that is far off is set to the start of
the snapshot's interval, as Quake II did for every distance.
==================
*/
static void CL_ClockSync (void)
{
	static int	far_side;		// the last snapshot was over CL_CLOCK_SOFT off: 1 ahead, -1 behind
	float		soft, hard;
	int			side;

	if (!cl_clock_smooth || cls.state != ca_active)
	{
		cl_clock_smooth = 0;
		cl_clock_err = 0;
		far_side = 0;
		CL_InterpAuto_StepDelayDt (&cl_interp_state, (float)(cls.frame_msec > 0 ? cls.frame_msec : 100), cls.frametime, 0);
		return;
	}
	/* Wave 2 B1: frame-rate independent slew (40 ms/s) over wall-clock [0, 75 ms] bias */
	CL_InterpAuto_StepDelayDt (&cl_interp_state, (float)(cls.frame_msec > 0 ? cls.frame_msec : 100),
		cls.frametime, CL_InterpAutoActive () ? 1 : 0);
	/* Wave 2 B1 fallback: report interp_bias via "\x7Fp ilrp <ms>" only on remote KPX servers when clc_move_ext is inactive */
	if (cls.kpded2_proto && KP_OptIsRemoteKPX () && !(cls.kpxnet_mask & KPXNET_MCMD) && !cl.attractloop)
	{
		int bias_ms = (int)(CL_InterpAuto_BiasMs () + 0.5f);
		if (bias_ms < 0) bias_ms = 0;
		else if (bias_ms > 75) bias_ms = 75;
		if (cls.last_sent_ilrp < 0 || (abs (bias_ms - cls.last_sent_ilrp) >= 2 && cls.realtime - cls.last_ilrp_rt >= 250))
		{
			cls.last_sent_ilrp = bias_ms;
			cls.last_ilrp_rt = cls.realtime;
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, va ("\x7fp ilrp %d", bias_ms));
		}
	}
	if (!cl_clock_new)
		return;

	if (cl_lag_on)
	{
		lag_cur.snapshot = 1;
		lag_cur.clock_err = cl_clock_err;
	}
	// the thresholds are shares of the snapshot interval (kpded2's update rate above 10 makes it shorter); 50 and 200 ms at 10 Hz
	soft = CL_CLOCK_SOFT * cls.frame_msec / 100.0f;
	hard = CL_CLOCK_HARD * cls.frame_msec / 100.0f;
	side = cl_clock_err > soft ? 1 : cl_clock_err < -soft ? -1 : 0;
	if (cl_clock_err > hard || cl_clock_err < -hard || (side && side == far_side))
	{
		if (cl_showclamp->value)
			Com_Printf ("clock set %i\n", (int)cl_clock_err);
		cl.time = cl.frame.servertime - cls.frame_msec - (int)(CL_InterpAuto_BiasMs () + 0.5f);
		cl_time_frac = 0;
		cl_clock_err = 0;
		far_side = 0;
		if (cl_lag_on)
			lag_cur.resync = 1;
	}
	else
		far_side = side;
}

// the frame rate the main loop paces at (sys_win.c); 0 = no limit
float CL_FrameRateLimit (void)
{
	if (CL_VR_IsActive ())
		return 0;
	if (CL_AsyncActive ())
		return r_maxfps->value > 0 ? r_maxfps->value : 0;
	return cl_maxfps ? cl_maxfps->value : 0;
}

#define CL_DL_RENDER_MS		50		// while downloading: the screen is drawn every 50 ms (20 fps), the network every pass
#define CL_IDLE_MS		60		// idle: the command between two snapshots 100 ms apart; past the middle, so a late snapshot brings no third

void CL_Frame (int msec)
{
	static int	extratime;
	static int  lasttimecalled;
	static int	async_ms;		// time since the last command
	static int	sent_frame;		// the snapshot the last command acknowledged
	static float	async_credit;	// how far the last command was late (the next one may go that much earlier), so the average rate is cl_maxfps
	static double	extra_exact;	// as extratime, from the performance counter
	double			rate_clock;		// the clock before this frame's time (the perf window's check)
	int				rate_live, rate_pend = 0;
	int			frame_ms;

	if (dedicated->value)
		return;

	CL_DemoFrame ();		// the wheel's change of a demo's speed, or its going back
	CL_RecordFrame ();

	extratime += msec;
	extra_exact += sys_frame_exact_ms;

	// a running download is served on every pass of the main loop, before any frame limit (rate, cl_maxfps, vsync); the
	// screen is then drawn at most every CL_DL_RENDER_MS (the progress display)
	if (!cl_timedemo->value && CL_DownloadPump ())
	{
		if (extratime < CL_DL_RENDER_MS)
			return;
	}
	else
	if (!cl_timedemo->value)
	{
		if (!cls.download || !cls.dl_got)
		{
			if (cls.state == ca_connected && extratime < 100)
			return;			// don't flood packets out while connecting
		}
		else if (cls.state == ca_connected && extratime < (int)(1000.0 / (rate->value * 0.005)))
			return;
		if (Sys_FramePaced)
		{
			// over 1000 frames a second the millisecond clock has not moved in most passes. Without cl_async every
			// frame sends a command: wait for the clock (cl_async draws these frames, at their exact time)
			if (!CL_AsyncActive () && extratime < 1)
				return;
		}
		else		// with precise pacing the main loop applies cl_maxfps itself
		{
		if (CL_AsyncActive ())
		{
			if (!CL_VR_IsActive () && r_maxfps->value > 0 && extratime < 1000/r_maxfps->value)
				return;			// the render rate
		}
		else
		{
		if (extratime < 1000/cl_maxfps->value)
			return;			// framerate is too high
		if (!Com_ServerState() && rate->value < 15000 && extratime < (int)(1000.0 / (rate->value * 0.004 + 20.0)))
			return;			// framerate is too high
		}
		}
	}

	if (cl_lag_on)
	{
		lag_cur.ran = 1;
		LAG_T (t_cl0);
	}

	CL_NetStats_Frame ();		// net.window (cl_netstats.c)

	CL_ScriptFrame ();

	// let the mouse activate or deactivate
	IN_Frame ();

	// decide the simulation time
	cls.frametime = extratime/1000.0;
	rate_clock = cl.time + (double)cl_time_frac;
	cl.time += extratime;
	cls.realtime = curtime;

	// cl.time counts whole milliseconds, so at 120 frames a second its steps are 8, 8, 9, 8... while the frames are 8.33 ms
	// apart: everything interpolated by it moved unevenly. cl_time_frac carries the difference to the performance counter's
	// time (within a millisecond; a slow pull to zero takes up any drift between the two clocks). cl.time itself, the
	// commands and everything the server and the game see stay whole milliseconds.
	if (CL_SmoothActive ())
	{
		cl_time_frac += (float)(extra_exact - extratime);
		cl_time_frac -= cl_time_frac * 0.02f;
		if (cl_time_frac > 1)
			cl_time_frac = 1;
		else if (cl_time_frac < -1)
			cl_time_frac = -1;
		cl_move_frac += (float)(extra_exact - extratime);
		cl_move_frac -= cl_move_frac * 0.02f;
		if (cl_move_frac > 1)
			cl_move_frac = 1;
		else if (cl_move_frac < -1)
			cl_move_frac = -1;
	}
	else
		cl_time_frac = cl_move_frac = 0;

	// the clock follows the snapshots (see cl_clock_err above): a part of the distance measured at the last one is
	// taken out in this frame
	if (CL_SmoothActive () && !cl_paused->value)
	{
		float	ms = (float)extra_exact, slew, most;

		if (ms > 200)
			ms = 200;
		slew = cl_clock_err * ms / CL_CLOCK_TAU;
		most = CL_CLOCK_RATE * ms;
		if (slew > most)
			slew = most;
		else if (slew < -most)
			slew = -most;
		cl_clock_err -= slew;
		cl_time_frac -= slew;
		// whole milliseconds go into cl.time (it never runs backwards for this)
		if (cl_time_frac >= 1)
		{
			cl.time++;
			cl_time_frac -= 1;
		}
		else if (cl_time_frac <= -1 && extratime > 0)
		{
			cl.time--;
			cl_time_frac += 1;
		}
		cl_clock_smooth = 1;
		if (cl_lag_on)
			lag_cur.slew = -slew;
	}
	else
	{
		cl_clock_smooth = 0;
		cl_clock_err = 0;
	}
	cl_clock_new = 0;

	// the perf window's check of the clocks (kpperf.c): how far the client's clock went in this frame, against the
	// performance counter. Only frames of a running game at the real clock count (not a hitch, where the times are capped)
	rate_live = perf_on && cls.state == ca_active && !cl_paused->value && !cl_timedemo->value && !fixedtime->value
		&& (!timescale->value || timescale->value == 1) && SV_DemoTimeScale () == 1 && extra_exact <= 200;
	if (rate_live)
	{
		perf_real_ms += extra_exact;
		perf_clock_ms += cl.time + (double)cl_time_frac - rate_clock;
		if (!cl.attractloop)
			perf_cmd_real_ms += extra_exact;
	}
	rate_live = rate_live && !cl.attractloop;
	{
	double frame_exact_ms = extra_exact;
	extra_exact = 0;

	frame_ms = extratime;
	extratime = 0;
#if 0
	if (cls.frametime > (1.0 / cl_minfps->value))
		cls.frametime = (1.0 / cl_minfps->value);
#else
	if (cls.frametime > (1.0 / 5))
		cls.frametime = (1.0 / 5);
#endif

	// if in the debugger last frame, don't timeout
	if (msec > 5000)
		cls.netchan.last_received = Sys_Milliseconds ();

	// fetch results from server
	CL_ReadPackets ();
	CL_FlushStuffedCommands ();
	CL_CheckUpdateRate ();
	CL_ClockSync ();

	// send a new command message to the server
	if (CL_FpsPhysicsActive ())
	{
		double			dt_ms = (frame_exact_ms > 0.0) ? frame_exact_ms : (double)frame_ms;
		double			idle_ms = cls.sv_fps > 10 ? 1000.0 / (double)cls.sv_fps : (double)CL_IDLE_MS;
		double			bank0 = CL_PhysSched_BankedMs (&cl_phys_sched);
		qboolean		is_idle, ack, fire_edge, early_shot = false;
		cl_phys_plan_t	plan;
		int				s, sent_msec = 0, sent_cnt = 0;

		Sys_SendKeyEvents ();
		IN_Commands ();
		CL_ExecuteCbuf ();
		CL_AsyncInput ();
		fire_edge = CL_AsyncFirePressed ();

		{
			/* Wave 2 E-NEW-1: fix KPX-IDLE-GRAV-0429 (-9.5 u/s flat-ground gravity tick & dead/spec states) */
			qboolean on_ground_still = ((cl.frame.playerstate.pmove.pm_flags & PMF_ON_GROUND)
				&& cl.frame.kpx_pm_velocity[0] == 0
				&& cl.frame.kpx_pm_velocity[1] == 0
				&& cl.frame.kpx_pm_velocity[2] <= 0) ? true : false;
			qboolean dead_or_spec = (cl.frame.playerstate.pmove.pm_type == PM_DEAD
				|| cl.frame.playerstate.pmove.pm_type == PM_SPECTATOR) ? true : false;
			is_idle = (!fire_edge && CL_InputIdle () && !CL_Input_JumpLatchActive ()
				&& (on_ground_still || dead_or_spec)) ? true : false;
		}
		ack = (is_idle && cl.frame.valid && cl.frame.serverframe != sent_frame) ? true : false;

		/* Wave 2 B4: gentle server-driven clock dilation (+-2000 ppm) while keeping exact 12 ms physics steps */
		if ((cls.kpxnet_mask & KPXNET_CLKDIL) && cls.clk_dil_ppm != 0 && !is_idle)
			dt_ms *= (1.0 + (double)cls.clk_dil_ppm * 1e-6);

		CL_PhysSched_Advance (&cl_phys_sched, dt_ms, cl_maxfps->value, idle_ms,
			is_idle ? 1 : 0, ack ? 1 : 0, &plan);

		if (plan.is_idle_frame)
			CL_NetStats_Idle (frame_ms);

		if (plan.idle_pad_msec > 0 || plan.num_steps > 0)
		{
			CL_FixCvarCheats ();
			CL_SyncKPXUserinfo ();

			if (cls.kpxnet_mask & KPXNET_MCMD)
			{
				CL_SendCmdBundleFixed (plan.idle_pad_msec, plan.num_steps, plan.step_msec);
				sent_frame = cl.frame.serverframe;
				if (plan.idle_pad_msec > 0)
				{
					sent_msec += plan.idle_pad_msec;
					sent_cnt++;
				}
				sent_msec += plan.num_steps * plan.step_msec;
				sent_cnt += plan.num_steps;
			}
			else
			{
				if (plan.idle_pad_msec > 0)
				{
					CL_SendCmdFixed (plan.idle_pad_msec, false, true);
					sent_frame = cl.frame.serverframe;
					sent_msec += cl.cmd.msec;
					sent_cnt++;
				}
				for (s = 0; s < plan.num_steps; s++)
				{
					CL_SendCmdFixed (plan.step_msec, s > 0 ? true : false, false);
					sent_frame = cl.frame.serverframe;
					sent_msec += cl.cmd.msec;
					sent_cnt++;
				}
			}
			CL_CheckForResend ();
		}
		else if (fire_edge)
		{
			/* Step 5a 1.1: instant-shot fast-path under cl_fps_physics without double-charging */
			int flush_msec = CL_PhysSched_FlushShot (&cl_phys_sched, &plan);
			if (flush_msec > 0)
			{
				CL_FixCvarCheats ();
				CL_SyncKPXUserinfo ();
				cl_netstats_early = 1;
				early_shot = true;
				CL_SendCmdFixed (flush_msec, false, false);
				sent_frame = cl.frame.serverframe;
				sent_msec += cl.cmd.msec;
				sent_cnt++;
				CL_CheckForResend ();
			}
		}

		if (rate_live)
			perf_cmd_ms += (double)sent_msec + CL_PhysSched_BankedMs (&cl_phys_sched) - bank0;

		async_ms = 0;
		async_credit = 0;
		cl_async_on = 1;
		if (cl_async_smooth && cl_async_smooth->value)
		{
			cl_pending_msec = plan.pending_msec;
			cl_move_frac = plan.move_frac;
		}
		else
		{
			cl_pending_msec = 0;
			cl_move_frac = 0.0f;
		}
		if (cl_lag_on)
		{
			lag_cur.sent = early_shot ? 2 : (sent_cnt > 0 ? 1 : 0);
			lag_cur.cmd_msec = sent_msec;
			lag_cur.pend_ms = cl_pending_msec;
		}
	}
	else if (CL_AsyncActive ())
	{
		float			interval = cl_maxfps->value > 0 ? 1000 / cl_maxfps->value : 0;
		float			idle_ms = cls.sv_fps > 10 ? 1000.0f / cls.sv_fps : CL_IDLE_MS;	// a kpded2 server above 10 wants a command a server frame
		qboolean		send, ack = false;

		CL_PhysSched_Reset (&cl_phys_sched);
		CL_Input_ResetPhysics ();
		rate_pend = async_ms;
		async_ms += frame_ms;
		Sys_SendKeyEvents ();		// key events now, so a shot can go out in this frame
		IN_Commands ();
		CL_ExecuteCbuf ();			// execute + / - key commands immediately so movement releases never lag a frame
		CL_AsyncInput ();			// mouse look at the render rate
		if (CL_InputIdle () && interval < idle_ms)
		{
			interval = idle_ms;
			ack = cl.frame.valid && cl.frame.serverframe != sent_frame;
			CL_NetStats_Idle (frame_ms);
		}
		send = ack || async_ms + async_credit >= interval || CL_AsyncFirePressed ();
		if (async_ms < 1)
			send = false;		// no millisecond since the last command (over 1000 frames a second): a command covers at least one
		cl_netstats_early = send && !ack && async_ms + async_credit < interval;	// net.shot: an instant shot (cl_netstats.c)
		if (cl_lag_on)
			lag_cur.sent = send ? 1 + cl_netstats_early : 0;
		if (send)
		{
			float	ft = cls.frametime;

			cls.frametime = async_ms / 1000.0;	// the command covers the time since the last one
			if (cls.frametime > 0.2)
				cls.frametime = 0.2;
			CL_SendCommand ();
			sent_frame = cl.frame.serverframe;
			cls.frametime = ft;
			async_credit += async_ms - interval;
			if (async_credit < 0 || async_credit > interval)
				async_credit = 0;
			async_ms = 0;
		}
		// the perf window's check: the time the commands cover (what was sent, and what the next one has so far)
		if (rate_live)
			perf_cmd_ms += (send ? cl.cmd.msec : 0) + async_ms - rate_pend;
		cl_async_on = 1;
		cl_pending_msec = CL_SmoothActive () ? async_ms : 0;
		if (cl_lag_on)
		{
			lag_cur.cmd_msec = send ? cl.cmd.msec : 0;
			lag_cur.pend_ms = async_ms;
		}
	}
	else
	{
		CL_PhysSched_Reset (&cl_phys_sched);
		CL_Input_ResetPhysics ();
		cl_async_on = 0;
		cl_pending_msec = 0;
		async_ms = 0;
		async_credit = 0;
		if (!cl_timedemo->value)
		{
			Sys_SendKeyEvents ();
			IN_Commands ();
			CL_ExecuteCbuf ();
		}
		CL_SendCommand ();
		if (rate_live)
			perf_cmd_ms += cl.cmd.msec;
		if (cl_lag_on)
		{
			lag_cur.sent = 1;
			lag_cur.cmd_msec = cl.cmd.msec;
		}
	}
	}

	// predict all unacknowledged movements
	CL_PredictMovement ();

	if (s_reverb_test)
		CL_UpdateReverb ();

	LAG_T (t_net);

	// E-13: If cl_kpxnet or kp_client_kpx_opts was turned off mid-match (e.g. preset downgrade),
	// renegotiate Wave 2 extensions cleanly with the server so hitconfirm/evred/subtick stop immediately.
	if (cls.state == ca_active && !cl.attractloop && cls.kpxnet_mask != 0)
	{
		unsigned int allowed = CL_KpxNetSupportedMask ();
		if ((cls.kpxnet_mask & ~allowed) != 0)
		{
			unsigned int next_mask = cls.kpxnet_mask & allowed;
			cls.kpxnet_mask = next_mask;
			if (!(next_mask & KPXNET_CLKDIL))
				cls.clk_dil_ppm = 0;
			if (!(next_mask & KPXNET_MOVERS))
				CL_PredMovers_ClearServer ();
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, va ("\x7fp kpxack %x 0", next_mask));
			CL_SyncKPXUserinfo ();
			Com_DPrintf ("kpxnet: renegotiated mask -> 0x%x\n", next_mask);
		}
	}

	// allow rendering DLL change and VR session lifecycle updates
	VID_CheckChanges ();
	CL_VR_Frame ();
	if (!cl.refresh_prepped && cls.state == ca_active)
		CL_PrepRefresh ();

	// update the screen
	LAG_T (t_scr0);
	if (host_speeds->value)
		time_before_ref = Sys_Milliseconds ();
	{
		double	perf_t = perf_on ? KPLog_Time () : 0;	// the perf window's renderer share (kpperf.c)

		SCR_UpdateScreen ();
		if (perf_on)
			perf_ref_s += KPLog_Time () - perf_t;
	}
	if (host_speeds->value)
		time_after_ref = Sys_Milliseconds ();
	LAG_T (t_scr1);

	// update audio
	CL_AnimEventsFrame ();
	S_Update (cl.refdef.vieworg, cl.v_forward, cl.v_right, cl.v_up);
	LAG_T (t_snd1);

	CDAudio_Update();
	S_MusicUpdate ();
	CL_RunDLights ();
	CL_RunLightStyles ();
	SCR_RunCinematic ();
	SCR_RunConsole ();

	if (cl_config_dirty && cl_config_loaded && (cls.realtime - cl_config_dirty_time) >= 500
		&& !(cls.state == ca_active && cls.key_dest == key_game && cl.frame.playerstate.pmove.pm_type != PM_FREEZE))
		CL_WriteConfiguration ();

	cls.framecount++;

	if ( log_stats->value )
	{
		if ( cls.state == ca_active )
		{
			if ( !lasttimecalled )
			{
				lasttimecalled = Sys_Milliseconds();
				if ( log_stats_file )
					fprintf( log_stats_file, "0\n" );
			}
			else
			{
				int now = Sys_Milliseconds();

				if ( log_stats_file )
					fprintf( log_stats_file, "%d\n", now - lasttimecalled );
				lasttimecalled = now;
			}
		}
	}

	// parental lock password check
	if (cl_parental_password->modified)
	{
		cl_parental_password->modified = false;
		if (!strcmp (parental_buf, cl_parental_password->string))
		{
			Com_Printf ("Password Matched, parental lock TEMPORARILY disabled.\n");
			Cvar_ForceSet ("cl_parental_override", "1");
		}
		else
			Com_Printf ("Password incorrect, parental lock un-changed.\n");
	}
}

int SV_DemoClientActive (void)
{
	return cls.state == ca_active;
}

static int CL_DemoPacketsPerSec (void)
{
	int fm = cls.frame_msec;
	if (fm <= 0)
		fm = 100;
	return (1000 + fm / 2) / fm;
}

static void CL_DemoNextMap_f (void)
{
	extern int sv_demo_hud_until;
	extern qboolean SV_DemoNextMap (int delta);
	if (!cl.attractloop)
	{
		Com_Printf ("Not playing a demo.\n");
		return;
	}
	if (SV_DemoNextMap (1))
		sv_demo_hud_until = cls.realtime + 2500;
}

static void CL_DemoPrevMap_f (void)
{
	extern int sv_demo_hud_until;
	extern qboolean SV_DemoNextMap (int delta);
	if (!cl.attractloop)
	{
		Com_Printf ("Not playing a demo.\n");
		return;
	}
	if (SV_DemoNextMap (-1))
		sv_demo_hud_until = cls.realtime + 2500;
}

static void CL_DemoMapsList_f (void)
{
	extern void SV_DemoScanSegments (void);
	extern int SV_DemoGetSegmentCount (void);
	extern int SV_DemoGetCurrentSegment (void);
	extern qboolean SV_DemoGetSegmentInfo (int idx, char *map_out, int map_sz, char *title_out, int title_sz, int *pkt_out);
	int n, cur, i;

	if (!cl.attractloop)
	{
		Com_Printf ("Not playing a demo.\n");
		return;
	}
	SV_DemoScanSegments ();
	n = SV_DemoGetSegmentCount ();
	cur = SV_DemoGetCurrentSegment ();
	Com_Printf ("Demo map segments (%d):\n", n);
	for (i = 0; i < n; i++)
	{
		char mname[64], title[64];
		int pkt = 0;
		SV_DemoGetSegmentInfo (i, mname, sizeof(mname), title, sizeof(title), &pkt);
		Com_Printf ("  %s%2d: %-24s (pkt %d)%s%s\n",
			(i == cur) ? "* " : "  ", i + 1, mname, pkt,
			(title[0] && Q_stricmp (title, mname)) ? " - " : "",
			(title[0] && Q_stricmp (title, mname)) ? title : "");
	}
}

static void CL_DemoMapJump_f (void)
{
	extern int sv_demo_hud_until;
	extern qboolean SV_DemoJumpToSegment (int seg_idx);
	int idx;

	if (!cl.attractloop)
	{
		Com_Printf ("Not playing a demo.\n");
		return;
	}
	if (Cmd_Argc () < 2)
	{
		CL_DemoMapsList_f ();
		Com_Printf ("Usage: demo_map <1..N>\n");
		return;
	}
	idx = atoi (Cmd_Argv (1)) - 1;
	if (SV_DemoJumpToSegment (idx))
		sv_demo_hud_until = cls.realtime + 2500;
	else
		Com_Printf ("Invalid map segment number.\n");
}

static void CL_DemoPause_f (void)
{
	extern int sv_demo_hud_until;
	if (!cl.attractloop)
		return;
	Cvar_SetValue ("paused", Cvar_VariableValue ("paused") != 0.0f ? 0.0f : 1.0f);
	sv_demo_hud_until = cls.realtime + 2000;
}

static void CL_DemoRewind_f (void)
{
	extern int sv_demo_hud_until;
	extern void SV_DemoSeekPackets (int delta_packets, qboolean restart);
	float secs = (Cmd_Argc () >= 2) ? (float)atof (Cmd_Argv (1)) : 5.0f;
	int pkts;

	if (!cl.attractloop)
		return;
	if (secs <= 0.0f)
		secs = 5.0f;
	pkts = (int)(secs * (float)CL_DemoPacketsPerSec () + 0.5f);
	if (pkts < 1) pkts = 1;
	SV_DemoSeekPackets (-pkts, false);
	sv_demo_hud_until = cls.realtime + 2000;
}

static void CL_DemoFastForward_f (void)
{
	extern int sv_demo_hud_until;
	extern void SV_DemoSeekPackets (int delta_packets, qboolean restart);
	float secs = (Cmd_Argc () >= 2) ? (float)atof (Cmd_Argv (1)) : 10.0f;
	int pkts;

	if (!cl.attractloop)
		return;
	if (secs <= 0.0f)
		secs = 10.0f;
	pkts = (int)(secs * (float)CL_DemoPacketsPerSec () + 0.5f);
	if (pkts < 1) pkts = 1;
	SV_DemoSeekPackets (pkts, false);
	sv_demo_hud_until = cls.realtime + 2000;
}

static void CL_DemoSpeed_f (void)
{
	extern int sv_demo_hud_until;
	float spd;

	if (!cl.attractloop)
		return;
	if (Cmd_Argc () < 2)
	{
		Com_Printf ("Demo speed: %.2gx (paused=%d). Usage: demo_speed <0|0.25..64>\n",
			timescale ? timescale->value : 1.0f, Cvar_VariableValue ("paused") != 0.0f ? 1 : 0);
		return;
	}
	spd = (float)atof (Cmd_Argv (1));
	if (spd <= 0.0f)
	{
		Cvar_SetValue ("paused", 1);
	}
	else
	{
		if (spd < 0.1f) spd = 0.1f;
		if (spd > 64.0f) spd = 64.0f;
		Cvar_SetValue ("paused", 0);
		Cvar_SetValue ("timescale", spd);
	}
	sv_demo_hud_until = cls.realtime + 2000;
}


//============================================================================

/*
====================
CL_LogFields

the client's logfmt fields for the startup event: the renderer's video/GL fields
(refexport slot 37) and the sound device. Empty on a dedicated server.
====================
*/
int CL_LogFields (char *buf, int size)
{
	int			n = 0;

	buf[0] = 0;
	if (dedicated->value || size < 2)
		return 0;
	if (re.LogFields)
		n = re.LogFields (0, buf, size);
	if (n < size - 2)
	{
		if (n)
			buf[n++] = ' ';
		n += S_LogFields (buf + n, size - n);
	}
	return n;
}

/*
====================
CL_Init
====================
*/
void CL_Init (void)
{
	if (dedicated->value)
		return;		// nothing running on the client

	// all archived variables will now be loaded

	in_script = Cvar_Get ("in_script", "0", CVAR_NOSET);	// before the window, whose keys it stops

	Con_Init ();
	Key_LoadConHistory ();
	CL_CheckSystem ();	
#if defined __linux__ || defined __sgi
	S_Init ();	
	VID_Init ();
#else
	VID_Init ();
	S_Init ();	// sound must be initialized after window is created
#endif
	
	CL_AllocStatePools (NULL);
	V_Init ();
	
	net_message.data = net_message_buffer;
	net_message.maxsize = sizeof(net_message_buffer);

	M_Init ();	
	
	SCR_Init ();
	cls.disable_screen = true;	// don't draw yet

	S_MusicInit ();
	CDAudio_Init ();
	CL_InitLocal ();
	{
		extern void CL_Hurt_Init (void);
		extern void CL_Vote_Init (void);
		CL_Hurt_Init ();
		CL_Vote_Init ();
	}
	CL_KPX_FX_Init ();
	CL_HttpDL_Init ();
	CL_VR_Init ();
	IN_Init ();

//	Cbuf_AddText ("exec autoexec.cfg\n");
	FS_ExecAutoexec ();
	Cbuf_Execute ();

	if (fs_gamedirvar && KP_ModBinds_IsModGamedir (fs_gamedirvar->string))
		CL_ModBinds_LoadAndApply (fs_gamedirvar->string);
	else
		CL_ApplyCrashDefaultBinds (false);
	cl_config_loaded = true;
}


/*
===============
CL_Shutdown

Com_Quit and Com_Error call this before the log file is closed, and Sys_Error
for the fatal errors that do not come through Com_Error.  When Com_Error's
Sys_Error calls it again, it returns at once.
===============
*/
void CL_Shutdown(void)
{
	static qboolean isdown = false;
	
	if (isdown)
		return;
	isdown = true;

	CL_ModBinds_Flush ();
	FS_SetRemoteModActive (false, false);
	if (cl_remote_gamedir_changed)
	{
		FS_SetGamedir (cl_startup_gamedir);
		cl_remote_gamedir_changed = false;
	}
	if (Key_HasStartupBindings ())
		Key_RestoreStartupBindings (true);
	if (CL_HasStartupCvars ())
		CL_RestoreStartupCvars (true);

	CL_WriteConfiguration (); 
	CL_ModBinds_Clear ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_shutdown ();
#endif

	CDAudio_Shutdown ();
	S_Shutdown();
	IN_Shutdown ();
	CL_VR_Shutdown ();
	VID_Shutdown();
	V_ShutdownPools ();
	CL_FreeParticles ();
	CL_HttpDL_Shutdown ();
	Netchan_FreeKPX (&cls.netchan);
	CL_FreeStatePools ();
	free (cl_parse_entities);
	cl_parse_entities = NULL;
}


