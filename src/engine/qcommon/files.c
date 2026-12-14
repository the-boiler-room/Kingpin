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
#include "qcommon.h"
#include "cl_votecore.h"
#ifdef _WIN32
#include <stdlib.h>
#endif

/* data defined in this file */

char	fs_last_file[64];
char	fs_lastfile_set = 0;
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
} packfile_t;

typedef struct pack_s
{
	char	filename[MAX_OSPATH];
	FILE	*handle;
	int		numfiles;
	packfile_t	*files;
} pack_t;

char	fs_gamedir[MAX_OSPATH];
static char	fs_read_gamedir[MAX_OSPATH];
static char	fs_writedir_norm[MAX_OSPATH];
cvar_t	*fs_basedir;
cvar_t	*fs_cddir;
cvar_t	*fs_gamedirvar;
static cvar_t	*fs_writedir;
qboolean	fs_exec_autoexec_as_stufftext = false;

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
	struct searchpath_s *next;
} searchpath_t;

searchpath_t	*fs_searchpaths;
searchpath_t	*fs_base_searchpaths;	// without gamedirs
int				fs_gamedir_rank;		// rank handed to the last FS_AddGameDirectory
int				fs_base_gamedir_rank;	// fs_gamedir_rank at the end of FS_InitFilesystem (what FS_SetGamedir returns to)


/*

All of Quake's data access is through a hierchal file system, but the contents of the file system can be transparently merged from several sources.

The "base directory" is the path to the directory holding the quake.exe and all game directories.  The sys_* files pass this to host_init in quakeparms_t->basedir.  This can be overridden with the "-basedir" command line parm to allow code debugging in a different directory.  The base directory is
only used during filesystem initialization.

The "game directory" is the first tree on the search path and directory that all generated files (savegames, screenshots, demos, config files) will be saved to.  This can be overridden with the "-game" command line parameter.  The game directory can never be changed while quake is executing.  This is a precacution against having a malicious server instruct clients to write files over areas they shouldn't.

*/


/*
================
FS_filelength
================
*/
int FS_filelength (FILE *f)
{
	int		pos;
	int		end;

	pos = ftell (f);
	fseek (f, 0, SEEK_END);
	end = ftell (f);
	fseek (f, pos, SEEK_SET);

	return end;
}


/*
============
FS_CreatePath

Creates any directories needed to store the given filename
============
*/
void	FS_CreatePath (char *path)
{
	char	*ofs;

	if (!path || !path[0])
		return;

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


// RAFAEL
/*
	Developer_searchpath
*/
int	Developer_searchpath (int who)
{
	searchpath_t	*search;
	int		ch;
	char	*start;
	
	if (who == 1) // xatrix
		ch = 'x';

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		start = strchr (search->filename, ch);

		if (start == NULL)
			continue;

		if (strcmp (start ,"xatrix") == 0)
			return (1);
/*
		start = strchr (search->filename, ch);

		if (start == NULL)
			continue;

		if (strcmp (start ,"xatrix") == 0)
			return (1);
*/
	}
	return (0);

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
extern char fs_lastfile_set;	/* set to 1 on entry; FS_Read's zero-byte error checks it */
extern char fs_last_file[64];	/* copy of the last filename opened */

int FS_FOpenFile (char *filename, FILE **file, int warn)
{
	searchpath_t	*search;
	char			netpath[MAX_OSPATH];
	pack_t			*pak;
	int				i;
	filelink_t		*link;

	fs_lastfile_set = 1;
	strncpy (fs_last_file, filename, 64);
	if (strlen (filename) > 64)
		fs_last_file[63] = 0;

	file_from_pak = 0;

	// check for links first
	for (link = fs_links ; link ; link=link->next)
	{
		if (!strncmp (filename, link->from, link->fromlength))
		{
			Com_sprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
			*file = fopen (netpath, "rb");
			if (*file)
			{		
				Com_DPrintf ("link file: %s\n",netpath);
				return FS_filelength (*file);
			}
			return -1;
		}
	}

//
// search through the path, one element at a time
//
	for (search = fs_searchpaths ; search ; search = search->next)
	{
	// is the element a pak file?
		if (search->pack)
		{
		// look through all the pak file elements
			pak = search->pack;
			for (i=0 ; i<pak->numfiles ; i++)
				if (!Q_strcasecmp (pak->files[i].name, filename))
				{	// found it!
					file_from_pak = 1;
					Com_DPrintf ("PackFile: %s : %s\n",pak->filename, filename);
				// open a new file on the pakfile
					*file = fopen (pak->filename, "rb");
					if (!*file)
						Com_Error (ERR_FATAL, "Couldn't reopen %s", pak->filename);	
					fseek (*file, pak->files[i].filepos, SEEK_SET);
					return pak->files[i].filelen;
				}
		}
		else
		{		
	// check a file in the directory tree
			
			Com_sprintf (netpath, sizeof(netpath), "%s/%s",search->filename, filename);
			
			*file = fopen (netpath, "rb");
			if (!*file)
				continue;
			
			Com_DPrintf ("FindFile: %s\n",netpath);

			return FS_filelength (*file);
		}
		
	}

	if (warn)
		Com_DPrintf ("FindFile: can't find %s\n", filename);
	
	*file = NULL;
	return -1;
}


/*
=================
FS_ReadFile

Properly handles partial reads
=================
*/
void CDAudio_Stop(void);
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
			// we might have been trying to read from a CD
			if (!tries)
			{
				tries = 1;
				CDAudio_Stop();
			}
			else
			{
				if (fs_lastfile_set)
					Com_Error (ERR_FATAL, "FS_Read: 0 bytes read ('%s', remaining: %i)", fs_last_file, remaining);
				else
					Com_Error (ERR_FATAL, "FS_Read: 0 bytes read");
			}
		}

		if (read == -1)
			Com_Error (ERR_FATAL, "FS_Read: -1 bytes read");

		// do some progress bar thing here...

		remaining -= read;
		buf += read;
	}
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
	byte	*buf;
	FILE	*h;
	int		len;

	buf = NULL;	// quiet compiler warning

