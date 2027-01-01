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
// cl_parse.c  -- parse a message received from the server

#define KPLOG_AREA	LA_CLIENT		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "client.h"
#include "cl_hudfx.h"
#include "cl_vote.h"
#include "cl_dlsched.h"
#include "cl_httpdl.h"
#include "cl_xdl.h"
#include "cl_kpx_fx.h"
#include "../qcommon/kp_svopts.h"
#include "cl_sys.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_engine_joy.h"
#endif

/* CL_GetSkinFolders' buffer: three 64-byte folder names (body, head, legs) */
char	cl_skinfolders[192];

char *svc_strings[256] =
{
	"svc_bad",
	"svc_muzzleflash",
	"svc_muzzlflash2",
	"svc_muzzlflash3",
	"svc_temp_entity",
	"svc_layout",
	"svc_inventory",
	"svc_hud",
	"svc_nop",
	"svc_disconnect",
	"svc_reconnect",
	"svc_sound",
	"svc_print",
	"svc_stufftext",
	"svc_serverdata",
	"svc_configstring",
	"svc_spawnbaseline",
	"svc_centerprint",
	"svc_download",
	"svc_playerinfo",
	"svc_packetentities",
	"svc_deltapacketentities",
	"svc_frame",
	"svc_configstring_pointer",
	"svc_pushdownload",
	"svc_cpacket",		// fast-downloads: kpded2 (cl_xdl.h); the community patch's names for 25 and 26
	"svc_xdownload",
	"svc_zsnap",		// Wave 2 C1a (27)
	"svc_evred",		// Wave 2 C1b (28)
	"svc_cradar",		// Wave 2 E-NEW-2 (29)
	"svc_hitconfirm",	// Wave 2 B5 (30)
	"svc_movers"		// Wave 2 KPXNET_MOVERS (31)
};

//=============================================================================

cvar_t	*download_main;		// N2 (community patch name): 1 = maps are downloaded to main, not to the mod directory
char	cl_server_rgt[MAX_QPATH];	// Joyeuse: server-advertised .rgt ragdoll tuning preset
static int			cl_parse_depth;		// 1 while the content of an svc_cpacket is parsed
static sizebuf_t	cl_parse_saved;		// net_message of the packet around it
static qboolean		cl_in_evred;		// true while parsing an inner event inside svc_evred
static sizebuf_t	cl_evred_saved;		// net_message around the current svc_evred inner event
static qboolean		cl_evred_inited;	// Wave 2 C1b: 64-bit sliding-window event dedup state
static unsigned short		cl_evred_high_id;
static unsigned long long	cl_evred_seen_mask;

/*
As the community patch: players/ and models/actors/ are always downloaded to main; with download_main also maps/, textures/, env/
and sound/. A leading "hires/" is ignored when the file is classified (the name asked for is unchanged).
*/
static qboolean CL_DownloadToMain (const char *fn)
{
	if (!strncmp (fn, "hires/", 6))
		fn += 6;
	if (!strncmp (fn, "players/", 8) || !strncmp (fn, "models/actors/", 14))
		return true;
	return download_main->value &&
		(!strncmp (fn, "maps/", 5) || !strncmp (fn, "textures/", 9) || !strncmp (fn, "env/", 4) || !strncmp (fn, "sound/", 6));
}

static qboolean CL_IsForcedRedownloadPath (const char *fn)
{
	char	fbase[MAX_QPATH], tbase[MAX_QPATH];

	if (!cl_redownload_active || !cl_redl_force_file[0] || !fn || !fn[0])
		return false;
	if (!Q_stricmp ((char *)fn, cl_redl_force_file))
		return true;
	/* Also match the .tmp / .tm2 staging filename for the forced redownload target */
	COM_StripExtension (cl_redl_force_file, fbase);
	COM_StripExtension ((char *)fn, tbase);
	if (fbase[0] && !Q_stricmp (fbase, tbase))
	{
		const char *ext = strrchr (fn, '.');
		if (ext && (!Q_stricmp ((char *)ext, ".tmp") || !Q_stricmp ((char *)ext, ".tm2")))
			return true;
	}
	return false;
}

void CL_DownloadFileName(char *dest, int destlen, char *fn)
{
	if (fn && fn[0] == '@')
	{
		char moddir[64];
		const char *relpath = NULL;
		if (DLS_SplitModPath (fn, moddir, sizeof(moddir), &relpath))
		{
			Com_sprintf (dest, destlen, "%s/%s/%s", FS_DownloadBasedir (), moddir, relpath);
			return;
		}
	}
	/* Save forced redownload overrides into the active mod directory so loose maps/*.bsp
	 * always sit at the active gamedir rank and override .pak-bundled maps cleanly. */
	if (CL_IsForcedRedownloadPath (fn))
	{
		Com_sprintf (dest, destlen, "%s/%s", FS_DownloadGamedir (), fn);
		return;
	}
	if (!download_main)
		download_main = Cvar_Get ("download_main", "1", CVAR_ARCHIVE);
	if (CL_DownloadToMain (fn))
		Com_sprintf (dest, destlen, "%s/%s", FS_DownloadBaseGamedir (), fn);
	else
		Com_sprintf (dest, destlen, "%s/%s", FS_DownloadGamedir (), fn);
}

/*
N2: files the server said it does not have, so they are asked for only once per connection (the patch's "repeated requests for a
missing file" fix). Cleared by CL_Disconnect.
*/
#define	DL_MAX_MISSING	256
static char	dl_missing[DL_MAX_MISSING][MAX_QPATH];
static int	dl_nummissing;

void CL_DownloadClearMissing (void)
{
	dl_nummissing = 0;
}

static void CL_DownloadAddMissing (const char *name)
{
	if (dl_nummissing < DL_MAX_MISSING && name[0])
	{
		CL_CopyString (dl_missing[dl_nummissing++], name, MAX_QPATH);
	}
}

static qboolean CL_DownloadIsMissing (const char *name)
{
	int		i;

	for (i = 0; i < dl_nummissing; i++)
		if (!Q_stricmp (dl_missing[i], (char *)name))
			return true;
	return false;
}

/*
N2: a file name for a download request: quoted when it has a space (the player weapon models "w_grenade launcher.mdx" and
"w_heavy machinegun.mdx" were cut at the space, so no server ever found them). The server's command tokenizer has always taken quotes.
*/
static char *CL_DownloadArg (const char *name)
{
	static char	buf[MAX_OSPATH + 2];

	if (!strchr (name, ' '))
		return (char *)name;
	Com_sprintf (buf, sizeof(buf), "\"%s\"", name);
	return buf;
}

/*
N2: the parts of the current server packet that carried download data, so a recorded demo leaves them out (CL_WriteDemoMessage)
*/
int		cl_dlranges[CL_MAX_DLRANGES][2];
int		cl_numdlranges;
byte	cl_demo_evred_tail[CL_DEMO_EVRED_MAX];
int		cl_demo_evred_len;
byte	cl_demo_cpacket_tail[XDL_CPACKET_MAX];
int		cl_demo_cpacket_len;
static int	cl_cpacket_dlranges[CL_MAX_DLRANGES][2];
static int	cl_cpacket_numdlranges;

static void CL_DemoExcludeRange (int start_ofs)
{
	if (cl_in_evred || start_ofs < 0 || net_message.readcount <= start_ofs)
		return;
	if (!cl_parse_depth)
	{
		if (cl_numdlranges < CL_MAX_DLRANGES)
		{
			cl_dlranges[cl_numdlranges][0] = start_ofs;
			cl_dlranges[cl_numdlranges++][1] = net_message.readcount;
		}
	}
	else if (cl_parse_depth == 1)
	{
		if (cl_cpacket_numdlranges < CL_MAX_DLRANGES)
		{
			cl_cpacket_dlranges[cl_cpacket_numdlranges][0] = start_ofs;
			cl_cpacket_dlranges[cl_cpacket_numdlranges++][1] = net_message.readcount;
		}
	}
}

/*
fast-downloads: kpded2 transfers (svc_xdownload, protocol in cl_xdl.h) and the request pacing (cl_dlsched.h). From the community patch's
client; our own code.
*/
cvar_t		*download_pps;		// packets per second the client sends while downloading
cvar_t		*net_compress;		// community patch name: 0 = no "cmp=1" in the connect string (then kpded2 sends the 1999 forms)
cvar_t		*cl_httpdl;			// KPX Step 5a: native HTTP/HTTPS FastDL ("\x7Fp httpdl") with automatic UDP fallback
static xdl_t		dl_xdl;			// the kpded2 transfer of the current file
static dls_ctl_t	dl_ctl;			// request pacing
static int			dl_lastok;		// "\x7Fp dlr" flags bit 0: the server takes a request for the last chunk while others are outstanding
static qboolean		dl_cpacket_seen;	// a compressed packet arrived in this connection (said once on the console)
static qboolean		dl_cpacket_fallback_sent;	// Step 6.3: sent "\x7Fp cmp 0" once after an inflate error
static qboolean		dl_prime_send;		// chunk 0 of a multi-chunk file just arrived: send chunk 1..N immediately

static void CL_ClearClientMetaCache (void);

void CL_ParseResetConnection (void)
{
	dl_cpacket_fallback_sent = false;
	cl_evred_inited = false;
	cl_evred_high_id = 0;
	cl_evred_seen_mask = 0;
	CL_ClearClientMetaCache ();
}

void CL_DownloadNewConnection (void)
{
	DLS_CtlInit (&dl_ctl, Sys_Milliseconds ());
	dl_lastok = 0;
	dl_cpacket_seen = false;
	dl_cpacket_fallback_sent = false;
	dl_prime_send = false;
	XDL_Free (&dl_xdl);
	CL_HttpDL_Reset ();
	CL_ResetServerRate ();
}

void CL_DownloadProgressKB (int *have, int *total)
{
	if (CL_HttpDL_IsActive ())
	{
		unsigned long long	got = 0, tot = 0;
		int					pct = 0;

		CL_HttpDL_GetProgress (&got, &tot, &pct);
		*have = (int)(got / 1024ULL);
		*total = (int)((tot + 1023ULL) / 1024ULL);
		return;
	}
	if (dl_xdl.active)
	{
		*total = (dl_xdl.file_size + 1023) / 1024;
		*have = (int)((dl_xdl.offset + (double)dl_xdl.out) / 1024);
		return;
	}
	*have = cls.dl_recvd;
	*total = cls.dl_nblocks;
}

/*
PAK downloading (behaviour from the community patch's readme, "PAK downloading tweaks", "PAK update downloading", "Map
redownloading"). Whether and how a server announces PAK files is not known from the 1999 protocol (a wire capture is needed);
 this client downloads every configstring that names a .pak file before any other file, and a
.pak (or any file in the root of the mod directory) counts as present only when it is in the mod's own directory.
*/
int		cl_redownload_active;		// 1: this connection re-fetches the PAKs the server offers (and the files of `redownload`)
char	cl_redl_map[MAX_QPATH];		// the map whose version differed from the server's (set where that error is raised), for `redownload`
char	cl_redl_force_file[MAX_QPATH];	// specific file forced to redownload (including loose override over a .pak copy)
static char	dl_refreshed[16][MAX_QPATH];	// PAKs already refreshed in this connection
static int	dl_numrefreshed;
static int	dl_pak_deferred;		// the PAK being downloaded replaces one in use: it is saved as <name>.new, applied at the next start

static int CL_FileExistsCtx (void *ctx, const char *name)
{
	FILE	*f = FS_fopen (name, "rb");

	if (!f)
		return 0;
	fclose (f);
	return 1;
}

void CL_DownloadClearRefreshed (void)
{
	dl_numrefreshed = 0;
	dl_pak_deferred = 0;
}

/*
Moves a stale file out of the way into a backup (never deleted, never silent). Returns 1 when the path is free now, 0 when the file is in use
(a mounted PAK) and could not be moved.
*/
static int CL_DownloadBackup (const char *path)
{
	char	bak[MAX_OSPATH + 8];

	if (!DLS_BackupName (bak, sizeof(bak), path, CL_FileExistsCtx, NULL))
	{
		Com_Printf ("redownload: no free backup name for %s; it is left as it is\n", path);
		return 0;
	}
	if (FS_rename (path, bak))
		return 0;
	Com_Printf ("redownload: %s kept as %s\n", path, bak);
	return 1;
}

static qboolean CL_DownloadHaveFile (const char *filename)
{
	char	path[MAX_OSPATH];
	int		pak = DLS_IsPakName (filename);

	if (filename && filename[0] == '@')
	{
		qboolean in_readonly_base = false;
		CL_DownloadFileName (path, sizeof(path), (char *)filename);
		if (!CL_FileExistsCtx (NULL, path))
		{
			char moddir[64];
			const char *relpath = NULL;
			if (DLS_SplitModPath (filename, moddir, sizeof(moddir), &relpath))
			{
				const char *dl_root = FS_DownloadBasedir ();
				const char *alt_roots[2];
				int ri;
				qboolean found = false;

				alt_roots[0] = FS_WriteBasedir ();
				alt_roots[1] = FS_Basedir ();
				for (ri = 0; ri < 2; ri++)
				{
					if (!alt_roots[ri] || !alt_roots[ri][0] || !Q_stricmp ((char *)alt_roots[ri], (char *)dl_root))
						continue;
					Com_sprintf (path, sizeof(path), "%s/%s/%s", alt_roots[ri], moddir, relpath);
					if (CL_FileExistsCtx (NULL, path))
					{
						found = true;
						if (ri == 1 && Q_stricmp ((char *)dl_root, (char *)FS_Basedir ()) != 0)
							in_readonly_base = true;
						break;
					}
				}
				if (!found)
					return false;
			}
			else
				return false;
		}
		if (cl_redownload_active && pak)
		{
			int i;
			for (i = 0; i < dl_numrefreshed; i++)
				if (!Q_stricmp (dl_refreshed[i], (char *)filename))
					return true;
			if (dl_numrefreshed < 16)
			{
				strncpy (dl_refreshed[dl_numrefreshed], filename, MAX_QPATH - 1);
				dl_refreshed[dl_numrefreshed++][MAX_QPATH - 1] = 0;
			}
			if (!in_readonly_base && !CL_DownloadBackup (path))
			{
				Com_Printf ("redownload: %s is in use; the new one is saved as %s.new and used after a restart of Kingpin\n", path, path);
				dl_pak_deferred = 1;
			}
			return false;
		}
		return true;
	}

	if (!pak && !DLS_RootOnly (filename))
	{
		if (cl_redownload_active && cl_redl_force_file[0]
			&& !Q_stricmp ((char *)filename, cl_redl_force_file))
		{
			int i;
			for (i = 0; i < dl_numrefreshed; i++)
				if (!Q_stricmp (dl_refreshed[i], (char *)filename))
					return true;
			if (dl_numrefreshed < 16)
			{
				strncpy (dl_refreshed[dl_numrefreshed], filename, MAX_QPATH - 1);
				dl_refreshed[dl_numrefreshed++][MAX_QPATH - 1] = 0;
			}
			return false;
		}
		return FS_LoadFile ((char *)filename, NULL) != -1;
	}

	// only the mod's own directory counts for PAKs and root files
	{
		qboolean in_readonly_base = false;
		const char *dl_dir = FS_DownloadGamedir ();
		Com_sprintf (path, sizeof(path), "%s/%s", dl_dir, filename);
		if (!CL_FileExistsCtx (NULL, path))
		{
			const char *alt_dirs[2];
			int di;
			qboolean found = false;

			alt_dirs[0] = FS_Gamedir ();
			alt_dirs[1] = FS_ReadGamedir ();
			for (di = 0; di < 2; di++)
			{
				if (!alt_dirs[di] || !alt_dirs[di][0] || !Q_stricmp ((char *)alt_dirs[di], (char *)dl_dir))
					continue;
				Com_sprintf (path, sizeof(path), "%s/%s", alt_dirs[di], filename);
				if (CL_FileExistsCtx (NULL, path))
				{
					found = true;
					if (di == 1 && Q_stricmp ((char *)dl_dir, (char *)FS_ReadGamedir ()) != 0)
						in_readonly_base = true;
					break;
				}
			}
			if (!found)
				return false;
		}
		if (cl_redownload_active && pak)
		{
			int		i;

			for (i = 0; i < dl_numrefreshed; i++)
				if (!Q_stricmp (dl_refreshed[i], (char *)filename))
					return true;		// refreshed already in this connection
			if (dl_numrefreshed < 16)
			{
				strncpy (dl_refreshed[dl_numrefreshed], filename, MAX_QPATH - 1);
				dl_refreshed[dl_numrefreshed++][MAX_QPATH - 1] = 0;
			}
			if (!in_readonly_base && !CL_DownloadBackup (path))
			{
				Com_Printf ("redownload: %s is in use; the new one is saved as %s.new and used after a restart of Kingpin\n", path, path);
				dl_pak_deferred = 1;
			}
			return false;
		}
	}
	return true;
}

