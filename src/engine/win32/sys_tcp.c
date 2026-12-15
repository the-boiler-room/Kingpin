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
 * sys_tcp.c: Windows side of the client's background threads and TCP connection (client/cl_sys.h), used by the master
 * server query (client/cl_master.c) and the sound loader (client/snd_async.c). Uses no engine state, so it links into a
 * tool beside cl_master.c on its own.
 * Winsock is started by the network layer (net_wins.c) before the client can ask for a list.
 */
#include <windows.h>
#include <winsock.h>
#include <stdlib.h>
#include <string.h>
#include "../client/cl_sys.h"

typedef struct
{
	sys_threadfunc_t	func;
	void				*arg;
} threadstart_t;

static DWORD WINAPI ThreadMain (LPVOID p)
{
	threadstart_t	ts = *(threadstart_t *)p;

	free (p);
	ts.func (ts.arg);
	return 0;
}

void *Sys_ThreadStart (sys_threadfunc_t func, void *arg)
{
	threadstart_t	*ts;
	HANDLE			h;
	DWORD			id;

	ts = malloc (sizeof(*ts));
	if (!ts)
		return NULL;
	ts->func = func;
	ts->arg = arg;
	h = CreateThread (NULL, 0, ThreadMain, ts, 0, &id);
	if (!h)
		free (ts);
	return h;
}

void Sys_ThreadRelease (void *thread)
{
	CloseHandle (thread);
}

unsigned Sys_TickMs (void)
{
	return GetTickCount ();
}

void Sys_SleepMs (int ms)
{
	Sleep (ms);
}

int Sys_TcpConnect (const char *host, int port, int timeout_ms, sys_socket_t *out)
{
	struct hostent		*he;
	struct sockaddr_in	sa;
	SOCKET				s;
	u_long				nb = 1, blocking = 0;
	int					r;

	*out = SYS_NO_SOCKET;
	he = gethostbyname (host);
	if (!he || he->h_addrtype != AF_INET || !he->h_addr_list[0])
		return SYS_TCP_NOHOST;
	s = socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
		return SYS_TCP_NOSOCKET;
	memset (&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons ((unsigned short)port);
	memcpy (&sa.sin_addr, he->h_addr_list[0], 4);

	// connect without blocking, to wait at most timeout_ms (whole seconds) for the answer
	ioctlsocket (s, FIONBIO, &nb);
	if (connect (s, (struct sockaddr *)&sa, sizeof(sa)) == SOCKET_ERROR)
	{
		fd_set			wr, ex;
		struct timeval	tv;

		if (WSAGetLastError () != WSAEWOULDBLOCK)
		{
			closesocket (s);
			return SYS_TCP_FAILED;
		}
		FD_ZERO (&wr);
		FD_ZERO (&ex);
		FD_SET (s, &wr);
		FD_SET (s, &ex);
		tv.tv_sec = timeout_ms / 1000;
		tv.tv_usec = 0;
		r = select (0, NULL, &wr, &ex, &tv);
		if (r <= 0 || !FD_ISSET (s, &wr))
		{
			closesocket (s);
			return r == 0 ? SYS_TCP_TIMEOUT : SYS_TCP_FAILED;
		}
	}
	ioctlsocket (s, FIONBIO, &blocking);
	*out = (sys_socket_t)s;
	return SYS_TCP_OK;
}

int Sys_TcpWaitRead (sys_socket_t s, int ms)
{
	fd_set			rd;
	struct timeval	tv;
	int				r;

	FD_ZERO (&rd);
	FD_SET ((SOCKET)s, &rd);
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	r = select (0, &rd, NULL, NULL, &tv);
	return r > 0 ? 1 : (r == 0 ? 0 : -1);
}

int Sys_TcpSend (sys_socket_t s, const char *data, int len)
{
	return send ((SOCKET)s, data, len, 0);
}

int Sys_TcpRecv (sys_socket_t s, char *buf, int len)
{
	return recv ((SOCKET)s, buf, len, 0);
}

void Sys_TcpClose (sys_socket_t s)
{
	closesocket ((SOCKET)s);
}
