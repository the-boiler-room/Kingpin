/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#include "cl_modbinds.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static int mb_stricmp (const char *a, const char *b)
{
	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	while (*a || *b)
	{
		unsigned char ca = (unsigned char)tolower ((unsigned char)*a);
		unsigned char cb = (unsigned char)tolower ((unsigned char)*b);
		if (ca != cb)
			return (int)ca - (int)cb;
		a++;
		b++;
	}
	return 0;
}

static int mb_strnicmp (const char *a, const char *b, size_t n)
{
	size_t i;

	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	for (i = 0; i < n; i++)
	{
		unsigned char ca = (unsigned char)tolower ((unsigned char)a[i]);
		unsigned char cb = (unsigned char)tolower ((unsigned char)b[i]);
		if (ca != cb)
			return (int)ca - (int)cb;
		if (ca == 0)
			return 0;
	}
	return 0;
}

static char *mb_dupstr (const char *s)
{
	size_t	len;
	char	*out;

	if (!s)
		return NULL;
	len = strlen (s) + 1;
	out = (char *)malloc (len);
	if (out)
		memcpy (out, s, len);
	return out;
}

static void mb_mkdirs_for_file (const char *path)
{
	char	tmp[600];
	char	*p;
	size_t	len;

	if (!path || !path[0])
		return;
	len = strlen (path);
	if (len >= sizeof(tmp))
		len = sizeof(tmp) - 1;
	memcpy (tmp, path, len);
	tmp[len] = 0;

	for (p = tmp; *p; p++)
	{
		if (*p == '/' || *p == '\\')
		{
			char saved = *p;
			if (p == tmp || (p == tmp + 2 && tmp[1] == ':'))
				continue;
			*p = 0;
#ifdef _WIN32
			_mkdir (tmp);
#else
			mkdir (tmp, 0755);
#endif
			*p = saved;
		}
	}
}

void KP_ModBinds_Init (kp_modbinds_t *mb)
{
	if (!mb)
		return;
	memset (mb, 0, sizeof(*mb));
}

void KP_ModBinds_Reset (kp_modbinds_t *mb)
{
	int i;

	if (!mb)
		return;
	for (i = 0; i < KP_MODBINDS_KEYS; i++)
	{
		free (mb->cmd[i]);
		mb->cmd[i] = NULL;
	}
	memset (mb, 0, sizeof(*mb));
}

int KP_ModBinds_IsModGamedir (const char *gamedir)
{
	if (!gamedir || !gamedir[0])
		return 0;
	if (mb_stricmp (gamedir, "main") == 0)
		return 0;
	return 1;
}

int KP_ModBinds_IsCrashName (const char *gamedir)
{
	const char *p;

	if (!gamedir || !gamedir[0])
		return 0;
	for (p = gamedir; *p; p++)
	{
		if (mb_strnicmp (p, "crash", 5) == 0)
			return 1;
	}
	return 0;
}

unsigned int KP_ModBinds_CrashCmdBit (const char *cmd)
{
	if (!cmd || !cmd[0])
		return 0;
	if (mb_stricmp (cmd, "+kick") == 0
		|| mb_stricmp (cmd, "legkick") == 0
		|| mb_stricmp (cmd, "doorkick") == 0
		|| mb_stricmp (cmd, "meleekick") == 0)
		return KP_CRASH_BIT_KICK;
	if (mb_stricmp (cmd, "scope") == 0)
		return KP_CRASH_BIT_SCOPE;
	if (mb_stricmp (cmd, "quicknade") == 0
		|| mb_stricmp (cmd, "+quicknade") == 0
		|| mb_stricmp (cmd, "throwgrenade") == 0)
		return KP_CRASH_BIT_QUICKNADE;
	return 0;
}

static int mb_parse_token (const char **pp, const char *end, char *out, size_t out_cap)
{
	const char	*p = *pp;
	size_t		n = 0;

	while (p < end && (*p == ' ' || *p == '\t'))
		p++;
	if (p >= end || *p == '\r' || *p == '\n')
	{
		*pp = p;
		if (out_cap > 0) out[0] = 0;
		return 0;
	}
	if (*p == '"')
	{
		p++;
		while (p < end && *p != '"' && *p != '\r' && *p != '\n')
		{
			if (n + 1 < out_cap)
				out[n++] = *p;
			p++;
		}
		if (p < end && *p == '"')
			p++;
	}
	else
	{
		while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		{
			if (n + 1 < out_cap)
				out[n++] = *p;
			p++;
		}
	}
	if (out_cap > 0)
		out[n] = 0;
	*pp = p;
	return 1;
}