// look for it in the filesystem or pack files
	len = FS_FOpenFile (path, &h, 1);
	if (!h)
	{
		if (buffer)
			*buffer = NULL;
		return -1;
	}
	
	if (!buffer)
	{
		fclose (h);
		return len;
	}

	buf = Z_Malloc(len);
	*buffer = buf;

	FS_Read (buf, len, h);

	fclose (h);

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
FS_LoadPackFile

Takes an explicit (not game tree related) path to a pak file.

Loads the header and directory, adding the files at the beginning
of the list so they override previous pack files.
=================
*/
pack_t *FS_LoadPackFile (char *packfile)
{
	dpackheader_t	header;
	int				i;
	packfile_t		*newfiles;
	int				numpackfiles;
	pack_t			*pack;
	FILE			*packhandle;
	dpackfile_t		info[MAX_FILES_IN_PACK];
	unsigned		checksum;

	packhandle = fopen(packfile, "rb");
	if (!packhandle)
		return NULL;

	fread (&header, 1, sizeof(header), packhandle);
	if (LittleLong(header.ident) != IDPAKHEADER)
		Com_Error (ERR_FATAL, "%s is not a packfile", packfile);
	header.dirofs = LittleLong (header.dirofs);
	header.dirlen = LittleLong (header.dirlen);

	numpackfiles = header.dirlen / sizeof(dpackfile_t);

	if (numpackfiles > MAX_FILES_IN_PACK)
		Com_Error (ERR_FATAL, "%s has %i files", packfile, numpackfiles);

	newfiles = Z_Malloc (numpackfiles * sizeof(packfile_t));

	fseek (packhandle, header.dirofs, SEEK_SET);
	fread (info, 1, header.dirlen, packhandle);

// crc the directory to check for modifications
	checksum = Com_BlockChecksum ((void *)info, header.dirlen);

#ifdef NO_ADDONS
	if (checksum != PAK0_CHECKSUM)
		return NULL;
#endif
// parse the directory
	for (i=0 ; i<numpackfiles ; i++)
	{
		strcpy (newfiles[i].name, info[i].name);
		newfiles[i].filepos = LittleLong(info[i].filepos);
		newfiles[i].filelen = LittleLong(info[i].filelen);
	}

	pack = Z_Malloc (sizeof (pack_t));
	strcpy (pack->filename, packfile);
	pack->handle = packhandle;
	pack->numfiles = numpackfiles;
	pack->files = newfiles;
	
	Com_DPrintf ("Added packfile %s (%i files)\n", packfile, numpackfiles);
	return pack;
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

Every game directory path is kept in a MAX_OSPATH (128) buffer (fs_gamedir, searchpath_t.filename, the pak file names pakN.pak under it). A longer
basedir / cddir used to overflow those buffers by strcpy (heap corruption, a crash at start-up, typically of a dedicated server started from a deep
folder). Fail early, with the name of the setting, instead.
================
*/
void FS_CheckPathLength (const char *what, const char *path, int suffix)
{
	// the longest name built under a game directory is dir "/pak9.pak" (9 characters) and the terminator; suffix: what is appended to path first ("/main")
	if (strlen (path) + suffix + 10 >= MAX_OSPATH)
		Sys_Error ("%s is too long: \"%s\" has %i characters, the limit is %i. Move the game to a shorter folder or give a shorter %s.",
			what, path, (int)strlen (path), MAX_OSPATH - 11 - suffix, what);
}

/*
("redownload" of a PAK, community patch readme "PAK update downloading"): a PAK that was downloaded while the old one was in use
is saved as pakN.pak.new. Before the PAKs are opened, the old one is moved to pakN.pak.bak (.bak1 ... when taken: never deleted) and the new
one takes its name. Said on the console.
*/
static int FS_FileThere (const char *name)
{
	FILE	*f = fopen (name, "rb");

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
		if (FS_FileThere (bak) || rename (pakfile, bak))
		{
			Com_Printf ("WARNING: %s was downloaded but %s cannot be moved aside; the old PAK stays in use\n", newname, pakfile);
			return;
		}
		Com_Printf ("%s kept as %s\n", pakfile, bak);
	}
	if (rename (newname, pakfile))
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

static void FS_AddGameDirectoryInternal (char *dir, qboolean bump_rank)
{
	int				i;
	searchpath_t	*search;
	pack_t			*pak;
	char			pakfile[MAX_OSPATH];

	FS_CheckPathLength ("game directory path", dir, 0);
	strcpy (fs_gamedir, dir);

	//
	// add the directory to the search path
	//
	if (bump_rank)
		fs_gamedir_rank++;
	search = Z_Malloc (sizeof(searchpath_t));
	strcpy (search->filename, dir);
	search->gamedir_rank = fs_gamedir_rank;
	search->next = fs_searchpaths;
	fs_searchpaths = search;

	//
	// add any pak files in the format pak0.pak pak1.pak, ...
	//
	for (i=0; i<10; i++)
	{
		Com_sprintf (pakfile, sizeof(pakfile), "%s/pak%i.pak", dir, i);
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
	char			netpath[MAX_OSPATH];
	pack_t			*pak;
	filelink_t		*link;
	FILE			*f;
	int				i;

	for (link = fs_links ; link ; link=link->next)
	{
		if (!strncmp (filename, link->from, link->fromlength))
		{
			Com_sprintf (netpath, sizeof(netpath), "%s%s",link->to, filename+link->fromlength);
			f = fopen (netpath, "rb");
			if (!f)
				return -1;
			fclose (f);
			return 0;
		}
	}

	for (search = fs_searchpaths ; search ; search = search->next)
	{
		if (search->pack)
		{
			pak = search->pack;
			for (i=0 ; i<pak->numfiles ; i++)
				if (!Q_strcasecmp (pak->files[i].name, filename))
					return search->gamedir_rank;
		}
		else
		{
			Com_sprintf (netpath, sizeof(netpath), "%s/%s", search->filename, filename);
			f = fopen (netpath, "rb");
			if (!f)
				continue;
			fclose (f);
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
				if (nl > dl + el && !Q_strncasecmp (pak->files[i].name, dir, dl) && !Q_strcasecmp (pak->files[i].name + nl - el, ext))
					return true;
			}
		}
		else
		{
			Com_sprintf (pattern, sizeof(pattern), "%s/%s*%s", search->filename, dir, ext);
			found = Sys_FindFirst (pattern, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM) != NULL;
			Sys_FindClose ();
			if (found)
				return true;
		}
	}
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
		if (Sys_FindFirst (name, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM))
			found = true;
		Sys_FindClose ();
	}
	if (!found && rdir && rdir[0] && (!wdir || Q_stricmp ((char *)wdir, (char *)rdir) != 0))
	{
		Com_sprintf (name, sizeof(name), "%s/autoexec.cfg", rdir);
		if (Sys_FindFirst (name, 0, SFF_SUBDIR | SFF_HIDDEN | SFF_SYSTEM))
			found = true;
		Sys_FindClose ();
	}
	if (found)
	{
		if (fs_exec_autoexec_as_stufftext)
			Cbuf_AddStuffText ("exec autoexec.cfg\n");
		else
			Cbuf_AddText ("exec autoexec.cfg\n");
	}
}


