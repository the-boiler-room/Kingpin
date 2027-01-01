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

#define KPLOG_AREA	LA_FS		// this file's prints are in this log area (qcommon.h, kplog.h)
#include <limits.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include "qcommon.h"
#include "cl_votecore.h"
#ifdef _WIN32
#include <stdlib.h>
#include <direct.h>
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA (void *hModule, char *lpFilename, unsigned long nSize);
__declspec(dllimport) unsigned long __stdcall GetEnvironmentVariableA (const char *lpName, char *lpBuffer, unsigned long nSize);
__declspec(dllimport) int __stdcall SetCurrentDirectoryA (const char *lpPathName);
__declspec(dllimport) unsigned long __stdcall GetCurrentProcessId (void);
__declspec(dllimport) void __stdcall Sleep (unsigned long dwMilliseconds);
typedef struct {
	unsigned long	dwFileAttributes;
	unsigned long	ftCreationTimeLow, ftCreationTimeHigh;
	unsigned long	ftLastAccessTimeLow, ftLastAccessTimeHigh;
	unsigned long	ftLastWriteTimeLow, ftLastWriteTimeHigh;
	unsigned long	nFileSizeHigh;
	unsigned long	nFileSizeLow;
} fs_win32_fad_t;
__declspec(dllimport) int __stdcall GetFileAttributesExA (const char *lpFileName, int fInfoLevelId, void *lpFileInformation);
#else
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#endif

static void FS_SleepMs (unsigned int ms)
{
#ifdef _WIN32
	Sleep (ms);
#else
	struct timespec ts;
	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
	nanosleep (&ts, NULL);
#endif
}

/* data defined in this file */

char	fs_last_file[64];			// a copy of the last filename opened
char	fs_lastfile_set = 0;		// set to 1 on entry to FS_FOpenFile; FS_Read's zero-byte error checks it
cvar_t	*patch_snapshotfile;

// define this to dissalow any data but the demo pak file
//#define	NO_ADDONS

// if a packfile directory differs from this, it is assumed to be hacked
// Full version
#define	PAK0_CHECKSUM	0x40e614e0
// Demo
//#define	PAK0_CHECKSUM	0xb2c6d7ea
// OEM
//#define	PAK0_CHECKSUM	0x78e135c

/*
=============================================================================

QUAKE FILESYSTEM

=============================================================================
*/


//
// in memory
//

typedef struct
{
	char	name[MAX_QPATH];
	int		filepos, filelen;
	qboolean	config;		// a file of a downloaded pak that only exec reads (FS_LoadExecFile); the rest of the engine does not see it
} packfile_t;

#define PAK_FLAG_PROPS		(1u << 0)
#define PAK_FLAG_HIRES		(1u << 1)
#define PAK_FLAG_PNG_JPG	(1u << 2)
#define PAK_FLAG_REP_MDL	(1u << 3)
#define PAK_FLAG_OGG_MP3	(1u << 4)
#define PAK_FLAG_ANIM		(1u << 5)

typedef struct pack_s
{
	char			filename[MAX_OSPATH];
	FILE			*handle;
	int				numfiles;
	packfile_t		*files;
	int				*hash_table;	// open-addressed index table (-1 = empty)
	int				hash_mask;		// power-of-2 minus 1
	unsigned int	flags;			// PAK_FLAG_* content bitmask for O(1) miss rejection
	_Atomic int		handle_lock;	// guards persistent handle fseek/fread across main & snd_async threads
} pack_t;

