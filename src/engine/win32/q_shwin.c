/*
Copyright (C) 1997-2001 Id Software, Inc.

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

#include "../qcommon/qcommon.h"
#include "winquake.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <direct.h>
#include <io.h>
#include <share.h>
#include <conio.h>
#include "../client/cl_sys.h"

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
			Sys_Error ("VirtualAlloc commit failed.\n%s", (char *)buf);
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

void Sys_Mkdir (char *path)
{
	_mkdir (path);
}

// Windows matches names without regard to case itself
qboolean Sys_CasePath (char *path, int keep)
{
	return true;
}

// no home folder: the player's files are in the install's game directories
const char *Sys_HomeDir (void)
{
	return "";
}

// the folder of kingpin.exe (or kp_writedir once anchored by FS_InitFilesystem via Sys_SetLogDir)
static char	sys_logdir[MAX_OSPATH];

void Sys_SetLogDir (const char *dir)
{
	size_t	i, len;

	if (!dir || !dir[0])
		return;
	len = strlen (dir);
	if (len >= sizeof(sys_logdir))
		len = sizeof(sys_logdir) - 1;
	for (i = 0; i < len; i++)
		sys_logdir[i] = (dir[i] == '/') ? '\\' : dir[i];
	sys_logdir[len] = 0;
	while (len > 1 && sys_logdir[len - 1] == '\\')
	{
		if (len == 3 && sys_logdir[1] == ':')
			break;
		sys_logdir[--len] = 0;
	}
}

const char *Sys_LogDir (void)
{
	char		*slash;

	if (!sys_logdir[0])
	{
		DWORD n = GetModuleFileNameA (NULL, sys_logdir, (DWORD)sizeof(sys_logdir));
		if (n > 0 && n < sizeof(sys_logdir))
		{
			sys_logdir[n] = 0;
			slash = strrchr (sys_logdir, '\\');
			if (slash)
				*slash = 0;
		}
		else
		{
			strcpy (sys_logdir, ".");
		}
	}
	return sys_logdir;
}

qboolean Sys_FileExists (const char *path)
{
	return _access (path, 0) == 0;
}

int Sys_TruncateFile (FILE *f, long length)
{
	return _chsize (_fileno (f), length);
}

FILE *Sys_FOpenShared (const char *path, const char *mode)
{
	return _fsopen (path, mode, _SH_DENYWR);
}

//============================================

char	findbase[MAX_OSPATH];
char	findpath[MAX_OSPATH];
intptr_t	findhandle;		// _findfirst returns an intptr_t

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
	char	*slash;
	ptrdiff_t	len;

	if (findhandle)
		Sys_Error ("Sys_BeginFind without close");
	findhandle = -1;

	slash = strrchr (path, '/');
	len = slash ? slash - path : 0;
	if (len >= MAX_OSPATH)
		return NULL;
	memcpy (findbase, path, len);
	findbase[len] = 0;

	findhandle = _findfirst (path, &findinfo);
	if (findhandle == -1)
		return NULL;
	// an entry that fails the attribute test is skipped, not the end of the search
	while ( !CompareAttributes( findinfo.attrib, musthave, canthave ) )
		if (_findnext (findhandle, &findinfo) == -1)
			return NULL;
	Com_sprintf (findpath, sizeof(findpath), "%s/%s", findbase, findinfo.name);
	return findpath;
}

char *Sys_FindNext ( unsigned musthave, unsigned canthave )
{
	struct _finddata_t findinfo;

	if (findhandle == -1)
		return NULL;
	do
		if (_findnext (findhandle, &findinfo) == -1)
			return NULL;
	while ( !CompareAttributes( findinfo.attrib, musthave, canthave ) );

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

