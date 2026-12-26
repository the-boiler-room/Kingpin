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

#define KPLOG_AREA	LA_SERVER		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "server.h"
#include "../qcommon/cl_votecore.h"
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#undef CopyFile
#endif

/*
===============================================================================

OPERATOR CONSOLE ONLY COMMANDS

These commands can only be entered from stdin or by a remote operator datagram
===============================================================================
*/

/*
====================
SV_SetMaster_f

Specify a list of master servers
====================
*/
void SV_SetMaster_f (void)
{
	int		i, slot;

	// only dedicated servers send heartbeats
	if (!dedicated->value)
	{
		Com_Printf ("Only dedicated servers use masters.\n");
		return;
	}

	// make sure the server is listed public
	Cvar_Set ("public", "1");

	for (i=1 ; i<MAX_MASTERS ; i++)
		memset (&master_adr[i], 0, sizeof(master_adr[i]));

	slot = 1;		// slot 0 will always contain the id master
	for (i=1 ; i<Cmd_Argc() ; i++)
	{
		if (slot == MAX_MASTERS)
			break;

		if (!NET_StringToAdr (Cmd_Argv(i), &master_adr[i]))
		{
			Com_Printf ("Bad address: %s\n", Cmd_Argv(i));
			continue;
		}
		if (master_adr[slot].port == 0)
			master_adr[slot].port = BigShort (PORT_MASTER);

		Com_Printf ("Master server at %s\n", NET_AdrToString (master_adr[slot]));

		Com_Printf ("Sending a ping.\n");

		Netchan_OutOfBandPrint (NS_SERVER, master_adr[slot], "ping");

		slot++;
	}

	svs.last_heartbeat = -9999999;
}



/*
==================
SV_SetPlayer

Sets sv_client and sv_player to the player with idnum Cmd_Argv(1)
==================
*/
qboolean SV_SetPlayer (void)
{
	client_t	*cl;
	int			i;
	int			idnum;
	char		*s;

	if (Cmd_Argc() < 2)
		return false;

	s = Cmd_Argv(1);

	// numeric values are just slot numbers
	if (s[0] >= '0' && s[0] <= '9')
	{
		idnum = atoi(Cmd_Argv(1));
		if (idnum < 0 || idnum >= maxclients->value)
		{
			Com_Printf ("Bad client slot: %i\n", idnum);
			return false;
		}

		sv_client = &svs.clients[idnum];
		sv_player = sv_client->edict;
		if (!sv_client->state)
		{
			Com_Printf ("Clinet %i is not active\n", idnum);
			return false;
		}
		return true;
	}

	// check for a name match
	for (i=0,cl=svs.clients ; i<maxclients->value; i++,cl++)
	{
		if (!cl->state)
			continue;
		if (!strcmp(cl->name, s))
		{
			sv_client = cl;
			sv_player = sv_client->edict;
			return true;
		}
	}

	Com_Printf ("Userid %s is not on the server\n", s);
	return false;
}


/*
===============================================================================

SAVEGAME FILES

===============================================================================
*/

/*
=====================
SV_SaveDirExists / SV_ResolveSaveSourceDir

KPX writes all savegames under <FS_Gamedir()>/kpx_save/<slot> so regular Kingpin's
save/ folder is never overwritten or corrupted. Loading checks kpx_save/<slot> first
and falls back read-only to <FS_ReadGamedir()>/save/<slot> (and <FS_Gamedir()>/save/<slot>).
=====================
*/
static qboolean SV_SaveDirExists (const char *dir)
{
	char	probe[MAX_OSPATH];
	FILE	*f;

	Com_sprintf (probe, sizeof(probe), "%s/server.ssv", dir);
	f = fopen (probe, "rb");
	if (!f)
		return false;
	fclose (f);
	return true;
}

static qboolean SV_ResolveSaveSourceDir (const char *slot, char *out_dir, int out_size)
{
	const char	*wdir = FS_Gamedir ();
	const char	*rdir = FS_ReadGamedir ();

	Com_sprintf (out_dir, out_size, "%s/kpx_save/%s", wdir, slot);
	if (SV_SaveDirExists (out_dir))
		return true;

	if (rdir && rdir[0])
	{
		Com_sprintf (out_dir, out_size, "%s/save/%s", rdir, slot);
		if (SV_SaveDirExists (out_dir))
			return true;
	}

	if (wdir && wdir[0] && (!rdir || Q_stricmp ((char *)wdir, (char *)rdir) != 0))
	{
		Com_sprintf (out_dir, out_size, "%s/save/%s", wdir, slot);
		if (SV_SaveDirExists (out_dir))
			return true;
	}

	Com_sprintf (out_dir, out_size, "%s/kpx_save/%s", wdir, slot);
	return false;
}

