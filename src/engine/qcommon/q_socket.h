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

// q_socket.h -- the socket calls the engine makes outside the platform layer, with the Winsock names
//
// On Windows this is <winsock.h> and nothing more. Elsewhere it is the BSD socket headers, with the Winsock names the
// code uses mapped to them: SOCKET, INVALID_SOCKET, SOCKET_ERROR, closesocket, ioctlsocket, WSAGetLastError and the
// WSAE* error codes. WSAStartup / WSACleanup have no counterpart: the callers make them on Windows only.
// Include it before the engine headers (it pulls in <windows.h> on Windows).
//
// kp_socklen_t: the address length recvfrom / getsockname write back (int in Winsock, socklen_t elsewhere).
// kp_ioctlarg_t: the argument of ioctlsocket (FIONBIO), u_long in Winsock, int elsewhere.

#ifndef Q_SOCKET_H
#define Q_SOCKET_H

#ifdef _WIN32

#include <winsock.h>

typedef int		kp_socklen_t;
typedef u_long	kp_ioctlarg_t;

#else

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>

typedef int			SOCKET;
typedef socklen_t	kp_socklen_t;
typedef int			kp_ioctlarg_t;

#define INVALID_SOCKET		(-1)
#define SOCKET_ERROR		(-1)
#define closesocket			close
#define ioctlsocket			ioctl
#define WSAGetLastError()	errno

#define WSAEWOULDBLOCK		EWOULDBLOCK
#define WSAEMSGSIZE			EMSGSIZE
#define WSAECONNRESET		ECONNRESET
#define WSAEADDRNOTAVAIL	EADDRNOTAVAIL
#define WSAEAFNOSUPPORT		EAFNOSUPPORT

#endif	// _WIN32

#endif	// Q_SOCKET_H