static unsigned int FS_HashPathI (const char *s)
{
	unsigned int h = 2166136261u;

	while (*s)
	{
		unsigned char c = (unsigned char)*s++;
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

static unsigned int FS_FilenamePakFlag (const char *name)
{
	unsigned int flags = 0u;
	size_t len;

	if (!name || !name[0])
		return 0u;
	if ((name[0] == 'h' || name[0] == 'H') && !Q_strncasecmp ((char *)name, "hires/", 6))
		flags |= PAK_FLAG_HIRES;
	len = strlen (name);
	if (len >= 6 && !Q_strcasecmp ((char *)(name + len - 6), ".props"))
		flags |= PAK_FLAG_PROPS;
	else if (len >= 5 && !Q_strcasecmp ((char *)(name + len - 5), ".gltf"))
		flags |= PAK_FLAG_REP_MDL;
	else if (len >= 5 && !Q_strcasecmp ((char *)(name + len - 5), ".anim"))
		flags |= PAK_FLAG_ANIM;
	else if (len >= 4 && name[len - 4] == '.')
	{
		const char *ext = name + len - 4;
		if (!Q_strcasecmp ((char *)ext, ".png") || !Q_strcasecmp ((char *)ext, ".jpg"))
			flags |= PAK_FLAG_PNG_JPG;
		else if (!Q_strcasecmp ((char *)ext, ".glb") || !Q_strcasecmp ((char *)ext, ".md3"))
			flags |= PAK_FLAG_REP_MDL;
		else if (!Q_strcasecmp ((char *)ext, ".ogg") || !Q_strcasecmp ((char *)ext, ".mp3"))
			flags |= PAK_FLAG_OGG_MP3;
	}
	return flags;
}

static int FS_PakFindEntry (const pack_t *pak, const char *filename, qboolean config)
{
	unsigned int req;
	int slot;

	if (!pak || pak->numfiles <= 0 || !pak->hash_table || !filename)
		return -1;
	req = FS_FilenamePakFlag (filename);
	if ((req & ~pak->flags) != 0u)
		return -1;

	slot = (int)(FS_HashPathI (filename) & (unsigned int)pak->hash_mask);
	for (;;)
	{
		int idx = pak->hash_table[slot];
		if (idx < 0)
			return -1;
		if (!Q_strcasecmp (pak->files[idx].name, (char *)filename) && (config || !pak->files[idx].config))
			return idx;
		slot = (slot + 1) & pak->hash_mask;
	}
}

static void FS_PakLock (pack_t *pak)
{
	while (atomic_exchange_explicit (&pak->handle_lock, 1, memory_order_acquire) != 0)
		FS_SleepMs (0);
}

static void FS_PakUnlock (pack_t *pak)
{
	atomic_store_explicit (&pak->handle_lock, 0, memory_order_release);
}

static void FS_FreePack (pack_t *pak)
{
	if (!pak)
		return;
	if (pak->handle)
		fclose (pak->handle);
	if (pak->hash_table)
		Z_Free (pak->hash_table);
	if (pak->files)
		Z_Free (pak->files);
	Z_Free (pak);
}

/* Reads pf->filelen bytes directly from pak->handle under pak->handle_lock without
 * reopening the pak file on every lookup (eliminates repeated CreateFileW/CloseHandle
 * AV-filter overhead during gameplay and precache). Reopens once only if I/O fails. */
static qboolean FS_PakReadEntry (pack_t *pak, const packfile_t *pf, void *dst)
{
	int			attempt;
	qboolean	ok = false;

	if (pf->filelen == 0)
		return true;

	FS_PakLock (pak);
	for (attempt = 0; attempt < 2; attempt++)
	{
		if (!pak->handle)
		{
			int reopen;
			for (reopen = 0; reopen < 5; reopen++)
			{
				pak->handle = Sys_FOpenShared (pak->filename, "rb");
				if (pak->handle)
					break;
				if (reopen < 4)
					FS_SleepMs (20);
			}
			if (!pak->handle)
				break;
		}
		if (fseek (pak->handle, pf->filepos, SEEK_SET) == 0)
		{
			byte	*out = (byte *)dst;
			int		rem = pf->filelen;
			int		tries = 0;

			while (rem > 0)
			{
				int		chunk = rem > 0x10000 ? 0x10000 : rem;
				size_t	got = fread (out, 1, (size_t)chunk, pak->handle);

				if (got == 0)
				{
					if (++tries >= 3)
						break;
					FS_SleepMs (20);
					continue;
				}
				out += got;
				rem -= (int)got;
			}
			if (rem == 0)
			{
				ok = true;
				break;
			}
		}
		fclose (pak->handle);
		pak->handle = NULL;
	}
	FS_PakUnlock (pak);
	return ok;
}

char	fs_gamedir[MAX_OSPATH];
static char	fs_read_gamedir[MAX_OSPATH];
static char	fs_writedir_norm[MAX_OSPATH];
static qboolean	fs_basedir_dl_probed = false;
static qboolean	fs_basedir_dl_writable = false;
static char	fs_basedir_dl_probed_path[MAX_OSPATH];
cvar_t	*fs_basedir;
cvar_t	*fs_cddir;
cvar_t	*fs_gamedirvar;
static cvar_t	*fs_writedir;
qboolean	fs_exec_autoexec_as_stufftext = false;
qboolean	fs_mod_autoexec_active = false;

typedef struct filelink_s
{
	struct filelink_s	*next;
	char	*from;
	int		fromlength;
	char	*to;
} filelink_t;

filelink_t	*fs_links;

typedef struct searchpath_s
{
	char	filename[MAX_OSPATH];
	pack_t	*pack;		// only one of filename / pack will be used
	int		gamedir_rank;	// which game directory added this entry (higher = later = higher priority)
	qboolean is_crash_arms_pak;	// kpx_crash_stock_arms.pak: yields per-weapon to custom Crash weapon packs
	struct searchpath_s *next;
} searchpath_t;

static qboolean FS_CrashArmsPakAllowsPath (const char *filename);

searchpath_t	*fs_searchpaths;
searchpath_t	*fs_base_searchpaths;	// without gamedirs
int				fs_gamedir_rank;		// rank handed to the last FS_AddGameDirectory
int				fs_base_gamedir_rank;	// fs_gamedir_rank at the end of FS_InitFilesystem (what FS_SetGamedir returns to)
int				fs_active_gamedir_rank;	// rank of the active gamedir itself (above main/packs when on a remote mod)
qboolean		fs_gamedir_changed;		// the game directory has changed since the game started

/*
The folders of the game directories (basedir, cddir, the home folder) are matched without regard to case too: the one
path is in takes its spelling, and the names below it are looked up. Any other relative path (below the current folder,
where the game is started) is looked up whole, any other absolute path not at all.
*/
qboolean FS_CasePath (char *path)
{
	const char	*roots[4];
	int			i, len, keep = -1;

	roots[0] = fs_basedir ? fs_basedir->string : "";
	roots[1] = fs_cddir ? fs_cddir->string : "";
	roots[2] = Sys_HomeDir ();
	roots[3] = fs_writedir_norm;
	for (i = 0; i < 4; i++)
	{
		len = (int)strlen (roots[i]);
		if (len > keep && len && !Q_strncasecmp (path, (char *)roots[i], len) && path[len] == '/')
		{
			memcpy (path, roots[i], len);
			keep = len;
		}
	}
	if (keep < 0 && path[0] != '/')
		keep = 0;
	return Sys_CasePath (path, keep);
}

// path with the names on disk, in name (MAX_OSPATH * 2 characters); path itself when it does not fit
static const char *FS_DiskPath (char *name, const char *path)
{
	if (strlen (path) >= MAX_OSPATH * 2)
		return path;
	strcpy (name, path);
	FS_CasePath (name);
	return name;
}

// opens path with openfile, and when that fails, the same path with the names on disk
static FILE *FS_fopenRead (FILE *(*openfile) (const char *, const char *), const char *path, const char *mode)
{
#ifdef _WIN32
	return openfile (path, mode);
#else
	char		name[MAX_OSPATH * 2];
	const char	*disk;
	FILE		*f;

	f = openfile (path, mode);
	if (f)
		return f;
	disk = FS_DiskPath (name, path);
	return strcmp (disk, path) ? openfile (disk, mode) : NULL;
#endif
}

FILE *FS_fopen (const char *path, const char *mode)
{
	char	name[MAX_OSPATH * 2];

	if (mode[0] == 'r')
		return FS_fopenRead (fopen, path, mode);
	return fopen (FS_DiskPath (name, path), mode);
}

int FS_rename (const char *from, const char *to)
{
	char	name1[MAX_OSPATH * 2], name2[MAX_OSPATH * 2];

	return rename (FS_DiskPath (name1, from), FS_DiskPath (name2, to));
}

int FS_remove (const char *path)
{
	char	name[MAX_OSPATH * 2];

	return remove (FS_DiskPath (name, path));
}

// path names a file or a folder, as given or with the names on disk
static qboolean FS_FileExists (const char *path)
{
#ifdef _WIN32
	return Sys_FileExists (path);
#else
	char		name[MAX_OSPATH * 2];
	const char	*disk;

	if (Sys_FileExists (path))
		return true;
	disk = FS_DiskPath (name, path);
	return strcmp (disk, path) && Sys_FileExists (disk);
#endif
}

/* Returns 1 if path is a regular file on disk (sets *out_len to file size, or -3 if >= 2GB),
 * 0 if absent or a directory. Avoids CreateFileW/CloseHandle AV-filter overhead for existence probes. */
static int FS_StatRegularFile (const char *path, int *out_len)
{
#ifdef _WIN32
	fs_win32_fad_t		fad;
	unsigned long long	sz;

	if (!GetFileAttributesExA (path, 0, &fad) || (fad.dwFileAttributes & (0x10u | 0x40u)) != 0u)
		return 0;
	sz = ((unsigned long long)fad.nFileSizeHigh << 32) | (unsigned long long)fad.nFileSizeLow;
	if ((fad.dwFileAttributes & 0x400u) != 0u && sz == 0u)
	{
		/* Reparse point (NTFS symlink): follow link to get true target size & reject dangling links */
		struct __stat64 st;
		if (_stat64 (path, &st) != 0 || (st.st_mode & _S_IFMT) != _S_IFREG)
			return 0;
		if (st.st_size < 0 || st.st_size > (long long)INT_MAX)
		{
			if (out_len)
				*out_len = -3;
			return 1;
		}
		if (out_len)
			*out_len = (int)st.st_size;
		return 1;
	}
	if (sz > (unsigned long long)INT_MAX)
	{
		if (out_len)
			*out_len = -3;
		return 1;
	}
	if (out_len)
		*out_len = (int)sz;
	return 1;
#else
	char		name[MAX_OSPATH * 2];
	const char	*disk;
	struct stat	st;

	if (stat (path, &st) != 0)
	{
		disk = FS_DiskPath (name, path);
		if (!strcmp (disk, path) || stat (disk, &st) != 0)
			return 0;
	}
	if (!S_ISREG (st.st_mode))
		return 0;
	if (st.st_size < 0 || (unsigned long long)st.st_size > (unsigned long long)INT_MAX)
	{
		if (out_len)
			*out_len = -3;
		return 1;
	}
	if (out_len)
		*out_len = (int)st.st_size;
	return 1;
#endif
}


/*

All of Quake's data access is through a hierchal file system, but the contents of the file system can be transparently merged from several sources.

The "base directory" is the path to the directory holding the quake.exe and all game directories.  The sys_* files pass this to host_init in quakeparms_t->basedir.  This can be overridden with the "-basedir" command line parm to allow code debugging in a different directory.  The base directory is
only used during filesystem initialization.

The "game directory" is the first tree on the search path and directory that all generated files (savegames, screenshots, demos, config files) will be saved to.  This can be overridden with the "-game" command line parameter.  The game directory can never be changed while quake is executing.  This is a precacution against having a malicious server instruct clients to write files over areas they shouldn't.

*/


/*
================
FS_filelength

The length of the open file, or -1 when it cannot be told or does not fit an int (the callers read the whole file into a block
sized by it, and ftell's long is 32 bits on Windows and carries more than an int on 64-bit Unix).
================
*/
int FS_filelength (FILE *f)
{
	long	pos;
	long	end;

	pos = ftell (f);
	fseek (f, 0, SEEK_END);
	end = ftell (f);
	fseek (f, pos, SEEK_SET);

	if (end < 0 || end > INT_MAX)
		return -1;
	return (int)end;
}


/*
============
FS_CreatePath

Creates any directories needed to store the given filename. The folders that exist are given their names on disk in
path first (FS_CasePath).
============
*/
void	FS_CreatePath (char *path)
{
	char	*ofs;
	if (!path || !path[0])
		return;

	FS_CasePath (path);
	for (ofs = path+1 ; *ofs ; ofs++)
	{
		if (*ofs == '/' || *ofs == '\\')
		{	// create the directory (skip drive roots like "C:/" and duplicate slashes)
			char saved = *ofs;
			if (ofs[-1] == ':' || ofs[-1] == '/' || ofs[-1] == '\\')
				continue;
			*ofs = 0;
			Sys_Mkdir (path);
			*ofs = saved;
		}
	}
}


/*
==============
FS_FCloseFile

For some reason, other dll's can't just cal fclose()
on files returned by FS_FOpenFile...
==============
*/
void FS_FCloseFile (FILE *f)
{
	fclose (f);
}


/*
===========
FS_FOpenFile

Finds the file in the search path.
returns filesize and an open FILE *
Used for streaming data out of either a pak file or
a seperate file.
===========
*/
int file_from_pak = 0;

// FS_OpenFile's answer for a file it opened whose length FS_filelength cannot give: the file is closed and not used
static int FS_RefuseFile (FILE **file, char *msg, int msgsize, const char *netpath)
{
	fclose (*file);
	*file = NULL;
	snprintf (msg, msgsize, "WARNING: %s is 2 GB or more, or its length cannot be told: it is not used\n", netpath);
	return -3;
}

/*
The search of FS_FOpenFile and FS_LoadFileThread: *file is the open file (NULL when none), *frompak says whether it is in
a pak file (2: one of a downloaded pak's config files, which are found only when config is set), and msg gets the debug
line to print ("" for none). Prints nothing and writes no global: the sound loader thread runs it. -1: not found, -2: the
pak file cannot be opened again (msg is its name), -3: the file is there but cannot be read (msg is the warning).
*/
static int FS_OpenFileMinRank (char *filename, FILE **file, int *frompak, char *msg, int msgsize, qboolean config, int min_rank)
{
	searchpath_t	*search;
	char			netpath[MAX_OSPATH + MAX_QPATH + 16];
	char			reopen_fail_pak[MAX_OSPATH];
	pack_t			*pak;
	int				i, len;
	filelink_t		*link;
	size_t			fnlen = filename ? strlen (filename) : 0;
	qboolean		prefer_loose_bsp = (fnlen > 9
		&& !Q_strncasecmp (filename, "maps/", 5)
		&& !Q_strcasecmp (filename + fnlen - 4, ".bsp")) ? true : false;

	*file = NULL;
	*frompak = 0;
	msg[0] = 0;
	reopen_fail_pak[0] = 0;

	// check for links first (rank 0)
	if (min_rank <= 0)
	{
		for (link = fs_links ; link ; link=link->next)
		{
			if (!strncmp (filename, link->from, link->fromlength))
			{
				snprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
				*file = FS_fopen (netpath, "rb");
				if (*file)
				{
					len = FS_filelength (*file);
					if (len < 0)
						return FS_RefuseFile (file, msg, msgsize, netpath);
					snprintf (msg, msgsize, "link file: %s\n", netpath);
					return len;
				}
				return -1;
			}
		}
	}

//
// search through the path, one element at a time
//
	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (min_rank > 0 && search->gamedir_rank < min_rank)
			continue;
		if (prefer_loose_bsp && search->pack)
		{
			/* Prefer a loose maps/*.bsp at the same gamedir_rank (e.g. a redownloaded
			 * override) before falling back to a .pak copy in the same gamedir. */
			searchpath_t *s2;
			for (s2 = search->next ; s2 && s2->gamedir_rank == search->gamedir_rank ; s2 = s2->next)
			{
				if (s2->pack)
					continue;
				if (snprintf (netpath, sizeof(netpath), "%s/%s", s2->filename, filename) >= (int)sizeof(netpath)
					|| !FS_FileExists (netpath))
					continue;
				*file = FS_fopen (netpath, "rb");
				if (!*file)
					continue;
				len = FS_filelength (*file);
				if (len < 0)
					return FS_RefuseFile (file, msg, msgsize, netpath);
				snprintf (msg, msgsize, "FindFile: %s\n", netpath);
				return len;
			}
		}
	// is the element a pak file?
		if (search->pack)
		{
			if (search->is_crash_arms_pak && !FS_CrashArmsPakAllowsPath (filename))
				continue;
			pak = search->pack;
			i = FS_PakFindEntry (pak, filename, config);
			if (i >= 0)
			{	// found it!
				int attempt;

				*file = NULL;
				// open a new shared handle on the pakfile with brief retry for transient AV/Defender locks
				for (attempt = 0; attempt < 5; attempt++)
				{
					*file = Sys_FOpenShared (pak->filename, "rb");
					if (*file)
						break;
					if (attempt < 4)
						FS_SleepMs (20);
				}
				if (!*file)
				{
					if (!reopen_fail_pak[0])
						snprintf (reopen_fail_pak, sizeof(reopen_fail_pak), "%s", pak->filename);
					continue;	// skip locked/unavailable pak and keep searching lower-priority paths
				}
				*frompak = pak->files[i].config ? 2 : 1;
				snprintf (msg, msgsize, "PackFile: %s : %s\n", pak->filename, filename);
				fseek (*file, pak->files[i].filepos, SEEK_SET);
				return pak->files[i].filelen;
			}
		}
		else
		{		
	// check a file in the directory tree
			
			if (snprintf (netpath, sizeof(netpath), "%s/%s",search->filename, filename) >= (int)sizeof(netpath)
				|| !FS_FileExists (netpath))
				continue;

			*file = FS_fopen (netpath, "rb");
			if (!*file)
				continue;

			len = FS_filelength (*file);
			if (len < 0)
				return FS_RefuseFile (file, msg, msgsize, netpath);
			snprintf (msg, msgsize, "FindFile: %s\n", netpath);
			return len;
		}
		
	}

	if (reopen_fail_pak[0])
	{
		snprintf (msg, msgsize, "%s", reopen_fail_pak);
		return -2;
	}

	snprintf (msg, msgsize, "FindFile: can't find %s\n", filename);
	return -1;
}

static int FS_OpenFile (char *filename, FILE **file, int *frompak, char *msg, int msgsize, qboolean config)
{
	return FS_OpenFileMinRank (filename, file, frompak, msg, msgsize, config, 0);
}

int FS_FOpenFile (char *filename, FILE **file, int warn)
{
	char	msg[MAX_OSPATH * 2 + 64];
	int		len;

	fs_lastfile_set = 1;
	strncpy (fs_last_file, filename, sizeof(fs_last_file) - 1);
	fs_last_file[sizeof(fs_last_file) - 1] = 0;

	len = FS_OpenFile (filename, file, &file_from_pak, msg, sizeof(msg), false);
	if (len == -2)
	{
		Com_Printf ("WARNING: Couldn't reopen %s (file locked or unavailable); skipping \"%s\"\n", msg, filename);
		*file = NULL;
		return -1;
	}
	if (len == -3)
	{
		Com_Printf ("%s", msg);
		return -1;
	}
	if (len >= 0 || warn)
		Com_DPrintf ("%s", msg);
	return len;
}


/*
=================
FS_ReadFile

Properly handles partial reads
=================
*/
#define	MAX_READ	0x10000		// read in blocks of 64k
void FS_Read (void *buffer, int len, FILE *f)
{
	int		block, remaining;
	int		read;
	byte	*buf;
	int		tries;

	buf = (byte *)buffer;

	// read in chunks for progress bar
	remaining = len;
	tries = 0;
	while (remaining)
	{
		block = remaining;
		if (block > MAX_READ)
			block = MAX_READ;
		read = fread (buf, 1, block, f);
		if (read == 0)
		{
			// we might have been trying to read from a CD or hit a transient AV/file lock
			if (tries == 0)
			{
				tries = 1;
				CDAudio_Stop();
			}
			else if (tries < 3)
			{
				tries++;
				FS_SleepMs (20);
			}
			else
			{
				if (fs_lastfile_set)
					Com_Error (ERR_DROP, "FS_Read: 0 bytes read ('%s', remaining: %i)", fs_last_file, remaining);
				else
					Com_Error (ERR_DROP, "FS_Read: 0 bytes read");
			}
		}

		if (read == -1)
			Com_Error (ERR_DROP, "FS_Read: -1 bytes read");

		// do some progress bar thing here...

		remaining -= read;
		buf += read;
	}
}

/*
Whole-file read or existence/size stat matching FS_OpenFileMinRank search precedence.
- When buffer == NULL: returns file length from RAM (.pak) or _stat64/stat (loose file) with ZERO fopen/CreateFileW calls.
- When buffer != NULL: reads .pak entries directly via persistent locked pak->handle (ZERO pak reopen), and loose files via FS_fopen.
  use_zone == true allocates via Z_Malloc and reads loose files via FS_Read (main thread);
  use_zone == false allocates via malloc and reads loose files via fread (loader thread, writes no globals).
*/
static int FS_LoadWholeMinRank (char *filename, void **buffer, qboolean use_zone, int *frompak, char *msg, int msgsize, qboolean config, int min_rank)
{
	searchpath_t	*search;
	char			netpath[MAX_OSPATH + MAX_QPATH + 16];
	char			reopen_fail_pak[MAX_OSPATH];
	pack_t			*pak;
	int				i, len;
	filelink_t		*link;
	size_t			fnlen = filename ? strlen (filename) : 0;
	qboolean		prefer_loose_bsp = (fnlen > 9
		&& !Q_strncasecmp (filename, "maps/", 5)
		&& !Q_strcasecmp (filename + fnlen - 4, ".bsp")) ? true : false;

	if (buffer)
		*buffer = NULL;
	*frompak = 0;
	msg[0] = 0;
	reopen_fail_pak[0] = 0;

	// check for links first (rank 0)
	if (min_rank <= 0)
	{
		for (link = fs_links ; link ; link = link->next)
		{
			if (!strncmp (filename, link->from, link->fromlength))
			{
				snprintf (netpath, sizeof(netpath), "%s%s", link->to, filename + link->fromlength);
				if (!buffer)
				{
					if (!FS_StatRegularFile (netpath, &len))
						return -1;
					if (len == -3)
					{
						snprintf (msg, msgsize, "WARNING: %s is 2 GB or more, or its length cannot be told: it is not used\n", netpath);
						return -3;
					}
					snprintf (msg, msgsize, "link file: %s\n", netpath);
					return len;
				}
				{
					FILE *f = FS_fopen (netpath, "rb");
					if (!f)
						return -1;
					len = FS_filelength (f);
					if (len < 0)
						return FS_RefuseFile (&f, msg, msgsize, netpath);
					snprintf (msg, msgsize, "link file: %s\n", netpath);
					if (use_zone)
					{
						void *buf = Z_Malloc (len);
						FS_Read (buf, len, f);
						fclose (f);
						*buffer = buf;
					}
					else
					{
						byte *buf = (byte *)malloc (len ? (size_t)len : 1u);
						if (!buf || (len > 0 && (int)fread (buf, 1, (size_t)len, f) != len))
						{
							free (buf);
							fclose (f);
							return -1;
						}
						fclose (f);
						*buffer = buf;
					}
					return len;
				}
			}
		}
	}

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (min_rank > 0 && search->gamedir_rank < min_rank)
			continue;
		if (prefer_loose_bsp && search->pack)
		{
			searchpath_t *s2;
			for (s2 = search->next ; s2 && s2->gamedir_rank == search->gamedir_rank ; s2 = s2->next)
			{
				if (s2->pack)
					continue;
				if (snprintf (netpath, sizeof(netpath), "%s/%s", s2->filename, filename) >= (int)sizeof(netpath))
					continue;
				if (!buffer)
				{
					if (!FS_StatRegularFile (netpath, &len))
						continue;
					if (len == -3)
					{
						snprintf (msg, msgsize, "WARNING: %s is 2 GB or more, or its length cannot be told: it is not used\n", netpath);
						return -3;
					}
					snprintf (msg, msgsize, "FindFile: %s\n", netpath);
					return len;
				}
				if (!FS_FileExists (netpath))
					continue;
				{
					FILE *f = FS_fopen (netpath, "rb");
					if (!f)
						continue;
					len = FS_filelength (f);
					if (len < 0)
						return FS_RefuseFile (&f, msg, msgsize, netpath);
					snprintf (msg, msgsize, "FindFile: %s\n", netpath);
					if (use_zone)
					{
						void *buf = Z_Malloc (len);
						FS_Read (buf, len, f);
						fclose (f);
						*buffer = buf;
					}
					else
					{
						byte *buf = (byte *)malloc (len ? (size_t)len : 1u);
						if (!buf || (len > 0 && (int)fread (buf, 1, (size_t)len, f) != len))
						{
							free (buf);
							fclose (f);
							return -1;
						}
						fclose (f);
						*buffer = buf;
					}
					return len;
				}
			}
		}

		if (search->pack)
		{
			if (search->is_crash_arms_pak && !FS_CrashArmsPakAllowsPath (filename))
				continue;
			pak = search->pack;
			i = FS_PakFindEntry (pak, filename, config);
			if (i >= 0)
			{
				const packfile_t *pf = &pak->files[i];
				*frompak = pf->config ? 2 : 1;
				snprintf (msg, msgsize, "PackFile: %s : %s\n", pak->filename, filename);
				if (!buffer)
					return pf->filelen;
				if (use_zone)
				{
					void *buf = Z_Malloc (pf->filelen);
					if (!FS_PakReadEntry (pak, pf, buf))
					{
						Z_Free (buf);
						*frompak = 0;
						if (!reopen_fail_pak[0])
							snprintf (reopen_fail_pak, sizeof(reopen_fail_pak), "%s", pak->filename);
						continue;
					}
					*buffer = buf;
				}
				else
				{
					byte *buf = (byte *)malloc (pf->filelen ? (size_t)pf->filelen : 1u);
					if (!buf || !FS_PakReadEntry (pak, pf, buf))
					{
						free (buf);
						*frompak = 0;
						if (!reopen_fail_pak[0])
							snprintf (reopen_fail_pak, sizeof(reopen_fail_pak), "%s", pak->filename);
						continue;
					}
					*buffer = buf;
				}
				return pf->filelen;
			}
		}
		else
		{
			if (snprintf (netpath, sizeof(netpath), "%s/%s", search->filename, filename) >= (int)sizeof(netpath))
				continue;
			if (!buffer)
			{
				if (!FS_StatRegularFile (netpath, &len))
					continue;
				if (len == -3)
				{
					snprintf (msg, msgsize, "WARNING: %s is 2 GB or more, or its length cannot be told: it is not used\n", netpath);
					return -3;
				}
				snprintf (msg, msgsize, "FindFile: %s\n", netpath);
				return len;
			}
			if (!FS_FileExists (netpath))
				continue;
			{
				FILE *f = FS_fopen (netpath, "rb");
				if (!f)
					continue;
				len = FS_filelength (f);
				if (len < 0)
					return FS_RefuseFile (&f, msg, msgsize, netpath);
				snprintf (msg, msgsize, "FindFile: %s\n", netpath);
				if (use_zone)
				{
					void *buf = Z_Malloc (len);
					FS_Read (buf, len, f);
					fclose (f);
					*buffer = buf;
				}
				else
				{
					byte *buf = (byte *)malloc (len ? (size_t)len : 1u);
					if (!buf || (len > 0 && (int)fread (buf, 1, (size_t)len, f) != len))
					{
						free (buf);
						fclose (f);
						return -1;
					}
					fclose (f);
					*buffer = buf;
				}
				return len;
			}
		}
	}

	if (reopen_fail_pak[0])
	{
		snprintf (msg, msgsize, "%s", reopen_fail_pak);
		return -2;
	}

	snprintf (msg, msgsize, "FindFile: can't find %s\n", filename);
	return -1;
}