/*
================
FS_SetGamedir

Sets the gamedir and path to a different directory.
================
*/
static char		fs_server_modstack[512];
static qboolean	fs_server_modstack_active = false;
static void		FS_MountPackList (const char *pack_str);

void FS_SetGamedir (char *dir)
{
	searchpath_t	*next;

	if (strstr(dir, "..") || strstr(dir, "/")
		|| strstr(dir, "\\") || strstr(dir, ":") )
	{
		Com_Printf ("Gamedir should be a single filename, not a path\n");
		return;
	}

	//
	// free up any current game dir info
	//
	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
		{
			fclose (fs_searchpaths->pack->handle);
			Z_Free (fs_searchpaths->pack->files);
			Z_Free (fs_searchpaths->pack);
		}
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_gamedir_rank = fs_base_gamedir_rank;

	//
	// flush all data, so it will be forced to reload
	//
	// community patch v1.21p8, "when changing mod, the Kingpin window is unnecessarily
	// recreated/reinitialized": the patch drops this restart
	if (dedicated && !dedicated->value)
		Cbuf_AddText ("vid_restart\nsnd_restart\n");

	if (!strcmp(dir,BASEDIRNAME) || (*dir == 0))
	{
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
	}
	else
	{
		FS_CheckPathLength ("basedir", fs_basedir->string, 1 + (int)strlen (dir));
		Cvar_FullSet ("gamedir", dir, CVAR_SERVERINFO|CVAR_NOSET);
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va("%s/%s", fs_cddir->string, dir) );
		FS_AddBaseAndWriteGameDir (dir);
	}
	if (fs_server_modstack_active)
		FS_MountPackList (fs_server_modstack);
	else
		FS_AddPackDirs ();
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