/* the downloaded temp file becomes the file: a PAK that replaces one in use is kept as <name>.new (files.c applies it at the next start) */
static void CL_DownloadInstall (char *oldn, char *newn)
{
	if (DLS_IsPakName (newn) && !FS_MarkDownloadedPak (newn))		// the files in it are filtered by type when it is mounted
	{
		FS_remove (oldn);		// without the mark it would be mounted whole
		dl_pak_deferred = 0;
		return;
	}
	if (dl_pak_deferred && DLS_IsPakName (newn))
	{
		char	alt[MAX_OSPATH + 8];

		dl_pak_deferred = 0;
		Com_sprintf (alt, sizeof(alt), "%s.new", newn);
		FS_remove (alt);
		if (FS_rename (oldn, alt))
			Com_Printf ("failed to rename %s to %s.\n", oldn, alt);
		else
			Com_Printf ("%s downloaded; restart Kingpin to use it (the old one is kept as a .bak file then)\n", alt);
		return;
	}
	if (FS_rename (oldn, newn))
		Com_Printf ("failed to rename.\n");
	else
	{
		if (DLS_IsPakName (newn))
			FS_MountDownloadedPak (newn);
		CL_SearchPathsChanged ();
	}
}

/* frees the chunk bookkeeping and the whole-file buffer of a 1 KB-chunk download */
static void CL_FreePushDownload (void)
{
	free ((void *)cls.dl_got);
	cls.dl_got = 0;
	free ((void *)cls.dl_reqtime);
	cls.dl_reqtime = 0;
	free ((void *)cls.dl_data);
	cls.dl_data = 0;
	cls.dl_nblocks = 0;
}

/*
===============
CL_CheckOrDownloadFile

Returns true if the file exists, otherwise it attempts
to start a download from the server.
===============
*/
qboolean	CL_CheckOrDownloadFile (char *filename)
{
	long	len;
	FILE *fp;
	char	name[MAX_OSPATH];

	if (Com_ServerState ())
		return true;

	if (allow_download_players->value == 0)
	{
		if (strstr (filename, "players/") || (strstr (filename, "actors/") && strstr (filename, ".tga")))
			return true;
	}

	if (!DLS_DownloadPathSafe (filename))
	{
		Com_Printf ("Refusing unsafe download path: %s\n", filename);
		return true;
	}

	if (CL_DownloadHaveFile (filename))
	{	// it exists, no need to download
		return true;
	}

	if (!FS_DownloadAllowed (filename))
	{
		Com_Printf ("Refusing to download %s: the game does not download a file of that name or type\n", filename);
		return true;
	}

	if (CL_DownloadIsMissing (filename))
		return true;		// N2: the server said it does not have it

	strcpy (cls.downloadname, filename);

	XDL_Free (&dl_xdl);
	CL_FreePushDownload ();

	// download to a temp name, and only rename
	// to the real name when done, so if interrupted
	// a runt file wont be left
	COM_StripExtension (cls.downloadname, cls.downloadtempname);
	if (cl.configstrings[CS_AIRACCEL][0] && atoi (cl.configstrings[CS_AIRACCEL]) > 119)
		strcat (cls.downloadtempname, ".tm2");
	else
		strcat (cls.downloadtempname, ".tmp");

	// KPX Step 5a: try native HTTP/HTTPS FastDL first when the server announced a valid base URL
	if (cl_httpdl && cl_httpdl->value && CL_KPXClientOptsAllowed () && CL_HttpDL_HasBaseUrl () && !CL_HttpDL_IsFailed (cls.downloadname))
	{
		char	temp_os[MAX_OSPATH];
		char	herr[128];

		CL_DownloadFileName (temp_os, sizeof(temp_os), cls.downloadtempname);
		FS_CreatePath (temp_os);
		if (CL_HttpDL_Start (cls.downloadname, temp_os, 0, NULL, herr, (int)sizeof(herr)))
		{
			cls.downloadpercent = 0;
			cls.dl_start = -1;
			Com_Printf ("HTTP FastDL: %s\n", cls.downloadname);
			goto done;
		}
		Com_DPrintf ("HTTP FastDL start skipped for %s (%s), using UDP\n", cls.downloadname, herr);
	}

//ZOID
	// check to see if we already have a tmp for this file, if so, try to resume
	// open the file if not opened yet
	// N2: no FS_CreatePath here (the patch's "no empty directories"): a missing directory simply means no partial file to resume,
	// and the directories are made when the first data arrives (CL_ParseDownload, CL_ParsePushDownload)
	CL_DownloadFileName(name, sizeof(name), cls.downloadtempname);

	fp = FS_fopen (name, "r+b");
	if (fp) {
		fseek(fp, 0, SEEK_END);
		len = ftell(fp);
		if (len % 1024)
		{
			// fast-downloads: resuming goes by whole KB (download5's third argument), so a partial file that ends inside a KB is cut
			// back to the last whole one; else the server's data from that KB on would be appended after the partial one. (The community
			// patch starts such a file again: CL_CheckOrDownloadFile.)
			len -= len % 1024;
			fflush (fp);
			if (Sys_TruncateFile (fp, len))
				len = 0;
			fseek (fp, len, SEEK_SET);
		}

		cls.download = fp;
		if (cl.configstrings[CS_AIRACCEL][0] && atoi (cl.configstrings[CS_AIRACCEL]) > 119)
		{
			cls.dl_start = cls.realtime;
			Com_Printf ("Resuming %s at %i\n", cls.downloadname, (int)len);
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message,
				va("download5 %s %i %i", CL_DownloadArg (cls.downloadname), cls.dl_start, (int)len / 1024));
			cls.dl_nblocks = -((int)len / 1024);
			goto done;
		}

		// give the server an offset to start the download
		Com_Printf ("Resuming %s\n", cls.downloadname);
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message,
			va("download %s %i", CL_DownloadArg (cls.downloadname), (int)len));
	} else {
		if (cl.configstrings[CS_AIRACCEL][0] && atoi (cl.configstrings[CS_AIRACCEL]) > 119)
		{
			cls.dl_start = cls.realtime;
			Com_Printf ("Requesting Download: %s\n", cls.downloadname);
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, va("download5 %s %i", CL_DownloadArg (cls.downloadname), cls.dl_start));
		}
		else
		{
			Com_Printf ("Requesting Download (using old format): %s\n", cls.downloadname);
		MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
		MSG_WriteString (&cls.netchan.message,
			va("download %s", CL_DownloadArg (cls.downloadname)));
	}
	}
done:
	cls.downloadnumber++;
	CL_DownloadSetPending (true);	// the download loop (CL_DownloadPump) runs from the request on
	if (cls.disable_screen)
		SCR_EndLoadingPlaque ();	// reveal live download console on map-change downloads

	return false;
}

/*
===============
CL_Download_f

Request a download from the server
===============
*/
void	CL_Download_f (void)
{
	char filename[MAX_OSPATH];

	CL_FreePushDownload ();

	XDL_Free (&dl_xdl);
	if (Cmd_Argc() != 2) {
		Com_Printf("Usage: download <filename>\n");
		return;
	}

	Com_sprintf(filename, sizeof(filename), "%s", Cmd_Argv(1));

	if (strstr (filename, ".."))
	{
		Com_Printf ("Refusing to download a path with ..\n");
		return;
	}

	if (!FS_DownloadAllowed (filename))
	{
		Com_Printf ("Refusing to download %s: the game does not download a file of that name or type\n", filename);
		return;
	}

	if (FS_LoadFile (filename, NULL) != -1)
	{	// it exists, no need to download
		Com_Printf("File already exists.\n");
		return;
	}

	strcpy (cls.downloadname, filename);
	Com_Printf ("Requesting Download: %s\n", cls.downloadname);

	// download to a temp name, and only rename
	// to the real name when done, so if interrupted
	// a runt file wont be left
	COM_StripExtension (cls.downloadname, cls.downloadtempname);
	strcat (cls.downloadtempname, ".tmp");

	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	MSG_WriteString (&cls.netchan.message,
		va("download %s", cls.downloadname));

	cls.downloadnumber++;
}

/*
======================
CL_RegisterSounds
======================
*/
cl_soundload_t	cl_soundload;	// this registration's count and time, for the map.load event (cl_view.c)

void CL_RegisterSounds (void)
{
	int		i;
	double	t0 = KPLog_Time ();

	S_BeginRegistration ();
	CL_RegisterTEntSounds ();
	S_SetRegisterClientSounds ();	// the client's own sound names that have a set, at map load
	for (i=1 ; i<CL_MAX_SOUNDS() ; i++)
	{
		if (!cl.configstrings[CL_CS_SOUNDS()+i][0])
			break;
		cl.sound_precache[i] = S_RegisterSound (cl.configstrings[CL_CS_SOUNDS()+i]);
		Sys_SendKeyEvents ();	// pump message loop
	}
	S_EndRegistration ();

	cl_soundload.t0 = t0;
	cl_soundload.count = i - 1;
	cl_soundload.ms = (int)((KPLog_Time () - t0) * 1000.0 + 0.5);
	cl_soundload.valid = 1;
	KPLOG (LA_MAP, LL_DEBUG, "map.sounds", "count=%d ms=%d", cl_soundload.count, cl_soundload.ms);
}

/*
Download speed (behaviour from the community patch's readme, "Faster downloading": not limited by rate, cl_maxfps or vsync;
max_download_rate limits it): CL_DownloadPump runs on every pass of the main loop while a download runs, not once per rendered frame.
fast-downloads (from the patch's client, see cl_dlsched.h): the requests ride on at most download_pps
packets a second (kpded2 kicks a client above its sv_maxpps), a few per packet, paced in KB/s by a loss-driven controller.
*/
cvar_t	*max_download_rate;		// bytes per second, 0 = unlimited; only download traffic
static dls_bucket_t	dl_bucket;
static int			dl_bucket_rate = -1;
static int			dl_wantnext;		// the old (one block at a time) download wants its "nextdl" sent
static int			dl_pending;			// a download was requested and has not finished: the pump runs from the request on

static int CL_DownloadMaxRate (void)
{
	if (!max_download_rate)
		max_download_rate = Cvar_Get ("max_download_rate", "0", CVAR_ARCHIVE);
	if (max_download_rate->value > 0)
		return (int)max_download_rate->value;
	if (download_rate && download_rate->value > 0)
		return (int)(download_rate->value * 1024.0f);
	return 0;
}

static qboolean CL_DownloadBudget (int now, int bytes)
{
	int		r = CL_DownloadMaxRate ();

	if (r != dl_bucket_rate)
	{
		DLS_BucketInit (&dl_bucket, r, now);
		dl_bucket_rate = r;
	}
	return DLS_BucketTake (&dl_bucket, now, bytes) != 0;
}

/* packets per second while downloading (download_pps, made valid; a bad value is said once) */
static int CL_DownloadPps (void)
{
	static float	warned = -1;
	int				pps;

	if (!download_pps)
		download_pps = Cvar_Get ("download_pps", "100", CVAR_ARCHIVE);
	pps = DLS_ClampPps (download_pps->value);
	if (pps != (int)download_pps->value && download_pps->value != warned)
	{
		warned = download_pps->value;
		Com_Printf ("download_pps %g is outside %i..%i; %i is used\n", download_pps->value, DLS_MIN_PPS, DLS_MAX_PPS, pps);
	}
	return pps;
}

int CL_FindFreeDownloadSlot (void)
{
	if (cls.dl_nblocks <= 0)
		return -2;
	return DLS_FindFreeSlot (cls.dl_nblocks, (char *)cls.dl_got, (int *)cls.dl_reqtime, cls.realtime,
		DLS_Window (CL_DownloadMaxRate ()), DLS_REREQUEST_MS);
}

/* true while the client is connected and a download is running or asked for */
qboolean CL_DownloadActive (void)
{
	return cls.state == ca_connected && (cls.download || cls.dl_got || dl_pending || CL_HttpDL_IsActive ());
}

/* true only while an in-band UDP download needs high-rate main-loop polling (off-thread HttpDL does not) */
qboolean CL_UdpDownloadActive (void)
{
	return (cls.state == ca_connected && !CL_HttpDL_IsActive ()
		&& (cls.download || cls.dl_got || dl_pending)) ? true : false;
}

void CL_DownloadSetPending (qboolean on)
{
	dl_pending = on;
	if (!on)
		dl_wantnext = 0;
}

/*
The chunk requests of one packet into buf (each a clc_stringcmd): on a kpded2 transfer one "nextdl2 c1 c2 ... cN" (1366-byte chunks,
dynamically scaled up to XDL_MAX_PER_PACKET to match the controller's KB/s rate), else up to DLS_NATIVE_PER_PACKET "nextdl2 N" (1 KB chunks).
Nothing when the controller holds the next batch back. Returns the bytes written.
*/
static int CL_DownloadBuildRequests (byte *buf, int bufsize, int now)
{
	int		picks[XDL_MAX_PER_PACKET], n, resent, i, len = 0, xdl, window, start, avail;
	int		chunk_bytes, max_chunks;
	char	cmd[320];

	xdl = dl_xdl.active;
	if (!xdl && !(cls.download && cls.dl_got && cls.dl_nblocks > 0))
		return 0;
	dl_ctl.user_cap = CL_DownloadMaxRate () / 1024;
	if (CL_DownloadMaxRate () > 0 && dl_ctl.user_cap < 1)
		dl_ctl.user_cap = 1;
	chunk_bytes = xdl ? XDL_CHUNK : DLS_CHUNK;
	max_chunks = xdl ? XDL_MAX_PER_PACKET : DLS_NATIVE_PER_PACKET;
	avail = DLS_CtlAvail (&dl_ctl, now, chunk_bytes, max_chunks);
	if (avail <= 0)
		return 0;
	window = DLS_CtlWindow (&dl_ctl, xdl);
	if (xdl)
	{
		dl_ctl.rtt = dl_xdl.rtt;
		start = dl_xdl.next;		// every chunk before it is here: the search starts there (large files have many chunks)
		n = DLS_PickChunks (dl_xdl.nchunks - start, dl_xdl.got + start, dl_xdl.reqtime + start, now, DLS_CtlTimeout (&dl_ctl), window,
			avail, dl_lastok, picks, &resent);
		for (i = 0; i < n; i++)
			picks[i] += start;
		if (n)
		{
			int		l = XDL_FormatRequest (cmd, sizeof(cmd), picks, n);

			if (l > 0 && len + l + 2 <= bufsize)
			{
				buf[len++] = clc_stringcmd;
				memcpy (buf + len, cmd, l + 1);
				len += l + 1;
			}
		}
	}
	else
	{
		dl_ctl.rtt = 0;		// not measured on 1 KB chunks (as in the patch): the first timeout holds
		start = cls.dl_written + 1;	// chunks up to dl_written are on disk
		if (start < 0 || start > cls.dl_nblocks)
			start = 0;
		n = DLS_PickChunks (cls.dl_nblocks - start, (char *)cls.dl_got + start, (int *)cls.dl_reqtime + start, now, DLS_CtlTimeout (&dl_ctl),
			window, avail, dl_lastok, picks, &resent);
		for (i = 0; i < n; i++)
			picks[i] += start;
		for (i = 0; i < n && len + 32 < bufsize; i++)
		{
			int		l;

			Com_sprintf (cmd, sizeof(cmd), "nextdl2 %i", picks[i]);
			l = (int)strlen (cmd);

			buf[len++] = clc_stringcmd;
			memcpy (buf + len, cmd, l + 1);
			len += l + 1;
		}
	}
	DLS_CtlSpend (&dl_ctl, n, chunk_bytes);
	DLS_CtlCount (&dl_ctl, n, resent, window);
	return len;
}

/* the old protocol (download / nextdl): the next block is asked for as soon as the last one arrived, if max_download_rate allows */
static void CL_DownloadOldNext (int now)
{
	if (!dl_wantnext || cls.dl_got)
		return;
	if (!CL_DownloadBudget (now, DLS_CHUNK))
		return;
	dl_wantnext = 0;
	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	SZ_Print (&cls.netchan.message, "nextdl");
}