/*
============
FS_LoadFile

Filename are reletive to the quake search path
a null buffer will just return the file length without loading
============
*/
int FS_LoadFile (char *path, void **buffer)
{
	char	msg[MAX_OSPATH * 2 + 64];
	int		len;

	fs_lastfile_set = 1;
	strncpy (fs_last_file, path, sizeof(fs_last_file) - 1);
	fs_last_file[sizeof(fs_last_file) - 1] = 0;

	len = FS_LoadWholeMinRank (path, buffer, true, &file_from_pak, msg, sizeof(msg), false, 0);
	if (len == -2)
	{
		Com_Printf ("WARNING: Couldn't reopen %s (file locked or unavailable); skipping \"%s\"\n", msg, path);
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	if (len == -3)
	{
		Com_Printf ("%s", msg);
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	Com_DPrintf ("%s", msg);
	return len;
}


/*
=============
FS_LoadExecFile

The text file exec reads, in memory from Z_Malloc (free with FS_FreeFile), -1 when there is none. *fromserver says it is one
of the config files of a downloaded pak, which is read only here, only after a search that does not find the name anywhere
else, and whose text runs as the server's.
=============
*/
int FS_LoadExecFile (char *path, void **buffer, qboolean *fromserver)
{
	char	msg[MAX_OSPATH * 2 + 64];
	int		len = -1, pak = 0;

	*buffer = NULL;
	fs_lastfile_set = 1;
	strncpy (fs_last_file, path, sizeof(fs_last_file) - 1);
	fs_last_file[sizeof(fs_last_file) - 1] = 0;

	if (Cmd_FromServer () && fs_active_gamedir_rank > fs_base_gamedir_rank)
	{
		/* When a remote mod server (or a script inside its downloaded pak) executes
		 * a mod script like pak.cfg / crash_xmas.run, check the active mod's own layer
		 * first (non-config before downloaded-pak config) so lower-rank packs or stray
		 * files in main cannot shadow the active mod's downloaded pak configs. */
		len = FS_LoadWholeMinRank (path, buffer, true, &pak, msg, sizeof(msg), false, fs_active_gamedir_rank);
		if (len == -1)
			len = FS_LoadWholeMinRank (path, buffer, true, &pak, msg, sizeof(msg), true, fs_active_gamedir_rank);
	}
	if (len == -1)
		len = FS_LoadWholeMinRank (path, buffer, true, &pak, msg, sizeof(msg), false, 0);
	if (len == -1)
		len = FS_LoadWholeMinRank (path, buffer, true, &pak, msg, sizeof(msg), true, 0);
	if (len == -2)
	{
		Com_Printf ("WARNING: Couldn't reopen %s (file locked or unavailable); skipping \"%s\"\n", msg, path);
		return -1;
	}
	if (len == -3)
		Com_Printf ("%s", msg);
	if (len < 0)
		return -1;
	Com_DPrintf ("%s", msg);
	*fromserver = pak == 2;
	return len;
}


/*
=============
FS_LoadFileThread

FS_LoadFile for the sound loader thread (client/snd_async.c): the file in malloc'ed memory, to be freed with free. It
prints nothing and writes no engine state of its own; it reads the search path, which FS_SetGamedir and FS_Link_f change
only after S_AsyncWait, and the file names it opens are matched without regard to case through Sys_CasePath, whose
folder-name cache on Unix is locked (unix/q_shunix.c). -1 (and NULL) when the file is not there or cannot be read.
=============
*/
int FS_LoadFileThread (char *path, void **buffer)
{
	char	msg[MAX_OSPATH * 2 + 64];
	int		len, pak;

	*buffer = NULL;
	len = FS_LoadWholeMinRank (path, buffer, false, &pak, msg, sizeof(msg), false, 0);
	if (len < 0)
		return -1;
	return len;
}


/*
=============
FS_FreeFile
=============
*/
void FS_FreeFile (void *buffer)
{
	Z_Free (buffer);
}

/*
=================
FS_PakMarkerName

The file that records a pak arrived by download: the pak's name and ".dl". A server cannot send it (FS_DownloadAllowed refuses the type), and
it is written before the downloaded pak takes its name.
=================
*/
static void FS_PakMarkerName (char *marker, int size, const char *packfile)
{
	Com_sprintf (marker, size, "%s.dl", packfile);
}

qboolean FS_MarkDownloadedPak (const char *packfile)
{
	char	marker[MAX_OSPATH + 8];
	FILE	*f;

	FS_PakMarkerName (marker, sizeof(marker), packfile);
	f = FS_fopen (marker, "wb");
	if (!f)
	{
		Com_Printf ("could not write %s: the downloaded pak is not kept\n", marker);
		return false;
	}
	fputs ("downloaded\n", f);
	return !fclose (f);
}

static qboolean FS_ConfigAllowed (const char *name);

/*
=================
FS_LoadPackFile

Takes an explicit (not game tree related) path to a pak file.

Loads the header and directory, adding the files at the beginning
of the list so they override previous pack files.
=================
*/
pack_t *FS_LoadPackFile (char *packfile)
{
	dpackheader_t	header;
	int				i, packlen;
	packfile_t		*newfiles;
	int				numpackfiles;
	pack_t			*pack;
	FILE			*packhandle, *markerfile;
	const char		*refusal;
	char			marker[MAX_OSPATH + 8];
	dpackfile_t		info[MAX_FILES_IN_PACK];

	packhandle = FS_fopenRead (Sys_FOpenShared, packfile, "rb");
	if (!packhandle)
		return NULL;

	// the header, and the directory it names, inside the file
	newfiles = NULL;
	packlen = FS_filelength (packhandle);
	if (fread (&header, 1, sizeof(header), packhandle) != sizeof(header) || LittleLong(header.ident) != IDPAKHEADER)
	{
		refusal = "is not a packfile";
		goto refused;
	}
	header.dirofs = LittleLong (header.dirofs);
	header.dirlen = LittleLong (header.dirlen);

	if (header.dirlen < 0 || header.dirlen % sizeof(dpackfile_t))
	{
		refusal = "has a directory that is not a whole number of entries";
		goto refused;
	}
	numpackfiles = header.dirlen / sizeof(dpackfile_t);

	if (numpackfiles > MAX_FILES_IN_PACK)
	{
		refusal = "has too many files";
		goto refused;
	}
	if (header.dirofs < 0 || header.dirofs > packlen - header.dirlen)
	{
		refusal = "has a directory outside the file";
		goto refused;
	}

	fseek (packhandle, header.dirofs, SEEK_SET);
	if (fread (info, 1, header.dirlen, packhandle) != header.dirlen)
	{
		refusal = "has a directory that cannot be read";
		goto refused;
	}

#ifdef NO_ADDONS
// crc the directory to check for modifications
	if (Com_BlockChecksum ((void *)info, header.dirlen) != PAK0_CHECKSUM)
	{
		fclose (packhandle);
		return NULL;
	}
#endif
// parse the directory: the names end within their fields, the files are inside the pak
	newfiles = Z_Malloc (numpackfiles * sizeof(packfile_t));
	for (i=0 ; i<numpackfiles ; i++)
	{
		info[i].name[sizeof(info[i].name) - 1] = 0;
		strcpy (newfiles[i].name, info[i].name);
		newfiles[i].filepos = LittleLong(info[i].filepos);
		newfiles[i].filelen = LittleLong(info[i].filelen);
		if (newfiles[i].filepos < 0 || newfiles[i].filelen < 0 || newfiles[i].filepos > packlen - newfiles[i].filelen)
		{
			refusal = "has a file outside it";
			goto refused;
		}
	}

	// a pak that arrived by download holds only the types of file that can be downloaded: the other entries (scripts, the readers' file
	// types) are ignored, as they would not have been downloaded as files. The files a mod's config is (a name with any or no
	// extension, as a mod execs it) stay as config files that only exec reads, and run as the server's text; program libraries do not.
	FS_PakMarkerName (marker, sizeof(marker), packfile);
	markerfile = FS_fopen (marker, "rb");
	if (markerfile)
	{
		int		kept = 0;

		fclose (markerfile);
		for (i=0 ; i<numpackfiles ; i++)
		{
			newfiles[i].config = !FS_DownloadAllowed (newfiles[i].name) && FS_ConfigAllowed (newfiles[i].name);
			if (newfiles[i].config || FS_DownloadAllowed (newfiles[i].name))
				newfiles[kept++] = newfiles[i];
		}
		if (kept < numpackfiles)
			Com_Printf ("%s: %i of %i files ignored (not a type the game downloads)\n", packfile, numpackfiles - kept, numpackfiles);
		numpackfiles = kept;
	}

	pack = Z_Malloc (sizeof (pack_t));
	memset (pack, 0, sizeof (pack_t));
	strcpy (pack->filename, packfile);
	pack->handle = packhandle;
	pack->numfiles = numpackfiles;
	pack->files = newfiles;
	atomic_init (&pack->handle_lock, 0);

	if (numpackfiles > 0)
	{
		int hash_size = 1;
		while (hash_size < numpackfiles * 2 + 2)
			hash_size <<= 1;
		pack->hash_mask = hash_size - 1;
		pack->hash_table = Z_Malloc (hash_size * sizeof (int));
		for (i = 0; i < hash_size; i++)
			pack->hash_table[i] = -1;
		for (i = 0; i < numpackfiles; i++)
		{
			int slot = (int)(FS_HashPathI (newfiles[i].name) & (unsigned int)pack->hash_mask);
			pack->flags |= FS_FilenamePakFlag (newfiles[i].name);
			while (pack->hash_table[slot] >= 0)
				slot = (slot + 1) & pack->hash_mask;
			pack->hash_table[slot] = i;
		}
	}
	
	Com_DPrintf ("Added packfile %s (%i files)\n", packfile, numpackfiles);
	return pack;

refused:
	Com_Printf ("WARNING: %s %s and is not used\n", packfile, refusal);
	if (newfiles)
		Z_Free (newfiles);
	fclose (packhandle);
	return NULL;
}


/*
================
FS_AddGameDirectory

Sets fs_gamedir, adds the directory to the head of the path,
then loads and adds pak1.pak pak2.pak ... 
================
*/
/*
================
FS_CheckPathLength

Every game directory path is kept in a MAX_OSPATH buffer (fs_gamedir, searchpath_t.filename, the pak file names pakN.pak under it). A longer
basedir / cddir used to overflow those buffers by strcpy (heap corruption, a crash at start-up, typically of a dedicated server started from a deep
folder). Fail early, with the name of the setting, instead.
================
*/
static qboolean FS_PathTooLong (const char *path, int suffix)
{
	// the longest name built under a game directory is dir "/pak9.pak" (9 characters) and the terminator; suffix: what is appended to path first ("/main")
	return strlen (path) + suffix + 10 >= MAX_OSPATH;
}

void FS_CheckPathLength (const char *what, const char *path, int suffix)
{
	if (FS_PathTooLong (path, suffix))
		Sys_Error ("%s is too long: \"%s\" has %i characters, the limit is %i. Move the game to a shorter folder or give a shorter %s.",
			what, path, (int)strlen (path), MAX_OSPATH - 11 - suffix, what);
}

/*
================
FS_ReservedDeviceName

True when NAME is a Windows device name (CON, PRN, AUX, NUL, CONIN$, CONOUT$, COM1-9, LPT1-9, and COM and LPT with a superscript 1, 2
or 3 in Windows-1252 or UTF-8), with or without an extension and trailing spaces: such a name opens the device, not a file or folder.
================
*/
static qboolean FS_ReservedDeviceName (const char *name)
{
	static const char	*const devices[] = {"con", "prn", "aux", "nul", "conin$", "conout$"};
	const unsigned char	*d;
	size_t	len = strcspn (name, ".");
	size_t	i;

	while (len && name[len - 1] == ' ')
		len--;
	for (i = 0 ; i < sizeof(devices) / sizeof(devices[0]) ; i++)
		if (len == strlen (devices[i]) && !Q_strncasecmp ((char *)name, (char *)devices[i], (int)len))
			return true;
	if (len < 4 || len > 5 || (Q_strncasecmp ((char *)name, "com", 3) && Q_strncasecmp ((char *)name, "lpt", 3)))
		return false;
	d = (const unsigned char *)name + 3;
	if (len == 5)
	{
		if (d[0] != 0xc2)
			return false;
		d++;
	}
	return (len == 4 && d[0] >= '1' && d[0] <= '9') || d[0] == 0xb9 || d[0] == 0xb2 || d[0] == 0xb3;
}

/*
================
FS_GamedirProblem

Why DIR cannot be the game directory, or NULL when it can: a single folder name (no path separators, ':' or control characters; not "."
or ".."; not starting with a dot or ending with a dot or space, which Windows drops, so " " or ". " would name the base folder itself;
not a Windows device name), or the empty name (the base game directory). The base, CD and home folders plus the name must stay within the
path limit (FS_CheckPathLength).
================
*/
const char *FS_GamedirProblem (const char *dir)
{
	const char	*c;
	size_t		len = strlen (dir);
	int			suffix = 1 + (int)len;

	for (c = dir ; *c ; c++)
	{
		if (*c == '/' || *c == '\\' || *c == ':')
			return "it should be a single filename, not a path";
		if ((unsigned char)*c < ' ' || *c == 0x7f)
			return "it holds control characters";
	}
	if (dir[0] == '.' || (len && (dir[len - 1] == '.' || dir[len - 1] == ' ')))
		return "it starts with a dot or ends with a dot or space";
	if (FS_ReservedDeviceName (dir))
		return "it is the name of a Windows device";
	if (FS_PathTooLong (fs_basedir->string, suffix)
		|| (fs_cddir->string[0] && FS_PathTooLong (fs_cddir->string, suffix))
		|| (Sys_HomeDir ()[0] && FS_PathTooLong (Sys_HomeDir (), suffix)))
		return "it is too long";
	return NULL;
}

/*
("redownload" of a PAK, community patch readme "PAK update downloading"): a PAK that was downloaded while the old one was in use
is saved as pakN.pak.new. Before the PAKs are opened, the old one is moved to pakN.pak.bak (.bak1 ... when taken: never deleted) and the new
one takes its name. Said on the console.
*/
static int FS_FileThere (const char *name)
{
	FILE	*f = FS_fopen (name, "rb");

	if (!f)
		return 0;
	fclose (f);
	return 1;
}

static void FS_ApplyPendingPak (const char *pakfile)
{
	char	newname[MAX_OSPATH + 8], bak[MAX_OSPATH + 8];
	int		i;

	if (strlen (pakfile) + 8 >= sizeof(newname))
		return;
	sprintf (newname, "%s.new", pakfile);
	if (!FS_FileThere (newname))
		return;
	if (FS_FileThere (pakfile))
	{
		sprintf (bak, "%s.bak", pakfile);
		for (i = 1; FS_FileThere (bak) && i < 100; i++)
			sprintf (bak, "%s.bak%i", pakfile, i);
		if (FS_FileThere (bak) || FS_rename (pakfile, bak))
		{
			Com_Printf ("WARNING: %s was downloaded but %s cannot be moved aside; the old PAK stays in use\n", newname, pakfile);
			return;
		}
		Com_Printf ("%s kept as %s\n", pakfile, bak);
	}
	if (FS_rename (newname, pakfile))
		Com_Printf ("WARNING: cannot rename %s to %s\n", newname, pakfile);
	else
		Com_Printf ("%s is now in use (downloaded earlier)\n", pakfile);
}

static void FS_NormalizePath (const char *in, char *out, int out_size)
{
	int	i, len;

	if (!out || out_size <= 0)
		return;
	if (!in)
	{
		out[0] = 0;
		return;
	}

	while (*in == ' ' || *in == '\t')
		in++;

	len = 0;
	for (i = 0; in[i] && len + 1 < out_size; i++)
		out[len++] = (in[i] == '\\') ? '/' : in[i];
	out[len] = 0;

	while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t' || out[len - 1] == '/'))
	{
		if (len == 1 && out[0] == '/')
			break;
		out[--len] = 0;
	}
}

static qboolean FS_PathsEqual (const char *a, const char *b)
{
	char	na[MAX_OSPATH], nb[MAX_OSPATH];

	FS_NormalizePath (a, na, sizeof(na));
	FS_NormalizePath (b, nb, sizeof(nb));
	if (!Q_stricmp (na, nb))
		return true;

#ifdef _WIN32
	{
		char	fa[512], fb[512], nfa[512], nfb[512];
		if (_fullpath (fa, na[0] ? na : ".", sizeof(fa)) &&
			_fullpath (fb, nb[0] ? nb : ".", sizeof(fb)))
		{
			FS_NormalizePath (fa, nfa, sizeof(nfa));
			FS_NormalizePath (fb, nfb, sizeof(nfb));
			if (!Q_stricmp (nfa, nfb))
				return true;
		}
	}
#endif
	return false;
}

/*
Adds DIR, with the names of its folders on disk, and its pak files to the head of the search path with the rank
fs_gamedir_rank, and makes it fs_gamedir.
*/
static void FS_AddSearchDirectory (char *dir)
{
	int				i;
	searchpath_t	*search;
	pack_t			*pak;
	char			path[MAX_OSPATH], pakfile[MAX_OSPATH];

	FS_CheckPathLength ("game directory path", dir, 0);
	strcpy (path, dir);
	FS_CasePath (path);
	strcpy (fs_gamedir, path);

	//
	// add the directory to the search path
	//
	search = Z_Malloc (sizeof(searchpath_t));
	strcpy (search->filename, path);
	search->gamedir_rank = fs_gamedir_rank;
	search->next = fs_searchpaths;
	fs_searchpaths = search;

	//
	// add any pak files in the format pak0.pak pak1.pak, ...
	//
	for (i=0; i<10; i++)
	{
		Com_sprintf (pakfile, sizeof(pakfile), "%s/pak%i.pak", path, i);
		FS_CasePath (pakfile);
		FS_ApplyPendingPak (pakfile);
		pak = FS_LoadPackFile (pakfile);
		if (!pak)
			continue;
		search = Z_Malloc (sizeof(searchpath_t));
		search->pack = pak;
		search->gamedir_rank = fs_gamedir_rank;
		search->next = fs_searchpaths;
		fs_searchpaths = search;		
	}
}

static void FS_AddGameDirectoryInternal (char *dir, qboolean bump_rank)
{
	if (bump_rank)
		fs_gamedir_rank++;
	FS_AddSearchDirectory (dir);
}

void FS_AddGameDirectory (char *dir)
{
	FS_AddGameDirectoryInternal (dir, true);
}

static void FS_AddBaseAndWriteGameDir (const char *subdir)
{
	char	read_path[MAX_OSPATH];

	FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (subdir));
	Com_sprintf (read_path, sizeof(read_path), "%s/%s", fs_basedir->string, subdir);
	FS_AddGameDirectoryInternal (read_path, true);
	Com_sprintf (fs_read_gamedir, sizeof(fs_read_gamedir), "%s", read_path);

	if (fs_writedir_norm[0])
	{
		char	write_path[MAX_OSPATH];

		FS_CheckPathLength ("kp_writedir", fs_writedir_norm, 1 + (int)strlen (subdir));
		Com_sprintf (write_path, sizeof(write_path), "%s/%s", fs_writedir_norm, subdir);
		FS_AddGameDirectoryInternal (write_path, false);
	}
}

/*
================
FS_AddHomeDirectory

Adds the home folder's DIR (Sys_HomeDir: ~/.kingpin on Linux; none on Windows) after the install's game directory DIR,
with the same rank, so it is searched first, and creates it: it is the game directory FS_Gamedir gives from now on, so
the engine's own files (config, saves, demos, downloads, screenshots, logs) are written there. The game library builds
its own file names from basedir and game, so it keeps the install's game directory.
================
*/
static void FS_AddHomeDirectory (char *dir)
{
	const char	*home = Sys_HomeDir ();
	char		path[MAX_OSPATH];

	if (!home[0])
		return;
	FS_CheckPathLength ("home folder", home, 1 + (int)strlen (dir));
	Com_sprintf (path, sizeof(path), "%s/%s/", home, dir);
	FS_CreatePath (path);
	path[strlen (path) - 1] = 0;
	FS_AddSearchDirectory (path);
}

/*
===========
FS_FileGamedir

(refimport_t.FS_FileGamedir): which game directory FS_FOpenFile would take the file from, as a rank:
higher = the directory was added later = higher priority (a mod over main). The loose files and the .pak files of one
game directory share one rank, although the .paks are searched first. -1 when the file does not exist.
===========
*/
int FS_FileGamedir (char *filename)
{
	searchpath_t	*search;
	char			netpath[MAX_OSPATH + MAX_QPATH + 16];
	pack_t			*pak;
	filelink_t		*link;

	for (link = fs_links ; link ; link=link->next)
	{
		if (!strncmp (filename, link->from, link->fromlength))
		{
			snprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
			return FS_StatRegularFile (netpath, NULL) ? 0 : -1;
		}
	}

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (search->pack)
		{
			if (search->is_crash_arms_pak && !FS_CrashArmsPakAllowsPath (filename))
				continue;
			pak = search->pack;
			if (FS_PakFindEntry (pak, filename, false) >= 0)
				return search->gamedir_rank;
		}
		else
		{
			if (snprintf (netpath, sizeof(netpath), "%s/%s", search->filename, filename) >= (int)sizeof(netpath))
				continue;
			if (FS_StatRegularFile (netpath, NULL))
				return search->gamedir_rank;
		}
	}
	return -1;
}

