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
snd_async.c: s_async, loading sounds on a thread (as the community patch does).

With s_async on, a sound that is not loaded yet (S_RegisterSound never loads a sound) is not loaded
by S_StartSound but queued with the way it was to start; the loader thread loads it, and S_Update starts it once it is
there. Sounds the map registers while it loads (S_EndRegistration), the sounds of the menus and the demos' loading screens
(the client is not in the game yet), and the sounds of model sets and loops are loaded when they are needed, as before.

What the loader thread may touch: nothing of the engine's but malloc and FS_LoadFileThread (files.c), which reads the search
path. The sounds, the zone, the console, the cvars and the game state stay the main thread's: the thread loads by name into
malloc'ed memory and the main thread moves the result into the zone (S_LoadSoundDone). The search path changes only while
the thread is idle (FS_SetGamedir and FS_Link_f call S_AsyncWait), the sounds are freed or renumbered only after S_AsyncFlush
(S_StopAllSounds, S_BeginRegistration, S_EndRegistration, S_Shutdown).

The queue is a ring of 32 slots, three counters: sa_head (the main thread queued up to here), sa_loaded (the thread has gone
through the slots before this one) and sa_done (the main thread has taken them back). The thread runs only while there is
work: S_AsyncQueue starts it, and it ends when the queue is empty.
*/
#define KPLOG_AREA	LA_SOUND		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <stdatomic.h>
#include "client.h"
#include "snd_loc.h"
#include "cl_sys.h"
#ifdef _WIN32
#include "../win32/winquake.h"
#endif

#define SA_SLOTS	64		// Ablation 6c: raised from 32 to 64 to match MAX_CHANNELS
#define SA_MASK		(SA_SLOTS - 1)

typedef struct
{
	sfx_t		*sfx;			// the main thread's: the loader thread only reads name
	char		name[MAX_QPATH];
	qboolean	load;			// false: an earlier slot loads this sound
	qboolean	play;			// false: load-only (e.g. loop sound precache, no one-shot S_StartSound)
	qboolean	refused;		// out: the load refused the file
	vec3_t		origin;
	qboolean	has_origin;
	int			entnum, entchannel;
	float		volume, attenuation;
	float		timeofs;
	qboolean	delayed;		// timeofs > 0: it is due when the mixer reaches the time
	int			due;			// that time (paintedtime)
	sfxcache_t	*cache;			// out: the loaded sound (malloc'ed), NULL when the load made none
	snd_load_t	ld;				// out: what the load printed
} sa_slot_t;

static sa_slot_t	sa_slots[SA_SLOTS];
static _Atomic int	sa_head;		// written by the main thread
static _Atomic int	sa_loaded;		// written by the loader thread
static int			sa_done;		// the main thread's
static _Atomic int	sa_stop;		// 1: the loader thread leaves the loads that remain (S_AsyncFlush)
static _Atomic int	sa_fatal;		// 1: the codec could not go on in the loader thread (sa_fatalmsg)
static char			sa_fatalmsg[256];
static _Thread_local int	sa_isloader;

#ifdef _WIN32
/* Ablation 6c: Single persistent background worker thread woken by CONDITION_VARIABLE
 * instead of spawning/destroying a new OS CreateThread per sound burst (eliminating
 * DLL_THREAD_ATTACH hitches during map loads & combat), cleanly joined on S_AsyncShutdown(). */
static CRITICAL_SECTION		sa_cs;
static CONDITION_VARIABLE	sa_cv_work;
static CONDITION_VARIABLE	sa_cv_idle;
static HANDLE				sa_worker_handle;
static qboolean				sa_sync_inited;
static int					sa_busy;
static int					sa_exit;
static int					sa_started;
#else
static _Atomic int	sa_running;
static _Atomic int	sa_active_threads;
static void			*sa_thread;
#endif

// loads the queued slots, in order, until there are none left
static void SA_Work (void)
{
	sa_slot_t	*sl;
	int			i;

	while ((i = atomic_load (&sa_loaded)) != atomic_load (&sa_head))
	{
		sl = &sa_slots[i & SA_MASK];
		sl->cache = NULL;
		sl->ld.loglen = 0;
		sl->ld.cachesize = 0;
		if (sl->load && !atomic_load (&sa_stop))
			sl->cache = S_LoadSoundThread (&sl->ld, sl->name, &sl->refused);
		atomic_store (&sa_loaded, i + 1);
	}
}

