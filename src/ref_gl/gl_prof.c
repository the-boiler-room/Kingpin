/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
 * gl_prof.c: CPU-time profiler. See gl_prof.h.
 */
#include "gl_local.h"
#include "gl_imgenc.h"
#include "gl_prof.h"
#include "gl_core.h"
#include "gl_rmodel.h"
#include "gl_rmgpu.h"
#include "gl_fx.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <time.h>
#endif

// folders for captures; true when the folder did not exist before
#ifdef _WIN32
#define PROF_MKDIR(dir)	CreateDirectoryA (dir, NULL)
#else
#define PROF_MKDIR(dir)	(mkdir (dir, 0777) == 0)
#endif

#define PROF_REPORT_FRAMES	1000

int				prof_enabled;

static cvar_t	*r_profile;
static double	prof_tick_ms;				// milliseconds per tick of Prof_Now
static int64_t	prof_start[PROF_NUM];
static int64_t	prof_total[PROF_NUM];
static int64_t	prof_frame_start;			// counter at the end of the previous EndFrame
static int64_t	prof_wall;					// sum of EndFrame-to-EndFrame periods
static int		prof_frames;
static refexport_t	prof_re;				// the unwrapped exports
int				prof_count[PROFC_NUM];
static const char *prof_count_names[PROFC_NUM] = { "sprites visited", "sprites drawn", "batch flushes", "world surfs batched", "world draws", "world surfs immediate", "dlights", "surfs dlit", "dlit by 1 light", "dlit by 2", "dlit by 3", "dlit by 4", "dlit by 5-8", "dlit by 9+", "surfs style-rebuilt", "lightmap uploads", "lightmap upload bytes", "surfs via world shader", "  of them brush entity surfs",
	"entities", "particles in array", "  drawn as triangle", "  drawn as quad", "weather particles in array", "  drawn as triangle", "  drawn as quad",
	"sprite models", "beams", "alias model draws", "  of them extra pass (double-drawn)", "brush models", "alpha surfs drawn", "water polys",
	"flowing polys", "reflective surfs", "specular-flag dlit surfs", "flashblend coronas", "polyblend draws", "muzzle quads",
	"world shader lightmap uploads", "images loaded", "models loaded", "refdef x", "refdef y", "refdef width", "refdef height", "refdef fov_y x100",
	"sfx projected pixels", "sfx quads", "particle draws", "weather particle draws", "beam/sprite model/muzzle draws", "fx draws", "map overlay surfs drawn", "world tris", "alpha draws" };

static const char *prof_names[PROF_NUM] =
{
	"pushdlights", "setup+markleaves", "world", "reflections", "entities", "dlights", "alpha surfs",
	"sfx sprites", "particles", "muzzle flashes", "flash", "lightlevel+2D setup", "lightmap build+upload", "world shader flush",
	"particles normal", "particles weather", "sprite models", "beams", "alias models", "alias extra pass", "brush models",
	"water polys", "flowing polys", "lightmapped polys", "image loads", "model loads", "setup: SetupFrame", "setup: Frustum+SetupGL", "setup: MarkLeaves", "setup: SetupFog", "SetupGL: viewport+projection", "SetupGL: modelview build", "SetupGL: glGetFloatv", "SetupGL: state calls", "fx depth copy", "alias: setup+lighting", "alias: matrices+skin", "alias: extra lighting", "alias: pose (CPU)", "alias: submit", "alias: emitters", "alias: shadow", "alias: normal upload", "program builds",
	"API BeginFrame", "API RenderFrame", "API Draw* (2D)", "API EndFrame", "API other"
};

/*
 * Model feature coverage (see PROFF_* in gl_prof.h). Per report period and since the last BeginRegistration (map load);
 * both count only while r_profile is on.
 */
static const char *proff_names[PROFF_NUM] =
{
	"MD2", "MDX", "has_parts", "object mask != 0", "object >= 8", "reflection pass", "directional light", "shell",
	"translucent", "scaled entity", "weapon (view) model", "shadow", "emitter spawn", "muzzle flash", "same-frame pose",
	"frame > 511", "MDX with emitters"
};
static int		proff_frame[PROFF_NUM];			// this report period
static int		proff_total[PROFF_NUM];			// since BeginRegistration
static int		proff_total_frames;				// frames counted in proff_total

void Prof_Feature (proffeature_t f)
{
	proff_frame[f]++;
	proff_total[f]++;
}

// Called by R_DrawAliasModel just before the mesh draw (frames already range-checked). Reads only.
void Prof_ModelDraw (entity_t *e, int pass, const struct rmodel_s *rm, int directional)
{
	int		same, mdx = rm->source == RM_SRC_MDX;

	Prof_Feature (mdx ? PROFF_MDX : PROFF_MD2);
	if (e->has_parts)
		Prof_Feature (PROFF_HAS_PARTS);
	if (mdx && e->invisible_objects)
		Prof_Feature (PROFF_OBJMASK);
	if (mdx && rm->maxobj >= 8)
		Prof_Feature (PROFF_OBJ8);
	if (pass)
		Prof_Feature (PROFF_REFL_PASS);
	if (directional)
		Prof_Feature (PROFF_DIRECTIONAL);
	if (e->flags & RF_SHELL_MASK)
		Prof_Feature (PROFF_SHELL);
	if (e->flags & RF_TRANSLUCENT)
		Prof_Feature (PROFF_TRANSLUCENT);
	if (e->scale)
		Prof_Feature (PROFF_SCALE);
	if (e->flags & RF_WEAPONMODEL)
		Prof_Feature (PROFF_WEAPON);
	same = (e->frame == e->oldframe) || (e->renderfx2 & RF2_8);
	if (same)
		Prof_Feature (PROFF_SAMEFRAME);
	if (e->frame > 511 || e->oldframe > 511)
		Prof_Feature (PROFF_FRAME511);
	if (mdx && pass == 0 && rm->num_emitters > 0)
		Prof_Feature (PROFF_EMITTER_MODEL);
}