/*
One pass of the download loop, called by CL_Frame before any frame limit: reads the server's packets on every pass and, at most once each
1000 / download_pps ms, sends one packet with the chunk requests, the queued message and the keep-alive (CL_SendCmd sends nothing while a
download runs, so this is every packet of the client). Returns false when no download is active (the normal frame follows). sys_win.c does
not pace the main loop and CL_Frame renders only every CL_DL_RENDER_MS while this returns true.
*/
qboolean CL_DownloadPump (void)
{
	byte		req[512];
	int			now, len;
	qboolean	urgent;

	if (!CL_DownloadActive ())
		return false;
	now = Sys_Milliseconds ();
	cls.realtime = now;
	CL_ReadPackets ();
	if (!CL_DownloadActive ())
		return false;
	if (CL_HttpDL_IsActive ())
	{
		int				pct = 0;
		char			herr[128];
		httpdl_poll_t	hst = CL_HttpDL_Poll (&pct, herr, (int)sizeof(herr));

		if (hst == HTTPDL_POLL_RUNNING)
		{
			cls.downloadpercent = pct;
			if (cls.netchan.message.cursize || cls.netchan.incoming_reliable_sequence != cls.netchan.incoming_reliable_sent
				|| now - cls.netchan.last_sent > 1000)
				Netchan_Transmit (&cls.netchan, 0, NULL);
			return true;
		}
		if (hst == HTTPDL_POLL_DONE)
		{
			char	oldn[MAX_OSPATH], newn[MAX_OSPATH];

			Com_Printf ("HTTP FastDL: %s complete\n", cls.downloadname);
			CL_DownloadFileName (oldn, sizeof(oldn), cls.downloadtempname);
			CL_DownloadFileName (newn, sizeof(newn), cls.downloadname);
			CL_DownloadInstall (oldn, newn);
			cls.downloadpercent = 0;
			cls.dl_start = -1;
			cls.downloadname[0] = 0;
			CL_RequestNextDownload ();
			return CL_DownloadActive ();
		}
		if (hst == HTTPDL_POLL_FAILED)
		{
			char	retry_file[MAX_QPATH];

			Com_sprintf (retry_file, sizeof(retry_file), "%s", cls.downloadname);
			Com_Printf ("HTTP FastDL failed for %s (%s) - falling back to UDP\n", retry_file, herr);
			if (retry_file[0])
				CL_HttpDL_MarkFailed (retry_file);
			cls.downloadpercent = 0;
			cls.dl_start = -1;
			cls.downloadname[0] = 0;
			CL_DownloadSetPending (false);
			if (retry_file[0] && CL_CheckOrDownloadFile (retry_file))
				CL_RequestNextDownload ();
			return CL_DownloadActive ();
		}
	}
	// Transmit immediately on file transitions (queued download5/precache) or chunk-0 prime to avoid inter-file dead stalls
	urgent = (cls.netchan.message.cursize && Netchan_CanReliable (&cls.netchan)) || dl_prime_send;
	if (!urgent && !DLS_PacketDue (now, cls.netchan.last_sent, CL_DownloadPps ()))
		return true;
	dl_prime_send = false;
	CL_DownloadOldNext (now);
	len = CL_DownloadBuildRequests (req, sizeof(req), now);
	if (len || cls.netchan.message.cursize || cls.netchan.incoming_reliable_sequence != cls.netchan.incoming_reliable_sent
		|| now - cls.netchan.last_sent > 1000)
		Netchan_Transmit (&cls.netchan, len, req);
	return true;
}

/* helper of CL_ParsePushDownload; true when every byte of the received download buffer
   (cls.dl_got) from the current position (cls.dl_written) + 1 up to len is non-zero */
int CL_PushDownloadScan (int len)
{
	int		i;

	if (len <= cls.dl_written)
		return 0;
	for (i = cls.dl_written + 1; i < len; i++)
	{
		if (((char *)cls.dl_got)[i] == 0)
			return 0;
	}
	return 1;
}


/*
=====================================================================

  SERVER CONNECTING MESSAGES

=====================================================================
*/

/* the running download is given up: its buffers are freed and its temp file closed and removed, then the next file is asked for */
static void CL_DownloadFail (const char *why)
{
	char	name[MAX_OSPATH];

	Com_Printf ("Download of %s failed: %s\n", cls.downloadname, why);
	XDL_Free (&dl_xdl);
	CL_FreePushDownload ();
	if (cls.download)
	{
		fclose (cls.download);
		cls.download = NULL;
		CL_DownloadFileName (name, sizeof(name), cls.downloadtempname);
		FS_remove (name);		// what was written may be wrong: it is not resumed from
	}
	cls.downloadpercent = 0;
	cls.dl_start = -1;
	CL_RequestNextDownload ();
}

/*
=====================
CL_ParsePushDownload

Kingpin 1.21 chunked download (svc_pushdownload).  Message: short size, then (size > 0) long total file size,
long download id, long chunk number, size data bytes.  size == 0 acknowledges a chunk request (long chunk number follows),
size == -1 means the server has no such file.  cls.dl_*: dl_nblocks number of 1K chunks, [1] byte per
chunk "received", [2] int per chunk "time requested", [3] the data (1K per chunk), [4] last chunk written to disk (in order),
[5] chunks received, [6] id of the running download (-1 none).
=====================
*/
static int		dl_push_size;		// the file's size as the first chunk gave it

void CL_ParsePushDownload (void)
{
	int		size, total, id, chunk;
	int		have, rem, nblocks;
	char	buf[1024];
	char	name[MAX_OSPATH];
	char	name2[MAX_OSPATH];
	char	name3[MAX_OSPATH];

	size = MSG_ReadShort (&net_message);
	if (size == 0)
	{
		chunk = MSG_ReadLong (&net_message);
		if (cls.dl_reqtime && chunk >= 0 && chunk < cls.dl_nblocks)
			((int *)cls.dl_reqtime)[chunk] = 0;
		return;
	}
	if (size == -1)
	{
		MSG_ReadByte (&net_message);
		Com_Printf ("Server does not have this file.\n");
		CL_DownloadAddMissing (cls.downloadname);
		if (cls.download)
		{
			fclose (cls.download);
			cls.download = NULL;
		}
		CL_RequestNextDownload ();
		return;
	}

	total = MSG_ReadLong (&net_message);
	id = MSG_ReadLong (&net_message);
	chunk = MSG_ReadLong (&net_message);

	if (size < 0 || size > (int)sizeof(buf) || net_message.readcount + size > net_message.cursize)
		Com_Error (ERR_DROP, "CL_ParsePushDownload: bad chunk size %d", size);	// fast-downloads: was copied into buf unchecked
	memcpy (buf, net_message.data + net_message.readcount, size);
	net_message.readcount += size;

	if (!CL_DownloadActive () || cls.dl_start < 0 || id != cls.dl_start)
		return;			// another download's, or none running

	if (cls.dl_got)
	{
		if (total != dl_push_size)
		{
			Com_Printf ("Bad download size %d (the file is %d bytes), chunk ignored\n", total, dl_push_size);
			return;
		}
	}
	else if (total <= 0 || total > XDL_MAX_STREAM)
	{
		CL_DownloadFail (va ("the server gives its size as %i bytes", total));
		return;
	}
	nblocks = (total + 1023) / 1024;

	// every chunk is 1024 bytes but the last, which ends at the end of the file
	if (chunk < 0 || chunk >= nblocks || size != (chunk < nblocks - 1 ? 1024 : total - chunk * 1024))
	{
		Com_Printf ("Bad download chunk %d (%d bytes) of %d, ignored\n", chunk, size, nblocks);
		return;
	}

	have = 0;
	if (chunk == 0 && cls.dl_nblocks < 0)
		cls.dl_nblocks = 0;

	if (!cls.dl_got)
	{
		// first chunk: allocate the bookkeeping (a negative count is a number of chunks already on disk)
		if (cls.dl_nblocks < 0)
			have = -cls.dl_nblocks;
		if (have > total / 1024)
		{
			CL_DownloadFail (va ("the file is smaller than the %i KB already received", have));
			return;
		}
		cls.dl_recvd = have;
		cls.dl_nblocks = nblocks;
		dl_push_size = total;
		cls.dl_got = malloc (nblocks);
		cls.dl_reqtime = malloc (nblocks * 4);
		cls.dl_data = malloc (total);
		if (!cls.dl_got || !cls.dl_reqtime || !cls.dl_data)
		{
			CL_DownloadFail (va ("not enough memory for %i bytes", total));
			return;
		}
		memset ((void *)cls.dl_got, 0, nblocks);
		memset ((void *)cls.dl_reqtime, 0, nblocks * 4);
		memset ((void *)cls.dl_data, 0, total);
		cls.dl_written = -1;
		if (have)
		{
			cls.dl_written = have - 1;
			do
			{
				have--;
				((char *)cls.dl_got)[have] = 1;
			} while (have);
		}
		((int *)cls.dl_reqtime)[chunk] = cls.realtime;
	}

	// open the file if not opened yet
	if (!cls.download)
	{
		CL_DownloadFileName (name, sizeof(name), cls.downloadtempname);
		FS_CreatePath (name);
		cls.download = FS_fopen (name, "wb");
		if (!cls.download)
		{
			// fast-downloads: the data was skipped above already (the original game skipped it twice and lost its place in the packet; the community
			// patch jumps over this second skip: CL_ParsePushDownload)
			Com_Printf ("Failed to open %s\n", cls.downloadtempname);
			CL_RequestNextDownload ();
			return;
		}
	}

	if (((char *)cls.dl_got)[chunk])
	{
		Com_DPrintf ("Duplicate chunk received (%d), ignoring.\n", chunk);
	}
	else
	{
		// fast-downloads: a chunk is taken even when its request time was cleared (a "size 0" reply, or an answer to an earlier request of
		// the same chunk); the original game threw it away. As the community patch does (CL_ParsePushDownload: jne -> jmp).
		Com_DPrintf ("Chunk received: %d\n", chunk);
		memcpy ((char *)cls.dl_data + chunk * 1024, buf, size);
		cls.dl_recvd++;
		((char *)cls.dl_got)[chunk] = 1;
		if (CL_PushDownloadScan (chunk))
		{
			fwrite ((char *)cls.dl_data + (cls.dl_written + 1) * 1024, 1,
				(chunk - (cls.dl_written + 1)) * 1024 + size, cls.download);
			cls.dl_written = chunk;
		}
	}

	CL_FindFreeDownloadSlot ();

	if (cls.dl_recvd < cls.dl_nblocks)
	{
		cls.downloadpercent = (int)((float)cls.dl_recvd / ((float)cls.dl_nblocks * 1.0) * 100.0);
		return;
	}

	// every chunk is here: write what is left, free everything and move the temp file into place
	if (cls.dl_written < cls.dl_nblocks - 1)
	{
		rem = dl_push_size % 1024;
		if (rem == 0)
			rem = 1024;
		fwrite ((char *)cls.dl_data + (cls.dl_written + 1) * 1024, 1,
			(cls.dl_nblocks - cls.dl_written - 2) * 1024 + rem, cls.download);
	}
	CL_FreePushDownload ();
	fclose (cls.download);

	CL_DownloadFileName (name2, sizeof(name2), cls.downloadtempname);
	CL_DownloadFileName (name3, sizeof(name3), cls.downloadname);
	CL_DownloadInstall (name2, name3);

	cls.download = NULL;
	cls.downloadpercent = 0;
	cls.dl_start = -1;

	CL_RequestNextDownload ();
}


/*
=====================
CL_ParseXDownload

fast-downloads: svc_xdownload, a kpded2 server's chunked (and usually compressed) download to a client that announced "cmp=1". Format in
cl_xdl.h, read from the community patch's client (its svc 25/26 handler, reached from CL_ParseServerMessage);
the code is its own. The patch hands the output to the 1 KB chunk code; this writes it straight to the file.
=====================
*/
static int		xdl_start_ms;

static int CL_XDownloadSink (void *ctx, const unsigned char *data, int len)
{
	return fwrite (data, 1, len, cls.download) == (size_t)len;
}

/* the temp file, open and positioned at the transfer's resume point */
static qboolean CL_XDownloadOpen (int offset)
{
	char	name[MAX_OSPATH];
	long	have;

	if (!cls.download)
	{
		if (offset)
			return false;		// the server resumes a file this client does not have
		CL_DownloadFileName (name, sizeof(name), cls.downloadtempname);
		FS_CreatePath (name);
		cls.download = FS_fopen (name, "wb");
		return cls.download != NULL;
	}
	fseek (cls.download, 0, SEEK_END);
	have = ftell (cls.download);
	if (have < offset)
		return false;
	if (have > offset)
	{
		fflush (cls.download);
		if (Sys_TruncateFile (cls.download, offset))
			return false;
	}
	return fseek (cls.download, offset, SEEK_SET) == 0;
}

void CL_ParseXDownload (void)
{
	int		len, id, blk, size = 0, usize = 0, ret;
	byte	*data;
	char	err[128];

	len = (cls.serverProtocol == PROTOCOL_KPX) ? (int)(unsigned short)MSG_ReadShort (&net_message) : MSG_ReadShort (&net_message);
	id = MSG_ReadLong (&net_message);
	blk = MSG_ReadLong (&net_message);
	if (blk <= 0)
	{
		size = MSG_ReadLong (&net_message);
		usize = MSG_ReadLong (&net_message);
	}
	if (len < 0 || net_message.readcount + len > net_message.cursize)
		Com_Error (ERR_DROP, "CL_ParseXDownload: bad length %d", len);
	data = net_message.data + net_message.readcount;
	net_message.readcount += len;

	if (id != cls.dl_start || !cls.downloadname[0])
		return;			// another download's, or one that ended
	if (blk <= 0 && !(dl_xdl.active && dl_xdl.id == id))
	{
		// the first packet of the file
		if (XDL_Begin (&dl_xdl, id, blk, size, usize, err, sizeof(err)) < 0)
		{
			CL_DownloadFail (err);
			return;
		}
		if (!CL_XDownloadOpen (dl_xdl.offset))
		{
			CL_DownloadFail (va ("cannot write %s at %i", cls.downloadtempname, dl_xdl.offset));
			return;
		}
		xdl_start_ms = Sys_Milliseconds ();
		if (dl_xdl.nchunks > 1)
		{
			DLS_CtlPrime (&dl_ctl, xdl_start_ms, XDL_CHUNK, XDL_MAX_PER_PACKET);
			dl_prime_send = true;
		}
		// the in-game check of this feature: this line says the kpded2 transfer (and its compression) is in use
		if (dl_xdl.compressed)
			Com_Printf ("kpded2 download: %s, %i KB, compressed to %i KB%s\n", cls.downloadname, (dl_xdl.file_size + 1023) / 1024,
				(dl_xdl.stream_len + 1023) / 1024, dl_xdl.offset ? va (", resumed at %i KB", dl_xdl.offset / 1024) : "");
		else
			Com_Printf ("kpded2 download: %s, %i KB, uncompressed%s\n", cls.downloadname, (dl_xdl.file_size + 1023) / 1024,
				dl_xdl.offset ? va (", resumed at %i KB", dl_xdl.offset / 1024) : "");
	}
	else if (!dl_xdl.active || dl_xdl.id != id)
		return;			// a chunk of a transfer that is not running here (its first packet was lost, or it is complete)

	ret = XDL_Chunk (&dl_xdl, blk > 0 ? blk : 0, data, len, Sys_Milliseconds (), CL_XDownloadSink, NULL, err, sizeof(err));
	if (ret == XDL_ERROR)
	{
		CL_DownloadFail (err);
		return;
	}
	cls.downloadpercent = XDL_Percent (&dl_xdl);
	if (ret != XDL_DONE)
		return;

	{
		char	oldn[MAX_OSPATH], newn[MAX_OSPATH];
		int		ms = Sys_Milliseconds () - xdl_start_ms;
		int		kb = (dl_xdl.file_size - dl_xdl.offset + 1023) / 1024;

		Com_Printf ("kpded2 download: %s complete, %i KB in %.1f s (%i KB sent, %.0f KB/s)\n", cls.downloadname, kb, ms / 1000.0,
			(dl_xdl.stream_len + 1023) / 1024, ms > 0 ? dl_xdl.stream_len / 1.024 / ms : 0.0);
		XDL_Free (&dl_xdl);
		fclose (cls.download);
		CL_DownloadFileName (oldn, sizeof(oldn), cls.downloadtempname);
		CL_DownloadFileName (newn, sizeof(newn), cls.downloadname);
		CL_DownloadInstall (oldn, newn);
		cls.download = NULL;
		cls.downloadpercent = 0;
		cls.dl_start = -1;
		CL_RequestNextDownload ();
	}
}

/*
=====================
kpded2's update rate (cl_xdl.h): a server running above 10 frames a second says so with "\x7Fp fps N" (only to a client that sent the
connect word "fps"), sends 10 snapshots a second until the client asks for more with "\x7Fp upd N", and names the rate it settled on
with "\x7Fp upd N" (also when it lowers it: rate below 15000, or deltas that keep failing). cl_updaterate 0 asks for the server's rate.
=====================
*/
cvar_t		*cl_updaterate;
static int	cl_upd_asked;		// the rate last asked for in this connection (0 none)

void CL_ResetServerRate (void)
{
	cls.sv_fps = 0;
	cls.update_fps = 10;
	cls.snapfix = false;
	cls.kpded2_proto = false;
	cls.pm_rules_explicit = false;
	cls.pm_rules_remote = PM_RULES_STOCK_121;
	cls.kpxnet_mask = 0;
	cls.kpxnet_dict_id = 0;
	cls.update_mask = UPDATE_MASK;
	cls.clk_dil_ppm = 0;
	cls.last_sent_ilrp = -1;
	cls.last_ilrp_rt = 0;
	cl_upd_asked = 0;
	cls.frame_msec = 100;
	SV_DemoSetFrameMsec (100);
	CL_InterpAuto_Reset ();
	CL_SyncPmoveRules ();
}

void CL_SetUpdateRate (int fps)
{
	int		msec = XDL_UpdateMsec (cls.sv_fps, fps);

	if (!msec)
	{
		Com_DPrintf ("kpded2: update rate %i not used\n", fps);
		return;
	}
	if (fps != cls.update_fps)
		Com_Printf ("kpded2: %i updates a second\n", fps);
	cls.update_fps = fps;
	cls.frame_msec = msec;
	SV_DemoSetFrameMsec (msec);		// a demo server plays a recorded message at that interval
}

