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
gl_imgasync.c: r_async, decoding images on a persistent background loader thread.

Except while the renderer initializes or a map registers, a .tga that GL_FindImage is asked for (a skin, a model's
materials, a sprite frame, an effect, sky or environment texture; not a picture) is not decoded in the game frame.
The call returns the image at once, with the missing-texture picture in it and the size the file reports
(image_t.pending), and the persistent loader thread decodes the file bytes (a PNG, JPEG or TGA, including the hires/
overlay). R_BeginFrame uploads what the thread has finished; until then the image draws as the missing-texture picture.

KPX hardening over per-burst thread spawning:
A single persistent background thread is pre-started once during GL_ImageAsyncInit (in GL_InitImages, before gameplay)
and parked on a condition variable when idle, rather than calling CreateThread() mid-match. On NVIDIA Windows drivers
(nvoglv32.dll), mid-gameplay CreateThread() triggers DLL_THREAD_ATTACH under the Windows PEB loader lock and can stall
active OpenGL frames for 50-150 ms. Keeping one persistent below-normal-priority worker eliminates that stall class
while consuming zero CPU when idle.

What the loader thread may touch: only the job slot it is decoding, malloc/free, and its own stack. The main thread
reads all file bytes via ri.FS_LoadFile before submitting, owns all OpenGL/cvar/image_t state, and calls
GL_ImageAsyncFlush before freeing images or switching maps/mods.
*/
#include <stdatomic.h>
#ifndef _WIN32
#include <pthread.h>
#endif
#include "gl_local.h"
#include "gl_imgasync.h"

#define	GA_SLOTS	16
#define	GA_MASK		(GA_SLOTS - 1)

cvar_t	*r_async;

static gl_imgjob_t		ga_jobs[GA_SLOTS];
static unsigned			ga_head;				// next slot the main thread will submit (protected by ga_lock on write)
static unsigned			ga_worker_idx;			// next slot the worker thread will decode (protected by ga_lock)
static _Atomic unsigned	ga_loaded;				// slots finished by the worker thread (acquire/release fast path for Update)
static unsigned			ga_done;				// slots taken back by the main thread (main thread only)
static int				ga_worker_busy;			// 1 while worker is inside GL_ImageJobRun (protected by ga_lock)
static int				ga_stop;				// 1 when shutting down (protected by ga_lock)
static qboolean			ga_registering = true;	// true while renderer starts or a map registers: images load synchronously

#ifdef _WIN32
static CRITICAL_SECTION		ga_lock;
static CONDITION_VARIABLE	ga_cv_work;
static CONDITION_VARIABLE	ga_cv_idle;
static int					ga_sync_init;
static HANDLE				ga_thread;

static DWORD WINAPI GA_ThreadMain (LPVOID unused)
{
	(void)unused;
	for (;;)
	{
		unsigned	idx;

		EnterCriticalSection (&ga_lock);
		while (ga_worker_idx == ga_head && !ga_stop)
		{
			ga_worker_busy = 0;
			WakeAllConditionVariable (&ga_cv_idle);
			SleepConditionVariableCS (&ga_cv_work, &ga_lock, INFINITE);
		}
		if (ga_stop && ga_worker_idx == ga_head)
		{
			ga_worker_busy = 0;
			WakeAllConditionVariable (&ga_cv_idle);
			LeaveCriticalSection (&ga_lock);
			return 0;
		}
		idx = ga_worker_idx;
		ga_worker_busy = 1;
		LeaveCriticalSection (&ga_lock);

		GL_ImageJobRun (&ga_jobs[idx & GA_MASK]);

		EnterCriticalSection (&ga_lock);
		ga_worker_idx = idx + 1u;
		atomic_store_explicit (&ga_loaded, ga_worker_idx, memory_order_release);
		if (ga_worker_idx == ga_head)
		{
			ga_worker_busy = 0;
			WakeAllConditionVariable (&ga_cv_idle);
		}
		LeaveCriticalSection (&ga_lock);
	}
}
#else
static pthread_mutex_t	ga_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t	ga_cv_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t	ga_cv_idle = PTHREAD_COND_INITIALIZER;
static int				ga_thread_alive;
static pthread_t		ga_thread;

