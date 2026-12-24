/*
 * kpxnet_test.c: Offline verification of KPX Layer B (PROTOCOL_KPX = 33,
 * Netchan fragmentation, 32-bit 29.3 coords, entity delta wire format, PmoveEx,
 * KPXS extended save header, and live dual-ABI v3+v4 monkey-mod gamex86.dll).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "qcommon.h"
#include "../client/cl_inflate.h"
#include "../game/game_sdk.h"
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;
extern jmp_buf abortframe;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

/* Packet capture ring for simulated NET_SendPacket -> Netchan_Process */
#define MAX_CAP_PKTS 128
#define MAX_CAP_LEN  2048
typedef struct {
	byte	data[MAX_CAP_LEN];
	int		len;
	netsrc_t sock;
} cap_pkt_t;

static cap_pkt_t g_pkts[MAX_CAP_PKTS];
static int g_num_pkts = 0;

/* Required globals and stubs for common.c, net_chan.c, pmove.c */
float vec3_origin_dummy[3] = {0, 0, 0};
static cvar_t s_dummy_cvar = { "dummy", "0", NULL, 0, false, 0.0f, NULL };
static cvar_t s_qport_cvar = { "qport", "1234", NULL, 0, false, 1234.0f, NULL };
static cvar_t s_zero_cvar  = { "zero", "0", NULL, 0, false, 0.0f, NULL };
static cvar_t s_maxclients = { "maxclients", "32", NULL, 0, false, 32.0f, NULL };
static cvar_t s_ext_game   = { "kp_extlimits_game", "0", NULL, 0, false, 0.0f, NULL };

int curtime = 1000;
cvar_t *maxclients = &s_maxclients;
cvar_t *sv_enforcetime = &s_zero_cvar;
cvar_t *sv_fps = NULL;
int s_rate_i = 0;
int logfile_active_dummy = 0;

/* stubs for common.c */
int com_argc_dummy = 0;
int cl_lag_dummy = 0;

void Sys_Error (char *error, ...)
{
	va_list ap;
	va_start(ap, error);
	vfprintf(stderr, error, ap);
	va_end(ap);
	exit(2);
}

void Sys_Quit (void) { exit(0); }
int Sys_Milliseconds (void) { return curtime; }
char *Sys_ConsoleInput (void) { return NULL; }
void Sys_Init (void) {}
void Sys_Mkdir (char *path) { (void)path; }
void Sys_ConsoleOutput (char *string) { (void)string; }
void Sys_CrashReport (const char *why, void *exception_pointers) { (void)why; (void)exception_pointers; }
cvar_t *win_allowalttab = &s_zero_cvar;
void WIN_EnableAltTab (void) {}

void Con_Print (char *text) { (void)text; }
void Con_Init (void) {}
void SCR_EndLoadingPlaque (void) {}

unsigned char kplog_max[LA_NUM];
int perf_on = 0;
cvar_t *fs_gamedirvar = &s_zero_cvar;
int c_traces = 0, c_brush_traces = 0, c_pointcontents = 0;

void KPLog_Init (void) {}
void KPLog_InitCvars (void) {}
void KPLog_Frame (void) {}
void KPLog_Print (int area, int level, int flags, const char *text) { (void)area;(void)level;(void)flags;(void)text; }
void KPLog_Event (int area, int level, const char *event, const char *fmt, ...) { (void)area;(void)level;(void)event;(void)fmt; }
void KPLog_Module (const char *what, void *module) { (void)what;(void)module; }
void KPLog_Shutdown (void) {}
double KPLog_Time (void) { return 0.0; }
const char *KPLog_Q (const char *s) { return s ? s : ""; }
int KPLog_FrameCount (void) { return 0; }
unsigned KPLog_Count (int level) { (void)level; return 0; }

void Perf_Init (void) {}
void Perf_FrameStart (void) {}
void Perf_FrameParts (double sv, double cl) { (void)sv; (void)cl; }
void CL_LagFrameBegin (int msec) { (void)msec; }
void CL_LagMarkSv (void) {}
void CL_LagFrameEnd (void) {}
void CL_LagDump (const char *why) { (void)why; }
int CL_LogFields (char *buf, int size) { (void)buf; (void)size; return 0; }

void TS_Reset (void *ts) { (void)ts; }
int TS_Scale (void *ts, int msec, float scale) { (void)ts; (void)scale; return msec; }

cvar_t *Cvar_Get (char *var_name, char *value, int flags)
{
	(void)value; (void)flags;
	if (!strcmp(var_name, "qport"))
		return &s_qport_cvar;
	if (!strcmp(var_name, "maxclients"))
		return &s_maxclients;
	if (!strcmp(var_name, "kp_extlimits_game"))
		return &s_ext_game;
	return &s_zero_cvar;
}
cvar_t *Cvar_Set (char *var_name, char *value) { (void)var_name; (void)value; return &s_dummy_cvar; }
cvar_t *Cvar_FindVar (char *var_name) { (void)var_name; return NULL; }
char *Cvar_VariableString (char *var_name) { (void)var_name; return ""; }
float Cvar_VariableValue (char *var_name) { (void)var_name; return 0.0f; }
void Cvar_Init (void) {}
int KPX_HealPollutedMainKpxConfig (const char *gamedir) { (void)gamedir; return 0; }

void Cbuf_Init (void) {}
void Cbuf_Abort (void) {}
qboolean cmd_from_server_stufftext = false;
void Cbuf_AddText (char *text) { (void)text; }
void Cbuf_Execute (void) {}
void Cbuf_AddEarlyCommands (qboolean clear) { (void)clear; }
qboolean Cbuf_AddLateCommands (void) { return false; }

void Cmd_Init (void) {}
void Cmd_AddCommand (char *cmd_name, xcommand_t function) { (void)cmd_name; (void)function; }
void Cmd_RemoveCommand (char *cmd_name) { (void)cmd_name; }
int Cmd_Argc (void) { return 0; }
char *Cmd_Argv (int arg) { (void)arg; return ""; }

void Key_Init (void) {}
void FS_InitFilesystem (void) {}
void FS_Shutdown (void) {}
void FS_AddPackDirs (void) {}
char *FS_Gamedir (void) { return "main"; }
const char *FS_Basedir (void) { return "."; }
const char *FS_WriteBasedir (void) { return "."; }
const char *FS_ReadGamedir (void) { return "main"; }
FILE *FS_fopen (const char *path, const char *mode) { return fopen (path, mode); }
void FS_CreatePath (char *path) { (void)path; }

void SV_Init (void) {}
void SV_Shutdown (char *finalmsg, qboolean reconnect) { (void)finalmsg; (void)reconnect; }
void SV_Frame (int msec) { (void)msec; }
float SV_DemoTimeScale (void) { return 1.0f; }
qboolean SV_DemoRewinding (void) { return false; }

void CL_Init (void) {}
void CL_Shutdown (void) {}
void CL_Frame (int msec) { (void)msec; }
void CL_Drop (void) {}

void NET_Init (void) {}
void NET_Shutdown (void) {}
void NET_SendPacket (netsrc_t sock, int length, void *data, netadr_t to)
{
	(void)to;
	if (g_num_pkts < MAX_CAP_PKTS && length <= MAX_CAP_LEN)
	{
		g_pkts[g_num_pkts].sock = sock;
		g_pkts[g_num_pkts].len = length;
		memcpy(g_pkts[g_num_pkts].data, data, (size_t)length);
		g_num_pkts++;
	}
}
char *NET_AdrToString (netadr_t a) { (void)a; return "127.0.0.1:31510"; }
void SV_SendTrace (void) {}
int CM_NumInlineModels (void) { return 0; }

