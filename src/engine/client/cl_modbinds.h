/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * cl_modbinds.h: Standalone per-mod user keybind persistence (<mod>/kpx_binds.cfg).
 *
 * Keeps user-initiated keybind edits made while playing a mod (whether joined
 * remotely from main via FS_SetGamedir or launched directly with +set game <mod>)
 * intact across restarts, mod autoexec.cfg, and server-stuffed pak.cfg scripts,
 * without polluting main/kpx_config.cfg.
 *
 * Pure C with zero engine/renderer dependencies; directly unit-tested in
 * tools/validate/modbinds_test.c.
 */
#ifndef CL_MODBINDS_H
#define CL_MODBINDS_H

#ifdef __cplusplus
extern "C" {
#endif

#define KP_MODBINDS_KEYS		256
#define KP_MODBINDS_NONE		0
#define KP_MODBINDS_BIND		1
#define KP_MODBINDS_UNBIND		2

#define KP_CRASH_BIT_KICK		(1u << 0)
#define KP_CRASH_BIT_SCOPE		(1u << 1)
#define KP_CRASH_BIT_QUICKNADE	(1u << 2)

typedef struct
{
	char			mod_name[64];
	char			file_path[512];
	unsigned char	state[KP_MODBINDS_KEYS];
	char			*cmd[KP_MODBINDS_KEYS];
	unsigned int	cleared_crash_mask;
	int				loaded_from_file;
	int				dirty;
} kp_modbinds_t;

typedef int (*kp_str_to_key_fn) (const char *name);
typedef const char *(*kp_key_to_str_fn) (int keynum);

void			KP_ModBinds_Init (kp_modbinds_t *mb);
void			KP_ModBinds_Reset (kp_modbinds_t *mb);
int				KP_ModBinds_IsModGamedir (const char *gamedir);
int				KP_ModBinds_IsCrashName (const char *gamedir);
unsigned int	KP_ModBinds_CrashCmdBit (const char *cmd);

int				KP_ModBinds_Load (kp_modbinds_t *mb, const char *mod_name,
					const char *write_basedir, const char *read_basedir,
					kp_str_to_key_fn str_to_key);

/* One-time migration when <mod>/kpx_binds.cfg does not yet exist: preserves any
 * explicit Crash weapon binds already saved in main's startup bindings. */
void			KP_ModBinds_SeedFromLegacyStartup (kp_modbinds_t *mb,
					char *const *startup_binds);

void			KP_ModBinds_RecordBind (kp_modbinds_t *mb, int keynum, const char *binding);
void			KP_ModBinds_ClearKeyOverride (kp_modbinds_t *mb, int keynum);
void			KP_ModBinds_MarkCrashCmdCleared (kp_modbinds_t *mb, const char *cmd);
void			KP_ModBinds_ClearCrashClearedMask (kp_modbinds_t *mb);

int				KP_ModBinds_IsKeyProtected (const kp_modbinds_t *mb, int keynum);
int				KP_ModBinds_IsCrashBitCleared (const kp_modbinds_t *mb, unsigned int bit);
int				KP_ModBinds_BlocksServerBind (const kp_modbinds_t *mb, int keynum, const char *server_cmd);

int				KP_ModBinds_Save (kp_modbinds_t *mb, kp_key_to_str_fn key_to_str);

#ifdef __cplusplus
}
#endif

#endif /* CL_MODBINDS_H */