static void *GA_ThreadMain (void *unused)
{
	(void)unused;
	for (;;)
	{
		unsigned	idx;

		pthread_mutex_lock (&ga_lock);
		while (ga_worker_idx == ga_head && !ga_stop)
		{
			ga_worker_busy = 0;
			pthread_cond_broadcast (&ga_cv_idle);
			pthread_cond_wait (&ga_cv_work, &ga_lock);
		}
		if (ga_stop && ga_worker_idx == ga_head)
		{
			ga_worker_busy = 0;
			pthread_cond_broadcast (&ga_cv_idle);
			pthread_mutex_unlock (&ga_lock);
			return NULL;
		}
		idx = ga_worker_idx;
		ga_worker_busy = 1;
		pthread_mutex_unlock (&ga_lock);

		GL_ImageJobRun (&ga_jobs[idx & GA_MASK]);

		pthread_mutex_lock (&ga_lock);
		ga_worker_idx = idx + 1u;
		atomic_store_explicit (&ga_loaded, ga_worker_idx, memory_order_release);
		if (ga_worker_idx == ga_head)
		{
			ga_worker_busy = 0;
			pthread_cond_broadcast (&ga_cv_idle);
		}
		pthread_mutex_unlock (&ga_lock);
	}
}
#endif

static qboolean GA_HasWorker (void)
{
#ifdef _WIN32
	return ga_thread != NULL;
#else
	return ga_thread_alive != 0;
#endif
}

// Starts the single persistent loader thread once during GL_InitImages
void GL_ImageAsyncInit (void)
{
	ga_registering = true;
	if (GA_HasWorker ())
		return;

	ga_head = 0;
	ga_worker_idx = 0;
	ga_done = 0;
	ga_worker_busy = 0;
	ga_stop = 0;
	atomic_store_explicit (&ga_loaded, 0u, memory_order_relaxed);
	memset (ga_jobs, 0, sizeof(ga_jobs));

#ifdef _WIN32
	if (!ga_sync_init)
	{
		InitializeCriticalSection (&ga_lock);
		InitializeConditionVariable (&ga_cv_work);
		InitializeConditionVariable (&ga_cv_idle);
		ga_sync_init = 1;
	}
	ga_thread = CreateThread (NULL, 0, GA_ThreadMain, NULL, 0, NULL);
	if (ga_thread)
		SetThreadPriority (ga_thread, THREAD_PRIORITY_BELOW_NORMAL);
#else
	if (pthread_create (&ga_thread, NULL, GA_ThreadMain, NULL) == 0)
		ga_thread_alive = 1;
#endif
}

// GL_InitImages and R_BeginRegistration (true), the end of R_Init and of R_EndRegistration (false)
void GL_ImageAsyncRegistering (qboolean on)
{
	ga_registering = on;
}

// is an image to be loaded on the thread? Not while the renderer starts or a map registers
qboolean GL_ImageAsyncWanted (void)
{
	return r_async && r_async->value && !ga_registering;
}

// a free slot to fill in for a request, NULL when the queue is full (after taking back what the thread has finished)
gl_imgjob_t *GL_ImageAsyncSlot (void)
{
	gl_imgjob_t	*job;

	if ((unsigned)(ga_head - ga_done) >= GA_SLOTS)
		GL_ImageAsyncUpdate ();
	if ((unsigned)(ga_head - ga_done) >= GA_SLOTS)
		return NULL;
	job = &ga_jobs[ga_head & GA_MASK];
	GL_ImageJobFree (job);			// frees buffers of a prior slot that longjmp'd before finishing or submitting
	memset (job, 0, sizeof(*job));
	return job;
}