/* Minimal Zone stubs? Wait: common.c defines Z_Malloc / Z_Free / Com_Error! Let's check if Com_Error longjmps abortframe. */

/* Mock game_import_t helpers for testing live monkey-mod gamex86.dll */
static char s_fake_cs[128][64];
static void gmock_bprintf (int pl, char *fmt, ...) { (void)pl; (void)fmt; }
static void gmock_dprintf (char *fmt, ...) { (void)fmt; }
static void gmock_cprintf (edict_t *e, int pl, char *fmt, ...) { (void)e; (void)pl; (void)fmt; }
static void gmock_centerprintf (edict_t *e, char *fmt, ...) { (void)e; (void)fmt; }
static void gmock_sound (edict_t *e, int ch, int si, float v, float a, float to) { (void)e;(void)ch;(void)si;(void)v;(void)a;(void)to; }
static void gmock_psound (vec3_t o, edict_t *e, int ch, int si, float v, float a, float to) { (void)o;(void)e;(void)ch;(void)si;(void)v;(void)a;(void)to; }
static void gmock_configstring (int num, char *str)
{
	if (num >= 0 && num < 128 && str)
		strncpy(s_fake_cs[num], str, 63);
}
static void gmock_error (char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "GMOCK_ERROR: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
	g_fails++;
}
static int  gmock_idx (char *name) { (void)name; return 1; }
static int  gmock_skinidx (int mi, char *name) { (void)mi; (void)name; return 1; }
static void gmock_setmodel (edict_t *e, char *name) { (void)e; (void)name; }
static trace_t gmock_trace (vec3_t s, vec3_t mins, vec3_t maxs, vec3_t e, edict_t *pass, int mask)
{
	trace_t tr;
	(void)s; (void)mins; (void)maxs; (void)pass; (void)mask;
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	VectorCopy(e, tr.endpos);
	return tr;
}
static int gmock_pc (vec3_t p) { (void)p; return 0; }
static qboolean gmock_pvs (vec3_t a, vec3_t b) { (void)a; (void)b; return true; }
static void gmock_portal (int p, qboolean o) { (void)p; (void)o; }
static qboolean gmock_areas (int a, int b) { (void)a; (void)b; return true; }
static void gmock_ent (edict_t *e) { (void)e; }
static int gmock_box (vec3_t mins, vec3_t maxs, edict_t **list, int maxcount, int areatype)
{
	(void)mins;(void)maxs;(void)list;(void)maxcount;(void)areatype; return 0;
}
static void gmock_pmove (pmove_t *pm) { Pmove(pm); }
static void gmock_mcast (vec3_t o, multicast_t to) { (void)o; (void)to; }
static void gmock_ucast (edict_t *e, qboolean r) { (void)e; (void)r; }
static void gmock_wi (int c) { (void)c; }
static void gmock_wf (float f) { (void)f; }
static void gmock_ws (char *s) { (void)s; }
static void gmock_wv (vec3_t v) { (void)v; }

#define MAX_MOCK_ALLOCS 128
static void *g_mock_allocs[MAX_MOCK_ALLOCS];
static int g_num_mock_allocs = 0;
static void *gmock_tagmalloc (int size, int tag)
{
	void *p = calloc(1, (size_t)size);
	(void)tag;
	if (p && g_num_mock_allocs < MAX_MOCK_ALLOCS)
		g_mock_allocs[g_num_mock_allocs++] = p;
	return p;
}
static void gmock_tagfree (void *block) { (void)block; }
static void gmock_freetags (int tag) { (void)tag; }
static void gmock_void (void) {}
static void gmock_getob (char *f, model_part_t *mp) { (void)f; (void)mp; }

#define MAX_MOCK_CVARS 256
static cvar_t g_mock_cvars[MAX_MOCK_CVARS];
static char g_mock_cvar_strs[MAX_MOCK_CVARS][128];
static int g_num_mock_cvars = 0;
static cvar_t *gmock_cvar (char *name, char *val, int flags)
{
	int i;
	(void)flags;
	for (i = 0; i < g_num_mock_cvars; i++)
		if (!strcmp(g_mock_cvars[i].name, name))
			return &g_mock_cvars[i];
	if (g_num_mock_cvars < MAX_MOCK_CVARS)
	{
		cvar_t *cv = &g_mock_cvars[g_num_mock_cvars];
		strncpy(g_mock_cvar_strs[g_num_mock_cvars], val ? val : "", 127);
		g_mock_cvar_strs[g_num_mock_cvars][127] = 0;
		cv->name = _strdup(name);
		cv->string = g_mock_cvar_strs[g_num_mock_cvars];
		cv->value = (float)atof(cv->string);
		g_num_mock_cvars++;
		return cv;
	}
	return &g_mock_cvars[MAX_MOCK_CVARS - 1];
}
static cvar_t *gmock_cvar_set (char *name, char *val)
{
	cvar_t *cv = gmock_cvar(name, val, 0);
	strncpy(cv->string, val ? val : "", 127);
	cv->string[127] = 0;
	cv->value = (float)atof(cv->string);
	return cv;
}
static int gmock_argc (void) { return 0; }
static char *gmock_argv (int n) { (void)n; return ""; }
static char *gmock_args (void) { return ""; }
static void gmock_dgraph (float v, int c) { (void)v; (void)c; }

static void init_mock_import (game_import_t *imp)
{
	memset(imp, 0, sizeof(*imp));
	imp->bprintf = gmock_bprintf;
	imp->dprintf = gmock_dprintf;
	imp->cprintf = gmock_cprintf;
	imp->centerprintf = gmock_centerprintf;
	imp->sound = gmock_sound;
	imp->positioned_sound = gmock_psound;
	imp->configstring = gmock_configstring;
	imp->error = gmock_error;
	imp->modelindex = gmock_idx;
	imp->soundindex = gmock_idx;
	imp->imageindex = gmock_idx;
	imp->skinindex = gmock_skinidx;
	imp->setmodel = gmock_setmodel;
	imp->trace = gmock_trace;
	imp->pointcontents = gmock_pc;
	imp->inPVS = gmock_pvs;
	imp->inPHS = gmock_pvs;
	imp->SetAreaPortalState = gmock_portal;
	imp->AreasConnected = gmock_areas;
	imp->linkentity = gmock_ent;
	imp->unlinkentity = gmock_ent;
	imp->BoxEdicts = gmock_box;
	imp->Pmove = gmock_pmove;
	imp->multicast = gmock_mcast;
	imp->unicast = gmock_ucast;
	imp->WriteChar = gmock_wi;
	imp->WriteByte = gmock_wi;
	imp->WriteShort = gmock_wi;
	imp->WriteLong = gmock_wi;
	imp->WriteFloat = gmock_wf;
	imp->WriteString = gmock_ws;
	imp->WritePosition = gmock_wv;
	imp->WriteDir = gmock_wv;
	imp->WriteAngle = gmock_wf;
	imp->TagMalloc = gmock_tagmalloc;
	imp->TagFree = gmock_tagfree;
	imp->FreeTags = gmock_freetags;
	imp->ClearObjectBoundsCached = gmock_void;
	imp->StopRender = gmock_void;
	imp->cvar = gmock_cvar;
	imp->cvar_set = gmock_cvar_set;
	imp->cvar_forceset = gmock_cvar_set;
	imp->argc = gmock_argc;
	imp->argv = gmock_argv;
	imp->args = gmock_args;
	imp->AddCommandString = gmock_ws;
	imp->DebugGraph = gmock_dgraph;
	imp->GetObjectBounds = gmock_getob;
	imp->SaveCurrentGame = gmock_void;
}