// the high-resolution clock: QueryPerformanceCounter on Windows, CLOCK_MONOTONIC in nanoseconds elsewhere
static int64_t Prof_Now (void)
{
#ifdef _WIN32
	LARGE_INTEGER t;

	QueryPerformanceCounter (&t);
	return t.QuadPart;
#else
	struct timespec	t;

	clock_gettime (CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
}

/*
 * Frame trace (r_frametrace N): per-frame CPU stage times, GPU stage times (timer queries), counters and load events,
 * kept in memory and written as CSV (<gamedir>/kplag_ref.csv, kplag_ref_events.csv) when N frames are recorded, when the world
 * stops being drawn (demo end), on r_lagdump, or at shutdown. Off by default; reads only (no GL state change besides the timer
 * queries, no Q_rand() calls), so the picture is identical.
 */
#define LAG_RING			4				// frames of timer queries in flight
#define LAG_SLOTS			512				// timestamps per frame
#define LAG_PAIRS			240				// timed sections per frame
#define LAG_MAX_EVENTS		20000
#define GLQ_TIMESTAMP		0x8E28
#define GLQ_RESULT			0x8866
#define GLQ_AVAILABLE		0x8867

typedef struct
{
	double	t_begin, t_end;		// QPC ms: BeginFrame entry, EndFrame exit
	float	period;				// previous EndFrame exit to this one
	int		wframe;				// world frames since BeginRegistration, 0 = no world in this frame
	float	gpu_frame;			// ms, first to last timestamp of the frame (-1 = not read)
	float	cpu[PROF_NUM];
	float	gpu[PROF_NUM];
	int		cnt[PROFC_NUM];
} lagrec_t;

typedef struct
{
	double	t;
	int		frame;
	float	ms;
	char	kind[8];
	char	name[64];
} lagevent_t;

static cvar_t		*r_frametrace;
static cvar_t		*r_frametrace_skip;
static int			lag_on;					// tracing
static int			lag_max;				// records allocated
static int			lag_n;					// records written
static lagrec_t		*lag_rec;
static lagevent_t	*lag_ev;
static int			lag_nev;
static int64_t		lag_cpu_acc[PROF_NUM];	// this frame
static int			lag_last_cnt[PROFC_NUM];
static int64_t		lag_last_end;
static int64_t		lag_t_begin;
static int			lag_frame_world, lag_world_frames, lag_nonworld_run;
static int			lag_wframe;

// GPU timer queries
static int			lag_gpu_ext, lag_gpu_core;	// the driver lists GL_ARB_timer_query / context is GL 3.3+
static int			lag_gpu_ok;				// entry points loaded, queries created
static unsigned		lag_q[LAG_RING][LAG_SLOTS];
static struct { int n, npair, overflow; int sec[LAG_PAIRS], b[LAG_PAIRS], e[LAG_PAIRS]; int rec; int valid; } lag_ring[LAG_RING];
static int			lag_open[PROF_NUM];		// pair index of an open GPU section, -1 none
static int			lag_cur;				// ring slot of the frame in progress
static void		(APIENTRY *lq_gen) (GLsizei, GLuint *);
static void		(APIENTRY *lq_counter) (GLuint, GLenum);
static void		(APIENTRY *lq_geti) (GLuint, GLenum, GLint *);
static void		(APIENTRY *lq_getui64) (GLuint, GLenum, uint64_t *);
static int			lag_gpu_sec[PROF_NUM];	// sections that get timestamps
static const char	*lag_gpu_state = "not initialised";
static int			lag_gpu_overflow_total;

static double Lag_Ms (int64_t t)
{
	return (double)t * prof_tick_ms;
}

static int Lag_Stamp (void)
{
	int		n = lag_ring[lag_cur].n;

	if (n >= LAG_SLOTS)
		return -1;
	lq_counter (lag_q[lag_cur][n], GLQ_TIMESTAMP);
	lag_ring[lag_cur].n = n + 1;
	return n;
}

void Prof_Begin (profsection_t s)
{
	if (lag_on && lag_gpu_ok && lag_gpu_sec[s])
	{
		int	np = lag_ring[lag_cur].npair, b;

		if (np < LAG_PAIRS && lag_ring[lag_cur].n + 2 <= LAG_SLOTS)
		{
			b = Lag_Stamp ();
			lag_ring[lag_cur].sec[np] = s;
			lag_ring[lag_cur].b[np] = b;
			lag_ring[lag_cur].e[np] = -1;
			lag_ring[lag_cur].npair = np + 1;
			lag_open[s] = np;
		}
		else
		{
			lag_ring[lag_cur].overflow++;
			lag_open[s] = -1;
		}
	}
	prof_start[s] = Prof_Now ();
}

void Prof_End (profsection_t s)
{
	int64_t d = Prof_Now () - prof_start[s];

	prof_total[s] += d;
	lag_cpu_acc[s] += d;
	if (lag_on && lag_gpu_ok && lag_gpu_sec[s] && lag_open[s] >= 0)
	{
		lag_ring[lag_cur].e[lag_open[s]] = Lag_Stamp ();
		lag_open[s] = -1;
	}
}

double Prof_NowMs (void)
{
	return Lag_Ms (Prof_Now ());
}

int Lag_Active (void)
{
	return lag_on;
}

static int		shot_world_frames;		// world frames since the last BeginRegistration (r_shot, below)

int Prof_WorldFrame (void)
{
	return shot_world_frames;
}

// kind: "image", "model", "sound"; ms: time the load took
void Lag_Event (const char *kind, const char *name, double ms)
{
	lagevent_t	*ev;

	if (!lag_on || !lag_ev || lag_nev >= LAG_MAX_EVENTS)
		return;
	ev = &lag_ev[lag_nev++];
	ev->t = Lag_Ms (Prof_Now ());
	ev->frame = lag_n;
	ev->ms = (float)ms;
	strncpy (ev->kind, kind, sizeof (ev->kind) - 1);
	ev->kind[sizeof (ev->kind) - 1] = 0;
	strncpy (ev->name, name, sizeof (ev->name) - 1);
	ev->name[sizeof (ev->name) - 1] = 0;
}

static void Lag_GpuInit (void)
{
	int		r, i;

	lag_gpu_ok = 0;
	lag_gpu_ext = GLC_Extension ("GL_ARB_timer_query");
	lag_gpu_core = glcaps.version_major * 10 + glcaps.version_minor >= 33;	// glQueryCounter is core since GL 3.3
	if (!lag_gpu_ext && !lag_gpu_core)
	{
		lag_gpu_state = GLC_Extension ("GL_EXT_timer_query") ? "only GL_EXT_timer_query (not used)" : "no timer query extension";
		return;
	}
	*(void **)&lq_gen = QGL_GetProcAddress ("glGenQueries");
	*(void **)&lq_counter = QGL_GetProcAddress ("glQueryCounter");
	*(void **)&lq_geti = QGL_GetProcAddress ("glGetQueryObjectiv");
	*(void **)&lq_getui64 = QGL_GetProcAddress ("glGetQueryObjectui64v");
	if (!lq_gen || !lq_counter || !lq_geti || !lq_getui64)
	{
		lag_gpu_state = "GL_ARB_timer_query advertised but entry points missing";
		return;
	}
	for (r = 0; r < LAG_RING; r++)
	{
		lq_gen (LAG_SLOTS, lag_q[r]);
		lag_ring[r].valid = 0;
	}
	// the sections that get timestamps: the stages, the immediate-mode paths, and per-entity draws (capped per frame)
	memset (lag_gpu_sec, 0, sizeof (lag_gpu_sec));
	lag_gpu_sec[PROF_WORLD] = lag_gpu_sec[PROF_REFLECTIONS] = lag_gpu_sec[PROF_ENTITIES] = lag_gpu_sec[PROF_DLIGHTS] = 1;
	lag_gpu_sec[PROF_ALPHA] = lag_gpu_sec[PROF_SFXSPRITES] = lag_gpu_sec[PROF_PARTICLES] = lag_gpu_sec[PROF_MUZZLE] = 1;
	lag_gpu_sec[PROF_FLASH] = lag_gpu_sec[PROF_PART_NORMAL] = lag_gpu_sec[PROF_PART_WEATHER] = lag_gpu_sec[PROF_SPRITEMODEL] = 1;
	lag_gpu_sec[PROF_BEAM] = lag_gpu_sec[PROF_ALIAS] = lag_gpu_sec[PROF_ALIAS_PASS1] = lag_gpu_sec[PROF_BRUSHMODEL] = 1;
	lag_gpu_sec[PROF_WATER] = lag_gpu_sec[PROF_FLOWING] = lag_gpu_sec[PROF_API_RENDERFRAME] = lag_gpu_sec[PROF_FXDEPTH] = 1;
	for (i = 0; i < PROF_NUM; i++)
		lag_open[i] = -1;
	lag_gpu_state = lag_gpu_ext ? "GL_ARB_timer_query" : "glQueryCounter (core GL 3.3; GL_ARB_timer_query is not in the compatibility extension string)";
	lag_gpu_ok = 1;
}

static void Lag_Dump (const char *why);

static void Lag_Start (int frames)
{
	int		i;

	if (lag_rec)
		free (lag_rec);
	if (lag_ev)
		free (lag_ev);
	lag_max = frames;
	lag_rec = (lagrec_t *)calloc (frames, sizeof (lagrec_t));
	lag_ev = (lagevent_t *)calloc (LAG_MAX_EVENTS, sizeof (lagevent_t));
	if (!lag_rec || !lag_ev)
	{
		ri.Con_Printf (PRINT_ALL, "kplag: out of memory for %i frames\n", frames);
		return;
	}
	lag_n = 0;
	lag_nev = 0;
	lag_world_frames = lag_nonworld_run = 0;
	lag_last_end = 0;
	memset (lag_cpu_acc, 0, sizeof (lag_cpu_acc));
	memset (lag_last_cnt, 0, sizeof (lag_last_cnt));
	memset (prof_count, 0, sizeof (prof_count));
	lag_gpu_overflow_total = 0;
	FXS_Reset ();
	if (!lag_gpu_state[0] || !strcmp (lag_gpu_state, "not initialised"))
		Lag_GpuInit ();
	for (i = 0; i < LAG_RING; i++)
		lag_ring[i].valid = 0;
	lag_on = 1;
	ri.Con_Printf (PRINT_ALL, "kplag: tracing up to %i frames; GPU timing: %s\n", frames, lag_gpu_state);
}

// read the timer queries of the oldest ring entry that is complete
static void Lag_ReadGpu (void)
{
	int		r, i, ready;
	uint64_t	t[LAG_SLOTS];

	if (!lag_gpu_ok)
		return;
	for (r = 0; r < LAG_RING; r++)
	{
		lagrec_t	*rec;
		int			av = 0;

		if (!lag_ring[r].valid || r == lag_cur)
			continue;
		if (lag_ring[r].n < 1)
		{
			lag_ring[r].valid = 0;
			continue;
		}
		lq_geti (lag_q[r][lag_ring[r].n - 1], GLQ_AVAILABLE, &av);
		ready = av;
		if (!ready)
			continue;
		for (i = 0; i < lag_ring[r].n; i++)
			lq_getui64 (lag_q[r][i], GLQ_RESULT, &t[i]);
		rec = &lag_rec[lag_ring[r].rec];
		for (i = 0; i < PROF_NUM; i++)
			rec->gpu[i] = lag_gpu_sec[i] ? 0.0f : -1.0f;
		for (i = 0; i < lag_ring[r].npair; i++)
		{
			int b = lag_ring[r].b[i], e = lag_ring[r].e[i];

			if (b >= 0 && e >= 0)
				rec->gpu[lag_ring[r].sec[i]] += (float)((double)(t[e] - t[b]) * 1e-6);
		}
		rec->gpu_frame = (float)((double)(t[lag_ring[r].n - 1] - t[0]) * 1e-6);
		lag_gpu_overflow_total += lag_ring[r].overflow;
		lag_ring[r].valid = 0;
	}
}

static void Lag_Dump (const char *why)
{
	char	path[MAX_OSPATH];
	FILE	*f;
	int		i, k;

	if (!lag_rec || lag_n < 1)
	{
		lag_on = 0;
		return;
	}
	lag_on = 0;
	// flush GPU queries so the final frames in the ring have completed timestamps
	if (lag_gpu_ok)
		qglFinish ();
	Lag_ReadGpu ();
	Com_sprintf (path, sizeof (path), "%s/kplag_ref.csv", ri.FS_Gamedir ());
	f = fopen (path, "w");
	if (f)
	{
		fprintf (f, "frame,t_begin_ms,t_end_ms,period_ms,ref_ms,wframe,gpu_frame_ms");
		for (i = 0; i < PROF_NUM; i++)
		{
			const char *p;
			fprintf (f, ",cpu_");
			for (p = prof_names[i]; *p; p++)
				fputc ((*p == ' ' || *p == '+' || *p == '*' || *p == '(' || *p == ')' || *p == '/') ? '_' : *p, f);
		}
		for (i = 0; i < PROF_NUM; i++)
		{
			const char *p;
			if (!lag_gpu_sec[i])
				continue;
			fprintf (f, ",gpu_");
			for (p = prof_names[i]; *p; p++)
				fputc ((*p == ' ' || *p == '+' || *p == '*' || *p == '(' || *p == ')' || *p == '/') ? '_' : *p, f);
		}
		for (i = 0; i < PROFC_NUM; i++)
		{
			const char *p;
			fprintf (f, ",n_");
			for (p = prof_count_names[i]; *p; p++)
				fputc ((*p == ' ' || *p == '+' || *p == '*' || *p == '(' || *p == ')' || *p == '/' || *p == '-') ? '_' : *p, f);
		}
		fprintf (f, "\n");
		for (k = 0; k < lag_n; k++)
		{
			lagrec_t *r = &lag_rec[k];

			fprintf (f, "%i,%.4f,%.4f,%.4f,%.4f,%i,%.4f", k, r->t_begin, r->t_end, r->period, r->t_end - r->t_begin, r->wframe, r->gpu_frame);
			for (i = 0; i < PROF_NUM; i++)
				fprintf (f, ",%.4f", r->cpu[i]);
			for (i = 0; i < PROF_NUM; i++)
				if (lag_gpu_sec[i])
					fprintf (f, ",%.4f", r->gpu[i]);
			for (i = 0; i < PROFC_NUM; i++)
				fprintf (f, ",%i", r->cnt[i]);
			fprintf (f, "\n");
		}
		fclose (f);
	}
	Com_sprintf (path, sizeof (path), "%s/kplag_ref_events.csv", ri.FS_Gamedir ());
	f = fopen (path, "w");
	if (f)
	{
		fprintf (f, "t_ms,frame,kind,ms,name\n");
		for (k = 0; k < lag_nev; k++)
			fprintf (f, "%.4f,%i,%s,%.4f,%s\n", lag_ev[k].t, lag_ev[k].frame, lag_ev[k].kind, lag_ev[k].ms, lag_ev[k].name);
		fclose (f);
	}
	Com_sprintf (path, sizeof (path), "%s/kplag_ref_types.csv", ri.FS_Gamedir ());
	FXS_Write (path);
	ri.Con_Printf (PRINT_ALL, "KPLAG_REF_DONE %i frames, %i events (%s); gpu timing: %s, %i section timestamps dropped\n", lag_n, lag_nev, why, lag_gpu_state, lag_gpu_overflow_total);
	free (lag_rec);
	lag_rec = NULL;
	free (lag_ev);
	lag_ev = NULL;
	lag_n = lag_nev = 0;
	if (r_frametrace && r_frametrace->value)
		ri.Cvar_Set ("r_frametrace", "0");
}

static void Lag_Dump_f (void)
{
	Lag_Dump ("r_lagdump");
}

/*
 * r_sample 1: sampling profiler. A thread suspends the main (render) thread about once a millisecond and counts its
 * instruction pointer; every r_profile report rewrites <gamedir>/kpsample.txt ("module rva count" per address, counts
 * since the start). tools/bench/samples.py turns it into functions with the .map files.
 */
#define SAMPLE_SLOTS	65536				// open addressing, power of two
static cvar_t			*r_sample;
static cvar_t			*r_shot;
static cvar_t			*r_framecap, *r_framecap_pics, *r_framecap_gap, *r_framecap_from;		// Fcap_*, below
static cvar_t			*r_testdl, *r_testdl2, *r_testlp;		// development test lights, see P_RenderFrame
#ifdef _WIN32
static HANDLE			sample_target;		// the main thread
static volatile LONG	sample_running;
static DWORD_PTR		sample_addr[SAMPLE_SLOTS];	// code addresses
static DWORD			sample_hits[SAMPLE_SLOTS];
static DWORD			sample_total, sample_lost;

static void Sample_Add (DWORD_PTR addr)
{
	DWORD	h = (addr * 2654435761u) >> 16;
	int		n;

	for (n = 0; n < SAMPLE_SLOTS; n++, h = (h + 1) & (SAMPLE_SLOTS - 1))
	{
		if (sample_addr[h] == addr)
		{
			sample_hits[h]++;
			return;
		}
		if (!sample_addr[h])
		{
			sample_addr[h] = addr;
			sample_hits[h] = 1;
			return;
		}
	}
	sample_lost++;
}

static DWORD WINAPI Sample_Thread (LPVOID unused)
{
	CONTEXT	ctx;

	timeBeginPeriod (1);
	while (sample_running)
	{
		Sleep (1);
		if (SuspendThread (sample_target) == (DWORD)-1)
			continue;
		ctx.ContextFlags = CONTEXT_CONTROL;
		if (GetThreadContext (sample_target, &ctx))
		{
#ifdef _WIN64
			Sample_Add (ctx.Rip);
#else
			Sample_Add (ctx.Eip);
#endif
			sample_total++;
		}
		ResumeThread (sample_target);
	}
	timeEndPeriod (1);
	return 0;
}

static void Sample_Start (void)
{
	DWORD	id;

	if (sample_running)
		return;
	if (!DuplicateHandle (GetCurrentProcess (), GetCurrentThread (), GetCurrentProcess (), &sample_target,
		THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
		return;
	sample_running = 1;
	{
		HANDLE	th = CreateThread (NULL, 0, Sample_Thread, NULL, 0, &id);

		if (th)
			CloseHandle (th);
	}
}

static void Sample_Dump (void)
{
	char	path[MAX_OSPATH], mod[MAX_PATH], *base;
	FILE	*f;
	int		i;
	HMODULE	hm;

	Com_sprintf (path, sizeof(path), "%s/kpsample.txt", ri.FS_Gamedir ());
	f = fopen (path, "w");
	if (!f)
		return;
	fprintf (f, "# samples %lu lost %lu\n", sample_total, sample_lost);
	for (i = 0; i < SAMPLE_SLOTS; i++)
	{
		if (!sample_addr[i])
			continue;
		strcpy (mod, "?");
		hm = NULL;
		if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCSTR)(size_t)sample_addr[i], &hm) && hm)
			GetModuleFileNameA (hm, mod, sizeof(mod));
		base = strrchr (mod, '\\');
		fprintf (f, "%s %08lx %lu\n", base ? base + 1 : mod, (DWORD)(sample_addr[i] - (DWORD_PTR)hm), sample_hits[i]);
	}
	fclose (f);
}
#else	// !_WIN32: no sampler (it suspends the render thread and reads its registers)
static int				sample_running;