static int mb_load_file_into (kp_modbinds_t *mb, const char *path, kp_str_to_key_fn str_to_key)
{
	FILE		*f;
	long		sz;
	char		*buf;
	size_t		nr;
	const char	*p;

	if (!path || !path[0] || !str_to_key)
		return 0;
	f = fopen (path, "rb");
	if (!f)
		return 0;
	if (fseek (f, 0, SEEK_END) != 0)
	{
		fclose (f);
		return 0;
	}
	sz = ftell (f);
	if (sz <= 0 || sz > 256 * 1024)
	{
		fclose (f);
		return 0;
	}
	if (fseek (f, 0, SEEK_SET) != 0)
	{
		fclose (f);
		return 0;
	}
	buf = (char *)malloc ((size_t)sz + 2u);
	if (!buf)
	{
		fclose (f);
		return 0;
	}
	nr = fread (buf, 1, (size_t)sz, f);
	fclose (f);
	buf[nr] = '\n';
	buf[nr + 1] = 0;

	p = buf;
	while (*p)
	{
		const char	*nl = strchr (p, '\n');
		const char	*end = nl ? nl : (p + strlen (p));
		const char	*cur = p;
		char		verb[32], key_tok[64], cmd_tok[256];

		while (cur < end && (*cur == ' ' || *cur == '\t'))
			cur++;

		if (cur + 2 <= end && cur[0] == '/' && cur[1] == '/')
		{
			const char *c = cur + 2;
			while (c < end && (*c == ' ' || *c == '\t'))
				c++;
			if ((size_t)(end - c) >= 13 && mb_strnicmp (c, "cleared_crash", 13) == 0)
			{
				unsigned int mask = 0;
				if (sscanf (c + 13, "%u", &mask) == 1)
					mb->cleared_crash_mask = mask & (KP_CRASH_BIT_KICK | KP_CRASH_BIT_SCOPE | KP_CRASH_BIT_QUICKNADE);
			}
		}
		else if (mb_parse_token (&cur, end, verb, sizeof(verb)))
		{
			if (mb_stricmp (verb, "bind") == 0)
			{
				if (mb_parse_token (&cur, end, key_tok, sizeof(key_tok)))
				{
					int k = str_to_key (key_tok);
					if (k >= 0 && k < KP_MODBINDS_KEYS && mb_parse_token (&cur, end, cmd_tok, sizeof(cmd_tok)))
					{
						free (mb->cmd[k]);
						if (cmd_tok[0])
						{
							mb->cmd[k] = mb_dupstr (cmd_tok);
							mb->state[k] = KP_MODBINDS_BIND;
						}
						else
						{
							mb->cmd[k] = NULL;
							mb->state[k] = KP_MODBINDS_UNBIND;
						}
					}
				}
			}
			else if (mb_stricmp (verb, "unbind") == 0)
			{
				if (mb_parse_token (&cur, end, key_tok, sizeof(key_tok)))
				{
					int k = str_to_key (key_tok);
					if (k >= 0 && k < KP_MODBINDS_KEYS)
					{
						free (mb->cmd[k]);
						mb->cmd[k] = NULL;
						mb->state[k] = KP_MODBINDS_UNBIND;
					}
				}
			}
		}

		p = nl ? (nl + 1) : end;
	}

	free (buf);
	return 1;
}

int KP_ModBinds_Load (kp_modbinds_t *mb, const char *mod_name,
	const char *write_basedir, const char *read_basedir,
	kp_str_to_key_fn str_to_key)
{
	char		try_path[600];
	const char	*wbase;
	size_t		i;

	if (!mb)
		return 0;
	KP_ModBinds_Reset (mb);

	if (!KP_ModBinds_IsModGamedir (mod_name))
		return 0;

	for (i = 0; mod_name[i] && i + 1 < sizeof(mb->mod_name); i++)
		mb->mod_name[i] = (char)tolower ((unsigned char)mod_name[i]);
	mb->mod_name[i] = 0;

	wbase = (write_basedir && write_basedir[0]) ? write_basedir : ".";
	snprintf (mb->file_path, sizeof(mb->file_path), "%s/%s/kpx_binds.cfg", wbase, mb->mod_name);

	if (mb_load_file_into (mb, mb->file_path, str_to_key))
	{
		mb->loaded_from_file = 1;
		return 1;
	}

	snprintf (try_path, sizeof(try_path), "%s/%s/kpx_binds.cfg.bak", wbase, mb->mod_name);
	if (mb_load_file_into (mb, try_path, str_to_key))
	{
		mb->loaded_from_file = 1;
		return 1;
	}

	if (read_basedir && read_basedir[0] && mb_stricmp (read_basedir, wbase) != 0)
	{
		snprintf (try_path, sizeof(try_path), "%s/%s/kpx_binds.cfg", read_basedir, mb->mod_name);
		if (mb_load_file_into (mb, try_path, str_to_key))
		{
			mb->loaded_from_file = 1;
			return 1;
		}
	}

	return 0;
}