/*
===========
FS_HasFiles

Whether any game directory on the search path has a file below DIR ("music/") ending in EXT
(".ogg"), loose or in a .pak. The music code asks it to tell "no music installed" (stay silent, as the 1999 engine) from "this track
is missing" (one line).
===========
*/
qboolean FS_HasFiles (char *dir, char *ext)
{
	searchpath_t	*search;
	pack_t			*pak;
	char			pattern[MAX_OSPATH];
	int				i, dl = strlen (dir), el = strlen (ext), nl;
	qboolean		found;

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (search->pack)
		{
			pak = search->pack;
			for (i=0 ; i<pak->numfiles ; i++)
			{
				nl = strlen (pak->files[i].name);
				if (!pak->files[i].config && nl > dl + el && !Q_strncasecmp (pak->files[i].name, dir, dl) && !Q_strcasecmp (pak->files[i].name + nl - el, ext))
					return true;
			}
		}
		else
		{
			Com_sprintf (pattern, sizeof(pattern), "%s/%s*%s", search->filename, dir, ext);
			FS_CasePath (pattern);
			found = Sys_FindFirst (pattern, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM) != NULL;
			Sys_FindClose ();
			if (found)
				return true;
		}
	}
	return false;
}

// a name that can reach outside the game folders: "..", a leading / or backslash, or a ':' (a drive or a stream)
static qboolean FS_NameLeavesGame (const char *name)
{
	return strstr (name, "..") || name[0] == '/' || name[0] == '\\' || strchr (name, ':');
}

/*
================
FS_NameInGame

True when a name a command was given stays inside the game folders (FS_NameLeavesGame). Otherwise prints why and returns false.
================
*/
qboolean FS_NameInGame (const char *name)
{
	if (FS_NameLeavesGame (name))
	{
		Com_Printf ("%s: a name with \"..\", \":\" or a leading slash is not allowed\n", name);
		return false;
	}
	return true;
}

/*
================
FS_NameInGameUnder

As FS_NameInGame for a name that is read under a folder (prefix, with its slash: "env/" for a sky): ".." is allowed when the name
joined to the prefix never climbs above the game folder ("../textures/sky/x" under "env/" is "textures/sky/x"). A ':', a backslash,
a leading slash and a component of three or more dots are never allowed. Otherwise prints why and returns false.
================
*/
qboolean FS_NameInGameUnder (const char *prefix, const char *name)
{
	char		path[MAX_OSPATH];
	const char	*p;
	int			depth = 0, len;

	if (name[0] != '/' && !strchr (name, '\\') && !strchr (name, ':')
		&& snprintf (path, sizeof(path), "%s%s", prefix, name) < (int)sizeof(path))
	{
		for (p = path ; *p ; p += len + (p[len] == '/'))
		{
			len = strcspn (p, "/");
			if (len == 2 && p[0] == '.' && p[1] == '.')
				depth--;
			else if (len > 2 && strspn (p, ".") == len)
				depth = -1;
			else if (len && !(len == 1 && p[0] == '.'))
				depth++;
			if (depth < 0)
				break;
		}
		if (!*p)
			return true;
	}
	Com_Printf ("%s: a name that leaves the game folders, or with \":\", a backslash or a leading slash, is not allowed\n", name);
	return false;
}

// the folders a type of downloaded file belongs in (a NULL list: the root of the game folder, a name without a slash)
static const char *const fs_dl_maps[] = {"maps/", NULL};
static const char *const fs_dl_models[] = {"models/", "players/", "sprites/", NULL};
static const char *const fs_dl_images[] = {"textures/", "env/", "pics/", "models/", "players/", "sprites/", NULL};
static const char *const fs_dl_sounds[] = {"sound/", NULL};
static const char *const fs_dl_players[] = {"players/", NULL};

static qboolean FS_InFolders (const char *name, const char *const *folders)
{
	int		i;

	if (!folders)
		return !strchr (name, '/');
	for (i = 0 ; folders[i] ; i++)
	{
		int		len = (int)strlen (folders[i]);

		if (!Q_strncasecmp ((char *)name, (char *)folders[i], len) && name[len])
			return true;
	}
	return false;
}

/*
================
FS_ConfigAllowed

True when a file of a downloaded pak may be kept as a config file for exec: any name that stays in the game folders, but not a
program library or program (.dll, .so, .dylib, .exe), whose type is checked here and not exec's business.
================
*/
static qboolean FS_ConfigAllowed (const char *name)
{
	static const char *const programs[] = {".dll", ".so", ".dylib", ".exe"};
	const char	*ext;
	int			i;

	if (!name[0] || FS_NameLeavesGame (name) || strchr (name, '\\'))
		return false;
	ext = strrchr (name, '.');
	if (ext && !strchr (ext, '/'))
		for (i = 0 ; i < (int)(sizeof(programs) / sizeof(programs[0])) ; i++)
			if (!Q_stricmp ((char *)ext, (char *)programs[i]))
				return false;
	return true;
}

/*
================
FS_DownloadAllowed

True when a file of this name may be downloaded from a server (the client asks for it, the server offers it): the types the game fetches
by itself, which the client asks for in CL_RequestNextDownload, each in the folders the game keeps that type in. Maps (.bsp: maps/),
models (.md2 .mdx .sp2: models/, players/, sprites/), images (.tga .pcx .png .jpg: textures/, env/, pics/, models/, players/, sprites/),
sounds (.wav .ogg: sound/), PAK files (.pak: the game folder itself) and the player model lists skinfolder.txt and extras.txt (players/).
Never a program library or a script, and never a name without a type. A name that can reach outside the game folders (FS_NameLeavesGame) or
has a backslash is refused too.
================
*/
qboolean FS_DownloadAllowed (const char *name)
{
	static const struct
	{
		const char				*ext;
		const char *const		*folders;
	} types[] = {
		{".bsp", fs_dl_maps}, {".md2", fs_dl_models}, {".mdx", fs_dl_models}, {".sp2", fs_dl_models},
		{".tga", fs_dl_images}, {".pcx", fs_dl_images}, {".png", fs_dl_images}, {".jpg", fs_dl_images},
		{".wav", fs_dl_sounds}, {".ogg", fs_dl_sounds}, {".pak", NULL}
	};
	const char	*file, *ext;
	int			i;

	if (!name[0] || FS_NameLeavesGame (name) || strchr (name, '\\'))
		return false;
	file = strrchr (name, '/');
	file = file ? file + 1 : name;
	ext = strrchr (file, '.');
	if (!ext)
		return false;
	for (i = 0 ; i < (int)(sizeof(types) / sizeof(types[0])) ; i++)
		if (!Q_stricmp ((char *)ext, (char *)types[i].ext))
			return FS_InFolders (name, types[i].folders);
	if (!Q_stricmp ((char *)file, "skinfolder.txt")
		|| !Q_stricmp ((char *)file, "extras.txt")
		|| !Q_stricmp ((char *)file, "extras_kpx.txt")
		|| !Q_stricmp ((char *)file, "extras_fit.txt"))
		return FS_InFolders (name, fs_dl_players);
	return false;
}

/*
============
FS_Gamedir

Called to find where to write a file (demos, savegames, etc)
============
*/
char *FS_Gamedir (void)
{
	return fs_gamedir;
}

const char *FS_ReadGamedir (void)
{
	return fs_read_gamedir[0] ? fs_read_gamedir : fs_gamedir;
}

/*
============
FS_BaseGamedir

Called to find where to write a file that goes to main, whatever the game directory is
============
*/
char *FS_BaseGamedir (void)
{
	static char	dir[MAX_OSPATH];
	const char	*home = Sys_HomeDir ();
	const char	*root = fs_writedir_norm[0] ? fs_writedir_norm : (home[0] ? home : fs_basedir->string);

	Com_sprintf (dir, sizeof(dir), "%s/%s", root, BASEDIRNAME);
	return dir;
}

/*
=============
FS_ExecAutoexec
=============
*/
void FS_ExecAutoexec (void)
{
	char		name[MAX_OSPATH + 32];
	const char	*wdir = FS_Gamedir ();
	const char	*rdir = FS_ReadGamedir ();
	qboolean	found = false;

	if (wdir && wdir[0])
	{
		Com_sprintf (name, sizeof(name), "%s/autoexec.cfg", wdir);
		FS_CasePath (name);
		if (Sys_FindFirst (name, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM))
			found = true;
		Sys_FindClose ();
	}
	if (!found && rdir && rdir[0] && (!wdir || Q_stricmp ((char *)wdir, (char *)rdir) != 0))
	{
		Com_sprintf (name, sizeof(name), "%s/autoexec.cfg", rdir);
		FS_CasePath (name);
		if (Sys_FindFirst (name, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM))
			found = true;
		Sys_FindClose ();
	}
	if (found)
	{
		if (fs_exec_autoexec_as_stufftext)
			Cbuf_AddLocalText ("cl_mod_autoexec_begin\nexec autoexec.cfg\ncl_mod_autoexec_end\n");
		else
			Cbuf_AddLocalText ("exec autoexec.cfg\n");
	}
}


/*
================
FS_SetGamedir

Sets the gamedir and path to a different directory, after writing the configuration to the one being left and
CL_GamedirChange.
================
*/
static char		fs_server_modstack[1024];
static qboolean	fs_server_modstack_active = false;
static qboolean	fs_remote_mod_active = false;
static qboolean	fs_crash_arms_mounted = false;
static int		fs_crash_arms_mode = 0;		/* 0=off, 1=auto stock weapons only, 2=force all */
static unsigned	fs_crash_arms_allow_mask = 0u;
static unsigned	fs_crash_arms_custom_mask = 0u;
static qboolean	fs_crash_gman_mounted = false;
static void		FS_MountPackList (const char *pack_str, qboolean asset_packs_only);
static void		FS_AddRemoteAssetPackDirs (void);
static void		FS_RebuildGameSearchPaths (const char *dir);
static qboolean	FS_IsCrashGamedir (const char *dir);

typedef struct
{
	const char	*arms_mdx;
	int			group;				/* 1 = Group A (hands only), 2 = Group B (gun + arms) */
	int			arms_stock_len;
	const char	*extra1_mdx;
	int			extra1_stock_len;
	const char	*extra2_mdx;
	int			extra2_stock_len;
} crash_arms_weapon_t;

static const crash_arms_weapon_t fs_crash_arms_weapons[] =
{
	/* Group A: pure arm/hand viewmodels paired with separate weapon MDXs */
	{ "models/weapons/blakjak/hand.mdx",          1,  37752, "models/weapons/blakjak/blakjak.mdx", 17280, NULL, 0 },
	{ "models/weapons/crowbar/hand.mdx",          1,  37752, "models/weapons/crowbar/crowbar.mdx", 14576, NULL, 0 },
	{ "models/weapons/shotgun/hand.mdx",          1,  42872, "models/weapons/shotgun/shotgun.mdx", 38988, NULL, 0 },
	{ "models/weapons/v_colt/handl.mdx",          1,  42428, "models/weapons/v_colt/pistol.mdx",   49840, "models/weapons/v_colt/handr.mdx", 33796 },
	{ "models/weapons/v_colt/handr.mdx",          1,  33796, "models/weapons/v_colt/pistol.mdx",   49840, "models/weapons/v_colt/handl.mdx", 42428 },
	{ "models/weapons/v_de/hands.mdx",            1,  74464, "models/weapons/v_de/eagle.mdx",     163312, NULL, 0 },
	{ "models/weapons/v_msg90/hands.mdx",         1,  93368, "models/weapons/v_msg90/msg90.mdx",  166908, NULL, 0 },
	/* Group B: combined weapon + arms viewmodels */
	{ "models/weapons/v_awp/v_awp.mdx",           2, 234492, NULL, 0, NULL, 0 },
	{ "models/weapons/v_c4/v_c4.mdx",             2,  58256, NULL, 0, NULL, 0 },
	{ "models/weapons/v_deactivator/pliers.mdx",  2,  78520, NULL, 0, NULL, 0 },
	{ "models/weapons/v_dragunov/v_dragunov.mdx", 2, 126936, NULL, 0, NULL, 0 },
	{ "models/weapons/v_grenade/v_grenade.mdx",   2, 103280, NULL, 0, NULL, 0 },
	{ "models/weapons/v_m4/v_m4.mdx",             2, 145512, NULL, 0, NULL, 0 },
	{ "models/weapons/v_molotov/molotov.mdx",     2, 151128, NULL, 0, NULL, 0 },
	{ "models/weapons/v_mp5/mp5.mdx",             2, 335244, NULL, 0, NULL, 0 },
	{ "models/weapons/v_uzi/uzi.mdx",             2, 318580, NULL, 0, NULL, 0 }
};

#define FS_NUM_CRASH_ARMS_WEAPONS	((int)(sizeof(fs_crash_arms_weapons) / sizeof(fs_crash_arms_weapons[0])))
#define FS_ALL_CRASH_ARMS_MASK		((1u << FS_NUM_CRASH_ARMS_WEAPONS) - 1u)

static int FS_CrashWeaponSlot (const char *filename)
{
	char	norm[MAX_QPATH];
	int		i;
	size_t	o = 0;

	if (!filename || !filename[0])
		return -1;
	while (*filename == '/' || *filename == '\\')
		filename++;
	while (*filename && o + 1 < sizeof(norm))
	{
		char c = *filename++;
		norm[o++] = (c == '\\') ? '/' : c;
	}
	if (*filename)
		return -1;
	norm[o] = 0;

	for (i = 0; i < FS_NUM_CRASH_ARMS_WEAPONS; i++)
	{
		if (!Q_strcasecmp (norm, (char *)fs_crash_arms_weapons[i].arms_mdx))
			return i;
	}
	return -1;
}

static qboolean FS_CrashArmsPakAllowsPath (const char *filename)
{
	int slot = FS_CrashWeaponSlot (filename);
	if (slot < 0)
		return true;
	return ((fs_crash_arms_allow_mask & (1u << slot)) != 0u) ? true : false;
}