/*
=====================
SV_WipeSavegame

Delete kpx_save/<XXX>/ (never touches stock save/)
=====================
*/
void SV_WipeSavegame (char *savename)
{
	char	name[MAX_OSPATH];
	char	*s;

	Com_DPrintf("SV_WipeSaveGame(%s)\n", savename);

	Com_sprintf (name, sizeof(name), "%s/kpx_save/%s/server.ssv", FS_Gamedir (), savename);
	FS_remove (name);
	Com_sprintf (name, sizeof(name), "%s/kpx_save/%s/game.ssv", FS_Gamedir (), savename);
	FS_remove (name);

	Com_sprintf (name, sizeof(name), "%s/kpx_save/%s/*.sav", FS_Gamedir (), savename);
	FS_CasePath (name);
	s = Sys_FindFirst( name, 0, 0 );
	while (s)
	{
		FS_remove (s);
		s = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
	Com_sprintf (name, sizeof(name), "%s/kpx_save/%s/*.sv2", FS_Gamedir (), savename);
	FS_CasePath (name);
	s = Sys_FindFirst(name, 0, 0 );
	while (s)
	{
		FS_remove (s);
		s = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
}


/*
================
CopyFile
================
*/
void CopyFile (char *src, char *dst)
{
	FILE	*f1, *f2;
	int		l;
	byte	buffer[65536];

	Com_DPrintf ("CopyFile (%s, %s)\n", src, dst);

	f1 = FS_fopen (src, "rb");
	if (!f1)
		return;
	f2 = FS_fopen (dst, "wb");
	if (!f2)
	{
		fclose (f1);
		return;
	}

	while (1)
	{
		l = fread (buffer, 1, sizeof(buffer), f1);
		if (!l)
			break;
		fwrite (buffer, 1, l, f2);
	}

	fclose (f1);
	fclose (f2);
}


/*
================
SV_CopySaveGame
================
*/
void SV_CopySaveGame (char *src, char *dst)
{
	char	src_dir[MAX_OSPATH];
	char	name[MAX_OSPATH], name2[MAX_OSPATH];
	int		l;
	char	*found;

	Com_DPrintf("SV_CopySaveGame(%s, %s)\n", src, dst);

	SV_WipeSavegame (dst);

	if (!Q_stricmp (src, "current"))
		Com_sprintf (src_dir, sizeof(src_dir), "%s/kpx_save/current", FS_Gamedir());
	else
		SV_ResolveSaveSourceDir (src, src_dir, sizeof(src_dir));

	// copy the savegame over into kpx_save/<dst> (never writes to stock save/)
	Com_sprintf (name, sizeof(name), "%s/server.ssv", src_dir);
	Com_sprintf (name2, sizeof(name2), "%s/kpx_save/%s/server.ssv", FS_Gamedir(), dst);
	FS_CreatePath (name2);
	CopyFile (name, name2);

	Com_sprintf (name, sizeof(name), "%s/game.ssv", src_dir);
	Com_sprintf (name2, sizeof(name2), "%s/kpx_save/%s/game.ssv", FS_Gamedir(), dst);
	CopyFile (name, name2);

	Com_sprintf (name, sizeof(name), "%s/*.sav", src_dir);
	FS_CasePath (name);
	found = Sys_FindFirst(name, 0, 0 );
	while (found)
	{
		const char *base = strrchr (found, '/');
		base = base ? (base + 1) : found;

		Com_sprintf (name, sizeof(name), "%s/%s", src_dir, base);
		Com_sprintf (name2, sizeof(name2), "%s/kpx_save/%s/%s", FS_Gamedir(), dst, base);
		CopyFile (name, name2);

		// change sav to sv2
		l = (int)strlen(name);
		if (l >= 3)
			strcpy (name+l-3, "sv2");
		l = (int)strlen(name2);
		if (l >= 3)
			strcpy (name2+l-3, "sv2");
		CopyFile (name, name2);

		found = Sys_FindNext( 0, 0 );
	}
	Sys_FindClose ();
}


static void SV_CopyConfigSection (char (*dst)[MAX_QPATH], int dst_base, int dst_max,
	const char (*src)[MAX_QPATH], int src_base, int src_max, int count)
{
	int i;
	for (i = 0; i < count; i++)
	{
		if (dst_base + i >= dst_max || src_base + i >= src_max)
			break;
		memcpy (dst[dst_base + i], src[src_base + i], MAX_QPATH);
	}
}

static void SV_RemapConfigstringsKPXToStock (char (*dst)[MAX_QPATH], const char (*src)[MAX_QPATH], const kpx_caps_t *caps)
{
	int max_src = (int)caps->max_configstrings;
	memset (dst, 0, (size_t)MAX_CONFIGSTRINGS * MAX_QPATH);
	SV_CopyConfigSection (dst, 0, MAX_CONFIGSTRINGS, src, 0, max_src, CS_MODELS);
	SV_CopyConfigSection (dst, CS_MODELS, MAX_CONFIGSTRINGS, src, caps->cs_models, max_src, MAX_MODELS);
	SV_CopyConfigSection (dst, CS_SOUNDS, MAX_CONFIGSTRINGS, src, caps->cs_sounds, max_src, MAX_SOUNDS);
	SV_CopyConfigSection (dst, CS_IMAGES, MAX_CONFIGSTRINGS, src, caps->cs_images, max_src, MAX_IMAGES);
	SV_CopyConfigSection (dst, CS_MODELSKINS, MAX_CONFIGSTRINGS, src, caps->cs_modelskins, max_src, MAX_MODELS);
	SV_CopyConfigSection (dst, CS_LIGHTS, MAX_CONFIGSTRINGS, src, caps->cs_lights, max_src, MAX_LIGHTSTYLES);
	SV_CopyConfigSection (dst, CS_ITEMS, MAX_CONFIGSTRINGS, src, caps->cs_items, max_src, MAX_ITEMS);
	SV_CopyConfigSection (dst, CS_PLAYERSKINS, MAX_CONFIGSTRINGS, src, caps->cs_playerskins, max_src, MAX_CLIENTS);
	SV_CopyConfigSection (dst, CS_LIGHTFLARES, MAX_CONFIGSTRINGS, src, caps->cs_lightflares, max_src, MAX_LIGHTFLARES);
	SV_CopyConfigSection (dst, CS_JUNIORS, MAX_CONFIGSTRINGS, src, caps->cs_juniors, max_src, MAX_JUNIOR_STRINGS);
	SV_CopyConfigSection (dst, CS_GENERAL, MAX_CONFIGSTRINGS, src, caps->cs_general, max_src, MAX_GENERAL);
}

static void SV_RemapConfigstringsStockToKPX (char (*dst)[MAX_QPATH], const char (*src)[MAX_QPATH], const kpx_caps_t *caps)
{
	int max_dst = (int)caps->max_configstrings;
	memset (dst, 0, (size_t)max_dst * MAX_QPATH);
	SV_CopyConfigSection (dst, 0, max_dst, src, 0, MAX_CONFIGSTRINGS, CS_MODELS);
	SV_CopyConfigSection (dst, caps->cs_models, max_dst, src, CS_MODELS, MAX_CONFIGSTRINGS, MAX_MODELS);
	SV_CopyConfigSection (dst, caps->cs_sounds, max_dst, src, CS_SOUNDS, MAX_CONFIGSTRINGS, MAX_SOUNDS);
	SV_CopyConfigSection (dst, caps->cs_images, max_dst, src, CS_IMAGES, MAX_CONFIGSTRINGS, MAX_IMAGES);
	SV_CopyConfigSection (dst, caps->cs_modelskins, max_dst, src, CS_MODELSKINS, MAX_CONFIGSTRINGS, MAX_MODELS);
	SV_CopyConfigSection (dst, caps->cs_lights, max_dst, src, CS_LIGHTS, MAX_CONFIGSTRINGS, MAX_LIGHTSTYLES);
	SV_CopyConfigSection (dst, caps->cs_items, max_dst, src, CS_ITEMS, MAX_CONFIGSTRINGS, MAX_ITEMS);
	SV_CopyConfigSection (dst, caps->cs_playerskins, max_dst, src, CS_PLAYERSKINS, MAX_CONFIGSTRINGS, MAX_CLIENTS);
	SV_CopyConfigSection (dst, caps->cs_lightflares, max_dst, src, CS_LIGHTFLARES, MAX_CONFIGSTRINGS, MAX_LIGHTFLARES);
	SV_CopyConfigSection (dst, caps->cs_juniors, max_dst, src, CS_JUNIORS, MAX_CONFIGSTRINGS, MAX_JUNIOR_STRINGS);
	SV_CopyConfigSection (dst, caps->cs_general, max_dst, src, CS_GENERAL, MAX_CONFIGSTRINGS, MAX_GENERAL);
}

/*
==============
SV_WriteLevelFile

==============
*/
void SV_WriteLevelFile (void)
{
	char	name[MAX_OSPATH];
	FILE	*f;

	Com_DPrintf("SV_WriteLevelFile()\n");

	Com_sprintf (name, sizeof(name), "%s/kpx_save/current/%s.sv2", FS_Gamedir(), sv.name);
	FS_CreatePath (name);
	f = FS_fopen(name, "wb");
	if (!f)
	{
		Com_Printf ("Failed to open %s\n", name);
		return;
	}
	if (sv.kpx_active)
	{
		char (*stock_cs)[MAX_QPATH] = (char (*)[MAX_QPATH])calloc (MAX_CONFIGSTRINGS, MAX_QPATH);
		unsigned int kpx_hdr[3];
		if (!stock_cs)
		{
			fclose (f);
			Com_Error (ERR_FATAL, "SV_WriteLevelFile: out of memory");
		}
		SV_RemapConfigstringsKPXToStock (stock_cs, (const char (*)[MAX_QPATH])sv.configstrings, &sv.kpx_caps);
		fwrite (stock_cs, MAX_QPATH, MAX_CONFIGSTRINGS, f);
		free (stock_cs);
		CM_WritePortalState (f);

		/* Append extended configstrings as a trailing footer so stock readers stop cleanly at portalopen */
		kpx_hdr[0] = 0x5358504Bu; /* "KPXS" */
		kpx_hdr[1] = 2u;
		kpx_hdr[2] = (unsigned int)sv.kpx_caps.max_configstrings;
		fwrite (kpx_hdr, sizeof(kpx_hdr), 1, f);
		fwrite (sv.configstrings, MAX_QPATH, (size_t)sv.kpx_caps.max_configstrings, f);
	}
	else
	{
		fwrite (sv.configstrings, MAX_QPATH, MAX_CONFIGSTRINGS, f);
		CM_WritePortalState (f);
	}
	fclose (f);

	Com_sprintf (name, sizeof(name), "%s/kpx_save/current/%s.sav", FS_Gamedir(), sv.name);
	ge->WriteLevel (name);
}

/*
==============
SV_ReadLevelFile

==============
*/
void SV_ReadLevelFile (void)
{
	char	name[MAX_OSPATH];
	FILE	*f;
	unsigned char magic[4];

	Com_DPrintf("SV_ReadLevelFile()\n");

	Com_sprintf (name, sizeof(name), "%s/kpx_save/current/%s.sv2", FS_Gamedir(), sv.name);
	f = FS_fopen(name, "rb");
	if (!f)
	{
		Com_Printf ("Failed to open %s\n", name);
		return;
	}
	if (fread (magic, 4, 1, f) == 1 && magic[0] == 'K' && magic[1] == 'P' && magic[2] == 'X' && magic[3] == 'S')
	{
		/* Legacy v1 leading-header KPXS save */
		unsigned int hdr[2];
		if (fread (hdr, sizeof(hdr), 1, f) != 1 || hdr[0] != 1u)
		{
			fclose (f);
			Com_Error (ERR_DROP, "SV_ReadLevelFile: invalid KPXS v1 header");
		}
		if (sv.kpx_active)
		{
			if (hdr[1] > (unsigned int)sv.kpx_caps.max_configstrings)
			{
				fclose (f);
				Com_Error (ERR_DROP, "Savegame requires larger KPX limits (KPXS v%u, %u configstrings)", hdr[0], hdr[1]);
			}
			FS_Read (sv.configstrings, (int)(hdr[1] * MAX_QPATH), f);
		}
		else
		{
			kpx_caps_t ext_caps;
			char (*tmp_cs)[MAX_QPATH];
			KPX_CapsInitExtended (&ext_caps);
			if (hdr[1] > (unsigned int)ext_caps.max_configstrings)
			{
				fclose (f);
				Com_Error (ERR_DROP, "Savegame requires Full KPX (KPXS v%u, %u configstrings)", hdr[0], hdr[1]);
			}
			tmp_cs = (char (*)[MAX_QPATH])calloc (ext_caps.max_configstrings, MAX_QPATH);
			if (!tmp_cs)
			{
				fclose (f);
				Com_Error (ERR_FATAL, "SV_ReadLevelFile: out of memory");
			}
			FS_Read (tmp_cs, (int)(hdr[1] * MAX_QPATH), f);
			SV_RemapConfigstringsKPXToStock (sv.configstrings, (const char (*)[MAX_QPATH])tmp_cs, &ext_caps);
			free (tmp_cs);
		}
		CM_ReadPortalState (f);
	}
	else
	{
		unsigned int footer[3];
		fseek (f, 0, SEEK_SET);
		if (sv.kpx_active)
		{
			char (*stock_cs)[MAX_QPATH] = (char (*)[MAX_QPATH])calloc (MAX_CONFIGSTRINGS, MAX_QPATH);
			if (!stock_cs)
			{
				fclose (f);
				Com_Error (ERR_FATAL, "SV_ReadLevelFile: out of memory");
			}
			FS_Read (stock_cs, MAX_CONFIGSTRINGS * MAX_QPATH, f);
			CM_ReadPortalState (f);
			if (fread (footer, sizeof(footer), 1, f) == 1 && footer[0] == 0x5358504Bu && footer[1] == 2u)
			{
				if (footer[2] > (unsigned int)sv.kpx_caps.max_configstrings)
				{
					free (stock_cs);
					fclose (f);
					Com_Error (ERR_DROP, "Savegame requires larger KPX limits (KPXS v%u, %u configstrings)", footer[1], footer[2]);
				}
				FS_Read (sv.configstrings, (int)(footer[2] * MAX_QPATH), f);
			}
			else
			{
				SV_RemapConfigstringsStockToKPX (sv.configstrings, (const char (*)[MAX_QPATH])stock_cs, &sv.kpx_caps);
			}
			free (stock_cs);
		}
		else
		{
			FS_Read (sv.configstrings, MAX_CONFIGSTRINGS * MAX_QPATH, f);
			CM_ReadPortalState (f);
		}
	}
	fclose (f);

	Com_sprintf (name, sizeof(name), "%s/kpx_save/current/%s.sav", FS_Gamedir(), sv.name);
	ge->ReadLevel (name);
}

/*
==============
SV_WriteServerFile

CC-02: Pin on-disk server.ssv binary record widths to 1999 retail 128 bytes
(independent of host MAX_OSPATH) so retail savegames remain 100% ABI-compatible.
==============
*/
#define KP_SSV_MAPCMD_LEN	128
#define KP_SSV_CVAR_LEN		128

void SV_WriteServerFile (qboolean autosave)
{
	FILE	*f;
	cvar_t	*var;
	char	filepath[MAX_OSPATH];
	char	cvar_name[KP_SSV_CVAR_LEN], string[KP_SSV_CVAR_LEN];
	char	mapcmd_disk[KP_SSV_MAPCMD_LEN];
	char	comment[32];
	time_t	aclock;
	struct tm	*newtime;

	Com_DPrintf("SV_WriteServerFile(%s)\n", autosave ? "true" : "false");

	Com_sprintf (filepath, sizeof(filepath), "%s/kpx_save/current/server.ssv", FS_Gamedir());
	FS_CreatePath (filepath);
	f = FS_fopen (filepath, "wb");
	if (!f)
	{
		Com_Printf ("Couldn't write %s\n", filepath);
		return;
	}
	// write the comment field
	memset (comment, 0, sizeof(comment));

	if (!autosave)
	{
		time (&aclock);
		newtime = localtime (&aclock);
		Com_sprintf (comment,sizeof(comment), "%2i:%i%i %2i/%2i  ", newtime->tm_hour
			, newtime->tm_min/10, newtime->tm_min%10,
			newtime->tm_mon+1, newtime->tm_mday);
		// then as much of the level's name as fits
		{
			int		used = strlen (comment);
			int		len = strlen (sv.configstrings[CS_NAME]);

			if (len > (int)sizeof(comment) - 1 - used)
				len = (int)sizeof(comment) - 1 - used;
			memcpy (comment + used, sv.configstrings[CS_NAME], len);
			comment[used + len] = 0;
		}
	}
	else
	{	// autosaved (CG2-03: cap CS_NAME to 22 chars so "ENTERING " + name + NUL fits in fixed 32-byte retail header)
		Com_sprintf (comment, sizeof(comment), "ENTERING %.22s", sv.configstrings[CS_NAME]);
	}

	fwrite (comment, 1, sizeof(comment), f);

	// write the mapcmd (fixed 128-byte retail ABI record)
	memset (mapcmd_disk, 0, sizeof(mapcmd_disk));
	strncpy (mapcmd_disk, svs.mapcmd, sizeof(mapcmd_disk) - 1);
	fwrite (mapcmd_disk, 1, sizeof(mapcmd_disk), f);

	// write all CVAR_LATCH cvars
	// these will be things like coop, skill, deathmatch, etc
	for (var = cvar_vars ; var ; var=var->next)
	{
		if (!(var->flags & CVAR_LATCH))
			continue;
		if (strlen(var->name) >= sizeof(cvar_name)-1
			|| strlen(var->string) >= sizeof(string)-1)
		{
			Com_Printf ("Cvar too long: %s = %s\n", var->name, var->string);
			continue;
		}
		memset (cvar_name, 0, sizeof(cvar_name));
		memset (string, 0, sizeof(string));
		strcpy (cvar_name, var->name);
		if (!sv.kpx_active && !Q_stricmp (var->name, "maxentities") && atoi (var->string) > MAX_EDICTS)
			Com_sprintf (string, sizeof(string), "%i", MAX_EDICTS);
		else
			strcpy (string, var->string);
		fwrite (cvar_name, 1, sizeof(cvar_name), f);
		fwrite (string, 1, sizeof(string), f);
	}

	fclose (f);

	// write game state
	Com_sprintf (filepath, sizeof(filepath), "%s/kpx_save/current/game.ssv", FS_Gamedir());
	ge->WriteGame (filepath, autosave);
}

/*
==============
SV_ReadServerFile

==============
*/
void SV_ReadServerFile (void)
{
	FILE	*f;
	char	filepath[MAX_OSPATH];
	char	cvar_name[KP_SSV_CVAR_LEN], string[KP_SSV_CVAR_LEN];
	char	comment[32];
	char	mapcmd[KP_SSV_MAPCMD_LEN];

	Com_DPrintf("SV_ReadServerFile()\n");

	Com_sprintf (filepath, sizeof(filepath), "%s/kpx_save/current/server.ssv", FS_Gamedir());
	f = FS_fopen (filepath, "rb");
	if (!f)
	{
		Com_Printf ("Couldn't read %s\n", filepath);
		return;
	}
	// read the comment field
	FS_Read (comment, sizeof(comment), f);
	comment[sizeof(comment) - 1] = 0;

	// read the mapcmd (fixed 128-byte retail ABI record, NUL-guarded)
	FS_Read (mapcmd, sizeof(mapcmd), f);
	mapcmd[sizeof(mapcmd) - 1] = 0;

	// read all CVAR_LATCH cvars
	// these will be things like coop, skill, deathmatch, etc
	while (1)
	{
		if (fread (cvar_name, 1, sizeof(cvar_name), f) != sizeof(cvar_name))
			break;
		cvar_name[sizeof(cvar_name) - 1] = 0;
		FS_Read (string, sizeof(string), f);
		string[sizeof(string) - 1] = 0;
		if (!cvar_name[0])
			continue;
		/* E-14: under kp_extlimits_game 1, do not let a retail 1999 server.ssv shrink
		 * maxentities below KPX_DEFAULT_MAX_EDICTS before SV_InitGame allocates g_edicts. */
		if (kp_extlimits_game && kp_extlimits_game->value != 0
			&& !Q_stricmp (cvar_name, "maxentities")
			&& atoi (string) < KPX_DEFAULT_MAX_EDICTS)
		{
			Com_DPrintf ("SV_ReadServerFile: preserving maxentities >= %i (save had %s)\n",
				KPX_DEFAULT_MAX_EDICTS, string);
			continue;
		}
		Com_DPrintf ("Set %s = %s\n", cvar_name, string);
		Cvar_ForceSet (cvar_name, string);
	}

	fclose (f);

	// start a new game fresh with new cvars
	SV_InitGame (false);

	strncpy (svs.mapcmd, mapcmd, sizeof(svs.mapcmd) - 1);
	svs.mapcmd[sizeof(svs.mapcmd) - 1] = 0;

	// read game state
	Com_sprintf (filepath, sizeof(filepath), "%s/kpx_save/current/game.ssv", FS_Gamedir());
	ge->ReadGame (filepath);
}


//=========================================================


void PF_SaveCurrentGame (void)
{
  SV_WriteLevelFile ();
  SV_WriteServerFile (1);
  SV_CopySaveGame ("current", "save0");
}


//=========================================================




static qboolean SV_IsSlash (char c)
{
	return c == '/' || c == '\\';
}

/*
==================
SV_LocalPath

A path from the root of a local drive: "/dir/x", "\dir\x" or "c:\dir\x". A network path ("\\host\share\x") is not.
==================
*/
static qboolean SV_LocalPath (const char *path)
{
	if (path[0] && path[1] == ':')
		path += 2;
	return SV_IsSlash (path[0]) && !SV_IsSlash (path[1]);
}

/*
==================
SV_MapCommand

SV_Map for the map a command gave. A .dm2 given by its full path on a local drive is played from there and not from
demos/: SV_Map gets its file name, SV_BeginDemoserver opens sv_demopath.
==================
*/
static void SV_MapCommand (qboolean attractloop, char *map)
{
	char	*ext = strrchr (map, '.');

	sv_demopath[0] = 0;
	if (SV_LocalPath (map) && ext && !Q_stricmp (ext, ".dm2"))
	{
		char	*name;

		for (name = map + strlen (map); name > map && !SV_IsSlash (name[-1]); name--)
			;
		if (strlen (map) >= sizeof(sv_demopath) || strlen (name) >= MAX_QPATH)
		{
			Com_Printf ("%s is too long.\n", map);
			return;
		}
		strcpy (sv_demopath, map);
		map = name;
	}
	SV_Map (attractloop, map, false);
}

/*
==================
SV_DemoMap_f

Puts the server in demo mode on a specific map/cinematic
==================
*/
void SV_DemoMap_f (void)
{
	extern void SV_DemoSetInitialSegment (int seg_idx);
	char name[MAX_OSPATH];
	const char *arg = Cmd_Argv (1);

	if (!arg || !arg[0])
	{
		Com_Printf ("Usage: demomap <demo.dm2> [map_number]\n");
		return;
	}
	if (Cmd_Argc () >= 3)
	{
		int seg1 = atoi (Cmd_Argv (2));
		SV_DemoSetInitialSegment (seg1 > 0 ? (seg1 - 1) : -1);
	}
	else
	{
		SV_DemoSetInitialSegment (-1);
	}
	if (!strchr (arg, '.'))
		Com_sprintf (name, sizeof(name), "%s.dm2", arg);
	else
	{
		strncpy (name, arg, sizeof(name) - 1);
		name[sizeof(name) - 1] = 0;
	}
	SV_MapCommand (true, name);
}

/*
==================
SV_GameMap_f

Saves the state of the map just being exited and goes to a new map.

If the initial character of the map string is '*', the next map is
in a new unit, so the current savegame directory is cleared of
map files.

Example:

*inter.cin+jail

Clears the archived maps, plays the inter.cin cinematic, then
goes to map jail.bsp.
==================
*/
void SV_GameMap_f (void)
{
	char		*map;
	int			i;
	client_t	*cl;
	qboolean	*savedInuse;

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("USAGE: gamemap <map>\n");
		return;
	}

	Com_DPrintf("SV_GameMap(%s)\n", Cmd_Argv(1));

	FS_CreatePath (va("%s/kpx_save/current/", FS_Gamedir()));

	// check for clearing the current savegame
	map = Cmd_Argv(1);
	if (map[0] == '*')
	{
		// wipe all the *.sav files
		SV_WipeSavegame ("current");
	}
	else
	{	// save the map just exited
		if (sv.state == ss_game)
		{
			// clear all the client inuse flags before saving so that
			// when the level is re-entered, the clients will spawn
			// at spawn points instead of occupying body shells
			savedInuse = malloc(maxclients->value * sizeof(qboolean));
			for (i=0,cl=svs.clients ; i<maxclients->value; i++,cl++)
			{
				savedInuse[i] = cl->edict->inuse;
				cl->edict->inuse = false;
			}

			SV_WriteLevelFile ();

			// we must restore these for clients to transfer over correctly
			for (i=0,cl=svs.clients ; i<maxclients->value; i++,cl++)
				cl->edict->inuse = savedInuse[i];
			free (savedInuse);
		}
	}

	// start up the next map
	SV_MapCommand (false, Cmd_Argv(1));

	// archive server state
	strncpy (svs.mapcmd, Cmd_Argv(1), sizeof(svs.mapcmd)-1);

	// copy off the level to the autosave slot
	if (!dedicated->value && sv.state == ss_game)
	{
		SV_WriteServerFile (true);
		SV_CopySaveGame ("current", "save0");
	}
}

/*
==================
SV_Map_f

Goes directly to a given map without any savegame archiving.
For development work
==================
*/
void SV_Map_f (void)
{
	char	*map;
	char	expanded[MAX_QPATH];

	// if not a pcx, demo, or cinematic, check to make sure the level exists
	map = Cmd_Argv(1);
	if (!strstr (map, "."))
	{
		Com_sprintf (expanded, sizeof(expanded), "maps/%s.bsp", map);
		if (FS_LoadFile (expanded, NULL) == -1)
		{
			Com_Printf ("Can't find %s\n", expanded);
			return;
		}
	}

	if (!svs.initialized && !dedicated->value)
		CL_Drop ();

	sv.state = ss_dead;		// don't save current level when changing
	SV_WipeSavegame("current");
	SV_GameMap_f ();
}

/*
=====================================================================

  SAVEGAMES

=====================================================================
*/


/*
==============
SV_Loadgame_f

==============
*/
void SV_Loadgame_f (void)
{
	char	src_dir[MAX_OSPATH];
	char	*dir;

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("USAGE: loadgame <directory>\n");
		return;
	}

	Com_Printf ("Loading game...\n");

	dir = Cmd_Argv(1);
	if (strstr (dir, "..") || strstr (dir, "/") || strstr (dir, "\\") )
	{
		Com_Printf ("Bad savedir.\n");
		return;
	}

	if (!svs.initialized && !dedicated->value)
		CL_Drop ();

	// check kpx_save/<dir> first, falling back read-only to stock save/<dir>
	if (!SV_ResolveSaveSourceDir (dir, src_dir, sizeof(src_dir)))
	{
		Com_Printf ("No such savegame: %s/server.ssv\n", src_dir);
		return;
	}

	SV_CopySaveGame (dir, "current");

	SV_ReadServerFile ();

	// go to the map
	sv.state = ss_dead;		// don't save current level when changing
	SV_Map (false, svs.mapcmd, true);
}



