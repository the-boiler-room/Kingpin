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

#define SA_SLOTS	32		// as the community patch
#define SA_MASK		(SA_SLOTS - 1)

typedef struct
{
	sfx_t		*sfx;			// the main thread's: the loader thread only reads name
	char		name[MAX_QPATH];
	qboolean	load;			// false: an earlier slot loads this sound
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
static _Atomic int	sa_running;		// 1: the loader thread runs, or is being started
static _Atomic int	sa_active_threads;	// E-11: number of SA_Thread invocations still executing
static _Atomic int	sa_stop;		// 1: the loader thread leaves the loads that remain (S_AsyncFlush)
static _Atomic int	sa_fatal;		// 1: the codec could not go on in the loader thread (sa_fatalmsg)
static char			sa_fatalmsg[256];
static void			*sa_thread;
static _Thread_local int	sa_isloader;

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
			break;			// a slot came in and S_AsyncQueue started a new thread for it
	}
	atomic_fetch_sub (&sa_active_threads, 1);
}

qboolean S_AsyncIsLoader (void)
{
	return sa_isloader;
}

// the codec ran out of memory in the loader thread: the main thread stops the game (S_AsyncUpdate); this thread waits for that
void S_AsyncFatal (const char *msg)
{
	strncpy (sa_fatalmsg, msg, sizeof(sa_fatalmsg) - 1);
	atomic_store (&sa_fatal, 1);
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
	int			head, i, idle = 0;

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
	if (atomic_compare_exchange_strong (&sa_running, &idle, 1))
	{
		if (sa_thread)
			Sys_ThreadRelease (sa_thread);
		atomic_fetch_add (&sa_active_threads, 1);
		sa_thread = Sys_ThreadStart (SA_Thread, NULL);
		if (!sa_thread)
		{
			atomic_fetch_sub (&sa_active_threads, 1);
			SA_Work ();			// no thread to be had: this one is loaded here
			atomic_store (&sa_running, 0);
		}
	}
	return true;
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
			S_LoadSoundDone (sl->sfx, sl->cache, sl->refused, &sl->ld);
		sl->cache = NULL;
		if (!sl->sfx->cache)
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

// waits until the loader thread has gone through the queue and fully exited (the sounds stay queued for S_Update)
void S_AsyncWait (void)
{
	if (sa_isloader)
		return;
	while (!atomic_load (&sa_fatal)
		&& (atomic_load (&sa_loaded) != atomic_load (&sa_head)
			|| atomic_load (&sa_running) != 0
			|| atomic_load (&sa_active_threads) != 0))
	{
		Sys_SleepMs (1);
	}
}

// drops the sounds in the queue: the thread leaves the loads that remain, and what it has loaded is freed
void S_AsyncFlush (void)
{
	if (atomic_load (&sa_loaded) == atomic_load (&sa_head)
		&& sa_done == atomic_load (&sa_head)
		&& atomic_load (&sa_running) == 0
		&& atomic_load (&sa_active_threads) == 0)
		return;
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

// lets go of the loader thread's handle (S_Shutdown, after draining any live loader thread)
void S_AsyncShutdown (void)
{
	S_AsyncFlush ();
	if (sa_thread)
		Sys_ThreadRelease (sa_thread);
	sa_thread = NULL;
}