void CL_RequestUpdateRate (void)
{
	int		want;

	if (!cls.sv_fps || cl.attractloop || (cls.state != ca_connected && cls.state != ca_active))
		return;		// only a server that announced its rate is asked (the 1999 server gives unknown commands to the game)
	want = cl_updaterate ? (int)cl_updaterate->value : 0;
	if (want <= 0 || want > cls.sv_fps)
		want = cls.sv_fps;
	if (want < XDL_FPS_MIN)
		want = XDL_FPS_MIN;
	if (want == cl_upd_asked)
		return;
	cl_upd_asked = want;
	MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
	MSG_WriteString (&cls.netchan.message, va ("\x7fp upd %i", want));
}

// once a frame: cl_updaterate changed while connected
void CL_CheckUpdateRate (void)
{
	if (cl_updaterate && cl_updaterate->modified)
	{
		cl_updaterate->modified = false;
		CL_RequestUpdateRate ();
	}
}

/*
=====================
CL_DemoStuffAllowed

True when a demo's stuffed text may run: "play ..." (as in the community patch, MonkeyHarris) or "precache", which
starts the load of the demo's map. The text must be one plain command: no ';', quote, '$' (a cvar's value), carriage
return or line break before its end.
=====================
*/
static qboolean CL_DemoStuffAllowed (const char *s)
{
	qboolean	play = !strncmp (s, "play ", 5);
	qboolean	precache = !strncmp (s, "precache", 8) && (!s[8] || s[8] == ' ' || s[8] == '\n');
	const char	*nl = strchr (s, '\n');

	return (play || precache) && !strpbrk (s, ";\"$\r") && (!nl || !nl[1]);
}

/*
=====================
CL_ParsePatchCmd

"\x7Fp ..." text a kpded2 server stuffs to a client that announced "cmp=1", "fps" or "snp" (cl_xdl.h). Never put in the command buffer:
an unknown command would go back to the server. From the community patch's client (svc_stufftext, CL_ParseServerMessage): the download
words, the update rate and the snap rounding. Returns false for any other text.
=====================
*/
static qboolean CL_ParsePatchCmd (const char *s)
{
	xdl_pcmd_t	p;

	if (CL_Vote_HandlePatchCmd (s))
	{
		CL_MarkServerExtended ();
		return true;
	}

	switch (XDL_ParsePatchCmd (s, &p))
	{
	case XDL_P_NONE:
		return false;
	case XDL_P_DLR:
		CL_MarkServerExtended ();
		cls.kpded2_proto = true;
		CL_SyncPmoveRules ();
		if (p.a > 0)
			dl_ctl.server_cap = p.a;
		dl_lastok = p.b & 1;
		Com_DPrintf ("kpded2: download rate cap %i KB/s, last chunk early %s\n", dl_ctl.server_cap, dl_lastok ? "yes" : "no");
		break;
	case XDL_P_CMP:
		CL_MarkServerExtended ();
		cls.kpded2_proto = true;
		CL_SyncPmoveRules ();
		if (net_compress && net_compress->value)
		{
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, va ("\x7fp cmp %i", (int)net_compress->value));
		}
		break;
	case XDL_P_ERROR:
		CL_MarkServerExtended ();
		Com_Printf ("\n%s\n", p.text);
		break;
	case XDL_P_MODSTACK:
		CL_MarkServerExtended ();
		FS_SetServerModStack (strcmp (p.text, "-") == 0 ? "" : p.text);
		break;
	case XDL_P_RGT:
		CL_MarkServerExtended ();
		if (p.text[0] && DLS_DownloadPathSafe (p.text) && p.text[0] != '@' && strlen (p.text) < sizeof(cl_server_rgt))
			Com_sprintf (cl_server_rgt, sizeof(cl_server_rgt), "%s", p.text);
		break;
	case XDL_P_FPS:
		CL_MarkServerExtended ();
		cls.kpded2_proto = true;
		CL_SyncPmoveRules ();
		if (p.a < XDL_FPS_MIN || p.a > XDL_FPS_MAX || p.a % 10)
		{
			Com_DPrintf ("kpded2: server frame rate %i not used\n", p.a);
			break;
		}
		cls.sv_fps = p.a;
		Com_Printf ("kpded2: the server runs at %i frames a second\n", p.a);
		CL_SetUpdateRate (cls.update_fps);	// the interval of the current rate in the server's own time steps
		CL_RequestUpdateRate ();
		break;
	case XDL_P_UPD:
		CL_MarkServerExtended ();
		CL_SetUpdateRate (p.a);
		break;
	case XDL_P_SNP:
		CL_MarkServerExtended ();
		cls.snapfix = true;
		CL_SyncPmoveRules ();
		Com_DPrintf ("kpded2: positions rounded to the nearest eighth\n");
		break;
	case XDL_P_KPXNET:			// Wave 2 WC-1: two-phase negotiated wire-extension offer ("\x7Fp kpxnet <hex> [dict_id]")
		CL_MarkServerExtended ();
		cls.kpded2_proto = true;
		{
			/* During demo playback (cl.attractloop), always allow KPXNET_RING64 so 64-slot delta frames decode even with cl_kpxnet 0. */
			unsigned int allow_mask = cl.attractloop ? KPXNET_RING64 : CL_KpxNetSupportedMask ();
			unsigned int agreed = ((unsigned int)p.a) & allow_mask;
			cls.kpxnet_mask = agreed;
			cls.kpxnet_dict_id = 0;
			cls.update_mask = (agreed & KPXNET_RING64) ? (KPX_UPDATE_BACKUP_MAX - 1) : UPDATE_MASK;
			CL_EnsureParseEntities ();
			if (!cl.attractloop && cls.state >= ca_connected)
			{
				MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
				MSG_WriteString (&cls.netchan.message, va ("\x7fp kpxack %x 0", agreed));
				CL_SyncKPXUserinfo ();
			}
			Com_DPrintf ("kpxnet: agreed mask 0x%x (offered 0x%x)\n", agreed, (unsigned int)p.a);
		}
		break;
	case XDL_P_CLK:				// Wave 2 B4: server command-queue clock dilation ("\x7Fp clk <ppm>")
		CL_MarkServerExtended ();
		if (cls.kpxnet_mask & KPXNET_CLKDIL)
		{
			int ppm = p.a;
			if (ppm < -2000) ppm = -2000;
			else if (ppm > 2000) ppm = 2000;
			cls.clk_dil_ppm = ppm;
		}
		break;
	case XDL_P_OPTS:			// KPX synced server options: per-connection overrides, never written to the user's cvars (kp_svopts.c)
		CL_MarkServerExtended ();
		KP_OptApplyLine (p.args ? p.args : "");
		{
			char	pmr_val[32];
			if (KP_OptGetRemote ("sv_pmove_rules", pmr_val, sizeof(pmr_val)))
			{
				cls.pm_rules_explicit = true;
				cls.pm_rules_remote = (unsigned int)strtoul (pmr_val, NULL, 0) & PMR_ALL_KNOWN_MASK;
			}
			CL_SyncPmoveRules ();
		}
		break;
	case XDL_P_OPTSEND:
		CL_MarkServerExtended ();
		KP_OptMarkSynced ();
		CL_SyncPmoveRules ();
		Com_DPrintf ("kpx: server options synced\n");
		break;
	case XDL_P_HTTPDL:			// KPX Step 5a: native HTTP/HTTPS FastDL ("\x7Fp httpdl base|get"), parsed directly without Cbuf $cvar expansion
		CL_MarkServerExtended ();
		{
			int					server_priv = (cls.netchan.remote_address.type == NA_LOOPBACK)
				|| (cls.netchan.remote_address.type == NA_IP
					&& CL_HttpDL_IsPrivateAddress (cls.netchan.remote_address.ip));
			char				rel[HTTPDL_MAX_RELPATH_LEN];
			char				sha[65];
			unsigned long long	fsize = 0;
			httpdl_cmd_t		hcmd = CL_HttpDL_HandlePatchArgs (p.args ? p.args : "", server_priv,
				rel, (int)sizeof(rel), &fsize, sha, (int)sizeof(sha));

			if (hcmd == HTTPDL_CMD_BASE)
			{
				Com_DPrintf ("httpdl: mirror base %s\n", CL_HttpDL_GetBaseUrl ());
			}
			else if (hcmd == HTTPDL_CMD_GET)
			{
				if (cl_httpdl && cl_httpdl->value && CL_KPXClientOptsAllowed () && cls.state == ca_connected && cls.downloadname[0]
					&& !Q_stricmp (cls.downloadname, rel)
					&& !CL_HttpDL_IsActive () && !CL_HttpDL_IsFailed (rel))
				{
					char	temp_os[MAX_OSPATH];
					char	herr[128];

					if (cls.download)
					{
						fclose (cls.download);
						cls.download = NULL;
					}
					XDL_Free (&dl_xdl);
					CL_FreePushDownload ();
					CL_DownloadFileName (temp_os, sizeof(temp_os), cls.downloadtempname);
					FS_CreatePath (temp_os);
					if (CL_HttpDL_Start (cls.downloadname, temp_os, fsize, sha[0] ? sha : NULL, herr, (int)sizeof(herr)))
					{
						cls.downloadpercent = 0;
						cls.dl_start = -1;
						CL_DownloadSetPending (true);
						Com_Printf ("HTTP FastDL (server-directed): %s\n", cls.downloadname);
					}
					else
					{
						char	retry_file[MAX_QPATH];

						Com_DPrintf ("HTTP FastDL directive skipped for %s (%s), falling back to UDP\n", rel, herr);
						CL_HttpDL_MarkFailed (rel);
						Com_sprintf (retry_file, sizeof(retry_file), "%s", cls.downloadname);
						cls.downloadname[0] = 0;
						CL_DownloadSetPending (false);
						if (retry_file[0] && CL_CheckOrDownloadFile (retry_file))
							CL_RequestNextDownload ();
					}
				}
			}
			else
			{
				Com_DPrintf ("httpdl: rejected directive\n");
			}
		}
		break;
	case XDL_P_KPXFX:			// KPX client visuals: item timers, Protocol 32 entity scale, Bagman winner, Crash radar (cl_kpx_fx.c)
		CL_MarkServerExtended ();
		if (!strcmp (p.text, "ckicklock"))
		{
			int on = 0;
			if (p.args && sscanf (p.args, "%d", &on) == 1)
			{
				if (on)
				{
					if (!cl.kpx_kick_airlock)
						cl.kpx_kick_airlock_airborne = false;
					cl.kpx_kick_airlock = true;
				}
				else
				{
					cl.kpx_kick_airlock = false;
					cl.kpx_kick_airlock_airborne = false;
				}
			}
		}
		else if (!CL_KPX_HandlePatchCmd (s))
			Com_DPrintf ("kpx command not used: %s\n", p.text);
		break;
	default:
		CL_MarkServerExtended ();
		Com_DPrintf ("kpded2 command not used: %s\n", p.text);
		break;
	}
	return true;
}


/*
=====================
CL_FilterStuffedSensitivity

KPX cl_zoom_sens: drops "sensitivity N" / "set[a|u|s] sensitivity N" commands from server-stuffed text (mods that zoom by
rewriting the user's archived sensitivity, then fail to restore it on death or disconnect). The zoom is FOV-scaled locally in
in_win.c instead. Other commands of the same text are kept in order. Returns s itself when nothing was dropped.
=====================
*/
static qboolean CL_StuffCmdSetsSensitivity (const char *cmd, int len)
{
	char	tok[2][32];
	int		t, i = 0, n;

	for (t = 0; t < 2; t++)
	{
		while (i < len && (cmd[i] == ' ' || cmd[i] == '\t'))
			i++;
		if (i < len && cmd[i] == '"')
			i++;
		for (n = 0; i < len && cmd[i] != ' ' && cmd[i] != '\t' && cmd[i] != '"'; i++)
			if (n < (int)sizeof(tok[t]) - 1)
				tok[t][n++] = cmd[i];
		tok[t][n] = 0;
		if (i < len && cmd[i] == '"')
			i++;
	}
	if (!Q_stricmp (tok[0], "sensitivity"))
		return true;
	if ((!Q_stricmp (tok[0], "set") || !Q_stricmp (tok[0], "seta") || !Q_stricmp (tok[0], "setu") || !Q_stricmp (tok[0], "sets"))
		&& !Q_stricmp (tok[1], "sensitivity"))
		return true;
	return false;
}

char *CL_FilterStuffedSensitivity (char *s)
{
	static char	out[2048];		// MSG_ReadString's limit
	int			start = 0, i, len, olen = 0, dropped = 0;
	qboolean	quoted = false;

	if (!s || !strstr (s, "ensitivity"))	// cheap reject (any case of the first letter)
		return s;
	len = (int)strlen (s);
	for (i = 0; i <= len; i++)
	{
		if (i < len && s[i] == '"')
			quoted = !quoted;
		if (i == len || s[i] == '\n' || (!quoted && s[i] == ';'))
		{
			int	seg = i - start;

			if (CL_StuffCmdSetsSensitivity (s + start, seg))
			{
				dropped++;
				Com_DPrintf ("cl_zoom_sens: kept the user's sensitivity (dropped a stuffed \"%.*s\")\n", seg, s + start);
			}
			else if (olen + seg + 1 < (int)sizeof(out))
			{
				memcpy (out + olen, s + start, seg);
				olen += seg;
				if (i < len)
					out[olen++] = s[i];
			}
			if (i < len && s[i] == '\n')
				quoted = false;
			start = i + 1;
		}
	}
	if (!dropped)
		return s;
	out[olen] = 0;
	// nothing but separators left: no command at all
	for (i = 0; i < olen; i++)
		if (out[i] != '\n' && out[i] != ';' && out[i] != ' ' && out[i] != '\r')
			return out;
	out[0] = 0;
	return out;
}


/*
=====================
CL_ParseDownload

A download message has been received from the server
=====================
*/
void CL_ParseDownload (void)
{
	int		size, percent;
	char	name[MAX_OSPATH];

	// read the data
	size = MSG_ReadShort (&net_message);
	percent = MSG_ReadByte (&net_message);
	if (size < 0)
	{
		if (size == -1)
			Com_Printf ("File not found.\n");
		CL_DownloadAddMissing (cls.downloadname);
		if (cls.download)
		{
			// if here, we tried to resume a file but the server said no
			fclose (cls.download);
			cls.download = NULL;
		}
		CL_RequestNextDownload ();
		return;
	}

	// open the file if not opened yet
	if (!cls.download)
	{
		CL_DownloadFileName(name, sizeof(name), cls.downloadtempname);

		FS_CreatePath (name);

		cls.download = FS_fopen (name, "wb");
		if (!cls.download)
		{
			net_message.readcount += size;
			Com_Printf ("Failed to open %s\n", cls.downloadtempname);
			CL_RequestNextDownload ();
			return;
		}
	}

	fwrite (net_message.data + net_message.readcount, 1, size, cls.download);
	net_message.readcount += size;

	if (percent != 100)
	{
		// request next block
// change display routines by zoid
#if 0
		Com_Printf (".");
		if (10*(percent/10) != cls.downloadpercent)
		{
			cls.downloadpercent = 10*(percent/10);
			Com_Printf ("%i%%", cls.downloadpercent);
		}
#endif
		cls.downloadpercent = percent;

		dl_wantnext = 1;		// "nextdl", at once unless max_download_rate holds it back (CL_DownloadOldNext)
		CL_DownloadOldNext (Sys_Milliseconds ());
	}
	else
	{
		char	oldn[MAX_OSPATH];
		char	newn[MAX_OSPATH];

//		Com_Printf ("100%%\n");

		fclose (cls.download);

		// rename the temp file to it's final name
		CL_DownloadFileName(oldn, sizeof(oldn), cls.downloadtempname);
		CL_DownloadFileName(newn, sizeof(newn), cls.downloadname);
		CL_DownloadInstall (oldn, newn);

		cls.download = NULL;
		cls.downloadpercent = 0;

		// get another file if needed

		CL_RequestNextDownload ();
	}
}


/*
=====================================================================

  SERVER CONNECTING MESSAGES

=====================================================================
*/