/*
==============
SV_Savegame_f

==============
*/
void SV_Savegame_f (void)
{
	char	*dir;

	if (sv.state != ss_game)
	{
		Com_Printf ("You must be in a game to save.\n");
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("USAGE: savegame <directory>\n");
		return;
	}

	if (Cvar_VariableValue("deathmatch"))
	{
		Com_Printf ("Can't savegame in a deathmatch\n");
		return;
	}

	if (!strcmp (Cmd_Argv(1), "current"))
	{
		Com_Printf ("Can't save to 'current'\n");
		return;
	}

	if (maxclients->value == 1 && svs.clients[0].edict->client->ps.stats[STAT_HEALTH] <= 0)
	{
		Com_Printf ("\nCan't savegame while dead!\n");
		return;
	}

	dir = Cmd_Argv(1);
	if (strstr (dir, "..") || strstr (dir, "/") || strstr (dir, "\\") )
	{
		Com_Printf ("Bad savedir.\n");
		return;
	}

	Com_Printf ("Saving game...\n");

	// archive current level, including all client edicts.
	// when the level is reloaded, they will be shells awaiting
	// a connecting client
	SV_WriteLevelFile ();

	// save server state
	SV_WriteServerFile (false);

	// copy it off
	SV_CopySaveGame ("current", dir);

	Com_Printf ("Done.\n");
}