static int FS_UnderlyingFileLength (const char *filename)
{
	searchpath_t	*search;
	filelink_t		*link;
	char			netpath[MAX_OSPATH + MAX_QPATH + 16];
	int				len;

	if (!filename || !filename[0])
		return -1;
	while (*filename == '/' || *filename == '\\')
		filename++;
	if (!filename[0])
		return -1;

	for (link = fs_links ; link ; link = link->next)
	{
		if (!strncmp (filename, link->from, link->fromlength))
		{
			snprintf (netpath, sizeof(netpath), "%s%s", link->to, filename + link->fromlength);
			FS_CasePath (netpath);
			return FS_StatRegularFile (netpath, &len) ? len : -1;
		}
	}

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (search->is_crash_arms_pak)
			continue;
		if (search->pack)
		{
			int idx = FS_PakFindEntry (search->pack, (char *)filename, false);
			if (idx >= 0)
				return search->pack->files[idx].filelen;
		}
		else
		{
			if (snprintf (netpath, sizeof(netpath), "%s/%s", search->filename, filename) >= (int)sizeof(netpath))
				continue;
			FS_CasePath (netpath);
			if (FS_StatRegularFile (netpath, &len))
				return len;
		}
	}
	return -1;
}

qboolean FS_DownloadFileExists (const char *filename)
{
	if (!filename || !filename[0])
		return false;
	if (!fs_crash_arms_mounted)
		return FS_LoadFile ((char *)filename, NULL) != -1;
	return FS_UnderlyingFileLength (filename) >= 0 ? true : false;
}

static qboolean FS_PathHasCustomMdx (const char *mdx_path, int stock_len)
{
	static const char *const rep_exts[] = { ".glb", ".gltf", ".md3" };
	char	alt[MAX_QPATH + 16];
	size_t	plen;
	int		len, i;

	if (!mdx_path || !mdx_path[0])
		return false;

	len = FS_UnderlyingFileLength (mdx_path);
	if (len >= 0 && stock_len > 0 && len != stock_len)
		return true;

	if (snprintf (alt, sizeof(alt), "hires/%s", mdx_path) < (int)sizeof(alt)
		&& FS_UnderlyingFileLength (alt) > 0)
		return true;

	plen = strlen (mdx_path);
	if (plen > 4 && !Q_strcasecmp ((char *)(mdx_path + plen - 4), ".mdx"))
	{
		char stem[MAX_QPATH];
		if (plen - 4 < sizeof(stem))
		{
			memcpy (stem, mdx_path, plen - 4);
			stem[plen - 4] = 0;
			for (i = 0; i < (int)(sizeof(rep_exts) / sizeof(rep_exts[0])); i++)
			{
				if (snprintf (alt, sizeof(alt), "%s%s", stem, rep_exts[i]) < (int)sizeof(alt)
					&& FS_UnderlyingFileLength (alt) > 0)
					return true;
				if (snprintf (alt, sizeof(alt), "hires/%s%s", stem, rep_exts[i]) < (int)sizeof(alt)
					&& FS_UnderlyingFileLength (alt) > 0)
					return true;
			}
		}
	}

	return false;
}

static int FS_WantCrashTeamArmsMode (const char *dir)
{
	cvar_t	*cv;

	if (!FS_IsCrashGamedir (dir))
		return 0;
	cv = Cvar_FindVar ("cl_crash_team_arms");
	if (!cv)
		return 1;
	if (cv->value == 0.0f)
		return 0;
	if (cv->value >= 2.0f)
		return 2;
	return 1;
}

static void FS_RefreshCrashArmsMasks (const char *dir)
{
	int			i;
	unsigned	custom = 0u;
	int			mode = FS_WantCrashTeamArmsMode (dir);

	if (!FS_IsCrashGamedir (dir))
	{
		fs_crash_arms_custom_mask = 0u;
		fs_crash_arms_allow_mask = 0u;
		fs_crash_arms_mode = 0;
		return;
	}

	for (i = 0; i < FS_NUM_CRASH_ARMS_WEAPONS; i++)
	{
		const crash_arms_weapon_t *w = &fs_crash_arms_weapons[i];
		if (FS_PathHasCustomMdx (w->arms_mdx, w->arms_stock_len)
			|| FS_PathHasCustomMdx (w->extra1_mdx, w->extra1_stock_len)
			|| FS_PathHasCustomMdx (w->extra2_mdx, w->extra2_stock_len))
		{
			custom |= (1u << i);
		}
	}

	fs_crash_arms_custom_mask = custom;
	if (!fs_crash_arms_mounted || mode == 0)
	{
		fs_crash_arms_allow_mask = 0u;
		fs_crash_arms_mode = 0;
	}
	else if (mode >= 2)
	{
		fs_crash_arms_allow_mask = FS_ALL_CRASH_ARMS_MASK;
		fs_crash_arms_mode = 2;
	}
	else
	{
		fs_crash_arms_allow_mask = FS_ALL_CRASH_ARMS_MASK & ~custom;
		fs_crash_arms_mode = 1;
	}
}

static qboolean FS_IsBaseGamedirName (const char *dir)
{
	return (!dir || !*dir || !Q_stricmp ((char *)dir, BASEDIRNAME) || !strcmp (dir, "-")) ? true : false;
}

static qboolean FS_IsCrashGamedir (const char *dir)
{
	if (!dir || !dir[0])
		return false;
	return (!Q_strcasecmp ((char *)dir, "crash")
		|| !Q_strcasecmp ((char *)dir, "joybots_crash")) ? true : false;
}

static qboolean FS_FindCrashOptionalPack (const char *dir, const char *pakname, char *out, int out_size)
{
	char		cand[MAX_OSPATH];
	const char	*bdir = (fs_basedir && fs_basedir->string[0]) ? fs_basedir->string : ".";

	if (!pakname || !pakname[0] || !out || out_size <= 0)
		return false;
	out[0] = 0;

#ifdef _WIN32
	{
		char			exedir[MAX_OSPATH];
		unsigned long	len = GetModuleFileNameA (NULL, exedir, (unsigned long)sizeof(exedir));
		if (len > 0 && len < sizeof(exedir))
		{
			char *slash = strrchr (exedir, '\\');
			char *fslash = strrchr (exedir, '/');
			if (fslash && (!slash || fslash > slash))
				slash = fslash;
			if (slash)
				*slash = 0;
			Com_sprintf (cand, sizeof(cand), "%s/%s", exedir, pakname);
			FS_CasePath (cand);
			if (Sys_FileExists (cand))
			{
				Com_sprintf (out, out_size, "%s", cand);
				return true;
			}
		}
	}
#endif

	Com_sprintf (cand, sizeof(cand), "%s/%s", bdir, pakname);
	FS_CasePath (cand);
	if (Sys_FileExists (cand))
	{
		Com_sprintf (out, out_size, "%s", cand);
		return true;
	}

	if (dir && dir[0])
	{
		Com_sprintf (cand, sizeof(cand), "%s/%s/%s", bdir, dir, pakname);
		FS_CasePath (cand);
		if (Sys_FileExists (cand))
		{
			Com_sprintf (out, out_size, "%s", cand);
			return true;
		}
	}

	if (fs_writedir_norm[0])
	{
		Com_sprintf (cand, sizeof(cand), "%s/%s", fs_writedir_norm, pakname);
		FS_CasePath (cand);
		if (Sys_FileExists (cand))
		{
			Com_sprintf (out, out_size, "%s", cand);
			return true;
		}
	}

	return false;
}

static qboolean FS_WantCrashGmanPack (const char *dir)
{
	cvar_t	*cv;

	if (!FS_IsCrashGamedir (dir))
		return false;
	cv = Cvar_FindVar ("cl_crash_gman_vip");
	if (!cv || cv->value == 0.0f)
		return false;
	return true;
}

static qboolean FS_PrependCrashPakFile (const char *pakfile, qboolean is_crash_arms_pak)
{
	pack_t			*pak;
	searchpath_t	*search;

	pak = FS_LoadPackFile (pakfile);
	if (!pak)
		return false;
	search = Z_Malloc (sizeof(searchpath_t));
	search->pack = pak;
	search->gamedir_rank = fs_gamedir_rank;
	search->is_crash_arms_pak = is_crash_arms_pak;
	search->next = fs_searchpaths;
	fs_searchpaths = search;
	return true;
}

static void FS_MaybeMountCrashOptionalPacks (const char *dir)
{
	char	pakfile[MAX_OSPATH];
	int		want_mode = FS_WantCrashTeamArmsMode (dir);

	fs_crash_arms_mounted = false;
	fs_crash_arms_mode = 0;
	fs_crash_arms_allow_mask = 0u;
	fs_crash_arms_custom_mask = 0u;
	fs_crash_gman_mounted = false;

	if (want_mode > 0
		&& FS_FindCrashOptionalPack (dir, "kpx_crash_stock_arms.pak", pakfile, (int)sizeof(pakfile)))
	{
		if (FS_PrependCrashPakFile (pakfile, true))
			fs_crash_arms_mounted = true;
	}

	FS_RefreshCrashArmsMasks (dir);

	if (FS_WantCrashGmanPack (dir)
		&& FS_FindCrashOptionalPack (dir, "kpx_crash_gman.pak", pakfile, (int)sizeof(pakfile)))
	{
		if (FS_PrependCrashPakFile (pakfile, false))
			fs_crash_gman_mounted = true;
	}
}

qboolean FS_CrashTeamArmsPackAvailable (void)
{
	char		pakfile[MAX_OSPATH];
	const char	*curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "crash";
	if (!Q_strncasecmp (curgame, "crash", 5) && !FS_IsCrashGamedir (curgame))
		return false;
	return FS_FindCrashOptionalPack (curgame, "kpx_crash_stock_arms.pak", pakfile, (int)sizeof(pakfile));
}

qboolean FS_CrashTeamArmsActive (void)
{
	return (fs_crash_arms_mounted && fs_crash_arms_allow_mask != 0u) ? true : false;
}

int FS_CrashWeaponArmsGroup (const char *mname)
{
	int slot = FS_CrashWeaponSlot (mname);
	return (slot >= 0) ? fs_crash_arms_weapons[slot].group : 0;
}

qboolean FS_CrashWeaponUsesTeamArms (const char *mname)
{
	int slot;

	if (!fs_crash_arms_mounted)
		return false;
	slot = FS_CrashWeaponSlot (mname);
	if (slot < 0)
		return false;
	return ((fs_crash_arms_allow_mask & (1u << slot)) != 0u) ? true : false;
}

qboolean FS_CrashWeaponIsCustom (const char *mname)
{
	int slot = FS_CrashWeaponSlot (mname);
	if (slot < 0)
		return false;
	return ((fs_crash_arms_custom_mask & (1u << slot)) != 0u) ? true : false;
}

qboolean FS_CrashGmanPackAvailable (void)
{
	char	pakfile[MAX_OSPATH];
	const char *curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "crash";
	return FS_FindCrashOptionalPack (curgame, "kpx_crash_gman.pak", pakfile, (int)sizeof(pakfile));
}

qboolean FS_CrashGmanActive (void)
{
	return fs_crash_gman_mounted;
}

void FS_SyncCrashOptionalPacks (void)
{
	const char	*curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "";
	char		pakfile[MAX_OSPATH];
	int			want_arms_mode;
	qboolean	want_gman;

	want_arms_mode = (FS_WantCrashTeamArmsMode (curgame) > 0
		&& FS_FindCrashOptionalPack (curgame, "kpx_crash_stock_arms.pak", pakfile, (int)sizeof(pakfile)))
		? FS_WantCrashTeamArmsMode (curgame) : 0;
	want_gman = (FS_WantCrashGmanPack (curgame)
		&& FS_FindCrashOptionalPack (curgame, "kpx_crash_gman.pak", pakfile, (int)sizeof(pakfile))) ? true : false;

	if (want_arms_mode != fs_crash_arms_mode
		|| want_gman != fs_crash_gman_mounted)
	{
		FS_RebuildGameSearchPaths (curgame);
	}
	else if (FS_IsCrashGamedir (curgame))
	{
		FS_RefreshCrashArmsMasks (curgame);
	}
}

void FS_SetGamedir (char *dir)
{
	searchpath_t	*next;
	const char		*name, *problem;

	problem = FS_GamedirProblem (dir);
	if (problem)
	{
		Com_Printf ("Not a usable game directory: %s\n", problem);
		Cvar_FullSet ("game", Cvar_VariableString ("gamedir"), CVAR_LATCH|CVAR_SERVERINFO);
		return;
	}

	CL_WriteConfiguration ();
	CL_GamedirChange ();
	fs_gamedir_changed = true;

	S_AsyncWait ();		// the loader thread reads the search path that follows

	//
	// free up any current game dir info
	//
	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
			FS_FreePack (fs_searchpaths->pack);
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_gamedir_rank = fs_base_gamedir_rank;
	fs_active_gamedir_rank = fs_base_gamedir_rank;

	// an empty name (or "main", or kpded2's ClientLoadNewPAK "-" sentinel) is the base game directory
	name = FS_IsBaseGamedirName (dir) ? BASEDIRNAME : dir;
	FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (name));
	Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s/%s", fs_basedir->string, name);

	if (FS_IsBaseGamedirName (dir))
	{
		fs_crash_arms_mounted = false;
		fs_crash_gman_mounted = false;
		FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (BASEDIRNAME));
		Com_sprintf (fs_read_gamedir, sizeof(fs_read_gamedir), "%s/%s", fs_basedir->string, BASEDIRNAME);
		if (fs_writedir_norm[0])
		{
			FS_CheckPathLength ("kp_writedir", fs_writedir_norm, 1 + (int)strlen (BASEDIRNAME));
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s/%s", fs_writedir_norm, BASEDIRNAME);
		}
		else
		{
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s", fs_read_gamedir);
		}
		Cvar_FullSet ("gamedir", "", CVAR_SERVERINFO|CVAR_NOSET);
		Cvar_FullSet ("game", "", CVAR_LATCH|CVAR_SERVERINFO);
		if (!fs_writedir_norm[0] && Sys_HomeDir ()[0])
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s", FS_BaseGamedir ());
		if (fs_server_modstack_active)
			FS_MountPackList (fs_server_modstack, false);
		else
			FS_AddPackDirs ();
	}
	else if (fs_remote_mod_active && !fs_server_modstack_active)
	{
		/* Connected to a remote non-KPX mod server (e.g. crash_xmas on kpded 2.3):
		 * mount only pure client asset packs (packs/*) BELOW the remote server's mod
		 * and skip top-level mods checked in kp_packdirs so e.g. crash/pak1.pak cannot
		 * shadow crash_xmas/pak1.pak or its pak.cfg. */
		FS_AddRemoteAssetPackDirs ();
		FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (dir));
		Cvar_FullSet ("gamedir", dir, CVAR_SERVERINFO|CVAR_NOSET);
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va("%s/%s", fs_cddir->string, dir) );
		FS_AddBaseAndWriteGameDir (dir);
		if (!fs_writedir_norm[0])
			FS_AddHomeDirectory (dir);
		FS_MaybeMountCrashOptionalPacks (dir);
		fs_active_gamedir_rank = fs_gamedir_rank;
	}
	else
	{
		FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (dir));
		Cvar_FullSet ("gamedir", dir, CVAR_SERVERINFO|CVAR_NOSET);
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va("%s/%s", fs_cddir->string, dir) );
		FS_AddBaseAndWriteGameDir (dir);
		if (!fs_writedir_norm[0])
			FS_AddHomeDirectory (dir);
		FS_MaybeMountCrashOptionalPacks (dir);
		fs_active_gamedir_rank = fs_gamedir_rank;
		if (fs_server_modstack_active)
			FS_MountPackList (fs_server_modstack, false);
		else
			FS_AddPackDirs ();
	}
	KPLOG (LA_FS, LL_INFO, "fs.gamedir", "game=%s", KPLog_Q (name));
}

static qboolean FS_PackDirSafe (const char *dir)
{
	return FS_ModDirSafe (dir);
}

const char *FS_Basedir (void)
{
	return (fs_basedir && fs_basedir->string[0]) ? fs_basedir->string : ".";
}

const char *FS_WriteBasedir (void)
{
	if (fs_writedir_norm[0])
		return fs_writedir_norm;
	return FS_Basedir ();
}

static qboolean FS_BasedirWritable (void)
{
	const char	*bdir = FS_Basedir ();
	char		probe[MAX_OSPATH + 32];
	FILE		*f;

	if (!fs_writedir_norm[0])
		return true;
	if (fs_basedir_dl_probed && !Q_stricmp ((char *)fs_basedir_dl_probed_path, (char *)bdir))
		return fs_basedir_dl_writable;

	fs_basedir_dl_probed = true;
	Com_sprintf (fs_basedir_dl_probed_path, sizeof(fs_basedir_dl_probed_path), "%s", bdir);
	Com_sprintf (probe, sizeof(probe), "%s/%s/.kpx_dl_write_test.tmp", bdir, BASEDIRNAME);
	FS_CreatePath (probe);
	f = FS_fopen (probe, "wb");
	if (f)
	{
		fclose (f);
		FS_remove (probe);
		fs_basedir_dl_writable = true;
	}
	else
	{
		fs_basedir_dl_writable = false;
	}
	return fs_basedir_dl_writable;
}