static void Sample_Start (void)
{
	ri.Con_Printf (PRINT_ALL, "r_sample: not available on this platform\n");
	sample_running = 1;		// said once
}

static void Sample_Dump (void)
{
}
#endif	// !_WIN32

static void Prof_Report_f (void);

void Prof_Init (void)
{
#ifdef _WIN32
	LARGE_INTEGER f;

	QueryPerformanceFrequency (&f);
	prof_tick_ms = 1000.0 / (double)f.QuadPart;
#else
	prof_tick_ms = 1.0e-6;		// Prof_Now counts nanoseconds
#endif
	r_profile = ri.Cvar_Get ("r_profile", "0", 0);
	r_sample = ri.Cvar_Get ("r_sample", "0", 0);
	r_shot = ri.Cvar_Get ("r_shot", "", 0);
	r_framecap = ri.Cvar_Get ("r_framecap", "0", 0);
	r_framecap_pics = ri.Cvar_Get ("r_framecap_pics", "1", 0);
	r_framecap_gap = ri.Cvar_Get ("r_framecap_gap", "0", 0);
	r_framecap_from = ri.Cvar_Get ("r_framecap_from", "0", 0);
	r_testdl = ri.Cvar_Get ("r_testdl", "", 0);
	r_testdl2 = ri.Cvar_Get ("r_testdl2", "", 0);
	r_testlp = ri.Cvar_Get ("r_testlp", "", 0);
	ri.Cmd_AddCommand ("r_profreport", Prof_Report_f);
	r_frametrace = ri.Cvar_Get ("r_frametrace", "0", 0);
	r_frametrace_skip = ri.Cvar_Get ("r_frametrace_skip", "0", 0);
	ri.Cmd_AddCommand ("r_lagdump", Lag_Dump_f);
	Mdl_DigestInit ();
}