/*
==================
CL_ParseServerData
==================
*/
void CL_ParseServerData (void)
{
	char	*str;
	const char	*problem;
	int		i;
	
	Com_DPrintf ("Serverdata packet received.\n");
	cl_soundload.t_serverdata = KPLog_Time ();		// the handshake fields of the map.load event (cl_view.c)
	cl_soundload.trips = 0;
//
// wipe the client_state_t struct
//
	CL_ClearState ();
	cls.state = ca_connected;

// parse protocol version number
	i = MSG_ReadLong (&net_message);
	cls.serverProtocol = i;

	if (i == PROTOCOL_KPX)
	{
		kpx_caps_t	caps;
		byte		*old_rcv = cls.netchan.kpx_frag_recv_buf;

		if (!Com_ServerState() && (!kp_extlimits_game || kp_extlimits_game->value == 0))
			Com_Error (ERR_DROP, "Server uses extended protocol %i (kp_extlimits_game is 0)", i);
		KPX_ReadCaps (&net_message, &caps);
		if (!KPX_CapsValidate (&caps))
			Com_Error (ERR_DROP, "Invalid KPX server capabilities");
		CL_AllocStatePools (&caps);
		Netchan_EnableKPX (&cls.netchan, (int)caps.max_msglen);
		if (cl_parse_depth && old_rcv && cl_parse_saved.data == old_rcv && cls.netchan.kpx_frag_recv_buf)
		{
			cl_parse_saved.data = cls.netchan.kpx_frag_recv_buf;
			cl_parse_saved.maxsize = cls.netchan.kpx_max_msglen;
		}
		MSG_SetReadProtocol (PROTOCOL_KPX);
		CL_MarkServerExtended ();
	}
	else
	{
		byte		*old_rcv = cls.netchan.kpx_frag_recv_buf;
		qboolean	keep_loopback_demo_frag = (cls.netchan.remote_address.type == NA_LOOPBACK && SV_DemoPlaying ()) ? true : false;

		// BIG HACK to let demos from release work with the 3.0x patch!!!
		if (!Com_ServerState() && i != PROTOCOL_VERSION)
			Com_Error (ERR_DROP,"Server returned version %i, not %i", i, PROTOCOL_VERSION);
		if (!keep_loopback_demo_frag)
		{
			if (cl_parse_depth && old_rcv && cl_parse_saved.data == old_rcv)
			{
				int copy_len = cl_parse_saved.cursize;
				if (copy_len < 0)
					copy_len = 0;
				if (copy_len > (int)sizeof(net_message_buffer))
					copy_len = (int)sizeof(net_message_buffer);
				if (copy_len > 0)
					memcpy (net_message_buffer, old_rcv, (size_t)copy_len);
				cl_parse_saved.data = net_message_buffer;
				cl_parse_saved.maxsize = sizeof(net_message_buffer);
				cl_parse_saved.cursize = copy_len;
				if (cl_parse_saved.readcount > copy_len)
					cl_parse_saved.readcount = copy_len;
			}
			else if (!cl_parse_depth && old_rcv && net_message.data == old_rcv)
			{
				int copy_len = net_message.cursize;
				if (copy_len < 0)
					copy_len = 0;
				if (copy_len > (int)sizeof(net_message_buffer))
					copy_len = (int)sizeof(net_message_buffer);
				if (copy_len > 0)
					memcpy (net_message_buffer, old_rcv, (size_t)copy_len);
				net_message.data = net_message_buffer;
				net_message.maxsize = sizeof(net_message_buffer);
				net_message.cursize = copy_len;
				if (net_message.readcount > copy_len)
					net_message.readcount = copy_len;
			}
			Netchan_FreeKPX (&cls.netchan);
		}
		MSG_SetReadProtocol (PROTOCOL_VERSION);
	}

	cl.servercount = MSG_ReadLong (&net_message);
	cl.attractloop = MSG_ReadByte (&net_message);

	// game directory
	str = MSG_ReadString (&net_message);
	problem = FS_GamedirProblem (str);
	if (problem)
		Com_Error (ERR_DROP, "The server's game directory is not usable: %s", problem);
	strncpy (cl.gamedir, str, sizeof(cl.gamedir)-1);

	/* Snapshot user binds and archived cvars before ANY remote server (same-gamedir OR
	 * remote mod) can send svc_stufftext or run a remote mod's autoexec.cfg. */
	if (!Com_ServerState () && !cl.attractloop)
	{
		Key_SaveStartupBindings ();
		CL_SaveStartupCvars ();
	}

	// set gamedir
	if (!CL_SameGamedir (fs_gamedirvar ? fs_gamedirvar->string : "", str))
	{
		qboolean returning_to_startup = false;
		if (!Com_ServerState () && !cl.attractloop)
		{
			FS_SetRemoteModActive (true, false);
			CL_ModBinds_Flush ();
			returning_to_startup = CL_SameGamedir (str, cl_startup_gamedir);
			if (!cl_remote_gamedir_changed)
			{
				if (!returning_to_startup)
				{
					CL_WriteConfiguration ();
					cl_remote_gamedir_changed = true;
				}
			}
			else
			{
				Key_RestoreStartupBindings (false);
				CL_RestoreStartupCvars (false);
			}
		}
		if (!Com_ServerState () && !cl.attractloop && cl_remote_gamedir_changed && !returning_to_startup)
		{
			fs_exec_autoexec_as_stufftext = true;
			CL_MarkStuffedQueued ();
			Cvar_Set ("game", str);
			fs_exec_autoexec_as_stufftext = false;
			/* Queue after FS_ExecAutoexec()'s "exec autoexec.cfg" so user-saved
			 * per-mod binds (<mod>/kpx_binds.cfg) and Crash defaults win over mod autoexec.cfg. */
			Cbuf_AddLocalText ("cl_apply_mod_binds\n");
		}
		else
		{
			Cvar_Set ("game", str);
			if (!Com_ServerState () && !cl.attractloop && returning_to_startup)
			{
				cl_remote_gamedir_changed = false;
				CL_ModBinds_Clear ();
			}
			CL_ApplyCrashDefaultBinds (false);
		}
	}
	else if (!Com_ServerState () && !cl.attractloop)
	{
		FS_SetRemoteModActive (true, true);
	}

	/* Push full KPX/mod userinfo (pnas/clzs/crdr/gl_mode) over the 512-byte clc_userinfo
	 * channel once connected so the initial connect packet stays <=126 bytes for stock 1.21. */
	if (!cl.attractloop && (cls.serverProtocol == PROTOCOL_KPX || Com_ServerState () || cl.gamedir[0]))
		userinfo_modified = true;

	// parse player entity number
	cl.playernum = MSG_ReadShort (&net_message);

	// get the full level name
	str = MSG_ReadString (&net_message);

	if (cl.playernum == -1 && cl.attractloop != 2)
	{	// playing a cinematic or showing a pic, not a level
		SCR_PlayCinematic (str);
	}
	else
	{
		// seperate the printfs so the server message can have a color
		Com_Printf("\n\n\35\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\37\n\n");
		Com_Printf ("%c%s\n", 2, str);

		// need to prep refresh at next oportunity
		cl.refresh_prepped = false;
	}
}

/*
==================
CL_ParseBaseline
==================
*/
void CL_ParseBaseline (void)
{
	entity_state_t	*es;
	int				bits;
	int				newnum;
	entity_state_t	nullstate;

	memset (&nullstate, 0, sizeof(nullstate));

	newnum = CL_ParseEntityBits ((unsigned *)&bits);
	es = &cl_entities[newnum].baseline;
	CL_ParseDelta (&nullstate, es, newnum, bits);
	CL_LiftGrenadeFromSolid (&nullstate, es);
}




/*
=====================================================================

ACTION MESSAGES

=====================================================================
*/



/*
KPX extended accessories: prefers <dir>extras_kpx.txt when present, falling back to <dir>extras.txt
(through the file system, so player models in .pak archives or mod folders work). Same grammar:
"1..4 <Title>" selects a group, "+ <item>" adds up to 35 items per group ('1'..'9' = 1..9, 'a'..'z' = 10..35).
Also caches per-head accessory fit rules from <dir>extras_fit.txt.
*/
#define CL_META_CACHE_MAX			16
#define CL_EXTRAS_FIT_MAX_RULES		96

typedef struct
{
	char				dir[MAX_QPATH];
	qboolean			found;
	cl_extras_list_t	list;
} cl_extras_cache_t;

typedef struct
{
	char			head[CL_EXTRAS_NAME_LEN];
	char			item[CL_EXTRAS_NAME_LEN];
	cl_extra_fit_t	fit;
} cl_extra_fit_rule_t;

typedef struct
{
	char				dir[MAX_QPATH];
	qboolean			found;
	int					num_rules;
	cl_extra_fit_rule_t	rules[CL_EXTRAS_FIT_MAX_RULES];
} cl_extras_fit_cache_t;

typedef struct
{
	char		dir[MAX_QPATH];
	char		buf[192];
	int			ofs[3];
} cl_skinfolders_cache_t;

static cl_extras_cache_t		cl_extras_cache[CL_META_CACHE_MAX];
static int						cl_extras_cache_count = 0;
static int						cl_extras_cache_next = 0;
static cl_extras_fit_cache_t	cl_extras_fit_cache[CL_META_CACHE_MAX];
static int						cl_extras_fit_cache_count = 0;
static int						cl_extras_fit_cache_next = 0;
static cl_skinfolders_cache_t	cl_skinfolders_cache[CL_META_CACHE_MAX];
static int						cl_skinfolders_cache_count = 0;
static int						cl_skinfolders_cache_next = 0;

static void CL_ClearClientMetaCache (void)
{
	cl_extras_cache_count = 0;
	cl_extras_cache_next = 0;
	cl_extras_fit_cache_count = 0;
	cl_extras_fit_cache_next = 0;
	cl_skinfolders_cache_count = 0;
	cl_skinfolders_cache_next = 0;
}

void CL_ParseClearMetaCache (void)
{
	CL_ClearClientMetaCache ();
}

int CL_ExtrasDecodeChar (char ch)
{
	if (ch == '0')
		return 0;
	if (ch >= '1' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'z')
		return 10 + (ch - 'a');
	if (ch >= 'A' && ch <= 'Z')
		return 10 + (ch - 'A');
	return -1;
}

char CL_ExtrasEncodeIdx (int idx)
{
	if (idx <= 0 || idx > CL_EXTRAS_MAX_ITEMS)
		return '0';
	if (idx <= 9)
		return (char)('0' + idx);
	return (char)('a' + (idx - 10));
}

static void CL_StripMdxSuffix (char *s)
{
	size_t n = strlen (s);
	if (n > 4 && !Q_stricmp (s + n - 4, ".mdx"))
		s[n - 4] = 0;
}

qboolean CL_ReadExtras (const char *dir, cl_extras_list_t *out)
{
	char	path[MAX_QPATH], tok[MAX_QPATH];
	char	*buf, *text, *p;
	int		len, part = 0, j, n, ci, slot;

	memset (out, 0, sizeof(*out));
	for (ci = 0; ci < cl_extras_cache_count; ci++)
	{
		if (!Q_stricmp (cl_extras_cache[ci].dir, (char *)dir))
		{
			if (cl_extras_cache[ci].found)
				*out = cl_extras_cache[ci].list;
			return cl_extras_cache[ci].found;
		}
	}

	/* Prefer KPX extended manifest (up to 35 items/slot), fall back to stock extras.txt */
	Com_sprintf (path, sizeof(path), "%sextras_kpx.txt", dir);
	len = FS_LoadFile (path, (void **)&buf);
	if (len <= 0 || !buf)
	{
		Com_sprintf (path, sizeof(path), "%sextras.txt", dir);
		len = FS_LoadFile (path, (void **)&buf);
	}
	if (len <= 0 || !buf)
	{
		if (strlen (dir) < MAX_QPATH)
		{
			if (cl_extras_cache_count < CL_META_CACHE_MAX)
				slot = cl_extras_cache_count++;
			else
			{
				slot = cl_extras_cache_next;
				cl_extras_cache_next = (cl_extras_cache_next + 1) % CL_META_CACHE_MAX;
			}
			CL_CopyString (cl_extras_cache[slot].dir, dir, MAX_QPATH);
			cl_extras_cache[slot].found = false;
			memset (&cl_extras_cache[slot].list, 0, sizeof(cl_extras_cache[slot].list));
		}
		return false;
	}
	text = Z_Malloc (len + 1);
	memcpy (text, buf, len);
	text[len] = 0;
	FS_FreeFile (buf);

	for (p = text; *p; )
	{
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (!*p)
			break;
		if (*p == '#' || (p[0] == '/' && p[1] == '/'))
		{
			while (*p && *p != '\n')
				p++;
			continue;
		}
		if (*p >= '1' && *p <= '9')
		{
			part = *p++ - '1';
			n = 0;
			if (sscanf (p, " %63s%n", tok, &n) < 1)		// the group's title
				break;
			p += n;
			if (part >= 0 && part < CL_EXTRAS_GROUPS)
			{
				out->has_group[part] = true;
				CL_CopyString (out->titles[part], tok, CL_EXTRAS_NAME_LEN);
			}
		}
		else if (*p == '+')
		{
			p++;
			n = 0;
			if (sscanf (p, " %63s%n", tok, &n) < 1)
				break;
			p += n;
			if (part < 0 || part >= CL_EXTRAS_GROUPS)
				continue;
			for (j = 0; j < CL_EXTRAS_MAX_ITEMS; j++)
				if (!out->items[part][j][0])
					break;
			if (j < CL_EXTRAS_MAX_ITEMS)
				CL_CopyString (out->items[part][j], tok, CL_EXTRAS_NAME_LEN);
		}
		else
		{
			while (*p && *p != '\n')
				p++;
		}
	}
	Z_Free (text);
	if (strlen (dir) < MAX_QPATH)
	{
		if (cl_extras_cache_count < CL_META_CACHE_MAX)
			slot = cl_extras_cache_count++;
		else
		{
			slot = cl_extras_cache_next;
			cl_extras_cache_next = (cl_extras_cache_next + 1) % CL_META_CACHE_MAX;
		}
		CL_CopyString (cl_extras_cache[slot].dir, dir, MAX_QPATH);
		cl_extras_cache[slot].found = true;
		cl_extras_cache[slot].list = *out;
	}
	return true;
}

static const cl_extras_fit_cache_t *CL_LoadExtrasFit (const char *dir)
{
	char					path[MAX_QPATH];
	char					*buf, *text, *p;
	int						len, ci, slot;
	cl_extras_fit_cache_t	*entry;

	if (!dir || !dir[0])
		return NULL;

	for (ci = 0; ci < cl_extras_fit_cache_count; ci++)
	{
		if (!Q_stricmp (cl_extras_fit_cache[ci].dir, (char *)dir))
			return cl_extras_fit_cache[ci].found ? &cl_extras_fit_cache[ci] : NULL;
	}

	if (cl_extras_fit_cache_count < CL_META_CACHE_MAX)
		slot = cl_extras_fit_cache_count++;
	else
	{
		slot = cl_extras_fit_cache_next;
		cl_extras_fit_cache_next = (cl_extras_fit_cache_next + 1) % CL_META_CACHE_MAX;
	}
	entry = &cl_extras_fit_cache[slot];
	memset (entry, 0, sizeof(*entry));
	CL_CopyString (entry->dir, dir, MAX_QPATH);

	Com_sprintf (path, sizeof(path), "%sextras_fit.txt", dir);
	len = FS_LoadFile (path, (void **)&buf);
	if (len <= 0 || !buf)
		return NULL;

	text = Z_Malloc (len + 1);
	memcpy (text, buf, len);
	text[len] = 0;
	FS_FreeFile (buf);

	entry->found = true;
	p = text;
	while (*p && entry->num_rules < CL_EXTRAS_FIT_MAX_RULES)
	{
		char	line[256];
		char	*lp, *eol;
		size_t	llen;
		char	head_tok[64], item_tok[64], tok[96];
		int		n = 0;
		cl_extra_fit_rule_t rule;

		eol = strchr (p, '\n');
		llen = eol ? (size_t)(eol - p) : strlen (p);
		if (llen >= sizeof(line))
			llen = sizeof(line) - 1;
		memcpy (line, p, llen);
		line[llen] = 0;
		p = eol ? (eol + 1) : (p + strlen (p));

		lp = line;
		while (*lp == ' ' || *lp == '\t' || *lp == '\r')
			lp++;
		if (!*lp || *lp == '#' || (lp[0] == '/' && lp[1] == '/'))
			continue;

		if (sscanf (lp, "%63s %63s%n", head_tok, item_tok, &n) < 2)
			continue;
		lp += n;

		CL_StripMdxSuffix (head_tok);
		CL_StripMdxSuffix (item_tok);

		memset (&rule, 0, sizeof(rule));
		CL_CopyString (rule.head, head_tok, CL_EXTRAS_NAME_LEN);
		CL_CopyString (rule.item, item_tok, CL_EXTRAS_NAME_LEN);
		rule.fit.scale = 1.0f;

		while (sscanf (lp, " %95s%n", tok, &n) == 1)
		{
			lp += n;
			if (tok[0] == '#' || (tok[0] == '/' && tok[1] == '/'))
				break;
			if (!Q_stricmp (tok, "hide"))
			{
				rule.fit.hide = true;
				rule.fit.active = true;
			}
			else if (!Q_strncasecmp (tok, "scale=", 6))
			{
				float s = 1.0f;
				if (sscanf (tok + 6, "%f", &s) == 1)
				{
					if (s < 0.05f) s = 0.05f;
					if (s > 5.0f) s = 5.0f;
					rule.fit.scale = s;
					rule.fit.active = true;
				}
			}
			else if (!Q_strncasecmp (tok, "pitch=", 6))
			{
				float dp = 0.0f;
				if (sscanf (tok + 6, "%f", &dp) == 1)
				{
					rule.fit.pitch = dp;
					rule.fit.active = true;
				}
			}
			else if (!Q_strncasecmp (tok, "offset=", 7))
			{
				float ox = 0.0f, oy = 0.0f, oz = 0.0f;
				if (sscanf (tok + 7, "%f,%f,%f", &ox, &oy, &oz) == 3)
				{
					rule.fit.offset[0] = ox;
					rule.fit.offset[1] = oy;
					rule.fit.offset[2] = oz;
					rule.fit.active = true;
				}
			}
			else if (!Q_strncasecmp (tok, "pivot=", 6))
			{
				float px = 0.0f, py = 0.0f, pz = 0.0f;
				if (sscanf (tok + 6, "%f,%f,%f", &px, &py, &pz) == 3)
				{
					rule.fit.pivot[0] = px;
					rule.fit.pivot[1] = py;
					rule.fit.pivot[2] = pz;
					rule.fit.active = true;
				}
			}
		}

		if (rule.fit.active)
			entry->rules[entry->num_rules++] = rule;
	}

	Z_Free (text);
	return entry;
}