void KP_ModBinds_SeedFromLegacyStartup (kp_modbinds_t *mb, char *const *startup_binds)
{
	int i;

	if (!mb || !mb->mod_name[0] || mb->loaded_from_file || !startup_binds)
		return;
	if (!KP_ModBinds_IsCrashName (mb->mod_name))
		return;

	for (i = 0; i < KP_MODBINDS_KEYS; i++)
	{
		if (startup_binds[i] && KP_ModBinds_CrashCmdBit (startup_binds[i]) != 0)
		{
			free (mb->cmd[i]);
			mb->cmd[i] = mb_dupstr (startup_binds[i]);
			mb->state[i] = KP_MODBINDS_BIND;
		}
	}
}

void KP_ModBinds_RecordBind (kp_modbinds_t *mb, int keynum, const char *binding)
{
	if (!mb || !mb->mod_name[0] || keynum < 0 || keynum >= KP_MODBINDS_KEYS)
		return;

	free (mb->cmd[keynum]);
	mb->cmd[keynum] = NULL;

	if (binding && binding[0])
	{
		unsigned int cbit = KP_ModBinds_CrashCmdBit (binding);
		mb->cmd[keynum] = mb_dupstr (binding);
		mb->state[keynum] = KP_MODBINDS_BIND;
		if (cbit)
			mb->cleared_crash_mask &= ~cbit;
	}
	else
	{
		mb->state[keynum] = KP_MODBINDS_UNBIND;
	}
	mb->dirty = 1;
}

void KP_ModBinds_ClearKeyOverride (kp_modbinds_t *mb, int keynum)
{
	if (!mb || !mb->mod_name[0] || keynum < 0 || keynum >= KP_MODBINDS_KEYS)
		return;
	if (mb->state[keynum] == KP_MODBINDS_NONE)
		return;
	free (mb->cmd[keynum]);
	mb->cmd[keynum] = NULL;
	mb->state[keynum] = KP_MODBINDS_NONE;
	mb->dirty = 1;
}

void KP_ModBinds_MarkCrashCmdCleared (kp_modbinds_t *mb, const char *cmd)
{
	unsigned int cbit;

	if (!mb || !mb->mod_name[0])
		return;
	cbit = KP_ModBinds_CrashCmdBit (cmd);
	if (cbit)
	{
		mb->cleared_crash_mask |= cbit;
		mb->dirty = 1;
	}
}

void KP_ModBinds_ClearCrashClearedMask (kp_modbinds_t *mb)
{
	if (!mb || !mb->mod_name[0])
		return;
	if (mb->cleared_crash_mask)
	{
		mb->cleared_crash_mask = 0;
		mb->dirty = 1;
	}
}

int KP_ModBinds_IsKeyProtected (const kp_modbinds_t *mb, int keynum)
{
	if (!mb || !mb->mod_name[0] || keynum < 0 || keynum >= KP_MODBINDS_KEYS)
		return 0;
	return (mb->state[keynum] != KP_MODBINDS_NONE) ? 1 : 0;
}

int KP_ModBinds_IsCrashBitCleared (const kp_modbinds_t *mb, unsigned int bit)
{
	if (!mb || !mb->mod_name[0])
		return 0;
	return (mb->cleared_crash_mask & bit) ? 1 : 0;
}

int KP_ModBinds_BlocksServerBind (const kp_modbinds_t *mb, int keynum, const char *server_cmd)
{
	unsigned int cbit;
	int i;

	if (!mb || !mb->mod_name[0])
		return 0;
	if (keynum >= 0 && keynum < KP_MODBINDS_KEYS && mb->state[keynum] != KP_MODBINDS_NONE)
		return 1;

	cbit = KP_ModBinds_CrashCmdBit (server_cmd);
	if (cbit)
	{
		if (mb->cleared_crash_mask & cbit)
			return 1;
		for (i = 0; i < KP_MODBINDS_KEYS; i++)
		{
			if (mb->state[i] == KP_MODBINDS_BIND && mb->cmd[i]
				&& KP_ModBinds_CrashCmdBit (mb->cmd[i]) == cbit)
				return 1;
		}
	}
	return 0;
}