const char *FS_DownloadBasedir (void)
{
	if (fs_writedir_norm[0] && FS_BasedirWritable ())
		return FS_Basedir ();
	return FS_WriteBasedir ();
}

const char *FS_DownloadBaseGamedir (void)
{
	static char	dir[MAX_OSPATH];

	if (fs_writedir_norm[0])
	{
		const char *root = FS_BasedirWritable () ? FS_Basedir () : fs_writedir_norm;
		Com_sprintf (dir, sizeof(dir), "%s/%s", root, BASEDIRNAME);
		return dir;
	}
	return FS_BaseGamedir ();
}

const char *FS_DownloadGamedir (void)
{
	if (fs_writedir_norm[0] && FS_BasedirWritable ())
		return FS_ReadGamedir ();
	return FS_Gamedir ();
}

void FS_MountDownloadedPak (const char *packfile)
{
	const char		*curgame;
	char			norm[MAX_OSPATH];
	searchpath_t	*sp;
	pack_t			*pak;

	if (!packfile || !packfile[0])
		return;

	curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "";
	if (!FS_IsBaseGamedirName (curgame))
		FS_RebuildGameSearchPaths (curgame);

	Com_sprintf (norm, sizeof(norm), "%s", packfile);
	FS_CasePath (norm);
	for (sp = fs_searchpaths; sp; sp = sp->next)
	{
		if (sp->pack && FS_PathsEqual (sp->pack->filename, norm))
			return;
	}

	S_AsyncWait ();
	pak = FS_LoadPackFile (norm);
	if (!pak)
		return;
	sp = Z_Malloc (sizeof(searchpath_t));
	sp->pack = pak;
	sp->gamedir_rank = (fs_active_gamedir_rank > 0) ? fs_active_gamedir_rank : fs_gamedir_rank;
	sp->next = fs_searchpaths;
	fs_searchpaths = sp;
	FS_RefreshCrashArmsMasks (curgame);
	CM_SourcesChanged ();
	CL_SearchPathsChanged ();
}

qboolean FS_ModDirSafe (const char *dir)
{
	const char	*p;
	int			len = 0, slashes = 0;

	if (!dir || !dir[0])
		return false;
	for (p = dir; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		len++;
		if (len > 48)
			return false;
		if (c == '/')
		{
			slashes++;
			if (slashes > 1 || p == dir || p[1] == 0)
				return false;
			if (Q_strncasecmp ((char *)dir, "packs/", 6) != 0)
				return false;
			continue;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			  (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return false;
	}
	if (strstr (dir, "..") != NULL)
		return false;
	if (!Q_strcasecmp ((char *)dir, BASEDIRNAME) || !Q_strcasecmp ((char *)dir, "packs"))
		return false;
	return true;
}

static void FS_MountPackList (const char *pack_str, qboolean asset_packs_only)
{
	char		saved_gamedir[MAX_OSPATH];
	char		saved_read_gamedir[MAX_OSPATH];
	char		list[1024];
	char		mounted[32][64];
	int			nmounted = 0;
	char		*p, *semi;

	if (!pack_str || !pack_str[0])
		return;

	Com_sprintf (saved_gamedir, sizeof(saved_gamedir), "%s", fs_gamedir);
	Com_sprintf (saved_read_gamedir, sizeof(saved_read_gamedir), "%s", fs_read_gamedir);
	Com_sprintf (list, sizeof(list), "%s", pack_str);

	p = list;
	while (p && *p)
	{
		char *end;
		int i, dup = 0;

		semi = strchr (p, ';');
		if (semi)
			*semi++ = 0;
		while (*p == ' ' || *p == '\t')
			p++;
		end = p + strlen (p);
		while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;

		if (!*p)
		{
			p = semi;
			continue;
		}
		if (!FS_ModDirSafe (p))
		{
			Com_Printf ("WARNING: ignoring unsafe modstack entry \"%s\"\n", p);
			p = semi;
			continue;
		}
		if (asset_packs_only && Q_strncasecmp (p, "packs/", 6) != 0)
		{
			p = semi;
			continue;
		}
		for (i = 0; i < nmounted; i++)
		{
			if (!Q_strcasecmp (mounted[i], p))
			{
				dup = 1;
				break;
			}
		}
		if (!dup && nmounted < 32)
		{
			Com_sprintf (mounted[nmounted], sizeof(mounted[0]), "%s", p);
			nmounted++;
			FS_AddGameDirectoryInternal (va ("%s/%s", fs_basedir->string, p), true);
			if (fs_writedir_norm[0])
				FS_AddGameDirectoryInternal (va ("%s/%s", fs_writedir_norm, p), false);
		}
		p = semi;
	}

	Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s", saved_gamedir);
	Com_sprintf (fs_read_gamedir, sizeof(fs_read_gamedir), "%s", saved_read_gamedir);
}

static void FS_AddRemoteAssetPackDirs (void)
{
	cvar_t	*packs;

	if (fs_server_modstack_active)
		return;
	packs = Cvar_Get ("kp_packdirs", "", 0);
	if (!packs || !packs->string[0])
		return;
	FS_MountPackList (packs->string, true);
}

static void FS_RebuildGameSearchPaths (const char *dir)
{
	searchpath_t	*next;

	S_AsyncWait ();		// the loader thread reads the search path that follows

	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
			FS_FreePack (fs_searchpaths->pack);
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_gamedir_rank = fs_base_gamedir_rank;
	fs_active_gamedir_rank = fs_base_gamedir_rank;

	if (FS_IsBaseGamedirName (dir))
	{
		fs_crash_arms_mounted = false;
		fs_crash_gman_mounted = false;
		FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (BASEDIRNAME));
		Com_sprintf (fs_read_gamedir, sizeof(fs_read_gamedir), "%s/%s", fs_basedir->string, BASEDIRNAME);
		if (fs_writedir_norm[0])
		{
			FS_CheckPathLength ("kp_writedir", fs_writedir_norm, 1 + (int)strlen (BASEDIRNAME));
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s/%s", fs_writedir_norm, BASEDIRNAME);
		}
		else
		{
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s", fs_read_gamedir);
		}
		if (!fs_writedir_norm[0] && Sys_HomeDir ()[0])
			Com_sprintf (fs_gamedir, sizeof(fs_gamedir), "%s", FS_BaseGamedir ());
		if (fs_server_modstack_active)
			FS_MountPackList (fs_server_modstack, false);
		else
			FS_AddPackDirs ();
	}
	else if (fs_remote_mod_active && !fs_server_modstack_active)
	{
		FS_AddRemoteAssetPackDirs ();
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va ("%s/%s", fs_cddir->string, dir));
		FS_AddBaseAndWriteGameDir (dir);
		if (!fs_writedir_norm[0])
			FS_AddHomeDirectory ((char *)dir);
		FS_MaybeMountCrashOptionalPacks (dir);
		fs_active_gamedir_rank = fs_gamedir_rank;
	}
	else
	{
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va ("%s/%s", fs_cddir->string, dir));
		FS_AddBaseAndWriteGameDir (dir);
		if (!fs_writedir_norm[0])
			FS_AddHomeDirectory ((char *)dir);
		FS_MaybeMountCrashOptionalPacks (dir);
		fs_active_gamedir_rank = fs_gamedir_rank;
		if (fs_server_modstack_active)
			FS_MountPackList (fs_server_modstack, false);
		else
			FS_AddPackDirs ();
	}
	CM_SourcesChanged ();		// a loaded map of the same name may be from the old search paths
	CL_SearchPathsChanged ();
}

void FS_SetRemoteModActive (qboolean active, qboolean rebuild_now)
{
	const char	*curgame;
	cvar_t		*packs;

	if (fs_remote_mod_active == active)
		return;
	fs_remote_mod_active = active;
	if (!rebuild_now || fs_server_modstack_active)
		return;
	curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "";
	if (FS_IsBaseGamedirName (curgame))
		return;
	packs = Cvar_FindVar ("kp_packdirs");
	if (!packs || !packs->string[0])
		return;
	FS_RebuildGameSearchPaths (curgame);
}

/*
================
FS_SetServerModStack

Mounts an ephemeral server-supplied modstack above main/gamedir without altering
the user's local kp_packdirs or triggering vid_restart/snd_restart. Passing NULL
restores the user's local kp_packdirs stack.
================
*/
void FS_SetServerModStack (const char *stack_list)
{
	char		clean[1024];
	char		list[1024];
	char		*p, *semi;
	const char	*curgame;

	curgame = (fs_gamedirvar && fs_gamedirvar->string[0]) ? fs_gamedirvar->string : "";

	if (stack_list == NULL)
	{
		if (!fs_server_modstack_active)
			return;
		fs_server_modstack_active = false;
		fs_server_modstack[0] = 0;
		FS_RebuildGameSearchPaths (curgame);
		return;
	}

	clean[0] = 0;
	Com_sprintf (list, sizeof(list), "%s", stack_list);
	p = list;
	while (p && *p)
	{
		char *end;
		semi = strchr (p, ';');
		if (semi)
			*semi++ = 0;
		while (*p == ' ' || *p == '\t')
			p++;
		end = p + strlen (p);
		while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;
		if (FS_ModDirSafe (p))
		{
			size_t cur = strlen (clean);
			size_t add = strlen (p);
			if (cur + (cur ? 1 : 0) + add < sizeof(clean))
			{
				if (cur)
					strcat (clean, ";");
				strcat (clean, p);
			}
		}
		p = semi;
	}

	if (fs_server_modstack_active && strcmp (fs_server_modstack, clean) == 0)
		return;
	fs_server_modstack_active = true;
	Com_sprintf (fs_server_modstack, sizeof(fs_server_modstack), "%s", clean);
	FS_RebuildGameSearchPaths (curgame);
}

/*
================
FS_AddPackDirs

Mounts semicolon-separated asset pack directories listed in kp_packdirs in order
(later entries override earlier ones), while keeping fs_gamedir unchanged so
configs, saves, and screenshots never write into an asset pack folder.
================
*/
void FS_AddPackDirs (void)
{
	cvar_t		*packs;

	if (fs_server_modstack_active)
		return;
	packs = Cvar_Get ("kp_packdirs", "", 0);
	if (!packs || !packs->string[0])
		return;
	FS_MountPackList (packs->string, false);
}


/*
================
FS_Link_f

Creates a filelink_t
================
*/
void FS_Link_f (void)
{
	filelink_t	*l, **prev;

	if (Cmd_Argc() != 3)
	{
		Com_Printf ("USAGE: link <from> <to>\n");
		return;
	}

	S_AsyncWait ();		// the loader thread reads the links
	CM_SourcesChanged ();	// a loaded map of a linked name may be another file

	// see if the link already exists
	prev = &fs_links;
	for (l=fs_links ; l ; l=l->next)
	{
		if (!strcmp (l->from, Cmd_Argv(1)))
		{
			Z_Free (l->to);
			if (!strlen(Cmd_Argv(2)))
			{	// delete it
				*prev = l->next;
				Z_Free (l->from);
				Z_Free (l);
				return;
			}
			l->to = CopyString (Cmd_Argv(2));
			return;
		}
		prev = &l->next;
	}

	// create a new link
	l = Z_Malloc(sizeof(*l));
	l->next = fs_links;
	fs_links = l;
	l->from = CopyString(Cmd_Argv(1));
	l->fromlength = strlen(l->from);
	l->to = CopyString(Cmd_Argv(2));
}

/*
** FS_ListFiles
*/
char **FS_ListFiles( char *findname, int *numfiles, unsigned musthave, unsigned canthave )
{
	char *s;
	int nfiles = 0;
	char **list = 0;

	FS_CasePath( findname );
	s = Sys_FindFirst( findname, musthave, canthave );
	while ( s )
	{
		if ( s[strlen(s)-1] != '.' )
			nfiles++;
		s = Sys_FindNext( musthave, canthave );
	}
	Sys_FindClose ();

	if ( !nfiles )
		return NULL;

	nfiles++; // add space for a guard
	*numfiles = nfiles;

	list = malloc( sizeof( char * ) * nfiles );
	memset( list, 0, sizeof( char * ) * nfiles );

	s = Sys_FindFirst( findname, musthave, canthave );
	nfiles = 0;
	while ( s )
	{
		if ( s[strlen(s)-1] != '.' )
		{
			list[nfiles] = strdup( s );
			kp_strlwr( list[nfiles] );
			nfiles++;
		}
		s = Sys_FindNext( musthave, canthave );
	}
	Sys_FindClose ();

	return list;
}

static char **FS_AppendUniqueStr (char **list, int *count, int *cap, const char *s)
{
	int i;
	char *dup;

	for (i = 0; i < *count; i++)
	{
		if (!Q_stricmp (list[i], s))
			return list;
	}
	if (*count + 2 > *cap)
	{
		int ncap = (*cap > 0) ? (*cap * 2) : 32;
		list = realloc (list, sizeof (char *) * (size_t)ncap);
		*cap = ncap;
	}
	dup = strdup (s);
#ifdef _WIN32
	strlwr (dup);
#endif
	list[*count] = dup;
	(*count)++;
	list[*count] = NULL;
	return list;
}

/*
** FS_ListSubdirs: lists unique subdirectory names under relpath across all loose dirs and .pak archives.
** Returns NULL if none found; otherwise *numdirs = count + 1 (trailing NULL guard, matching FS_ListFiles).
*/
char **FS_ListSubdirs (const char *relpath, int *numdirs)
{
	searchpath_t	*search;
	char			**list = NULL;
	int				count = 0, cap = 0;
	char			prefix[MAX_QPATH];
	size_t			plen;

	Com_sprintf (prefix, sizeof (prefix), "%s/", relpath);
	plen = strlen (prefix);

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			pack_t *pak = search->pack;
			int i;

			for (i = 0; i < pak->numfiles; i++)
			{
				const char *name = pak->files[i].name;
				const char *rest, *slash;
				char sub[MAX_QPATH];
				size_t len;

				if (Q_strncasecmp (name, prefix, (int)plen) != 0)
					continue;
				rest = name + plen;
				slash = strchr (rest, '/');
				if (!slash)
					continue;
				len = (size_t)(slash - rest);
				if (len == 0 || len >= sizeof (sub))
					continue;
				memcpy (sub, rest, len);
				sub[len] = 0;
				list = FS_AppendUniqueStr (list, &count, &cap, sub);
			}
		}
		else
		{
			char findname[MAX_OSPATH + MAX_QPATH + 16];
			char *s;

#ifdef _WIN32
			Com_sprintf (findname, sizeof (findname), "%s/%s/*.*", search->filename, relpath);
#else
			Com_sprintf (findname, sizeof (findname), "%s/%s/*", search->filename, relpath);
#endif
			FS_CasePath (findname);
			s = Sys_FindFirst (findname, SFF_SUBDIR, 0);
			while (s)
			{
				const char *a = strrchr (s, '/');
				const char *b = strrchr (s, '\\');
				const char *base = (a > b ? a : b);
				base = base ? (base + 1) : s;
				if (base[0] && base[0] != '.' && strcmp (base, "..") != 0)
					list = FS_AppendUniqueStr (list, &count, &cap, base);
				s = Sys_FindNext (SFF_SUBDIR, 0);
			}
			Sys_FindClose ();
		}
	}

	if (!count)
	{
		free (list);
		*numdirs = 0;
		return NULL;
	}
	*numdirs = count + 1;
	return list;
}

static int FS_StrPtrCmp (const void *a, const void *b)
{
	return Q_stricmp (*(const char * const *)a, *(const char * const *)b);
}

static char **FS_AppendStrRaw (char **list, int *count, int *cap, const char *s)
{
	char *dup;

	if (*count + 2 > *cap)
	{
		int ncap = (*cap > 0) ? (*cap * 2) : 64;
		list = realloc (list, sizeof (char *) * (size_t)ncap);
		*cap = ncap;
	}
	dup = strdup (s);
#ifdef _WIN32
	strlwr (dup);
#endif
	list[*count] = dup;
	(*count)++;
	list[*count] = NULL;
	return list;
}