qboolean CL_LookupExtraFit (const char *dir, const char *head_stem, const char *item_name, cl_extra_fit_t *out)
{
	const cl_extras_fit_cache_t	*cache;
	int							i;

	if (out)
		memset (out, 0, sizeof(*out));
	if (!dir || !dir[0] || !head_stem || !head_stem[0] || !item_name || !item_name[0])
		return false;

	cache = CL_LoadExtrasFit (dir);
	if (!cache)
		return false;

	for (i = 0; i < cache->num_rules; i++)
	{
		if (!Q_stricmp ((char *)cache->rules[i].head, (char *)head_stem)
			&& !Q_stricmp ((char *)cache->rules[i].item, (char *)item_name))
		{
			if (out)
				*out = cache->rules[i].fit;
			return true;
		}
	}
	return false;
}

static void CL_ResolveClientExtraFits (clientinfo_t *ci, const char *head_stem)
{
	int m;

	if (!ci)
		return;
	CL_CopyString (ci->extra_head, (head_stem && head_stem[0]) ? head_stem : "head", CL_EXTRAS_NAME_LEN);
	for (m = 0; m < CL_EXTRAS_GROUPS; m++)
	{
		memset (&ci->extra_fit[m], 0, sizeof(ci->extra_fit[m]));
		if (ci->extra_name[m][0])
			CL_LookupExtraFit (ci->extra_dir, ci->extra_head, ci->extra_name[m], &ci->extra_fit[m]);
	}
}

// zeroes ci->model[], loads head/legs/body .mdx and the variant models listed in extras_kpx.txt / extras.txt
void CL_LoadClientModelParts (clientinfo_t *ci, char *dir, char *variant)
{
	static const char	*const part_files[3] = { "head.mdx", "legs.mdx", "body.mdx" };
	cl_extras_list_t	ex;
	char	path[64];
	char	*vp;
	int		i, j, k;

	memset (ci->model, 0, sizeof(ci->model));
	CL_CopyString (ci->extra_dir, dir, sizeof(ci->extra_dir));
	CL_CopyString (ci->extra_head, "head", sizeof(ci->extra_head));
	memset (ci->extra_name, 0, sizeof(ci->extra_name));
	memset (ci->extra_fit, 0, sizeof(ci->extra_fit));
	memset (ci->extra_is_bandana, 0, sizeof(ci->extra_is_bandana));
	memset (ci->extra_team_skin, 0, sizeof(ci->extra_team_skin));

	// a model whose folder name leaves no room for its files is not loaded
	for (i = 0; i < 3; i++)
	{
		if (snprintf (path, sizeof(path), "%s%s", dir, part_files[i]) < (int)sizeof(path))
			ci->model[i] = re.RegisterModel (path);
	}

	for (j = 0; j < CL_EXTRAS_GROUPS; j++)
	{
		if (!variant[j])
			return;
		if (CL_ExtrasDecodeChar (variant[j]) > 0)
			goto found;
	}
	return;
found:

	// through the file system (preferring extras_kpx.txt, falling back to extras.txt)
	if (!CL_ReadExtras (dir, &ex))
		return;

	k = 3;
	vp = variant;
	for (i = 0; i < CL_EXTRAS_GROUPS; i++, vp++)
	{
		int idx;
		const char *item;

		if (!*vp)
			return;
		idx = CL_ExtrasDecodeChar (*vp);
		if (idx >= 1 && idx <= CL_EXTRAS_MAX_ITEMS)
		{
			item = ex.items[i][idx - 1];
			if (!item[0])
				continue;
			if (snprintf (path, sizeof(path), "%s%s.mdx", dir, item) < (int)sizeof(path))
			{
				struct model_s *mod = re.RegisterModel (path);
				if (mod && k < 3 + CL_EXTRAS_GROUPS)
				{
					int eslot = k - 3;
					ci->model[k] = mod;
					CL_CopyString (ci->extra_name[eslot], item, CL_EXTRAS_NAME_LEN);
					ci->extra_is_bandana[eslot] = (Q_stricmp ((char *)item, "bandana") == 0) ? true : false;
					if (ci->extra_is_bandana[eslot])
					{
						ci->extra_team_skin[eslot][0] = re.RegisterSkin ("models/props/bandana/bandana_dragons.tga");
						ci->extra_team_skin[eslot][1] = re.RegisterSkin ("models/props/bandana/bandana_nikkis.tga");
					}
					k++;
				}
			}
		}
	}
}

// reads <dir>skinfolder.txt (basedir/main first, then cddir/main) and fills parts[0..2] with the
// body / head / legs folder names

void CL_GetSkinFolders (char *dir, char **parts)
{
	char	path[MAX_QPATH];
	char	*line, *p;
	char	*buf, *text;
	int		len, i, ci, slot;

	for (ci = 0; ci < cl_skinfolders_cache_count; ci++)
	{
		if (!Q_stricmp (cl_skinfolders_cache[ci].dir, dir))
		{
			memcpy (cl_skinfolders, cl_skinfolders_cache[ci].buf, 192);
			parts[0] = cl_skinfolders + cl_skinfolders_cache[ci].ofs[0];
			parts[1] = cl_skinfolders + cl_skinfolders_cache[ci].ofs[1];
			parts[2] = cl_skinfolders + cl_skinfolders_cache[ci].ofs[2];
			return;
		}
	}

	// as the community patch: <dir>skinfolder.txt through the file system (any game directory, .pak files, cddir), so player
	// models shipped in a .pak work; the original game opened basedir/main/<dir>skinfolder.txt, then cddir/main/..., with fopen
	Com_sprintf (path, sizeof(path), "%sskinfolder.txt", dir);
	len = FS_LoadFile (path, (void **)&buf);

	memset (cl_skinfolders, 0, 192);
	Com_sprintf (cl_skinfolders, 64, "%s", dir);
	parts[0] = cl_skinfolders;
	parts[1] = cl_skinfolders;
	parts[2] = cl_skinfolders;
	if (len <= 0 || !buf)
		goto cache_and_return;

	text = Z_Malloc (len + 1);
	memcpy (text, buf, len);
	text[len] = 0;
	FS_FreeFile (buf);
	cl_skinfolders[64] = cl_skinfolders[128] = 0;
	sscanf (text, "%62s %62s %62s", cl_skinfolders, cl_skinfolders + 64, cl_skinfolders + 128);	// 62: room for the "/" added below
	Z_Free (text);

	if (cl_skinfolders[0])
	{
		if (!strstr (cl_skinfolders, "body:") && !strstr (cl_skinfolders, "legs:") && !strstr (cl_skinfolders, "head:"))
		{
			parts[0] = cl_skinfolders;
			parts[1] = cl_skinfolders;
			parts[2] = cl_skinfolders;
		}
		else
		{
			for (i = 0; i < 3; i++)
			{
				line = cl_skinfolders + i * 64;
				p = line + 5;
				if (!*p)
					continue;
				if (strstr (line, "body:"))
					parts[0] = p;
				else if (strstr (line, "head:"))
					parts[1] = p;
				else if (strstr (line, "legs:"))
					parts[2] = p;
			}
		}
	}

	if (parts[0][0] && parts[0][strlen (parts[0]) - 1] != '/')
		strcat (parts[0], "/");
	if (parts[1][0] && parts[1][strlen (parts[1]) - 1] != '/')
		strcat (parts[1], "/");
	if (parts[2][0] && parts[2][strlen (parts[2]) - 1] != '/')
		strcat (parts[2], "/");

cache_and_return:
	if (strlen (dir) < MAX_QPATH)
	{
		if (cl_skinfolders_cache_count < CL_META_CACHE_MAX)
			slot = cl_skinfolders_cache_count++;
		else
		{
			slot = cl_skinfolders_cache_next;
			cl_skinfolders_cache_next = (cl_skinfolders_cache_next + 1) % CL_META_CACHE_MAX;
		}
		CL_CopyString (cl_skinfolders_cache[slot].dir, dir, MAX_QPATH);
		memcpy (cl_skinfolders_cache[slot].buf, cl_skinfolders, 192);
		cl_skinfolders_cache[slot].ofs[0] = (int)(parts[0] - cl_skinfolders);
		cl_skinfolders_cache[slot].ofs[1] = (int)(parts[1] - cl_skinfolders);
		cl_skinfolders_cache[slot].ofs[2] = (int)(parts[2] - cl_skinfolders);
	}
}

// the head, body and legs skins of the three-digit groups of skins ("018 016 010", 11 characters) into ci->skin[]; a string of
// another length loads no skin
void CL_LoadClientSkins (clientinfo_t *ci, char *skins, char *dir)
{
	char		*parts[3];
	char		path[64];
	char		mdx[64];
	char		head_stem[CL_EXTRAS_NAME_LEN];
	qboolean	gman_vip;
	qboolean	gman_head = false;

	CL_CopyString (head_stem, "head", sizeof(head_stem));
	ci->skin[0] = ci->skin[1] = ci->skin[2] = NULL;
	if (strlen (skins) != 11)
	{
		CL_ResolveClientExtraFits (ci, head_stem);
		return;
	}

	CL_GetSkinFolders (dir, parts);

	skins[3] = 0;
	skins[7] = 0;

	/* KPX: when cl_crash_gman_vip 1 has mounted kpx_crash_gman.pak, render G-Man
	 * head/body/backpack purely client-side even when the server sends stock
	 * male_vip/001 056 057 (no server-side gm1/cgmn required). */
	gman_vip = (FS_CrashGmanActive () && !Q_strcasecmp (dir, "players/male_vip/")) ? true : false;

	if (gman_vip && snprintf (path, sizeof(path), "%shead_gm1.tga", parts[1]) < (int)sizeof(path))
	{
		ci->skin[0] = re.RegisterSkin (path);
		if (ci->skin[0])
			gman_head = true;
	}
	if (!ci->skin[0] && snprintf (path, sizeof(path), "%shead_%s.tga", parts[1], skins) < (int)sizeof(path))
		ci->skin[0] = re.RegisterSkin (path);

	if (!gman_head && ci->skin[0] && skins[0] >= '5' && skins[0] <= '9')
	{
		if (snprintf (mdx, sizeof(mdx), "%shead%i.mdx", dir, skins[0] - '4') < (int)sizeof(mdx))
		{
			struct model_s *head_mod = re.RegisterModel (mdx);
			if (head_mod)
			{
				ci->model[0] = head_mod;
				Com_sprintf (head_stem, sizeof(head_stem), "head%i", skins[0] - '4');
			}
		}
	}

	if (snprintf (path, sizeof(path), "%slegs_%s.tga", parts[2], skins + 8) < (int)sizeof(path))
		ci->skin[1] = re.RegisterSkin (path);
	if (!ci->skin[1] && gman_vip && snprintf (path, sizeof(path), "%slegs_051.tga", parts[2]) < (int)sizeof(path))
		ci->skin[1] = re.RegisterSkin (path);

	if (gman_vip && snprintf (path, sizeof(path), "%sbody_gm1.tga", parts[0]) < (int)sizeof(path))
		ci->skin[2] = re.RegisterSkin (path);
	if (!ci->skin[2] && snprintf (path, sizeof(path), "%sbody_%s.tga", parts[0], skins + 4) < (int)sizeof(path))
		ci->skin[2] = re.RegisterSkin (path);

	skins[3] = ' ';
	skins[7] = ' ';

	CL_ResolveClientExtraFits (ci, head_stem);

#ifdef KP_OPTIONAL_RAGDOLL
	{
		int cidx = (ci >= cl.clientinfo && ci < &cl.clientinfo[MAX_CLIENTS])
			? (int)(ci - cl.clientinfo) : -1;
		const char *head_mdx = (!gman_head && ci->skin[0] && skins[0] >= '5' && skins[0] <= '9') ? mdx : NULL;
		rd_joy_set_clientinfo_models (cidx, dir, head_mdx);
	}
#endif
}


/*
================
CL_LoadClientinfo

================
*/
void CL_LoadClientinfo (clientinfo_t *ci, char *s)
{
	int i, n;
	char		*t;
	char		weapon_filename[MAX_QPATH];
	char		skin_name[MAX_QPATH];
	char		skin_names[MAX_QPATH];
	char		variant[MAX_QPATH];
	char		model_dir[MAX_QPATH];
	char		model_name[MAX_QPATH];
	qboolean	bad;

	// isolate the player's name
	t = strstr (s, "\\");
	n = t ? (int)(t - s) + 1 : (int)sizeof(ci->name);
	CL_CopyString (ci->name, s, n < (int)sizeof(ci->name) ? n : (int)sizeof(ci->name));
	if (t)
		s = t+1;

	if (!cl_noskins->value && *s != 0)
	{
		bad = false;
		// isolate the model name
		CL_CopyString (model_name, s, sizeof(model_name));
		t = strstr(model_name, "/");
		if (!t)
			t = strstr(model_name, "\\");
		if (!t)
			t = model_name;
		*t = 0;

		// isolate the skin name: the three skin numbers (11 characters), then the variant; a shorter skin is the default
		CL_CopyString (skin_name, s + strlen(model_name) + 1, sizeof(skin_name));

		if (strlen(skin_name) > 11)
		{
			skin_name[11] = 0;
			Com_sprintf (variant, sizeof(variant), "%s", skin_name + 12);
		}
		else
		{
			if (strlen(skin_name) < 11)
				Com_sprintf (skin_name, sizeof(skin_name), DEFAULT_PLAYER_SKINS);
			Com_sprintf (variant, sizeof(variant), "0");
		}

		// a model name too short, or too long for its folder name, is the default model
		if (strlen(model_name) < 4 || snprintf (model_dir, sizeof(model_dir), "players/%s/", model_name) >= (int)sizeof(model_dir))
		{
			Com_sprintf (model_name, sizeof(model_name), "male_thug");
			Com_sprintf (skin_name, sizeof(skin_name), DEFAULT_PLAYER_SKINS);
			Com_sprintf (variant, sizeof(variant), "0");
			Com_sprintf (model_dir, sizeof(model_dir), "players/male_thug/");
		}

		CL_LoadClientModelParts (ci, model_dir, variant);
		if (!ci->model[0] || !ci->model[1] || !ci->model[2])
		{
			if (strstr(model_name, "female"))
		{
			strcpy(model_name, "female_chick");
			Com_sprintf (model_dir, sizeof(model_dir), "players/female_chick/");
				Com_sprintf (variant, sizeof(variant), "0");
				CL_LoadClientModelParts (ci, model_dir, variant);
			}
			else
			{
				strcpy (model_name, "male_thug");
				Com_sprintf (model_dir, sizeof(model_dir), "players/male_thug/");
				Com_sprintf (skin_names, sizeof(skin_names), DEFAULT_PLAYER_SKINS);
				Com_sprintf (variant, sizeof(variant), "0");
				CL_LoadClientModelParts (ci, model_dir, variant);
			}
		}

		Com_sprintf (skin_names, sizeof(skin_names), "%s", skin_name);
		CL_LoadClientSkins (ci, skin_names, model_dir);

		{
			/* ci->skin[0]=head(0), ci->skin[1]=legs(8), ci->skin[2]=body(4) */
			static const int skin_ofs[3] = { 0, 8, 4 };
			for (i = 0; i < 3; i++)
			{
				if (!ci->skin[i])
				{
					int ofs = skin_ofs[i];
					skin_names[ofs] = '0';
					skin_names[ofs + 1] = '0';
					skin_names[ofs + 2] = '1';
					bad = true;
				}
			}
		}
		if (bad)
			CL_LoadClientSkins (ci, skin_names, model_dir);

		// if we don't have the skin and the model wasn't male,
		// see if the male has it (this is for CTF's skins)
 		if (!ci->skin[0] || !ci->skin[1] || !ci->skin[2])
		{
			if (strstr(model_name, "female"))
			{
				Com_sprintf (model_dir, sizeof(model_dir), "players/female_chick/");
			Com_sprintf (weapon_filename, sizeof(weapon_filename), "players/female_chick/gun.mdx");
			}
			else
			{
				Com_sprintf (model_dir, sizeof(model_dir), "players/male_thug/");
				Com_sprintf (weapon_filename, sizeof(weapon_filename), "players/male_thug/gun.mdx");
			}
			Com_sprintf (skin_names, sizeof(skin_names), "001 001 001");
			Com_sprintf (variant, sizeof(variant), "0");
			CL_LoadClientModelParts (ci, model_dir, variant);
			memset (ci->weaponmodel, 0, sizeof(ci->weaponmodel));
			ci->weaponmodel[0] = re.RegisterModel (weapon_filename);
			CL_LoadClientSkins (ci, skin_names, model_dir);
		}

		// if we still don't have a skin, it means that the male model didn't have
		// it, so default to grunt
		if (!deathmatch->value && Com_ServerState() && Com_ServerState() != 4)
			return;

		// weapon file
		for (i = 0; i < num_cl_weaponmodels; i++) {
			if (snprintf (weapon_filename, sizeof(weapon_filename), "players/%s/%s", model_name, cl_weaponmodels[i]) < (int)sizeof(weapon_filename))
				ci->weaponmodel[i] = re.RegisterModel(weapon_filename);
			if (!cl_vwep->value)
				break; // only one when vwep is off
		}
	}
	else
	{
		Com_sprintf (model_dir, sizeof(model_dir), "players/male_thug/");
				// try male
				Com_sprintf (weapon_filename, sizeof(weapon_filename), "players/male_thug/gun.mdx");
		Com_sprintf (skin_names, sizeof(skin_names), DEFAULT_PLAYER_SKINS);
		Com_sprintf (variant, sizeof(variant), "0");
		CL_LoadClientModelParts (ci, model_dir, variant);
		memset (ci->weaponmodel, 0, sizeof(ci->weaponmodel));
				ci->weaponmodel[0] = re.RegisterModel(weapon_filename);
		CL_LoadClientSkins (ci, skin_names, model_dir);
		ci->icon = re.RegisterPic (ci->iconname);
	}
}