static void FS_MountPackList (const char *pack_str)
{
	char		saved_gamedir[MAX_OSPATH];
	char		saved_read_gamedir[MAX_OSPATH];
	char		list[512];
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

static void FS_RebuildGameSearchPaths (const char *dir)
{
	searchpath_t	*next;

	while (fs_searchpaths != fs_base_searchpaths)
	{
		if (fs_searchpaths->pack)
		{
			fclose (fs_searchpaths->pack->handle);
			Z_Free (fs_searchpaths->pack->files);
			Z_Free (fs_searchpaths->pack);
		}
		next = fs_searchpaths->next;
		Z_Free (fs_searchpaths);
		fs_searchpaths = next;
	}

	fs_gamedir_rank = fs_base_gamedir_rank;

	if (!dir || !*dir || !strcmp (dir, BASEDIRNAME))
	{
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
	}
	else
	{
		if (fs_cddir->string[0])
			FS_AddGameDirectory (va ("%s/%s", fs_cddir->string, dir));
		FS_AddBaseAndWriteGameDir (dir);
	}

	if (fs_server_modstack_active)
		FS_MountPackList (fs_server_modstack);
	else
		FS_AddPackDirs ();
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
	char		clean[512];
	char		list[512];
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
	FS_MountPackList (packs->string);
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
#ifdef _WIN32
			strlwr( list[nfiles] );
#endif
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
			char findname[MAX_OSPATH];
			char *s;

			Com_sprintf (findname, sizeof (findname), "%s/%s/*.*", search->filename, relpath);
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
			char findname[MAX_OSPATH];
			char *s;

			Com_sprintf (findname, sizeof (findname), "%s/%s/%s*%s", search->filename, reldir, prefix ? prefix : "", ext ? ext : "");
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
	filelink_t		*l;

	Com_Printf ("Current search path:\n");
	for (s=fs_searchpaths ; s ; s=s->next)
	{
		if (s == fs_base_searchpaths)
			Com_Printf ("----------\n");
		if (s->pack)
			Com_Printf ("%s (%i files)\n", s->pack->filename, s->pack->numfiles);
		else
			Com_Printf ("%s\n", s->filename);
	}

	Com_Printf ("\nLinks:\n");
	for (l=fs_links ; l ; l=l->next)
		Com_Printf ("%s : %s\n", l->from, l->to);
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
extern cvar_t *patch_snapshotfile;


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
	fs_writedir = Cvar_Get ("kp_writedir", "", CVAR_NOSET);
	if (fs_writedir && fs_writedir->string[0])
	{
		char	norm[MAX_OSPATH];
		FS_NormalizePath (fs_writedir->string, norm, sizeof(norm));
		if (norm[0] && !FS_PathsEqual (norm, fs_basedir->string))
		{
			FS_CheckPathLength ("kp_writedir", norm, 5);
			Com_sprintf (fs_writedir_norm, sizeof(fs_writedir_norm), "%s", norm);
		}
	}

	//
	// cddir <path>
	// Logically concatenates the cddir after the basedir for 
	// allows the game to run from outside the data tree
	//
	fs_cddir = Cvar_Get ("cddir", "", CVAR_NOSET);
	if (fs_cddir->string[0])
		FS_CheckPathLength ("cddir", fs_cddir->string, 5);
	if (fs_cddir->string[0])
		FS_AddGameDirectory (va("%s/main", fs_cddir->string) );

	//
	// start up with main by default (base read-only dir, plus write overlay if kp_writedir active)
	//
	FS_AddBaseAndWriteGameDir (BASEDIRNAME);

	// any set gamedirs will be freed up to here
	fs_base_searchpaths = fs_searchpaths;
	fs_base_gamedir_rank = fs_gamedir_rank;

	// check for game override
	fs_gamedirvar = Cvar_Get ("game", "", CVAR_LATCH|CVAR_SERVERINFO);
	if (fs_gamedirvar->string[0])
		FS_SetGamedir (fs_gamedirvar->string);
	else
		FS_AddPackDirs ();

	Cmd_AddCommand ("patch_snapshot", patch_snapshot_f);
	patch_snapshotfile = Cvar_Get ("patch_snapshotfile", "..\\snapshot.txt", 0);
	Cmd_AddCommand ("patch_create", patch_create_f);
}


#include <io.h>
void SCR_UpdateScreen (void);	/* screen.h is not part of files.c's includes */

/* patch_snapshot_walk: walks a directory tree below `dir` and writes one line per file:
   "name" time size checksum (the checksum stays unset when the file cannot be loaded) */
void patch_snapshot_walk (FILE **f, char *dir)
{
	char		path7[256];
	char		path29[256];
	int			unusedn = 0;
	char		**list8;
	int			numfilesj;
	char		namek[256];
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
			fprintf (*f, "\"%s\" %ld %i %i\n", namek, fileinfo.time_write, fileinfo.size, checksum);
			free (list8[i]);
		}
	}

	Com_Printf (".");
	SCR_UpdateScreen ();
}

