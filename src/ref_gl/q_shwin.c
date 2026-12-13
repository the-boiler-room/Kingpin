/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The kp-refgl contributors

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

#include "qcommon.h"
#include "winquake.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <direct.h>
#include <io.h>
#include <conio.h>

//===============================================================================

int		hunkcount;


byte	*membase;
int		hunkmaxsize;
int		cursize;
int		hunkcommitted;

#define	VIRTUAL_ALLOC
#define	HUNK_COMMIT_CHUNK	(64 << 10)

void *Hunk_Begin (int maxsize)
{
	// reserve a huge chunk of memory, but don't commit any yet
	cursize = 0;
	hunkcommitted = 0;
	hunkmaxsize = maxsize;
#ifdef VIRTUAL_ALLOC
	membase = VirtualAlloc (NULL, maxsize, MEM_RESERVE, PAGE_NOACCESS);
#else
	membase = malloc (maxsize);
	memset (membase, 0, maxsize);
#endif
	if (!membase)
		Sys_Error ("VirtualAlloc reserve failed");
	return (void *)membase;
}

void *Hunk_Alloc (int size)
{
	void			*buf;
	unsigned int	aligned, newsize;

	if (size < 0 || size > hunkmaxsize - cursize)
		Sys_Error ("Hunk_Alloc overflow");

	// round to cacheline
	aligned = ((unsigned int)size + 31u) & ~31u;
	if (aligned > (unsigned int)(hunkmaxsize - cursize))
		Sys_Error ("Hunk_Alloc overflow");

	newsize = (unsigned int)cursize + aligned;

#ifdef VIRTUAL_ALLOC
	// commit pages incrementally in 64 KiB chunks instead of re-walking [0, newsize) every call
	if (newsize > (unsigned int)hunkcommitted)
	{
		unsigned int	commit_end;

		commit_end = (newsize + (HUNK_COMMIT_CHUNK - 1u)) & ~((unsigned int)(HUNK_COMMIT_CHUNK - 1u));
		if (commit_end > (unsigned int)hunkmaxsize || commit_end < newsize)
			commit_end = (unsigned int)hunkmaxsize;
		buf = VirtualAlloc (membase + hunkcommitted, (size_t)(commit_end - (unsigned int)hunkcommitted), MEM_COMMIT, PAGE_READWRITE);
		if (!buf)
		{
			FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM, NULL, GetLastError(), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPTSTR) &buf, 0, NULL);
			Sys_Error ("VirtualAlloc commit failed.\n%s", buf);
		}
		hunkcommitted = (int)commit_end;
	}
#endif
	cursize = (int)newsize;

	return (void *)(membase + cursize - (int)aligned);
}

int Hunk_End (void)
{

	// free the remaining unused virtual memory
#if 0
	void	*buf;

	// write protect it
	buf = VirtualAlloc (membase, cursize, MEM_COMMIT, PAGE_READONLY);
	if (!buf)
		Sys_Error ("VirtualAlloc commit failed");
#endif

	hunkcount++;
//Com_Printf ("hunkcount: %i\n", hunkcount);
	return cursize;
}

void Hunk_Free (void *base)
{
	if ( base )
#ifdef VIRTUAL_ALLOC
		VirtualFree (base, 0, MEM_RELEASE);
#else
		free (base);
#endif

	hunkcount--;
}

//===============================================================================


/*
================
Sys_Milliseconds
================
*/
int	curtime;
int Sys_Milliseconds (void)
{
	static int		base;
	static qboolean	initialized = false;

	if (!initialized)
	{	// let base retain 16 bits of effectively random data
		base = timeGetTime() & 0xffff0000;
		initialized = true;
	}
	curtime = timeGetTime() - base;

	return curtime;
}

/*
================
Sys_Seconds

The clock of Sys_Milliseconds in seconds, read from the performance counter: it starts at the millisecond clock's value
and then counts in the counter's own steps (well under a microsecond), so two calls never return the same time.
================
*/
double Sys_Seconds (void)
{
	static LARGE_INTEGER	start;
	static double			start_seconds, seconds_per_count;
	static qboolean			initialized = false;
	LARGE_INTEGER			now;

	if (!initialized)
	{
		LARGE_INTEGER	frequency;

		initialized = true;
		if (QueryPerformanceFrequency (&frequency) && frequency.QuadPart > 0 && QueryPerformanceCounter (&start))
			seconds_per_count = 1.0 / (double)frequency.QuadPart;
		start_seconds = Sys_Milliseconds () * 0.001;
	}
	if (seconds_per_count == 0 || !QueryPerformanceCounter (&now))
		return Sys_Milliseconds () * 0.001;		// no counter: the millisecond clock

	return start_seconds + (double)(now.QuadPart - start.QuadPart) * seconds_per_count;
}

void Sys_Mkdir (char *path)
{
	_mkdir (path);
}

//============================================

char	findbase[MAX_OSPATH];
char	findpath[MAX_OSPATH];
int		findhandle;

static qboolean CompareAttributes( unsigned found, unsigned musthave, unsigned canthave )
{
	if ( ( found & _A_RDONLY ) && ( canthave & SFF_RDONLY ) )
		return false;
	if ( ( found & _A_HIDDEN ) && ( canthave & SFF_HIDDEN ) )
		return false;
	if ( ( found & _A_SYSTEM ) && ( canthave & SFF_SYSTEM ) )
		return false;
	if ( ( found & _A_SUBDIR ) && ( canthave & SFF_SUBDIR ) )
		return false;
	if ( ( found & _A_ARCH ) && ( canthave & SFF_ARCH ) )
		return false;

	if ( ( musthave & SFF_RDONLY ) && !( found & _A_RDONLY ) )
		return false;
	if ( ( musthave & SFF_HIDDEN ) && !( found & _A_HIDDEN ) )
		return false;
	if ( ( musthave & SFF_SYSTEM ) && !( found & _A_SYSTEM ) )
		return false;
	if ( ( musthave & SFF_SUBDIR ) && !( found & _A_SUBDIR ) )
		return false;
	if ( ( musthave & SFF_ARCH ) && !( found & _A_ARCH ) )
		return false;

	return true;
}

char *Sys_FindFirst (char *path, unsigned musthave, unsigned canthave )
{
	struct _finddata_t findinfo;

	if (findhandle)
		Sys_Error ("Sys_BeginFind without close");
	findhandle = 0;

	COM_FilePath (path, findbase);
	findhandle = _findfirst (path, &findinfo);
	if (findhandle == -1)
		return NULL;
	if ( !CompareAttributes( findinfo.attrib, musthave, canthave ) )
		return NULL;
	Com_sprintf (findpath, sizeof(findpath), "%s/%s", findbase, findinfo.name);
	return findpath;
}

char *Sys_FindNext ( unsigned musthave, unsigned canthave )
{
	struct _finddata_t findinfo;

	if (findhandle == -1)
		return NULL;
	if (_findnext (findhandle, &findinfo) == -1)
		return NULL;
	if ( !CompareAttributes( findinfo.attrib, musthave, canthave ) )
		return NULL;

	Com_sprintf (findpath, sizeof(findpath), "%s/%s", findbase, findinfo.name);
	return findpath;
}

void Sys_FindClose (void)
{
	if (findhandle != -1)
		_findclose (findhandle);
	findhandle = 0;
}


//============================================