/*
** FS_ListFilesAll: lists unique filenames matching <reldir>/<prefix>*<ext> across all loose dirs and .pak archives.
** Returns base names (no directory prefix). *numfiles = count + 1 (trailing NULL guard, matching FS_ListFiles).
*/
char **FS_ListFilesAll (const char *reldir, const char *prefix, const char *ext, int *numfiles)
{
	searchpath_t	*search;
	char			**list = NULL;
	int				count = 0, cap = 0;
	char			dirprefix[MAX_QPATH];
	size_t			dlen, plen, elen;

	Com_sprintf (dirprefix, sizeof (dirprefix), "%s/", reldir);
	dlen = strlen (dirprefix);
	plen = prefix ? strlen (prefix) : 0;
	elen = ext ? strlen (ext) : 0;

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			pack_t *pak = search->pack;
			int i;

			for (i = 0; i < pak->numfiles; i++)
			{
				const char *name = pak->files[i].name;
				const char *base;
				size_t blen;

				if (Q_strncasecmp (name, dirprefix, (int)dlen) != 0)
					continue;
				base = name + dlen;
				if (strchr (base, '/'))
					continue;
				blen = strlen (base);
				if (plen && Q_strncasecmp (base, prefix, (int)plen) != 0)
					continue;
				if (elen && (blen < elen || Q_stricmp (base + blen - elen, ext) != 0))
					continue;
				list = FS_AppendStrRaw (list, &count, &cap, base);
			}
		}
		else
		{
			char findname[MAX_OSPATH + MAX_QPATH + 16];
			char *s;

			Com_sprintf (findname, sizeof (findname), "%s/%s/%s*%s", search->filename, reldir, prefix ? prefix : "", ext ? ext : "");
			FS_CasePath (findname);
			s = Sys_FindFirst (findname, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM);
			while (s)
			{
				const char *a = strrchr (s, '/');
				const char *b = strrchr (s, '\\');
				const char *base = (a > b ? a : b);
				base = base ? (base + 1) : s;
				if (base[0] && base[0] != '.')
					list = FS_AppendStrRaw (list, &count, &cap, base);
				s = Sys_FindNext (0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM);
			}
			Sys_FindClose ();
		}
	}

	if (!count)
	{
		free (list);
		*numfiles = 0;
		return NULL;
	}
	if (count > 1)
	{
		int i, out = 1;
		qsort (list, (size_t)count, sizeof(list[0]), FS_StrPtrCmp);
		for (i = 1; i < count; i++)
		{
			if (Q_stricmp (list[i], list[out - 1]) == 0)
				free (list[i]);
			else
				list[out++] = list[i];
		}
		count = out;
		list[count] = NULL;
	}
	*numfiles = count + 1;
	return list;
}

/*
** FS_Dir_f
*/
static int FS_DirSortCmp (const void *a, const void *b)
{
	return Q_stricmp (*(const char * const *)a, *(const char * const *)b);
}

void FS_Dir_f( void )
{
	char	*path = NULL;
	char	findname[1024];
	char	wildcard[1024] = "*.*";
	char	**dirnames;
	int		ndirs;
	char	**seen_paths = NULL;
	int		seen_count = 0;

	if ( Cmd_Argc() != 1 )
	{
		if ( !FS_NameInGame( Cmd_Argv( 1 ) ) )
			return;
		strcpy( wildcard, Cmd_Argv( 1 ) );
	}

	while ( ( path = FS_NextPath( path ) ) != NULL )
	{
		char *tmp = findname;
		int p, dup_path = 0;

		for ( p = 0; p < seen_count; p++ )
		{
			if ( !Q_stricmp( seen_paths[p], path ) )
			{
				dup_path = 1;
				break;
			}
		}
		if ( dup_path )
			continue;
		seen_paths = realloc( seen_paths, sizeof( char * ) * (size_t)( seen_count + 1 ) );
		seen_paths[seen_count++] = path;

		Com_sprintf( findname, sizeof(findname), "%s/%s", path, wildcard );

		while ( *tmp != 0 )
		{
			if ( *tmp == '\\' ) 
				*tmp = '/';
			tmp++;
		}
		Com_Printf( "Directory of %s\n", findname );
		Com_Printf( "----\n" );

		if ( ( dirnames = FS_ListFiles( findname, &ndirs, 0, 0 ) ) != 0 )
		{
			int i;
			int n = ndirs - 1;

			if ( n > 1 )
				qsort( dirnames, (size_t)n, sizeof( char * ), FS_DirSortCmp );

			for ( i = 0; i < n; i++ )
			{
				const char *base = strrchr( dirnames[i], '/' );
				base = base ? base + 1 : dirnames[i];
				if ( i == 0 || Q_stricmp( base, strrchr( dirnames[i - 1], '/' ) ? strrchr( dirnames[i - 1], '/' ) + 1 : dirnames[i - 1] ) != 0 )
					Com_Printf( "%s\n", base );

				free( dirnames[i] );
			}
			free( dirnames );
		}
		Com_Printf( "\n" );
	}
	free( seen_paths );
}

/*
============
FS_Path_f

============
*/
void FS_Path_f (void)
{
	searchpath_t	*s;

	Com_Printf ("Current search path:\n");
	for (s=fs_searchpaths ; s ; s=s->next)
	{
		if (s == fs_base_searchpaths)
			Com_PrintfEx (LA_FS, LL_INFO, 0, "----------\n");	// a plain print would be taken for an init ruler (debug)
		if (s->pack)
			Com_Printf ("%s (%i files)\n", s->pack->filename, s->pack->numfiles);
		else
			Com_Printf ("%s\n", s->filename);
	}
}

/*
================
FS_NextPath

Allows enumerating all of the directories in the search path
================
*/
char *FS_NextPath (char *prevpath)
{
	searchpath_t	*s;
	char			*prev;

	if (!prevpath)
		return fs_gamedir;

	prev = fs_gamedir;
	for (s=fs_searchpaths ; s ; s=s->next)
	{
		if (s->pack)
			continue;
		if (prevpath == prev)
			return s->filename;
		prev = s->filename;
	}

	return NULL;
}


void patch_snapshot_f (void);
void patch_create_f (void);


static qboolean FS_DirWritableProbe (const char *dir)
{
	char	main_dir[MAX_OSPATH + 16];
	char	probe[MAX_OSPATH + 64];
	FILE	*f;
	unsigned long pid;

	if (!dir || !dir[0])
		return false;

#ifdef _WIN32
	pid = GetCurrentProcessId ();
#else
	pid = (unsigned long)getpid ();
#endif

	Com_sprintf (main_dir, sizeof(main_dir), "%s/%s", dir, BASEDIRNAME);
	if (FS_FileExists (main_dir))
		Com_sprintf (probe, sizeof(probe), "%s/.kpx_write_probe_%lu.tmp", main_dir, pid);
	else
		Com_sprintf (probe, sizeof(probe), "%s/.kpx_write_probe_%lu.tmp", dir, pid);

	f = FS_fopen (probe, "wb");
	if (!f)
		return false;
	fclose (f);
	FS_remove (probe);
	return true;
}

static qboolean FS_ResolveAbsPath (const char *in, char *out, int out_size)
{
	char	norm[MAX_OSPATH];

	if (!in || !in[0] || !out || out_size <= 0)
		return false;
	FS_NormalizePath (in, norm, sizeof(norm));
	if (!norm[0])
		return false;

#ifdef _WIN32
	{
		char	full[MAX_OSPATH];
		if (_fullpath (full, norm, sizeof(full)))
		{
			FS_NormalizePath (full, out, out_size);
			return out[0] != 0 ? true : false;
		}
	}
#else
	if (norm[0] == '/')
	{
		Com_sprintf (out, out_size, "%s", norm);
		return true;
	}
	{
		char	cwd[MAX_OSPATH];
		if (getcwd (cwd, sizeof(cwd)))
		{
			char joined[MAX_OSPATH * 2];
			snprintf (joined, sizeof(joined), "%s/%s", cwd, norm);
			if (strlen (joined) < (size_t)out_size)
			{
				FS_NormalizePath (joined, out, out_size);
				return out[0] != 0 ? true : false;
			}
		}
	}
#endif
	Com_sprintf (out, out_size, "%s", norm);
	return true;
}

static qboolean FS_ResolveAutoWritedir (char *out, int out_size)
{
	char	base[MAX_OSPATH];
	char	cand[MAX_OSPATH];

	if (!out || out_size <= 0)
		return false;
	out[0] = 0;
	base[0] = 0;

#ifdef _WIN32
	{
		unsigned long n = GetEnvironmentVariableA ("LOCALAPPDATA", base, (unsigned long)sizeof(base));
		if (n > 0 && n < sizeof(base))
		{
			base[n] = 0;
			snprintf (cand, sizeof(cand), "%s/KPX", base);
		}
		else
		{
			n = GetEnvironmentVariableA ("USERPROFILE", base, (unsigned long)sizeof(base));
			if (n > 0 && n < sizeof(base))
			{
				base[n] = 0;
				snprintf (cand, sizeof(cand), "%s/AppData/Local/KPX", base);
			}
			else
				return false;
		}
	}
#else
	{
		const char *xdg = getenv ("XDG_DATA_HOME");
		const char *home = getenv ("HOME");
		if (xdg && xdg[0])
			snprintf (cand, sizeof(cand), "%s/kpx", xdg);
		else if (home && home[0])
			snprintf (cand, sizeof(cand), "%s/.local/share/kpx", home);
		else
			return false;
	}
#endif

	FS_NormalizePath (cand, out, out_size);
	return out[0] != 0 ? true : false;
}

static qboolean FS_IsRelativePath (const char *p)
{
	if (!p || !p[0])
		return true;
#ifdef _WIN32
	if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':')
		return false;
	if ((p[0] == '\\' && p[1] == '\\') || (p[0] == '/' && p[1] == '/'))
		return false;
	return true;
#else
	return (p[0] != '/') ? true : false;
#endif
}

/*
================
FS_InitFilesystem
================
*/
void FS_InitFilesystem (void)
{
	Cmd_AddCommand ("path", FS_Path_f);
	Cmd_AddCommand ("link", FS_Link_f);
	Cmd_AddCommand ("dir", FS_Dir_f );

	//
	// basedir <path>
	// allows the game to run from outside the data tree
	//
	fs_basedir = Cvar_Get ("basedir", ".", CVAR_NOSET);
	FS_CheckPathLength ("basedir", fs_basedir->string, 5);

	//
	// kp_writedir <path>
	// Option 1 separate write directory: keeps all KPX configs, profiles, saves,
	// logs, screenshots, and downloads outside a read-only or separate Kingpin folder.
	//
	fs_writedir_norm[0] = 0;
	fs_read_gamedir[0] = 0;
	fs_basedir_dl_probed = false;
	fs_basedir_dl_writable = false;
	fs_basedir_dl_probed_path[0] = 0;
	fs_writedir = Cvar_Get ("kp_writedir", "", CVAR_NOSET);
	if (fs_writedir && fs_writedir->string[0])
	{
		char	norm[MAX_OSPATH];
		FS_NormalizePath (fs_writedir->string, norm, sizeof(norm));
		if (norm[0] && !FS_PathsEqual (norm, fs_basedir->string))
		{
			char	abs_wd[MAX_OSPATH];
			if (FS_ResolveAbsPath (norm, abs_wd, sizeof(abs_wd)) && !FS_PathTooLong (abs_wd, 5))
				Com_sprintf (norm, sizeof(norm), "%s", abs_wd);
			FS_CheckPathLength ("kp_writedir", norm, 5);
			Com_sprintf (fs_writedir_norm, sizeof(fs_writedir_norm), "%s", norm);
		}
	}
	else if (!FS_DirWritableProbe (fs_basedir->string))
	{
		char	fallback[MAX_OSPATH];
		if (FS_ResolveAutoWritedir (fallback, sizeof(fallback))
			&& !FS_PathsEqual (fallback, fs_basedir->string)
			&& !FS_PathTooLong (fallback, 5))
		{
			char	mkpath[MAX_OSPATH + 16];
			Com_sprintf (fs_writedir_norm, sizeof(fs_writedir_norm), "%s", fallback);
			Com_sprintf (mkpath, sizeof(mkpath), "%s/%s/", fs_writedir_norm, BASEDIRNAME);
			FS_CreatePath (mkpath);
			Cvar_ForceSet ("kp_writedir", fs_writedir_norm);
			fs_basedir_dl_probed = true;
			fs_basedir_dl_writable = false;
			Com_sprintf (fs_basedir_dl_probed_path, sizeof(fs_basedir_dl_probed_path), "%s", fs_basedir->string);
			Com_Printf ("KPX: basedir \"%s\" is not writable; using \"%s\" for kp_writedir.\n",
				fs_basedir->string, fs_writedir_norm);
		}
	}

	//
	// cddir <path>
	// Logically concatenates the cddir after the basedir for
	// allows the game to run from outside the data tree
	//
	fs_cddir = Cvar_Get ("cddir", "", CVAR_NOSET);
	if (fs_cddir->string[0] && FS_IsRelativePath (fs_cddir->string))
	{
		char	abs_cd[MAX_OSPATH];
		if (FS_ResolveAbsPath (fs_cddir->string, abs_cd, sizeof(abs_cd)) && !FS_PathTooLong (abs_cd, 5))
			Cvar_ForceSet ("cddir", abs_cd);
	}
	if (fs_cddir->string[0])
		FS_CheckPathLength ("cddir", fs_cddir->string, 5);

	// Anchor Sys_LogDir to kp_writedir (or writable basedir if exe_dir is read-only)
	// before KPLog_InitCvars / Sys_CrashReport open files or CWD changes.
	if (fs_writedir_norm[0])
	{
		char	mkpath[MAX_OSPATH + 16];
		Com_sprintf (mkpath, sizeof(mkpath), "%s/", fs_writedir_norm);
		FS_CreatePath (mkpath);
		Sys_SetLogDir (fs_writedir_norm);
	}
	else
	{
		const char *cur_logdir = Sys_LogDir ();
		if (cur_logdir && cur_logdir[0]
			&& !FS_PathsEqual (cur_logdir, fs_basedir->string)
			&& !FS_DirWritableProbe (cur_logdir))
		{
			char	abs_bd[MAX_OSPATH];
			if (FS_ResolveAbsPath (fs_basedir->string, abs_bd, sizeof(abs_bd)))
				Sys_SetLogDir (abs_bd);
			else
				Sys_SetLogDir (fs_basedir->string);
		}
		else if (cur_logdir && cur_logdir[0] && FS_IsRelativePath (cur_logdir))
		{
			char	abs_ld[MAX_OSPATH];
			if (FS_ResolveAbsPath (cur_logdir, abs_ld, sizeof(abs_ld)))
				Sys_SetLogDir (abs_ld);
		}
	}

	// Classic 1999 mod DLLs (e.g. crash/gamex86.dll) open read-only configs via
	// CWD-relative fopen("crash/crash.cfg", "r"), and stock/mod game DLLs build
	// basedir + "/" + gamedir + "/navdata/" + map + ".nav" in 64-byte stack buffers
	// (checked by SV_CheckGamePaths). Once Sys_LogDir, kp_writedir, and cddir are
	// anchored to absolute paths, point CWD at basedir and keep basedir = "." (1 char)
	// so Steam / long install paths never overflow game DLL buffers or fail SV_CheckGamePaths.
	if (fs_basedir->string[0] && Sys_FileExists (fs_basedir->string))
	{
		char		abs_bd[MAX_OSPATH];
		const char	*target_bd = fs_basedir->string;
		qboolean	switched = false;

		if (FS_ResolveAbsPath (fs_basedir->string, abs_bd, sizeof(abs_bd)))
			target_bd = abs_bd;
#ifdef _WIN32
		switched = SetCurrentDirectoryA (target_bd) ? true : false;
#else
		switched = (chdir (target_bd) == 0) ? true : false;
#endif
		if (switched)
		{
			if (strcmp (fs_basedir->string, ".") != 0)
				Cvar_ForceSet ("basedir", ".");
			if (fs_basedir_dl_probed)
				Com_sprintf (fs_basedir_dl_probed_path, sizeof(fs_basedir_dl_probed_path), ".");
		}
		else if (FS_IsRelativePath (fs_basedir->string) && target_bd == abs_bd && !FS_PathTooLong (abs_bd, 5))
		{
			Cvar_ForceSet ("basedir", abs_bd);
		}
	}

	if (fs_cddir->string[0])
		FS_AddGameDirectory (va("%s/main", fs_cddir->string) );

	//
	// start up with main by default (base read-only dir, plus write overlay if kp_writedir active)
	//
	FS_AddBaseAndWriteGameDir (BASEDIRNAME);

	if (!fs_writedir_norm[0])
		FS_AddHomeDirectory (BASEDIRNAME);

	// any set gamedirs will be freed up to here
	fs_base_searchpaths = fs_searchpaths;
	fs_base_gamedir_rank = fs_gamedir_rank;
	fs_active_gamedir_rank = fs_base_gamedir_rank;
	fs_remote_mod_active = false;

	// check for game override
	fs_gamedirvar = Cvar_Get ("game", "", CVAR_LATCH|CVAR_SERVERINFO);
	if (fs_gamedirvar->string[0])
		FS_SetGamedir (fs_gamedirvar->string);
	else
		FS_AddPackDirs ();
	fs_gamedir_changed = false;

	Cmd_AddCommand ("patch_snapshot", patch_snapshot_f);
	patch_snapshotfile = Cvar_Get ("patch_snapshotfile", "..\\snapshot.txt", 0);
	Cmd_AddCommand ("patch_create", patch_create_f);
}