#ifdef _WIN32
static DWORD WINAPI SA_WorkerMain (LPVOID arg)
{
	(void)arg;
	sa_isloader = 1;

	EnterCriticalSection (&sa_cs);
	sa_started = 1;
	for (;;)
	{
		while (!sa_exit && atomic_load (&sa_loaded) == atomic_load (&sa_head))
		{
			sa_busy = 0;
			WakeAllConditionVariable (&sa_cv_idle);
			SleepConditionVariableCS (&sa_cv_work, &sa_cs, INFINITE);
		}
		if (sa_exit && atomic_load (&sa_loaded) == atomic_load (&sa_head))
		{
			sa_busy = 0;
			WakeAllConditionVariable (&sa_cv_idle);
			break;
		}
		sa_busy = 1;
		LeaveCriticalSection (&sa_cs);

		SA_Work ();

		EnterCriticalSection (&sa_cs);
	}
	LeaveCriticalSection (&sa_cs);
	return 0;
}

static qboolean SA_EnsureWorker (void)
{
	if (!sa_sync_inited)
	{
		InitializeCriticalSection (&sa_cs);
		InitializeConditionVariable (&sa_cv_work);
		InitializeConditionVariable (&sa_cv_idle);
		sa_busy = 0;
		sa_exit = 0;
		sa_started = 0;
		sa_sync_inited = true;
	}
	if (!sa_worker_handle)
	{
		sa_exit = 0;
		sa_busy = 0;
		sa_started = 0;
		sa_worker_handle = CreateThread (NULL, 0, SA_WorkerMain, NULL, 0, NULL);
		if (!sa_worker_handle)
			return false;
	}
	return true;
}
#else
static void SA_Thread (void *arg)
{
	int		idle;

	(void)arg;
	sa_isloader = 1;
	for (;;)
	{
		SA_Work ();
		atomic_store (&sa_running, 0);
		if (atomic_load (&sa_loaded) == atomic_load (&sa_head))
			break;
		idle = 0;
		if (!atomic_compare_exchange_strong (&sa_running, &idle, 1))
			break;
	}
	atomic_fetch_sub (&sa_active_threads, 1);
}
#endif

qboolean S_AsyncIsLoader (void)
{
	return sa_isloader;
}

// the codec ran out of memory in the loader thread: the main thread stops the game (S_AsyncUpdate); this thread waits for that
void S_AsyncFatal (const char *msg)
{
	strncpy (sa_fatalmsg, msg, sizeof(sa_fatalmsg) - 1);
	sa_fatalmsg[sizeof(sa_fatalmsg) - 1] = 0;
	atomic_store (&sa_fatal, 1);
#ifdef _WIN32
	if (sa_sync_inited)
	{
		EnterCriticalSection (&sa_cs);
		sa_busy = 0;
		WakeAllConditionVariable (&sa_cv_idle);
		LeaveCriticalSection (&sa_cs);
	}
#endif
	for (;;)
		Sys_SleepMs (1000);
}