static void free_mock_allocs (void)
{
	int i;
	for (i = 0; i < g_num_mock_allocs; i++)
		free(g_mock_allocs[i]);
	g_num_mock_allocs = 0;
}

/* Flat floor trace at Z = 976 (so player mins Z=-24 rests cleanly at origin Z=1000) */
static csurface_t s_flat_surf = { "concrete", SURF_CONCRETE, 0 };
static trace_t pm_flat_trace (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end)
{
	trace_t tr;
	float z0 = start[2] + mins[2];
	float z1 = end[2] + mins[2];
	(void)maxs;
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1.0f;
	tr.surface = &s_flat_surf;
	VectorCopy(end, tr.endpos);
	if (z1 < 976.0f && z0 >= 975.9f)
	{
		float denom = z0 - z1;
		tr.fraction = (denom > 0.0001f) ? (z0 - 976.0f) / denom : 0.0f;
		if (tr.fraction < 0.0f) tr.fraction = 0.0f;
		if (tr.fraction > 1.0f) tr.fraction = 1.0f;
		tr.endpos[0] = start[0] + tr.fraction * (end[0] - start[0]);
		tr.endpos[1] = start[1] + tr.fraction * (end[1] - start[1]);
		tr.endpos[2] = start[2] + tr.fraction * (end[2] - start[2]);
		tr.plane.normal[2] = 1.0f;
		tr.plane.dist = 976.0f;
		tr.contents = CONTENTS_SOLID;
		tr.ent = (struct edict_s *)1;
	}
	return tr;
}
static int pm_flat_pc (vec3_t p) { (void)p; return 0; }

static void test_netchan_kpx (void)
{
	netchan_t tx, rx;
	netadr_t adr;
	byte payload[49152];
	sizebuf_t msg;
	byte msgbuf[2048];
	int i, delivered = 0;
	unsigned w1;

	memset(&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.port = 12345;

	/* Stock Protocol 32: unfragmented */
	Netchan_Setup(NS_SERVER, &tx, adr, 1234);
	Netchan_Setup(NS_CLIENT, &rx, adr, 1234);
	for (i = 0; i < 600; i++)
		payload[i] = (byte)((i * 37) & 0xFF);
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 600, payload);
	CHECK(g_num_pkts == 1, "stock Packet 600B sends in 1 datagram");
	w1 = (unsigned)(g_pkts[0].data[0] | (g_pkts[0].data[1] << 8) | (g_pkts[0].data[2] << 16) | (g_pkts[0].data[3] << 24));
	CHECK((w1 & NETCHAN_FRAG_BIT) == 0, "stock Packet must NOT set NETCHAN_FRAG_BIT");

	SZ_Init(&msg, msgbuf, sizeof(msgbuf));
	memcpy(msg.data, g_pkts[0].data, (size_t)g_pkts[0].len);
	msg.cursize = g_pkts[0].len;
	CHECK(Netchan_Process(&rx, &msg) == true, "stock Netchan_Process succeeds");
	CHECK(msg.cursize - msg.readcount == 600, "stock Netchan_Process payload length == 600");
	CHECK(memcmp(msg.data + msg.readcount, payload, 600) == 0, "stock Netchan_Process payload matches");

	/* KPX Layer B: 48 KB fragmented packet */
	Netchan_EnableKPX(&tx, KPX_MAX_MSGLEN);
	Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN);
	CHECK(tx.message.maxsize == KPX_MAX_MSGLEN - 16, "Netchan_EnableKPX widens message maxsize");
	CHECK(tx.kpx_frag_enabled && rx.kpx_frag_enabled, "Netchan_EnableKPX enables fragmentation");

	for (i = 0; i < (int)sizeof(payload); i++)
		payload[i] = (byte)((i * 131 + 7) & 0xFF);
	g_num_pkts = 0;
	Netchan_Transmit(&tx, (int)sizeof(payload), payload);
	CHECK(g_num_pkts > 30, "48 KB KPX transmit splits into >30 fragments");

	for (i = 0; i < g_num_pkts; i++)
	{
		w1 = (unsigned)(g_pkts[i].data[0] | (g_pkts[i].data[1] << 8) | (g_pkts[i].data[2] << 16) | (g_pkts[i].data[3] << 24));
		CHECK((w1 & NETCHAN_FRAG_BIT) != 0, "KPX fragment carries NETCHAN_FRAG_BIT");
		CHECK(g_pkts[i].len <= KPX_FRAG_MTU + 16, "KPX fragment within MTU");

		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		if (Netchan_Process(&rx, &msg))
		{
			delivered++;
			CHECK(i == g_num_pkts - 1, "only final fragment completes reassembly");
			CHECK(msg.cursize - msg.readcount == (int)sizeof(payload), "reassembled size == 48 KB");
			CHECK(memcmp(msg.data + msg.readcount, payload, sizeof(payload)) == 0, "48 KB reassembled payload matches byte-for-byte");
		}
		/* Re-inject fragment 3 as a duplicate and ensure it is safely ignored */
		if (i == 3)
		{
			SZ_Init(&msg, msgbuf, sizeof(msgbuf));
			memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
			msg.cursize = g_pkts[i].len;
			CHECK(Netchan_Process(&rx, &msg) == false, "duplicate fragment ignored");
		}
	}
	CHECK(delivered == 1, "48 KB packet delivered once");

	/* Drop fragment 2 of sequence N, then send sequence N+1 cleanly */
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 8192, payload);
	CHECK(g_num_pkts >= 6, "8 KB transmit splits into fragments");
	for (i = 0; i < g_num_pkts; i++)
	{
		if (i == 2) continue; /* simulate drop */
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		CHECK(Netchan_Process(&rx, &msg) == false, "broken fragment stream does not complete");
	}
	g_num_pkts = 0;
	Netchan_Transmit(&tx, 4096, payload + 1024);
	delivered = 0;
	for (i = 0; i < g_num_pkts; i++)
	{
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[i].data, (size_t)g_pkts[i].len);
		msg.cursize = g_pkts[i].len;
		if (Netchan_Process(&rx, &msg))
		{
			delivered++;
			CHECK(msg.cursize - msg.readcount == 4096, "recovery sequence delivers 4096 bytes");
			CHECK(memcmp(msg.data + msg.readcount, payload + 1024, 4096) == 0, "recovery payload exact");
		}
	}
	CHECK(delivered == 1, "post-drop next sequence recovers cleanly");

	/* Regression (#9): pre-serverdata KPX frag RX + mid-parse resize of net_message.data */
	Netchan_FreeKPX(&tx);
	Netchan_FreeKPX(&rx);
	Netchan_Setup(NS_SERVER, &tx, adr, 1234);
	Netchan_Setup(NS_CLIENT, &rx, adr, 1234);
	Netchan_EnableKPX(&tx, KPX_MAX_MSGLEN);
	Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN);
	{
		byte serverdata_batch[24281];
		int k;
		for (k = 0; k < (int)sizeof(serverdata_batch); k++)
			serverdata_batch[k] = (byte)((k * 53 + 19) & 0xFF);
		SZ_Write(&tx.message, serverdata_batch, (int)sizeof(serverdata_batch));
		g_num_pkts = 0;
		Netchan_Transmit(&tx, 0, NULL);
		CHECK(g_num_pkts == 19, "24281-byte KPX serverdata batch splits into 19 fragments");
		delivered = 0;
		for (i = 0; i < g_num_pkts; i++)
		{
			SZ_Init(&net_message, net_message_buffer, sizeof(net_message_buffer));
			memcpy(net_message.data, g_pkts[i].data, (size_t)g_pkts[i].len);
			net_message.cursize = g_pkts[i].len;
			if (Netchan_Process(&rx, &net_message))
			{
				delivered++;
				CHECK(net_message.data == rx.kpx_frag_recv_buf, "reassembled serverdata points at kpx_frag_recv_buf");
				CHECK(net_message.cursize == (int)sizeof(serverdata_batch), "reassembled serverdata size == 24281");
				/* Simulate CL_ParseServerData reading header then resizing Netchan_EnableKPX mid-packet */
				net_message.readcount = 16;
				Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN * 2);
				CHECK(net_message.data == rx.kpx_frag_recv_buf, "mid-parse Netchan_EnableKPX grow repoints net_message.data");
				CHECK(net_message.maxsize == KPX_MAX_MSGLEN * 2, "mid-parse grow updates net_message.maxsize");
				CHECK(memcmp(net_message.data + net_message.readcount, serverdata_batch + 16, sizeof(serverdata_batch) - 16) == 0,
					"remaining payload intact after mid-parse Netchan_EnableKPX grow");
				/* Shrink attempt below active packet size must preserve full in-flight payload */
				Netchan_EnableKPX(&rx, 16384);
				CHECK(net_message.data == rx.kpx_frag_recv_buf, "mid-parse Netchan_EnableKPX shrink preserves active buffer");
				CHECK(net_message.cursize == (int)sizeof(serverdata_batch), "mid-parse shrink keeps cursize intact");
				CHECK(memcmp(net_message.data + net_message.readcount, serverdata_batch + 16, sizeof(serverdata_batch) - 16) == 0,
					"remaining payload intact after mid-parse Netchan_EnableKPX shrink");
			}
		}
		CHECK(delivered == 1, "fragmented pre-serverdata batch delivered cleanly");
	}

	/* Regression (#9): Full KPX client (KPX enabled at client_connect) downgrades cleanly to Protocol 32 server */
	Netchan_FreeKPX(&tx);
	Netchan_FreeKPX(&rx);
	Netchan_Setup(NS_SERVER, &tx, adr, 1234);
	Netchan_Setup(NS_CLIENT, &rx, adr, 1234);
	Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN);
	{
		byte p32_payload[512];
		int k;
		/* Client sends small "new" command before serverdata: must NOT set NETCHAN_FRAG_BIT */
		MSG_WriteChar(&rx.message, 4);
		MSG_WriteString(&rx.message, "new");
		g_num_pkts = 0;
		Netchan_Transmit(&rx, 0, NULL);
		CHECK(g_num_pkts == 1, "pre-serverdata client 'new' sends in 1 unfragmented datagram");
		w1 = (unsigned)(g_pkts[0].data[0] | (g_pkts[0].data[1] << 8) | (g_pkts[0].data[2] << 16) | (g_pkts[0].data[3] << 24));
		CHECK((w1 & NETCHAN_FRAG_BIT) == 0, "pre-serverdata client 'new' does not set NETCHAN_FRAG_BIT");
		SZ_Init(&msg, msgbuf, sizeof(msgbuf));
		memcpy(msg.data, g_pkts[0].data, (size_t)g_pkts[0].len);
		msg.cursize = g_pkts[0].len;
		CHECK(Netchan_Process(&tx, &msg) == true, "Protocol 32 server accepts pre-serverdata client 'new'");

		/* Protocol 32 server replies unfragmented; client calls Netchan_FreeKPX mid-parse and continues */
		for (k = 0; k < (int)sizeof(p32_payload); k++)
			p32_payload[k] = (byte)((k * 29 + 3) & 0xFF);
		g_num_pkts = 0;
		Netchan_Transmit(&tx, (int)sizeof(p32_payload), p32_payload);
		SZ_Init(&net_message, net_message_buffer, sizeof(net_message_buffer));
		memcpy(net_message.data, g_pkts[0].data, (size_t)g_pkts[0].len);
		net_message.cursize = g_pkts[0].len;
		CHECK(Netchan_Process(&rx, &net_message) == true, "KPX-armed client accepts Protocol 32 serverdata packet");
		Netchan_FreeKPX(&rx);
		CHECK(!rx.kpx_frag_enabled && rx.message.data == rx.message_buf, "Netchan_FreeKPX restores stock Protocol 32 netchan");
		CHECK(memcmp(net_message.data + net_message.readcount, p32_payload, sizeof(p32_payload)) == 0,
			"Protocol 32 serverdata payload intact after Netchan_FreeKPX");
	}

	Netchan_FreeKPX(&tx);
	Netchan_FreeKPX(&rx);
}