int KP_ModBinds_Save (kp_modbinds_t *mb, kp_key_to_str_fn key_to_str)
{
	char	tmp[600];
	char	bak[600];
	FILE	*f;
	int		i;
	int		ok = 1;
	int		has_any = 0;

	if (!mb || !mb->mod_name[0] || !mb->file_path[0] || !key_to_str)
		return 0;

	for (i = 0; i < KP_MODBINDS_KEYS; i++)
	{
		if (mb->state[i] != KP_MODBINDS_NONE)
		{
			has_any = 1;
			break;
		}
	}
	if (!has_any && mb->cleared_crash_mask == 0 && !mb->loaded_from_file)
	{
		mb->dirty = 0;
		return 1;
	}

	snprintf (bak, sizeof(bak), "%s.bak", mb->file_path);
#ifdef _WIN32
	snprintf (tmp, sizeof(tmp), "%s.tmp-%lu", mb->file_path, (unsigned long)GetCurrentProcessId ());
#else
	snprintf (tmp, sizeof(tmp), "%s.tmp-%ld", mb->file_path, (long)getpid ());
#endif

	mb_mkdirs_for_file (tmp);
	f = fopen (tmp, "w");
	if (!f)
		return 0;

	fprintf (f, "// generated by KPX, per-mod user key bindings\n");
	fprintf (f, "// kpx_mod_binds v1\n");
	if (mb->cleared_crash_mask)
		fprintf (f, "// cleared_crash %u\n", mb->cleared_crash_mask);

	for (i = 0; i < KP_MODBINDS_KEYS; i++)
	{
		const char *kname;
		if (mb->state[i] == KP_MODBINDS_NONE)
			continue;
		kname = key_to_str (i);
		if (!kname || !kname[0] || kname[0] == '<')
			continue;
		if (mb->state[i] == KP_MODBINDS_BIND && mb->cmd[i] && mb->cmd[i][0])
			fprintf (f, "bind \"%s\" \"%s\"\n", kname, mb->cmd[i]);
		else if (mb->state[i] == KP_MODBINDS_UNBIND)
			fprintf (f, "unbind \"%s\"\n", kname);
	}

	if (fflush (f) != 0)
		ok = 0;
	if (ferror (f))
		ok = 0;
	if (fclose (f) != 0)
		ok = 0;

	if (!ok)
	{
		remove (tmp);
		return 0;
	}

#ifdef _WIN32
	{
		FILE *cur = fopen (mb->file_path, "rb");
		if (cur)
		{
			long cur_sz = -1;
			if (fseek (cur, 0, SEEK_END) == 0)
				cur_sz = ftell (cur);
			fclose (cur);
			if (cur_sz > 0)
				CopyFileA (mb->file_path, bak, FALSE);
		}
		{
			int attempt, moved = 0;
			for (attempt = 0; attempt < 5; attempt++)
			{
				if (MoveFileExA (tmp, mb->file_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				{
					moved = 1;
					break;
				}
				{
					DWORD err = GetLastError ();
					if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION)
						break;
				}
				Sleep (20);
			}
			if (!moved)
			{
				remove (tmp);
				return 0;
			}
		}
	}
#else
	{
		FILE *cur = fopen (mb->file_path, "rb");
		if (cur)
		{
			long cur_sz = -1;
			if (fseek (cur, 0, SEEK_END) == 0)
				cur_sz = ftell (cur);
			if (cur_sz > 0 && fseek (cur, 0, SEEK_SET) == 0)
			{
				char bak_tmp[620];
				FILE *bf;
				snprintf (bak_tmp, sizeof(bak_tmp), "%s.tmp-%ld", bak, (long)getpid ());
				bf = fopen (bak_tmp, "wb");
				if (bf)
				{
					char cbuf[4096];
					size_t nr;
					int cok = 1;
					while ((nr = fread (cbuf, 1, sizeof(cbuf), cur)) > 0)
					{
						if (fwrite (cbuf, 1, nr, bf) != nr) { cok = 0; break; }
					}
					if (ferror (cur) || fflush (bf) != 0 || ferror (bf) || fclose (bf) != 0)
						cok = 0;
					if (cok)
						rename (bak_tmp, bak);
					else
						remove (bak_tmp);
				}
			}
			fclose (cur);
		}
		if (rename (tmp, mb->file_path) != 0)
		{
			remove (tmp);
			return 0;
		}
	}
#endif

	mb->dirty = 0;
	mb->loaded_from_file = 1;
	return 1;
}