//===============================================================

/*
==================
SV_Kick_f

Kick a user off of the server
==================
*/
void SV_Kick_f (void)
{
	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n");
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Usage: kick <userid>\n");
		return;
	}

	if (!SV_SetPlayer ())
		return;

	SV_BroadcastPrintf (PRINT_HIGH, "%s was kicked\n", sv_client->name);
	// print directly, because the dropped client won't get the
	// SV_BroadcastPrintf message
	SV_ClientPrintf (sv_client, PRINT_HIGH, "You were kicked from the game\n");
	SV_DropClient (sv_client);
	sv_client->lastmessage = svs.realtime;	// min case there is a funny zombie
}


void SV_KickBan_f (void)
{
	char	*ip;

	if (!svs.initialized)
	{
		Com_Printf ("No server running.\n");
		return;
	}

	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Usage: kickban <userid>\n");
		return;
	}

	if (!SV_SetPlayer ())
		return;

	ip = Info_ValueForKey (sv_client->userinfo, "ip");
	if (!ip || !*ip)
	{
		Com_Printf ("Unkown ip for %s, kicking instead\n", sv_client->name);
		SV_Kick_f ();
		return;
	}

	SV_BroadcastPrintf (PRINT_HIGH, "%s was kicked, and banned from returning\n", sv_client->name);
	SV_ClientPrintf (sv_client, PRINT_HIGH, "You were kicked from the game\n");
	SV_DropClient (sv_client);
	Cbuf_AddText (va("sv addip %s\n", ip));
	Cbuf_AddText (va("sv writeip\n"));
	sv_client->lastmessage = svs.realtime;
}


