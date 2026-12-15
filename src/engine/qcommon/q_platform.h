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

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

// q_platform.h -- compiler and platform differences, in one place
//
// Included by game/q_shared.h, so every engine module sees it first. It uses no engine type, so the renderer can
// include it too. With MSVC it adds macros only: the Windows build compiles to the same code with or without it.
//
// - KP_MSVC_X86: 1 for MSVC compiling for 32-bit x86, else 0. The only condition under which x86 inline assembly
//   (the __asm blocks) is compiled; every other compiler and architecture takes the C path.
// - KP_PRINTF (f, a): a printf-like function whose format is argument f and whose values start at argument a, so
//   GCC and Clang (clang-cl included) check the calls; nothing with MSVC.
// - Outside Windows: the CRT names the code already uses (_snprintf, _vsnprintf, _stricmp, _strnicmp, stricmp,
//   __cdecl), with the MSVC behaviour, so call sites stay as they are.
// - ASSERT_SIZE_32_64 (type, size32, size64), ASSERT_OFFSET_32_64 (type, member, offset32, offset64): compile-time
//   checks of the size of a structure shared with another binary, or of a member's offset in it, against the first
//   value on 32-bit builds and the second on 64-bit ones.

#ifndef Q_PLATFORM_H
#define Q_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#if defined _MSC_VER && defined _M_IX86
#define KP_MSVC_X86		1
#else
#define KP_MSVC_X86		0
#endif

#if defined __GNUC__ || defined __clang__
#define KP_PRINTF(f, a)	__attribute__((format (printf, f, a)))
#else
#define KP_PRINTF(f, a)
#endif

// the file formats and the network protocol are written with these sizes
_Static_assert (sizeof (int) == 4, "int is 32 bits");
_Static_assert (sizeof (short) == 2, "short is 16 bits");
_Static_assert (sizeof (float) == 4, "float is 32 bits");

#define ASSERT_SIZE_32_64(type, size32, size64)	_Static_assert (sizeof (type) == (sizeof (void *) == 4 ? (size32) : (size64)), #type " size")
#define ASSERT_OFFSET_32_64(type, member, offset32, offset64)	_Static_assert (offsetof (type, member) == (sizeof (void *) == 4 ? (offset32) : (offset64)), #type "." #member " offset")


#ifndef _WIN32

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/*
The MSVC _snprintf and _vsnprintf, which the code relies on (it adds their result to an offset, or tests it for -1).
C99's snprintf differs in both the result and the buffer, so these are not mapped to it. For an output of len
characters and a buffer of count:
	len < count		the output and a terminator; returns len
	len == count	the output without a terminator; returns len
	len > count		the first count characters without a terminator; returns -1
*/

// the character at count - 1 of a truncated output (vsnprintf stores a terminator there); out of line, as the
// temporary buffer is only needed in that case
static __attribute__((noinline, unused)) void kp_vsnprintf_last (char *buf, size_t count, const char *fmt, va_list ap)
{
	char	small[1024];
	char	*tmp;

	tmp = count < sizeof (small) ? small : (char *)malloc (count + 1);
	if (!tmp)
		return;		// out of memory: the output stays terminated one character early
	vsnprintf (tmp, count + 1, fmt, ap);
	buf[count - 1] = tmp[count - 1];
	if (tmp != small)
		free (tmp);
}

static inline int kp_vsnprintf (char *buf, size_t count, const char *fmt, va_list ap)
{
	va_list	copy;
	int		len;

	va_copy (copy, ap);
	len = vsnprintf (buf, count, fmt, copy);
	va_end (copy);
	if (len < 0)
		return -1;
	if ((size_t)len < count)
		return len;
	if (count)
		kp_vsnprintf_last (buf, count, fmt, ap);
	return (size_t)len == count ? len : -1;
}

static inline KP_PRINTF (3, 4) int kp_snprintf (char *buf, size_t count, const char *fmt, ...)
{
	va_list	ap;
	int		len;

	va_start (ap, fmt);
	len = kp_vsnprintf (buf, count, fmt, ap);
	va_end (ap);
	return len;
}

#define _snprintf	kp_snprintf
#define _vsnprintf	kp_vsnprintf
#define _stricmp	strcasecmp
#define _strnicmp	strncasecmp
#define stricmp		strcasecmp
#define __cdecl		// one calling convention

#endif	// !_WIN32

#endif	// Q_PLATFORM_H