/*
S_StartSound's sound is not loaded: queue it, as it is to start, for the loader thread. False: load it now, as ever (s_async
is off, the client is not in the game, a capture is being made (it starts every sound at the same time on every run), or the
sound was refused already). True: the sound is in the queue, or the queue was full and it is dropped.
*/
qboolean S_AsyncQueue (vec3_t origin, int entnum, int entchannel, sfx_t *sfx, float fvol, float attenuation, float timeofs)
{
	sa_slot_t	*sl;
	int			head, i;

	if (!s_async->value || cls.state != ca_active || s_capturing || sfx->kp_refused || atomic_load (&sa_fatal))
		return false;
	head = atomic_load (&sa_head);
	if (head - sa_done >= SA_SLOTS)
	{
		Com_DPrintf ("AsyncSound dropped: %s\n", sfx->name);
		return true;
	}
	sl = &sa_slots[head & SA_MASK];
	sl->sfx = sfx;
	strcpy (sl->name, sfx->name);
	sl->load = true;
	sl->play = true;
	for (i = sa_done; i != head; i++)
		if (sa_slots[i & SA_MASK].sfx == sfx)
			sl->load = false;
	sl->refused = false;
	sl->has_origin = origin != NULL;
	if (origin)
		VectorCopy (origin, sl->origin);
	sl->entnum = entnum;
	sl->entchannel = entchannel;
	sl->volume = fvol;
	sl->attenuation = attenuation;
	sl->timeofs = timeofs;
	sl->delayed = timeofs > 0;
	if (sl->delayed)
		sl->due = paintedtime + (int)(timeofs * dma.speed);
	sl->cache = NULL;
	atomic_store (&sa_head, head + 1);
#ifdef _WIN32
	if (SA_EnsureWorker ())
	{
		EnterCriticalSection (&sa_cs);
		sa_busy = 1;
		WakeConditionVariable (&sa_cv_work);
		LeaveCriticalSection (&sa_cs);
	}
	else
	{
		SA_Work ();		// no thread to be had: load synchronously
	}
#else
	{
		int idle = 0;
		if (atomic_compare_exchange_strong (&sa_running, &idle, 1))
		{
			if (sa_thread)
				Sys_ThreadRelease (sa_thread);
			atomic_fetch_add (&sa_active_threads, 1);
			sa_thread = Sys_ThreadStart (SA_Thread, NULL);
			if (!sa_thread)
			{
				atomic_fetch_sub (&sa_active_threads, 1);
				SA_Work ();
				atomic_store (&sa_running, 0);
			}
		}
	}
#endif
	return true;
}

/*
Queues an unloaded sound (such as a looping entity sound in S_AddLoopSounds) for
background loading without triggering a one-shot S_StartSound on completion.
Returns true if queued or already in flight; false if async loading is unavailable.
*/
qboolean S_AsyncQueueLoad (sfx_t *sfx)
{
	sa_slot_t	*sl;
	int			head, i;

	if (!s_async || !s_async->value || cls.state != ca_active || s_capturing || !sfx || sfx->kp_refused || atomic_load (&sa_fatal))
		return false;
	head = atomic_load (&sa_head);
	for (i = sa_done; i != head; i++)
	{
		if (sa_slots[i & SA_MASK].sfx == sfx)
			return true;	// already queued or loading
	}
	if (head - sa_done >= SA_SLOTS)
		return true;		// queue full; retry next frame rather than stalling main thread
	sl = &sa_slots[head & SA_MASK];
	sl->sfx = sfx;
	strcpy (sl->name, sfx->name);
	sl->load = true;
	sl->play = false;
	sl->refused = false;
	sl->has_origin = false;
	sl->delayed = false;
	sl->cache = NULL;
	atomic_store (&sa_head, head + 1);
#ifdef _WIN32
	if (SA_EnsureWorker ())
	{
		EnterCriticalSection (&sa_cs);
		sa_busy = 1;
		WakeConditionVariable (&sa_cv_work);
		LeaveCriticalSection (&sa_cs);
	}
	else
	{
		SA_Work ();
	}
#else
	{
		int idle = 0;
		if (atomic_compare_exchange_strong (&sa_running, &idle, 1))
		{
			if (sa_thread)
				Sys_ThreadRelease (sa_thread);
			atomic_fetch_add (&sa_active_threads, 1);
			sa_thread = Sys_ThreadStart (SA_Thread, NULL);
			if (!sa_thread)
			{
				atomic_fetch_sub (&sa_active_threads, 1);
				SA_Work ();
				atomic_store (&sa_running, 0);
			}
		}
	}
#endif
	return true;
}

/* Pre-start the persistent Win32 async sound worker during S_Init so its
 * CreateThread / DLL_THREAD_ATTACH (notably nvoglv32.dll under the loader lock)
 * finishes at startup rather than stalling the first gunshot mid-match by ~100 ms. */
void S_AsyncInit (void)
{
#ifdef _WIN32
	if (s_async && s_async->value && SA_EnsureWorker ())
	{
		int tries = 0;
		EnterCriticalSection (&sa_cs);
		while (!sa_started && !sa_exit && tries++ < 500)
			SleepConditionVariableCS (&sa_cv_idle, &sa_cs, 10);
		LeaveCriticalSection (&sa_cs);
	}
#endif
}