/*
================
SV_Status_f
================
*/
void SV_Status_f (void)
{
	int			ping;
	char		*s;
	int			i, j, l;
	client_t	*cl;
	if (!svs.clients)
	{
		Com_Printf ("No server running.\n");
		return;
	}
	Com_Printf ("map              : %s\n", sv.name);

	Com_Printf ("num score ping name            lastmsg address               qport ver \n");
	Com_Printf ("--- ----- ---- --------------- ------- --------------------- ----- ----\n");
	for (i=0,cl=svs.clients ; i<maxclients->value; i++,cl++)
	{
		if (!cl->state)
			continue;
		Com_Printf ("%3i ", i);
		Com_Printf ("%5i ", cl->edict->client->ps.stats[STAT_FRAGS]);

		if (cl->state == cs_connected)
			Com_Printf ("CNCT ");
		else if (cl->state == cs_zombie)
			Com_Printf ("ZMBI ");
		else
		{
			ping = cl->ping < 9999 ? cl->ping : 9999;
			Com_Printf ("%4i ", ping);
		}

		Com_Printf ("%s", cl->name);
		l = 16 - strlen(cl->name);
		for (j=0 ; j<l ; j++)
			Com_Printf (" ");

		Com_Printf ("%7i ", svs.realtime - cl->lastmessage );

		s = NET_AdrToString ( cl->netchan.remote_address);
		Com_Printf ("%s", s);
		l = 22 - strlen(s);
		for (j=0 ; j<l ; j++)
			Com_Printf (" ");
		
		Com_Printf ("%5i ", cl->netchan.qport);
		Com_Printf ("%1.2f", (float)(cl->client_version * 0.01));

		Com_Printf ("\n");
	}
	Com_Printf ("\n");
}