static void Fcap_Reset (void);

void Prof_Shutdown (void)
{
	Fcap_Reset ();				// r_framecap: its textures go with the context
	if (lag_rec)
		Lag_Dump ("shutdown");
	ri.Cmd_RemoveCommand ("r_lagdump");
	ri.Cmd_RemoveCommand ("r_profreport");
	Mdl_DigestShutdown ();
}

static void Prof_Reset (void)
{
	memset (prof_total, 0, sizeof(prof_total));
	memset (prof_count, 0, sizeof(prof_count));
	memset (lag_last_cnt, 0, sizeof(lag_last_cnt));
	memset (proff_frame, 0, sizeof(proff_frame));
	prof_wall = 0;
	prof_frames = 0;
}

static void Prof_Report (void)
{
	int		i;
	double	wall = prof_wall * prof_tick_ms / prof_frames;
	double	api = 0;

	ri.Con_Printf (PRINT_ALL, "r_profile: %i frames, %.4f ms/frame (%.1f fps)\n", prof_frames, wall, 1000.0 / wall);
	for (i = 0; i < PROF_NUM; i++)
	{
		double ms = prof_total[i] * prof_tick_ms / prof_frames;

		if (i >= PROF_API_BEGINFRAME)
			api += ms;
		ri.Con_Printf (PRINT_ALL, "r_profile: %-20s %.4f ms %5.1f%%\n", prof_names[i], ms, 100.0 * ms / wall);
	}
	ri.Con_Printf (PRINT_ALL, "r_profile: %-20s %.4f ms %5.1f%%\n", "outside ref_gl", wall - api, 100.0 * (wall - api) / wall);
	for (i = 0; i < PROFC_NUM; i++)
		ri.Con_Printf (PRINT_ALL, "r_profile: %-20s %.1f per frame\n", prof_count_names[i], (double)prof_count[i] / prof_frames);
	ri.Con_Printf (PRINT_ALL, "r_profile: model programs / buffers made at a draw since the map load: %d / %d\n", rmg_late_progs, rmg_late_bufs);

	// model feature coverage: draw calls per frame in this period, and totals since the map load
	ri.Con_Printf (PRINT_ALL, "r_profile: model features (R_DrawAliasModel draws; %i frames since map load)\n", proff_total_frames);
	for (i = 0; i < PROFF_NUM; i++)
		ri.Con_Printf (PRINT_ALL, "r_profile:   %-22s %8.3f per frame %9i total\n", proff_names[i],
			(double)proff_frame[i] / prof_frames, proff_total[i]);

	// sfx sprite census: count, union of flags, how many are fixed (surface effect / light flare), expiring (life > 0)
	for (i = 0; i < 256; i++)
	{
		spr_t	*sp;
		int			n = 0, fixed = 0, mortal = 0, flags = 0;

		for (sp = spr_lists[i]; sp; sp = sp->next)
		{
			n++;
			flags |= sp->flags;
			if (sp->flags & (SFX_FLAG_SURFACE_EFFECT | SFX_FLAG_LIGHTFLARE))
				fixed++;
			if (sp->life > 0.011f)
				mortal++;
		}
		if (n)
			ri.Con_Printf (PRINT_ALL, "r_profile: sfx type 0x%02x %5i sprites, flags 0x%03x, %5i fixed, %5i with life, image %s\n",
				i, n, flags, fixed, mortal, spr_images[i] ? spr_images[i]->name : "-");
	}
}