/*
S_Update: the queued sounds the loader thread has gone through are put in the zone and started, with what they were
started with; a delayed one with the time it has left. One that did not load is dropped.
*/
void S_AsyncUpdate (void)
{
	sa_slot_t	*sl;
	float		timeofs;

	if (atomic_load (&sa_fatal))
		Com_Error (ERR_FATAL, "%s", sa_fatalmsg);
	while (sa_done != atomic_load (&sa_loaded))
	{
		sl = &sa_slots[sa_done++ & SA_MASK];
		if (sl->load)
		{
			S_LoadSoundDone (sl->sfx, sl->cache, sl->refused, &sl->ld);
			if (!sl->play && !sl->sfx->cache)
				sl->sfx->kp_refused = true;	// absent looping sound: don't re-queue every frame
		}
		sl->cache = NULL;
		if (!sl->play || !sl->sfx->cache)
			continue;
		timeofs = sl->timeofs;
		if (sl->delayed)
		{
			timeofs = (float)(sl->due - paintedtime) / dma.speed;
			if (timeofs < 0)
				timeofs = 0;
		}
		S_StartSound (sl->has_origin ? sl->origin : NULL, sl->entnum, sl->entchannel, sl->sfx, sl->volume, sl->attenuation, timeofs);
	}
}

// waits until the loader thread has gone through the queue and parked idle (the sounds stay queued for S_Update)
void S_AsyncWait (void)
{
	if (sa_isloader)
		return;
#ifdef _WIN32
	if (!sa_worker_handle || !sa_sync_inited)
		return;
	EnterCriticalSection (&sa_cs);
	while (!atomic_load (&sa_fatal)
		&& (sa_busy || atomic_load (&sa_loaded) != atomic_load (&sa_head)))
	{
		SleepConditionVariableCS (&sa_cv_idle, &sa_cs, 10);
	}
	LeaveCriticalSection (&sa_cs);
#else
	while (!atomic_load (&sa_fatal)
		&& (atomic_load (&sa_loaded) != atomic_load (&sa_head)
			|| atomic_load (&sa_running) != 0
			|| atomic_load (&sa_active_threads) != 0))
	{
		Sys_SleepMs (1);
	}
#endif
}

// drops the sounds in the queue: the thread leaves the loads that remain, and what it has loaded is freed
void S_AsyncFlush (void)
{
#ifdef _WIN32
	if (atomic_load (&sa_loaded) == atomic_load (&sa_head)
		&& sa_done == atomic_load (&sa_head)
		&& (!sa_worker_handle || !sa_sync_inited))
		return;
#else
	if (atomic_load (&sa_loaded) == atomic_load (&sa_head)
		&& sa_done == atomic_load (&sa_head)
		&& atomic_load (&sa_running) == 0
		&& atomic_load (&sa_active_threads) == 0)
		return;
#endif
	atomic_store (&sa_stop, 1);
	S_AsyncWait ();
	atomic_store (&sa_stop, 0);
	if (atomic_load (&sa_fatal))
		return;
	for (; sa_done != atomic_load (&sa_head); sa_done++)
	{
		free (sa_slots[sa_done & SA_MASK].cache);
		sa_slots[sa_done & SA_MASK].cache = NULL;
	}
}

// cleanly signals, joins, and releases the persistent loader thread (S_Shutdown / snd_restart)
void S_AsyncShutdown (void)
{
	S_AsyncFlush ();
#ifdef _WIN32
	if (sa_worker_handle)
	{
		if (!atomic_load (&sa_fatal) && sa_sync_inited)
		{
			EnterCriticalSection (&sa_cs);
			sa_exit = 1;
			WakeAllConditionVariable (&sa_cv_work);
			LeaveCriticalSection (&sa_cs);
			WaitForSingleObject (sa_worker_handle, 5000);
		}
		CloseHandle (sa_worker_handle);
		sa_worker_handle = NULL;
	}
	if (sa_sync_inited && !atomic_load (&sa_fatal))
	{
		DeleteCriticalSection (&sa_cs);
		sa_sync_inited = false;
	}
	atomic_store (&sa_head, 0);
	atomic_store (&sa_loaded, 0);
	sa_done = 0;
	sa_busy = 0;
	sa_exit = 0;
	sa_started = 0;
#else
	if (sa_thread)
		Sys_ThreadRelease (sa_thread);
	sa_thread = NULL;
#endif
}