/*
==================
SV_ConSay_f
==================
*/
void SV_ConSay_f(void)
{
	client_t *client;
	int		j;
	char	*p;
	char	text[1024];

	if (Cmd_Argc () < 2)
		return;

	strcpy (text, "console: ");
	p = Cmd_Args();

	if (*p == '"')
	{
		p++;
		p[strlen(p)-1] = 0;
	}

	strncat (text, p, sizeof(text) - strlen(text) - 1);

	for (j = 0, client = svs.clients; j < maxclients->value; j++, client++)
	{
		if (client->state != cs_spawned)
			continue;
		SV_ClientPrintf(client, PRINT_CHAT, "%s\n", text);
	}
}


/*
==================
SV_Heartbeat_f
==================
*/
void SV_Heartbeat_f (void)
{
	svs.last_heartbeat = -9999999;
}


/*
===========
SV_Serverinfo_f

  Examine or change the serverinfo string
===========
*/
void SV_Serverinfo_f (void)
{
	Com_Printf ("Server info settings:\n");
	Info_Print (Cvar_Serverinfo());
}


/*
===========
SV_DumpUser_f

Examine all a users info strings
===========
*/
void SV_DumpUser_f (void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf ("Usage: info <userid>\n");
		return;
	}

	if (!SV_SetPlayer ())
		return;

	Com_Printf ("userinfo\n");
	Com_PrintfEx (LA_SERVER, LL_INFO, 0, "--------\n");	// a plain print would be taken for an init ruler (debug)
	Info_Print (sv_client->userinfo);

}


