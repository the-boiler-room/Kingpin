/*
Copyright (C) 2026 The kp-engine contributors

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
 * cl_master.c: fetches the live server list from the master server in a background thread.
 *
 * Behaviour source: the community patch's user-facing readme ("Internet server browsing": a live list from the master server, a copy in
 * SERVERS.TXT) and the master's replies observed on the wire on 2026-12-03 (see cl_srvlist.h and the "Online play" page of kp-docs). The protocol is the
 * public GameSpy list protocol; the game key below is the one in Luigi Auriemma's public gslist.cfg (entry "kingpin"). Nothing here was taken from
 * the patch's code.
 *
 * The thread only does the network exchange and never touches engine state; the engine polls CL_MasterResult from its frame.
 */
#include <windows.h>
#include <winsock.h>
#include <stdio.h>
#include <string.h>
#include "cl_srvlist.h"
#include "cl_master.h"

#define MASTER_GAMENAME		"kingpin"
#define MASTER_GAMEKEY		"QFWxY2"		// public GameSpy key of the game "kingpin" (gslist.cfg)
#define MASTER_GAMEVER		"1.21"
#define MASTER_CONNECT_MS	6000
#define MASTER_GREETING_MS	6000
#define MASTER_TOTAL_MS		12000			// from the start of the exchange to the end of the reply

static volatile LONG	m_state;				// 0 idle, 1 running, 2 finished (data), 3 failed (error)
static char				m_spec[96];
static char				m_error[200];
static char				m_data[SRVL_MASTER_MAXREPLY + 1];
static int				m_len;
static HANDLE			m_thread;

static void Fail (const char *what)
{
	_snprintf (m_error, sizeof(m_error), "%s", what);
	m_error[sizeof(m_error) - 1] = 0;
	InterlockedExchange (&m_state, 3);
}

// waits until s is readable (1), the time is up (0) or an error happened (-1)
static int WaitRead (SOCKET s, int ms)
{
	fd_set			rd;
	struct timeval	tv;
	int				r;

	FD_ZERO (&rd);
	FD_SET (s, &rd);
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	r = select (0, &rd, NULL, NULL, &tv);
	return r > 0 ? 1 : (r == 0 ? 0 : -1);
}

static int SendAll (SOCKET s, const char *data, int len)
{
	int		sent = 0;

	while (sent < len)
	{
		int		r = send (s, data + sent, len - sent, 0);

		if (r <= 0)
			return 0;
		sent += r;
	}
	return 1;
}