/*
================
CL_ParseClientinfo

Load the skin, icon, and model for a client
================
*/
void CL_ParseClientinfo (int player)
{
	char			*s;
	clientinfo_t	*ci;

	s = cl.configstrings[player+CL_CS_PLAYERSKINS()];

	ci = &cl.clientinfo[player];

	if (strlen(s))
		CL_LoadClientinfo (ci, s);
}

/*
As the community patch: an image configstring is registered only when it starts with '/' (a full path); any other name is
blanked and not registered.
*/
struct image_s *CL_RegisterConfigImage (char *name)
{
	if (name[0] != '/')
	{
		name[0] = 0;
		return NULL;
	}
	return re.RegisterPic (name);
}

/*
The configstrings that name a file (the sky, the map and the models, sounds and images, the player models) are looked up in the game
folders by whatever registers them. True unless the name leaves them (FS_NameInGame; a sky and a sound, read under env/ and sound/,
may use ".." while the name stays inside: FS_NameInGameUnder). A leading '*' or '#' (an inline model, a sexed or
full-path sound) and the '/' an image starts with are not part of the name; a player's configstring is the player's name, a backslash
and the model and skins, and only that part is a name of files.
*/
static qboolean CL_ConfigNameInGame (int i)
{
	const char	*s = cl.configstrings[i];
	const char	*t;
	int			cs_models = CL_CS_MODELS ();
	int			cs_sounds = CL_CS_SOUNDS ();
	int			cs_images = CL_CS_IMAGES ();
	int			cs_playerskins = CL_CS_PLAYERSKINS ();
	int			max_models = CL_MAX_MODELS ();
	int			max_sounds = CL_MAX_SOUNDS ();
	int			max_images = CL_MAX_IMAGES ();
	int			max_clients = CL_MAX_CLIENTS ();

	if (i >= cs_playerskins && i < cs_playerskins + max_clients)
	{
		t = strchr (s, '\\');
		if (t)
			s = t + 1;
	}
	else if (i == CS_SKY)
		return FS_NameInGameUnder ("env/", s);
	else if ((i >= cs_sounds && i < cs_sounds + max_sounds) && *s != '*' && *s != '#')
		return FS_NameInGameUnder ("sound/", s);
	else if ((i >= cs_models && i < cs_models + max_models) || (i >= cs_sounds && i < cs_sounds + max_sounds)
		|| (i >= cs_images && i < cs_images + max_images))
	{
		if (*s == '*' || *s == '#' || ((*s == '/' || *s == '@') && i >= cs_images && i < cs_images + max_images))
			s++;
	}
	else
		return true;
	return FS_NameInGame (s);
}

void CL_UpdateConfigString (char *s, int i)
{
	int		n, k, len;
	int		p, q;
	char	buf[32];
	int		cs_lights = CL_CS_LIGHTS ();
	int		cs_models = CL_CS_MODELS ();
	int		cs_sounds = CL_CS_SOUNDS ();
	int		cs_images = CL_CS_IMAGES ();
	int		cs_modelskins = CL_CS_MODELSKINS ();
	int		cs_playerskins = CL_CS_PLAYERSKINS ();
	int		cs_lightflares = CL_CS_LIGHTFLARES ();
	int		cs_juniors = CL_CS_JUNIORS ();
	int		max_models = CL_MAX_MODELS ();
	int		max_sounds = CL_MAX_SOUNDS ();
	int		max_images = CL_MAX_IMAGES ();
	int		max_clients = CL_MAX_CLIENTS ();
	int		max_lightflares = CL_MAX_LIGHTFLARES ();
	int		max_juniors = CL_MAX_JUNIORS ();

	if (!CL_ConfigNameInGame (i))
	{
		Com_Printf ("WARNING: configstring %i ignored\n", i);
		cl.configstrings[i][0] = 0;
		return;
	}
	if (i >= cs_lights && i < cs_lights+MAX_LIGHTSTYLES)
	{
		CL_SetLightstyle (i - cs_lights);
	}
	else if (i == CS_CDTRACK)
	{
		if (cl.refresh_prepped)
		{
			// KPX: a worldspawn "music" file name or a track number (music/TrackNN.ogg|mp3, then the CD); a 1999 client's atoi gives 0
			if (KP_OptEnabled ("s_ext_audio"))
				S_MusicPlayString (cl.configstrings[CS_CDTRACK], true);
			else
				CDAudio_Play (atoi(cl.configstrings[CS_CDTRACK]), true);
		}
	}
	else if (i >= cs_models && i < cs_models+max_models)
	{
		if (cl.refresh_prepped)
		{
			if ((i - cs_models) == KPX_RESERVED_PLAYER_MODEL_INDEX && strcmp (cl.configstrings[i], KPX_RESERVED_PLAYER_MODEL_NAME) == 0)
				return;
			cl.model_draw[i-cs_models] = re.RegisterModel (cl.configstrings[i]);
			cl.model_missing[i-cs_models] = (cl.model_draw[i-cs_models] == NULL);
			if (cl.configstrings[i][0] == '*')
			{
				if (cl_model_clip_gen != CM_MapGeneration ())
				{
					memset (cl.model_clip, 0, (size_t)max_models * sizeof(cl.model_clip[0]));
					cl_model_clip_gen = CM_MapGeneration ();
				}
				cl.model_clip[i-cs_models] = CM_InlineModel (cl.configstrings[i]);
			}
			else
				cl.model_clip[i-cs_models] = NULL;
		}
	}
	else if (i >= cs_sounds && i < cs_sounds+max_sounds)
	{
		if (cl.refresh_prepped)
			cl.sound_precache[i-cs_sounds] = S_RegisterSound (cl.configstrings[i]);
	}
	else if (i >= cs_images && i < cs_images+max_images)
	{
		if (cl.refresh_prepped && cl.configstrings[i][0] != '@')
			cl.image_precache[i-cs_images] = CL_RegisterConfigImage (cl.configstrings[i]);
	}
	else if (i >= cs_modelskins && i < cs_modelskins+max_models)
	{
		if (cl.refresh_prepped)
		{
			n = MSG_ReadByte (&net_message);
			len = (int)strlen (cl.configstrings[i]);
			if (n < 1 || n > len || n + (int)sizeof("p1") > (int)sizeof(buf))
			{
				Com_DPrintf ("CL_UpdateConfigString: bad skin length %i for model %i\n", n, i - cs_modelskins);
				return;
			}
			strncpy (buf, cl.configstrings[i] + (len / n - 1) * n, n);
			buf[n] = 0;
			re.RegisterModelSkin (cl.model_draw[i-cs_modelskins], buf);
			strcat (buf, "p1");
			re.RegisterModelSkin (cl.model_draw[i-cs_modelskins], buf);
			buf[n] = 0;
			strcat (buf, "p2");
			re.RegisterModelSkin (cl.model_draw[i-cs_modelskins], buf);
		}
	}
	else if (i >= cs_playerskins && i < cs_playerskins+max_clients)
	{
		if (cl.refresh_prepped)
			CL_ParseClientinfo (i-cs_playerskins);
	}
	else if (i >= cs_lightflares && i < cs_lightflares+max_lightflares)
	{
		k = i - cs_lightflares;
		if (cl_lightflare_pool && k >= 0 && k < max_lightflares)
		{
			cl_num_lightflares = k;
			memset (&cl_lightflare_pool[k], 0, sizeof(cl_lightflare_pool[k]));	// a short string leaves the missing values 0
			p = q = 0;
			sscanf (s, "%i %i %f %f %f %f", &p, &q, &cl_lightflare_pool[k].pos[0], &cl_lightflare_pool[k].pos[1], &cl_lightflare_pool[k].pos[2], &cl_lightflare_pool[k].size);
			cl_lightflare_pool[k].flags = (byte)p;
			cl_lightflare_pool[k].type = (char)q;
			cl_num_lightflares++;
		}
	}
	else if (i >= cs_juniors && i < cs_juniors+max_juniors)
	{
		if (cl_num_juniors >= max_juniors)
		{
			Com_Printf ("WARNING: junior light configstring %i ignored, the table is full\n", i);
			return;
		}
		k = cl_num_juniors;
		if (cl_junior_pool && k >= 0 && k < max_juniors)
		{
			memset (&cl_junior_pool[k], 0, sizeof(cl_junior_pool[k]));	// a short string leaves the missing values 0
			p = q = 0;
			sscanf (s, "%f %f %f %f %f %f %i %i", &cl_junior_pool[k].org[0], &cl_junior_pool[k].org[1], &cl_junior_pool[k].org[2], &cl_junior_pool[k].color[0], &cl_junior_pool[k].color[1], &cl_junior_pool[k].color[2], &p, &q);
			cl_junior_pool[k].intensity = (float)p;
			cl_junior_pool[k].style = (byte)q;
			cl_num_juniors++;
		}
	}
}


/*
================
CL_SetConfigString

A configstring fits its own slot; the status bar may run on through the slots up to the air acceleration setting, as the
server stores it (PF_Configstring), and the server sends those slots too, each as the rest of the status bar from there on. A
longer string is cut.
================
*/
static void CL_SetConfigString (int i, const char *s)
{
	char	*dest = &cl.configstrings[0][0] + i * MAX_QPATH;	// the status bar runs on into the next slots
	int		max, n;

	max = MAX_QPATH;
	if (i >= CS_STATUSBAR && i < CS_AIRACCEL)
		max = (CS_AIRACCEL - i) * MAX_QPATH;

	n = (int)strlen (s);
	if (n >= max)
	{
		Com_Printf ("WARNING: configstring %i cut to %i characters\n", i, max - 1);
		n = max - 1;
	}
	memcpy (dest, s, n);
	dest[n] = 0;
}

/*
================
CL_ParseConfigString
================
*/
void CL_ParseConfigString (void)
{
	int		i;
	int		max_cs = CL_MAX_CONFIGSTRINGS ();
	char	*s;

	i = (unsigned short)MSG_ReadShort (&net_message);
	if (i < 0 || i >= max_cs)
		Com_Error (ERR_DROP, "configstring > MAX_CONFIGSTRINGS");
	s = MSG_ReadString(&net_message);
	CL_SetConfigString (i, s);

	CL_UpdateConfigString (s, i);
}

/*
svc_configstring_pointer: the server of a single player game hands the client its configstring table, which both share. The
32-bit value is the table's address in the server's process; it is not used: the table is taken from the server running in this
process, and the message is ignored on a connection that is not to it.
*/
void CL_ParseConfigStringPointer (void)
{
	int		i;
	int		max_cs;
	char	*s;

	if (cls.serverProtocol == PROTOCOL_KPX)
		Com_Error (ERR_DROP, "CL_ParseConfigStringPointer not valid under PROTOCOL_KPX");
	MSG_ReadLong (&net_message);
	if (!NET_IsLocalAddress (cls.netchan.remote_address) || !SV_CopyConfigstrings (cl.configstrings))
		return;
	i = 0;
	max_cs = CL_MAX_CONFIGSTRINGS ();
	s = cl.configstrings[0];
	do
	{
		if (strlen(s))
			CL_UpdateConfigString (s, i);
		s += MAX_QPATH;
		i++;
	}
	while (i < max_cs);
}


/*
=====================================================================

ACTION MESSAGES

=====================================================================
*/

/*
==================
CL_ParseStartSoundPacket
==================
*/
void CL_ParseStartSoundPacket(void)
{
	msg_sound_t	snd;
	float		*pos;
	int			bad_field = 0;

	if (!MSG_ReadStartSound (&net_message, CL_MAX_EDICTS (), CL_MAX_SOUNDS (), &snd, &bad_field))
	{
		static int	last_warn_ms = -10000;
		int			now_ms = Sys_Milliseconds ();

		if (now_ms - last_warn_ms >= 5000 || now_ms < last_warn_ms)
		{
			last_warn_ms = now_ms;
			if (bad_field == 1)
				KPLOG (LA_NET, LL_WARN, "net.drop_sound", "reason=bad_ent ent=%d max=%d", snd.ent, CL_MAX_EDICTS ());
			else
				KPLOG (LA_NET, LL_WARN, "net.drop_sound", "reason=bad_sound sound=%d max=%d", snd.sound_num, CL_MAX_SOUNDS ());
		}
		return;
	}

	pos = snd.has_pos ? snd.pos : NULL;

	if (!cl.sound_precache[snd.sound_num])
		return;

	CL_Hurt_RecordSound (snd.ent, pos, pos != NULL, snd.channel, cl.configstrings[CL_CS_SOUNDS() + snd.sound_num]);
	CL_Reload_ObserveSound (snd.ent, cl.configstrings[CL_CS_SOUNDS() + snd.sound_num]);
	if (snd.ent == cl.playernum + 1 && snd.channel == CHAN_VOICE && !cl.attractloop
		&& CL_JumpSfx_ConsumeServerEcho (cl.configstrings[CL_CS_SOUNDS() + snd.sound_num]))
		return;
	S_StartSound (pos, snd.ent, snd.channel, cl.sound_precache[snd.sound_num], snd.volume, snd.attenuation, snd.ofs);
}       


void SHOWNET(char *s)
{
	if (cl_shownet->value>=2)
		Com_Printf ("%3i:%s\n", net_message.readcount-1, s);
}

/*
=====================
CL_ParseServerMessage
=====================
*/
/*
fast-downloads: svc_cpacket, a kpded2 server's compressed run of messages (cl_xdl.h; from the community patch's client's handler for
svc 25). The output is parsed as messages of their own; the outer packet's end-of-message work (netgraph,
demo) is done once, for the outer packet (as the patch does: CL_ParseServerMessage). A demo keeps the packet as it
came (compressed), as the patch's demos do.
*/
static void CL_ParseMessages (void);

/* net_message back to the received packet when an error (Com_Error's longjmp) left the parse inside an svc_cpacket or svc_evred; CL_ReadPackets calls it */
void CL_ParseRestore (void)
{
	if (cl_in_evred)
	{
		net_message = cl_evred_saved;
		cl_in_evred = false;
	}
	if (cl_parse_depth)
	{
		net_message = cl_parse_saved;
		cl_parse_depth = 0;
	}
	cl_cpacket_numdlranges = 0;
}

static void CL_ParseCompressedPacket (int cpacket_start_ofs)
{
	static byte	buf[XDL_CPACKET_MAX];
	const byte	*payload = NULL;
	int			len = 0, n;

	if (cl_parse_depth || cl_in_evred)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: svc_cpacket inside nested parse");
	if (!MSG_ReadCompressedPacketFrame (&net_message, cls.serverProtocol == PROTOCOL_KPX ? true : false, &payload, &len))
		Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_cpacket length %d", len);
	n = Inf_Buffer (payload, len, buf, sizeof(buf));
	if (n < 0)
	{
		KPLOG (LA_NET, LL_WARN, "net.cpacket_inflate_fail", "err=%d reason=%s len=%d",
			n, KPLog_Q (Inf_ErrorString (n)), len);
		if (!dl_cpacket_fallback_sent && !cl.attractloop && cls.state >= ca_connected)
		{
			dl_cpacket_fallback_sent = true;
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, "\x7fp cmp 0");
			Com_Printf ("Packet decompression error (%s); requesting uncompressed packets for this session.\n",
				Inf_ErrorString (n));
		}
		return;
	}
	if (!dl_cpacket_seen)
	{
		dl_cpacket_seen = true;
		Com_Printf ("The server sends compressed packets (net_compress 0 turns them off).\n");
	}

	cl_parse_saved = net_message;
	net_message.data = buf;
	net_message.maxsize = sizeof(buf);
	net_message.cursize = n;
	net_message.readcount = 0;
	cl_parse_depth = 1;
	cl_cpacket_numdlranges = 0;
	CL_ParseMessages ();
	{
		int num_excluded = cl_cpacket_numdlranges;
		CL_ParseRestore ();

		/* E-02: If this svc_cpacket contained excluded opcodes (svc_evred, svc_cradar,
		 * svc_hitconfirm, svc_zsnap, svc_download*) while recording a .dm2 demo, exclude
		 * the compressed wrapper from the outer packet and emit only the sanitized clean
		 * P32 inner payload so recorded .dm2 files remain 100% pure Protocol-32 compatible. */
		if (num_excluded > 0 && cls.demorecording)
		{
			int pos = 0, r;
			CL_DemoExcludeRange (cpacket_start_ofs);
			for (r = 0; r < num_excluded; r++)
			{
				int r0 = cl_cpacket_dlranges[r][0];
				int r1 = cl_cpacket_dlranges[r][1];
				if (r0 > pos)
				{
					int chunk = r0 - pos;
					if (cl_demo_cpacket_len + chunk <= (int)sizeof(cl_demo_cpacket_tail))
					{
						memcpy (cl_demo_cpacket_tail + cl_demo_cpacket_len, buf + pos, (size_t)chunk);
						cl_demo_cpacket_len += chunk;
					}
				}
				if (r1 > pos)
					pos = r1;
			}
			if (n > pos)
			{
				int chunk = n - pos;
				if (cl_demo_cpacket_len + chunk <= (int)sizeof(cl_demo_cpacket_tail))
				{
					memcpy (cl_demo_cpacket_tail + cl_demo_cpacket_len, buf + pos, (size_t)chunk);
					cl_demo_cpacket_len += chunk;
				}
			}
		}
	}
}