// the slot GL_ImageAsyncSlot gave is filled in: wake the persistent loader thread
void GL_ImageAsyncSubmit (void)
{
	if (GA_HasWorker ())
	{
#ifdef _WIN32
		EnterCriticalSection (&ga_lock);
		ga_head++;
		WakeConditionVariable (&ga_cv_work);
		LeaveCriticalSection (&ga_lock);
#else
		pthread_mutex_lock (&ga_lock);
		ga_head++;
		pthread_cond_signal (&ga_cv_work);
		pthread_mutex_unlock (&ga_lock);
#endif
	}
	else
	{
		// fallback when no worker thread could be created: decode synchronously
		unsigned	idx = ga_head;

		GL_ImageJobRun (&ga_jobs[idx & GA_MASK]);
		ga_head = idx + 1u;
		ga_worker_idx = ga_head;
		atomic_store_explicit (&ga_loaded, ga_head, memory_order_release);
	}
}

// uploads the images the thread has finished (R_BeginFrame): lock-free single atomic load when idle
void GL_ImageAsyncUpdate (void)
{
	unsigned	loaded = atomic_load_explicit (&ga_loaded, memory_order_acquire);

	while (ga_done != loaded)
	{
		unsigned	idx = ga_done++;

		GL_ImageJobDone (&ga_jobs[idx & GA_MASK]);
		loaded = atomic_load_explicit (&ga_loaded, memory_order_acquire);
	}
}

/*
Waits for the persistent loader thread to finish every queued job (without tearing down the thread), then uploads
what it loaded (upload = true) or drops it (upload = false). Called before images are freed (GL_FreeUnusedImages,
GL_FreeImages), at map registration start, and during shutdown.
*/
void GL_ImageAsyncFlush (qboolean upload)
{
	if (GA_HasWorker ())
	{
#ifdef _WIN32
		EnterCriticalSection (&ga_lock);
		while (ga_worker_idx != ga_head || ga_worker_busy)
			SleepConditionVariableCS (&ga_cv_idle, &ga_lock, INFINITE);
		LeaveCriticalSection (&ga_lock);
#else
		pthread_mutex_lock (&ga_lock);
		while (ga_worker_idx != ga_head || ga_worker_busy)
			pthread_cond_wait (&ga_cv_idle, &ga_lock);
		pthread_mutex_unlock (&ga_lock);
#endif
	}
	while (ga_done != ga_head)
	{
		unsigned	idx = ga_done++;

		if (upload)
			GL_ImageJobDone (&ga_jobs[idx & GA_MASK]);
		else
			GL_ImageJobDiscard (&ga_jobs[idx & GA_MASK]);
	}
	if (!upload)
	{
		int	i;

		// Worker is idle: sweep every slot so a prior ERR_DROP longjmp inside GL_ImageJobDone
		// cannot leave leaked pixel buffers or stuck pending flags behind.
		for (i = 0 ; i < GA_SLOTS ; i++)
			GL_ImageJobDiscard (&ga_jobs[i]);
	}
}

// Drains, stops, and joins the persistent loader thread (GL_ShutdownImages)
void GL_ImageAsyncShutdown (void)
{
	int		i;

	ga_registering = true;
	GL_ImageAsyncFlush (false);

	if (GA_HasWorker ())
	{
#ifdef _WIN32
		EnterCriticalSection (&ga_lock);
		ga_stop = 1;
		WakeAllConditionVariable (&ga_cv_work);
		LeaveCriticalSection (&ga_lock);
		WaitForSingleObject (ga_thread, INFINITE);
		CloseHandle (ga_thread);
		ga_thread = NULL;
#else
		pthread_mutex_lock (&ga_lock);
		ga_stop = 1;
		pthread_cond_broadcast (&ga_cv_work);
		pthread_mutex_unlock (&ga_lock);
		pthread_join (ga_thread, NULL);
		ga_thread_alive = 0;
#endif
	}

	for (i = 0; i < GA_SLOTS; i++)
		GL_ImageJobFree (&ga_jobs[i]);
	memset (ga_jobs, 0, sizeof(ga_jobs));
	ga_head = 0;
	ga_worker_idx = 0;
	ga_done = 0;
	ga_worker_busy = 0;
	ga_stop = 0;
	atomic_store_explicit (&ga_loaded, 0u, memory_order_relaxed);
}