/*
patch_snapshot and patch_create list the files of the main folder and compare two such lists. They use the Windows
CRT's directory functions, so other platforms have the commands without the work.
*/
#ifdef _WIN32

#include <io.h>

/* patch_snapshot_walk: walks a directory tree below `dir` and writes one line per file:
   "name" time size checksum (the checksum stays unset when the file cannot be loaded) */
void patch_snapshot_walk (FILE **f, char *dir)
{
	char		path7[MAX_OSPATH];
	char		path29[MAX_OSPATH];
	int			unusedn = 0;
	char		**list8;
	int			numfilesj;
	char		namek[MAX_OSPATH];
	int			checksum;
	int			i;
	int			len;
	void		*bufj;
	struct _finddata_t	fileinfo;

	strcpy (path7, dir);
	strcat (path7, "/*.*");
	list8 = FS_ListFiles (path7, &numfilesj, 0, 0);
	if (!list8)
		return;

	for (i = 0; i < numfilesj - 1; i++)
	{
		if (list8[i][strlen (list8[i]) - 4] == '.')
			continue;
		strcpy (path29, dir);
		strcat (path29, "/");
		if (strrchr (list8[i], '/'))
			strcat (path29, strrchr (list8[i], '/') + 1);
		else
			strcat (path29, list8[i]);
		patch_snapshot_walk (f, path29);
	}

	for (i = 0; i < numfilesj - 1; i++)
	{
		if (list8[i][strlen (list8[i]) - 4] != '.')
		{
			free (list8[i]);
			continue;
		}
		{
			strcpy (namek, ".");
			strcat (namek, strstr (list8[i], "./"));
			len = FS_LoadFile (namek, &bufj);
			if (len > -1)
			{
				checksum = Com_BlockChecksum (bufj, len);
				FS_FreeFile (bufj);
			}
			strcpy (namek, strstr (list8[i], "./") + 2);
			_findfirst (list8[i], &fileinfo);
			// time_write is 64 bits on every build: written as long long, read back by patch_create with %lld
			fprintf (*f, "\"%s\" %lld %i %i\n", namek, (long long)fileinfo.time_write, (int)fileinfo.size, checksum);
			free (list8[i]);
		}
	}

	Com_Printf (".");
	SCR_UpdateScreen ();
}

void patch_snapshot_f (void)
{
	char	dir[MAX_OSPATH];

	{
	FILE	*f;

	f = fopen (patch_snapshotfile->string, "w");
	if (!f)
	{
		Com_Printf ("Unable to open %s for writing\n", patch_snapshotfile->string);
	}
	else
	{
		Com_Printf ("Taking snapshot of current files to: %s\n\nThis may take a few minutes.\n\n", patch_snapshotfile->string);
		strcpy (dir, "./main");
		patch_snapshot_walk (&f, dir);
		Com_Printf ("\ndone.\n");
		fclose (f);
	}
	}
}

/* patch_create_walk: walks the tree below `dir` like patch_snapshot_walk; a file that is in the snapshot
   list (files[0..numfiles-1], matched by name) is dropped from it, every other file is listed in the patch file and announced */
void patch_create_walk (FILE **f, char *dir, char **files, int numfiles)
{
	int			unusedo = 0;
	char		**list9;
	int			listcountm;
	char		namel[1024];
	char		path27[1024];
	char		path[1024];
	int			unused2;
	int			i;
	int			j;
	struct _finddata_t	fileinfom;

	strcpy (path, dir);
	strcat (path, "/*.*");
	list9 = FS_ListFiles (path, &listcountm, 0, 0);
	if (!list9)
		return;

	for (i = 0; i < listcountm - 1; i++)
	{
		if (list9[i][strlen (list9[i]) - 4] == '.')
			continue;
		strcpy (path27, dir);
		strcat (path27, "/");
		if (strrchr (list9[i], '/'))
			strcat (path27, strrchr (list9[i], '/') + 1);
		else
			strcat (path27, list9[i]);
		patch_create_walk (f, path27, files, numfiles);
	}

	for (i = 0; i < listcountm - 1; i++)
	{
		if (list9[i][strlen (list9[i]) - 4] != '.')
		{
			free (list9[i]);
			continue;
		}
		strcpy (namel, strstr (list9[i], "./") + 2);
		_findfirst (list9[i], &fileinfom);
		unused2 = 0;
		for (j = 0; j < numfiles; j++)
		{
			if (files[j] && strcmp (namel, files[j]) == 0)
			{
				free (files[j]);
				files[j] = 0;
				goto next;
			}
		}
		fprintf (*f, "%s\n", strstr (list9[i], "./") + 2);
		Com_Printf ("\nAdding %s.", strstr (list9[i], "./") + 2);
		SCR_UpdateScreen ();
next:
		free (list9[i]);
	}

	Com_Printf (".");
	SCR_UpdateScreen ();
}

#define PATCH_MAX_FILES	20000	/* the files patch_create_f keeps from the snapshot */

/* one line of the snapshot file, as patch_create_f reads it (1040 bytes each) */
typedef struct
{
	char	name[1024];
	long long	time;
	int		size;
	int		checksum;
} patchentry_t;

/* patch_create_f: reads the snapshot written by patch_snapshot, drops the entries whose file is unchanged, lists every
   new / changed file in ..\patch.txt (patch_create_walk) and the files that are gone in ..\deleted.bat */
void patch_create_f (void)
{
	int			numfiles8;
	char		**files;
	char		skip;
	int			il, c;
	FILE		*f;
	char		path[1024];
	void		*buf8;
	int			len;
	int			checksum8;
	float		timediff;
	char		fullname8[1024];
	patchentry_t	*entry;
	struct _finddata_t	fileinfo0;

	numfiles8 = 0;
	f = fopen (patch_snapshotfile->string, "r");
	if (!f)
	{
		Com_Printf ("Unable to open %s for reading\n", patch_snapshotfile->string);
		return;
	}
	Com_Printf ("Creating patch file listing..\n");
	Com_Printf ("Reading snapshot..");
	files = malloc (PATCH_MAX_FILES * sizeof(char *));

	// one line per file: "name" time size checksum. A line that is cut short, a name that does not fit or more lines than the table
	// holds end the list there
	while (numfiles8 < PATCH_MAX_FILES)
	{
		if (fread (&skip, 1, 1, f) != 1)
			break;
		entry = malloc (sizeof(patchentry_t));
		for (il = 0 ; il < (int)sizeof(entry->name) - 1 ; il++)
		{
			c = fgetc (f);
			if (c == EOF || c == '"')
				break;
			entry->name[il] = (char)c;
		}
		if (c != '"' || fscanf (f, "%lld %i %i\n", &entry->time, &entry->size, &entry->checksum) != 3)
		{
			free (entry);
			break;
		}
		entry->name[il] = 0;
		files[numfiles8] = (char *)entry;
		if (numfiles8 % 100 == 0)
		{
			Com_Printf (".");
			SCR_UpdateScreen ();
		}
		if (_findfirst (entry->name, &fileinfo0) != -1)
		{
			timediff = 0;
			if (entry->size != fileinfo0.size || timediff != 0)
			{
				Com_Printf ("\n%s", entry->name);
				free (files[numfiles8]);
				continue;
			}
			Com_sprintf (fullname8, sizeof(fullname8), "../%s", entry->name);
			len = FS_LoadFile (fullname8, &buf8);
			if (len > -1)
			{
				checksum8 = Com_BlockChecksum (buf8, len);
				FS_FreeFile (buf8);
				if (checksum8 != entry->checksum)
				{
					Com_Printf ("\n%s", entry->name);
					free (files[numfiles8]);
					continue;
				}
			}
		}
		numfiles8++;
	}
	Com_Printf ("\n\ndone.\n\n");
	fclose (f);

	sprintf (path, "..\\patch.txt");
	f = fopen (path, "w");
	if (!f)
	{
		Com_Printf ("Unable to open %s for reading\n", path);
		return;
	}
	fprintf (f, "leave_this_line\n");
	Com_Printf ("Looking for new/changed files..");
	patch_create_walk (&f, "./main", files, numfiles8);
	Com_Printf ("\n\ndone.\n\n");
	fclose (f);

	Com_Printf ("Recording deleted files..");
	sprintf (path, "..\\deleted.bat");
	f = fopen (path, "w");
	if (!f)
	{
		Com_Printf ("Unable to open %s for reading\n", path);
		return;
	}
	for (il = 0; il < numfiles8; il++)
	{
		if (files[il])
		{
			fprintf (f, "del %s\n", files[il]);
			free (files[il]);
			files[il] = 0;
		}
	}
	Com_Printf (" done.\n");
	free (files);
	fclose (f);
	Com_Printf ("\nPatch complete.\n\n");
}
#else	// !_WIN32

void patch_snapshot_f (void)
{
	Com_Printf ("patch_snapshot is only available on Windows\n");
}

void patch_create_f (void)
{
	Com_Printf ("patch_create is only available on Windows\n");
}

#endif	// _WIN32

#define KP_STOCK_MAP_MTIME	930700800u	/* 1999-06-30 00:00:00 UTC (Kingpin retail release) */

static qboolean FS_PathIsStockPak0 (const char *pakpath)
{
	size_t len;
	const char *base;

	if (!pakpath || !pakpath[0])
		return false;
	base = pakpath;
	{
		const char *p;
		for (p = pakpath; *p; p++)
		{
			if (*p == '/' || *p == '\\')
				base = p + 1;
		}
	}
	len = strlen (base);
	return (len == 8 && Q_strcasecmp ((char *)base, "pak0.pak") == 0) ? true : false;
}

static unsigned int FS_GetHandleMtime (FILE *f, qboolean from_pak, const char *pak_msg)
{
	if (from_pak && pak_msg)
	{
		/* FS_OpenFile formats pak_msg as "PackFile: <pak->filename> : <filename>\n" */
		const char *p = pak_msg;
		if (strncmp (p, "PackFile: ", 10) == 0)
		{
			char pakpath[MAX_OSPATH];
			const char *sep = strstr (p + 10, " : ");
			size_t plen = sep ? (size_t)(sep - (p + 10)) : strlen (p + 10);
			if (plen >= sizeof(pakpath))
				plen = sizeof(pakpath) - 1;
			memcpy (pakpath, p + 10, plen);
			pakpath[plen] = 0;
			if (FS_PathIsStockPak0 (pakpath))
				return KP_STOCK_MAP_MTIME;
		}
		else if (FS_PathIsStockPak0 (pak_msg))
		{
			return KP_STOCK_MAP_MTIME;
		}
	}

	if (!f)
		return 0u;
#ifdef _WIN32
	{
		struct __stat64 st;
		int fd = _fileno (f);
		if (fd >= 0 && _fstat64 (fd, &st) == 0 && st.st_mtime >= 852076800 && st.st_mtime <= 4294967000LL)
			return (unsigned int)st.st_mtime;
	}
#else
	{
		struct stat st;
		int fd = fileno (f);
		if (fd >= 0 && fstat (fd, &st) == 0 && st.st_mtime >= 852076800 && (unsigned long long)st.st_mtime <= 4294967000ULL)
			return (unsigned int)st.st_mtime;
	}
#endif
	return 0u;
}

/*
===========
FS_ReadBspMetaEx

Reads only the 16-byte BSP header + LUMP_ENTITIES (works for loose .bsp and .pak entries,
and both IBSP and QBSP v38) to extract worldspawn "message", gamemode spawn flags, and
file modification timestamp without loading full map geometry.
===========
*/
qboolean FS_ReadBspMetaEx (const char *bspname, char *out_title, int title_size, int *out_flags, unsigned int *out_mtime)
{
	char	path[MAX_QPATH];
	char	msg[MAX_OSPATH * 2 + 64];
	FILE	*f = NULL;
	int		frompak = 0;
	int		filelen;
	long	base_ofs;
	int		hdr[4];		/* ident, version, ent_ofs, ent_len */
	int		read_len;
	char	*buf;

	if (out_title && title_size > 0)
		out_title[0] = 0;
	if (out_flags)
		*out_flags = 0;
	if (out_mtime)
		*out_mtime = 0u;
	if (!bspname || !bspname[0])
		return false;

	Com_sprintf (path, sizeof(path), "maps/%s.bsp", bspname);
	filelen = FS_OpenFile (path, &f, &frompak, msg, sizeof(msg), false);
	if (filelen < 16 || !f)
	{
		if (f)
			FS_FCloseFile (f);
		return false;
	}

	base_ofs = ftell (f);
	if (base_ofs < 0 || fread (hdr, sizeof(int), 4, f) != 4)
	{
		FS_FCloseFile (f);
		return false;
	}

	if ((hdr[0] != IDBSPHEADER && hdr[0] != IDQBSPHEADER) || hdr[1] != BSPVERSION)
	{
		FS_FCloseFile (f);
		return false;
	}

	if (out_mtime)
		*out_mtime = FS_GetHandleMtime (f, frompak != 0, msg);

	if (!out_title && !out_flags)
	{
		FS_FCloseFile (f);
		return true;
	}

	if (hdr[2] < 16 || hdr[3] <= 0 || hdr[2] + hdr[3] > filelen)
	{
		FS_FCloseFile (f);
		return true;
	}

	read_len = hdr[3];
	if (read_len > 524288)
		read_len = 524288;

	buf = (char *)malloc ((size_t)read_len + 1);
	if (!buf)
	{
		FS_FCloseFile (f);
		return true;
	}

	if (fseek (f, base_ofs + hdr[2], SEEK_SET) == 0)
	{
		size_t got = fread (buf, 1, (size_t)read_len, f);
		buf[got] = 0;
		KP_Vote_ParseEntLump (buf, (int)got, out_title, title_size, out_flags);
	}

	free (buf);
	FS_FCloseFile (f);
	return true;
}

qboolean FS_ReadBspMeta (const char *bspname, char *out_title, int title_size, int *out_flags)
{
	return FS_ReadBspMetaEx (bspname, out_title, title_size, out_flags, NULL);
}

static qboolean FS_StatLocalPath (const char *ospath, unsigned int *out_size, unsigned int *out_mtime)
{
#ifdef _WIN32
	struct __stat64 st;
	if (_stat64 (ospath, &st) != 0 || st.st_size < 16)
		return false;
	if (out_size)
		*out_size = (st.st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (unsigned int)st.st_size;
	if (out_mtime)
		*out_mtime = (st.st_mtime >= 852076800 && st.st_mtime <= 4294967000LL) ? (unsigned int)st.st_mtime : 0u;
	return true;
#else
	struct stat st;
	if (stat (ospath, &st) != 0 || st.st_size < 16)
		return false;
	if (out_size)
		*out_size = ((unsigned long long)st.st_size > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (unsigned int)st.st_size;
	if (out_mtime)
		*out_mtime = (st.st_mtime >= 852076800 && (unsigned long long)st.st_mtime <= 4294967000ULL) ? (unsigned int)st.st_mtime : 0u;
	return true;
#endif
}

/*
===========
FS_StatBsp

Lightweight size + mtime lookup for maps/<bspname>.bsp matching FS_OpenFile search order
without opening or reading loose BSP files (uses stat() for loose files and in-memory
packfile_t directory for .pak entries).
===========
*/
qboolean FS_StatBsp (const char *bspname, unsigned int *out_size, unsigned int *out_mtime)
{
	char			path[MAX_QPATH];
	char			netpath[MAX_OSPATH + MAX_QPATH + 16];
	filelink_t		*link;
	searchpath_t	*search;

	if (out_size)
		*out_size = 0u;
	if (out_mtime)
		*out_mtime = 0u;
	if (!bspname || !bspname[0])
		return false;

	Com_sprintf (path, sizeof(path), "maps/%s.bsp", bspname);

	for (link = fs_links; link; link = link->next)
	{
		if (!strncmp (path, link->from, link->fromlength))
		{
			if (snprintf (netpath, sizeof(netpath), "%s%s", link->to, path + link->fromlength) < (int)sizeof(netpath))
				return FS_StatLocalPath (netpath, out_size, out_mtime);
			return false;
		}
	}

	for (search = fs_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			pack_t *pak = search->pack;
			int i = FS_PakFindEntry (pak, path, false);
			if (i >= 0)
			{
				if (pak->files[i].filelen < 16)
					return false;
				if (out_size)
					*out_size = (unsigned int)pak->files[i].filelen;
				if (out_mtime)
				{
					FS_PakLock (pak);
					*out_mtime = FS_GetHandleMtime (pak->handle, true, pak->filename);
					FS_PakUnlock (pak);
				}
				return true;
			}
		}
		else
		{
			if (snprintf (netpath, sizeof(netpath), "%s/%s", search->filename, path) < (int)sizeof(netpath)
				&& FS_StatLocalPath (netpath, out_size, out_mtime))
				return true;
		}
	}

	return false;
}
