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
 * cl_sys.h: the operating system services the client asks the platform layer for (win32/ on Windows, unix/ and sdl/
 * elsewhere). The client calls these instead of the system's own interfaces, so it compiles on any platform that
 * provides them. No engine
 * types here: cl_master.c includes this without the rest of the engine, so a tool can link it on its own.
 */
#ifndef CL_SYS_H
#define CL_SYS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// win32/sys_win.c, unix/sys_unix.c

double	Sys_MicroSeconds (void);		// the performance counter, in microseconds
uint64_t	Sys_PhysicalMemory (void);		// the machine's physical memory in bytes
int		Sys_ParentalLock (char *password, int size);	// 1: the installer's parental lock is on; its password is copied
void	Sys_Setenv (const char *name, const char *value);	// sets the environment variable name to a copy of value
// what the platform's frame loop tells the client (cl_main.c reads them)
extern int		Sys_FramePaced;			// set by the frame loop while it paces frames itself; CL_Frame then skips its own fps throttles
extern double	sys_frame_exact_ms;		// the time of this pass of the frame loop from the performance counter (the engine's own time is whole milliseconds)
// the frame trace's inputs from the frame loop
extern double	cl_lag_msg_ms, cl_lag_late_ms;
extern int		cl_lag_waited;
extern double	cl_lag_loop_us[4];		// this pass of the frame loop, in microseconds: its top, the message pump's start and end, the end of the wait for the frame's time

// win32/vid_dll.c, sdl/vid_sdl.c

int		Sys_NumLockOn (void);			// 1: NumLock is on, so the keypad types digits (not cursor movement)

// win32/q_shwin.c, unix/q_shunix.c

int		Sys_TruncateFile (FILE *f, long length);	// cuts f's file to length bytes; 0 on success (flush f first)

// win32/sys_tcp.c, unix/sys_tcp.c: the threads of the master server query (cl_master.c) and of the sound loader
// (snd_async.c), and the master's TCP connection. These may be called from any thread; they touch no engine state.

typedef void	(*sys_threadfunc_t) (void *arg);
void	*Sys_ThreadStart (sys_threadfunc_t func, void *arg);	// runs func (arg) in a new thread; NULL if none started
void	Sys_ThreadRelease (void *thread);	// lets go of a thread from Sys_ThreadStart (it may still be running)
unsigned	Sys_TickMs (void);			// a millisecond clock (wraps; use differences only)
void	Sys_SleepMs (int ms);			// the calling thread sleeps for about ms milliseconds

typedef intptr_t	sys_socket_t;
#define SYS_NO_SOCKET		((sys_socket_t)-1)

// the results of Sys_TcpConnect
#define SYS_TCP_OK			0
#define SYS_TCP_NOHOST		1			// the name does not resolve to an IPv4 address
#define SYS_TCP_NOSOCKET	2			// no socket could be opened
#define SYS_TCP_FAILED		3			// the connection was refused or failed
#define SYS_TCP_TIMEOUT		4			// no answer within the time given

int		Sys_TcpConnect (const char *host, int port, int timeout_ms, sys_socket_t *s);	// a blocking socket in *s on SYS_TCP_OK
int		Sys_TcpWaitRead (sys_socket_t s, int ms);	// 1: data (or the end) can be read, 0: the time is up, -1: error
int		Sys_TcpSend (sys_socket_t s, const char *data, int len);	// the bytes sent; <= 0 on error
int		Sys_TcpRecv (sys_socket_t s, char *buf, int len);	// the bytes read; 0 when the peer closed, < 0 on error
void	Sys_TcpClose (sys_socket_t s);

#endif