static void build_frag_pkt (sizebuf_t *msg, byte *buf, int bufcap, unsigned seq, unsigned ack,
							unsigned frag_off, unsigned short frag_hdr, const byte *payload, int paylen)
{
	SZ_Init(msg, buf, bufcap);
	MSG_WriteLong(msg, (int)((seq & 0x3FFFFFFFu) | NETCHAN_FRAG_BIT));
	MSG_WriteLong(msg, (int)(ack & 0x3FFFFFFFu));
	MSG_WriteLong(msg, (int)frag_off);
	MSG_WriteShort(msg, (int)frag_hdr);
	if (payload && paylen > 0)
		SZ_Write(msg, (void *)payload, paylen);
}

static void test_netchan_frag_hardening_and_recovery (void)
{
	netchan_t	rx;
	netadr_t	adr;
	sizebuf_t	msg;
	byte		buf[2048];
	byte		chunk[64];
	int			i;

	memset(&adr, 0, sizeof(adr));
	adr.type = NA_IP;
	adr.port = 31510;
	memset(chunk, 0x42, sizeof(chunk));

	Netchan_Setup(NS_CLIENT, &rx, adr, 1234);
	Netchan_EnableKPX(&rx, KPX_MAX_MSGLEN);

	/* 1. Truncated 3-byte fragment header (fewer than 6 bytes after seq+ack) */
	SZ_Init(&msg, buf, sizeof(buf));
	MSG_WriteLong(&msg, (int)(10u | NETCHAN_FRAG_BIT));
	MSG_WriteLong(&msg, 0);
	MSG_WriteByte(&msg, 0x01);
	MSG_WriteByte(&msg, 0x02);
	MSG_WriteByte(&msg, 0x03);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: truncated 3-byte fragment header rejected");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_len == 0 && rx.kpx_frag_recv_count == 0,
		"Step 6.6: truncated header leaves reassembly clean");

	/* 2. Overflow attack: frag_off = 0xFFFF / frag_len = 0x0010 (exceeds 64K max_msglen) */
	build_frag_pkt(&msg, buf, sizeof(buf), 11u, 0u, 0xFFFFu, 0x0010u, chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: frag_off=0xFFFF frag_len=0x0010 rejected");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_len == 0, "Step 6.6: 0xFFFF overflow resets state");

	/* 2b. 32-bit unsigned wraparound attack: frag_off = 0xFFFFFFF8 / frag_len = 0x0010 */
	build_frag_pkt(&msg, buf, sizeof(buf), 12u, 0u, 0xFFFFFFF8u, 0x0010u, chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: 32-bit wraparound frag_off=0xFFFFFFF8 rejected");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_len == 0, "Step 6.6: wraparound resets state");

	/* 3. 65-fragment sequence rejection (> 64 fragment cap) */
	curtime = 2000;
	for (i = 0; i < 64; i++)
	{
		build_frag_pkt(&msg, buf, sizeof(buf), 20u, 0u, (unsigned)(i * 16), (unsigned short)(16u | 0x8000u), chunk, 16);
		CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: fragments 0..63 accumulate without completing");
	}
	CHECK(rx.kpx_frag_recv_count == 64 && rx.kpx_frag_recv_seq == 20u, "Step 6.6: 64 fragments buffered");
	/* 65th fragment must reject and reset */
	build_frag_pkt(&msg, buf, sizeof(buf), 20u, 0u, (unsigned)(64 * 16), 16u, chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: 65th fragment rejected");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_len == 0 && rx.kpx_frag_recv_count == 0,
		"Step 6.6: >64 fragments resets reassembly state");

	/* 4. Stale reassembly timeout (> 5000 ms) resets wedged state cleanly */
	curtime = 10000;
	build_frag_pkt(&msg, buf, sizeof(buf), 30u, 0u, 0u, (unsigned short)(16u | 0x8000u), chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: frag 0 of seq 30 buffered at t=10000");
	CHECK(rx.kpx_frag_recv_seq == 30u && rx.kpx_frag_start_ms == 10000, "Step 6.6: start_ms recorded");

	curtime = 15500; /* 5500 ms later -> stale! */
	build_frag_pkt(&msg, buf, sizeof(buf), 30u, 0u, 16u, 16u, chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: stale seq 30 frag 1 after >5000ms rejected");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_len == 0 && rx.kpx_frag_recv_count == 0,
		"Step 6.6: stale partial reassembly cleared after >5000ms");

	/* Recovery: fresh 2-fragment sequence 31 completes cleanly */
	build_frag_pkt(&msg, buf, sizeof(buf), 31u, 0u, 0u, (unsigned short)(16u | 0x8000u), chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == false, "Step 6.6: recovery seq 31 frag 0 buffered");
	build_frag_pkt(&msg, buf, sizeof(buf), 31u, 0u, 16u, 16u, chunk, 16);
	CHECK(Netchan_Process(&rx, &msg) == true && msg.cursize == 32, "Step 6.6: recovery seq 31 completes cleanly");
	CHECK(rx.kpx_frag_recv_seq == 0 && rx.kpx_frag_recv_count == 0, "Step 6.6: completed seq resets counters");

	Netchan_FreeKPX(&rx);

	/* 5. Step 6.3: MSG_ReadDir(255) & MSG_ReadDir(162) clamp to vec3_origin with 0 ERR_DROP */
	{
		vec3_t	dir;

		SZ_Init(&msg, buf, sizeof(buf));
		MSG_WriteByte(&msg, 255);
		MSG_WriteByte(&msg, 162);
		MSG_WriteByte(&msg, 0);
		MSG_BeginReading(&msg);

		dir[0] = dir[1] = dir[2] = 99.0f;
		MSG_ReadDir(&msg, dir);
		CHECK(dir[0] == 0.0f && dir[1] == 0.0f && dir[2] == 0.0f, "Step 6.3: MSG_ReadDir(255) clamps to vec3_origin without ERR_DROP");

		dir[0] = dir[1] = dir[2] = 99.0f;
		MSG_ReadDir(&msg, dir);
		CHECK(dir[0] == 0.0f && dir[1] == 0.0f && dir[2] == 0.0f, "Step 6.3: MSG_ReadDir(162) clamps to vec3_origin without ERR_DROP");

		MSG_ReadDir(&msg, dir);
		CHECK(dir[0] != 0.0f || dir[1] != 0.0f || dir[2] != 0.0f, "Step 6.3: valid MSG_ReadDir(0) still decodes normal");
	}

	/* 6. Step 6.3: MSG_ReadStartSound consumes all fixed fields (preserving alignment) on bad ent & bad sound */
	{
		msg_sound_t	snd;
		int			bad_field = 0;
		vec3_t		pos = { 10.0f, 20.0f, 30.0f };

		MSG_SetWriteProtocol(PROTOCOL_VERSION);
		MSG_SetReadProtocol(PROTOCOL_VERSION);

		/* Bad entity (ent=3000 >= 2048) WITH SND_POS set, followed by sentinel 0xA5 */
		SZ_Init(&msg, buf, sizeof(buf));
		MSG_WriteByte(&msg, SND_ENT | SND_POS | SND_VOLUME);
		MSG_WriteByte(&msg, 5);
		MSG_WriteByte(&msg, 200);
		MSG_WriteShort(&msg, (3000 << 3) | 1);
		MSG_WritePos(&msg, pos);
		MSG_WriteByte(&msg, 0xA5);

		MSG_BeginReading(&msg);
		CHECK(MSG_ReadStartSound(&msg, 2048, 384, &snd, &bad_field) == false && bad_field == 1,
			"Step 6.3: out-of-range sound ent rejected without ERR_DROP");
		CHECK(MSG_ReadByte(&msg) == 0xA5, "Step 6.3: bad sound ent still consumed SND_POS and preserved stream alignment");

		/* Bad sound index (sound_num=500 >= 384) WITH SND_INDEX16 | SND_POS, followed by sentinel 0x5A */
		SZ_Init(&msg, buf, sizeof(buf));
		MSG_WriteByte(&msg, SND_INDEX16 | SND_POS);
		MSG_WriteShort(&msg, 500);
		MSG_WritePos(&msg, pos);
		MSG_WriteByte(&msg, 0x5A);

		MSG_BeginReading(&msg);
		CHECK(MSG_ReadStartSound(&msg, 2048, 384, &snd, &bad_field) == false && bad_field == 2,
			"Step 6.3: out-of-range sound_num rejected without ERR_DROP");
		CHECK(MSG_ReadByte(&msg) == 0x5A, "Step 6.3: bad sound_num preserved stream alignment");
	}

	/* 7. Step 6.3: svc_cpacket valid framing + corrupt deflate payload recovers cleanly without ERR_DROP */
	{
		static const byte	corrupt_deflate[8] = { 0xFF, 0xFF, 0x06, 0xDE, 0xAD, 0xBE, 0xEF, 0x00 };
		const byte			*payload = NULL;
		int					len = 0, inf_res;
		byte				outbuf[256];

		SZ_Init(&msg, buf, sizeof(buf));
		MSG_WriteShort(&msg, (int)sizeof(corrupt_deflate));
		SZ_Write(&msg, (void *)corrupt_deflate, (int)sizeof(corrupt_deflate));
		MSG_WriteByte(&msg, 0x77); /* sentinel following cpacket */

		MSG_BeginReading(&msg);
		CHECK(MSG_ReadCompressedPacketFrame(&msg, false, &payload, &len) == true && len == 8 && payload != NULL,
			"Step 6.3: valid svc_cpacket framing accepted and readcount advanced");
		inf_res = Inf_Buffer(payload, len, outbuf, (int)sizeof(outbuf));
		CHECK(inf_res < 0, "Step 6.3: corrupted deflate bytes fail Inf_Buffer cleanly (<0)");
		CHECK(MSG_ReadByte(&msg) == 0x77, "Step 6.3: stream stays aligned after discarded corrupted svc_cpacket");

		/* Malformed framing (len exceeds packet size) must still fail framing check */
		SZ_Init(&msg, buf, sizeof(buf));
		MSG_WriteShort(&msg, 500);
		MSG_WriteLong(&msg, 0);
		MSG_BeginReading(&msg);
		CHECK(MSG_ReadCompressedPacketFrame(&msg, false, &payload, &len) == false,
			"Step 6.3: malformed svc_cpacket length beyond cursize fails framing");
	}
}

static void test_wire_protocol_and_kpxs (void)
{
	byte buf[4096];
	sizebuf_t sb;
	kpx_caps_t c_in, c_out;
	vec3_t pos_in = { -24000.125f, 24000.375f, -4000.5f };
	vec3_t pos_out;
	vec3_t stock_in = { 1024.25f, -512.5f, 64.125f }, stock_out;
	entity_state_t from, to;
	unsigned bits;
	int num;

	/* 1. KPX_WriteCaps / ReadCaps */
	KPX_CapsInitExtended(&c_in);
	SZ_Init(&sb, buf, sizeof(buf));
	MSG_SetWriteProtocol(PROTOCOL_KPX);
	MSG_SetReadProtocol(PROTOCOL_KPX);
	KPX_WriteCaps(&sb, &c_in);
	MSG_BeginReading(&sb);
	KPX_ReadCaps(&sb, &c_out);
	CHECK(c_out.version == KPX_CAPS_VERSION, "KPX_ReadCaps version matches");
	CHECK(c_out.coord_bits == 32, "KPX_ReadCaps coord_bits == 32");
	CHECK(c_out.max_edicts == KPX_DEFAULT_MAX_EDICTS, "KPX_ReadCaps max_edicts matches");
	CHECK(c_out.max_models == KPX_DEFAULT_MAX_MODELS, "KPX_ReadCaps max_models matches");
	CHECK(c_out.max_sounds == KPX_DEFAULT_MAX_SOUNDS, "KPX_ReadCaps max_sounds matches");
	CHECK(c_out.cs_general == c_in.cs_general && c_out.max_configstrings == c_in.max_configstrings, "KPX_ReadCaps offsets match");

	/* 2. 32-bit 29.3 coords under PROTOCOL_KPX */
	SZ_Init(&sb, buf, sizeof(buf));
	MSG_WritePos(&sb, pos_in);
	CHECK(sb.cursize == 12, "PROTOCOL_KPX WritePos emits 12 bytes (3x int32)");
	MSG_BeginReading(&sb);
	MSG_ReadPos(&sb, pos_out);
	CHECK(fabsf(pos_out[0] - pos_in[0]) < 0.001f && fabsf(pos_out[1] - pos_in[1]) < 0.001f && fabsf(pos_out[2] - pos_in[2]) < 0.001f,
		"PROTOCOL_KPX 29.3 ReadPos exact at +/-24000");

	/* 3. Stock Protocol 32 13.3 coords */
	MSG_SetWriteProtocol(PROTOCOL_VERSION);
	MSG_SetReadProtocol(PROTOCOL_VERSION);
	SZ_Init(&sb, buf, sizeof(buf));
	MSG_WritePos(&sb, stock_in);
	CHECK(sb.cursize == 6, "Stock Protocol 32 WritePos emits 6 bytes (3x int16)");
	MSG_BeginReading(&sb);
	MSG_ReadPos(&sb, stock_out);
	CHECK(fabsf(stock_out[0] - stock_in[0]) < 0.001f && fabsf(stock_out[1] - stock_in[1]) < 0.001f && fabsf(stock_out[2] - stock_in[2]) < 0.001f,
		"Stock 13.3 ReadPos exact");

	/* 4. PROTOCOL_KPX MSG_WriteDeltaEntity: edict #12000, modelindex 2000, sound 1500, +/-24000 origin */
	MSG_SetWriteProtocol(PROTOCOL_KPX);
	MSG_SetReadProtocol(PROTOCOL_KPX);
	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	to.number = 12000;
	to.modelindex = 2000;
	to.sound = 1500;
	VectorCopy(pos_in, to.origin);
	SZ_Init(&sb, buf, sizeof(buf));
	MSG_WriteDeltaEntity(&from, &to, &sb, true, false, 0, 114);
	MSG_BeginReading(&sb);
	bits = (unsigned)MSG_ReadByte(&sb);
	if (bits & U_MOREBITS1) bits |= ((unsigned)MSG_ReadByte(&sb)) << 8;
	if (bits & U_MOREBITS2) bits |= ((unsigned)MSG_ReadByte(&sb)) << 16;
	if (bits & U_MOREBITS3) bits |= ((unsigned)MSG_ReadByte(&sb)) << 24;
	CHECK((bits & U_NUMBER16) != 0, "DeltaEntity #12000 sets U_NUMBER16");
	num = (unsigned short)MSG_ReadShort(&sb);
	CHECK(num == 12000, "DeltaEntity #12000 number matches");
	CHECK((bits & U_MODEL) != 0 && (unsigned short)MSG_ReadShort(&sb) == 2000, "DeltaEntity KPX modelindex == 2000 (16-bit)");
	CHECK((bits & (U_ORIGIN1|U_ORIGIN2|U_ORIGIN3)) == (U_ORIGIN1|U_ORIGIN2|U_ORIGIN3), "DeltaEntity origin bits set");
	CHECK(fabsf(MSG_ReadCoord(&sb) - pos_in[0]) < 0.001f, "DeltaEntity origin X == -24000.125");
	CHECK(fabsf(MSG_ReadCoord(&sb) - pos_in[1]) < 0.001f, "DeltaEntity origin Y == +24000.375");
	CHECK(fabsf(MSG_ReadCoord(&sb) - pos_in[2]) < 0.001f, "DeltaEntity origin Z == -4000.5");
	CHECK((bits & U_SOUND16) != 0 && (unsigned short)MSG_ReadShort(&sb) == 1500, "DeltaEntity KPX sound == 1500");
	CHECK(sb.readcount == sb.cursize, "DeltaEntity consumed exact byte count");

	/* 4b. U_MODELPARTS + U_MODEL3 delta round-trip for custom player modelindex == 255 */
	{
		static const int protos[2] = { PROTOCOL_VERSION, PROTOCOL_KPX };
		int pi;
		for (pi = 0; pi < 2; pi++)
		{
			unsigned b2 = 0, partmask = 0, submask = 0, skinmask = 0;
			int e_num, e_mod, e_inv, e_skin, e_m3;
			MSG_SetWriteProtocol(protos[pi]);
			MSG_SetReadProtocol(protos[pi]);
			memset(&from, 0, sizeof(from));
			memset(&to, 0, sizeof(to));
			to.number = 2;
			to.modelindex = 255;
			to.model_parts[0].invisible_objects = (1 << 0) | (1 << 1);
			to.model_parts[2].skinnum[0] = 2;
			to.model_parts[3].modelindex = 255;

			SZ_Init(&sb, buf, sizeof(buf));
			MSG_WriteDeltaEntity(&from, &to, &sb, false, false, 0, 114);
			MSG_BeginReading(&sb);
			b2 = (unsigned)MSG_ReadByte(&sb);
			if (b2 & U_MOREBITS1) b2 |= ((unsigned)MSG_ReadByte(&sb)) << 8;
			if (b2 & U_MOREBITS2) b2 |= ((unsigned)MSG_ReadByte(&sb)) << 16;
			if (b2 & U_MOREBITS3) b2 |= ((unsigned)MSG_ReadByte(&sb)) << 24;
			CHECK((b2 & U_NUMBER16) == 0, "DeltaEntity #2 player uses 8-bit number");
			e_num = MSG_ReadByte(&sb);
			CHECK(e_num == 2, "DeltaEntity #2 player number == 2");
			CHECK((b2 & U_MODEL) != 0, "DeltaEntity #2 player sets U_MODEL");
			e_mod = (protos[pi] == PROTOCOL_KPX) ? (unsigned short)MSG_ReadShort(&sb) : MSG_ReadByte(&sb);
			CHECK(e_mod == 255, "DeltaEntity #2 player modelindex == 255");
			CHECK((b2 & U_NUMPARTS) == 0, "DeltaEntity #2 player omits U_NUMPARTS");
			CHECK((b2 & U_MODELPARTS) != 0, "DeltaEntity #2 player sets U_MODELPARTS");
			partmask = (unsigned)MSG_ReadByte(&sb);
			CHECK(partmask == ((1u << 0) | (1u << 2)), "U_MODELPARTS partmask marks parts 0 and 2");
			/* part 0 */
			submask = (unsigned)MSG_ReadByte(&sb);
			CHECK((submask & 1u) == 0 && submask == 2u, "U_MODELPARTS part 0 omits modelindex and sets inv bit");
			e_inv = MSG_ReadByte(&sb);
			CHECK(e_inv == 3, "U_MODELPARTS part 0 invisible_objects == 3");
			/* part 2 */
			submask = (unsigned)MSG_ReadByte(&sb);
			CHECK((submask & 1u) == 0 && submask == 4u, "U_MODELPARTS part 2 omits modelindex and sets skin bit");
			skinmask = (unsigned)MSG_ReadByte(&sb);
			CHECK(skinmask == 1u, "U_MODELPARTS part 2 skinmask == 1");
			e_skin = MSG_ReadByte(&sb);
			CHECK(e_skin == 2, "U_MODELPARTS part 2 skinnum[0] == 2");
			/* part 3 weapon */
			CHECK((b2 & U_MODEL3) != 0, "DeltaEntity #2 player sets U_MODEL3");
			e_m3 = (protos[pi] == PROTOCOL_KPX) ? (unsigned short)MSG_ReadShort(&sb) : MSG_ReadByte(&sb);
			CHECK(e_m3 == 255, "U_MODEL3 model_parts[3].modelindex == 255");
			CHECK(sb.readcount == sb.cursize, "U_MODELPARTS player delta consumed exact byte count");
		}
		MSG_SetWriteProtocol(PROTOCOL_KPX);
		MSG_SetReadProtocol(PROTOCOL_KPX);
	}

	/* 5. svc_sound extended (SND_INDEX16 | SND_ENT32 | SND_POS) round-trip */
	SZ_Init(&sb, buf, sizeof(buf));
	{
		int flags = SND_POS | SND_ENT | SND_INDEX16 | SND_ENT32;
		int entchan = ((12000 << 3) | (CHAN_WEAPON & 7));
		vec3_t snd_in = { 20000.5f, -18000.25f, 500.125f }, snd_out;
		MSG_WriteByte(&sb, svc_sound);
		MSG_WriteByte(&sb, flags);
		MSG_WriteShort(&sb, 2500);
		MSG_WriteLong(&sb, entchan);
		MSG_WritePos(&sb, snd_in);

		MSG_BeginReading(&sb);
		CHECK(MSG_ReadByte(&sb) == svc_sound, "svc_sound cmd byte");
		{
			int rf = MSG_ReadByte(&sb);
			int sidx = (rf & SND_INDEX16) ? (unsigned short)MSG_ReadShort(&sb) : MSG_ReadByte(&sb);
			int ec = (rf & SND_ENT32) ? MSG_ReadLong(&sb) : MSG_ReadShort(&sb);
			MSG_ReadPos(&sb, snd_out);
			CHECK(sidx == 2500, "svc_sound SND_INDEX16 == 2500");
			CHECK((ec >> 3) == 12000 && (ec & 7) == CHAN_WEAPON, "svc_sound SND_ENT32 == 12000");
			CHECK(fabsf(snd_out[0] - snd_in[0]) < 0.001f && fabsf(snd_out[1] - snd_in[1]) < 0.001f, "svc_sound pos exact");
		}
	}

	/* 6. KPXS save header layout */
	{
		unsigned int hdr_out[3] = { 0x5358504Bu, 1u, (unsigned int)c_in.max_configstrings };
		unsigned int hdr_in[3] = { 0, 0, 0 };
		SZ_Init(&sb, buf, sizeof(buf));
		SZ_Write(&sb, hdr_out, sizeof(hdr_out));
		memcpy(hdr_in, buf, sizeof(hdr_in));
		CHECK(hdr_in[0] == 0x5358504Bu && hdr_in[1] == 1u && hdr_in[2] == c_in.max_configstrings, "KPXS header round-trip");
	}
}

static void test_pmove_ex (void)
{
	pmove_t pm;
	int origin32[3] = { 24000 * 8, -24000 * 8, 1000 * 8 };
	int vel32[3]    = { 0, 0, 0 };
	int start_x = origin32[0];
	int tick;

	memset(&pm, 0, sizeof(pm));
	pm.trace = pm_flat_trace;
	pm.pointcontents = pm_flat_pc;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = 800;
	pm.cmd.msec = 50;
	pm.cmd.forwardmove = 400;

	for (tick = 0; tick < 10; tick++)
		PmoveEx(&pm, origin32, vel32);

	CHECK(origin32[0] > start_x + 400, "PmoveEx moved +X cleanly beyond 24000 units");
	CHECK(origin32[1] == -24000 * 8, "PmoveEx preserved Y = -24000 without 16-bit wrap");
	CHECK(abs(origin32[2] - 1000 * 8) <= 8, "PmoveEx stayed grounded at Z = 1000");
}

static void verify_dual_abi_dll (const char *dll_path, const char *label, int check_ragdoll_api)
{
	HMODULE hm = LoadLibraryA(dll_path);
	typedef game_export_t *(*get_api_fn)(game_import_t *);
	typedef game_export_ex_t *(*get_api_ex_fn)(game_import_ex_t *);
	typedef struct {
		unsigned int version, bytes;
		int (*Reset)(unsigned int epoch, unsigned int session_flags, unsigned int server_tick);
		int (*BeginTick)(unsigned int server_tick);
		void *Drain, *IdentityAt, *DrainShots, *BindServices;
	} mock_rd_game_api;
	typedef const mock_rd_game_api *(*rd_query_fn)(unsigned int version, unsigned int bytes);
	get_api_fn pGetGameAPI;
	get_api_ex_fn pGetGameAPIEx;
	game_import_t imp;
	game_export_t *ge;
	game_import_ex_t imp_ex;
	game_export_ex_t *ge_ex;
	kpx_caps_t caps;

	CHECK(hm != NULL, label);
	if (!hm) return;

	pGetGameAPI = (get_api_fn)GetProcAddress(hm, "GetGameAPI");
	pGetGameAPIEx = (get_api_ex_fn)GetProcAddress(hm, "GetGameAPIEx");
	CHECK(pGetGameAPI != NULL, "GetGameAPI exported");
	CHECK(pGetGameAPIEx != NULL, "GetGameAPIEx exported");

	if (!check_ragdoll_api)
	{
		FILE *cf;
		CreateDirectoryA("build-opt\\kpxnettest\\mm_mock_game", NULL);
		cf = fopen("build-opt\\kpxnettest\\mm_mock_game\\comp.ini", "wb");
		if (cf)
		{
			fputs("default_map kpdm1\n", cf);
			fclose(cf);
		}
	}

	if (pGetGameAPI)
	{
		g_num_mock_cvars = 0;
		init_mock_import(&imp);
		if (!check_ragdoll_api)
			gmock_cvar_set("game", "build-opt\\kpxnettest\\mm_mock_game");
		ge = pGetGameAPI(&imp);
		CHECK(ge != NULL, "GetGameAPI returned non-NULL");
		if (ge)
		{
			CHECK(ge->apiversion == GAME_API_VERSION, "v3 apiversion == 3");
			CHECK(ge->edict_size >= (int)sizeof(edict_t), "v3 edict_size sane");
			ge->Init();
			CHECK(ge->edicts != NULL && ge->max_edicts == 2048, "v3 Init allocates 2048 edicts");
			ge->Shutdown();
		}
		free_mock_allocs();
	}

	if (pGetGameAPIEx)
	{
		g_num_mock_cvars = 0;
		init_mock_import(&imp);
		if (!check_ragdoll_api)
			gmock_cvar_set("game", "build-opt\\kpxnettest\\mm_mock_game");
		KPX_CapsInitExtended(&caps);
		memset(&imp_ex, 0, sizeof(imp_ex));
		imp_ex.apiversion = GAME_API_VERSION_KPX;
		imp_ex.struct_size = (int)sizeof(imp_ex);
		imp_ex.base = imp;
		imp_ex.limits.max_edicts = (int)caps.max_edicts;
		imp_ex.limits.max_models = (int)caps.max_models;
		imp_ex.limits.max_sounds = (int)caps.max_sounds;
		imp_ex.limits.max_images = (int)caps.max_images;
		imp_ex.limits.max_lightflares = (int)caps.max_lightflares;
		imp_ex.limits.max_juniors = (int)caps.max_juniors;
		imp_ex.limits.max_clients = (int)caps.max_clients;
		imp_ex.limits.max_object_bounds = KPX_DEFAULT_MAX_OBJECT_BOUNDS;
		imp_ex.limits.coord_bits = (int)caps.coord_bits;
		imp_ex.limits.cs_models = caps.cs_models;
		imp_ex.limits.cs_sounds = caps.cs_sounds;
		imp_ex.limits.cs_images = caps.cs_images;
		imp_ex.limits.cs_modelskins = caps.cs_modelskins;
		imp_ex.limits.cs_lights = caps.cs_lights;
		imp_ex.limits.cs_items = caps.cs_items;
		imp_ex.limits.cs_playerskins = caps.cs_playerskins;
		imp_ex.limits.cs_lightflares = caps.cs_lightflares;
		imp_ex.limits.cs_juniors = caps.cs_juniors;
		imp_ex.limits.cs_general = caps.cs_general;
		imp_ex.limits.max_configstrings = caps.max_configstrings;
		imp_ex.PmoveEx = PmoveEx;

		ge_ex = pGetGameAPIEx(&imp_ex);
		CHECK(ge_ex != NULL, "GetGameAPIEx returned non-NULL");
		if (ge_ex)
		{
			CHECK(ge_ex->apiversion == GAME_API_VERSION_KPX, "v4 apiversion == 4");
			CHECK(ge_ex->struct_size >= (int)offsetof(game_export_ex_t, SetLevelMode), "v4 struct_size meets minimum v4 ABI");
			if (check_ragdoll_api)
				CHECK(ge_ex->struct_size == (int)sizeof(game_export_ex_t) && ge_ex->SetLevelMode != NULL, "gamex86_kpx exports SetLevelMode");
			CHECK(ge_ex->kpx_flags == (GMF_KPX_LIMITS | GMF_KPX_COORD32), "v4 kpx_flags matches");
			CHECK(ge_ex->client_pmove_ex_offset > 0, "v4 client_pmove_ex_offset > 0");
			CHECK(ge_ex->base.apiversion == GAME_API_VERSION, "v4 base.apiversion == 3");
			ge_ex->base.Init();
			CHECK(ge_ex->base.edicts != NULL && ge_ex->base.max_edicts == (int)caps.max_edicts, "v4 Init allocates 16384 edicts");
			CHECK(ge_ex->base.GetObjectBoundsPointer && ge_ex->base.GetObjectBoundsPointer() != NULL, "v4 GetObjectBoundsPointer valid");
			if (check_ragdoll_api)
			{
				rd_query_fn pRd = (rd_query_fn)GetProcAddress(hm, "KP_RagdollGameAPI");
				CHECK(pRd != NULL, "KP_RagdollGameAPI exported");
				if (pRd)
				{
					const mock_rd_game_api *rapi = pRd(9u, (unsigned int)sizeof(mock_rd_game_api));
					CHECK(rapi != NULL, "KP_RagdollGameAPI(9) returned non-NULL");
					if (rapi)
						CHECK(rapi->Reset(1u, 1u, 0u) == 1, "KP_RagdollGameAPI Reset succeeds with 16384 edicts");
				}
			}
			ge_ex->base.Shutdown();
		}
		free_mock_allocs();
	}

	FreeLibrary(hm);
}

static void test_monkeymod_dual_abi (void)
{
	const char *cands[] = {
		"c:\\repos\\kpx\\deps\\monkey-mod\\build-kpx\\gamex86.dll",
		"c:\\repos\\kingpin-monkeymod\\build-kpx\\gamex86.dll"
	};
	int i;
	for (i = 0; i < 2; i++)
	{
		if (GetFileAttributesA(cands[i]) != INVALID_FILE_ATTRIBUTES)
		{
			verify_dual_abi_dll(cands[i], "LoadLibraryA(monkey-mod gamex86.dll) succeeded", 0);
			return;
		}
	}
	fprintf(stderr, "kpxnet_test: skipping monkey-mod dual-ABI test (binary not present)\n");
}

static void test_kpx_dual_abi (void)
{
	verify_dual_abi_dll(
		"build-opt\\game-ragdoll\\gamex86_kpx.dll",
		"LoadLibraryA(build-opt\\game-ragdoll\\gamex86_kpx.dll) succeeded",
		1);
}

int main (void)
{
	if (setjmp(abortframe))
	{
		fprintf(stderr, "UNEXPECTED Com_Error\n");
		return 1;
	}

	Netchan_Init();
	test_netchan_kpx();
	test_netchan_frag_hardening_and_recovery();
	test_wire_protocol_and_kpxs();
	test_pmove_ex();
	test_monkeymod_dual_abi();
	test_kpx_dual_abi();

	if (g_fails)
	{
		fprintf(stderr, "kpxnet_test: %d check(s) FAILED\n", g_fails);
		fflush(stderr);
		return 1;
	}
	fprintf(stderr, "kpxnet_test: all checks PASSED\n");
	fflush(stderr);
	return 0;
}