/*
==============
SV_ServerRecord_f

Begins server demo recording.  Every entity and every message will be
recorded, but no playerinfo will be stored.  Primarily for demo merging.
==============
*/
static void SV_PruneAutoDemos (const char *dir, const char *prefix, int max_keep)
{
#ifdef _WIN32
	typedef struct { char name[MAX_PATH]; FILETIME ft; } ad_t;
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char pat[MAX_OSPATH];
	ad_t *list = NULL;
	int count = 0, cap = 0, i, j;

	if (max_keep < 1)
		max_keep = 1;
	Com_sprintf (pat, sizeof(pat), "%s/%s*.dm2", dir, prefix);
	h = FindFirstFileA (pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
		if (count >= cap)
		{
			int ncap = cap ? cap * 2 : 64;
			ad_t *nl = (ad_t *)realloc (list, (size_t)ncap * sizeof(ad_t));
			if (!nl)
				break;
			list = nl;
			cap = ncap;
		}
		strncpy (list[count].name, fd.cFileName, sizeof(list[count].name) - 1);
		list[count].name[sizeof(list[count].name) - 1] = 0;
		list[count].ft = fd.ftLastWriteTime;
		count++;
	} while (FindNextFileA (h, &fd));
	FindClose (h);

	if (count >= max_keep && list)
	{
		for (i = 0; i < count - 1; i++)
			for (j = i + 1; j < count; j++)
				if (CompareFileTime (&list[i].ft, &list[j].ft) > 0)
				{
					ad_t tmp = list[i];
					list[i] = list[j];
					list[j] = tmp;
				}
		for (i = 0; i <= count - max_keep; i++)
		{
			char delp[MAX_OSPATH];
			Com_sprintf (delp, sizeof(delp), "%s/%s", dir, list[i].name);
			remove (delp);
		}
	}
	free (list);
#else
	(void)dir; (void)prefix; (void)max_keep;
#endif
}

static qboolean sv_autorecord_active = false;

static void SV_ServerRecordStart (const char *demoname, qboolean is_auto)
{
	char	name[MAX_OSPATH];
	static byte	buf_data[KPX_MAX_MSGLEN];
	sizebuf_t	buf;
	int		len;
	int		i;
	int		prev_proto;

	if (svs.demofile)
	{
		if (!is_auto)
			Com_Printf ("Already recording.\n");
		return;
	}

	if (sv.state != ss_game)
	{
		if (!is_auto)
			Com_Printf ("You must be in a level to record.\n");
		return;
	}

	if (!FS_NameInGame (demoname))
		return;

	if (is_auto)
	{
		int cap = (int)Cvar_VariableValue ("sv_autorecord");
		if (cap > 0)
		{
			char demdir[MAX_OSPATH];
			Com_sprintf (demdir, sizeof(demdir), "%s/demos", FS_Gamedir());
			SV_PruneAutoDemos (demdir, "svauto_", cap);
		}
		/* cap < 0 (-1): unlimited / no cap -- keep all auto-recorded server demos */
	}

	Com_sprintf (name, sizeof(name), "%s/demos/%s.dm2", FS_Gamedir(), demoname);
	FS_CreatePath (name);
	svs.demofile = FS_fopen (name, "wb");
	if (!svs.demofile)
	{
		if (!is_auto)
			Com_Printf ("ERROR: couldn't open.\n");
		return;
	}
	sv_autorecord_active = is_auto;
	Com_Printf ("%srecording to %s.\n", is_auto ? "Auto-server" : "", name);

	SZ_Init (&svs.demo_multicast, svs.demo_multicast_buf, sizeof(svs.demo_multicast_buf));
	svs.demo_multicast.allowoverflow = true;
	SZ_Init (&buf, buf_data, sizeof(buf_data));
	buf.allowoverflow = true;

	prev_proto = MSG_GetWriteProtocol ();
	MSG_SetWriteProtocol (sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_VERSION);

	// write serverdata header matching stock Q2 / kpded2 serverrecord format
	MSG_WriteByte (&buf, svc_serverdata);
	MSG_WriteLong (&buf, sv.kpx_active ? PROTOCOL_KPX : PROTOCOL_VERSION);
	if (sv.kpx_active)
		KPX_WriteCaps (&buf, &sv.kpx_caps);
	MSG_WriteLong (&buf, svs.spawncount);
	MSG_WriteByte (&buf, 2);	// 2 = server demo
	MSG_WriteString (&buf, Cvar_VariableString ("gamedir"));
	MSG_WriteShort (&buf, -1);
	MSG_WriteString (&buf, sv.configstrings[CS_NAME]);

	{
		int max_cs = sv.kpx_active ? sv.kpx_caps.max_configstrings : MAX_CONFIGSTRINGS;
		for (i=0 ; i<max_cs ; i++)
			if (sv.configstrings[i][0])
			{
				if (buf.cursize + (int)strlen (sv.configstrings[i]) + 32 >= buf.maxsize)
				{
					/* Flush full signon chunk so extended maps never truncate configstrings */
					len = LittleLong (buf.cursize);
					fwrite (&len, 4, 1, svs.demofile);
					fwrite (buf.data, buf.cursize, 1, svs.demofile);
					SZ_Clear (&buf);
				}
				MSG_WriteByte (&buf, svc_configstring);
				MSG_WriteShort (&buf, i);
				MSG_WriteString (&buf, sv.configstrings[i]);
			}
	}

	MSG_SetWriteProtocol (prev_proto);

	if (buf.cursize > 0 && !buf.overflowed)
	{
		Com_DPrintf ("signon message length: %i\n", buf.cursize);
		len = LittleLong (buf.cursize);
		fwrite (&len, 4, 1, svs.demofile);
		fwrite (buf.data, buf.cursize, 1, svs.demofile);
	}
}