// r_profreport: print the report for the frames since the last one (a timedemo rarely ends on a report boundary)
static void Prof_Report_f (void)
{
	if (!prof_enabled || prof_frames < 1 || prof_wall <= 0)
		ri.Con_Printf (PRINT_ALL, "r_profreport: no frames counted (set r_profile first)\n");
	else
		Prof_Report ();
}

/*
 * Wrappers around the exports. The stage timers inside R_RenderView nest inside API RenderFrame.
 */
#define PROF_CALL(sec, call)	do { if (prof_enabled) { Prof_Begin (sec); call; Prof_End (sec); } else { call; } } while (0)

static void P_BeginFrame (float camera_separation)
{
	if (r_frametrace && r_frametrace->value >= 1 && !lag_on && !lag_rec &&
		(!r_frametrace_skip || shot_world_frames >= (int)r_frametrace_skip->value))
		Lag_Start ((int)r_frametrace->value);
	prof_enabled = (r_profile && r_profile->value) || lag_on;
	if (lag_on)
	{
		lag_t_begin = Prof_Now ();
		lag_cur = lag_n % LAG_RING;
		lag_ring[lag_cur].n = lag_ring[lag_cur].npair = lag_ring[lag_cur].overflow = 0;
		lag_ring[lag_cur].rec = lag_n;
		lag_ring[lag_cur].valid = lag_gpu_ok;
		lag_frame_world = 0;
		if (lag_gpu_ok)
			Lag_Stamp ();
	}
	if (r_sample && r_sample->value && !sample_running)
		Sample_Start ();
	PROF_CALL (PROF_API_BEGINFRAME, prof_re.BeginFrame (camera_separation));
}

/*
 * r_shot N1,N2,A-B,... (or space-separated in the console; A-B is a range, for video capture): writes <gamedir>/kpshot_N.tga of the back buffer (before the swap) for the Nth world frame since
 * the map was loaded (registration). In a timedemo with r_sfx_gametime 1 a frame number is the same game state in every
 * run, so two builds can be compared pixel by pixel (tools/bench/shotdiff.py).
 */
static int		shot_pending;			// this frame's number if it is to be written, else 0

static void Shot_Write (int n)
{
	char	path[MAX_OSPATH];
	byte	*buf;
	int		size = vid.width * vid.height * 3;

	buf = malloc (size);
	if (!buf)
		return;
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadBuffer (GL_BACK);
	qglReadPixels (0, 0, vid.width, vid.height, GL_RGB, GL_UNSIGNED_BYTE, buf);
	Com_sprintf (path, sizeof(path), "%s/kpshot_%i.tga", ri.FS_Gamedir (), n);
	GL_WriteImage (path, buf, vid.width, vid.height, 1, GL_IMG_TGA, 0);		// the one writer (gl_imgenc.c): uncompressed, bottom-up as GL, as before
	free (buf);
}

static void Shot_CheckFrame (refdef_t *fd)
{
	char	*s;

	if (fd->rdflags & RDF_NOWORLDMODEL)
		return;
	shot_world_frames++;
	if (!r_shot || !r_shot->string[0])
		return;
	if (!strcmp (r_shot->string, "log"))
	{
		int i; float big = 0;
		for (i = 0; i < fd->num_dlights; i++)
			if (fd->dlights[i].intensity > big)
				big = fd->dlights[i].intensity;
		if (fd->num_dlights)
			ri.Con_Printf (PRINT_ALL, "dlf %d n=%d maxrad=%.0f c0=%.2f,%.2f,%.2f\n", shot_world_frames, fd->num_dlights, big, fd->dlights[0].color[0], fd->dlights[0].color[1], fd->dlights[0].color[2]);
		return;
	}
	for (s = r_shot->string; *s; )
	{
		int		lo = atoi (s), hi = lo;
		char	*t;

		for (t = s; *t && *t != ' ' && *t != ',' && *t != '-'; t++)
			;
		if (*t == '-')					// a range A-B: every world frame from A to B (video capture)
			hi = atoi (t + 1);
		if (shot_world_frames >= lo && shot_world_frames <= hi)
		{
			{
				// proves two builds saw the same dynamic lights (FNV-1a over the dlight array bytes)
				unsigned h = 2166136261u;
				int i;
				const byte *p = (const byte *)fd->dlights;

				for (i = 0; fd->dlights && i < fd->num_dlights * (int)sizeof (dlight_t); i++)
					h = (h ^ p[i]) * 16777619u;
				{
					char lp[MAX_OSPATH];
					FILE *lf;

					Com_sprintf (lp, sizeof(lp), "%s/kpshotlights.log", ri.FS_Gamedir ());
					lf = fopen (lp, "a");
					if (lf)
					{
						fprintf (lf, "shotlights frame %d: n=%d hash=%08x\n", shot_world_frames, fd->num_dlights, h);
						fclose (lf);
					}
				}
			}
			shot_pending = shot_world_frames;
			return;
		}
		while (*s && *s != ' ' && *s != ',')		// commas: a list without spaces survives the command line
			s++;
		while (*s == ' ' || *s == ',')
			s++;
	}
}

/*
 * r_framecap N (development): the next N frames as presented (2D included, before the swap), each copied on the GPU into a
 * texture of its own (glCopyTexSubImage2D: no readback, no stall, so the frame rate stays what it was); when the N-th is copied, all are
 * read back (in strips: the 32-bit process needs no picture-sized block) and written as <gamedir>/framecap/RUN/cap_NNN.tga (RUN: 000, 001,
 * ... one folder per capture; uncompressed, bottom-up), at most 32 frames. r_framecap_pics 0: hashes and differences without the picture
 * files; -1: the log only, no GPU copies, up to 20000 frames. RUN/framecap.log has per frame the time since the previous one (microseconds), the refdef time, the view, entity / dlight / particle counts, FNV-1a of the lightstyles
 * and of the picture, and how many pixels differ from the previous frame and where (bounding box). The cvar clears itself. Off (0) by
 * default: nothing is allocated or touched. Texture names come from a reserved range (the renderer numbers its own textures).
 */
#define FCAP_MAX		20000		// frames of a log-only capture (r_framecap_pics -1)
#define FCAP_MAXPICS	32			// frames copied on the GPU: 32 x 33 MB at 3840x2160 (the 32-bit process's driver mappings end near 37)
#define FCAP_TEXBASE	0x7f000000
static int		fcap_n, fcap_got, fcap_w, fcap_h, fcap_alloc;
static int64_t	fcap_last;
typedef struct
{
	double		dt_us;
	float		time, org[3], ang[3];
	int			ents, dls, parts, world;
	unsigned	styles;
} fcap_meta_t;
static fcap_meta_t	fcap_meta[FCAP_MAX];
static int			fcap_copy;			// this capture copies the frames (r_framecap_pics >= 0 at its start)
static fcap_meta_t	fcap_cur;

