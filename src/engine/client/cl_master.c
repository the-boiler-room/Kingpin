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
 * cl_master.c: fetches the live server list from the master server in a background thread.
 *
 * Behaviour source: the community patch's user-facing readme ("Internet server browsing": a live list from the master server, a copy in
 * SERVERS.TXT) and the master's replies observed on the wire on 2026-12-03 (see cl_srvlist.h and the "Online play" page of kp-docs). The protocol is the
 * public GameSpy list protocol; the game key below is the one in Luigi Auriemma's public gslist.cfg (entry "kingpin"). Nothing here was taken from
 * the patch's code.
 *
 * The thread only does the network exchange and never touches engine state; the engine polls CL_MasterResult from its frame.
 * The thread and the socket are the platform layer's (cl_sys.h).
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../qcommon/q_platform.h"
#include "cl_sys.h"
#include "cl_srvlist.h"
#include "cl_master.h"

#define MASTER_GAMENAME		"kingpin"
#define MASTER_GAMEKEY		"QFWxY2"		// public GameSpy key of the game "kingpin" (gslist.cfg)
#define MASTER_CONNECT_MS	6000
#define MASTER_GREETING_MS	6000
#define MASTER_TOTAL_MS		12000			// from the start of the exchange to the end of the reply

static _Atomic int		m_state;			// 0 idle, 1 running, 2 finished (data), 3 failed (error)
static char				m_spec[96];
static char				m_gamever[16];		// the release's major.minor, "1.22"
static char				m_error[200];
static char				m_data[SRVL_MASTER_MAXREPLY + 1];
static int				m_len;

static void Fail (const char *what)
{
	_snprintf (m_error, sizeof(m_error), "%s", what);
	m_error[sizeof(m_error) - 1] = 0;
	atomic_store (&m_state, 3);
}

static int SendAll (sys_socket_t s, const char *data, int len)
{
	int		sent = 0;

	while (sent < len)
	{
		int		r = Sys_TcpSend (s, data + sent, len - sent);

		if (r <= 0)
			return 0;
		sent += r;
	}
	return 1;
}

// true when "\final\" ends in data[start..len), the bytes just read (it may begin in the read before)
static int HasFinal (const char *data, int start, int len)
{
	static const char	mark[] = "\\final\\";
	const int			n = (int)sizeof(mark) - 1;
	int					i = start - (n - 1);

	if (i < 0)
		i = 0;
	for ( ; i + n <= len ; i++)
	{
		if (!memcmp (data + i, mark, n))
			return 1;
	}
	return 0;
}

static void MasterThread (void *arg)
{
	char			host[96], challenge[16], validate[40], hello[256], query[128], greeting[256];
	int				port, glen = 0, got = 0, r, i;
	sys_socket_t	s;
	unsigned		t0;

	(void)arg;
	if (!SRVL_SplitHostPort (m_spec, host, sizeof(host), &port, SRVL_MASTER_PORT))
	{
		Fail ("cl_master is not host or host:port");
		return;
	}
	switch (Sys_TcpConnect (host, port, MASTER_CONNECT_MS, &s))
	{
	case SYS_TCP_OK:
		break;
	case SYS_TCP_NOHOST:
		Fail ("cannot resolve the master's name");
		return;
	case SYS_TCP_NOSOCKET:
		Fail ("cannot open a TCP socket");
		return;
	case SYS_TCP_TIMEOUT:
		Fail ("the master did not answer (connect timed out)");
		return;
	default:
		Fail ("cannot connect to the master");
		return;
	}
	t0 = Sys_TickMs ();

	// the master speaks first: "\basic\\secure\<challenge>"
	while (!got && glen < (int)sizeof(greeting) - 1)
	{
		int		left = MASTER_GREETING_MS - (int)(Sys_TickMs () - t0);

		if (left <= 0)
			break;
		r = Sys_TcpWaitRead (s, left);
		if (r <= 0)
			break;
		r = Sys_TcpRecv (s, greeting + glen, sizeof(greeting) - 1 - glen);
		if (r <= 0)
			break;
		glen += r;
		got = SRVL_MasterChallenge (greeting, glen, challenge, sizeof(challenge));
	}
	if (!got)
	{
		Sys_TcpClose (s);
		Fail (glen ? "the master's greeting has no challenge (unknown protocol)" : "the master sent no greeting");
		return;
	}
	// a challenge has 1 to sizeof(challenge) - 1 letters (SRVL_MasterChallenge), so the answer and the two requests fit their buffers
	_Static_assert (sizeof(validate) >= 4 * ((sizeof(challenge) - 1 + 2) / 3) + 1, "the answer to a challenge fits validate");
	_Static_assert (sizeof("\\gamename\\" MASTER_GAMENAME "\\gamever\\\\location\\0\\validate\\\\final\\") + sizeof(m_gamever) - 1 + sizeof(validate) - 1 <= sizeof(hello),
		"the hello fits its buffer");
	_Static_assert (sizeof("\\list\\\\gamename\\" MASTER_GAMENAME "\\final\\") <= sizeof(query), "the list request fits its buffer");
	SRVL_GSSecKey (validate, sizeof(validate), challenge, MASTER_GAMEKEY);
	r = SRVL_MasterHello (hello, sizeof(hello), MASTER_GAMENAME, m_gamever, validate);
	i = SRVL_MasterListQuery (query, sizeof(query), MASTER_GAMENAME);
	if (!SendAll (s, hello, r) || !SendAll (s, query, i))
	{
		Sys_TcpClose (s);
		Fail ("cannot send the list request to the master");
		return;
	}

	m_len = 0;
	for (;;)
	{
		int		left = MASTER_TOTAL_MS - (int)(Sys_TickMs () - t0);

		if (left <= 0 || m_len >= SRVL_MASTER_MAXREPLY)
			break;
		r = Sys_TcpWaitRead (s, left);
		if (r <= 0)
			break;
		r = Sys_TcpRecv (s, m_data + m_len, SRVL_MASTER_MAXREPLY - m_len);
		if (r <= 0)
			break;				// closed by the master: the end of the reply
		m_len += r;
		if (HasFinal (m_data, m_len - r, m_len))
			break;
	}
	Sys_TcpClose (s);
	m_data[m_len] = 0;
	if (m_len == 0)
	{
		Fail ("the master closed the connection without a list (its validation may have refused this client)");
		return;
	}
	atomic_store (&m_state, 2);
}

int CL_MasterStart (const char *spec, const char *gamever)
{
	void	*thread;

	if (atomic_load (&m_state) == 1)
		return 0;
	_snprintf (m_spec, sizeof(m_spec), "%s", spec);
	m_spec[sizeof(m_spec) - 1] = 0;
	_snprintf (m_gamever, sizeof(m_gamever), "%s", gamever);
	m_gamever[sizeof(m_gamever) - 1] = 0;
	m_error[0] = 0;
	m_len = 0;
	atomic_store (&m_state, 1);
	thread = Sys_ThreadStart (MasterThread, NULL);
	if (!thread)
	{
		Fail ("cannot start the master query thread");
		return 1;
	}
	Sys_ThreadRelease (thread);		// the thread is not joined: it reports through m_state
	return 1;
}

int CL_MasterResult (const char **data, int *len, char *err, int errsize)
{
	int			st = atomic_load (&m_state);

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
		atomic_store (&m_state, 0);
		return -1;
	}
	return 0;
}

void CL_MasterDone (void)
{
	atomic_store (&m_state, 0);
}

const char *CL_MasterSpec (void)
{
	return m_spec;
}