static DWORD WINAPI MasterThread (LPVOID arg)
{
	char			host[96], challenge[16], validate[40], hello[256], query[128], greeting[256];
	int				port, glen = 0, r, i;
	struct hostent	*he;
	struct sockaddr_in	sa;
	SOCKET			s;
	u_long			nb = 1, blocking = 0;
	DWORD			t0;

	(void)arg;
	if (!SRVL_SplitHostPort (m_spec, host, sizeof(host), &port, SRVL_MASTER_PORT))
	{
		Fail ("cl_master is not host or host:port");
		return 0;
	}
	he = gethostbyname (host);
	if (!he || he->h_addrtype != AF_INET || !he->h_addr_list[0])
	{
		Fail ("cannot resolve the master's name");
		return 0;
	}
	s = socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
	{
		Fail ("cannot open a TCP socket");
		return 0;
	}
	memset (&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons ((unsigned short)port);
	memcpy (&sa.sin_addr, he->h_addr_list[0], 4);

	ioctlsocket (s, FIONBIO, &nb);
	if (connect (s, (struct sockaddr *)&sa, sizeof(sa)) == SOCKET_ERROR)
	{
		fd_set			wr, ex;
		struct timeval	tv;

		if (WSAGetLastError () != WSAEWOULDBLOCK)
		{
			closesocket (s);
			Fail ("cannot connect to the master");
			return 0;
		}
		FD_ZERO (&wr);
		FD_ZERO (&ex);
		FD_SET (s, &wr);
		FD_SET (s, &ex);
		tv.tv_sec = MASTER_CONNECT_MS / 1000;
		tv.tv_usec = 0;
		r = select (0, NULL, &wr, &ex, &tv);
		if (r <= 0 || !FD_ISSET (s, &wr))
		{
			closesocket (s);
			Fail (r == 0 ? "the master did not answer (connect timed out)" : "cannot connect to the master");
			return 0;
		}
	}
	ioctlsocket (s, FIONBIO, &blocking);
	t0 = GetTickCount ();

	// the master speaks first: "\basic\\secure\<challenge>"
	challenge[0] = 0;
	while (glen < (int)sizeof(greeting) - 1)
	{
		r = WaitRead (s, MASTER_GREETING_MS);
		if (r <= 0)
			break;
		r = recv (s, greeting + glen, sizeof(greeting) - 1 - glen, 0);
		if (r <= 0)
			break;
		glen += r;
		if (SRVL_MasterChallenge (greeting, glen, challenge, sizeof(challenge)))
			break;
	}
	if (!challenge[0])
	{
		closesocket (s);
		Fail (glen ? "the master's greeting has no challenge (unknown protocol)" : "the master sent no greeting");
		return 0;
	}
	if (!SRVL_GSSecKey (validate, sizeof(validate), challenge, MASTER_GAMEKEY))
	{
		closesocket (s);
		Fail ("cannot answer the master's challenge");
		return 0;
	}
	r = SRVL_MasterHello (hello, sizeof(hello), MASTER_GAMENAME, MASTER_GAMEVER, validate);
	i = SRVL_MasterListQuery (query, sizeof(query), MASTER_GAMENAME);
	if (r < 0 || i < 0 || !SendAll (s, hello, r) || !SendAll (s, query, i))
	{
		closesocket (s);
		Fail ("cannot send the list request to the master");
		return 0;
	}

	m_len = 0;
	for (;;)
	{
		int		left = MASTER_TOTAL_MS - (int)(GetTickCount () - t0);

		if (left <= 0 || m_len >= SRVL_MASTER_MAXREPLY)
			break;
		r = WaitRead (s, left);
		if (r <= 0)
			break;
		r = recv (s, m_data + m_len, SRVL_MASTER_MAXREPLY - m_len, 0);
		if (r <= 0)
			break;				// closed by the master: the end of the reply
		m_len += r;
		m_data[m_len] = 0;
		if (m_len >= 7 && strstr (m_data, "\\final\\"))
			break;
	}
	closesocket (s);
	m_data[m_len] = 0;
	if (m_len == 0)
	{
		Fail ("the master closed the connection without a list (its validation may have refused this client)");
		return 0;
	}
	InterlockedExchange (&m_state, 2);
	return 0;
}

int CL_MasterStart (const char *spec)
{
	DWORD	id;

	if (m_state == 1)
		return 0;
	if (m_thread)
	{
		CloseHandle (m_thread);
		m_thread = NULL;
	}
	_snprintf (m_spec, sizeof(m_spec), "%s", spec);
	m_spec[sizeof(m_spec) - 1] = 0;
	m_error[0] = 0;
	m_len = 0;
	InterlockedExchange (&m_state, 1);
	m_thread = CreateThread (NULL, 0, MasterThread, NULL, 0, &id);
	if (!m_thread)
	{
		Fail ("cannot start the master query thread");
		return 1;
	}
	return 1;
}

int CL_MasterResult (const char **data, int *len, char *err, int errsize)
{
	LONG	st = m_state;

	if (st == 2)
	{
		*data = m_data;
		*len = m_len;
		return 1;
	}
	if (st == 3)
	{
		_snprintf (err, errsize, "%s", m_error);
		err[errsize - 1] = 0;
		InterlockedExchange (&m_state, 0);
		return -1;
	}
	return 0;
}

void CL_MasterDone (void)
{
	InterlockedExchange (&m_state, 0);
}