static unsigned Fcap_Fnv (const void *data, int len, unsigned h)
{
	const byte	*p = (const byte *)data;
	int			i;

	for (i = 0; i < len; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static void Fcap_Start (void)
{
	fcap_n = (int)r_framecap->value;
	fcap_copy = r_framecap_pics->value >= 0;
	if (fcap_n > (fcap_copy ? FCAP_MAXPICS : FCAP_MAX))
		fcap_n = fcap_copy ? FCAP_MAXPICS : FCAP_MAX;
	if (fcap_n < 1)
		fcap_n = 1;
	fcap_w = vid.width;
	fcap_h = vid.height;
	fcap_got = 0;
	fcap_alloc = 0;
	fcap_last = 0;
	memset (&fcap_cur, 0, sizeof (fcap_cur));
}

static void Fcap_Frame (const refdef_t *fd)
{
	if (fd->rdflags & RDF_NOWORLDMODEL)
		return;
	// r_framecap_from T: the capture starts with the first world frame whose refdef time is T seconds or later (this frame), so two runs
	// can be compared at the same game time (the game is deterministic in time on a listen server with nobody else)
	if (!fcap_n && r_framecap && r_framecap->value && r_framecap_from->value > 0 && fd->time >= r_framecap_from->value - 0.0001f)
	{
		Fcap_Start ();
		ri.Cvar_Set ("r_framecap_from", "0");
	}
	if (!fcap_n)
		return;
	fcap_cur.world = 1;
	fcap_cur.time = fd->time;
	VectorCopy (fd->vieworg, fcap_cur.org);
	VectorCopy (fd->viewangles, fcap_cur.ang);
	fcap_cur.ents = fd->num_entities;
	fcap_cur.dls = fd->num_dlights;
	fcap_cur.parts = fd->num_particles;
	fcap_cur.styles = fd->lightstyles ? Fcap_Fnv (fd->lightstyles, MAX_LIGHTSTYLES * (int)sizeof (lightstyle_t), 2166136261u) : 0;
}

typedef void (APIENTRY *fcap_getsub_t) (GLuint tex, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
	GLenum format, GLenum type, GLsizei bufsize, void *pixels);
#define FCAP_STRIP	64

static void Fcap_Write (void)
{
	char			dir[MAX_OSPATH], path[MAX_OSPATH];
	byte			*cur = NULL, *prev = NULL, *row = NULL;
	FILE			*log, *img;
	int				i, y0s, n, px, strip = fcap_w * FCAP_STRIP * 4;
	fcap_getsub_t	getsub = NULL;		// GL 4.5: strips, no 33 MB block; without it the whole picture at once

	if (GLC_Version (4, 5) || GLC_Extension ("GL_ARB_get_texture_sub_image"))
		*(void **)&getsub = QGL_GetProcAddress ("glGetTextureSubImage");

	Com_sprintf (dir, sizeof(dir), "%s/framecap", ri.FS_Gamedir ());
	(void)PROF_MKDIR (dir);
	for (i = 0; i < 1000; i++)			// one numbered folder per capture: framecap/000, 001, ...
	{
		Com_sprintf (dir, sizeof(dir), "%s/framecap/%03d", ri.FS_Gamedir (), i);
		if (PROF_MKDIR (dir))
			break;
	}
	Com_sprintf (path, sizeof(path), "%s/framecap.log", dir);
	log = fopen (path, "w");
	if (!getsub)
		strip = fcap_w * fcap_h * 4;		// no strips: the whole picture at once
	if (!fcap_copy)
		strip = 4;
	cur = malloc (strip);
	prev = malloc (strip);
	row = malloc (fcap_w * 3);
	if (!log || !cur || !prev || !row)
	{
		ri.Con_Printf (PRINT_ALL, "r_framecap: out of memory or cannot write %s\n", path);
		goto done;
	}
	fprintf (log, "# r_framecap %d frames %dx%d: frame dt_us time org ang ents dlights parts styles hash diffpx bbox\n", fcap_got, fcap_w, fcap_h);
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	for (i = 0; i < fcap_got; i++)
	{
		fcap_meta_t	*m = &fcap_meta[i];
		int			x0 = fcap_w, y0 = fcap_h, x1 = -1, y1 = -1, x, y, diff = 0;
		unsigned	h = 2166136261u;

		img = NULL;
		if (!fcap_copy)
		{
			fprintf (log, "%3d %9.1f %8.3f %.2f,%.2f,%.2f %.2f,%.2f,%.2f %d %d %d %08x - -\n", i, m->dt_us, m->time, m->org[0], m->org[1], m->org[2],
				m->ang[0], m->ang[1], m->ang[2], m->ents, m->dls, m->parts, m->styles);
			continue;
		}
		if (r_framecap_pics->value > 0)
		{
			byte	hdr[18];

			Com_sprintf (path, sizeof(path), "%s/cap_%03d.tga", dir, i);		// uncompressed, bottom-up as GL, written strip by strip
			img = fopen (path, "wb");
			memset (hdr, 0, sizeof(hdr));
			hdr[2] = 2;
			hdr[12] = fcap_w & 255; hdr[13] = fcap_w >> 8; hdr[14] = fcap_h & 255; hdr[15] = fcap_h >> 8;
			hdr[16] = 24;
			if (img)
				fwrite (hdr, 1, 18, img);
		}
		for (y0s = 0; y0s < fcap_h; y0s += n)
		{
			unsigned	*a = (unsigned *)cur, *b = (unsigned *)prev;

			n = getsub ? (fcap_h - y0s < FCAP_STRIP ? fcap_h - y0s : FCAP_STRIP) : fcap_h;
			if (getsub)
			{
				getsub (FCAP_TEXBASE + i, 0, 0, y0s, 0, fcap_w, n, 1, GL_RGBA, GL_UNSIGNED_BYTE, strip, cur);
				if (i)
					getsub (FCAP_TEXBASE + i - 1, 0, 0, y0s, 0, fcap_w, n, 1, GL_RGBA, GL_UNSIGNED_BYTE, strip, prev);
			}
			else
			{
				if (i)
					memcpy (prev, cur, strip);
				qglBindTexture (GL_TEXTURE_2D, FCAP_TEXBASE + i);
				qglGetTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, cur);
			}
			for (px = 0; px < fcap_w * n; px++)
			{
				a[px] |= 0xff000000u;			// alpha is not part of the picture
				b[px] |= 0xff000000u;
			}
			h = Fcap_Fnv (cur, fcap_w * n * 4, h);
			for (y = 0; y < n; y++)
			{
				for (x = 0; x < fcap_w; x++)
				{
					if (i && a[y * fcap_w + x] != b[y * fcap_w + x])
					{
						diff++;
						if (x < x0) x0 = x;
						if (x > x1) x1 = x;
						if (y0s + y < y0) y0 = y0s + y;
						if (y0s + y > y1) y1 = y0s + y;
					}
					row[x * 3 + 0] = cur[(y * fcap_w + x) * 4 + 2];		// TGA is BGR
					row[x * 3 + 1] = cur[(y * fcap_w + x) * 4 + 1];
					row[x * 3 + 2] = cur[(y * fcap_w + x) * 4 + 0];
				}
				if (img)
					fwrite (row, 1, fcap_w * 3, img);
			}
		}
		if (img)
			fclose (img);
		fprintf (log, "%3d %9.1f %8.3f %.2f,%.2f,%.2f %.2f,%.2f,%.2f %d %d %d %08x %08x %d", i, m->dt_us, m->time, m->org[0], m->org[1], m->org[2],
			m->ang[0], m->ang[1], m->ang[2], m->ents, m->dls, m->parts, m->styles, h, diff);
		if (diff)
			fprintf (log, " %d,%d-%d,%d", x0, fcap_h - 1 - y1, x1, fcap_h - 1 - y0);		// top-down picture coordinates
		fprintf (log, "\n");
	}
	ri.Con_Printf (PRINT_ALL, "r_framecap: %d frames written to %s\n", fcap_got, dir);
done:
	if (log)
		fclose (log);
	free (cur);
	free (prev);
	free (row);
}

static void Fcap_Free (void)
{
	int		i;
	GLuint	t;

	for (i = 0; i < fcap_alloc; i++)
	{
		t = FCAP_TEXBASE + i;
		qglDeleteTextures (1, &t);
	}
	fcap_alloc = fcap_n = fcap_got = 0;
}

static void Fcap_Reset (void)
{
	fcap_alloc = fcap_n = fcap_got = 0;
}

// P_EndFrame, before the swap
static void Fcap_EndFrame (void)
{
	GLint	unit = 0, bound = 0;
	int64_t now;

	if (!r_framecap || (!fcap_n && !r_framecap->value))
		return;
	now = Prof_Now ();
	if (!fcap_n)
	{
		if (r_framecap_from->value > 0)
			return;		// waits for its refdef time (Fcap_Frame)
		Fcap_Start ();
		return;			// the next frame is the first one (its refdef is recorded by P_RenderFrame)
	}
	if (r_framecap_gap->value > 0 && fcap_last && (now - fcap_last) * prof_tick_ms < r_framecap_gap->value)
		return;			// r_framecap_gap MS: a frame at most every MS milliseconds (a longer span, e.g. a map load)
	if (!fcap_copy)
		goto meta;
	if (qglSelectTextureSGIS)
	{
		qglGetIntegerv (0x84E0, &unit);		// GL_ACTIVE_TEXTURE
		qglSelectTextureSGIS (0x84C0);		// GL_TEXTURE0
	}
	qglGetIntegerv (GL_TEXTURE_BINDING_2D, &bound);
	qglBindTexture (GL_TEXTURE_2D, FCAP_TEXBASE + fcap_got);
	if (fcap_got >= fcap_alloc)
	{
		qglGetError ();
		qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, fcap_w, fcap_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		if (qglGetError () != GL_NO_ERROR)
		{
			ri.Con_Printf (PRINT_ALL, "r_framecap: no memory for frame %d; the capture ends there\n", fcap_got);
			fcap_n = fcap_got;		// written below with what it has
		}
		else
			fcap_alloc = fcap_got + 1;
	}
	if (fcap_got < fcap_n)
	{
		qglReadBuffer (GL_BACK);
		qglCopyTexSubImage2D (GL_TEXTURE_2D, 0, 0, 0, 0, 0, fcap_w, fcap_h);
	}
	qglBindTexture (GL_TEXTURE_2D, bound);
	if (qglSelectTextureSGIS)
		qglSelectTextureSGIS (unit);
meta:
	if (fcap_got >= fcap_n)
		goto finish;
	fcap_meta[fcap_got] = fcap_cur;
	fcap_meta[fcap_got].dt_us = fcap_last ? (now - fcap_last) * prof_tick_ms * 1000.0 : 0;
	fcap_last = now;
	memset (&fcap_cur, 0, sizeof (fcap_cur));
	fcap_got++;
finish:
	if (fcap_got >= fcap_n)
	{
		Fcap_Write ();
		Fcap_Free ();
		ri.Cvar_Set ("r_framecap", "0");
	}
}

static char		reg_map_name[64];
static double	reg_start_ms;

static void P_BeginRegistration (char *map)
{
	shot_world_frames = 0;
	memset (proff_total, 0, sizeof(proff_total));
	proff_total_frames = 0;
	strncpy (reg_map_name, map ? map : "", sizeof(reg_map_name) - 1);
	reg_map_name[sizeof(reg_map_name) - 1] = 0;
	reg_start_ms = Prof_NowMs ();
	prof_re.BeginRegistration (map);
}

static void P_EndRegistration (void)
{
	prof_re.EndRegistration ();
	if (reg_map_name[0])
		ri.Con_Printf (PRINT_ALL, "KPX_LOAD_TIME map=%s sec=%.3f\n", reg_map_name, (Prof_NowMs () - reg_start_ms) * 0.001);
}

static void P_EndFrame (void)
{
	int64_t now;

	if (shot_pending)
	{
		Shot_Write (shot_pending);
		OVL_ShotLine (shot_pending);		// the map overlay's numbers at the shot
		shot_pending = 0;
	}
	Fcap_EndFrame ();
	if (lag_on && lag_gpu_ok)
		Lag_Stamp ();		// last timestamp of the frame: before the swap
	PROF_CALL (PROF_API_ENDFRAME, prof_re.EndFrame ());
	if (lag_on)
	{
		lagrec_t	*r = &lag_rec[lag_n];
		int			i;

		now = Prof_Now ();
		r->t_begin = Lag_Ms (lag_t_begin);
		r->t_end = Lag_Ms (now);
		r->period = lag_last_end ? (float)((now - lag_last_end) * prof_tick_ms) : 0;
		r->wframe = lag_frame_world ? lag_wframe : 0;
		r->gpu_frame = -1;
		for (i = 0; i < PROF_NUM; i++)
		{
			r->cpu[i] = (float)(lag_cpu_acc[i] * prof_tick_ms);
			r->gpu[i] = -1;
			lag_cpu_acc[i] = 0;
		}
		for (i = 0; i < PROFC_NUM; i++)
		{
			r->cnt[i] = prof_count[i] - lag_last_cnt[i];
			lag_last_cnt[i] = prof_count[i];
		}
		FXS_EndFrame ();
		lag_last_end = now;
		lag_n++;
		if (lag_frame_world)
		{
			lag_world_frames++;
			lag_nonworld_run = 0;
		}
		else
			lag_nonworld_run++;
		Lag_ReadGpu ();
		if (lag_n >= lag_max)
			Lag_Dump ("buffer full");
		else if (lag_world_frames >= 100 && lag_nonworld_run >= 30)
			Lag_Dump ("world ended");
		else if (r_frametrace->value < 1)
			Lag_Dump ("r_frametrace 0");
	}
	if (!prof_enabled || !(r_profile && r_profile->value))
	{
		prof_frame_start = 0;
		Prof_Reset ();
		lag_last_cnt[0] = 0;
		memset (lag_last_cnt, 0, sizeof (lag_last_cnt));
		return;
	}
	now = Prof_Now ();
	if (prof_frame_start)
	{
		prof_wall += now - prof_frame_start;
		proff_total_frames++;
		// r_profile 1: report every PROF_REPORT_FRAMES frames; r_profile N (N >= 10): every N frames
		if (++prof_frames >= (r_profile->value >= 10 ? (int)r_profile->value : PROF_REPORT_FRAMES))
		{
			Prof_Report ();
			if (sample_running)
				Sample_Dump ();
			Prof_Reset ();
		}
	}
	else
		Prof_Reset ();		// first frame: no start time yet
	prof_frame_start = now;
}

/*
 * Development test hooks: scripted dynamic lights and a lightpaint, added to the refdef before the frame is drawn, so the
 * same case can be run through two builds and compared.
 *   r_testdl / r_testdl2 "dist radius r g b [one]" (commas allowed: r_testdl 80,300,-1,-1,-1)  a light at vieworg + forward * dist, every frame while set (negative colour = dark light;
 *                                                   a trailing 1 makes it a one-surface light: kp_ext[0] = 1, segment start = the eye)
 *   r_testlp "dist radius brightness r g b"         one lightpaint at vieworg + forward * dist, added once, then the cvar clears itself
 */

// the engine's command line splits at spaces: the values may be separated by commas as well
static const char *Test_Commas (const char *in)
{
	static char	buf[128];
	char		*p;

	strncpy (buf, in, sizeof (buf) - 1);
	buf[sizeof (buf) - 1] = 0;
	for (p = buf; *p; p++)
		if (*p == ',')
			*p = ' ';
	return buf;
}

static int Test_Light (cvar_t *c, const refdef_t *fd, dlight_t *dl)
{
	float	dist, rad, col[3];
	int		one = 0, n;
	vec3_t	fwd;

	if (!c || !c->string[0])
		return 0;
	n = sscanf (Test_Commas (c->string), "%f %f %f %f %f %d", &dist, &rad, &col[0], &col[1], &col[2], &one);
	if (n < 5)
		return 0;
	AngleVectors ((float *)fd->viewangles, fwd, NULL, NULL);
	memset (dl, 0, sizeof (*dl));
	VectorMA ((float *)fd->vieworg, dist, fwd, dl->origin);
	VectorCopy (col, dl->color);
	dl->intensity = rad;
	if (one)
	{
		*(int *)&dl->kp_ext[0] = 1;
		memcpy (&dl->kp_ext[1], fd->vieworg, 12);
	}
	return 1;
}

static void P_RenderFrame (refdef_t *fd)
{
	refdef_t	rd;
	dlight_t	dls[MAX_DLIGHTS];
	lightpaint_t	lps[34];
	int			nd = fd->num_dlights, nl = fd->num_lightpaints;

	if (!(fd->rdflags & RDF_NOWORLDMODEL) && ((r_testdl && r_testdl->string[0]) || (r_testdl2 && r_testdl2->string[0]) || (r_testlp && r_testlp->string[0])))
	{
		rd = *fd;
		if (nd > MAX_DLIGHTS - 2)
			nd = MAX_DLIGHTS - 2;
		if (nd)
			memcpy (dls, fd->dlights, nd * sizeof (dlight_t));
		nd += Test_Light (r_testdl, fd, &dls[nd]);
		nd += Test_Light (r_testdl2, fd, &dls[nd]);
		if (r_testlp && r_testlp->string[0])
		{
			float	dist, rad, br, col[3], fwd[3];

			if (sscanf (Test_Commas (r_testlp->string), "%f %f %f %f %f %f", &dist, &rad, &br, &col[0], &col[1], &col[2]) == 6 && nl < 32)
			{
				if (nl)
					memcpy (lps, fd->lightpaints, nl * sizeof (lightpaint_t));
				memset (&lps[nl], 0, sizeof (lightpaint_t));
				AngleVectors (fd->viewangles, fwd, NULL, NULL);
				VectorMA (fd->vieworg, dist, fwd, lps[nl].origin);
				lps[nl].radius = rad;
				lps[nl].kp_param[0] = br;
				memcpy (&lps[nl].kp_param[1], col, 12);
				nl++;
				rd.lightpaints = lps;
				rd.num_lightpaints = nl;
			}
			ri.Cvar_Set ("r_testlp", "");
		}
		rd.dlights = dls;
		rd.num_dlights = nd;
		fd = &rd;
	}
	Shot_CheckFrame (fd);
	Fcap_Frame (fd);
	if (lag_on)
	{
		if (!(fd->rdflags & RDF_NOWORLDMODEL))
		{
			lag_frame_world = 1;
			lag_wframe = shot_world_frames;
		}
		PROF_COUNT (PROFC_ENTITIES, fd->num_entities);
		if (!(fd->rdflags & RDF_NOWORLDMODEL))
		{
			PROF_COUNT (PROFC_RD_X, fd->x);
			PROF_COUNT (PROFC_RD_Y, fd->y);
			PROF_COUNT (PROFC_RD_W, fd->width);
			PROF_COUNT (PROFC_RD_H, fd->height);
			PROF_COUNT (PROFC_RD_FOV100, (int)(fd->fov_y * 100));
		}
	}
	FXD_FrameBegin ((fd->rdflags & RDF_NOWORLDMODEL) ? -1 : shot_world_frames);
	PROF_CALL (PROF_API_RENDERFRAME, prof_re.RenderFrame (fd));
	FXD_FrameEnd ();
}
static void P_ClearDepthBuffer (void)		{ PROF_CALL (PROF_API_OTHER, prof_re.ClearDepthBuffer ()); }

static void P_DrawPic (int x, int y, char *name)	{ PROF_CALL (PROF_API_2D, prof_re.DrawPic (x, y, name)); }
static void P_DrawPicAlpha (int x, int y, char *name, float alpha)	{ PROF_CALL (PROF_API_2D, prof_re.DrawPicAlpha (x, y, name, alpha)); }
static void P_DrawStretchPic (int x, int y, int w, int h, char *name)	{ PROF_CALL (PROF_API_2D, prof_re.DrawStretchPic (x, y, w, h, name)); }
static void P_DrawStretchPicAlpha (int x, int y, int w, int h, char *name, float alpha)	{ PROF_CALL (PROF_API_2D, prof_re.DrawStretchPicAlpha (x, y, w, h, name, alpha)); }
static void P_DrawChar (int x, int y, int c)	{ PROF_CALL (PROF_API_2D, prof_re.DrawChar (x, y, c)); }
static void P_DrawNewChar (int x, int y, int c)	{ PROF_CALL (PROF_API_2D, prof_re.DrawNewChar (x, y, c)); }
static void P_DrawCharNote (int x, int y, int c)	{ PROF_CALL (PROF_API_2D, prof_re.DrawCharNote (x, y, c)); }
static void P_DrawCharScoreboard (int x, int y, int c, const float *a4, float a5, float a6)	{ PROF_CALL (PROF_API_2D, prof_re.DrawCharScoreboard (x, y, c, a4, a5, a6)); }
static void P_DrawCharColor (int x, int y, int c, const float *rgb)	{ PROF_CALL (PROF_API_2D, prof_re.DrawCharColor (x, y, c, rgb)); }
static void P_DrawPicColor (int x, int y, char *name, const float *rgba)	{ PROF_CALL (PROF_API_2D, prof_re.DrawPicColor (x, y, name, rgba)); }
static void P_DrawQuadRGBA (const float *xy, const float *rgba)	{ PROF_CALL (PROF_API_2D, prof_re.DrawQuadRGBA (xy, rgba)); }
static void P_DrawImageQuad (struct image_s *img, const float *xy, const float *uv, const float *rgba)	{ PROF_CALL (PROF_API_2D, prof_re.DrawImageQuad (img, xy, uv, rgba)); }
static void P_DrawTileClear (int x, int y, int w, int h, char *name)	{ PROF_CALL (PROF_API_2D, prof_re.DrawTileClear (x, y, w, h, name)); }
static void P_DrawFill (int x, int y, int w, int h, int c)	{ PROF_CALL (PROF_API_2D, prof_re.DrawFill (x, y, w, h, c)); }
static void P_DrawFillRGBAlpha (int x, int y, int w, int h, float r, float g, float b, float a)	{ PROF_CALL (PROF_API_2D, prof_re.DrawFillRGBAlpha (x, y, w, h, r, g, b, a)); }
static void P_DrawFadeScreen (void)	{ PROF_CALL (PROF_API_2D, prof_re.DrawFadeScreen ()); }
static void P_DrawStretchRaw (int x, int y, int w, int h, int cols, int rows, byte *data)	{ PROF_CALL (PROF_API_2D, prof_re.DrawStretchRaw (x, y, w, h, cols, rows, data)); }

void Prof_Wrap (refexport_t *re)
{
	prof_re = *re;

	re->BeginRegistration = P_BeginRegistration;
	re->EndRegistration = P_EndRegistration;
	re->BeginFrame = P_BeginFrame;
	re->EndFrame = P_EndFrame;
	re->RenderFrame = P_RenderFrame;
	re->ClearDepthBuffer = P_ClearDepthBuffer;
	re->DrawPic = P_DrawPic;
	re->DrawPicAlpha = P_DrawPicAlpha;
	re->DrawStretchPic = P_DrawStretchPic;
	re->DrawStretchPicAlpha = P_DrawStretchPicAlpha;
	re->DrawChar = P_DrawChar;
	re->DrawNewChar = P_DrawNewChar;
	re->DrawCharNote = P_DrawCharNote;
	re->DrawCharScoreboard = P_DrawCharScoreboard;
	re->DrawCharColor = P_DrawCharColor;
	re->DrawPicColor = P_DrawPicColor;
	re->DrawQuadRGBA = P_DrawQuadRGBA;
	re->DrawImageQuad = P_DrawImageQuad;
	re->DrawTileClear = P_DrawTileClear;
	re->DrawFill = P_DrawFill;
	re->DrawFillRGBAlpha = P_DrawFillRGBAlpha;
	re->DrawFadeScreen = P_DrawFadeScreen;
	re->DrawStretchRaw = P_DrawStretchRaw;
}