void patch_snapshot_f (void)
{
	char	dir[256];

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

/* one line of the snapshot file, as patch_create_f reads it (1036 bytes each) */
typedef struct
{
	char	name[1024];
	long	time;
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
	int			il;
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
	files = malloc (80000);

	while (!feof (f))
	{
		files[numfiles8] = malloc (sizeof(patchentry_t));
		entry = (patchentry_t *)files[numfiles8];
		fread (&skip, 1, 1, f);
		il = 0;
		while (1)
		{
			fread (entry->name + il, 1, 1, f);
			if (entry->name[il] == '"')
			{
				entry->name[il] = 0;
				break;
			}
			il++;
		}
		fscanf (f, "%ld %i %i\n", &entry->time, &entry->size, &entry->checksum);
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
				Com_Printf ("\n%s", entry->name, timediff, (double)(unsigned int)(entry->size - fileinfo0.size));
				free (files[numfiles8]);
				continue;
			}
			strcpy (fullname8, "../");
			strcat (fullname8, files[numfiles8]);
			len = FS_LoadFile (fullname8, &buf8);
			if (len > -1)
			{
				checksum8 = Com_BlockChecksum (buf8, len);
				FS_FreeFile (buf8);
				if (checksum8 != entry->checksum)
				{
					Com_Printf ("\n%s", entry->name, timediff, (double)(unsigned int)(entry->size - fileinfo0.size));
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

/*
===========
FS_ReadBspMeta

Reads only the 16-byte BSP header + LUMP_ENTITIES (works for loose .bsp and .pak entries,
and both IBSP and QBSP v38) to extract worldspawn "message" and gamemode spawn flags
without loading full map geometry.
===========
*/
qboolean FS_ReadBspMeta (const char *bspname, char *out_title, int title_size, int *out_flags)
{
	char	path[MAX_QPATH];
	FILE	*f = NULL;
	int		filelen;
	long	base_ofs;
	int		hdr[4];		/* ident, version, ent_ofs, ent_len */
	int		read_len;
	char	*buf;

	if (out_title && title_size > 0)
		out_title[0] = 0;
	if (out_flags)
		*out_flags = 0;
	if (!bspname || !bspname[0])
		return false;

	Com_sprintf (path, sizeof(path), "maps/%s.bsp", bspname);
	filelen = FS_FOpenFile (path, &f, 0);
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

	if (hdr[2] < 16 || hdr[3] <= 0 || hdr[2] + hdr[3] > filelen)
	{
		FS_FCloseFile (f);
		return true;
	}

	read_len = hdr[3];
	if (read_len > 131072)
		read_len = 131072;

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