static void CL_ParseZsnap (void)
{
	int comp_len, raw_len, dict_id, zflags;

	if (cl_in_evred)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: svc_zsnap inside svc_evred");

	comp_len = (unsigned short)MSG_ReadShort (&net_message);
	raw_len = (unsigned short)MSG_ReadShort (&net_message);
	dict_id = MSG_ReadByte (&net_message);
	zflags = MSG_ReadByte (&net_message);
	(void)raw_len;
	(void)dict_id;
	(void)zflags;

	if (comp_len < 0 || net_message.readcount + comp_len > net_message.cursize)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_zsnap length %d", comp_len);
	net_message.readcount += comp_len;

	/* Defensive fallback: Zstd is not linked on this build; clear bit 3 and re-ack cleanly */
	if (cls.kpxnet_mask & KPXNET_ZSNAP)
	{
		cls.kpxnet_mask &= ~KPXNET_ZSNAP;
		if (!cl.attractloop && cls.state >= ca_connected)
		{
			MSG_WriteByte (&cls.netchan.message, clc_stringcmd);
			MSG_WriteString (&cls.netchan.message, va ("\x7fp kpxack %x 0", cls.kpxnet_mask));
		}
	}
}

static void CL_ParseEvRed (void)
{
	int				count, k;
	unsigned short	base_id;

	if (cl_in_evred)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: nested svc_evred");

	count = MSG_ReadByte (&net_message);
	base_id = (unsigned short)MSG_ReadShort (&net_message);
	if (count < 1 || count > 8)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_evred count %d", count);

	for (k = 0; k < count; k++)
	{
		int				delta = MSG_ReadByte (&net_message);
		int				ev_len = MSG_ReadByte (&net_message);
		byte			ev_buf[32];
		unsigned short	ev_id;
		qboolean		unseen = false;

		if (delta < 0 || ev_len < 3 || ev_len > 32 || net_message.readcount + ev_len > net_message.cursize)
			Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_evred item len %d", ev_len);

		MSG_ReadData (&net_message, ev_buf, ev_len);
		ev_id = (unsigned short)(base_id + (unsigned short)delta);

		if (!cl_evred_inited)
		{
			cl_evred_inited = true;
			cl_evred_high_id = ev_id;
			cl_evred_seen_mask = 1ULL;
			unseen = true;
		}
		else
		{
			short diff = (short)(ev_id - cl_evred_high_id);
			if (diff > 0)
			{
				if (diff >= 64)
					cl_evred_seen_mask = 1ULL;
				else
					cl_evred_seen_mask = (cl_evred_seen_mask << diff) | 1ULL;
				cl_evred_high_id = ev_id;
				unseen = true;
			}
			else if (diff > -64)
			{
				unsigned long long bit = 1ULL << (-diff);
				if (!(cl_evred_seen_mask & bit))
				{
					cl_evred_seen_mask |= bit;
					unseen = true;
				}
			}
		}

		if (unseen)
		{
			byte op = ev_buf[0];
			if (op == svc_sound || op == svc_muzzleflash || op == svc_muzzleflash2
				|| op == svc_muzzleflash3 || op == svc_temp_entity || op == svc_hitconfirm)
			{
				/* Wave 2 KPX-3 + E-02: preserve deduplicated unseen standard P32 events in recorded .dm2 demos
				 * even when svc_evred arrived inside svc_cpacket (cl_parse_depth == 1). */
				if (op != svc_hitconfirm && cls.demorecording
					&& cl_demo_evred_len + ev_len <= CL_DEMO_EVRED_MAX)
				{
					memcpy (cl_demo_evred_tail + cl_demo_evred_len, ev_buf, (size_t)ev_len);
					cl_demo_evred_len += ev_len;
				}
				cl_evred_saved = net_message;
				memset (&net_message, 0, sizeof(net_message));
				net_message.data = ev_buf;
				net_message.maxsize = ev_len;
				net_message.cursize = ev_len;
				net_message.readcount = 0;
				cl_in_evred = true;
				CL_ParseMessages ();
				net_message = cl_evred_saved;
				cl_in_evred = false;
			}
		}
	}
}

static void CL_ParseCradar (void)
{
	short				yaw_q4;
	unsigned short		range_u;
	int					rflags, blip_count, i;
	cl_cradar_blip_t	blips[KPX_MAX_CRADAR_BLIPS];

	yaw_q4 = (short)MSG_ReadShort (&net_message);
	range_u = (unsigned short)MSG_ReadShort (&net_message);
	rflags = MSG_ReadLong (&net_message);
	blip_count = MSG_ReadByte (&net_message);

	if (blip_count < 0 || blip_count > 48 || net_message.readcount + blip_count * 7 > net_message.cursize)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_cradar count %d", blip_count);

	for (i = 0; i < blip_count; i++)
	{
		blips[i].type = MSG_ReadByte (&net_message);
		blips[i].dx = (float)(short)MSG_ReadShort (&net_message);
		blips[i].dy = (float)(short)MSG_ReadShort (&net_message);
		blips[i].dz = (float)(short)MSG_ReadShort (&net_message);
	}

	CL_KPX_SetBinaryCradar ((float)yaw_q4 / 16.0f, (float)range_u, rflags, blip_count, blips);
}

static void CL_ParseHitConfirm (void)
{
	int	hflags = MSG_ReadByte (&net_message);
	int	dmg = (unsigned short)MSG_ReadShort (&net_message);
	int	weapon_id = MSG_ReadByte (&net_message);
	int	seq8 = MSG_ReadByte (&net_message);

	if (hflags < 0 || weapon_id < 0 || seq8 < 0)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: truncated svc_hitconfirm");

	CL_KPX_OnHitConfirm ((byte)hflags, dmg, (byte)weapon_id, (byte)seq8);
}

static void CL_ParseMovers (void)
{
	int					serverframe, count, i;
	cl_sv_mover_entry_t	entries[KPX_MAX_SVC_MOVERS];

	if (net_message.readcount + 5 > net_message.cursize)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: truncated svc_movers header");

	serverframe = MSG_ReadLong (&net_message);
	count = MSG_ReadByte (&net_message);
	if (count < 0 || count > KPX_MAX_SVC_MOVERS)
		Com_Error (ERR_DROP, "CL_ParseServerMessage: bad svc_movers count %d", count);

	for (i = 0; i < count; i++)
	{
		int				entnum, mflags, need = 0, k;
		cl_sv_mover_entry_t *e = &entries[i];

		if (net_message.readcount + 3 > net_message.cursize)
			Com_Error (ERR_DROP, "CL_ParseServerMessage: truncated svc_movers entry");

		entnum = (unsigned short)MSG_ReadShort (&net_message);
		mflags = MSG_ReadByte (&net_message);
		if (mflags < 0)
			Com_Error (ERR_DROP, "CL_ParseServerMessage: truncated svc_movers flags");

		if (mflags & KPX_MOVER_LINEAR)
			need += 6;
		if (mflags & KPX_MOVER_ANGULAR)
			need += 6;
		if (mflags & KPX_MOVER_HAS_REMAIN)
			need += 2;
		if (net_message.readcount + need > net_message.cursize)
			Com_Error (ERR_DROP, "CL_ParseServerMessage: truncated svc_movers payload");

		memset (e, 0, sizeof(*e));
		e->entnum = entnum;
		e->mflags = (byte)mflags;
		if (mflags & KPX_MOVER_LINEAR)
		{
			for (k = 0; k < 3; k++)
				e->vel[k] = (float)(short)MSG_ReadShort (&net_message) * 0.25f;
		}
		if (mflags & KPX_MOVER_ANGULAR)
		{
			for (k = 0; k < 3; k++)
				e->avel[k] = (float)(short)MSG_ReadShort (&net_message) * 0.0625f;
		}
		if (mflags & KPX_MOVER_HAS_REMAIN)
			e->remain_ms = (unsigned short)MSG_ReadShort (&net_message);
	}

	if (!cl.attractloop && CL_KPXClientOptsAllowed () && (cls.kpxnet_mask & KPXNET_MOVERS))
		CL_PredMovers_SetServerBatch (serverframe, count, entries);
}

void CL_ParseServerMessage (void)
{
	MSG_SetReadProtocol (cls.serverProtocol);
//
// if recording demos, copy the message out
//
	if (cl_shownet->value == 1)
		Com_Printf ("%i ",net_message.cursize);
	else if (cl_shownet->value >= 2)
		Com_Printf ("------------------\n");


	cl_numdlranges = 0;
	cl_demo_evred_len = 0;
	cl_demo_cpacket_len = 0;
	cl_cpacket_numdlranges = 0;

	CL_ParseMessages ();

	CL_Hurt_FlushPacket ();
#ifdef KP_OPTIONAL_RAGDOLL
	rd_joy_flush_impacts ();
#endif

	CL_AddNetgraph ();

	//
	// we don't know if it is ok to save a demo message until
	// after we have parsed the frame
	//
	if (cls.demorecording && !cls.demowaiting)
		CL_WriteDemoMessage ();

}

static void CL_ParseMessages (void)
{
	int			cmd;
	char		*s;
	int			i;
	qboolean	chat;

//
// parse the message
//
	while (1)
	{
		if (net_message.readcount > net_message.cursize)
		{
			Com_Error (ERR_DROP,"CL_ParseServerMessage: Bad server message");
			break;
		}

		cmd = MSG_ReadByte (&net_message);

		if (cmd == -1)
		{
			SHOWNET("END OF MESSAGE");
			break;
		}

		if (cl_shownet->value>=2)
		{
			if (!svc_strings[cmd])
				Com_Printf ("%3i:BAD CMD %i\n", net_message.readcount-1,cmd);
			else
				SHOWNET(svc_strings[cmd]);
		}
	
	// other commands
		switch (cmd)
		{
		case svc_nop:
//			Com_Printf ("svc_nop\n");
			break;
			
		case svc_disconnect:
			Com_Error (ERR_DISCONNECT,"Server disconnected\n");
			break;

		case svc_reconnect:
			Com_DPrintf ("Server disconnected, reconnecting\n");	// a map change; map.load tells how it went
			cl_log_reconnect = 1;
			SCR_StopCinematic ();
			if (cls.demorecording)
				CL_Stop_f ();		// E-13: close demo cleanly on reconnect so next map never appends corruptly
			CL_HttpDL_Cancel ();
			if (cls.download) {
				//ZOID, close download
				fclose (cls.download);
				cls.download = NULL;
			}
			if (cl_autoreconnect && cl_autoreconnect->value && CL_KPXClientOptsAllowed () && !Com_ServerState () && !cl.attractloop && cls.servername[0])
			{
				CL_AutoReconnect_Start (cls.servername, true);
			}
			else
			{
				cls.state = ca_connecting;
				cls.connect_time = -99999;	// CL_CheckForResend() will fire immediately
			}
			break;

		case svc_print:
			{
				int		level;
				int		pflags;

				i = MSG_ReadByte (&net_message);
				level = i & PRINT_LEVEL_MASK;
				chat = (level == PRINT_CHAT);
				if (chat)
					S_StartLocalSound ("misc/talk.wav");
				s = MSG_ReadString (&net_message);
				if (!cl.refresh_prepped && (strstr (s, ".pak") || strstr (s, "consistency") || strstr (s, "differs")))
					cl_redl_saw_pak_kick = true;
				// what the server says to the player is the game area (always on the console); chat and the colour
				// of the lines are record flags (the console sets the top bit of chat characters, as con.ormask did)
				if (!CL_Vote_ObservePrint (level, s))
				{
					pflags = Con_ServerPrintFlags (chat, i >> PRINT_COLOR_SHIFT, s);
					if (level == PRINT_MEDIUM)
						pflags |= LF_OBIT;
					Com_PrintText (LA_GAME, LL_INFO, pflags, s);
				}
			}
			break;
			
		case svc_centerprint:
			SCR_CenterPrint (MSG_ReadString (&net_message));
			break;
			
		case svc_stufftext:
			s = MSG_ReadString (&net_message);
			Com_DPrintf ("stufftext: %s\n", s);
			// each batch of configstrings or baselines is one round trip to the server (map.load handshake_trips)
			if (!strncmp (s, "cmd configstrings ", 18) || !strncmp (s, "cmd baselines ", 14) || !strcmp (s, "cmd spawnack\n"))
				cl_soundload.trips++;
			if (!strncmp (s, "precache", 8))
				SV_DemoMark (cls.netchan.incoming_sequence);		// a demo's frames begin after this packet (going back reads them again)
			if (CL_ParsePatchCmd (s))		// fast-downloads: kpded2's "\x7Fp ..." commands are not console commands
				break;
			if (SV_DemoRewinding ())		// going back reads the frames again: nothing runs twice
				break;
			if ((cl.attractloop || SV_DemoPlaying ()) && !CL_DemoStuffAllowed (s))
			{
				Com_DPrintf ("demo: stuffed command not run: %s\n", s);
				break;
			}
			if (KP_OptEnabled ("cl_zoom_sens"))
				s = CL_FilterStuffedSensitivity (s);	// the user's sensitivity is FOV-scaled locally (in_win.c)
			if (s[0])
			{
				CL_MarkStuffedQueued ();
				Cbuf_AddStuffText (s);
			}
			break;
			
		case svc_serverdata:
			CL_ExecuteCbuf ();		// make sure any stuffed commands are done
			CL_ParseServerData ();
			break;
			
		case svc_configstring:
			CL_ParseConfigString ();
			break;
			
		case svc_configstring_pointer:
			CL_ParseConfigStringPointer ();
			break;
			
		case svc_sound:
			CL_ParseStartSoundPacket();
			break;
			
		case svc_spawnbaseline:
			CL_ParseBaseline ();
			break;

		case svc_temp_entity:
			CL_ParseTEnt ();
			break;

		case svc_muzzleflash:
			CL_ParseMuzzleFlash ();
			break;

		case svc_muzzleflash2:
			CL_ParseMuzzleFlash2 ();
			break;

		case svc_muzzleflash3:
			CL_ParseMuzzleFlash3 ();
			break;

		case svc_download:
		case svc_pushdownload:
		case svc_xdownload:
			i = net_message.readcount - 1;		// N2: the message's bytes, from its command byte, stay out of a recorded demo
			if (cmd == svc_download)
				CL_ParseDownload ();
			else if (cmd == svc_pushdownload)
				CL_ParsePushDownload ();
			else
				CL_ParseXDownload ();
			CL_DemoExcludeRange (i);
			break;

		case svc_zsnap:
			i = net_message.readcount - 1;
			CL_ParseZsnap ();
			CL_DemoExcludeRange (i);
			break;

		case svc_evred:
			i = net_message.readcount - 1;
			CL_ParseEvRed ();
			CL_DemoExcludeRange (i);
			break;

		case svc_cradar:
			i = net_message.readcount - 1;
			CL_ParseCradar ();
			CL_DemoExcludeRange (i);
			break;

		case svc_hitconfirm:
			i = net_message.readcount - 1;
			CL_ParseHitConfirm ();
			CL_DemoExcludeRange (i);
			break;

		case svc_movers:
			i = net_message.readcount - 1;
			CL_ParseMovers ();
			CL_DemoExcludeRange (i);
			break;

		case svc_frame:
			CL_ParseFrame ();
			break;

		case svc_inventory:
			CL_ParseInventory ();
			break;

		case svc_layout:
			s = MSG_ReadString (&net_message);
			strncpy (cl.layout, s, sizeof(cl.layout)-1);
			break;

		case svc_cpacket:
			i = net_message.readcount - 1;
			CL_ParseCompressedPacket (i);
			break;

		case svc_hud:
			scr_hud->value += 1;
			if (scr_hud->value > 2)
				scr_hud->value = 0;
			break;

		case svc_playerinfo:
		case svc_packetentities:
		case svc_deltapacketentities:
			Com_Error (ERR_DROP, "Out of place frame data");
			break;

		default:
			Com_Error (ERR_DROP,"CL_ParseServerMessage: Illegible server message\n");
			break;
		}
	}
}