static int SV_CountHumanClients (void)
{
	int i, count = 0;
	int maxc = (maxclients && maxclients->value > 0) ? (int)maxclients->value : 0;

	if (!svs.clients || maxc <= 0)
		return 0;
	for (i = 0; i < maxc; i++)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state != cs_connected && cl->state != cs_spawned)
			continue;
		if (cl->name[0] && (((unsigned char)cl->name[0] & 0x7f) == '+'))
			continue;
		count++;
	}
	return count;
}

void SV_AutoRecordCheckHumans (void)
{
	time_t now;
	struct tm *tmv;
	char mapclean[64], dname[128];
	int i, o = 0;
	int humans = SV_CountHumanClients ();

	if (svs.demofile && sv_autorecord_active && humans <= 0)
	{
		fclose (svs.demofile);
		svs.demofile = NULL;
		sv_autorecord_active = false;
		Com_Printf ("Auto-serverrecord stopped (no humans connected).\n");
		return;
	}
	if (humans <= 0 || sv.state != ss_game || svs.demofile)
		return;
	if (!(dedicated && dedicated->value) && (!maxclients || maxclients->value <= 1))
		return;
	if ((int)Cvar_VariableValue ("sv_autorecord") == 0)
		return;

	for (i = 0; sv.name[i] && o < (int)sizeof(mapclean) - 1; i++)
	{
		char c = sv.name[i];
		mapclean[o++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ? c : '_';
	}
	mapclean[o] = 0;
	now = time (NULL);
	tmv = localtime (&now);
	if (tmv)
		Com_sprintf (dname, sizeof(dname), "svauto_%04d%02d%02d_%02d%02d%02d_%s",
			tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday,
			tmv->tm_hour, tmv->tm_min, tmv->tm_sec, mapclean[0] ? mapclean : "map");
	else
		Com_sprintf (dname, sizeof(dname), "svauto_%s", mapclean[0] ? mapclean : "map");
	SV_ServerRecordStart (dname, true);
}

void SV_AutoRecordOnMapStart (void)
{
	if (svs.demofile && sv_autorecord_active)
	{
		fclose (svs.demofile);
		svs.demofile = NULL;
		sv_autorecord_active = false;
	}
	SV_AutoRecordCheckHumans ();
}

void SV_ServerRecord_f (void)
{
	if (Cmd_Argc() != 2)
	{
		Com_Printf ("serverrecord <demoname>\n");
		return;
	}
	SV_ServerRecordStart (Cmd_Argv(1), false);
}

void SV_ServerStop_f (void)
{
	if (!svs.demofile)
	{
		Com_Printf ("Not doing a serverrecord.\n");
		return;
	}
	fclose (svs.demofile);
	svs.demofile = NULL;
	sv_autorecord_active = false;
	Com_Printf ("Recording completed.\n");
}


/*
===============
SV_KillServer_f

Kick everyone off, possibly in preparation for a new game

===============
*/
void SV_KillServer_f (void)
{
	if (!svs.initialized)
		return;
	SV_Shutdown ("Server was killed.\n", false);
	NET_Config ( false );	// close network sockets
}

/*
===============
SV_ServerCommand_f

Let the game dll handle a command
===============
*/
void SV_ServerCommand_f (void)
{
	if (!SV_GameLoaded ())
	{
		Com_Printf ("No game loaded.\n");
		return;
	}

	ge->ServerCommand();
}

/*
===============
SV_MoveAll_f

Move all connected clients to another server (kpded2 parity)
===============
*/
void SV_MoveAll_f (void)
{
	netadr_t adr;
	const char *target;
	char stuff[128];
	int i, max_ci;

	if (Cmd_Argc () != 2)
	{
		Com_Printf ("Usage: moveall <address:port>\n");
		return;
	}
	target = Cmd_Argv (1);
	if (!KP_Vote_ServerAddrSafe (target) || !NET_StringToAdr ((char *)target, &adr)
		|| adr.type == NA_BROADCAST || adr.type == NA_BROADCAST_IPX)
	{
		Com_Printf ("Bad server address.\n");
		return;
	}
	if (!svs.clients || !maxclients)
		return;

	Com_sprintf (stuff, sizeof(stuff), "connect %s\n", target);
	max_ci = (int)maxclients->value;
	for (i = max_ci - 1; i >= 0; i--)
	{
		client_t *cl = &svs.clients[i];
		if (cl->state < cs_connected)
			continue;
		if (cl->netchan.message.cursize + (int)strlen (stuff) + 16 >= cl->netchan.message.maxsize)
			continue;
		MSG_WriteByte (&cl->netchan.message, svc_stufftext);
		MSG_WriteString (&cl->netchan.message, stuff);
	}
}

//===========================================================

/*
==================
SV_InitOperatorCommands
==================
*/
void SV_InitOperatorCommands (void)
{
	Cmd_AddCommand ("heartbeat", SV_Heartbeat_f);
	Cmd_AddCommand ("kick", SV_Kick_f);
	Cmd_AddCommand ("kickban", SV_KickBan_f);
	Cmd_AddCommand ("status", SV_Status_f);
	Cmd_AddCommand ("serverinfo", SV_Serverinfo_f);
	Cmd_AddCommand ("dumpuser", SV_DumpUser_f);

	Cmd_AddCommand ("map", SV_Map_f);
	Cmd_AddCommand ("demomap", SV_DemoMap_f);
	Cmd_AddCommand ("gamemap", SV_GameMap_f);
	Cmd_AddCommand ("setmaster", SV_SetMaster_f);

	if ( dedicated->value )
		Cmd_AddCommand ("say", SV_ConSay_f);

	Cmd_AddCommand ("serverrecord", SV_ServerRecord_f);
	Cmd_AddCommand ("serverstop", SV_ServerStop_f);

	Cmd_AddCommand ("save", SV_Savegame_f);
	Cmd_AddCommand ("load", SV_Loadgame_f);

	Cmd_AddCommand ("killserver", SV_KillServer_f);
	Cmd_AddCommand ("moveall", SV_MoveAll_f);

	Cmd_AddCommand ("sv", SV_ServerCommand_f);
}

