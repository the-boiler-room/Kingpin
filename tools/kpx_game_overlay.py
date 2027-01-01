"""Apply KPX Layer B (GetGameAPIEx v4) dual-ABI support to staged Kingpin 1.21 SDK + g_save.c."""

import argparse
from pathlib import Path


def write_if_changed(path, text, newline):
    data = text.replace('\n', newline).encode('latin1')
    path = Path(path)
    if path.is_file() and path.read_bytes() == data:
        return False
    path.write_bytes(data)
    return True


def read_norm(path):
    raw = Path(path).read_bytes()
    text = raw.decode('latin1')
    newline = '\r\n' if '\r\n' in text else '\n'
    return text.replace('\r\n', '\n'), newline


def replace_once(text, old, new, label):
    count = text.count(old)
    if count != 1:
        raise ValueError(f'{label}: expected 1 match, found {count} for {old[:80]!r}')
    return text.replace(old, new, 1)


def replace_once_loose(text, old, new, label):
    """replace_once, but tolerant of trailing spaces/tabs at the end of each line of `old` in `text`."""
    import re
    lines = old.split('\n')
    pat = '[ \t]*\n'.join(re.escape(ln.rstrip(' \t')) for ln in lines)
    matches = list(re.finditer(pat, text))
    if len(matches) != 1:
        raise ValueError(f'{label}: expected 1 loose match, found {len(matches)} for {old[:80]!r}')
    m = matches[0]
    return text[:m.start()] + new + text[m.end():]


def replace_in_func(text, func_sig, old, new, label, loose=True):
    """Replace `old` exactly once inside the body of the C function whose definition starts with `func_sig`."""
    start = text.find(func_sig)
    if start < 0 or text.find(func_sig, start + 1) >= 0:
        raise ValueError(f'{label}: function signature not unique: {func_sig[:60]!r}')
    end = text.find('\n}\n', start)
    if end < 0:
        raise ValueError(f'{label}: function end not found')
    end += 3
    body = text[start:end]
    body = replace_once_loose(body, old, new, label) if loose else replace_once(body, old, new, label)
    return text[:start] + body + text[end:]


def replace_exact(text, old, new, expected, label):
    count = text.count(old)
    if count != expected:
        raise ValueError(f'{label}: expected {expected} matches, found {count} for {old[:80]!r}')
    return text.replace(old, new)


def patch_g_local_h(text):
    if 'kpx_game_api.h' not in text:
        text = replace_once(
            text,
            '#include "game.h"\n',
            '#include "game.h"\n#include "kpx_game_api.h"\n',
            'g_local.h include',
        )
        text = replace_once(
            text,
            'extern\tgame_export_t\tglobals;\n',
            'extern\tgame_export_ex_t\tglobals_ex;\n#define globals (globals_ex.base)\n',
            'g_local.h globals_ex',
        )
        text = replace_once(
            text,
            '\tqboolean\tupdate_chase;\n};',
            '\tqboolean\tupdate_chase;\n\n'
            '\t/* KPX Layer B 32-bit 29.3 pmove state (must remain at the end of gclient_t for v3 ABI & retail save compat) */\n'
            '\tkpx_pmove_coords_t\tkpx_pmove;\n'
            '\tkpx_pmove_coords_t\tkpx_old_pmove;\n'
            '\t/* KPX reload-cancel & recoil-lock state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tint\t\t\t\t\tkpx_reload_pending_max;\n'
            '\tint\t\t\t\t\tkpx_reload_pending_clip;\n'
            '\tint\t\t\t\t\tkpx_reload_pending_ammo;\n'
            '\tint\t\t\t\t\tkpx_weapon_fire_lock[16];\n'
            '\t/* KPX FFA deathmatch spectator state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tqboolean\t\t\tkpx_dm_spectator;\n'
            '\tint\t\t\t\t\tkpx_spec_switch_frame;\n'
            '\t/* KPX modern MP trigger_push locked-trajectory state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tint\t\t\t\t\tkpx_jumppad;\n};',
            'g_local.h gclient_s',
        )
        text = replace_once(
            text,
            'extern\tobject_bounds_t\t*g_objbnds[MAX_OBJECT_BOUNDS];\n',
            'extern\tobject_bounds_t\t*g_objbnds[KPX_DEFAULT_MAX_OBJECT_BOUNDS];\n\n'
            'static __inline void KPX_SetClientPmoveOrigin (gclient_t *cl, const vec3_t org)\n'
            '{\n'
            '\tint i;\n'
            '\tfor (i = 0; i < 3; i++)\n'
            '\t{\n'
            '\t\tint c = KPX_FloatToCoord32 (org[i]);\n'
            '\t\tcl->kpx_pmove.origin[i] = c;\n'
            '\t\tcl->ps.pmove.origin[i] = KPX_ClampShort (c);\n'
            '\t}\n'
            '}\n\n'
            'static __inline void KPX_SetClientPmoveVelocity (gclient_t *cl, const vec3_t vel)\n'
            '{\n'
            '\tint i;\n'
            '\tfor (i = 0; i < 3; i++)\n'
            '\t{\n'
            '\t\tint c = KPX_FloatToCoord32 (vel[i]);\n'
            '\t\tcl->kpx_pmove.velocity[i] = c;\n'
            '\t\tcl->ps.pmove.velocity[i] = KPX_ClampShort (c);\n'
            '\t}\n'
            '}\n',
            'g_local.h g_objbnds',
        )
    if 'g_weapon_cancel' not in text:
        if 'kpx_reload_pending_max' not in text:
            text = replace_once(
                text,
                '\tkpx_pmove_coords_t\tkpx_old_pmove;\n};',
                '\tkpx_pmove_coords_t\tkpx_old_pmove;\n'
                '\t/* KPX reload-cancel & recoil-lock state (past KP_RETAIL_GCLIENT_SIZE) */\n'
                '\tint\t\t\t\t\tkpx_reload_pending_max;\n'
                '\tint\t\t\t\t\tkpx_reload_pending_clip;\n'
                '\tint\t\t\t\t\tkpx_reload_pending_ammo;\n'
                '\tint\t\t\t\t\tkpx_weapon_fire_lock[16];\n};',
                'g_local.h gclient_s reload upgrade',
            )
        text = replace_once(
            text,
            'extern\tcvar_t\t*g_select_empty;\n',
            'extern\tcvar_t\t*g_select_empty;\nextern\tcvar_t\t*g_weapon_cancel;\n',
            'g_local.h g_weapon_cancel',
        )
    if 'KPX_AllowDM_Lightramp' not in text:
        text = replace_once(
            text,
            'extern\tcvar_t\t*g_weapon_cancel;\n',
            'extern\tcvar_t\t*g_weapon_cancel;\n'
            'extern\tcvar_t\t*dm_lightramp;\n'
            'extern\tcvar_t\t*dm_cast_bum;\n'
            'extern\tcvar_t\t*dm_cast;\n',
            'g_local.h dm_lightramp/dm_cast',
        )
        text = replace_once(
            text,
            'static __inline void KPX_SetClientPmoveVelocity (gclient_t *cl, const vec3_t vel)\n'
            '{\n'
            '\tint i;\n'
            '\tfor (i = 0; i < 3; i++)\n'
            '\t{\n'
            '\t\tint c = KPX_FloatToCoord32 (vel[i]);\n'
            '\t\tcl->kpx_pmove.velocity[i] = c;\n'
            '\t\tcl->ps.pmove.velocity[i] = KPX_ClampShort (c);\n'
            '\t}\n'
            '}\n',
            'static __inline void KPX_SetClientPmoveVelocity (gclient_t *cl, const vec3_t vel)\n'
            '{\n'
            '\tint i;\n'
            '\tfor (i = 0; i < 3; i++)\n'
            '\t{\n'
            '\t\tint c = KPX_FloatToCoord32 (vel[i]);\n'
            '\t\tcl->kpx_pmove.velocity[i] = c;\n'
            '\t\tcl->ps.pmove.velocity[i] = KPX_ClampShort (c);\n'
            '\t}\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_Lightramp (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_lightramp || dm_lightramp->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_BumSit (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (dm_cast && dm_cast->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_cast_bum || dm_cast_bum->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_AllCast (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (dm_cast && dm_cast->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_DMHasCast (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (level.total_monsters > 0);\n'
            '}\n\n'
            'static __inline qboolean KPX_ValidCharIndex (const edict_t *e)\n'
            '{\n'
            '\treturn (e && e->inuse && e->character_index >= 0 && e->character_index < MAX_CHARACTERS &&\n'
            '\t\tlevel.characters[e->character_index] == e);\n'
            '}\n',
            'g_local.h dm helpers',
        )
    if 'kpx_dm_spectator' not in text:
        text = replace_once(
            text,
            '\tint\t\t\t\t\tkpx_weapon_fire_lock[16];\n};',
            '\tint\t\t\t\t\tkpx_weapon_fire_lock[16];\n'
            '\t/* KPX FFA deathmatch spectator state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tqboolean\t\t\tkpx_dm_spectator;\n'
            '\tint\t\t\t\t\tkpx_spec_switch_frame;\n'
            '\t/* KPX modern MP trigger_push locked-trajectory state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tint\t\t\t\t\tkpx_jumppad;\n};',
            'g_local.h gclient_s dm_spectator upgrade',
        )
    if 'KPX_EnterDMSpectator' not in text:
        text = replace_once(
            text,
            'static __inline qboolean KPX_ValidCharIndex (const edict_t *e)\n'
            '{\n'
            '\treturn (e && e->inuse && e->character_index >= 0 && e->character_index < MAX_CHARACTERS &&\n'
            '\t\tlevel.characters[e->character_index] == e);\n'
            '}\n',
            'static __inline qboolean KPX_ValidCharIndex (const edict_t *e)\n'
            '{\n'
            '\treturn (e && e->inuse && e->character_index >= 0 && e->character_index < MAX_CHARACTERS &&\n'
            '\t\tlevel.characters[e->character_index] == e);\n'
            '}\n\n'
            'void KPX_EnterDMSpectator (edict_t *self, qboolean send_logout);\n'
            'void KPX_LeaveDMSpectator (edict_t *self);\n',
            'g_local.h dm spectator decls',
        )
    if 'kpx_jumppad' not in text:
        text = replace_once(
            text,
            '\tint\t\t\t\t\tkpx_spec_switch_frame;\n};',
            '\tint\t\t\t\t\tkpx_spec_switch_frame;\n'
            '\t/* KPX modern MP trigger_push locked-trajectory state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tint\t\t\t\t\tkpx_jumppad;\n};',
            'g_local.h gclient_s kpx_jumppad upgrade',
        )
    if 'KPX_AllowDM_JumppadLock' not in text:
        text = replace_once(
            text,
            'extern\tcvar_t\t*dm_cast;\n',
            'extern\tcvar_t\t*dm_cast;\n'
            'extern\tcvar_t\t*dm_jumppad_lock;\n'
            'extern\tcvar_t\t*dm_props;\n'
            'extern\tcvar_t\t*dm_modern_entities;\n'
            'extern\tcvar_t\t*kpx_props_cvar;\n',
            'g_local.h modern mp cvars',
        )
        text = replace_once(
            text,
            '#define MOD_SAFECAMPER\t\t\t48\n',
            '#define MOD_SAFECAMPER\t\t\t48\n'
            '#define MOD_ELECTRIC\t\t\t49\n',
            'g_local.h MOD_ELECTRIC',
        )
        text = replace_once(
            text,
            'void KPX_LeaveDMSpectator (edict_t *self);\n',
            'void KPX_LeaveDMSpectator (edict_t *self);\n\n'
            'static __inline qboolean KPX_AllowDM_JumppadLock (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_jumppad_lock || dm_jumppad_lock->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_Props (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn ((!dm_props || dm_props->value != 0.0f) && (!kpx_props_cvar || kpx_props_cvar->value != 0.0f));\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_ModernEntities (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_modern_entities || dm_modern_entities->value != 0.0f);\n'
            '}\n',
            'g_local.h modern mp helpers',
        )
    if 'KPX_RF2_ARMOR_HEAD_SHIFT' not in text:
        text = replace_once(
            text,
            '\tint\t\t\t\t\tkpx_jumppad;\n};',
            '\tint\t\t\t\t\tkpx_jumppad;\n'
            '\t/* KPX General + Bagman per-client state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tqboolean\t\t\tkpx_pnas;\n'
            '\tqboolean\t\t\tkpx_manual_pistol;\n'
            '\tedict_t\t\t\t\t*kpx_last_spawn;\n'
            '\tvec3_t\t\t\t\tkpx_last_death_origin;\n'
            '\tqboolean\t\t\tkpx_has_death_origin;\n'
            '\tfloat\t\t\t\tkpx_fall_min_vz;\n'
            '\tqboolean\t\t\tkpx_fall_was_airborne;\n'
            '\tint\t\t\t\t\tkpx_bag_source_team;\n'
            '\tqboolean\t\t\tkpx_in_cutscene;\n'
            '\tvec3_t\t\t\t\tkpx_cs_oldpos;\n'
            '\tvec3_t\t\t\t\tkpx_cs_oldang;\n'
            '\tfloat\t\t\t\tkpx_cs_oldfov;\n'
            '\tint\t\t\t\t\tkpx_cs_oldsolid;\n'
            '\tint\t\t\t\t\tkpx_cs_oldmovetype;\n'
            '\tint\t\t\t\t\tkpx_cs_oldtakedamage;\n'
            '\t/* KPX_GP_FIELDS_WEAPONS */\n'
            '\t/* KPX_GP_FIELDS_PLAYER */\n'
            '\t/* KPX_GP_FIELDS_BAGMAN */\n};',
            'g_local.h gclient_s kpx gameplay fields',
        )
        text = replace_once(
            text,
            'extern\tcvar_t\t*kpx_props_cvar;\n',
            'extern\tcvar_t\t*kpx_props_cvar;\n'
            '/* KPX General + Bagman gameplay cvars */\n'
            'extern\tcvar_t\t*sv_no_weapon_rng;\n'
            'extern\tcvar_t\t*sv_melee_balance;\n'
            '#ifdef KPX_ENABLE_VISUAL_ARMOR\n'
            'extern\tcvar_t\t*sv_visual_armor;\n'
            '#endif\n'
            'extern\tcvar_t\t*sv_killer_armor;\n'
            'extern\tcvar_t\t*sv_killer_health;\n'
            'extern\tcvar_t\t*sv_respawn_time;\n'
            'extern\tcvar_t\t*sv_item_timers;\n'
            'extern\tcvar_t\t*sv_respawn_armor;\n'
            'extern\tcvar_t\t*sv_respawn_health;\n'
            'extern\tcvar_t\t*sv_respawn_mods;\n'
            'extern\tcvar_t\t*sv_respawn_weapons;\n'
            'extern\tcvar_t\t*sv_respawn_ammo;\n'
            'extern\tcvar_t\t*sv_respawn_powerups;\n'
            'extern\tcvar_t\t*sv_activate_range;\n'
            'extern\tcvar_t\t*sv_melee_cone;\n'
            'extern\tcvar_t\t*sv_flame_hit;\n'
            'extern\tcvar_t\t*sv_magmod_drop_invuln;\n'
            'extern\tcvar_t\t*sv_persist_pistol_mods;\n'
            'extern\tcvar_t\t*g_props_model;\n'
            'extern\tcvar_t\t*g_entity_scale;\n'
            'extern\tcvar_t\t*sv_allow_dm_entities;\n'
            'extern\tcvar_t\t*g_unrestricted_keys;\n'
            'extern\tcvar_t\t*g_rat_no_damage;\n'
            'extern\tcvar_t\t*sv_dm_cutscenes;\n'
            'extern\tcvar_t\t*sv_dm_spawn_fix;\n'
            'extern\tcvar_t\t*cl_taunt_anim_fix;\n'
            'extern\tcvar_t\t*sv_fall_impact;\n'
            'extern\tcvar_t\t*bm_cash_transfer;\n'
            'extern\tcvar_t\t*bm_cash_models;\n'
            'extern\tcvar_t\t*bm_team_grenades;\n'
            'extern\tcvar_t\t*bm_cash_particles;\n'
            'extern\tcvar_t\t*bm_bag_return_near;\n'
            'extern\tcvar_t\t*bm_bag_return_auto;\n'
            'extern\tcvar_t\t*cl_bm_winner;\n'
            'extern\tcvar_t\t*bm_team_softcoll;\n'
            'extern\tcvar_t\t*sv_team_outline;\n'
            'extern\tfloat\tkpx_map_respawn_time;\n'
            'extern\tchar\tkpx_map_music[MAX_QPATH];\n'
            'extern\tedict_t\t*kpx_active_cutscene_ctrl;\n'
            'extern\tedict_t\t*kpx_active_cutscene_cam;\n\n'
            '#ifndef KPX_RF2_ARMOR_HEAD_SHIFT\n'
            '#define KPX_RF2_RELOADING\t\t(1 << 16)\n'
            '#define KPX_RF2_ARMOR_HEAD_SHIFT\t17\n'
            '#define KPX_RF2_ARMOR_BODY_SHIFT\t20\n'
            '#define KPX_RF2_ARMOR_LEGS_SHIFT\t23\n'
            '#define KPX_RF2_ARMOR_MASK\t\t7\n'
            '#define KPX_RF2_TEAM1\t\t\t(1 << 26)\n'
            '#define KPX_RF2_TEAM2\t\t\t(1 << 27)\n'
            '#define KPX_RF2_CASH_TIER_SHIFT\t\t28\n'
            '#define KPX_RF2_CASH_TIER_MASK\t\t7\n'
            '#define KPX_RF2_SCALE_NO_ZOFF\t\t((int)0x80000000u)\n'
            '#define KPX_SPLASH_ARMOR\t\t8\n'
            '#endif\n\n'
            'void KPX_ResetLevelState (void);\n'
            'void KPX_OnEntityFreed (edict_t *ed);\n'
            'void KPX_SendPatchCmdOne (edict_t *ent, const char *cmd);\n'
            'void KPX_SendPatchCmdAll (const char *cmd);\n'
            'void KPX_ItemTimerStart (edict_t *ent, float delay, int cat);\n'
            'void KPX_ItemTimerClear (edict_t *ent);\n'
            'void KPX_RecordEntityScale (edict_t *ent, float scale);\n'
            'void KPX_SetLastBmWin (const char *cmd);\n'
            'void KPX_SyncClientState (edict_t *ent);\n'
            'void KPX_EmitArmorHit (edict_t *targ, vec3_t point, vec3_t normal, int damage);\n'
            'char *KPX_CashItemName (int amount, qboolean is_bag);\n'
            'int KPX_ItemCategory (const edict_t *ent);\n'
            'float KPX_ItemRespawnDelay (const edict_t *ent, float default_delay);\n'
            'void KPX_SetupStolenBag (edict_t *bag, int src_team);\n'
            'void KPX_EmitBagmanWinner (void);\n'
            '/* KPX_GP_DECLS_WEAPONS */\n'
            '/* KPX_GP_DECLS_PLAYER */\n'
            '/* KPX_GP_DECLS_BAGMAN */\n',
            'g_local.h kpx gameplay cvars and decls',
        )
        text = replace_once(
            text,
            'static __inline qboolean KPX_AllowDM_Lightramp (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_lightramp || dm_lightramp->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_BumSit (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (dm_cast && dm_cast->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_cast_bum || dm_cast_bum->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_AllCast (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn (dm_cast && dm_cast->value != 0.0f);\n'
            '}\n',
            'static __inline qboolean KPX_AllowDM_Lightramp (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (sv_allow_dm_entities && sv_allow_dm_entities->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_lightramp || dm_lightramp->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_BumSit (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (sv_allow_dm_entities && sv_allow_dm_entities->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\tif (dm_cast && dm_cast->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\treturn (!dm_cast_bum || dm_cast_bum->value != 0.0f);\n'
            '}\n\n'
            'static __inline qboolean KPX_AllowDM_AllCast (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (sv_allow_dm_entities && sv_allow_dm_entities->value != 0.0f)\n'
            '\t\treturn true;\n'
            '\treturn (dm_cast && dm_cast->value != 0.0f);\n'
            '}\n',
            'g_local.h sv_allow_dm_entities lightramp/cast',
        )
        text = replace_once(
            text,
            'static __inline qboolean KPX_AllowDM_Props (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\treturn ((!dm_props || dm_props->value != 0.0f) && (!kpx_props_cvar || kpx_props_cvar->value != 0.0f));\n'
            '}\n',
            'static __inline qboolean KPX_AllowDM_Props (void)\n'
            '{\n'
            '\tif (!deathmatch || !deathmatch->value)\n'
            '\t\treturn true;\n'
            '\tif (sv_allow_dm_entities && sv_allow_dm_entities->value != 0.0f)\n'
            '\t\treturn (!kpx_props_cvar || kpx_props_cvar->value != 0.0f);\n'
            '\treturn ((!dm_props || dm_props->value != 0.0f) && (!kpx_props_cvar || kpx_props_cvar->value != 0.0f));\n'
            '}\n',
            'g_local.h sv_allow_dm_entities props',
        )
    if 'sv_reload_cancel' not in text:
        text = replace_once(
            text,
            'extern\tcvar_t\t*g_weapon_cancel;\n',
            'extern\tcvar_t\t*g_weapon_cancel;\nextern\tcvar_t\t*sv_reload_cancel;\n',
            'g_local.h sv_reload_cancel',
        )
    if 'sv_stealth_doors' not in text:
        text = replace_once(
            text,
            'extern\tcvar_t\t*sv_activate_range;\n',
            'extern\tcvar_t\t*sv_activate_range;\nextern\tcvar_t\t*sv_stealth_doors;\nextern\tcvar_t\t*sv_pull_doors;\n',
            'g_local.h sv_stealth_doors/sv_pull_doors',
        )
    if 'sv_auto_balance' not in text:
        text = replace_once(
            text,
            'extern\tcvar_t\t*sv_pull_doors;\n',
            'extern\tcvar_t\t*sv_pull_doors;\n'
            'extern\tcvar_t\t*sv_auto_balance;\n'
            'void KPX_StockBal_Init (void);\n'
            'void KPX_StockBal_OnDisconnect (edict_t *ent);\n'
            'void KPX_StockBal_NoteDeath (edict_t *ent);\n'
            'void KPX_StockBal_NoteCash (edict_t *ent, int deposited, int stolen);\n'
            'void KPX_StockBal_OnMatchEnd (void);\n'
            'void KPX_StockBal_BetweenMatches (void);\n'
            'int KPX_StockBal_PickJoinTeam (edict_t *self);\n',
            'g_local.h sv_auto_balance',
        )
    if 'ACTIVATE_STEALTH_OPEN' not in text:
        text = replace_once(
            text,
            '\t/* KPX_GP_FIELDS_BAGMAN */\n};',
            '\t/* KPX_GP_FIELDS_BAGMAN */\n'
            '\t/* KPX stealth/pull door & client capability state (past KP_RETAIL_GCLIENT_SIZE) */\n'
            '\tedict_t\t\t\t\t*kpx_door_hold_ent;\n'
            '\tfloat\t\t\t\t\tkpx_door_hold_start;\n'
            '\tqboolean\t\t\t\tkpx_client;\n'
            '\tqboolean\t\t\t\tkpx_seen_btn_activate;\n'
            '\tqboolean\t\t\t\tkpx_activate_held;\n'
            '\tint\t\t\t\t\t\tkpx_last_forwardmove;\n};',
            'g_local.h gclient_s door fields',
        )
        text = replace_once(
            text,
            '#define\tACTIVATE_AND_OPEN 2\n',
            '#define\tACTIVATE_AND_OPEN 2\n'
            '#define ACTIVATE_PULL_OPEN 4\n'
            '#define ACTIVATE_PULLED_THIS_SWING 8\n'
            '#define ACTIVATE_STEALTH_OPEN 16\n\n'
            'void KPX_UpdateDoorHold (edict_t *ent);\n'
            'void KPX_ClearDoorHold (edict_t *ent);\n'
            'void KPX_DoorNoteClientThink (edict_t *ent);\n'
            'void KPX_DoorClearOpener (edict_t *ent);\n',
            'g_local.h ACTIVATE_PULL_OPEN/STEALTH',
        )
    return text


def patch_voice_h(text):
    if 'KPX_DEFAULT_MAX_SOUNDS' in text:
        return text
    return replace_once(
        text,
        'voice_table_t *precached_voices[MAX_SOUNDS];',
        '#ifdef KPX_DEFAULT_MAX_SOUNDS\n'
        'voice_table_t *precached_voices[KPX_DEFAULT_MAX_SOUNDS];\n'
        '#else\n'
        'voice_table_t *precached_voices[MAX_SOUNDS];\n'
        '#endif',
        'voice.h precached_voices',
    )


def patch_g_main_c(text):
    if 'GetGameAPIEx' not in text:
        text = replace_once(
            text,
            'game_export_t\tglobals;\nspawn_temp_t\tst;\n',
            'game_export_ex_t\tglobals_ex;\nspawn_temp_t\tst;\n\n'
            'qboolean\t\tkpx_active = false;\n'
            'kpx_game_limits_t\tkpx_limits;\n'
            'void\t\t\t(*kpx_PmoveEx) (pmove_t *pmove, int origin32[3], int velocity32[3]) = NULL;\n'
            'int\t\t\t\tkpx_num_flares = 0;\n'
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n'
            'cvar_t\t\t\t*sv_reload_cancel = NULL;\n',
            'g_main.c globals_ex',
        )
        text = replace_once(
            text,
            'object_bounds_t\t*g_objbnds[MAX_OBJECT_BOUNDS];',
            'object_bounds_t\t*g_objbnds[KPX_DEFAULT_MAX_OBJECT_BOUNDS];',
            'g_main.c g_objbnds',
        )
        text = replace_once(
            text,
            '/*\n=================\nGetGameAPI\n',
            'static void KPX_InitStockLimits (void)\n'
            '{\n'
            '\tkpx_limits.max_edicts = MAX_EDICTS;\n'
            '\tkpx_limits.max_models = MAX_MODELS;\n'
            '\tkpx_limits.max_sounds = MAX_SOUNDS;\n'
            '\tkpx_limits.max_images = MAX_IMAGES;\n'
            '\tkpx_limits.max_lightflares = MAX_LIGHTFLARES;\n'
            '\tkpx_limits.max_juniors = MAX_JUNIOR_STRINGS;\n'
            '\tkpx_limits.max_clients = MAX_CLIENTS;\n'
            '\tkpx_limits.max_object_bounds = MAX_OBJECT_BOUNDS;\n'
            '\tkpx_limits.coord_bits = 16;\n'
            '\tkpx_limits.cs_models = CS_MODELS;\n'
            '\tkpx_limits.cs_sounds = CS_SOUNDS;\n'
            '\tkpx_limits.cs_images = CS_IMAGES;\n'
            '\tkpx_limits.cs_modelskins = CS_MODELSKINS;\n'
            '\tkpx_limits.cs_lights = CS_LIGHTS;\n'
            '\tkpx_limits.cs_items = CS_ITEMS;\n'
            '\tkpx_limits.cs_playerskins = CS_PLAYERSKINS;\n'
            '\tkpx_limits.cs_lightflares = CS_LIGHTFLARES;\n'
            '\tkpx_limits.cs_juniors = CS_JUNIORS;\n'
            '\tkpx_limits.cs_general = CS_GENERAL;\n'
            '\tkpx_limits.max_configstrings = MAX_CONFIGSTRINGS;\n'
            '}\n\n'
            'static void KPX_SetLevelMode (qboolean active, const kpx_game_limits_t *limits)\n'
            '{\n'
            '\tif (active && limits)\n'
            '\t{\n'
            '\t\tkpx_limits = *limits;\n'
            '\t\tkpx_active = true;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tKPX_InitStockLimits ();\n'
            '\t\tkpx_active = false;\n'
            '\t}\n'
            '}\n\n'
            '/*\n=================\nGetGameAPI\n',
            'g_main.c KPX_InitStockLimits',
        )
        text = replace_once(
            text,
            'game_export_t *GetGameAPI (game_import_t *import)\n{\n\tgi = *import;\n',
            'game_export_t *GetGameAPI (game_import_t *import)\n{\n\tgi = *import;\n\n'
            '\tKPX_InitStockLimits ();\n'
            '\tkpx_active = false;\n'
            '\tkpx_PmoveEx = NULL;\n',
            'g_main.c GetGameAPI init',
        )
        text = replace_once(
            text,
            '\tglobals.GetNumJuniors = GetNumJuniors;\n\n\treturn &globals;\n}\n',
            '\tglobals.GetNumJuniors = GetNumJuniors;\n\n\treturn &globals;\n}\n\n'
            'game_export_ex_t *GetGameAPIEx (game_import_ex_t *import_ex)\n'
            '{\n'
            '\tif (!import_ex || import_ex->apiversion != GAME_API_VERSION_KPX ||\n'
            '\t\timport_ex->struct_size < (int)offsetof(game_import_ex_t, BeginFireScope))\n'
            '\t\treturn NULL;\n\n'
            '\tGetGameAPI (&import_ex->base);\n\n'
            '\tkpx_limits = import_ex->limits;\n'
            '\tkpx_active = true;\n'
            '\tkpx_PmoveEx = import_ex->PmoveEx;\n\n'
            '\tglobals_ex.apiversion = GAME_API_VERSION_KPX;\n'
            '\tglobals_ex.struct_size = (int)sizeof(game_export_ex_t);\n'
            '\tglobals_ex.kpx_flags = GMF_KPX_LIMITS | GMF_KPX_COORD32;\n'
            '\tglobals_ex.client_pmove_ex_offset = (int)offsetof(gclient_t, kpx_pmove);\n'
            '\tglobals_ex.SetLevelMode = KPX_SetLevelMode;\n\n'
            '\treturn &globals_ex;\n'
            '}\n',
            'g_main.c GetGameAPIEx',
        )
    if 'KPX_SetLevelMode' not in text:
        text = replace_once(
            text,
            '\tkpx_limits.max_configstrings = MAX_CONFIGSTRINGS;\n}\n\n',
            '\tkpx_limits.max_configstrings = MAX_CONFIGSTRINGS;\n}\n\n'
            'static void KPX_SetLevelMode (qboolean active, const kpx_game_limits_t *limits)\n'
            '{\n'
            '\tif (active && limits)\n'
            '\t{\n'
            '\t\tkpx_limits = *limits;\n'
            '\t\tkpx_active = true;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tKPX_InitStockLimits ();\n'
            '\t\tkpx_active = false;\n'
            '\t}\n'
            '}\n\n',
            'g_main.c KPX_SetLevelMode upgrade',
        )
        text = replace_once(
            text,
            '\tglobals_ex.client_pmove_ex_offset = (int)offsetof(gclient_t, kpx_pmove);\n\n\treturn &globals_ex;\n',
            '\tglobals_ex.client_pmove_ex_offset = (int)offsetof(gclient_t, kpx_pmove);\n'
            '\tglobals_ex.SetLevelMode = KPX_SetLevelMode;\n\n\treturn &globals_ex;\n',
            'g_main.c SetLevelMode hook upgrade',
        )
    if 'g_weapon_cancel' not in text:
        text = replace_once(
            text,
            'int\t\t\t\tkpx_num_flares = 0;\n',
            'int\t\t\t\tkpx_num_flares = 0;\n'
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n',
            'g_main.c g_weapon_cancel upgrade',
        )
    if 'dm_lightramp' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n',
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n'
            'cvar_t\t\t\t*dm_lightramp = NULL;\n'
            'cvar_t\t\t\t*dm_cast_bum = NULL;\n'
            'cvar_t\t\t\t*dm_cast = NULL;\n',
            'g_main.c dm_lightramp/dm_cast',
        )
        text = replace_once(
            text,
            '\t// do character sighting/memory stuff\n'
            '\tif ((maxclients->value > 1) && !(deathmatch->value))\n'
            '\t{\t// coop server, do more checking here\n\n'
            '\t\tif (dedicated->value)\n'
            '\t\t\tAI_UpdateCharacterMemories( 256 );\n\n'
            '\t}\n',
            '\t// do character sighting/memory stuff\n'
            '\tif ((maxclients->value > 1) && !(deathmatch->value))\n'
            '\t{\t// coop server, do more checking here\n\n'
            '\t\tif (dedicated->value)\n'
            '\t\t\tAI_UpdateCharacterMemories( 256 );\n\n'
            '\t}\n'
            '\telse if (deathmatch->value && level.total_monsters > 0)\n'
            '\t{\n'
            '\t\tAI_UpdateCharacterMemories( 128 );\n'
            '\t}\n',
            'g_main.c G_RunFrame DM AI memories',
        )
        text = replace_once(
            text,
            '\t\t\t\t\tif (!deathmatch->value && (ent->health > 0) && ent->cast_info.catch_fire)\n',
            '\t\t\t\t\tif ((!deathmatch->value || (ent->svflags & SVF_MONSTER)) && (ent->health > 0) && ent->cast_info.catch_fire)\n',
            'g_main.c G_RunFrame DM cast catch_fire',
        )
    if 'dm_jumppad_lock' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*dm_cast = NULL;\n',
            'cvar_t\t\t\t*dm_cast = NULL;\n'
            'cvar_t\t\t\t*dm_jumppad_lock = NULL;\n'
            'cvar_t\t\t\t*dm_props = NULL;\n'
            'cvar_t\t\t\t*dm_modern_entities = NULL;\n'
            'cvar_t\t\t\t*kpx_props_cvar = NULL;\n',
            'g_main.c modern mp cvars',
        )
    if 'sv_no_weapon_rng' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*kpx_props_cvar = NULL;\n',
            'cvar_t\t\t\t*kpx_props_cvar = NULL;\n'
            'cvar_t\t\t\t*sv_no_weapon_rng = NULL;\n'
            'cvar_t\t\t\t*sv_melee_balance = NULL;\n'
            '#ifdef KPX_ENABLE_VISUAL_ARMOR\n'
            'cvar_t\t\t\t*sv_visual_armor = NULL;\n'
            '#endif\n'
            'cvar_t\t\t\t*sv_killer_armor = NULL;\n'
            'cvar_t\t\t\t*sv_killer_health = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_time = NULL;\n'
            'cvar_t\t\t\t*sv_item_timers = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_armor = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_health = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_mods = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_weapons = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_ammo = NULL;\n'
            'cvar_t\t\t\t*sv_respawn_powerups = NULL;\n'
            'cvar_t\t\t\t*sv_activate_range = NULL;\n'
            'cvar_t\t\t\t*sv_melee_cone = NULL;\n'
            'cvar_t\t\t\t*sv_flame_hit = NULL;\n'
            'cvar_t\t\t\t*sv_magmod_drop_invuln = NULL;\n'
            'cvar_t\t\t\t*sv_persist_pistol_mods = NULL;\n'
            'cvar_t\t\t\t*g_props_model = NULL;\n'
            'cvar_t\t\t\t*g_entity_scale = NULL;\n'
            'cvar_t\t\t\t*sv_allow_dm_entities = NULL;\n'
            'cvar_t\t\t\t*g_unrestricted_keys = NULL;\n'
            'cvar_t\t\t\t*g_rat_no_damage = NULL;\n'
            'cvar_t\t\t\t*sv_dm_cutscenes = NULL;\n'
            'cvar_t\t\t\t*sv_dm_spawn_fix = NULL;\n'
            'cvar_t\t\t\t*cl_taunt_anim_fix = NULL;\n'
            'cvar_t\t\t\t*sv_fall_impact = NULL;\n'
            'cvar_t\t\t\t*bm_cash_transfer = NULL;\n'
            'cvar_t\t\t\t*bm_cash_models = NULL;\n'
            'cvar_t\t\t\t*bm_team_grenades = NULL;\n'
            'cvar_t\t\t\t*bm_cash_particles = NULL;\n'
            'cvar_t\t\t\t*bm_bag_return_near = NULL;\n'
            'cvar_t\t\t\t*bm_bag_return_auto = NULL;\n'
            'cvar_t\t\t\t*cl_bm_winner = NULL;\n'
            'cvar_t\t\t\t*bm_team_softcoll = NULL;\n'
            'cvar_t\t\t\t*sv_team_outline = NULL;\n'
            'float\t\t\tkpx_map_respawn_time = 0.0f;\n'
            'char\t\t\tkpx_map_music[MAX_QPATH];\n'
            'edict_t\t\t\t*kpx_active_cutscene_ctrl = NULL;\n'
            'edict_t\t\t\t*kpx_active_cutscene_cam = NULL;\n',
            'g_main.c kpx gameplay cvars',
        )
        text = text + (
            '\n/* === KPX General + Bagman Level Helpers === */\n'
            'typedef struct {\n'
            '\tqboolean\tactive;\n'
            '\tint\t\t\tentnum;\n'
            '\tvec3_t\t\torigin;\n'
            '\tfloat\t\tend_time;\n'
            '\tint\t\t\tcat;\n'
            '\tchar\t\ticon[32];\n'
            '} kpx_item_timer_t;\n\n'
            'typedef struct {\n'
            '\tqboolean\tactive;\n'
            '\tint\t\t\tentnum;\n'
            '\tfloat\t\tscale;\n'
            '} kpx_escale_rec_t;\n\n'
            '#define KPX_MAX_ITEM_TIMERS 256\n'
            '#define KPX_MAX_ESCALES 512\n'
            'static kpx_item_timer_t kpx_item_timers[KPX_MAX_ITEM_TIMERS];\n'
            'static kpx_escale_rec_t kpx_escales[KPX_MAX_ESCALES];\n'
            'static char kpx_last_bmwin[256];\n\n'
            'void KPX_ResetLevelState (void)\n'
            '{\n'
            '\tkpx_map_respawn_time = 0.0f;\n'
            '\tkpx_map_music[0] = 0;\n'
            '\tkpx_active_cutscene_ctrl = NULL;\n'
            '\tkpx_active_cutscene_cam = NULL;\n'
            '\tmemset (kpx_item_timers, 0, sizeof(kpx_item_timers));\n'
            '\tmemset (kpx_escales, 0, sizeof(kpx_escales));\n'
            '\tkpx_last_bmwin[0] = 0;\n'
            '}\n\n'
            'void KPX_SendPatchCmdOne (edict_t *ent, const char *cmd)\n'
            '{\n'
            '\tif (!ent || !ent->inuse || !ent->client || !cmd || !cmd[0])\n'
            '\t\treturn;\n'
            '\tgi.WriteByte (svc_stufftext);\n'
            '\tgi.WriteString ((char *)cmd);\n'
            '\tgi.unicast (ent, true);\n'
            '}\n\n'
            'void KPX_SendPatchCmdAll (const char *cmd)\n'
            '{\n'
            '\tint i;\n'
            '\tif (!cmd || !cmd[0])\n'
            '\t\treturn;\n'
            '\tfor (i = 0; i < game.maxclients; i++)\n'
            '\t{\n'
            '\t\tedict_t *cl_ent = g_edicts + 1 + i;\n'
            '\t\tif (!cl_ent->inuse || !cl_ent->client)\n'
            '\t\t\tcontinue;\n'
            '\t\tKPX_SendPatchCmdOne (cl_ent, cmd);\n'
            '\t}\n'
            '}\n\n'
            'static void KPX_ItemIconBasename (edict_t *ent, char *out, size_t out_sz)\n'
            '{\n'
            '\tconst char *src = NULL;\n'
            '\tsize_t n = 0;\n'
            '\tif (!out || out_sz == 0)\n'
            '\t\treturn;\n'
            '\tout[0] = 0;\n'
            '\tif (!ent)\n'
            '\t\treturn;\n'
            '\tif (ent->classname)\n'
            '\t{\n'
            '\t\tif (!Q_stricmp (ent->classname, "item_pistol_mods_rof"))\n'
            '\t\t\tsrc = "h_pistol_rof";\n'
            '\t\telse if (!Q_stricmp (ent->classname, "item_pistol_mods_reload"))\n'
            '\t\t\tsrc = "h_pistol_rl";\n'
            '\t\telse if (!Q_stricmp (ent->classname, "item_pistol_mods_damage"))\n'
            '\t\t\tsrc = "h_pistol_mag";\n'
            '\t\telse if (!Q_stricmp (ent->classname, "item_hmg_cooling"))\n'
            '\t\t\tsrc = "h_heavymachinegun_cooling";\n'
            '\t}\n'
            '\tif (!src && ent->item && ent->item->icon && ent->item->icon[0])\n'
            '\t\tsrc = ent->item->icon;\n'
            '\tif (!src)\n'
            '\t\treturn;\n'
            '\twhile (*src == \'/\' || *src == \'\\\\\')\n'
            '\t\tsrc++;\n'
            '\tif (!Q_strncasecmp (src, "pics/", 5) || !Q_strncasecmp (src, "pics\\\\", 5))\n'
            '\t\tsrc += 5;\n'
            '\twhile (*src && *src != \' \' && *src != \'\\t\' && *src != \'\\r\' && *src != \'\\n\' && n + 1 < out_sz)\n'
            '\t{\n'
            '\t\tchar c = *src++;\n'
            '\t\tif (c >= \'A\' && c <= \'Z\')\n'
            '\t\t\tc = (char)(c - \'A\' + \'a\');\n'
            '\t\tif (c == \'\\\\\')\n'
            '\t\t\tc = \'/\';\n'
            '\t\tout[n++] = c;\n'
            '\t}\n'
            '\tout[n] = 0;\n'
            '\tif (n > 4 && (!Q_stricmp (out + n - 4, ".tga") || !Q_stricmp (out + n - 4, ".pcx")))\n'
            '\t\tout[n - 4] = 0;\n'
            '}\n\n'
            'void KPX_ItemTimerStart (edict_t *ent, float delay, int cat)\n'
            '{\n'
            '\tint i, slot = -1, entnum, dur_ms;\n'
            '\tchar cmd[160];\n'
            '\tchar icon[32];\n'
            '\tif (!ent || delay <= 0.0f)\n'
            '\t\treturn;\n'
            '\tKPX_ItemIconBasename (ent, icon, sizeof(icon));\n'
            '\tentnum = (int)(ent - g_edicts);\n'
            '\tfor (i = 0; i < KPX_MAX_ITEM_TIMERS; i++)\n'
            '\t{\n'
            '\t\tif (kpx_item_timers[i].active && kpx_item_timers[i].entnum == entnum)\n'
            '\t\t{\n'
            '\t\t\tslot = i;\n'
            '\t\t\tbreak;\n'
            '\t\t}\n'
            '\t\tif (slot < 0 && !kpx_item_timers[i].active)\n'
            '\t\t\tslot = i;\n'
            '\t}\n'
            '\tif (slot >= 0)\n'
            '\t{\n'
            '\t\tkpx_item_timers[slot].active = true;\n'
            '\t\tkpx_item_timers[slot].entnum = entnum;\n'
            '\t\tVectorCopy (ent->s.origin, kpx_item_timers[slot].origin);\n'
            '\t\tkpx_item_timers[slot].end_time = level.time + delay;\n'
            '\t\tkpx_item_timers[slot].cat = cat;\n'
            '\t\tstrncpy (kpx_item_timers[slot].icon, icon, sizeof(kpx_item_timers[slot].icon) - 1);\n'
            '\t\tkpx_item_timers[slot].icon[sizeof(kpx_item_timers[slot].icon) - 1] = 0;\n'
            '\t}\n'
            '\tdur_ms = (int)(delay * 1000.0f + 0.5f);\n'
            '\tif (dur_ms < 50)\n'
            '\t\tdur_ms = 50;\n'
            '\tif (icon[0])\n'
            '\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp itm %i %.1f %.1f %.1f %i %i %s\\n",\n'
            '\t\t\tentnum, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2], dur_ms, cat, icon);\n'
            '\telse\n'
            '\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp itm %i %.1f %.1f %.1f %i %i\\n",\n'
            '\t\t\tentnum, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2], dur_ms, cat);\n'
            '\tKPX_SendPatchCmdAll (cmd);\n'
            '}\n\n'
            'void KPX_ItemTimerClear (edict_t *ent)\n'
            '{\n'
            '\tint i, entnum;\n'
            '\tchar cmd[64];\n'
            '\tqboolean had = false;\n'
            '\tif (!ent)\n'
            '\t\treturn;\n'
            '\tentnum = (int)(ent - g_edicts);\n'
            '\tfor (i = 0; i < KPX_MAX_ITEM_TIMERS; i++)\n'
            '\t{\n'
            '\t\tif (kpx_item_timers[i].active && kpx_item_timers[i].entnum == entnum)\n'
            '\t\t{\n'
            '\t\t\tkpx_item_timers[i].active = false;\n'
            '\t\t\thad = true;\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (had)\n'
            '\t{\n'
            '\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp itmc %i\\n", entnum);\n'
            '\t\tKPX_SendPatchCmdAll (cmd);\n'
            '\t}\n'
            '}\n\n'
            'void KPX_RecordEntityScale (edict_t *ent, float scale)\n'
            '{\n'
            '\tint i, slot = -1, entnum;\n'
            '\tchar cmd[64];\n'
            '\tif (!ent)\n'
            '\t\treturn;\n'
            '\tentnum = (int)(ent - g_edicts);\n'
            '\tfor (i = 0; i < KPX_MAX_ESCALES; i++)\n'
            '\t{\n'
            '\t\tif (kpx_escales[i].active && kpx_escales[i].entnum == entnum)\n'
            '\t\t{\n'
            '\t\t\tslot = i;\n'
            '\t\t\tbreak;\n'
            '\t\t}\n'
            '\t\tif (slot < 0 && !kpx_escales[i].active)\n'
            '\t\t\tslot = i;\n'
            '\t}\n'
            '\tif (slot >= 0)\n'
            '\t{\n'
            '\t\tkpx_escales[slot].active = true;\n'
            '\t\tkpx_escales[slot].entnum = entnum;\n'
            '\t\tkpx_escales[slot].scale = scale;\n'
            '\t}\n'
            '\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp escale %i %.4f\\n", entnum, scale);\n'
            '\tKPX_SendPatchCmdAll (cmd);\n'
            '}\n\n'
            'void KPX_OnEntityFreed (edict_t *ed)\n'
            '{\n'
            '\tint i, entnum;\n'
            '\tif (!ed || !g_edicts)\n'
            '\t\treturn;\n'
            '\tentnum = (int)(ed - g_edicts);\n'
            '\tKPX_ItemTimerClear (ed);\n'
            '\tfor (i = 0; i < KPX_MAX_ESCALES; i++)\n'
            '\t{\n'
            '\t\tif (kpx_escales[i].active && kpx_escales[i].entnum == entnum)\n'
            '\t\t\tkpx_escales[i].active = false;\n'
            '\t}\n'
            '}\n\n'
            'void KPX_SetLastBmWin (const char *cmd)\n'
            '{\n'
            '\tif (!cmd)\n'
            '\t{\n'
            '\t\tkpx_last_bmwin[0] = 0;\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tstrncpy (kpx_last_bmwin, cmd, sizeof(kpx_last_bmwin) - 1);\n'
            '\tkpx_last_bmwin[sizeof(kpx_last_bmwin) - 1] = 0;\n'
            '}\n\n'
            'void KPX_SyncClientState (edict_t *ent)\n'
            '{\n'
            '\tint i;\n'
            '\tchar cmd[128];\n'
            '\tif (!ent || !ent->inuse || !ent->client)\n'
            '\t\treturn;\n'
            '\tif (deathmatch->value && sv_item_timers && sv_item_timers->value)\n'
            '\t{\n'
            '\t\tfor (i = 0; i < KPX_MAX_ITEM_TIMERS; i++)\n'
            '\t\t{\n'
            '\t\t\tint rem_ms;\n'
            '\t\t\tif (!kpx_item_timers[i].active)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\trem_ms = (int)((kpx_item_timers[i].end_time - level.time) * 1000.0f + 0.5f);\n'
            '\t\t\tif (rem_ms <= 50)\n'
            '\t\t\t{\n'
            '\t\t\t\tkpx_item_timers[i].active = false;\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\t}\n'
            '\t\t\tif (kpx_item_timers[i].icon[0])\n'
            '\t\t\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp itm %i %.1f %.1f %.1f %i %i %s\\n",\n'
            '\t\t\t\t\tkpx_item_timers[i].entnum, kpx_item_timers[i].origin[0],\n'
            '\t\t\t\t\tkpx_item_timers[i].origin[1], kpx_item_timers[i].origin[2],\n'
            '\t\t\t\t\trem_ms, kpx_item_timers[i].cat, kpx_item_timers[i].icon);\n'
            '\t\t\telse\n'
            '\t\t\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp itm %i %.1f %.1f %.1f %i %i\\n",\n'
            '\t\t\t\t\tkpx_item_timers[i].entnum, kpx_item_timers[i].origin[0],\n'
            '\t\t\t\t\tkpx_item_timers[i].origin[1], kpx_item_timers[i].origin[2],\n'
            '\t\t\t\t\trem_ms, kpx_item_timers[i].cat);\n'
            '\t\t\tKPX_SendPatchCmdOne (ent, cmd);\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (g_entity_scale && g_entity_scale->value)\n'
            '\t{\n'
            '\t\tfor (i = 0; i < KPX_MAX_ESCALES; i++)\n'
            '\t\t{\n'
            '\t\t\tif (!kpx_escales[i].active)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp escale %i %.4f\\n",\n'
            '\t\t\t\tkpx_escales[i].entnum, kpx_escales[i].scale);\n'
            '\t\t\tKPX_SendPatchCmdOne (ent, cmd);\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (level.intermissiontime && kpx_last_bmwin[0])\n'
            '\t\tKPX_SendPatchCmdOne (ent, kpx_last_bmwin);\n'
            '\tif (ent->client->kpx_client)\n'
            '\t\tKPX_SendPatchCmdOne (ent, "\\x7Fp vrapi 1\\n");\n'
            '}\n\n'
            'void KPX_EmitArmorHit (edict_t *targ, vec3_t point, vec3_t normal, int damage)\n'
            '{\n'
            '\tint cnt;\n'
            '\t(void)targ;\n'
            '\tcnt = 8 + (damage / 3);\n'
            '\tif (cnt < 8)\n'
            '\t\tcnt = 8;\n'
            '\tif (cnt > 40)\n'
            '\t\tcnt = 40;\n'
            '\tgi.WriteByte (svc_temp_entity);\n'
            '\tgi.WriteByte (TE_SPLASH);\n'
            '\tgi.WriteByte (cnt);\n'
            '\tgi.WritePosition (point);\n'
            '\tgi.WriteDir (normal);\n'
            '\tgi.WriteByte (KPX_SPLASH_ARMOR);\n'
            '\tgi.multicast (point, MULTICAST_PVS);\n'
            '}\n\n'
            'char *KPX_CashItemName (int amount, qboolean is_bag)\n'
            '{\n'
            '\tif (bm_cash_models && bm_cash_models->value)\n'
            '\t{\n'
            '\t\tif (amount >= 100)\n'
            '\t\t\treturn "item_cashbaglarge";\n'
            '\t\tif (amount >= 30)\n'
            '\t\t\treturn "item_cashbagsmall";\n'
            '\t\treturn "item_cashroll";\n'
            '\t}\n'
            '\tif (is_bag)\n'
            '\t\treturn (amount > 100) ? "item_cashbaglarge" : "item_cashbagsmall";\n'
            '\treturn "item_cashroll";\n'
            '}\n'
        )
    if 'sv_reload_cancel' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n',
            'cvar_t\t\t\t*g_weapon_cancel = NULL;\n'
            'cvar_t\t\t\t*sv_reload_cancel = NULL;\n',
            'g_main.c sv_reload_cancel',
        )
    if 'sv_stealth_doors' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*sv_activate_range = NULL;\n',
            'cvar_t\t\t\t*sv_activate_range = NULL;\n'
            'cvar_t\t\t\t*sv_stealth_doors = NULL;\n'
            'cvar_t\t\t\t*sv_pull_doors = NULL;\n',
            'g_main.c sv_stealth_doors/sv_pull_doors',
        )
    if 'sv_auto_balance' not in text:
        text = replace_once(
            text,
            'cvar_t\t\t\t*sv_pull_doors = NULL;\n',
            'cvar_t\t\t\t*sv_pull_doors = NULL;\n'
            'cvar_t\t\t\t*sv_auto_balance = NULL;\n',
            'g_main.c sv_auto_balance',
        )
        text = replace_in_func(
            text,
            'void EndDMLevel (void)\n',
            '\tBeginIntermission (ent);\n',
            '\tKPX_StockBal_OnMatchEnd ();\n\tBeginIntermission (ent);\n',
            'g_main.c EndDMLevel auto-balance record',
        )
        text = replace_in_func(
            text,
            'void ExitLevel (void)\n',
            '\tCom_sprintf (command, sizeof(command), "gamemap \\"%s\\"\\n", level.changemap);\n',
            '\tKPX_StockBal_BetweenMatches ();\n'
            '\tCom_sprintf (command, sizeof(command), "gamemap \\"%s\\"\\n", level.changemap);\n',
            'g_main.c ExitLevel auto-balance swap',
        )
    return text


def patch_g_phys_c(text):
    if 'G_EnsurePushedCapacity' in text:
        return text
    text = replace_once(
        text,
        'pushed_t\tpushed[MAX_EDICTS], *pushed_p;\n',
        'pushed_t\t*pushed = NULL, *pushed_p = NULL;\n'
        'int\t\t\tpushed_cap = 0;\n\n'
        'static void G_EnsurePushedCapacity (int min_cap)\n'
        '{\n'
        '\tint target = game.maxentities > min_cap ? game.maxentities : min_cap;\n'
        '\tif (target < MAX_EDICTS)\n'
        '\t\ttarget = MAX_EDICTS;\n'
        '\tif (target > pushed_cap)\n'
        '\t{\n'
        '\t\tpushed_t *nbuf = (pushed_t *)realloc (pushed, (size_t)(target + 1) * sizeof(pushed_t));\n'
        '\t\tif (!nbuf)\n'
        '\t\t\tgi.error (ERR_FATAL, "G_EnsurePushedCapacity: out of memory (%i)", target);\n'
        '\t\tpushed = nbuf;\n'
        '\t\tpushed_cap = target;\n'
        '\t}\n'
        '}\n',
        'g_phys.c pushed decl',
    )
    text = replace_once(
        text,
        '\tpushed_p = pushed;\n',
        '\tG_EnsurePushedCapacity (MAX_EDICTS);\n\tpushed_p = pushed;\n',
        'g_phys.c G_EnsurePushedCapacity call',
    )
    text = replace_once(
        text,
        '\tif (pushed_p > &pushed[MAX_EDICTS])\n\t\tgi.error (ERR_FATAL, "pushed_p > &pushed[MAX_EDICTS], memory corrupted");\n',
        '\tif (pushed_p > &pushed[pushed_cap])\n\t\tgi.error (ERR_FATAL, "pushed_p > &pushed[pushed_cap], memory corrupted");\n',
        'g_phys.c pushed_cap check',
    )
    return text


def patch_g_misc_c(text):
    if 'kpx_light_orgs' not in text:
        text = replace_once(
            text,
            '#include "g_local.h"\n#include "rd_game_sdk.h"\n',
            '#include "g_local.h"\n#include "rd_game_sdk.h"\n\n'
            'static vec3_t\tkpx_light_orgs[KPX_DEFAULT_MAX_JUNIORS];\n'
            'static vec3_t\tkpx_light_colors[KPX_DEFAULT_MAX_JUNIORS];\n'
            'static float\tkpx_light_values[KPX_DEFAULT_MAX_JUNIORS];\n'
            'static byte\t\tkpx_light_styles[KPX_DEFAULT_MAX_JUNIORS];\n',
            'g_misc.c kpx_light arrays',
        )
        text = replace_once(
            text,
            'void AddLightSource(edict_t *self)\n{\n\tif (!(self->spawnflags & DYNAMIC))\n\t\treturn;\n\t\n\tif (level.num_light_sources >= MAX_LIGHT_SOURCES)\n',
            'void AddLightSource(edict_t *self)\n{\n\tint max_juniors;\n\tint idx;\n\n\tif (!(self->spawnflags & DYNAMIC))\n\t\treturn;\n\t\n\tmax_juniors = KPX_MAX_JUNIORS();\n\tif (max_juniors > KPX_DEFAULT_MAX_JUNIORS)\n\t\tmax_juniors = KPX_DEFAULT_MAX_JUNIORS;\n\n\tif (level.num_light_sources >= max_juniors)\n',
            'g_misc.c AddLightSource cap',
        )
        text = replace_once(
            text,
            '\tVectorCopy( self->s.origin, level.light_orgs[level.num_light_sources] );\n'
            '\tVectorCopy( self->rotate, level.light_colors[level.num_light_sources] );\n'
            '\t// light_values[num_light_sources] = ((float) self->light_level) * 3.0;\n'
            '\tlevel.light_values[level.num_light_sources] = ((float) self->light_level * 1.5);\n'
            '\t// level.light_radius[level.num_light_sources] = self->dmg_radius;\n'
            '\tlevel.light_styles[level.num_light_sources] = self->style;\n',
            '\tidx = level.num_light_sources;\n'
            '\tVectorCopy( self->s.origin, kpx_light_orgs[idx] );\n'
            '\tVectorCopy( self->rotate, kpx_light_colors[idx] );\n'
            '\tkpx_light_values[idx] = ((float) self->light_level * 1.5);\n'
            '\tkpx_light_styles[idx] = self->style;\n\n'
            '\tif (idx < MAX_LIGHT_SOURCES)\n'
            '\t{\n'
            '\t\tVectorCopy( kpx_light_orgs[idx], level.light_orgs[idx] );\n'
            '\t\tVectorCopy( kpx_light_colors[idx], level.light_colors[idx] );\n'
            '\t\tlevel.light_values[idx] = kpx_light_values[idx];\n'
            '\t\tlevel.light_styles[idx] = kpx_light_styles[idx];\n'
            '\t}\n',
            'g_misc.c AddLightSource body',
        )
        text = replace_once(
            text,
            '\tint\t\ti, inc, j;\n\n\tfullstr[0] = str[0] = \'\\0\';\n\tinc = 0;\n\tj = 0;\n',
            '\tint\t\ti, inc, j;\n\tint\t\tcs_juniors = KPX_CS_JUNIORS();\n\n\tfullstr[0] = str[0] = \'\\0\';\n\tinc = 0;\n\tj = 0;\n',
            'g_misc.c LightConfigstrings cs_juniors',
        )
        text = replace_once(
            text,
            '\t\t\t(int)level.light_orgs[i][0], (int)level.light_orgs[i][1], (int)level.light_orgs[i][2],\n'
            '\t\t\tlevel.light_colors[i][0], level.light_colors[i][1], level.light_colors[i][2],\n'
            '\t\t\t(int)level.light_values[i],\n'
            '\t\t\t(int)level.light_styles[i]);\n',
            '\t\t\t(int)kpx_light_orgs[i][0], (int)kpx_light_orgs[i][1], (int)kpx_light_orgs[i][2],\n'
            '\t\t\tkpx_light_colors[i][0], kpx_light_colors[i][1], kpx_light_colors[i][2],\n'
            '\t\t\t(int)kpx_light_values[i],\n'
            '\t\t\t(int)kpx_light_styles[i]);\n',
            'g_misc.c LightConfigstrings sprintf',
        )
        text = replace_once(
            text,
            '\t\t\tgi.configstring (CS_JUNIORS + j++, fullstr );\n',
            '\t\t\tgi.configstring (cs_juniors + j++, fullstr );\n',
            'g_misc.c LightConfigstrings CS_JUNIORS 1',
        )
        text = replace_once(
            text,
            '\tif (inc)\n\t\tgi.configstring (CS_JUNIORS + (int)floor(i/2), fullstr );\n',
            '\tif (inc)\n\t\tgi.configstring (cs_juniors + (int)floor(i/2), fullstr );\n',
            'g_misc.c LightConfigstrings CS_JUNIORS 2',
        )
        text = replace_once(
            text,
            '\t\tVectorSubtract( level.light_orgs[i], self->s.origin, vec );\n',
            '\t\tVectorSubtract( kpx_light_orgs[i], self->s.origin, vec );\n',
            'g_misc.c UpdateDirLights sub',
        )
        text = replace_once(
            text,
            '\t\t\tif (((level.light_values[i]) - length) < 0)\n',
            '\t\t\tif (((kpx_light_values[i]) - length) < 0)\n',
            'g_misc.c UpdateDirLights val',
        )
        text = replace_once(
            text,
            '\t\tif (!gi.inPVS(self->s.origin, level.light_orgs[i]))\n',
            '\t\tif (!gi.inPVS(self->s.origin, kpx_light_orgs[i]))\n',
            'g_misc.c UpdateDirLights inPVS',
        )
        text = replace_once(
            text,
            '\t\t\tVectorCopy (level.light_orgs[i], spot2);\n',
            '\t\t\tVectorCopy (kpx_light_orgs[i], spot2);\n',
            'g_misc.c UpdateDirLights spot2',
        )
        text = replace_once(
            text,
            '\t\t\t\t\t<\t(level.light_values[i] - VectorDistance( self->s.origin, level.light_orgs[i] )))\n',
            '\t\t\t\t\t<\t(kpx_light_values[i] - VectorDistance( self->s.origin, kpx_light_orgs[i] )))\n',
            'g_misc.c UpdateDirLights cmp',
        )
        text = replace_once(
            text,
            '\t\tself->s.model_lighting.light_intensities[j] = level.light_values[i];\n'
            '\t\tVectorCopy( level.light_colors[i], self->s.model_lighting.light_colors[j] );\n'
            '\t\tVectorCopy( level.light_orgs[i], self->s.model_lighting.light_orgs[j] );\n'
            '\t\tVectorNormalize( vec );\n'
            '\t\tVectorCopy( vec, self->s.model_lighting.light_vecs[j] );\n'
            '\t\tself->s.model_lighting.light_styles[j] = level.light_styles[i];\n\n'
            '\t\tif (showlights->value)\n'
            '\t\t\tNAV_DrawLine( self->s.origin, level.light_orgs[i] );\n',
            '\t\tself->s.model_lighting.light_intensities[j] = kpx_light_values[i];\n'
            '\t\tVectorCopy( kpx_light_colors[i], self->s.model_lighting.light_colors[j] );\n'
            '\t\tVectorCopy( kpx_light_orgs[i], self->s.model_lighting.light_orgs[j] );\n'
            '\t\tVectorNormalize( vec );\n'
            '\t\tVectorCopy( vec, self->s.model_lighting.light_vecs[j] );\n'
            '\t\tself->s.model_lighting.light_styles[j] = kpx_light_styles[i];\n\n'
            '\t\tif (showlights->value)\n'
            '\t\t\tNAV_DrawLine( self->s.origin, kpx_light_orgs[i] );\n',
            'g_misc.c UpdateDirLights copy',
        )
        text = replace_once(
            text,
            '\tif (num_flares == MAX_LIGHTFLARES-1)\n',
            '\tif (kpx_num_flares >= KPX_MAX_LIGHTFLARES()-1)\n',
            'g_misc.c SP_Flare cap',
        )
        text = replace_once(
            text,
            '\t\tgi.configstring (CS_LIGHTFLARES + num_flares, str );\n\n\t\tnum_flares++;\n',
            '\t\tgi.configstring (KPX_CS_LIGHTFLARES() + kpx_num_flares, str );\n\n'
            '\t\tkpx_num_flares++;\n'
            '\t\tnum_flares = (char)(kpx_num_flares < 127 ? kpx_num_flares : 127);\n',
            'g_misc.c SP_Flare configstring',
        )
        text = replace_exact(text, 'CS_LIGHTS+self->style', 'KPX_CS_LIGHTS()+self->style', 18, 'g_misc.c CS_LIGHTS')
    if 'SP_misc_model' not in text:
        text = replace_once(
            text,
            'void SP_func_explosive (edict_t *self)\n{\n\tif (deathmatch->value)\n',
            'void SP_func_explosive (edict_t *self)\n{\n\tif (!KPX_AllowDM_Props ())\n',
            'g_misc.c SP_func_explosive DM props',
        )
        text = replace_once(
            text,
            '\t// clear the velocity and hold them in place briefly\n'
            '\tVectorClear (other->velocity);\n',
            '\t// clear the velocity and hold them in place briefly\n'
            '\tVectorClear (other->velocity);\n'
            '\tother->client->kpx_jumppad = 0;\n',
            'g_misc.c teleporter_touch clear jumppad',
        )
        text = replace_once(
            text,
            '\tent->s.effects = EF_TELEPORTER;\n'
            '\tent->s.sound = gi.soundindex ("world/amb10.wav");\n',
            '\tent->s.effects = EF_TELEPORTER;\n'
            '\tif (KPX_AllowDM_ModernEntities ())\n'
            '\t\tent->s.renderfx2 |= RF2_NOSHADOW;\n'
            '\tent->s.sound = gi.soundindex ("world/amb10.wav");\n',
            'g_misc.c SP_misc_teleporter noshadow',
        )
        text = replace_once(
            text,
            'void SP_misc_teleporter_dest (edict_t *ent)\n'
            '{\n'
            '\tgi.setmodel (ent, "models/objects/dmspot/tris.md2");\n'
            '\tent->s.skinnum = 0;\n'
            '\tent->solid = SOLID_BBOX;\n'
            '//\tent->s.effects |= EF_FLIES;\n'
            '\tVectorSet (ent->mins, -32, -32, -24);\n'
            '\tVectorSet (ent->maxs, 32, 32, -16);\n'
            '\tgi.linkentity (ent);\n'
            '}\n',
            'void SP_misc_teleporter_dest (edict_t *ent)\n'
            '{\n'
            '\tgi.setmodel (ent, "models/objects/dmspot/tris.md2");\n'
            '\tent->s.skinnum = 0;\n'
            '\tif (KPX_AllowDM_ModernEntities ())\n'
            '\t\tent->s.renderfx2 |= RF2_NOSHADOW;\n'
            '\tent->solid = SOLID_BBOX;\n'
            '//\tent->s.effects |= EF_FLIES;\n'
            '\tVectorSet (ent->mins, -32, -32, -24);\n'
            '\tVectorSet (ent->maxs, 32, 32, -16);\n'
            '\tgi.linkentity (ent);\n'
            '}\n\n'
            'extern void metal_die (edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point, int mdx_part, int mdx_subobject);\n\n'
            'static void misc_model_think (edict_t *ent)\n'
            '{\n'
            '\tent->s.frame++;\n'
            '\tent->nextthink = level.time + FRAMETIME;\n'
            '}\n\n'
            'void SP_misc_model (edict_t *ent)\n'
            '{\n'
            '\tif (!KPX_AllowDM_ModernEntities () || !ent->model || !ent->model[0])\n'
            '\t{\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tgi.setmodel (ent, ent->model);\n'
            '\tent->s.skinnum = ent->skin;\n'
            '\tVectorSet (ent->mins, -16, -16, -16);\n'
            '\tVectorSet (ent->maxs, 16, 16, 16);\n'
            '\tif (ent->health)\n'
            '\t{\n'
            '\t\tent->max_health = ent->health;\n'
            '\t\tent->die = metal_die;\n'
            '\t\tent->takedamage = DAMAGE_YES;\n'
            '\t}\n'
            '\tif (st.height)\n'
            '\t\tent->maxs[2] = (float)((st.height + 7) & ~7);\n'
            '\tif (st.distance)\n'
            '\t{\n'
            '\t\tint d = (st.distance + 7) & ~7;\n'
            '\t\tent->mins[0] = ent->mins[1] = (float)-d;\n'
            '\t\tent->maxs[0] = ent->maxs[1] = (float)d;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 1)\n'
            '\t{\n'
            '\t\tent->s.renderfx2 |= RF2_MODULUS_FRAME;\n'
            '\t\tent->think = misc_model_think;\n'
            '\t\tent->nextthink = level.time + FRAMETIME;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 2)\n'
            '\t\tent->s.renderfx2 |= RF2_DIR_LIGHTS;\n'
            '\tif (ent->spawnflags & 4)\n'
            '\t\tent->s.renderfx |= RF_FULLBRIGHT;\n'
            '\tif (ent->spawnflags & 8)\n'
            '\t{\n'
            '\t\tent->movetype = MOVETYPE_NONE;\n'
            '\t\tent->svflags |= SVF_PROP;\n'
            '\t\tent->solid = SOLID_BBOX;\n'
            '\t\tent->surfacetype = SURF_METAL;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 16)\n'
            '\t{\n'
            '\t\tent->surfacetype |= SURF_ALPHA;\n'
            '\t\tent->s.renderfx2 |= RF2_SURF_ALPHA;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 32)\n'
            '\t\tent->s.renderfx |= RF_GLOW;\n'
            '\tif (ent->spawnflags & 64)\n'
            '\t\tent->s.renderfx2 |= RF2_NOSHADOW;\n'
            '\tif (ent->spawnflags & 128)\n'
            '\t\tent->s.effects |= EF_ROTATE;\n'
            '\tgi.linkentity (ent);\n'
            '}\n',
            'g_misc.c SP_misc_model',
        )
    if 'SP_props_model' not in text:
        text = replace_once(
            text,
            '\tif (st.height)\n'
            '\t\tent->maxs[2] = (float)((st.height + 7) & ~7);\n'
            '\tif (st.distance)\n'
            '\t{\n'
            '\t\tint d = (st.distance + 7) & ~7;\n'
            '\t\tent->mins[0] = ent->mins[1] = (float)-d;\n'
            '\t\tent->maxs[0] = ent->maxs[1] = (float)d;\n'
            '\t}\n',
            '\tif (st.height)\n'
            '\t\tent->maxs[2] = (g_unrestricted_keys && g_unrestricted_keys->value) ? (float)st.height : (float)((st.height + 7) & ~7);\n'
            '\tif (st.distance)\n'
            '\t{\n'
            '\t\tint d = (g_unrestricted_keys && g_unrestricted_keys->value) ? st.distance : ((st.distance + 7) & ~7);\n'
            '\t\tent->mins[0] = ent->mins[1] = (float)-d;\n'
            '\t\tent->maxs[0] = ent->maxs[1] = (float)d;\n'
            '\t}\n',
            'g_misc.c SP_misc_model unrestricted bounds',
        )
        text = replace_once(
            text,
            '\tif (ent->spawnflags & 128)\n'
            '\t\tent->s.effects |= EF_ROTATE;\n'
            '\tgi.linkentity (ent);\n'
            '}\n',
            '\tif (ent->spawnflags & 128)\n'
            '\t\tent->s.effects |= EF_ROTATE;\n'
            '\tgi.linkentity (ent);\n'
            '}\n\n'
            'void SP_props_model (edict_t *ent)\n'
            '{\n'
            '\tif ((g_props_model && !g_props_model->value) || !ent->model || !ent->model[0])\n'
            '\t{\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tgi.setmodel (ent, ent->model);\n'
            '\tent->s.skinnum = ent->skin;\n'
            '\tVectorSet (ent->mins, -16, -16, -16);\n'
            '\tVectorSet (ent->maxs, 16, 16, 16);\n'
            '\tif (st.height)\n'
            '\t\tent->maxs[2] = (float)st.height;\n'
            '\tif (st.distance)\n'
            '\t{\n'
            '\t\tent->mins[0] = ent->mins[1] = (float)-st.distance;\n'
            '\t\tent->maxs[0] = ent->maxs[1] = (float)st.distance;\n'
            '\t}\n'
            '\tif (ent->health)\n'
            '\t{\n'
            '\t\tent->max_health = ent->health;\n'
            '\t\tent->die = metal_die;\n'
            '\t\tent->takedamage = DAMAGE_YES;\n'
            '\t}\n'
            '\tent->movetype = MOVETYPE_NONE;\n'
            '\tif (ent->spawnflags & (1 | 8))\n'
            '\t{\n'
            '\t\tent->svflags |= SVF_PROP;\n'
            '\t\tent->solid = SOLID_BBOX;\n'
            '\t\tent->surfacetype = SURF_METAL;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tent->solid = SOLID_NOT;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 2)\n'
            '\t\tent->s.renderfx2 |= RF2_DIR_LIGHTS;\n'
            '\tif (ent->spawnflags & 4)\n'
            '\t\tent->s.renderfx |= RF_FULLBRIGHT;\n'
            '\tif (ent->spawnflags & 16)\n'
            '\t{\n'
            '\t\tent->surfacetype |= SURF_ALPHA;\n'
            '\t\tent->s.renderfx2 |= RF2_SURF_ALPHA;\n'
            '\t}\n'
            '\tif (ent->spawnflags & 32)\n'
            '\t\tent->s.renderfx |= RF_GLOW;\n'
            '\tif (ent->spawnflags & 64)\n'
            '\t\tent->s.renderfx2 |= RF2_NOSHADOW;\n'
            '\tif (ent->spawnflags & 128)\n'
            '\t\tent->s.effects |= EF_ROTATE;\n'
            '\tgi.linkentity (ent);\n'
            '}\n',
            'g_misc.c SP_props_model',
        )
        text = replace_once(
            text,
            '\tif (deathmatch->value)\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tgi.modelindex ("models/props/glass/glass1.md2");\n',
            '\tif (deathmatch->value && !(sv_allow_dm_entities && sv_allow_dm_entities->value))\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tgi.modelindex ("models/props/glass/glass1.md2");\n',
            'g_misc.c SP_misc_explobox dm allow',
        )
        text = replace_once(
            text,
            '\t\t\t\t// Ridah, scripting\n'
            '\t\t\t\tif (ent->target_ent->scriptname)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tEP_EventScript( &g_edicts[1], ent->target_ent->scriptname );\n'
            '\t\t\t\t}\n',
            '\t\t\t\t// Ridah, scripting\n'
            '\t\t\t\tif (ent->target_ent->scriptname && g_edicts[1].inuse && g_edicts[1].client)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tEP_EventScript( &g_edicts[1], ent->target_ent->scriptname );\n'
            '\t\t\t\t}\n',
            'g_misc.c CutSceneThink target script guard',
        )
        text = replace_once(
            text,
            '\t\t// Ridah, scripting\n'
            '\t\tif (ent->scriptname)\n'
            '\t\t{\n'
            '\t\t\tEP_EventScript( &g_edicts[1], ent->scriptname );\n'
            '\t\t}\n',
            '\t\t// Ridah, scripting\n'
            '\t\tif (ent->scriptname && g_edicts[1].inuse && g_edicts[1].client)\n'
            '\t\t{\n'
            '\t\t\tEP_EventScript( &g_edicts[1], ent->scriptname );\n'
            '\t\t}\n',
            'g_misc.c CutSceneThink end script guard',
        )
        text = replace_once(
            text,
            '\t// Ridah, scripting\n'
            '\tif (ent->target_ent->scriptname)\n'
            '\t{\n'
            '\t\tEP_EventScript( &g_edicts[1], ent->target_ent->scriptname );\n'
            '\t}\n',
            '\t// Ridah, scripting\n'
            '\tif (ent->target_ent->scriptname && g_edicts[1].inuse && g_edicts[1].client)\n'
            '\t{\n'
            '\t\tEP_EventScript( &g_edicts[1], ent->target_ent->scriptname );\n'
            '\t}\n',
            'g_misc.c CutSceneThinkStart script guard',
        )
        text = replace_once(
            text,
            'void CutSceneThinkStart (edict_t *ent)\n'
            '{\n'
            '\tedict_t\t*e;\n'
            '\tint\t\ti;\n',
            'void CutSceneThinkStart (edict_t *ent)\n'
            '{\n'
            '\tedict_t\t*e;\n'
            '\tint\t\ti;\n\n'
            '\t/* KPX sv_dm_cutscenes: stock DM never ran cutscene cameras; one at a time */\n'
            '\tif (deathmatch->value && (!(sv_dm_cutscenes && sv_dm_cutscenes->value) || level.cut_scene_time))\n'
            '\t\treturn;\n',
            'g_misc.c CutSceneThinkStart dm guard',
        )
    return text


def patch_g_spawn_c(text):
    if 'kpx_num_flares = 0;' not in text:
        text = replace_once(
            text,
            '\tnum_flares = 0;\n\tlevel.num_light_sources = 0;\n',
            '\tnum_flares = 0;\n\tkpx_num_flares = 0;\n\tlevel.num_light_sources = 0;\n',
            'g_spawn.c kpx_num_flares reset',
        )
        text = replace_exact(text, 'CS_LIGHTS+', 'KPX_CS_LIGHTS()+', 22, 'g_spawn.c CS_LIGHTS')
    if 'SP_misc_model' not in text:
        text = replace_once(
            text,
            'void SP_target_earthquake (edict_t *ent);\n',
            'void SP_target_earthquake (edict_t *ent);\n'
            'void SP_target_timer (edict_t *self);\n',
            'g_spawn.c decl SP_target_timer',
        )
        text = replace_once(
            text,
            'void SP_misc_teleporter_dest (edict_t *self);\n',
            'void SP_misc_teleporter_dest (edict_t *self);\n'
            'void SP_misc_model (edict_t *ent);\n'
            'void SP_info_box_intermission (edict_t *ent);\n'
            'void SP_black_box (edict_t *ent);\n',
            'g_spawn.c decl modern entities',
        )
        text = replace_once(
            text,
            '\t{"target_earthquake", SP_target_earthquake},\n',
            '\t{"target_earthquake", SP_target_earthquake},\n'
            '\t{"target_timer", SP_target_timer},\n',
            'g_spawn.c spawns target_timer',
        )
        text = replace_once(
            text,
            '\t{"misc_teleporter_dest", SP_misc_teleporter_dest},\n',
            '\t{"misc_teleporter_dest", SP_misc_teleporter_dest},\n'
            '\t{"misc_model", SP_misc_model},\n'
            '\t{"info_box_intermission", SP_info_box_intermission},\n',
            'g_spawn.c spawns misc_model',
        )
        text = replace_once(
            text,
            '\t{"props_hydrant", SP_props_hydrant},\n',
            '\t{"black_box", SP_black_box},\n'
            '\t{"props_hydrant", SP_props_hydrant},\n',
            'g_spawn.c spawns black_box',
        )
        text = replace_once(
            text,
            '\t// Ridah: hack, KPDM1 has "item_flametank" which are now "ammo_flametank"\n'
            '\tif (!strcmp( ent->classname, "item_flametank" ))\n'
            '\t\tstrcpy( ent->classname, "ammo_flametank" );\n',
            '\t// Ridah: hack, KPDM1 has "item_flametank" which are now "ammo_flametank"\n'
            '\tif (!strcmp( ent->classname, "item_flametank" ))\n'
            '\t\tstrcpy( ent->classname, "ammo_flametank" );\n\n'
            '\tif (KPX_AllowDM_ModernEntities () && !strcmp(ent->classname, "hmg_mod_colling"))\n'
            '\t\tent->classname = "hmg_mod_cooling";\n',
            'g_spawn.c ED_CallSpawn hmg_mod_colling',
        )
        text = replace_once(
            text,
            'char\tlast_changelevel[64];\nextern void LightConfigstrings ();\n',
            'char\tlast_changelevel[64];\nextern void LightConfigstrings ();\n\n'
            'static vec3_t kpx_bad_spawnvecs[] = {\n'
            '\t{992, 1088, -40},\n'
            '\t{480, -1824, 24},\n'
            '\t{-688, -1104, 32},\n'
            '\t{2536, 408, 584},\n'
            '\t{-224, -544, -40},\n'
            '\t{-1960, 24, 24},\n'
            '};\n',
            'g_spawn.c bad spawnvecs',
        )
        text = replace_once(
            text,
            '\t\t\tif (deathmatch->value)\n'
            '\t\t\t{\n'
            '\t\t\t\tif ( ent->spawnflags & SPAWNFLAG_NOT_DEATHMATCH )\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tG_FreeEdict (ent);\t\n'
            '\t\t\t\t\tinhibit++;\n'
            '\t\t\t\t\tcontinue;\n'
            '\t\t\t\t}\n'
            '\t\t\t}\n',
            '\t\t\tif (deathmatch->value)\n'
            '\t\t\t{\n'
            '\t\t\t\tif ( ent->spawnflags & SPAWNFLAG_NOT_DEATHMATCH )\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tG_FreeEdict (ent);\t\n'
            '\t\t\t\t\tinhibit++;\n'
            '\t\t\t\t\tcontinue;\n'
            '\t\t\t\t}\n'
            '\t\t\t\tif (KPX_AllowDM_ModernEntities () && ent->classname)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tif (!strcmp(ent->classname, "info_player_deathmatch"))\n'
            '\t\t\t\t\t{\n'
            '\t\t\t\t\t\tstatic vec3_t sp_mins = {-15, -15, -13}, sp_maxs = {15, 15, 57};\n'
            '\t\t\t\t\t\ttrace_t sp_tr;\n'
            '\t\t\t\t\t\tif ((!strcmp(level.mapname, "kpdm5") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[0]))\n'
            '\t\t\t\t\t\t\t|| (!strcmp(level.mapname, "kpdm2") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[4]))\n'
            '\t\t\t\t\t\t\t|| (!strcmp(level.mapname, "kpdm2") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[5]))\n'
            '\t\t\t\t\t\t\t|| (!strcmp(level.mapname, "kpdm4") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[1])))\n'
            '\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\tG_FreeEdict (ent);\n'
            '\t\t\t\t\t\t\tinhibit++;\n'
            '\t\t\t\t\t\t\tcontinue;\n'
            '\t\t\t\t\t\t}\n'
            '\t\t\t\t\t\tif (!strcmp(level.mapname, "sickre") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[2]))\n'
            '\t\t\t\t\t\t\tent->s.origin[1] = -1300;\n'
            '\t\t\t\t\t\tif (!strcmp(level.mapname, "team_rival") && VectorCompare(ent->s.origin, kpx_bad_spawnvecs[3]))\n'
            '\t\t\t\t\t\t\tent->style = 1;\n'
            '\t\t\t\t\t\tsp_tr = gi.trace(ent->s.origin, sp_mins, sp_maxs, ent->s.origin, NULL, CONTENTS_SOLID);\n'
            '\t\t\t\t\t\tif (sp_tr.startsolid)\n'
            '\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\tvec3_t sp_org;\n'
            '\t\t\t\t\t\t\tVectorSet(sp_org, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + 10);\n'
            '\t\t\t\t\t\t\tsp_tr = gi.trace(sp_org, sp_mins, sp_maxs, sp_org, NULL, CONTENTS_SOLID);\n'
            '\t\t\t\t\t\t\tif (sp_tr.startsolid)\n'
            '\t\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\t\tsp_org[2] -= 20;\n'
            '\t\t\t\t\t\t\t\tsp_tr = gi.trace(sp_org, sp_mins, sp_maxs, sp_org, NULL, CONTENTS_SOLID);\n'
            '\t\t\t\t\t\t\t\tif (sp_tr.startsolid)\n'
            '\t\t\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\t\t\tfor (i = 0; i < 8; i++)\n'
            '\t\t\t\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\t\t\t\tVectorCopy(ent->s.origin, sp_org);\n'
            '\t\t\t\t\t\t\t\t\t\tif (i & 3)\n'
            '\t\t\t\t\t\t\t\t\t\t\tsp_org[0] += (i & 4) ? 8 : -8;\n'
            '\t\t\t\t\t\t\t\t\t\tif ((i + 2) & 3)\n'
            '\t\t\t\t\t\t\t\t\t\t\tsp_org[1] += ((i + 2) & 4) ? 8 : -8;\n'
            '\t\t\t\t\t\t\t\t\t\tsp_tr = gi.trace(sp_org, sp_mins, sp_maxs, sp_org, NULL, CONTENTS_SOLID);\n'
            '\t\t\t\t\t\t\t\t\t\tif (!sp_tr.startsolid)\n'
            '\t\t\t\t\t\t\t\t\t\t\tbreak;\n'
            '\t\t\t\t\t\t\t\t\t}\n'
            '\t\t\t\t\t\t\t\t}\n'
            '\t\t\t\t\t\t\t}\n'
            '\t\t\t\t\t\t\tif (sp_tr.startsolid)\n'
            '\t\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\t\tgi.dprintf ("%s startsolid at %s\\n", ent->classname, vtos(ent->s.origin));\n'
            '\t\t\t\t\t\t\t\tG_FreeEdict (ent);\n'
            '\t\t\t\t\t\t\t\tinhibit++;\n'
            '\t\t\t\t\t\t\t\tcontinue;\n'
            '\t\t\t\t\t\t\t}\n'
            '\t\t\t\t\t\t\tVectorCopy(sp_org, ent->s.origin);\n'
            '\t\t\t\t\t\t}\n'
            '\t\t\t\t\t}\n'
            '\t\t\t\t\telse if ((int)teamplay->value != 1)\n'
            '\t\t\t\t\t{\n'
            '\t\t\t\t\t\tif (!strcmp(ent->classname, "dm_cashspawn")\n'
            '\t\t\t\t\t\t\t|| !strcmp(ent->classname, "dm_safebag")\n'
            '\t\t\t\t\t\t\t|| !strcmp(ent->classname, "item_cashbagsmall")\n'
            '\t\t\t\t\t\t\t|| !strcmp(ent->classname, "item_cashroll")\n'
            '\t\t\t\t\t\t\t|| !strcmp(ent->classname, "item_cashbaglarge"))\n'
            '\t\t\t\t\t\t{\n'
            '\t\t\t\t\t\t\tG_FreeEdict (ent);\n'
            '\t\t\t\t\t\t\tinhibit++;\n'
            '\t\t\t\t\t\t\tcontinue;\n'
            '\t\t\t\t\t\t}\n'
            '\t\t\t\t\t}\n'
            '\t\t\t\t}\n'
            '\t\t\t}\n',
            'g_spawn.c SpawnEntities DM spawnpoint/fragman fixes',
        )
        text = replace_once(
            text,
            '\tgi.dprintf ("%i entities inhibited\\n", inhibit);\n',
            '\tgi.dprintf ("%i entities inhibited\\n", inhibit);\n\n'
            '\tif (deathmatch->value && (int)teamplay->value == 1 && KPX_AllowDM_ModernEntities ())\n'
            '\t{\n'
            '\t\tedict_t *safes[2] = { NULL, NULL };\n'
            '\t\tedict_t *spot = NULL;\n'
            '\t\twhile ((spot = G_Find(spot, FOFS(classname), "dm_safebag")) != NULL)\n'
            '\t\t\tsafes[spot->style == 2] = spot;\n'
            '\t\tif (safes[0] && safes[1])\n'
            '\t\t{\n'
            '\t\t\tspot = NULL;\n'
            '\t\t\twhile ((spot = G_Find(spot, FOFS(classname), "info_player_deathmatch")) != NULL)\n'
            '\t\t\t{\n'
            '\t\t\t\tif (!spot->style)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tfloat dist1 = VectorDistance(safes[0]->s.origin, spot->s.origin);\n'
            '\t\t\t\t\tfloat dist2 = VectorDistance(safes[1]->s.origin, spot->s.origin);\n'
            '\t\t\t\t\tif (dist1 < dist2 * 0.5f)\n'
            '\t\t\t\t\t\tspot->style = 1;\n'
            '\t\t\t\t\telse if (dist2 < dist1 * 0.5f)\n'
            '\t\t\t\t\t\tspot->style = 2;\n'
            '\t\t\t\t}\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n',
            'g_spawn.c SpawnEntities Bagman safe spawnpoints',
        )
    if 'SP_props_model' not in text:
        text = replace_once(
            text,
            'void SP_misc_model (edict_t *ent);\n',
            'void SP_misc_model (edict_t *ent);\n'
            'void SP_props_model (edict_t *ent);\n',
            'g_spawn.c decl SP_props_model',
        )
        text = replace_once(
            text,
            '\t{"misc_model", SP_misc_model},\n',
            '\t{"misc_model", SP_misc_model},\n'
            '\t{"props_model", SP_props_model},\n',
            'g_spawn.c spawns props_model',
        )
        text = replace_once(
            text,
            '\tnum_object_bounds = 0;\n'
            '\tmemset (g_objbnds, 0, sizeof(g_objbnds));\n',
            '\tKPX_ResetLevelState ();\n'
            '\tnum_object_bounds = 0;\n'
            '\tmemset (g_objbnds, 0, sizeof(g_objbnds));\n',
            'g_spawn.c SpawnEntities KPX_ResetLevelState',
        )
        text = replace_once(
            text,
            'void ED_ParseField (char *key, char *value, edict_t *ent)\n'
            '{\n'
            '\tfield_t\t*f;\n'
            '\tbyte\t*b;\n'
            '\tfloat\tv;\n'
            '\tvec3_t\tvec;\n\n'
            '\tfor (f=fields ; f->name ; f++)\n',
            'void ED_ParseField (char *key, char *value, edict_t *ent)\n'
            '{\n'
            '\tfield_t\t*f;\n'
            '\tbyte\t*b;\n'
            '\tfloat\tv;\n'
            '\tvec3_t\tvec;\n\n'
            '\tif (ent == g_edicts)\n'
            '\t{\n'
            '\t\tif (!Q_stricmp (key, "respawn_time"))\n'
            '\t\t{\n'
            '\t\t\tkpx_map_respawn_time = (float)atof (value);\n'
            '\t\t\tif (kpx_map_respawn_time < 0.0f)\n'
            '\t\t\t\tkpx_map_respawn_time = 0.0f;\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t\tif (!Q_stricmp (key, "music"))\n'
            '\t\t{\n'
            '\t\t\tstrncpy (kpx_map_music, value, sizeof(kpx_map_music) - 1);\n'
            '\t\t\tkpx_map_music[sizeof(kpx_map_music) - 1] = 0;\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tfor (f=fields ; f->name ; f++)\n',
            'g_spawn.c ED_ParseField worldspawn respawn_time/music',
        )
        text = replace_once(
            text,
            '\t\tif (!strcmp(item->classname, ent->classname))\n'
            '\t\t{\t// found it\n'
            '\t\t\tSpawnItem (ent, item);\n'
            '\t\t\treturn;\n'
            '\t\t}\n',
            '\t\tif (!strcmp(item->classname, ent->classname))\n'
            '\t\t{\t// found it\n'
            '\t\t\tSpawnItem (ent, item);\n'
            '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
            '\t\t\t\tent->solid != SOLID_BSP && (ent->s.modelindex || ent->s.num_parts))\n'
            '\t\t\t{\n'
            '\t\t\t\tfloat eff_s = ent->cast_info.scale;\n'
            '\t\t\t\tfloat s_delta = eff_s - 1.0f;\n'
            '\t\t\t\tent->s.scale = s_delta;\n'
            '\t\t\t\tent->s.renderfx2 |= KPX_RF2_SCALE_NO_ZOFF;\n'
            '\t\t\t\tif (s_delta > 1.0f || s_delta < -0.99f)\n'
            '\t\t\t\t\tKPX_RecordEntityScale (ent, s_delta);\n'
            '\t\t\t}\n'
            '\t\t\treturn;\n'
            '\t\t}\n',
            'g_spawn.c ED_CallSpawn item scale',
        )
        text = replace_once(
            text,
            '\t\t\t// END JOSEPH\n\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n'
            '\t// END JOSEPH\n',
            '\t\t\t// END JOSEPH\n\n'
            '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
            '\t\t\t\tent->solid != SOLID_BSP && (ent->s.modelindex || ent->s.num_parts) &&\n'
            '\t\t\t\t!(ent->svflags & SVF_MONSTER) && !ent->client && Q_strncasecmp (ent->classname, "cast_", 5))\n'
            '\t\t\t{\n'
            '\t\t\t\tfloat eff_s = ent->cast_info.scale;\n'
            '\t\t\t\tfloat s_delta = eff_s - 1.0f;\n'
            '\t\t\t\tent->s.scale = s_delta;\n'
            '\t\t\t\tent->s.renderfx2 |= KPX_RF2_SCALE_NO_ZOFF;\n'
            '\t\t\t\tif (ent->solid == SOLID_BBOX)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tVectorScale (ent->mins, eff_s, ent->mins);\n'
            '\t\t\t\t\tVectorScale (ent->maxs, eff_s, ent->maxs);\n'
            '\t\t\t\t\tgi.linkentity (ent);\n'
            '\t\t\t\t}\n'
            '\t\t\t\tif (s_delta > 1.0f || s_delta < -0.99f)\n'
            '\t\t\t\t\tKPX_RecordEntityScale (ent, s_delta);\n'
            '\t\t\t}\n\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n'
            '\t// END JOSEPH\n',
            'g_spawn.c ED_CallSpawn point entity uncapped scale',
        )
        text = replace_once(
            text,
            '\tif (ent->count && deathmatch->value)\n'
            '\t{\n'
            '\t\tgi.error("\\nCannot play this map in DEATHMATCH mode.\\n");\n'
            '\t\treturn;\n'
            '\t}\n',
            '\tif (ent->count && deathmatch->value && !(sv_allow_dm_entities && sv_allow_dm_entities->value))\n'
            '\t{\n'
            '\t\tgi.error("\\nCannot play this map in DEATHMATCH mode.\\n");\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_spawn.c SP_worldspawn allow SP maps in DM',
        )
        text = replace_once(
            text,
            '\tgi.configstring (CS_CDTRACK, va("%i", ent->sounds) );\n',
            '\tif (kpx_map_music[0])\n'
            '\t\tgi.configstring (CS_CDTRACK, kpx_map_music);\n'
            '\telse\n'
            '\t\tgi.configstring (CS_CDTRACK, va("%i", ent->sounds) );\n',
            'g_spawn.c SP_worldspawn music key to CS_CDTRACK',
        )
    return text


def patch_p_client_c(text):
    if 'kpx_PmoveEx' not in text:
        text = replace_exact(text, 'CS_PLAYERSKINS+playernum', 'KPX_CS_PLAYERSKINS()+playernum', 2, 'p_client.c CS_PLAYERSKINS')
        text = replace_once(
            text,
            '\tclient->ps.pmove.origin[0] = spawn_origin[0]*8;\n'
            '\tclient->ps.pmove.origin[1] = spawn_origin[1]*8;\n'
            '\tclient->ps.pmove.origin[2] = spawn_origin[2]*8;\n',
            '\tKPX_SetClientPmoveOrigin (client, spawn_origin);\n'
            '\tclient->kpx_pmove.velocity[0] = client->kpx_pmove.velocity[1] = client->kpx_pmove.velocity[2] = 0;\n'
            '\tclient->kpx_old_pmove = client->kpx_pmove;\n',
            'p_client.c PutClientInServer',
        )
        old_think = (
            '\tfor (i=0 ; i<3 ; i++)\n'
            '\t{\n'
            '\t\tpm.s.origin[i] = ent->s.origin[i]*8;\n'
            '\t\tpm.s.velocity[i] = ent->velocity[i]*8;\n'
            '\t}\n\n'
            '\tif (memcmp(&client->old_pmove, &pm.s, sizeof(pm.s)))\n'
            '\t{\n'
            '\t\tpm.snapinitial = true;\n'
            '//\t\tgi.dprintf ("pmove changed!\\n");\n'
            '\t}\n\n'
            '#if 0\n'
            '\t// set run speed scale\n'
            '\tif (deathmatch->value)\n'
            '\t{\n'
            '\t\tif (sv_runscale->value > 2.0)\n'
            '\t\t\tgi.cvar_set ("sv_runscale", "2.0");\n'
            '\t\telse if (sv_runscale->value < 0.1)\n'
            '\t\t\tgi.cvar_set ("sv_runscale", "0.1");\n\n'
            '\t\tpm.s.runscale = 128 + (byte)(127.0 * (sv_runscale->value - 1.0));\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tpm.s.runscale = 128;\n'
            '\t}\n'
            '#endif\n\n'
            '\tpm.cmd = *ucmd;\n\n'
            '\tpm.trace = PM_trace;\t// adds default parms\n\n'
            '\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t// perform a pmove\n'
            '\tgi.Pmove (&pm);\n\n'
            '\t// save results of pmove\n'
            '\tclient->ps.pmove = pm.s;\n'
            '\tclient->old_pmove = pm.s;\n\n'
            '\t// JOSEPH 1-SEP-98\n'
            '\tent->footsteptype = pm.footsteptype;\n'
            '\t\n'
            '\tfor (i=0 ; i<3 ; i++)\n'
            '\t{\n'
            '\t\tent->s.origin[i] = pm.s.origin[i]*0.125;\n'
            '\t\tent->velocity[i] = pm.s.velocity[i]*0.125;\n'
            '\t}\n'
        )
        new_think = (
            '\tif (kpx_active && kpx_PmoveEx)\n'
            '\t{\n'
            '\t\tint pm_org32[3];\n'
            '\t\tint pm_vel32[3];\n\n'
            '\t\tfor (i=0 ; i<3 ; i++)\n'
            '\t\t{\n'
            '\t\t\tpm_org32[i] = KPX_FloatToCoord32 (ent->s.origin[i]);\n'
            '\t\t\tpm_vel32[i] = KPX_FloatToCoord32 (ent->velocity[i]);\n'
            '\t\t\tpm.s.origin[i] = KPX_ClampShort (pm_org32[i]);\n'
            '\t\t\tpm.s.velocity[i] = KPX_ClampShort (pm_vel32[i]);\n'
            '\t\t}\n\n'
            '\t\tif (memcmp(&client->old_pmove, &pm.s, sizeof(pm.s)) ||\n'
            '\t\t\tmemcmp(client->kpx_old_pmove.origin, pm_org32, sizeof(pm_org32)) ||\n'
            '\t\t\tmemcmp(client->kpx_old_pmove.velocity, pm_vel32, sizeof(pm_vel32)))\n'
            '\t\t{\n'
            '\t\t\tpm.snapinitial = true;\n'
            '\t\t}\n\n'
            '\t\tpm.cmd = *ucmd;\n'
            '\t\tpm.trace = PM_trace;\n'
            '\t\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t\t// perform a 32-bit KPX pmove\n'
            '\t\tkpx_PmoveEx (&pm, pm_org32, pm_vel32);\n\n'
            '\t\t// save results of pmove\n'
            '\t\tclient->ps.pmove = pm.s;\n'
            '\t\tclient->old_pmove = pm.s;\n'
            '\t\tfor (i=0 ; i<3 ; i++)\n'
            '\t\t{\n'
            '\t\t\tclient->kpx_pmove.origin[i] = pm_org32[i];\n'
            '\t\t\tclient->kpx_pmove.velocity[i] = pm_vel32[i];\n'
            '\t\t\tclient->kpx_old_pmove.origin[i] = pm_org32[i];\n'
            '\t\t\tclient->kpx_old_pmove.velocity[i] = pm_vel32[i];\n'
            '\t\t\tclient->ps.pmove.origin[i] = KPX_ClampShort (pm_org32[i]);\n'
            '\t\t\tclient->ps.pmove.velocity[i] = KPX_ClampShort (pm_vel32[i]);\n'
            '\t\t\tclient->old_pmove.origin[i] = client->ps.pmove.origin[i];\n'
            '\t\t\tclient->old_pmove.velocity[i] = client->ps.pmove.velocity[i];\n'
            '\t\t}\n\n'
            '\t\t// JOSEPH 1-SEP-98\n'
            '\t\tent->footsteptype = pm.footsteptype;\n\n'
            '\t\tfor (i=0 ; i<3 ; i++)\n'
            '\t\t{\n'
            '\t\t\tent->s.origin[i] = pm_org32[i]*0.125f;\n'
            '\t\t\tent->velocity[i] = pm_vel32[i]*0.125f;\n'
            '\t\t}\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            + old_think +
            '\t}\n'
        )
        text = replace_once(text, old_think, new_think, 'p_client.c ClientThink')
    if 'KPX_DM_CLIENT_CHARS' not in text:
        text = replace_once(
            text,
            '\tif (deathmatch->value)\n'
            '\t{\n'
            '\t\tchar\t\tuserinfo[MAX_INFO_STRING];\n\n'
            '\t\tresp = client->resp;\n'
            '\t\tmemcpy (userinfo, client->pers.userinfo, sizeof(userinfo));\n'
            '\t\tInitClientPersistant (client);\n'
            '\t\tClientUserinfoChanged (ent, userinfo);\n'
            '\t}\n',
            '\tif (deathmatch->value)\n'
            '\t{\n'
            '\t\tchar\t\tuserinfo[MAX_INFO_STRING];\n\n'
            '\t\tresp = client->resp;\n'
            '\t\tmemcpy (userinfo, client->pers.userinfo, sizeof(userinfo));\n'
            '\t\tInitClientPersistant (client);\n'
            '\t\tClientUserinfoChanged (ent, userinfo);\n'
            '\t\t/* KPX_DM_CLIENT_CHARS: register DM clients for cast AI sighting */\n'
            '\t\tif (KPX_AllowDM_BumSit () || KPX_AllowDM_AllCast ())\n'
            '\t\t\tAddCharacterToGame (ent);\n'
            '\t}\n',
            'p_client.c PutClientInServer DM char reg',
        )
        text = replace_once(
            text,
            '\t// they can connect\n'
            '\tent->client = game.clients + (ent - g_edicts - 1);\n',
            '\t// they can connect\n'
            '\tent->client = game.clients + (ent - g_edicts - 1);\n\n'
            '\tif (deathmatch->value && (KPX_AllowDM_BumSit () || KPX_AllowDM_AllCast ()))\n'
            '\t\tAddCharacterToGame (ent);\n',
            'p_client.c ClientConnect DM char reg',
        )
        text = replace_once(
            text,
            '\tgi.unlinkentity (ent);\n'
            '\tent->s.modelindex = 0;\n'
            '\tent->s.num_parts = 0;\n'
            '\tent->solid = SOLID_NOT;\n'
            '\tent->inuse = false;\n',
            '\tgi.unlinkentity (ent);\n'
            '\tif (KPX_ValidCharIndex (ent))\n'
            '\t{\n'
            '\t\tAI_UnloadCastMemory (ent);\n'
            '\t\tif (ent->character_index > 0)\n'
            '\t\t{\n'
            '\t\t\tlevel.characters[ent->character_index] = NULL;\n'
            '\t\t\tent->character_index = 0;\n'
            '\t\t}\n'
            '\t}\n'
            '\tent->s.modelindex = 0;\n'
            '\tent->s.num_parts = 0;\n'
            '\tent->solid = SOLID_NOT;\n'
            '\tent->inuse = false;\n',
            'p_client.c ClientDisconnect DM char unload',
        )
    if 'KPX_EnterDMSpectator' not in text:
        text = replace_once(
            text,
            '\t// clear everything but the persistant data\n'
            '\tsaved = client->pers;\n'
            '\tmemset (client, 0, sizeof(*client));\n'
            '\tclient->pers = saved;\n'
            '\tif (client->pers.health <= 0)\n'
            '\t\tInitClientPersistant(client);\n'
            '\tclient->resp = resp;\n',
            '\t// clear everything but the persistant data\n'
            '\t{\n'
            '\t\tqboolean saved_dm_spec = client->kpx_dm_spectator;\n'
            '\t\tint saved_spec_frame = client->kpx_spec_switch_frame;\n'
            '\t\tsaved = client->pers;\n'
            '\t\tmemset (client, 0, sizeof(*client));\n'
            '\t\tclient->pers = saved;\n'
            '\t\tclient->kpx_dm_spectator = saved_dm_spec;\n'
            '\t\tclient->kpx_spec_switch_frame = saved_spec_frame;\n'
            '\t}\n'
            '\tif (client->pers.health <= 0)\n'
            '\t\tInitClientPersistant(client);\n'
            '\tclient->resp = resp;\n',
            'p_client.c PutClientInServer preserve dm_spectator',
        )
        text = replace_once(
            text,
            '\tif (!KillBox (ent))\n'
            '\t{\t// could\'t spawn in?\n'
            '\t}\n',
            '\tif (!client->kpx_dm_spectator && !KillBox (ent))\n'
            '\t{\t// could\'t spawn in?\n'
            '\t}\n',
            'p_client.c PutClientInServer skip KillBox for spectator',
        )
        text = replace_once(
            text,
            'extern void Teamplay_AutoJoinTeam( edict_t *self );\n\n'
            'void ClientBeginDeathmatch (edict_t *ent)\n'
            '{\n'
            '\tG_InitEdict (ent);\n\n'
            '\tInitClientResp (ent->client);\n\n'
            '\t// locate ent at a spawn point\n'
            '\tPutClientInServer (ent);\n\n'
            '\t// send effect\n'
            '\tgi.WriteByte (svc_muzzleflash);\n'
            '\tgi.WriteShort (ent-g_edicts);\n'
            '\tgi.WriteByte (MZ_LOGIN);\n'
            '\tgi.multicast (ent->s.origin, MULTICAST_PVS);\n\n'
            '\t// Teamplay: if they aren\'t assigned to a team, make them a spectator\n'
            '\tif (teamplay->value)\n'
            '\t{\n'
            '\t\tif (ent->client->pers.team)\n'
            '\t\t{\n'
            '\t\t\t// so we don\'t KillBox() ourselves\n'
            '\t\t\tent->solid = SOLID_NOT;\n'
            '\t\t\tgi.linkentity( ent );\n\n'
            '\t\t\tif (!Teamplay_ValidateJoinTeam( ent, ent->client->pers.team ))\n'
            '\t\t\t{\n'
            '\t\t\t\tent->client->pers.team = 0;\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\tif (!ent->client->pers.team)\n'
            '\t\t{\n'
            '\t\t\tif (((int)dmflags->value) & DF_AUTO_JOIN_TEAM)\n'
            '\t\t\t{\n'
            '\t\t\t\tTeamplay_AutoJoinTeam( ent );\n'
            '\t\t\t}\n'
            '\t\t\telse\n'
            '\t\t\t{\n'
            '\t\t\t\tent->movetype = MOVETYPE_NOCLIP;\n'
            '\t\t\t\tent->solid = SOLID_NOT;\n'
            '\t\t\t\tent->svflags |= SVF_NOCLIENT;\n\n'
            '\t\t\t\tent->client->pers.weapon = NULL;\n'
            '\t\t\t\tent->client->showscores = true;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tgi.bprintf (PRINT_HIGH, "%s entered the game\\n", ent->client->pers.netname);\n'
            '\t}\n',
            'extern void Teamplay_AutoJoinTeam( edict_t *self );\n'
            'extern void DeathmatchScoreboardMessage (edict_t *ent, edict_t *killer);\n\n'
            'void KPX_EnterDMSpectator (edict_t *self, qboolean send_logout)\n'
            '{\n'
            '\tint i;\n'
            '\tif (!self || !self->client)\n'
            '\t\treturn;\n'
            '\tfor (i = 1; i <= (int)maxclients->value; i++)\n'
            '\t{\n'
            '\t\tedict_t *other = &g_edicts[i];\n'
            '\t\tif (other->inuse && other->client && other->client->chase_target == self)\n'
            '\t\t{\n'
            '\t\t\t/* KPX_CHASE_DROP_HUD */\n'
            '\t\t\tother->client->chase_target = NULL;\n'
            '\t\t\tother->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\tDeathmatchScoreboardMessage (other, other->enemy);\n'
            '\t\t\tgi.unicast (other, true);\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (KPX_ValidCharIndex (self))\n'
            '\t{\n'
            '\t\tAI_UnloadCastMemory (self);\n'
            '\t\tif (self->character_index > 0)\n'
            '\t\t{\n'
            '\t\t\tlevel.characters[self->character_index] = NULL;\n'
            '\t\t\tself->character_index = 0;\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (send_logout && self->solid != SOLID_NOT)\n'
            '\t{\n'
            '\t\tgi.WriteByte (svc_muzzleflash);\n'
            '\t\tgi.WriteShort (self - g_edicts);\n'
            '\t\tgi.WriteByte (MZ_LOGOUT);\n'
            '\t\tgi.multicast (self->s.origin, MULTICAST_PVS);\n'
            '\t}\n'
            '\tself->client->kpx_dm_spectator = true;\n'
            '\tself->flags &= ~(FL_GODMODE | FL_CHASECAM);\n'
            '\tself->movetype = MOVETYPE_NOCLIP;\n'
            '\tself->solid = SOLID_NOT;\n'
            '\tself->svflags |= SVF_NOCLIENT;\n'
            '\tself->takedamage = DAMAGE_NO;\n'
            '\tself->deadflag = DEAD_NO;\n'
            '\tself->health = 100;\n'
            '\tself->client->pers.health = 100;\n'
            '\tself->viewheight = 40;\n'
            '\tself->s.angles[ROLL] = 0;\n'
            '\tself->client->ps.viewangles[ROLL] = 0;\n'
            '\tself->client->respawn_time = 0;\n'
            '\tself->s.modelindex = 0;\n'
            '\tself->s.num_parts = 0;\n'
            '\tself->s.sound = 0;\n'
            '\tself->s.effects = 0;\n'
            '\tself->s.renderfx = 0;\n'
            '\tself->s.renderfx2 = 0;\n'
            '\tself->client->pers.weapon = NULL;\n'
            '\tself->client->newweapon = NULL;\n'
            '\tself->client->ammo_index = 0;\n'
            '\tself->client->ps.gunindex = 0;\n'
            '\tself->client->weaponstate = WEAPON_READY;\n'
            '\tself->client->flashlight = false;\n'
            '\tself->client->damage_alpha = 0;\n'
            '\tself->client->bonus_alpha = 0;\n'
            '\tself->client->chase_target = NULL;\n'
            '\tself->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\tself->client->showinventory = false;\n'
            '\tself->client->showscores = true;\n'
            '\tgi.linkentity (self);\n'
            '\tDeathmatchScoreboardMessage (self, self->enemy);\n'
            '\tgi.unicast (self, true);\n'
            '}\n\n'
            'void KPX_LeaveDMSpectator (edict_t *self)\n'
            '{\n'
            '\tif (!self || !self->client)\n'
            '\t\treturn;\n'
            '\tself->client->kpx_dm_spectator = false;\n'
            '\tself->client->chase_target = NULL;\n'
            '\tself->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\tself->client->showscores = false;\n'
            '\tPutClientInServer (self);\n'
            '\tgi.WriteByte (svc_muzzleflash);\n'
            '\tgi.WriteShort (self - g_edicts);\n'
            '\tgi.WriteByte (MZ_LOGIN);\n'
            '\tgi.multicast (self->s.origin, MULTICAST_PVS);\n'
            '\tgi.bprintf (PRINT_HIGH, "%s entered the game\\n", self->client->pers.netname);\n'
            '\tClientEndServerFrame (self);\n'
            '}\n\n'
            'void ClientBeginDeathmatch (edict_t *ent)\n'
            '{\n'
            '\tG_InitEdict (ent);\n\n'
            '\tInitClientResp (ent->client);\n\n'
            '\t// locate ent at a spawn point\n'
            '\tPutClientInServer (ent);\n\n'
            '\tif (!ent->client->kpx_dm_spectator)\n'
            '\t{\n'
            '\t\t// send effect\n'
            '\t\tgi.WriteByte (svc_muzzleflash);\n'
            '\t\tgi.WriteShort (ent-g_edicts);\n'
            '\t\tgi.WriteByte (MZ_LOGIN);\n'
            '\t\tgi.multicast (ent->s.origin, MULTICAST_PVS);\n'
            '\t}\n\n'
            '\t// Teamplay: if they aren\'t assigned to a team, make them a spectator\n'
            '\tif (teamplay->value)\n'
            '\t{\n'
            '\t\tent->client->kpx_dm_spectator = false;\n'
            '\t\tif (ent->client->pers.team)\n'
            '\t\t{\n'
            '\t\t\t// so we don\'t KillBox() ourselves\n'
            '\t\t\tent->solid = SOLID_NOT;\n'
            '\t\t\tgi.linkentity( ent );\n\n'
            '\t\t\tif (!Teamplay_ValidateJoinTeam( ent, ent->client->pers.team ))\n'
            '\t\t\t{\n'
            '\t\t\t\tent->client->pers.team = 0;\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\tif (!ent->client->pers.team)\n'
            '\t\t{\n'
            '\t\t\tif (((int)dmflags->value) & DF_AUTO_JOIN_TEAM)\n'
            '\t\t\t{\n'
            '\t\t\t\tTeamplay_AutoJoinTeam( ent );\n'
            '\t\t\t}\n'
            '\t\t\telse\n'
            '\t\t\t{\n'
            '\t\t\t\tent->movetype = MOVETYPE_NOCLIP;\n'
            '\t\t\t\tent->solid = SOLID_NOT;\n'
            '\t\t\t\tent->svflags |= SVF_NOCLIENT;\n\n'
            '\t\t\t\tent->client->pers.weapon = NULL;\n'
            '\t\t\t\tent->client->showscores = true;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n'
            '\telse if (ent->client->kpx_dm_spectator)\n'
            '\t{\n'
            '\t\tKPX_EnterDMSpectator (ent, false);\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tgi.bprintf (PRINT_HIGH, "%s entered the game\\n", ent->client->pers.netname);\n'
            '\t}\n',
            'p_client.c ClientBeginDeathmatch dm_spectator',
        )
        text = replace_once(
            text,
            '\t// Ridah, make sure they have to join a team\n'
            '\tif (teamplay->value)\n'
            '\t\tent->client->pers.team = 0;\n',
            '\t// Ridah, make sure they have to join a team\n'
            '\tif (teamplay->value)\n'
            '\t\tent->client->pers.team = 0;\n'
            '\tent->client->kpx_dm_spectator = false;\n'
            '\tent->client->kpx_spec_switch_frame = 0;\n',
            'p_client.c ClientConnect reset dm_spectator',
        )
        text = replace_once(
            text,
            '\t\tif (g_edicts[i].client->chase_target == ent)\n'
            '\t\t\tg_edicts[i].client->chase_target = NULL;\n',
            '\t\tif (g_edicts[i].client->chase_target == ent)\n'
            '\t\t{\n'
            '\t\t\tg_edicts[i].client->chase_target = NULL;\n'
            '\t\t\tg_edicts[i].client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\tDeathmatchScoreboardMessage (&g_edicts[i], g_edicts[i].enemy);\n'
            '\t\t\tgi.unicast (&g_edicts[i], true);\n'
            '\t\t}\n',
            'p_client.c ClientDisconnect clear chaser pm_flags',
        )
        text = replace_once(
            text,
            '\tent->client->pers.connected = false;\n',
            '\tent->client->pers.connected = false;\n'
            '\tent->client->kpx_dm_spectator = false;\n'
            '\tent->client->kpx_spec_switch_frame = 0;\n',
            'p_client.c ClientDisconnect reset dm_spectator',
        )
        text = replace_once(
            text,
            '\tif (((client->latched_buttons|client->buttons) & BUTTON_ACTIVATE))\n',
            '\tif (ent->solid != SOLID_NOT && ((client->latched_buttons|client->buttons) & BUTTON_ACTIVATE))\n',
            'p_client.c ClientThink skip pullable for spectator',
        )
    if 'KPX_CHASE_DROP_HUD' not in text:
        text = replace_once(
            text,
            '\t\tif (other->inuse && other->client && other->client->chase_target == self)\n'
            '\t\t{\n'
            '\t\t\tother->client->chase_target = NULL;\n'
            '\t\t\tother->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t}\n',
            '\t\tif (other->inuse && other->client && other->client->chase_target == self)\n'
            '\t\t{\n'
            '\t\t\t/* KPX_CHASE_DROP_HUD */\n'
            '\t\t\tother->client->chase_target = NULL;\n'
            '\t\t\tother->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\tDeathmatchScoreboardMessage (other, other->enemy);\n'
            '\t\t\tgi.unicast (other, true);\n'
            '\t\t}\n',
            'p_client.c KPX_EnterDMSpectator chase drop hud upgrade',
        )
        text = replace_once(
            text,
            '\t\tif (g_edicts[i].client->chase_target == ent)\n'
            '\t\t{\n'
            '\t\t\tg_edicts[i].client->chase_target = NULL;\n'
            '\t\t\tg_edicts[i].client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t}\n',
            '\t\tif (g_edicts[i].client->chase_target == ent)\n'
            '\t\t{\n'
            '\t\t\tg_edicts[i].client->chase_target = NULL;\n'
            '\t\t\tg_edicts[i].client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\tDeathmatchScoreboardMessage (&g_edicts[i], g_edicts[i].enemy);\n'
            '\t\t\tgi.unicast (&g_edicts[i], true);\n'
            '\t\t}\n',
            'p_client.c ClientDisconnect chase drop hud upgrade',
        )
    if 'kpx_jumppad' not in text:
        text = replace_once(
            text,
            '\t\tpm.cmd = *ucmd;\n'
            '\t\tpm.trace = PM_trace;\n'
            '\t\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t\t// perform a 32-bit KPX pmove\n',
            '\t\tpm.cmd = *ucmd;\n'
            '\t\tif (client->kpx_jumppad && pm.s.pm_type < PM_SPECTATOR)\n'
            '\t\t{\n'
            '\t\t\tpm.cmd.forwardmove = 0;\n'
            '\t\t\tpm.cmd.sidemove = 0;\n'
            '\t\t\tpm.cmd.upmove = 0;\n'
            '\t\t}\n'
            '\t\tpm.trace = PM_trace;\n'
            '\t\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t\t// perform a 32-bit KPX pmove\n',
            'p_client.c ClientThink kpx jumppad lock',
        )
        text = replace_once(
            text,
            '\tpm.cmd = *ucmd;\n\n'
            '\tpm.trace = PM_trace;\t// adds default parms\n\n'
            '\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t// perform a pmove\n',
            '\tpm.cmd = *ucmd;\n'
            '\tif (client->kpx_jumppad && pm.s.pm_type < PM_SPECTATOR)\n'
            '\t{\n'
            '\t\tpm.cmd.forwardmove = 0;\n'
            '\t\tpm.cmd.sidemove = 0;\n'
            '\t\tpm.cmd.upmove = 0;\n'
            '\t}\n\n'
            '\tpm.trace = PM_trace;\t// adds default parms\n\n'
            '\tpm.pointcontents = gi.pointcontents;\n\n'
            '\t// perform a pmove\n',
            'p_client.c ClientThink stock jumppad lock',
        )
        text = replace_once(
            text,
            '\tent->groundentity = pm.groundentity;\n'
            '\tif (pm.groundentity)\n'
            '\t{\n'
            '\t\tent->groundentity_linkcount = pm.groundentity->linkcount;\n',
            '\tent->groundentity = pm.groundentity;\n'
            '\tif (pm.groundentity)\n'
            '\t{\n'
            '\t\tclient->kpx_jumppad = 0;\n'
            '\t\tent->groundentity_linkcount = pm.groundentity->linkcount;\n',
            'p_client.c ClientThink clear jumppad on ground',
        )
        text = replace_once(
            text,
            '\t\tcase MOD_TRIGGER_HURT:\n'
            '\t\t\tmessage = "was in the wrong place";\n'
            '\t\t\tbreak;\n',
            '\t\tcase MOD_TRIGGER_HURT:\n'
            '\t\t\tmessage = "was in the wrong place";\n'
            '\t\t\tbreak;\n'
            '\t\tcase MOD_ELECTRIC:\n'
            '\t\t\tmessage = "was electrocuted";\n'
            '\t\t\tbreak;\n',
            'p_client.c ClientObituary MOD_ELECTRIC',
        )
        text = replace_once(
            text,
            'void SP_misc_teleporter_dest (edict_t *ent);\n',
            'void SP_misc_teleporter_dest (edict_t *ent);\n\n'
            'void SP_info_box_intermission (edict_t *ent)\n'
            '{\n'
            '\t(void)ent;\n'
            '}\n',
            'p_client.c SP_info_box_intermission',
        )
    if 'KPX_StockBal_NoteDeath' not in text:
        text = replace_in_func(
            text,
            'void ClientObituary (edict_t *self, edict_t *inflictor, edict_t *attacker)\n',
            '\t\tmod = meansOfDeath & ~MOD_FRIENDLY_FIRE;\n',
            '\t\tmod = meansOfDeath & ~MOD_FRIENDLY_FIRE;\n'
            '\t\tif (deathmatch->value && mod != MOD_TELEFRAG)\n'
            '\t\t\tKPX_StockBal_NoteDeath (self);\n',
            'p_client.c ClientObituary note death',
        )
    if 'KPX_StockBal_OnDisconnect' not in text:
        text = replace_in_func(
            text,
            'void ClientDisconnect (edict_t *ent)\n',
            '\tent->client->kpx_dm_spectator = false;\n',
            '\tKPX_StockBal_OnDisconnect (ent);\n'
            '\tent->client->kpx_dm_spectator = false;\n',
            'p_client.c ClientDisconnect auto-balance reset',
        )
    if 'KPX_PrintKillerStats' not in text:
        text = replace_once(
            text,
            'void ClientObituary (edict_t *self, edict_t *inflictor, edict_t *attacker)\n',
            'static void KPX_PrintKillerStats (edict_t *victim, edict_t *attacker)\n'
            '{\n'
            '\tqboolean\tshow_health;\n'
            '\tqboolean\tshow_armor;\n'
            '\tgitem_t\t\t*it;\n'
            '\tint\t\t\thead_val = 0, body_val = 0, legs_val = 0;\n'
            '\tconst char\t*head_tag = NULL, *body_tag = NULL, *legs_tag = NULL;\n'
            '\tint\t\t\thas_armor = 0;\n'
            '\tchar\t\tbuf[256];\n'
            '\tsize_t\t\tpos;\n'
            '\n'
            '\tif (!victim || !victim->client || !attacker || !attacker->client)\n'
            '\t\treturn;\n'
            '\tshow_health = (sv_killer_health && sv_killer_health->value != 0.0f) ? true : false;\n'
            '\tshow_armor = (sv_killer_armor && sv_killer_armor->value != 0.0f) ? true : false;\n'
            '\tif (!show_health && !show_armor)\n'
            '\t\treturn;\n'
            '\n'
            '\tif (show_armor)\n'
            '\t{\n'
            '\t\tit = FindItem ("Helmet Armor Heavy");\n'
            '\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t{\n'
            '\t\t\thead_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\thead_tag = "HH";\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tit = FindItem ("Helmet Armor");\n'
            '\t\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t\t{\n'
            '\t\t\t\thead_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\t\thead_tag = "LH";\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\n'
            '\t\tit = FindItem ("Jacket Armor Heavy");\n'
            '\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t{\n'
            '\t\t\tbody_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\tbody_tag = "HB";\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tit = FindItem ("Jacket Armor");\n'
            '\t\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tbody_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\t\tbody_tag = "LB";\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\n'
            '\t\tit = FindItem ("Legs Armor Heavy");\n'
            '\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t{\n'
            '\t\t\tlegs_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\tlegs_tag = "HL";\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tit = FindItem ("Legs Armor");\n'
            '\t\t\tif (it && attacker->client->pers.inventory[ITEM_INDEX(it)] > 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tlegs_val = attacker->client->pers.inventory[ITEM_INDEX(it)];\n'
            '\t\t\t\tlegs_tag = "LL";\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\n'
            '\t\thas_armor = (head_tag || body_tag || legs_tag) ? 1 : 0;\n'
            '\t}\n'
            '\n'
            '\tif (show_health && !has_armor)\n'
            '\t{\n'
            '\t\tgi.cprintf (victim, PRINT_MEDIUM, "%s had %i health\\n", attacker->client->pers.netname, attacker->health);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tif (!show_health && !has_armor)\n'
            '\t\treturn;\n'
            '\n'
            '\tCom_sprintf (buf, sizeof(buf), "%s had ", attacker->client->pers.netname);\n'
            '\tif (show_health)\n'
            '\t{\n'
            '\t\tpos = strlen (buf);\n'
            '\t\tCom_sprintf (buf + pos, sizeof(buf) - pos, "+ %i", attacker->health);\n'
            '\t}\n'
            '\tif (head_tag)\n'
            '\t{\n'
            '\t\tpos = strlen (buf);\n'
            '\t\tCom_sprintf (buf + pos, sizeof(buf) - pos, "%s%s %i", show_health ? "  " : "", head_tag, head_val);\n'
            '\t}\n'
            '\tif (body_tag)\n'
            '\t{\n'
            '\t\tpos = strlen (buf);\n'
            '\t\tCom_sprintf (buf + pos, sizeof(buf) - pos, "%s%s %i", (show_health || head_tag) ? "  " : "", body_tag, body_val);\n'
            '\t}\n'
            '\tif (legs_tag)\n'
            '\t{\n'
            '\t\tpos = strlen (buf);\n'
            '\t\tCom_sprintf (buf + pos, sizeof(buf) - pos, "%s%s %i", (show_health || head_tag || body_tag) ? "  " : "", legs_tag, legs_val);\n'
            '\t}\n'
            '\n'
            '\tgi.cprintf (victim, PRINT_MEDIUM, "%s\\n", buf);\n'
            '}\n\n'
            'void ClientObituary (edict_t *self, edict_t *inflictor, edict_t *attacker)\n',
            'p_client.c KPX_PrintKillerStats helper',
        )
        text = replace_once(
            text,
            '\t\t\t\tgi.bprintf (PRINT_MEDIUM,"%s %s %s%s\\n", self->client->pers.netname, message, attacker->client->pers.netname, message2);\n'
            '\t\t\t\tif (deathmatch->value)\n'
            '\t\t\t\t{\n',
            '\t\t\t\tgi.bprintf (PRINT_MEDIUM,"%s %s %s%s\\n", self->client->pers.netname, message, attacker->client->pers.netname, message2);\n'
            '\t\t\t\tif (deathmatch->value)\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\tKPX_PrintKillerStats (self, attacker);\n',
            'p_client.c ClientObituary KPX_PrintKillerStats call',
        )
    if 'KPX_TEAMPLAY_COLORED_SKINS' not in text:
        text = replace_once(
            text,
            '\t\tstatic char *valid_models[] = { "female_chick", "male_thug", "male_runt", NULL };\n'
            '\t\tstatic char *valid_skinsets[][2][2][2] =\n\n'
            '\t\t\t// ordering here is {"LEGS", "BODY"}\n'
            '\t\t\t{\n'
            '\t\t\t\t{\t// Bitch\n'
            '\t\t\t\t\t{{"056","057"}, {"056","058"}},\t\t// Team 1\n'
            '\t\t\t\t\t{{"033","032"}, {"031","031"}}\t\t// Team 2\n'
            '\t\t\t\t},\n'
            '\t\t\t\t{\t// Thug\n'
            '\t\t\t\t\t{{"057","056"}, {"058","091"}},\n'
            '\t\t\t\t\t{{"031","031"}, {"032","035"}}\n'
            '\t\t\t\t},\n'
            '\t\t\t\t{\t// Runt\n'
            '\t\t\t\t\t{{"058","056"}, {"057","056"}},\n'
            '\t\t\t\t\t{{"031","030"}, {"032","031"}}\n'
            '\t\t\t\t}\n'
            '\t\t\t};\n',
            '\t\t/* KPX_TEAMPLAY_COLORED_SKINS: always use distinct team-colored body skins\n'
            '\t\t   (matches MonkeyMod/JoyBots; avoids grey/black 057 & 031 Bitch variants). */\n'
            '\t\tstatic char *valid_models[] = { "female_chick", "male_thug", "male_runt", NULL };\n'
            '\t\tstatic char *valid_skinsets[][2][2] =\n'
            '\t\t\t// ordering here is {"LEGS", "BODY"}\n'
            '\t\t\t{\n'
            '\t\t\t\t{\t// Bitch\n'
            '\t\t\t\t\t{"056","058"},\t\t// Team 1 (Dragons - red jacket)\n'
            '\t\t\t\t\t{"033","032"}\t\t// Team 2 (Nikki\'s Boyz - yellow vest)\n'
            '\t\t\t\t},\n'
            '\t\t\t\t{\t// Thug\n'
            '\t\t\t\t\t{"058","091"},\n'
            '\t\t\t\t\t{"031","031"}\n'
            '\t\t\t\t},\n'
            '\t\t\t\t{\t// Runt\n'
            '\t\t\t\t\t{"058","056"},\n'
            '\t\t\t\t\t{"031","030"}\n'
            '\t\t\t\t}\n'
            '\t\t\t};\n',
            'p_client.c teamplay colored valid_skinsets',
        )
        text = replace_once(
            text,
            '\t\tif (!valid)\n'
            '\t\t{\t// assign a random model\n'
            '\t\t\tmodel_index = -1;\n\n'
            '\t\t\t// look for a gender match\n'
            '\t\t\twhile (valid_models[i])\n',
            '\t\tif (!valid)\n'
            '\t\t{\t// assign a random model\n'
            '\t\t\tmodel_index = -1;\n'
            '\t\t\ti = 0;\n\n'
            '\t\t\t// look for a gender match\n'
            '\t\t\twhile (valid_models[i])\n',
            'p_client.c teamplay gender match loop reset',
        )
        text = replace_once(
            text,
            '\t\t// check that skin is valid\n'
            '\t\tskin = strrchr( s, \'/\' ) + 1;\n'
            '\t\tskin[3] = skin[7] = \'\\0\';\n\n'
            '\t\tbody = &skin[4];\n'
            '\t\tlegs = &skin[8];\n\n'
            '\t\tvalid = false;\n\n'
            '\t\tfor (i=0; i<2; i++)\n'
            '\t\t{\n'
            '\t\t\tif (\t!Q_stricmp( body, valid_skinsets[model_index][ent->client->pers.team-1][i][1] )\n'
            '\t\t\t\t&&\t!Q_stricmp( legs, valid_skinsets[model_index][ent->client->pers.team-1][i][0] ))\n'
            '\t\t\t{\n'
            '\t\t\t\tvalid = true;\n'
            '\t\t\t\tbreak;\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\tif (!valid)\n'
            '\t\t{\t// Assign a random skin for this model\n'
            '\t\t\ti = rand()%2;\n\n'
            '\t\t\tstrcpy( body, valid_skinsets[model_index][ent->client->pers.team-1][i][1] );\n'
            '\t\t\tstrcpy( legs, valid_skinsets[model_index][ent->client->pers.team-1][i][0] );\n'
            '\t\t}\n\n'
            '\t\tskin[3] = skin[7] = \' \';\n\n'
            '\t\t// paste the skin into the tempstr\n'
            '\t\tstrcat( tempstr, "/" );\n'
            '\t\tstrcat( tempstr, skin );\n',
            '\t\t// Always assign the team-colored body and legs while preserving custom head skin\n'
            '\t\t{\n'
            '\t\t\tint team_idx = ent->client->pers.team - 1;\n'
            '\t\t\tchar head[16];\n'
            '\t\t\tsize_t hlen = 0;\n'
            '\t\t\tif (team_idx < 0 || team_idx > 1)\n'
            '\t\t\t\tteam_idx = 0;\n'
            '\t\t\tskin = strrchr( s, \'/\' );\n'
            '\t\t\tif (skin)\n'
            '\t\t\t{\n'
            '\t\t\t\tskin++;\n'
            '\t\t\t\twhile (skin[hlen] && skin[hlen] != \' \' && hlen + 1 < sizeof(head))\n'
            '\t\t\t\t{\n'
            '\t\t\t\t\thead[hlen] = skin[hlen];\n'
            '\t\t\t\t\thlen++;\n'
            '\t\t\t\t}\n'
            '\t\t\t}\n'
            '\t\t\thead[hlen] = \'\\0\';\n'
            '\t\t\tif (!valid || hlen == 0)\n'
            '\t\t\t\tstrcpy( head, "001" );\n'
            '\t\t\tbody = valid_skinsets[model_index][team_idx][1];\n'
            '\t\t\tlegs = valid_skinsets[model_index][team_idx][0];\n'
            '\t\t\tCom_sprintf( tempstr, sizeof(tempstr), "%s/%s %s %s",\n'
            '\t\t\t\tvalid_models[model_index], head, body, legs );\n'
            '\t\t}\n',
            'p_client.c teamplay enforce colored body/legs',
        )
    return text


def patch_p_view_c(text):
    if 'KPX_SetClientPmoveOrigin' not in text:
        text = replace_once(
            text,
            '\tfor (i=0 ; i<3 ; i++)\n\t{\n'
            '\t\tcurrent_client->ps.pmove.origin[i] = ent->s.origin[i]*8.0;\n'
            '\t\tcurrent_client->ps.pmove.velocity[i] = ent->velocity[i]*8.0;\n'
            '\t}\n',
            '\tKPX_SetClientPmoveOrigin (current_client, ent->s.origin);\n'
            '\tKPX_SetClientPmoveVelocity (current_client, ent->velocity);\n',
            'p_view.c ClientEndServerFrame',
        )
    if 'KPX_RF2_RELOADING' not in text:
        text = replace_once(
            text,
            '\tif (ent->health <= 0)\n\t\treturn;\n',
            '\tif (ent->health <= 0)\n\t{\n\t\tent->s.renderfx2 &= ~(1 << 16);\n\t\treturn;\n\t}\n',
            'p_view.c dead clear reload flag',
        )
        text = replace_once(
            text,
            '\tif (deathmatch->value && teamplay->value && ent->client->pers.bagcash)\n'
            '\t{\n'
            '\t\tent->s.renderfx2 |= RF2_MONEYBAG;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tent->s.renderfx2 &= ~RF2_MONEYBAG;\n'
            '\t}\n',
            '\tif (deathmatch->value && teamplay->value && ent->client->pers.bagcash)\n'
            '\t{\n'
            '\t\tent->s.renderfx2 |= RF2_MONEYBAG;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tent->s.renderfx2 &= ~RF2_MONEYBAG;\n'
            '\t}\n\n'
            '\t/* KPX_RF2_RELOADING (bit 16): authoritative 3rd-person reload indicator, ignored by retail clients */\n'
            '\tif (ent->client->weaponstate == WEAPON_RELOADING ||\n'
            '\t\tent->client->weaponstate == WEAPON_RELOADING_SPISTOL ||\n'
            '\t\tent->client->weaponstate == WEAPON_RELOAD_CYCLE)\n'
            '\t\tent->s.renderfx2 |= (1 << 16);\n'
            '\telse\n'
            '\t\tent->s.renderfx2 &= ~(1 << 16);\n',
            'p_view.c RF2_RELOADING flag',
        )
    return text


def patch_p_hud_c(text):
    if 'KPX_MAX_LAYOUT' not in text:
        text = replace_once(
            text,
            '\tent->client->ps.pmove.origin[0] = level.intermission_origin[0]*8;\n'
            '\tent->client->ps.pmove.origin[1] = level.intermission_origin[1]*8;\n'
            '\tent->client->ps.pmove.origin[2] = level.intermission_origin[2]*8;\n',
            '\tKPX_SetClientPmoveOrigin (ent->client, level.intermission_origin);\n',
            'p_hud.c MoveClientToIntermission',
        )
        text = replace_once(
            text,
            '\tplayer->client->ps.pmove.origin[0] = player->s.origin[0]*8;\n'
            '\tplayer->client->ps.pmove.origin[1] = player->s.origin[1]*8;\n'
            '\tplayer->client->ps.pmove.origin[2] = player->s.origin[2]*8;\n',
            '\tKPX_SetClientPmoveOrigin (player->client, player->s.origin);\n',
            'p_hud.c EndCutScene',
        )
        text = replace_exact(
            text,
            '\tent->client->ps.pmove.origin[0] = level.cut_scene_origin[0]*8;\n'
            '\tent->client->ps.pmove.origin[1] = level.cut_scene_origin[1]*8;\n'
            '\tent->client->ps.pmove.origin[2] = level.cut_scene_origin[2]*8;\n',
            '\tKPX_SetClientPmoveOrigin (ent->client, level.cut_scene_origin);\n',
            3,
            'p_hud.c CutScene pmove.origin',
        )
        text = replace_once(
            text,
            'void GrabDaLootScoreboardMessage (edict_t *ent, edict_t *killer)\n{\n'
            '\tchar\tentry[1024];\n\tchar\tstring[1400];\n',
            'void GrabDaLootScoreboardMessage (edict_t *ent, edict_t *killer)\n{\n'
            '\tchar\tentry[1024];\n\tchar\tstring[KPX_MAX_LAYOUT];\n'
            '\tint\t\tmax_layout = kpx_active ? (KPX_MAX_LAYOUT - 256) : 1024;\n',
            'p_hud.c GrabDaLootScoreboardMessage buf',
        )
        text = replace_once(
            text,
            'void DeathmatchScoreboardMessage (edict_t *ent, edict_t *killer)\n{\n'
            '\tchar\tentry[1024];\n\tchar\tstring[1400];\n',
            'void DeathmatchScoreboardMessage (edict_t *ent, edict_t *killer)\n{\n'
            '\tchar\tentry[1024];\n\tchar\tstring[KPX_MAX_LAYOUT];\n'
            '\tint\t\tmax_layout = kpx_active ? (KPX_MAX_LAYOUT - 256) : 1024;\n',
            'p_hud.c DeathmatchScoreboardMessage buf',
        )
        text = replace_exact(text, 'if (stringlength + j > 1024)', 'if (stringlength + j > max_layout)', 3, 'p_hud.c max_layout gt')
        text = replace_once(text, 'if ((stringlength + 30 < 1024) && realtotal > total)', 'if ((stringlength + 30 < max_layout) && realtotal > total)', 'p_hud.c max_layout +30')
        text = replace_once(text, 'if (stringlength + j < 1024)', 'if (stringlength + j < max_layout)', 'p_hud.c max_layout lt')
        text = replace_exact(text, 'CS_ITEMS+', 'KPX_CS_ITEMS()+', 3, 'p_hud.c CS_ITEMS')
    if 'kpx_dm_spectator' not in text:
        text = replace_once(
            text,
            '\t// sort the clients by score\n'
            '\ttotal = 0;\n'
            '\tfor (i=0 ; i<game.maxclients ; i++)\n'
            '\t{\n'
            '\t\tcl_ent = g_edicts + 1 + i;\n'
            '\t\tif (!cl_ent->inuse)\n'
            '\t\t\tcontinue;\n',
            '\tstring[0] = 0;\n'
            '\tstringlength = 0;\n\n'
            '\tif (ent->client->chase_target && ent->client->chase_target->client)\n'
            '\t{\n'
            '\t\tent->client->update_chase = false;\n'
            '\t\tCom_sprintf (entry, sizeof(entry), "xm -80 yb -68 dmstr 773 \\"Chasing %s\\" xm -230 yb -40 dmstr 552 \\".. use [ and ] to cycle, ACTIVATE to disable ..\\" ",\n'
            '\t\t\tent->client->chase_target->client->pers.netname);\n'
            '\t\tj = (int)strlen(entry);\n'
            '\t\tif (stringlength + j < max_layout)\n'
            '\t\t{\n'
            '\t\t\tstrcpy (string + stringlength, entry);\n'
            '\t\t\tstringlength += j;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tif (!ent->client->showscores && !level.intermissiontime && (ent->client->kpx_dm_spectator || ent->client->chase_target))\n'
            '\t\tgoto kpx_dm_skipscores;\n\n'
            '\t// sort the clients by score\n'
            '\ttotal = 0;\n'
            '\tfor (i=0 ; i<game.maxclients ; i++)\n'
            '\t{\n'
            '\t\tcl_ent = g_edicts + 1 + i;\n'
            '\t\tif (!cl_ent->inuse || (cl_ent->client && cl_ent->client->kpx_dm_spectator && !level.intermissiontime))\n'
            '\t\t\tcontinue;\n',
            'p_hud.c DeathmatchScoreboardMessage spec filter',
        )
        text = replace_once(
            text,
            '\t// print level name and exit rules\n'
            '\tstring[0] = 0;\n\n'
            '\tstringlength = strlen(string);\n',
            '\t// print level name and exit rules (keep any chasecam banner written above)\n',
            'p_hud.c DeathmatchScoreboardMessage preserve chase header',
        )
        text = replace_once(
            text,
            '\tif ((stringlength + 30 < max_layout) && realtotal > total)\n'
            '\t{\n'
            '\t\tCom_sprintf (entry, sizeof(entry),\n'
            '\t\t\t"yv %i dmstr 999 \\" ( %i total players )\\" ",\n'
            '\t\t\t-60+total*16, realtotal );\n\n'
            '\t\tj = strlen(entry);\n'
            '\t\tif (stringlength + j < max_layout)\n'
            '\t\t{\n'
            '\t\t\tstrcpy (string + stringlength, entry);\n'
            '\t\t\tstringlength += j;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tgi.WriteByte (svc_layout);\n'
            '\tgi.WriteString (string);\n'
            '}\n',
            '\tif ((stringlength + 30 < max_layout) && realtotal > total)\n'
            '\t{\n'
            '\t\tCom_sprintf (entry, sizeof(entry),\n'
            '\t\t\t"yv %i dmstr 999 \\" ( %i total players )\\" ",\n'
            '\t\t\t-60+total*16, realtotal );\n\n'
            '\t\tj = strlen(entry);\n'
            '\t\tif (stringlength + j < max_layout)\n'
            '\t\t{\n'
            '\t\t\tstrcpy (string + stringlength, entry);\n'
            '\t\t\tstringlength += j;\n'
            '\t\t}\n'
            '\t}\n\n'
            'kpx_dm_skipscores:\n'
            '\tif (ent->client->kpx_dm_spectator && !ent->client->chase_target && !level.intermissiontime)\n'
            '\t{\n'
            '\t\tstatic const char *spec1 = "[SPECTATING - hit ACTIVATE to chase]";\n'
            '\t\tstatic const char *spec2 = "[use \'join\' or a weapon key to play]";\n'
            '\t\tCom_sprintf (entry, sizeof(entry),\n'
            '\t\t\t"xm %i yb -68 dmstr 773 \\"%s\\" xm %i yb -44 dmstr 552 \\"%s\\" ",\n'
            '\t\t\t-5 * (int)strlen(spec1), spec1, -5 * (int)strlen(spec2), spec2);\n'
            '\t\tj = (int)strlen(entry);\n'
            '\t\tif (stringlength + j < max_layout)\n'
            '\t\t{\n'
            '\t\t\tstrcpy (string + stringlength, entry);\n'
            '\t\t\tstringlength += j;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tgi.WriteByte (svc_layout);\n'
            '\tgi.WriteString (string);\n'
            '}\n',
            'p_hud.c DeathmatchScoreboardMessage spec footer',
        )
        text = replace_once(
            text,
            '\t\tif (!ent->client->chase_target)\n'
            '\t\t\treturn;\n',
            '\t\tif (!ent->client->chase_target && !ent->client->kpx_dm_spectator)\n'
            '\t\t\treturn;\n',
            'p_hud.c Cmd_Score_f spec refresh',
        )
        text = replace_once(
            text,
            '\t\tif (ent->client->pers.health <= 0 || level.intermissiontime\n'
            '\t\t\t|| ent->client->showscores)\n',
            '\t\tif (ent->client->pers.health <= 0 || level.intermissiontime\n'
            '\t\t\t|| ent->client->showscores || ent->client->kpx_dm_spectator)\n',
            'p_hud.c G_SetStats spec layout',
        )
    return text


def patch_vehicles_c(text):
    if 'kpx_PmoveEx' in text:
        return text
    old_veh = (
        '\tfor (i=0 ; i<3 ; i++)\n'
        '\t{\n'
        '\t\tpm->s.origin[i] = vehicle->origin[i]*8;\n'
        '\t\tpm->s.velocity[i] = vehicle->velocity[i]*8;\n'
        '\t}\n\n'
        '\t// perform a pmove\n'
        '\tgi.Pmove (pm);\n\n'
        '\t// save results of pmove\n'
        '\tclient->ps.pmove = pm->s;\n'
        '\tclient->old_pmove = pm->s;\n\n'
        '\tfor (i=0 ; i<3 ; i++)\n'
        '\t{\n'
        '\t\tvehicle->origin[i] = pm->s.origin[i]*0.125;\n'
        '\t\tvehicle->velocity[i] = pm->s.velocity[i]*0.125;\n'
        '\t}\n'
    )
    new_veh = (
        '\tif (kpx_active && kpx_PmoveEx)\n'
        '\t{\n'
        '\t\tint org32[3], vel32[3];\n\n'
        '\t\tfor (i=0 ; i<3 ; i++)\n'
        '\t\t{\n'
        '\t\t\torg32[i] = KPX_FloatToCoord32 (vehicle->origin[i]);\n'
        '\t\t\tvel32[i] = KPX_FloatToCoord32 (vehicle->velocity[i]);\n'
        '\t\t\tpm->s.origin[i] = KPX_ClampShort (org32[i]);\n'
        '\t\t\tpm->s.velocity[i] = KPX_ClampShort (vel32[i]);\n'
        '\t\t}\n\n'
        '\t\t// perform a 32-bit KPX pmove\n'
        '\t\tkpx_PmoveEx (pm, org32, vel32);\n\n'
        '\t\t// save results of pmove\n'
        '\t\tclient->ps.pmove = pm->s;\n'
        '\t\tclient->old_pmove = pm->s;\n'
        '\t\tfor (i=0 ; i<3 ; i++)\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_pmove.origin[i] = org32[i];\n'
        '\t\t\tclient->kpx_pmove.velocity[i] = vel32[i];\n'
        '\t\t\tclient->kpx_old_pmove.origin[i] = org32[i];\n'
        '\t\t\tclient->kpx_old_pmove.velocity[i] = vel32[i];\n'
        '\t\t\tclient->ps.pmove.origin[i] = KPX_ClampShort (org32[i]);\n'
        '\t\t\tclient->ps.pmove.velocity[i] = KPX_ClampShort (vel32[i]);\n'
        '\t\t\tclient->old_pmove.origin[i] = client->ps.pmove.origin[i];\n'
        '\t\t\tclient->old_pmove.velocity[i] = client->ps.pmove.velocity[i];\n'
        '\t\t\tvehicle->origin[i] = org32[i]*0.125f;\n'
        '\t\t\tvehicle->velocity[i] = vel32[i]*0.125f;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        + old_veh +
        '\t}\n'
    )
    return replace_once(text, old_veh, new_veh, 'vehicles.c Veh_PerformMove')


def patch_g_save_c(text):
    if 'g_weapon_cancel' not in text:
        text = replace_once(
            text,
            '\tg_select_empty = gi.cvar ("g_select_empty", "0", CVAR_ARCHIVE);\n',
            '\tg_select_empty = gi.cvar ("g_select_empty", "0", CVAR_ARCHIVE);\n'
            '\tg_weapon_cancel = gi.cvar ("g_weapon_cancel", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);\n',
            'g_save.c InitGame g_weapon_cancel',
        )
    if 'dm_lightramp' not in text:
        text = replace_once(
            text,
            '\tg_weapon_cancel = gi.cvar ("g_weapon_cancel", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);\n',
            '\tg_weapon_cancel = gi.cvar ("g_weapon_cancel", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);\n'
            '\tdm_lightramp = gi.cvar ("dm_lightramp", "1", 0);\n'
            '\tdm_cast_bum = gi.cvar ("dm_cast_bum", "1", 0);\n'
            '\tdm_cast = gi.cvar ("dm_cast", kpx_active ? "1" : "0", 0);\n',
            'g_save.c InitGame dm_lightramp/dm_cast',
        )
    if 'sv_reload_cancel' not in text:
        text = replace_once(
            text,
            '\tg_weapon_cancel = gi.cvar ("g_weapon_cancel", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);\n',
            '\tg_weapon_cancel = gi.cvar ("g_weapon_cancel", "1", CVAR_SERVERINFO | CVAR_ARCHIVE);\n'
            '\tsv_reload_cancel = gi.cvar ("sv_reload_cancel", g_weapon_cancel->value ? "1" : "0", CVAR_SERVERINFO);\n'
            '\tg_weapon_cancel->modified = false;\n'
            '\tsv_reload_cancel->modified = false;\n',
            'g_save.c InitGame sv_reload_cancel',
        )
    if 'dm_jumppad_lock' not in text:
        text = replace_once(
            text,
            '\tdm_cast = gi.cvar ("dm_cast", kpx_active ? "1" : "0", 0);\n',
            '\tdm_cast = gi.cvar ("dm_cast", kpx_active ? "1" : "0", 0);\n'
            '\tdm_jumppad_lock = gi.cvar ("dm_jumppad_lock", "1", 0);\n'
            '\tdm_props = gi.cvar ("dm_props", "1", 0);\n'
            '\tdm_modern_entities = gi.cvar ("dm_modern_entities", "1", 0);\n'
            '\tkpx_props_cvar = gi.cvar ("props", "1", CVAR_ARCHIVE);\n'
            '\tgi.cvar ("sv_kpx_vr_cmds", "1", 0);\n',
            'g_save.c InitGame modern mp cvars',
        )
    if 'sv_no_weapon_rng' not in text:
        text = replace_once(
            text,
            '\tkpx_props_cvar = gi.cvar ("props", "1", CVAR_ARCHIVE);\n'
            '\tgi.cvar ("sv_kpx_vr_cmds", "1", 0);\n',
            '\tkpx_props_cvar = gi.cvar ("props", "1", CVAR_ARCHIVE);\n'
            '\tsv_no_weapon_rng = gi.cvar ("sv_no_weapon_rng", "1", 0);\n'
            '\tsv_melee_balance = gi.cvar ("sv_melee_balance", "1", 0);\n'
            '#ifdef KPX_ENABLE_VISUAL_ARMOR\n'
            '\tsv_visual_armor = gi.cvar ("sv_visual_armor", "1", 0);\n'
            '#endif\n'
            '\tsv_killer_armor = gi.cvar ("sv_killer_armor", "1", 0);\n'
            '\tsv_killer_health = gi.cvar ("sv_killer_health", "1", 0);\n'
            '\tsv_respawn_time = gi.cvar ("sv_respawn_time", "1.0", 0);\n'
            '\tsv_item_timers = gi.cvar ("sv_item_timers", "1", 0);\n'
            '\tsv_respawn_armor = gi.cvar ("sv_respawn_armor", "-1", 0);\n'
            '\tsv_respawn_health = gi.cvar ("sv_respawn_health", "-1", 0);\n'
            '\tsv_respawn_mods = gi.cvar ("sv_respawn_mods", "-1", 0);\n'
            '\tsv_respawn_weapons = gi.cvar ("sv_respawn_weapons", "-1", 0);\n'
            '\tsv_respawn_ammo = gi.cvar ("sv_respawn_ammo", "-1", 0);\n'
            '\tsv_respawn_powerups = gi.cvar ("sv_respawn_powerups", "-1", 0);\n'
            '\tsv_activate_range = gi.cvar ("sv_activate_range", "1", 0);\n'
            '\tsv_stealth_doors = gi.cvar ("sv_stealth_doors", "1", 0);\n'
            '\tsv_pull_doors = gi.cvar ("sv_pull_doors", "1", 0);\n'
            '\tsv_melee_cone = gi.cvar ("sv_melee_cone", "1", 0);\n'
            '\tsv_flame_hit = gi.cvar ("sv_flame_hit", "1", 0);\n'
            '\tsv_magmod_drop_invuln = gi.cvar ("sv_magmod_drop_invuln", "1", 0);\n'
            '\tsv_persist_pistol_mods = gi.cvar ("sv_persist_pistol_mods", "1", 0);\n'
            '\tg_props_model = gi.cvar ("g_props_model", "1", 0);\n'
            '\tg_entity_scale = gi.cvar ("g_entity_scale", "1", 0);\n'
            '\tsv_allow_dm_entities = gi.cvar ("sv_allow_dm_entities", "1", 0);\n'
            '\tg_unrestricted_keys = gi.cvar ("g_unrestricted_keys", "1", 0);\n'
            '\tg_rat_no_damage = gi.cvar ("g_rat_no_damage", "1", 0);\n'
            '\tsv_dm_cutscenes = gi.cvar ("sv_dm_cutscenes", "1", 0);\n'
            '\tsv_dm_spawn_fix = gi.cvar ("sv_dm_spawn_fix", "1", 0);\n'
            '\tcl_taunt_anim_fix = gi.cvar ("cl_taunt_anim_fix", "1", 0);\n'
            '\tsv_fall_impact = gi.cvar ("sv_fall_impact", "1", 0);\n'
            '\tbm_cash_transfer = gi.cvar ("bm_cash_transfer", "1", 0);\n'
            '\tbm_cash_models = gi.cvar ("bm_cash_models", "1", 0);\n'
            '\tbm_team_grenades = gi.cvar ("bm_team_grenades", "1", 0);\n'
            '\tbm_cash_particles = gi.cvar ("bm_cash_particles", "1", 0);\n'
            '\tbm_bag_return_near = gi.cvar ("bm_bag_return_near", "1", 0);\n'
            '\tbm_bag_return_auto = gi.cvar ("bm_bag_return_auto", "1", 0);\n'
            '\tcl_bm_winner = gi.cvar ("cl_bm_winner", "1", 0);\n'
            '\tbm_team_softcoll = gi.cvar ("bm_team_softcoll", "1", 0);\n'
            '\tsv_team_outline = gi.cvar ("sv_team_outline", "0", 0);\n',
            'g_save.c InitGame kpx gameplay cvars',
        )
    if 'sv_auto_balance' not in text:
        text = replace_once(
            text,
            '\tsv_team_outline = gi.cvar ("sv_team_outline", "0", 0);\n',
            '\tsv_team_outline = gi.cvar ("sv_team_outline", "0", 0);\n'
            '\tsv_auto_balance = gi.cvar ("sv_auto_balance", "1", 0);\n'
            '\tgi.cvar ("sv_kpx_vr_cmds", "1", 0);\n'
            '\tKPX_StockBal_Init ();\n',
            'g_save.c InitGame sv_auto_balance',
        )
    if 'kpx_limits.max_edicts' in text:
        return text
    text = replace_once(
        text,
        '\tmaxentities = gi.cvar ("maxentities", /*"1024"*/"2048", CVAR_LATCH);\n',
        '\tif (kpx_active)\n'
        '\t{\n'
        '\t\tchar default_maxent[16];\n'
        '\t\tsprintf(default_maxent, "%i", kpx_limits.max_edicts);\n'
        '\t\tmaxentities = gi.cvar ("maxentities", default_maxent, CVAR_LATCH);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tmaxentities = gi.cvar ("maxentities", /*"1024"*/"2048", CVAR_LATCH);\n'
        '\t}\n',
        'g_save.c InitGame maxentities',
    )
    text = replace_once(
        text,
        '\tgame.maxentities = maxentities->value;\n'
        '\tg_edicts =  gi.TagMalloc (game.maxentities * sizeof(g_edicts[0]), TAG_GAME);\n',
        '\tgame.maxentities = maxentities->value;\n'
        '\tif (kpx_active)\n'
        '\t{\n'
        '\t\tif (game.maxentities > kpx_limits.max_edicts)\n'
        '\t\t\tgame.maxentities = kpx_limits.max_edicts;\n'
        '\t\tif (game.maxentities < MAX_EDICTS)\n'
        '\t\t\tgame.maxentities = MAX_EDICTS;\n'
        '\t}\n'
        '\tg_edicts =  gi.TagMalloc (game.maxentities * sizeof(g_edicts[0]), TAG_GAME);\n',
        'g_save.c InitGame maxentities clamp',
    )
    text = replace_once(
        text,
        '\tfread (client, sizeof(*client), 1, f);\n',
        '\tif (kp_retail_mode)\n'
        '\t{\n'
        '\t\tmemset (client, 0, sizeof(*client));\n'
        '\t\tfread (client, KP_RETAIL_GCLIENT_SIZE, 1, f);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tfread (client, sizeof(*client), 1, f);\n'
        '\t}\n',
        'g_save.c ReadClient retail size',
    )
    text = replace_once(
        text,
        '\tfor (field=clientfields ; field->name ; field++)\n'
        '\t{\n'
        '\t\tReadField (f, field, (byte *)client);\n'
        '\t}\n',
        '\tfor (field=clientfields ; field->name ; field++)\n'
        '\t{\n'
        '\t\tReadField (f, field, (byte *)client);\n'
        '\t}\n'
        '\tif (kp_retail_mode)\n'
        '\t{\n'
        '\t\tint k;\n'
        '\t\tfor (k = 0; k < 3; k++)\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_pmove.origin[k] = client->ps.pmove.origin[k];\n'
        '\t\t\tclient->kpx_pmove.velocity[k] = client->ps.pmove.velocity[k];\n'
        '\t\t\tclient->kpx_old_pmove.origin[k] = client->old_pmove.origin[k];\n'
        '\t\t\tclient->kpx_old_pmove.velocity[k] = client->old_pmove.velocity[k];\n'
        '\t\t}\n'
        '\t}\n',
        'g_save.c ReadClient kpx sync',
    )
    text = replace_once(
        text,
        '\t\tif (entnum == -1)\n\t\t\tbreak;\n\t\tif (entnum >= globals.num_edicts)\n',
        '\t\tif (entnum == -1)\n\t\t\tbreak;\n'
        '\t\tif (entnum < 0 || entnum >= game.maxentities)\n'
        '\t\t{\n'
        '\t\t\tfclose (f);\n'
        '\t\t\tgi.error ("ReadLevel: bad entnum %i", entnum);\n'
        '\t\t}\n'
        '\t\tif (entnum >= globals.num_edicts)\n',
        'g_save.c ReadLevel bounds',
    )
    if 'KPX_FlashlightOnLoadLevel' not in text:
        text = replace_once(
            text,
            '\t\t\te->flags &= ~FL_FOLLOWING;\n\t\t}\n\t}\n\n}',
            '\t\t\te->flags &= ~FL_FOLLOWING;\n\t\t}\n\t}\n\n\tKPX_FlashlightOnLoadLevel ();\n}',
            'g_save.c ReadLevel KPX_FlashlightOnLoadLevel',
        )
    return text


def patch_g_utils_c(text):
    if 'touch_stack' not in text:
        text = replace_once(
            text,
            '\tint\t\t\ti, num;\n\tedict_t\t\t*touch[MAX_EDICTS], *hit;\n\n'
            '\t// dead things don\'t activate triggers!\n'
            '\tif ((ent->client || (ent->svflags & SVF_MONSTER)) && (ent->health <= 0))\n\t\treturn;\n\n'
            '\t// JOSEPH 25-APR-99\n'
            '\t// props don\'t activate triggers!\n'
            '    if (ent->svflags & SVF_PROP)\n\t\treturn;\n\t// END JOSEPH\n\n'
            '\tnum = gi.BoxEdicts (ent->absmin, ent->absmax, touch , MAX_EDICTS, AREA_TRIGGERS);\n\n'
            '\t// be careful, it is possible to have an entity in this\n'
            '\t// list removed before we get to it (killtriggered)\n'
            '\tfor (i=0 ; i<num ; i++)\n\t{\n\t\thit = touch[i];\n'
            '\t\tif (!hit->inuse)\n\t\t\tcontinue;\n'
            '\t\tif (!hit->touch)\n\t\t\tcontinue;\n'
            '\t\thit->touch (hit, ent, NULL, NULL);\n\t}\n',
            '\tint\t\t\ti, num;\n\tedict_t\t\t*touch_stack[MAX_EDICTS], **touch, *hit;\n'
            '\tint\t\t\tmax_ed = game.maxentities > 0 ? game.maxentities : MAX_EDICTS;\n\n'
            '\t// dead things don\'t activate triggers!\n'
            '\tif ((ent->client || (ent->svflags & SVF_MONSTER)) && (ent->health <= 0))\n\t\treturn;\n\n'
            '\t// JOSEPH 25-APR-99\n'
            '\t// props don\'t activate triggers!\n'
            '    if (ent->svflags & SVF_PROP)\n\t\treturn;\n\t// END JOSEPH\n\n'
            '\tif (max_ed <= MAX_EDICTS)\n\t\ttouch = touch_stack;\n'
            '\telse\n\t{\n'
            '\t\ttouch = (edict_t **)malloc ((size_t)max_ed * sizeof(edict_t *));\n'
            '\t\tif (!touch)\n\t\t{\n\t\t\ttouch = touch_stack;\n\t\t\tmax_ed = MAX_EDICTS;\n\t\t}\n\t}\n\n'
            '\tnum = gi.BoxEdicts (ent->absmin, ent->absmax, touch , max_ed, AREA_TRIGGERS);\n\n'
            '\t// be careful, it is possible to have an entity in this\n'
            '\t// list removed before we get to it (killtriggered)\n'
            '\tfor (i=0 ; i<num ; i++)\n\t{\n\t\thit = touch[i];\n'
            '\t\tif (!hit->inuse)\n\t\t\tcontinue;\n'
            '\t\tif (!hit->touch)\n\t\t\tcontinue;\n'
            '\t\thit->touch (hit, ent, NULL, NULL);\n\t}\n\n'
            '\tif (touch != touch_stack)\n\t\tfree (touch);\n',
            'g_utils.c G_TouchTriggers',
        )
        text = replace_once(
            text,
            '\tint\t\t\ti, num;\n\tedict_t\t\t*touch[MAX_EDICTS], *hit;\n\n'
            '\tnum = gi.BoxEdicts (ent->absmin, ent->absmax, touch\n'
            '\t\t, MAX_EDICTS, AREA_SOLID);\n\n'
            '\t// be careful, it is possible to have an entity in this\n'
            '\t// list removed before we get to it (killtriggered)\n'
            '\tfor (i=0 ; i<num ; i++)\n\t{\n\t\thit = touch[i];\n'
            '\t\tif (!hit->inuse)\n\t\t\tcontinue;\n'
            '\t\tif (ent->touch)\n\t\t\tent->touch (hit, ent, NULL, NULL);\n'
            '\t\tif (!ent->inuse)\n\t\t\tbreak;\n\t}\n',
            '\tint\t\t\ti, num;\n\tedict_t\t\t*touch_stack[MAX_EDICTS], **touch, *hit;\n'
            '\tint\t\t\tmax_ed = game.maxentities > 0 ? game.maxentities : MAX_EDICTS;\n\n'
            '\tif (max_ed <= MAX_EDICTS)\n\t\ttouch = touch_stack;\n'
            '\telse\n\t{\n'
            '\t\ttouch = (edict_t **)malloc ((size_t)max_ed * sizeof(edict_t *));\n'
            '\t\tif (!touch)\n\t\t{\n\t\t\ttouch = touch_stack;\n\t\t\tmax_ed = MAX_EDICTS;\n\t\t}\n\t}\n\n'
            '\tnum = gi.BoxEdicts (ent->absmin, ent->absmax, touch\n'
            '\t\t, max_ed, AREA_SOLID);\n\n'
            '\t// be careful, it is possible to have an entity in this\n'
            '\t// list removed before we get to it (killtriggered)\n'
            '\tfor (i=0 ; i<num ; i++)\n\t{\n\t\thit = touch[i];\n'
            '\t\tif (!hit->inuse)\n\t\t\tcontinue;\n'
            '\t\tif (ent->touch)\n\t\t\tent->touch (hit, ent, NULL, NULL);\n'
            '\t\tif (!ent->inuse)\n\t\t\tbreak;\n\t}\n\n'
            '\tif (touch != touch_stack)\n\t\tfree (touch);\n',
            'g_utils.c G_TouchSolids',
        )
    if 'kpx_ed_limit' not in text:
        text = replace_once(
            text,
            '\tif (i == game.maxentities)\n\t\tgi.error ("ED_Alloc: no free edicts");\n',
            '\t{\n'
            '\t\tint kpx_ed_limit = (kpx_active || level.framenum < 2 || game.maxentities < MAX_EDICTS)\n'
            '\t\t\t? game.maxentities : MAX_EDICTS;\n'
            '\t\tif (i >= kpx_ed_limit)\n'
            '\t\t\tgi.error ("ED_Alloc: no free edicts");\n'
            '\t}\n',
            'g_utils.c G_Spawn per-level edict cap',
        )
    if 'KPX_FREE_CHAR_SLOT' not in text:
        text = replace_once(
            text,
            '\t// Ridah, fixes Rockets crashing SR1\n'
            '\tif (ed->character_index)\n'
            '\t\tlevel.characters[ed->character_index] = NULL;\n',
            '\t// Ridah, fixes Rockets crashing SR1 (KPX_FREE_CHAR_SLOT: unload memory & check ownership)\n'
            '\tif (ed->character_index > 0 && ed->character_index < MAX_CHARACTERS && level.characters[ed->character_index] == ed)\n'
            '\t{\n'
            '\t\tAI_UnloadCastMemory (ed);\n'
            '\t\tlevel.characters[ed->character_index] = NULL;\n'
            '\t}\n',
            'g_utils.c G_FreeEdict char cleanup',
        )
    if 'func_timer_think' not in text:
        text = replace_once(
            text,
            'void G_UseTargets (edict_t *ent, edict_t *activator)\n',
            'extern void func_timer_think (edict_t *self);\n\n'
            'void G_UseTargets (edict_t *ent, edict_t *activator)\n',
            'g_utils.c func_timer_think decl',
        )
        text = replace_once(
            text,
            '\tif (ent->delay && ent->think != Think_Delay)\n',
            '\tif (ent->delay && ent->think != Think_Delay && (!KPX_AllowDM_ModernEntities () || ent->think != func_timer_think))\n',
            'g_utils.c G_UseTargets func_timer_think',
        )
        text = replace_once(
            text,
            'qboolean KillBox (edict_t *ent)\n'
            '{\n'
            '\ttrace_t\t\ttr;\n\n'
            '\twhile (1)\n'
            '\t{\n'
            '\t\ttr = gi.trace (ent->s.origin, ent->mins, ent->maxs, ent->s.origin, NULL, MASK_PLAYERSOLID);\n'
            '\t\tif (!tr.ent)\n'
            '\t\t\tbreak;\n\n'
            '\t\t// nail it\n'
            '\t\tT_Damage (tr.ent, ent, ent, vec3_origin, ent->s.origin, vec3_origin, 100000, 0, DAMAGE_NO_PROTECTION, MOD_TELEFRAG);\n\n'
            '\t\t// if we didn\'t kill it, fail\n'
            '\t\tif (tr.ent->solid)\n'
            '\t\t\treturn false;\n'
            '\t}\n\n'
            '\treturn true;\t\t// all clear\n'
            '}\n',
            'qboolean KillBox (edict_t *ent)\n'
            '{\n'
            '\ttrace_t\t\ttr;\n'
            '\tint\t\t\tmask = MASK_PLAYERSOLID;\n\n'
            '\twhile (1)\n'
            '\t{\n'
            '\t\ttr = gi.trace (ent->s.origin, ent->mins, ent->maxs, ent->s.origin, NULL, mask);\n'
            '\t\tif (!tr.ent || !tr.startsolid)\n'
            '\t\t\tbreak;\n\n'
            '\t\t// nail it\n'
            '\t\tT_Damage (tr.ent, ent, ent, vec3_origin, ent->s.origin, vec3_origin, 100000, 0, DAMAGE_NO_PROTECTION, MOD_TELEFRAG);\n\n'
            '\t\t// if we didn\'t kill it, fail\n'
            '\t\tif (tr.ent->solid)\n'
            '\t\t{\n'
            '\t\t\tif (KPX_AllowDM_ModernEntities () && !(tr.contents & CONTENTS_MONSTER) && mask != CONTENTS_MONSTER)\n'
            '\t\t\t{\n'
            '\t\t\t\tmask = CONTENTS_MONSTER;\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\t}\n'
            '\t\t\treturn false;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\treturn true;\t\t// all clear\n'
            '}\n',
            'g_utils.c KillBox CONTENTS_MONSTER recheck',
        )
    if 'KPX_OnEntityFreed' not in text:
        text = replace_once(
            text,
            'void G_InitEdict (edict_t *e)\n'
            '{\n'
            '\te->inuse = true;\n',
            'void G_InitEdict (edict_t *e)\n'
            '{\n'
            '\tKPX_OnEntityFreed (e);\n'
            '\te->inuse = true;\n',
            'g_utils.c G_InitEdict clear kpx side tables',
        )
        text = replace_once(
            text,
            '\tmemset (ed, 0, sizeof(*ed));\n'
            '\ted->classname = "freed";\n',
            '\tKPX_OnEntityFreed (ed);\n'
            '\tmemset (ed, 0, sizeof(*ed));\n'
            '\ted->classname = "freed";\n',
            'g_utils.c G_FreeEdict clear kpx side tables',
        )
    return text


def patch_g_cmds_c(text):
    if 'KPX_CS_ITEMS()' not in text:
        text = replace_exact(text, 'CS_ITEMS+', 'KPX_CS_ITEMS()+', 4, 'g_cmds.c CS_ITEMS')
    old_msg = '\t\tgi.centerprintf( ent, "Chasecam is incomplete, and therefore\\nunsupported at this stage\\n" );\n'
    if old_msg in text:
        text = replace_once(
            text,
            old_msg,
            '\t\t/* Community-patch parity: chasecam is supported; suppress 1999 beta warning */\n',
            'g_cmds.c Cmd_ToggleCam_f',
        )
    if 'KPX_CMD_SPAWN_FIX' not in text:
        text = replace_once(
            text,
            'void Cmd_Spawn_f (edict_t *ent)\n'
            '{\n'
            '\tedict_t *spawn;\n'
            '\tchar *name;\n'
            '\tvec3_t\tforward;\n\n'
            '\tspawn = G_Spawn();\n\n'
            '\tname = gi.args ();\n'
            '\tspawn->classname = gi.TagMalloc(sizeof(name)+1, TAG_LEVEL);\n'
            '\tstrcpy( spawn->classname, name );\n\n'
            '\tAngleVectors( ent->s.angles, forward, NULL, NULL);\n'
            '\tVectorScale( forward, 64, forward );\n'
            '\tforward[2] += 16;\n\n'
            '\tVectorAdd( ent->s.origin, forward, spawn->s.origin );\n'
            '\tVectorCopy( ent->s.angles, spawn->s.angles );\n\n'
            '\tED_CallSpawn (spawn);\n'
            '}\n',
            'void Cmd_Spawn_f (edict_t *ent)\n'
            '{\n'
            '\t/* KPX_CMD_SPAWN_FIX: cheat-gate in DM and fix TagMalloc(sizeof(name)+1) overflow */\n'
            '\tedict_t *spawn;\n'
            '\tchar *name;\n'
            '\tvec3_t\tforward;\n\n'
            '\tif (deathmatch->value && !sv_cheats->value)\n'
            '\t{\n'
            '\t\tgi.cprintf (ent, PRINT_HIGH, "You must run the server with \'+set cheats 1\' to enable this command.\\n");\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tname = gi.args ();\n'
            '\tif (!name || !name[0])\n'
            '\t\treturn;\n\n'
            '\tspawn = G_Spawn();\n'
            '\tspawn->classname = gi.TagMalloc((int)strlen(name) + 1, TAG_LEVEL);\n'
            '\tstrcpy( spawn->classname, name );\n\n'
            '\tAngleVectors( ent->s.angles, forward, NULL, NULL);\n'
            '\tVectorScale( forward, 64, forward );\n'
            '\tforward[2] += 16;\n\n'
            '\tVectorAdd( ent->s.origin, forward, spawn->s.origin );\n'
            '\tVectorCopy( ent->s.angles, spawn->s.angles );\n\n'
            '\tED_CallSpawn (spawn);\n'
            '}\n',
            'g_cmds.c Cmd_Spawn_f',
        )
    if 'KPX_EnterDMSpectator' not in text:
        text = replace_once(
            text,
            'void Cmd_Spec_f (edict_t *self)\n'
            '{\n'
            '\tif (!teamplay->value)\n'
            '\t{\n'
            '\t\tgi.cprintf(self, PRINT_HIGH, "This command only available when teamplay is enabled\\n");\n'
            '\t\treturn;\n'
            '\t}\n'
            '\t\n'
            '\tif (!self->client->pers.team)\n'
            '\t\treturn;\n\n'
            '\tself->client->pers.team = 0;\n'
            '\t\n'
            '\tself->flags &= ~FL_GODMODE;\n'
            '\tself->health = 0;\n'
            '\tmeansOfDeath = MOD_SUICIDE;\n'
            '\tplayer_die (self, self, self, 1, vec3_origin, 0, 0);\n\n'
            '\tClientBeginDeathmatch( self );\t\n'
            '}\n\n'
            'void Cmd_Join_f (edict_t *self, char *teamcmd)\n'
            '{\n'
            '\tint\ti;\n'
            '\tchar str1[MAX_QPATH], varteam[MAX_QPATH];\n\n'
            '\tif (!teamplay->value)\n'
            '\t{\n'
            '\t\tgi.cprintf(self, PRINT_HIGH, "This command only available when teamplay is enabled\\n");\n'
            '\t\treturn;\n'
            '\t}\n',
            'void Cmd_Spec_f (edict_t *self)\n'
            '{\n'
            '\tif (!deathmatch->value)\n'
            '\t{\n'
            '\t\tgi.cprintf(self, PRINT_HIGH, "This command is only available in deathmatch\\n");\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (!teamplay->value)\n'
            '\t{\n'
            '\t\tif (self->client->kpx_dm_spectator)\n'
            '\t\t\treturn;\n'
            '\t\tself->client->kpx_spec_switch_frame = level.framenum;\n'
            '\t\tgi.bprintf (PRINT_HIGH, "%s became a spectator\\n", self->client->pers.netname);\n'
            '\t\tKPX_EnterDMSpectator (self, true);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\t\n'
            '\tif (!self->client->pers.team)\n'
            '\t\treturn;\n\n'
            '\tself->client->pers.team = 0;\n'
            '\t\n'
            '\tself->flags &= ~FL_GODMODE;\n'
            '\tself->health = 0;\n'
            '\tmeansOfDeath = MOD_SUICIDE;\n'
            '\tplayer_die (self, self, self, 1, vec3_origin, 0, 0);\n\n'
            '\tClientBeginDeathmatch( self );\t\n'
            '}\n\n'
            'void Cmd_Join_f (edict_t *self, char *teamcmd)\n'
            '{\n'
            '\tint\ti;\n'
            '\tchar str1[MAX_QPATH], varteam[MAX_QPATH];\n\n'
            '\tif (!deathmatch->value)\n'
            '\t{\n'
            '\t\tgi.cprintf(self, PRINT_HIGH, "This command is only available in deathmatch\\n");\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (!teamplay->value)\n'
            '\t{\n'
            '\t\tif (!self->client->kpx_dm_spectator)\n'
            '\t\t\treturn;\n'
            '\t\tif (self->client->kpx_spec_switch_frame && level.framenum >= self->client->kpx_spec_switch_frame &&\n'
            '\t\t\tlevel.framenum < self->client->kpx_spec_switch_frame + 10)\n'
            '\t\t{\n'
            '\t\t\tgi.cprintf(self, PRINT_HIGH, "Overflow protection: Unable to rejoin yet\\n");\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t\tself->client->kpx_spec_switch_frame = level.framenum;\n'
            '\t\tKPX_LeaveDMSpectator (self);\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_cmds.c Cmd_Spec_f / Cmd_Join_f FFA DM',
        )
        text = replace_once(
            text,
            '\t\treturn;\n'
            '\t}\n\n'
            '\tit = FindItem (s);\n'
            '\tif (!it)\n'
            '\t{\n'
            '\t\tgi.cprintf (ent, PRINT_HIGH, "not a valid item: %s\\n", s);\n',
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (deathmatch->value && !teamplay->value && ent->client->kpx_dm_spectator)\n'
            '\t{\n'
            '\t\tCmd_Join_f (ent, "");\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (ent->solid == SOLID_NOT)\n'
            '\t\treturn;\n\n'
            '\tit = FindItem (s);\n'
            '\tif (!it)\n'
            '\t{\n'
            '\t\tgi.cprintf (ent, PRINT_HIGH, "not a valid item: %s\\n", s);\n',
            'g_cmds.c Cmd_Use_f spectator rejoin',
        )
        text = replace_once(
            text,
            'void Cmd_Drop_f (edict_t *ent)\n{\n'
            '\tint\t\t\tindex;\n'
            '\tgitem_t\t\t*it;\n'
            '\tchar\t\t*s;\n\n'
            '\ts = gi.args();\n',
            'void Cmd_Drop_f (edict_t *ent)\n{\n'
            '\tint\t\t\tindex;\n'
            '\tgitem_t\t\t*it;\n'
            '\tchar\t\t*s;\n\n'
            '\tif (ent->solid == SOLID_NOT)\n'
            '\t\treturn;\n\n'
            '\ts = gi.args();\n',
            'g_cmds.c Cmd_Drop_f spectator guard',
        )
        text = replace_once(
            text,
            'void Cmd_InvUse_f (edict_t *ent)\n{\n'
            '\tgitem_t\t\t*it;\n\n'
            '\tValidateSelectedItem (ent);\n',
            'void Cmd_InvUse_f (edict_t *ent)\n{\n'
            '\tgitem_t\t\t*it;\n\n'
            '\tif (ent->solid == SOLID_NOT)\n'
            '\t\treturn;\n\n'
            '\tValidateSelectedItem (ent);\n',
            'g_cmds.c Cmd_InvUse_f spectator guard',
        )
        text = replace_once(
            text,
            'void Cmd_Flashlight_f (edict_t *ent)\n{\n'
            '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n',
            'void Cmd_Flashlight_f (edict_t *ent)\n{\n'
            '\tif (ent->solid == SOLID_NOT)\n'
            '\t\treturn;\n'
            '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n',
            'g_cmds.c Cmd_Flashlight_f spectator guard',
        )
        text = replace_once(
            text,
            'void Cmd_InvDrop_f (edict_t *ent)\n{\n'
            '\tgitem_t\t\t*it;\n'
            '\tint\t\tindex;\n'
            '\tchar\t\t*s;\n\n'
            '\ts = gi.args();\n',
            'void Cmd_InvDrop_f (edict_t *ent)\n{\n'
            '\tgitem_t\t\t*it;\n'
            '\tint\t\tindex;\n'
            '\tchar\t\t*s;\n\n'
            '\tif (ent->solid == SOLID_NOT)\n'
            '\t\treturn;\n\n'
            '\ts = gi.args();\n',
            'g_cmds.c Cmd_InvDrop_f spectator guard',
        )
    if 'KPX_ACTIVATE_CHASE_HUD' not in text:
        text = replace_once(
            text,
            '\t\t\telse\t// disable it\n'
            '\t\t\t{\n'
            '\t\t\t\tent->client->chase_target = NULL;\n'
            '\t\t\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\t}\n',
            '\t\t\telse\t// disable it\n'
            '\t\t\t{\n'
            '\t\t\t\t/* KPX_ACTIVATE_CHASE_HUD */\n'
            '\t\t\t\tent->client->chase_target = NULL;\n'
            '\t\t\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\t\tgi.unicast (ent, true);\n'
            '\t\t\t}\n',
            'g_cmds.c Cmd_Activate_f chase disable hud refresh',
        )
    if 'sv_activate_range' not in text:
        text = replace_once(
            text,
            '\tif (ent->movetype == MOVETYPE_NOCLIP)\n'
            '\t{\n'
            '\t\tif (maxclients->value > 1)\n'
            '\t\t{\n'
            '\t\t\tif (!ent->client->chase_target)\n'
            '\t\t\t\tChaseNext(ent);\n'
            '\t\t\telse\t// disable it\n'
            '\t\t\t{\n'
            '\t\t\t\t/* KPX_ACTIVATE_CHASE_HUD */\n'
            '\t\t\t\tent->client->chase_target = NULL;\n'
            '\t\t\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\t\tgi.unicast (ent, true);\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\treturn;\n'
            '\t}\n',
            '\tif (ent->movetype == MOVETYPE_NOCLIP)\n'
            '\t{\n'
            '\t\tif (maxclients->value > 1)\n'
            '\t\t{\n'
            '\t\t\tif (!ent->client->chase_target)\n'
            '\t\t\t\tChaseNext(ent);\n'
            '\t\t\telse\t// disable it\n'
            '\t\t\t{\n'
            '\t\t\t\t/* KPX_ACTIVATE_CHASE_HUD */\n'
            '\t\t\t\tent->client->chase_target = NULL;\n'
            '\t\t\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\t\tgi.unicast (ent, true);\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\t/* KPX Bagman: activate on alive teammate transfers cash up to max carry */\n'
            '\tif (deathmatch->value && teamplay->value && teamplay_mode == TM_GRABDALOOT &&\n'
            '\t\tbm_cash_transfer && bm_cash_transfer->value && ent->client->pers.team &&\n'
            '\t\t(ent->client->pers.currentcash > 0 || ent->client->pers.bagcash > 0))\n'
            '\t{\n'
            '\t\tvec3_t eye, fwd, to_m;\n'
            '\t\tfloat range = (sv_activate_range && sv_activate_range->value) ? 72.0f : 128.0f;\n'
            '\t\tfloat best_dot = 0.72f;\n'
            '\t\tedict_t *mate = NULL;\n'
            '\t\tint ci;\n'
            '\t\tVectorCopy (ent->s.origin, eye);\n'
            '\t\teye[2] += ent->viewheight;\n'
            '\t\tAngleVectors (ent->client->v_angle, fwd, NULL, NULL);\n'
            '\t\tfor (ci = 0; ci < game.maxclients; ci++)\n'
            '\t\t{\n'
            '\t\t\tedict_t *cand = g_edicts + 1 + ci;\n'
            '\t\t\tvec3_t cand_mid;\n'
            '\t\t\tfloat dist, dot;\n'
            '\t\t\ttrace_t ctr;\n'
            '\t\t\tif (cand == ent || !cand->inuse || !cand->client || cand->health <= 0)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tif (cand->client->pers.team != ent->client->pers.team)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tVectorCopy (cand->s.origin, cand_mid);\n'
            '\t\t\tcand_mid[2] += cand->viewheight * 0.5f;\n'
            '\t\t\tVectorSubtract (cand_mid, eye, to_m);\n'
            '\t\t\tdist = VectorNormalize (to_m);\n'
            '\t\t\tif (dist > range)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tdot = DotProduct (to_m, fwd);\n'
            '\t\t\tif (dot <= best_dot)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tctr = gi.trace (eye, NULL, NULL, cand_mid, ent, MASK_SOLID);\n'
            '\t\t\tif (ctr.fraction < 1.0f && ctr.ent != cand)\n'
            '\t\t\t\tcontinue;\n'
            '\t\t\tbest_dot = dot;\n'
            '\t\t\tmate = cand;\n'
            '\t\t}\n'
            '\t\tif (mate)\n'
            '\t\t{\n'
            '\t\t\tint xfer_c = 0, xfer_b = 0, total_x;\n'
            '\t\t\tif (ent->client->pers.currentcash > 0 && mate->client->pers.currentcash < MAX_CASH_PLAYER)\n'
            '\t\t\t{\n'
            '\t\t\t\txfer_c = MAX_CASH_PLAYER - mate->client->pers.currentcash;\n'
            '\t\t\t\tif (xfer_c > ent->client->pers.currentcash)\n'
            '\t\t\t\t\txfer_c = ent->client->pers.currentcash;\n'
            '\t\t\t\tent->client->pers.currentcash -= xfer_c;\n'
            '\t\t\t\tmate->client->pers.currentcash += xfer_c;\n'
            '\t\t\t}\n'
            '\t\t\tif (ent->client->pers.bagcash > 0 && mate->client->pers.bagcash < MAX_BAGCASH_PLAYER)\n'
            '\t\t\t{\n'
            '\t\t\t\txfer_b = MAX_BAGCASH_PLAYER - mate->client->pers.bagcash;\n'
            '\t\t\t\tif (xfer_b > ent->client->pers.bagcash)\n'
            '\t\t\t\t\txfer_b = ent->client->pers.bagcash;\n'
            '\t\t\t\tent->client->pers.bagcash -= xfer_b;\n'
            '\t\t\t\tmate->client->pers.bagcash += xfer_b;\n'
            '\t\t\t\tmate->client->kpx_bag_source_team = ent->client->kpx_bag_source_team ? ent->client->kpx_bag_source_team : ((ent->client->pers.team == 1) ? 2 : 1);\n'
            '\t\t\t\tif (ent->client->pers.bagcash <= 0)\n'
            '\t\t\t\t\tent->client->kpx_bag_source_team = 0;\n'
            '\t\t\t}\n'
            '\t\t\ttotal_x = xfer_c + xfer_b;\n'
            '\t\t\tif (total_x > 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tmate->client->ps.stats[STAT_CASH_PICKUP] = total_x;\n'
            '\t\t\t\tmate->client->bonus_alpha = 0.25f;\n'
            '\t\t\t\tmate->client->bonus_alpha_color = 2;\n'
            '\t\t\t\tgi.sound (mate, CHAN_ITEM, gi.soundindex ("world/pickups/cash.wav"), 1, ATTN_NORM, 0);\n'
            '\t\t\t\tgi.cprintf (ent, PRINT_HIGH, "Gave $%i to %s\\n", total_x, mate->client->pers.netname);\n'
            '\t\t\t\tgi.cprintf (mate, PRINT_HIGH, "Received $%i from %s\\n", total_x, ent->client->pers.netname);\n'
            '\t\t\t\treturn;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n',
            'g_cmds.c Cmd_Activate_f bagman cash transfer',
        )
        text = replace_once(
            text,
            '\t\twhile (((target = findradius(target, ent->s.origin, DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0)))) || toptarget) && !directtarget)\n',
            '\t\twhile (((target = findradius(target, ent->s.origin, (sv_activate_range && sv_activate_range->value) ? 56.0f : (float)(DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0))))) || toptarget) && !directtarget)\n',
            'g_cmds.c Cmd_Activate_f findradius range',
        )
        text = replace_once(
            text,
            '\t\t\tVectorMA (neworigin, DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0)), dir, dest);\n',
            '\t\t\tVectorMA (neworigin, (sv_activate_range && sv_activate_range->value) ? 56.0f : (float)(DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0))), dir, dest);\n',
            'g_cmds.c Cmd_Activate_f trace range',
        )
    return text


def patch_g_chase_c(text):
    if 'KPX_CHASE_SAFE' not in text:
        text = replace_once(
            text,
            '\t// is our chase target gone?\n'
            '\tif (!ent->client->chase_target->inuse) {\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\treturn;\n'
            '\t}\n',
            '\t/* KPX_CHASE_SAFE / KPX_CHASE_DROP_HUD: stop chasing if target disconnected or entered spectator */\n'
            '\tif (!ent->client->chase_target->inuse || !ent->client->chase_target->client ||\n'
            '\t\tent->client->chase_target->solid == SOLID_NOT) {\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\tgi.unicast (ent, true);\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_chase.c UpdateChaseCam solid guard',
        )
        text = replace_once(
            text,
            '\tVectorCopy(goal, ent->s.origin);\n',
            '\tVectorCopy(goal, ent->s.origin);\n'
            '\tKPX_SetClientPmoveOrigin (ent->client, goal);\n',
            'g_chase.c UpdateChaseCam pmove origin',
        )
        text = replace_once(
            text,
            'void ChaseNext(edict_t *ent)\n'
            '{\n'
            '\tint i;\n'
            '\tedict_t *e;\n\n'
            '\tif (!ent->client->chase_target)\n'
            '\t{\n'
            '\t\t// select the first entity, then go from there\n'
            '\t\tent->client->chase_target = &g_edicts[1];\n'
            '\t}\n\n'
            '\ti = ent->client->chase_target - g_edicts;\n'
            '\tdo {\n'
            '\t\ti++;\n'
            '\t\tif (i > maxclients->value)\n'
            '\t\t\ti = 1;\n'
            '\t\te = g_edicts + i;\n'
            '\t\tif (!e->inuse)\n'
            '\t\t\tcontinue;\n'
            '\t\tif (e->solid != SOLID_NOT)\n'
            '\t\t\tbreak;\n'
            '\t} while (e != ent->client->chase_target);\n\n'
            '\tif (e == ent)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tent->client->chase_target = e;\n'
            '\tent->client->update_chase = true;\n'
            '\t\n'
            '\tDeathmatchScoreboard(ent);\n'
            '}\n\n'
            'void ChasePrev(edict_t *ent)\n'
            '{\n'
            '\tint i;\n'
            '\tedict_t *e;\n\n'
            '\tif (!ent->client->chase_target)\n'
            '\t{\n'
            '\t\t// select the first entity, then go from there\n'
            '\t\tent->client->chase_target = &g_edicts[1];\n'
            '\t}\n\n'
            '\ti = ent->client->chase_target - g_edicts;\n'
            '\tdo {\n'
            '\t\ti--;\n'
            '\t\tif (i < 1)\n'
            '\t\t\ti = maxclients->value;\n'
            '\t\te = g_edicts + i;\n'
            '\t\tif (!e->inuse)\n'
            '\t\t\tcontinue;\n'
            '\t\tif (e->solid != SOLID_NOT)\n'
            '\t\t\tbreak;\n'
            '\t} while (e != ent->client->chase_target);\n\n'
            '\tif (e == ent)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tent->client->chase_target = e;\n'
            '\tent->client->update_chase = true;\n'
            '\t\n'
            '\tDeathmatchScoreboard(ent);\n'
            '}\n',
            'void ChaseNext(edict_t *ent)\n'
            '{\n'
            '\tint i, step, limit = (int)maxclients->value;\n'
            '\tedict_t *e = NULL;\n'
            '\tqboolean had_target = (ent->client->chase_target != NULL);\n\n'
            '\tif (limit < 1)\n'
            '\t\treturn;\n'
            '\ti = ent->client->chase_target ? (int)(ent->client->chase_target - g_edicts) : 0;\n'
            '\tfor (step = 0; step < limit; step++)\n'
            '\t{\n'
            '\t\ti++;\n'
            '\t\tif (i > limit || i < 1)\n'
            '\t\t\ti = 1;\n'
            '\t\te = g_edicts + i;\n'
            '\t\tif (e != ent && e->inuse && e->client && e->solid != SOLID_NOT)\n'
            '\t\t\tbreak;\n'
            '\t\te = NULL;\n'
            '\t}\n'
            '\tif (!e)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\tif (had_target)\n'
            '\t\t{\n'
            '\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\tgi.unicast (ent, true);\n'
            '\t\t}\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tent->client->chase_target = e;\n'
            '\tent->client->update_chase = true;\n'
            '\tDeathmatchScoreboard(ent);\n'
            '}\n\n'
            'void ChasePrev(edict_t *ent)\n'
            '{\n'
            '\tint i, step, limit = (int)maxclients->value;\n'
            '\tedict_t *e = NULL;\n'
            '\tqboolean had_target = (ent->client->chase_target != NULL);\n\n'
            '\tif (limit < 1)\n'
            '\t\treturn;\n'
            '\ti = ent->client->chase_target ? (int)(ent->client->chase_target - g_edicts) : (limit + 1);\n'
            '\tfor (step = 0; step < limit; step++)\n'
            '\t{\n'
            '\t\ti--;\n'
            '\t\tif (i < 1 || i > limit)\n'
            '\t\t\ti = limit;\n'
            '\t\te = g_edicts + i;\n'
            '\t\tif (e != ent && e->inuse && e->client && e->solid != SOLID_NOT)\n'
            '\t\t\tbreak;\n'
            '\t\te = NULL;\n'
            '\t}\n'
            '\tif (!e)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\tif (had_target)\n'
            '\t\t{\n'
            '\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\tgi.unicast (ent, true);\n'
            '\t\t}\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tent->client->chase_target = e;\n'
            '\tent->client->update_chase = true;\n'
            '\tDeathmatchScoreboard(ent);\n'
            '}\n',
            'g_chase.c ChaseNext/ChasePrev safe scan',
        )
    if 'KPX_CHASE_DROP_HUD' not in text:
        text = replace_once(
            text,
            '\t/* KPX_CHASE_SAFE: stop chasing if target disconnected or entered spectator */\n'
            '\tif (!ent->client->chase_target->inuse || !ent->client->chase_target->client ||\n'
            '\t\tent->client->chase_target->solid == SOLID_NOT) {\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\treturn;\n'
            '\t}\n',
            '\t/* KPX_CHASE_SAFE / KPX_CHASE_DROP_HUD: stop chasing if target disconnected or entered spectator */\n'
            '\tif (!ent->client->chase_target->inuse || !ent->client->chase_target->client ||\n'
            '\t\tent->client->chase_target->solid == SOLID_NOT) {\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\tgi.unicast (ent, true);\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_chase.c UpdateChaseCam hud refresh upgrade',
        )
        text = replace_exact(
            text,
            '\tedict_t *e = NULL;\n\n'
            '\tif (limit < 1)\n',
            '\tedict_t *e = NULL;\n'
            '\tqboolean had_target = (ent->client->chase_target != NULL);\n\n'
            '\tif (limit < 1)\n',
            2,
            'g_chase.c ChaseNext/ChasePrev had_target upgrade',
        )
        text = replace_exact(
            text,
            '\tif (!e)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\treturn;\n'
            '\t}\n',
            '\tif (!e)\n'
            '\t{\n'
            '\t\tent->client->chase_target = NULL;\n'
            '\t\tent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;\n'
            '\t\tif (had_target)\n'
            '\t\t{\n'
            '\t\t\tDeathmatchScoreboardMessage (ent, ent->enemy);\n'
            '\t\t\tgi.unicast (ent, true);\n'
            '\t\t}\n'
            '\t\treturn;\n'
            '\t}\n',
            2,
            'g_chase.c ChaseNext/ChasePrev hud refresh upgrade',
        )
    return text


def patch_g_target_c(text):
    if 'KPX_AllowDM_Lightramp' not in text:
        text = text.replace('CS_LIGHTS+self->enemy->style', 'KPX_CS_LIGHTS()+self->enemy->style')
        old_block = (
            'void target_lightramp_think (edict_t *self)\n'
            '{\n'
            '\tchar\tstyle[2];\n\n'
            '\tstyle[0] = \'a\' + self->movedir[0] + (level.time - self->timestamp) / FRAMETIME * self->movedir[2];\n'
            '\tstyle[1] = 0;\n'
            '\tgi.configstring (KPX_CS_LIGHTS()+self->enemy->style, style);\n\n'
            '\tif ((level.time - self->timestamp) < self->speed)\n'
            '\t{\n'
            '\t\tself->nextthink = level.time + FRAMETIME;\n'
            '\t}\n'
            '\telse if (self->spawnflags & 1)\n'
            '\t{\n'
            '\t\tchar\ttemp;\n\n'
            '\t\ttemp = self->movedir[0];\n'
            '\t\tself->movedir[0] = self->movedir[1];\n'
            '\t\tself->movedir[1] = temp;\n'
            '\t\tself->movedir[2] *= -1;\n'
            '\t}\n'
            '\t// JOSEPH 16-OCT-98\n'
            '\telse\n'
            '\t{\n'
            '\t\tself->movedir[2] *= -1;\n'
            '\t}\n'
            '\t// END JOSEPH\n'
            '}\n\n'
            'void target_lightramp_use (edict_t *self, edict_t *other, edict_t *activator)\n'
            '{\n'
            '\tif (!self->enemy)\n'
            '\t{\n'
            '\t\tedict_t\t\t*e;\n\n'
            '\t\t// check all the targets\n'
            '\t\te = NULL;\n'
            '\t\twhile (1)\n'
            '\t\t{\n'
            '\t\t\te = G_Find (e, FOFS(targetname), self->target);\n'
            '\t\t\tif (!e)\n'
            '\t\t\t\tbreak;\n'
            '\t\t\tif (strcmp(e->classname, "light") != 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tgi.dprintf("%s at %s ", self->classname, vtos(self->s.origin));\n'
            '\t\t\t\tgi.dprintf("target %s (%s at %s) is not a light\\n", self->target, e->classname, vtos(e->s.origin));\n'
            '\t\t\t}\n'
            '\t\t\telse\n'
            '\t\t\t{\n'
            '\t\t\t\tself->enemy = e;\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\tif (!self->enemy)\n'
            '\t\t{\n'
            '\t\t\tgi.dprintf("%s target %s not found at %s\\n", self->classname, self->target, vtos(self->s.origin));\n'
            '\t\t\tG_FreeEdict (self);\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tself->timestamp = level.time;\n'
            '\ttarget_lightramp_think (self);\n'
            '}\n\n'
            'void SP_target_lightramp (edict_t *self)\n'
            '{\n'
            '\tif (!self->message || strlen(self->message) != 2 || self->message[0] < \'a\' || self->message[0] > \'z\' || self->message[1] < \'a\' || self->message[1] > \'z\' || self->message[0] == self->message[1])\n'
            '\t{\n'
            '\t\tgi.dprintf("target_lightramp has bad ramp (%s) at %s\\n", self->message, vtos(self->s.origin));\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (deathmatch->value)\n'
            '\t{\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (!self->target)\n'
            '\t{\n'
            '\t\tgi.dprintf("%s with no target at %s\\n", self->classname, vtos(self->s.origin));\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tself->svflags |= SVF_NOCLIENT;\n'
            '\tself->use = target_lightramp_use;\n'
            '\tself->think = target_lightramp_think;\n\n'
            '\tself->movedir[0] = self->message[0] - \'a\';\n'
            '\tself->movedir[1] = self->message[1] - \'a\';\n'
            '\tself->movedir[2] = (self->movedir[1] - self->movedir[0]) / (self->speed / FRAMETIME);\n'
            '}\n'
        )
        new_block = (
            'void target_lightramp_think (edict_t *self)\n'
            '{\n'
            '\tchar\tstyle[2];\n\n'
            '\tif (self->spawnflags & 2)\n'
            '\t{\n'
            '\t\tint idx = (self->movedir[2] >= 0)\n'
            '\t\t\t? (int)self->movedir[0]\n'
            '\t\t\t: (int)(self->movedir[1] - self->movedir[0]);\n'
            '\t\tif (idx < 0)\n'
            '\t\t\tidx = 0;\n'
            '\t\tif (idx > (int)self->movedir[1])\n'
            '\t\t\tidx = (int)self->movedir[1];\n'
            '\t\tstyle[0] = self->message[idx];\n'
            '\t\tself->movedir[0] += 1.0f;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tint val = (int)(\'a\' + self->movedir[0] + (level.time - self->timestamp) / FRAMETIME * self->movedir[2]);\n'
            '\t\tif (val < \'a\')\n'
            '\t\t\tval = \'a\';\n'
            '\t\tif (val > \'z\')\n'
            '\t\t\tval = \'z\';\n'
            '\t\tstyle[0] = (char)val;\n'
            '\t}\n'
            '\tstyle[1] = 0;\n'
            '\tgi.configstring (KPX_CS_LIGHTS()+self->enemy->style, style);\n\n'
            '\tif (self->spawnflags & 2)\n'
            '\t{\n'
            '\t\tif (self->movedir[0] > self->movedir[1])\n'
            '\t\t{\n'
            '\t\t\tself->movedir[0] = 0;\n'
            '\t\t\tif (self->spawnflags & 1)\n'
            '\t\t\t\tself->movedir[2] *= -1;\n'
            '\t\t\tif ((self->spawnflags & 4) && (self->spawnflags & 0x80))\n'
            '\t\t\t{\n'
            '\t\t\t\tself->nextthink = level.time + FRAMETIME;\n'
            '\t\t\t\treturn;\n'
            '\t\t\t}\n'
            '\t\t\tif (self->count > 0 && --self->count == 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tself->think = G_FreeEdict;\n'
            '\t\t\t\tself->nextthink = level.time + 1;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tself->nextthink = level.time + FRAMETIME;\n'
            '\t\t}\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tif ((level.time - self->timestamp) < self->speed)\n'
            '\t\t{\n'
            '\t\t\tself->nextthink = level.time + FRAMETIME;\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tif (self->spawnflags & 1)\n'
            '\t\t\t{\n'
            '\t\t\t\tchar\ttemp;\n\n'
            '\t\t\t\ttemp = (char)self->movedir[0];\n'
            '\t\t\t\tself->movedir[0] = self->movedir[1];\n'
            '\t\t\t\tself->movedir[1] = temp;\n'
            '\t\t\t\tself->movedir[2] *= -1;\n'
            '\t\t\t}\n'
            '\t\t\tif ((self->spawnflags & 4) && (self->spawnflags & 0x80))\n'
            '\t\t\t{\n'
            '\t\t\t\tself->timestamp = level.time;\n'
            '\t\t\t\tself->nextthink = level.time + FRAMETIME;\n'
            '\t\t\t}\n'
            '\t\t\telse if (self->count > 0 && --self->count == 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tself->think = G_FreeEdict;\n'
            '\t\t\t\tself->nextthink = level.time + 1;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n'
            '}\n\n'
            'void target_lightramp_use (edict_t *self, edict_t *other, edict_t *activator)\n'
            '{\n'
            '\tif (self->spawnflags & 4)\n'
            '\t{\n'
            '\t\tif (self->spawnflags & 0x80)\n'
            '\t\t{\n'
            '\t\t\tself->spawnflags &= ~0x80;\n'
            '\t\t\tif (self->enemy)\n'
            '\t\t\t\ttarget_lightramp_think (self);\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t\tself->spawnflags |= 0x80;\n'
            '\t}\n\n'
            '\tif (!self->enemy)\n'
            '\t{\n'
            '\t\tedict_t\t\t*e;\n\n'
            '\t\t// check all the targets\n'
            '\t\te = NULL;\n'
            '\t\twhile (1)\n'
            '\t\t{\n'
            '\t\t\te = G_Find (e, FOFS(targetname), self->target);\n'
            '\t\t\tif (!e)\n'
            '\t\t\t\tbreak;\n'
            '\t\t\tif (strcmp(e->classname, "light") != 0)\n'
            '\t\t\t{\n'
            '\t\t\t\tgi.dprintf("%s at %s ", self->classname, vtos(self->s.origin));\n'
            '\t\t\t\tgi.dprintf("target %s (%s at %s) is not a light\\n", self->target, e->classname, vtos(e->s.origin));\n'
            '\t\t\t}\n'
            '\t\t\telse\n'
            '\t\t\t{\n'
            '\t\t\t\tself->enemy = e;\n'
            '\t\t\t}\n'
            '\t\t}\n\n'
            '\t\tif (!self->enemy)\n'
            '\t\t{\n'
            '\t\t\tgi.dprintf("%s target %s not found at %s\\n", self->classname, self->target, vtos(self->s.origin));\n'
            '\t\t\tG_FreeEdict (self);\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n\n'
            '\tself->timestamp = level.time;\n'
            '\ttarget_lightramp_think (self);\n'
            '}\n\n'
            'void SP_target_lightramp (edict_t *self)\n'
            '{\n'
            '\tif (!KPX_AllowDM_Lightramp ())\n'
            '\t{\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (self->spawnflags & 2)\n'
            '\t{\n'
            '\t\tif (!self->message || strlen(self->message) < 2)\n'
            '\t\t{\n'
            '\t\t\tgi.dprintf("custom target_lightramp has bad ramp (%s) at %s\\n", self->message, vtos(self->s.origin));\n'
            '\t\t\tG_FreeEdict (self);\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n'
            '\telse if (!self->message || strlen(self->message) != 2 || self->message[0] < \'a\' || self->message[0] > \'z\' || self->message[1] < \'a\' || self->message[1] > \'z\' || self->message[0] == self->message[1])\n'
            '\t{\n'
            '\t\tgi.dprintf("target_lightramp has bad ramp (%s) at %s\\n", self->message, vtos(self->s.origin));\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tif (!self->target)\n'
            '\t{\n'
            '\t\tgi.dprintf("%s with no target at %s\\n", self->classname, vtos(self->s.origin));\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\tself->svflags |= SVF_NOCLIENT;\n'
            '\tself->use = target_lightramp_use;\n'
            '\tself->think = target_lightramp_think;\n'
            '\tself->spawnflags &= ~0x80;\n\n'
            '\tif (self->spawnflags & 2)\n'
            '\t{\n'
            '\t\tself->movedir[0] = 0;\n'
            '\t\tself->movedir[1] = (float)(strlen(self->message) - 1);\n'
            '\t\tself->movedir[2] = 1.0f;\n'
            '\t}\n'
            '\telse\n'
            '\t{\n'
            '\t\tif (self->speed <= 0)\n'
            '\t\t\tself->speed = 1.0f;\n'
            '\t\tself->movedir[0] = self->message[0] - \'a\';\n'
            '\t\tself->movedir[1] = self->message[1] - \'a\';\n'
            '\t\tself->movedir[2] = (self->movedir[1] - self->movedir[0]) / (self->speed / FRAMETIME);\n'
            '\t}\n'
            '}\n'
        )
        text = replace_once(text, old_block, new_block, 'g_target.c target_lightramp')
    if 'SP_target_timer' not in text:
        text = text + (
            '\n\nstatic float kpx_timerValue[10][MAX_CLIENTS];\n\n'
            'void target_timer_use (edict_t *self, edict_t *other, edict_t *activator)\n'
            '{\n'
            '\tint TeamID, PlayerID;\n\n'
            '\tif (!self->team)\n'
            '\t\treturn;\n'
            '\tTeamID = atoi (self->team);\n'
            '\tif (TeamID >= 0 && TeamID < 10 && activator && activator->client)\n'
            '\t{\n'
            '\t\tPlayerID = (int)(activator - g_edicts - 1);\n'
            '\t\tif (PlayerID < 0 || PlayerID >= MAX_CLIENTS)\n'
            '\t\t\treturn;\n'
            '\t\tif (self->spawnflags & 1)\n'
            '\t\t{\n'
            '\t\t\tif (kpx_timerValue[TeamID][PlayerID] > 0.0f)\n'
            '\t\t\t{\n'
            '\t\t\t\tgi.bprintf (PRINT_HIGH, "%s stopped timer %i in %.1fs\\n", activator->client->pers.netname, TeamID, level.time - kpx_timerValue[TeamID][PlayerID]);\n'
            '\t\t\t\tkpx_timerValue[TeamID][PlayerID] = 0.0f;\n'
            '\t\t\t}\n'
            '\t\t\telse\n'
            '\t\t\t{\n'
            '\t\t\t\tgi.cprintf (activator, PRINT_HIGH, "you haven\'t started timer %i yet!\\n", TeamID);\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tkpx_timerValue[TeamID][PlayerID] = level.time;\n'
            '\t\t\tgi.bprintf (PRINT_HIGH, "%s started timer %i\\n", activator->client->pers.netname, TeamID);\n'
            '\t\t}\n'
            '\t}\n'
            '}\n\n'
            'void SP_target_timer (edict_t *self)\n'
            '{\n'
            '\tif (!KPX_AllowDM_ModernEntities ())\n'
            '\t{\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tif (!self->team)\n'
            '\t\tgi.dprintf ("timer: no team %s at %s\\n", self->classname, vtos(self->s.origin));\n'
            '\tif (!self->targetname)\n'
            '\t\tgi.dprintf ("timer: no targetname %s at %s\\n", self->classname, vtos(self->s.origin));\n'
            '\tif (self->team)\n'
            '\t{\n'
            '\t\tint TeamID = atoi (self->team);\n'
            '\t\tif (TeamID >= 0 && TeamID < 10)\n'
            '\t\t\tmemset (kpx_timerValue[TeamID], 0, sizeof(kpx_timerValue[TeamID]));\n'
            '\t\telse\n'
            '\t\t\tgi.dprintf ("timer: id %s out of range at %s\\n", self->team, vtos(self->s.origin));\n'
            '\t}\n'
            '\tself->svflags |= SVF_NOCLIENT;\n'
            '\tself->use = target_timer_use;\n'
            '\tself->nextthink = 0;\n'
            '\tself->think = NULL;\n'
            '}\n'
        )
    if 'sv_allow_dm_entities' not in text:
        text = replace_once(
            text,
            '\tif (!strstr (st.noise, ".wav"))\n'
            '\t\tCom_sprintf (buffer, sizeof(buffer), "%s.wav", st.noise);\n'
            '\telse\n'
            '\t\tstrncpy (buffer, st.noise, sizeof(buffer));\n',
            '\t{\n'
            '\t\tchar *ext = strrchr (st.noise, \'.\');\n'
            '\t\tif (!ext || (Q_stricmp (ext, ".wav") && Q_stricmp (ext, ".ogg") && Q_stricmp (ext, ".mp3")))\n'
            '\t\t\tCom_sprintf (buffer, sizeof(buffer), "%s.wav", st.noise);\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tstrncpy (buffer, st.noise, sizeof(buffer) - 1);\n'
            '\t\t\tbuffer[sizeof(buffer) - 1] = 0;\n'
            '\t\t}\n'
            '\t}\n',
            'g_target.c SP_target_speaker ext audio',
        )
        text = replace_once(
            text,
            'void SP_target_secret (edict_t *ent)\n'
            '{\n'
            '\tif (deathmatch->value)\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n',
            'void SP_target_secret (edict_t *ent)\n'
            '{\n'
            '\tif (deathmatch->value && !(sv_allow_dm_entities && sv_allow_dm_entities->value))\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_target.c SP_target_secret dm allow',
        )
        text = replace_once(
            text,
            'void SP_target_goal (edict_t *ent)\n'
            '{\n'
            '\tif (deathmatch->value)\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n',
            'void SP_target_goal (edict_t *ent)\n'
            '{\n'
            '\tif (deathmatch->value && !(sv_allow_dm_entities && sv_allow_dm_entities->value))\n'
            '\t{\t// auto-remove for deathmatch\n'
            '\t\tG_FreeEdict (ent);\n'
            '\t\treturn;\n'
            '\t}\n',
            'g_target.c SP_target_goal dm allow',
        )
        text = replace_once(
            text,
            '\t\t\tif (self->fxdensity > 100)\n'
            '\t\t\t\tself->fxdensity = 100;\n'
            '\t\t}\n\n'
            '\t\tif (!self->count)\n'
            '\t\t\tself->count = 3;\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tif (self->count < 1)\n'
            '\t\t\t\tself->count = 1;\n\n'
            '\t\t\tif (self->count > 10)\n'
            '\t\t\t\tself->count = 10;\n'
            '\t\t}\n',
            '\t\t\tif (!(g_unrestricted_keys && g_unrestricted_keys->value) && self->fxdensity > 100)\n'
            '\t\t\t\tself->fxdensity = 100;\n'
            '\t\t}\n\n'
            '\t\tif (!self->count)\n'
            '\t\t\tself->count = 3;\n'
            '\t\telse\n'
            '\t\t{\n'
            '\t\t\tif (self->count < 1)\n'
            '\t\t\t\tself->count = 1;\n\n'
            '\t\t\tif (!(g_unrestricted_keys && g_unrestricted_keys->value) && self->count > 10)\n'
            '\t\t\t\tself->count = 10;\n'
            '\t\t}\n',
            'g_target.c unrestricted fxdensity/count clamps',
        )
    return text


def patch_g_cast_c(text):
    if 'KPX_AllowDM_BumSit' in text:
        return text
    text = replace_once(
        text,
        '\tmem = level.global_cast_memory[self->character_index][activator->character_index];\n',
        '\tif (!activator || !KPX_ValidCharIndex (self) || !KPX_ValidCharIndex (activator))\n'
        '\t\treturn;\n\n'
        '\tmem = level.global_cast_memory[self->character_index][activator->character_index];\n',
        'g_cast.c cast_use guard',
    )
    text = replace_once(
        text,
        '\tif (activator->client && (self->spawnflags & 1))\n',
        '\tif (activator && activator->client && (self->spawnflags & 1))\n',
        'g_cast.c cast_triggered_spawn_use guard',
    )
    text = replace_once(
        text,
        'qboolean cast_start (edict_t *self)\n{\n\tif (deathmatch->value)\n',
        'qboolean cast_start (edict_t *self)\n{\n\tif (!KPX_AllowDM_BumSit ())\n',
        'g_cast.c cast_start',
    )
    return text


def patch_g_ai_memory_c(text):
    if 'KPX_DM_AI_MEMORY' in text:
        return text
    text = replace_once(
        text,
        'qboolean AddCharacterToGame(edict_t *self)\n'
        '{\n'
        '\tint i;\n\n\n'
        '\tif (level.num_characters == MAX_CHARACTERS)\n'
        '\t{\n'
        '\t\tgi.dprintf("\\nMAX_CHARACTERS exceeded, new character rejected.\\n\\n");\n'
        '\t\treturn false;\n'
        '\t}\n\n'
        '\t// client is always first\n'
        '\tif ((level.characters[0] != &g_edicts[1]) || self->client)\n'
        '\t{\n'
        '\t\tlevel.characters[0] = &g_edicts[1];\n'
        '\t\tg_edicts[1].character_index = 0;\n\n'
        '\t\tif (self->client)\n'
        '\t\t\treturn true;\n'
        '\t}\n\n'
        '\t// look for them already in the list\n'
        '\tfor (i=0; i<level.num_characters; i++)\n'
        '\t{\n'
        '\t\tif (level.characters[i] == self)\n'
        '\t\t{\n'
        '\t\t\tself->character_index = i;\n'
        '\t\t\treturn true;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (level.num_characters < 1)\n'
        '\t\tlevel.num_characters = 1;\n\n'
        '\t// add them to the list\n'
        '\tself->character_index = level.num_characters++;\n'
        '\tlevel.characters[self->character_index] = self;\n\n'
        '\treturn true;\n'
        '}\n',
        'qboolean AddCharacterToGame(edict_t *self)\n'
        '{\n'
        '\t/* KPX_DM_AI_MEMORY: multi-client & reusable character slots in DM */\n'
        '\tint i, j;\n\n'
        '\t// keep slot 0 reserved for &g_edicts[1] for stock SP/coop compatibility\n'
        '\tlevel.characters[0] = &g_edicts[1];\n'
        '\tg_edicts[1].character_index = 0;\n'
        '\tif (level.num_characters < 1)\n'
        '\t\tlevel.num_characters = 1;\n\n'
        '\tif (self == &g_edicts[1] || (!deathmatch->value && self->client))\n'
        '\t{\n'
        '\t\tself->character_index = 0;\n'
        '\t\treturn true;\n'
        '\t}\n\n'
        '\t// look for them already in the list\n'
        '\tfor (i=1; i<level.num_characters; i++)\n'
        '\t{\n'
        '\t\tif (level.characters[i] == self)\n'
        '\t\t{\n'
        '\t\t\tself->character_index = i;\n'
        '\t\t\treturn true;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\t// reuse freed slots in deathmatch so disconnects/spawns do not exhaust MAX_CHARACTERS\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tfor (i=1; i<level.num_characters; i++)\n'
        '\t\t{\n'
        '\t\t\tif (!level.characters[i] || !level.characters[i]->inuse)\n'
        '\t\t\t{\n'
        '\t\t\t\tfor (j=0; j<MAX_CHARACTERS; j++)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tlevel.global_cast_memory[i][j] = NULL;\n'
        '\t\t\t\t\tlevel.global_cast_memory[j][i] = NULL;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tself->character_index = i;\n'
        '\t\t\t\tlevel.characters[i] = self;\n'
        '\t\t\t\treturn true;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (level.num_characters >= MAX_CHARACTERS)\n'
        '\t{\n'
        '\t\tgi.dprintf("\\nMAX_CHARACTERS exceeded, new character rejected.\\n\\n");\n'
        '\t\treturn false;\n'
        '\t}\n\n'
        '\t// add them to the list\n'
        '\tself->character_index = level.num_characters++;\n'
        '\tlevel.characters[self->character_index] = self;\n\n'
        '\treturn true;\n'
        '}\n',
        'g_ai_memory.c AddCharacterToGame',
    )
    text = replace_once(
        text,
        '\twhile (this_memory)\n'
        '\t{\n'
        '\t\tnext_memory = this_memory->next;\n\n'
        '\t\tlevel.global_cast_memory[self->character_index][g_edicts[cast_memory->cast_ent].character_index] = NULL;\n'
        '\t\tmemset( this_memory, 0, sizeof(cast_memory_t) );\n\n'
        '\t\tthis_memory = next_memory;\n'
        '\t}\n',
        '\twhile (this_memory)\n'
        '\t{\n'
        '\t\tint ent_idx = this_memory->cast_ent;\n'
        '\t\tnext_memory = this_memory->next;\n\n'
        '\t\tif (self->character_index >= 0 && self->character_index < MAX_CHARACTERS &&\n'
        '\t\t\tent_idx >= 0 && ent_idx < game.maxentities)\n'
        '\t\t{\n'
        '\t\t\tint other_idx = g_edicts[ent_idx].character_index;\n'
        '\t\t\tif (other_idx >= 0 && other_idx < MAX_CHARACTERS)\n'
        '\t\t\t\tlevel.global_cast_memory[self->character_index][other_idx] = NULL;\n'
        '\t\t}\n'
        '\t\tmemset( this_memory, 0, sizeof(cast_memory_t) );\n\n'
        '\t\tthis_memory = next_memory;\n'
        '\t}\n',
        'g_ai_memory.c AI_ReleaseCastMemory',
    )
    text = replace_once(
        text,
        '\tif (deathmatch->value)\n'
        '\t\treturn;\n'
        '\tif (!(self->svflags & SVF_MONSTER || self->client))\t// <- Note to Rafael: the lack of this line was causing memory problems (hopefully all of them..)\n'
        '\t\treturn;\n',
        '\tif (!KPX_DMHasCast ())\n'
        '\t\treturn;\n'
        '\tif (!(self->svflags & SVF_MONSTER || self->client))\t// <- Note to Rafael: the lack of this line was causing memory problems (hopefully all of them..)\n'
        '\t\treturn;\n'
        '\tif (self->character_index < 0 || self->character_index >= MAX_CHARACTERS || level.characters[self->character_index] != self)\n'
        '\t\treturn;\n',
        'g_ai_memory.c AI_UnloadCastMemory guard',
    )
    text = replace_once(
        text,
        '\t\tif (trav->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (!(other_memory = level.global_cast_memory[i][self->character_index]))\n'
        '\t\t\tcontinue;\n\n'
        '\t\tAI_RemoveFromMemory ( trav, other_memory );\n\n'
        '\t\tlevel.global_cast_memory[i][self->character_index] = NULL;\n',
        '\t\tif (trav->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (deathmatch->value)\n'
        '\t\t{\n'
        '\t\t\tif (trav->enemy == self) trav->enemy = NULL;\n'
        '\t\t\tif (trav->cast_info.talk_ent == self) trav->cast_info.talk_ent = NULL;\n'
        '\t\t\tif (trav->leader == self) trav->leader = NULL;\n'
        '\t\t\tif (trav->combat_goalent == self) trav->combat_goalent = NULL;\n'
        '\t\t\tif (trav->goal_ent == self) trav->goal_ent = NULL;\n'
        '\t\t}\n\n'
        '\t\tif (!(other_memory = level.global_cast_memory[i][self->character_index]))\n'
        '\t\t\tcontinue;\n\n'
        '\t\tAI_RemoveFromMemory ( trav, other_memory );\n\n'
        '\t\tlevel.global_cast_memory[i][self->character_index] = NULL;\n',
        'g_ai_memory.c AI_UnloadCastMemory DM ref clear',
    )
    text = replace_once(
        text,
        '\tif (deathmatch->value)\n'
        '\t\treturn;\n\n'
        '\tif (level.cut_scene_time)\n'
        '\t\treturn;\n\n'
        '\t// first check client sightings\n'
        '\tdest = level.characters[0];\n\n'
        '\tif (dest && !(dest->flags & FL_NOTARGET))\n'
        '\t{\n'
        '\t\tfor (i=1; i<level.num_characters; i++)\n'
        '\t\t{\n'
        '\t\t\tsrc = level.characters[i];\n\n'
        '\t\t\tif (!src)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (src->health <= 0)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (src->client)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (src->cast_group < 2)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tAI_CheckRecordMemory( src, dest );\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (src_index >= level.num_characters)\n'
        '\t\tsrc_index = 0;\n\n'
        '\tfor ( ; src_index < level.num_characters; src_index++)\n'
        '\t{\n'
        '\t\tif (!level.characters[src_index])\n'
        '\t\t\tcontinue;\n\n'
        '\t\tsrc = level.characters[src_index];\n\n'
        '\t\tif (src->health <= 0)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (src->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tfor ( ; dest_index < level.num_characters; dest_index++ )\n'
        '\t\t{\n'
        '\t\t\tif (!level.characters[dest_index])\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tdest = level.characters[dest_index];\n\n'
        '\t\t\tif (src == dest)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (dest->client && (src->cast_group >= 2))\n'
        '\t\t\t\tcontinue;\t\t// already processed above\n',
        '\tif (!KPX_DMHasCast ())\n'
        '\t\treturn;\n\n'
        '\tif (level.cut_scene_time)\n'
        '\t\treturn;\n\n'
        '\t// first check client sightings\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint c;\n'
        '\t\tfor (c = 1; c <= (int)maxclients->value; c++)\n'
        '\t\t{\n'
        '\t\t\tdest = &g_edicts[c];\n'
        '\t\t\tif (!dest->inuse || !dest->client || dest->health <= 0 || dest->solid == SOLID_NOT)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif ((dest->flags & FL_NOTARGET) || !KPX_ValidCharIndex (dest))\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tfor (i=1; i<level.num_characters; i++)\n'
        '\t\t\t{\n'
        '\t\t\t\tsrc = level.characters[i];\n'
        '\t\t\t\tif (!src || !src->inuse || src->health <= 0 || src->client || src->cast_group < 2)\n'
        '\t\t\t\t\tcontinue;\n'
        '\t\t\t\tAI_CheckRecordMemory( src, dest );\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tdest = level.characters[0];\n\n'
        '\t\tif (dest && !(dest->flags & FL_NOTARGET))\n'
        '\t\t{\n'
        '\t\t\tfor (i=1; i<level.num_characters; i++)\n'
        '\t\t\t{\n'
        '\t\t\t\tsrc = level.characters[i];\n\n'
        '\t\t\t\tif (!src)\n'
        '\t\t\t\t\tcontinue;\n\n'
        '\t\t\t\tif (src->health <= 0)\n'
        '\t\t\t\t\tcontinue;\n\n'
        '\t\t\t\tif (src->client)\n'
        '\t\t\t\t\tcontinue;\n\n'
        '\t\t\t\tif (src->cast_group < 2)\n'
        '\t\t\t\t\tcontinue;\n\n'
        '\t\t\t\tAI_CheckRecordMemory( src, dest );\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (src_index >= level.num_characters)\n'
        '\t\tsrc_index = 0;\n\n'
        '\tfor ( ; src_index < level.num_characters; src_index++)\n'
        '\t{\n'
        '\t\tif (!level.characters[src_index])\n'
        '\t\t\tcontinue;\n\n'
        '\t\tsrc = level.characters[src_index];\n\n'
        '\t\tif (!src->inuse || src->health <= 0)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (src->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tfor ( ; dest_index < level.num_characters; dest_index++ )\n'
        '\t\t{\n'
        '\t\t\tif (!level.characters[dest_index])\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tdest = level.characters[dest_index];\n\n'
        '\t\t\tif (src == dest || !dest->inuse)\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (dest->client && deathmatch->value && (dest->health <= 0 || dest->solid == SOLID_NOT || !KPX_ValidCharIndex (dest)))\n'
        '\t\t\t\tcontinue;\n\n'
        '\t\t\tif (dest->client && (src->cast_group >= 2))\n'
        '\t\t\t\tcontinue;\t\t// already processed above\n',
        'g_ai_memory.c AI_UpdateCharacterMemories',
    )
    text = replace_once(
        text,
        '\tplayer = &g_edicts[1];\n\t\n'
        '\tif (!player->client)\n'
        '\t\treturn false;\n\n'
        '\tif (player->client->gun_noise)\n'
        '\t{\n'
        '\t\tif (\t(self->cast_group || directly_infront(player, self))\n'
        '\t\t\t&&\tgi.inPVS (player->s.origin, self->s.origin))\n'
        '\t\t{\n'
        '\t\t\tVectorSubtract (player->s.origin, self->s.origin, vec);\n'
        '\t\t\tdist = VectorLength (vec);\n\n'
        '\t\t\t// if (self->moral > MORAL_HAPPY)\n'
        '\t\t\tif (dist < 1538)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (self->gun_noise_delay)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tself->cast_info.aiflags |= AI_HEARD_GUN_SHOT;\n'
        '\t\t\t\t\tAI_ReactDelay (self, player);\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\tAI_MakeEnemy (self, player, 0);\t\t\t\n'
        '\t\t\t\treturn true;\n'
        '\t\t\t}\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint c;\n'
        '\t\tfor (c = 1; c <= (int)maxclients->value; c++)\n'
        '\t\t{\n'
        '\t\t\tplayer = &g_edicts[c];\n'
        '\t\t\tif (!player->inuse || !player->client || player->health <= 0 || player->solid == SOLID_NOT)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (!player->client->gun_noise || !KPX_ValidCharIndex (player))\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif ((self->cast_group || directly_infront(player, self)) && gi.inPVS (player->s.origin, self->s.origin))\n'
        '\t\t\t{\n'
        '\t\t\t\tVectorSubtract (player->s.origin, self->s.origin, vec);\n'
        '\t\t\t\tdist = VectorLength (vec);\n'
        '\t\t\t\tif (dist < 1538)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tif (self->gun_noise_delay)\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tself->cast_info.aiflags |= AI_HEARD_GUN_SHOT;\n'
        '\t\t\t\t\t\tAI_ReactDelay (self, player);\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t\telse\n'
        '\t\t\t\t\t\tAI_MakeEnemy (self, player, 0);\n'
        '\t\t\t\t\treturn true;\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\treturn false;\n'
        '\t}\n\n'
        '\tplayer = &g_edicts[1];\n\t\n'
        '\tif (!player->client)\n'
        '\t\treturn false;\n\n'
        '\tif (player->client->gun_noise)\n'
        '\t{\n'
        '\t\tif (\t(self->cast_group || directly_infront(player, self))\n'
        '\t\t\t&&\tgi.inPVS (player->s.origin, self->s.origin))\n'
        '\t\t{\n'
        '\t\t\tVectorSubtract (player->s.origin, self->s.origin, vec);\n'
        '\t\t\tdist = VectorLength (vec);\n\n'
        '\t\t\t// if (self->moral > MORAL_HAPPY)\n'
        '\t\t\tif (dist < 1538)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (self->gun_noise_delay)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tself->cast_info.aiflags |= AI_HEARD_GUN_SHOT;\n'
        '\t\t\t\t\tAI_ReactDelay (self, player);\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\tAI_MakeEnemy (self, player, 0);\t\t\t\n'
        '\t\t\t\treturn true;\n'
        '\t\t\t}\n',
        'g_ai_memory.c AI_HearPlayer',
    )
    return text


def patch_g_ai_fight_c(text):
    if 'KPX_DMHasCast' in text:
        return text
    text = replace_once(
        text,
        '\tif (deathmatch->value)\n'
        '\t\treturn;\n\n'
        '\tent->s.origin[2] += 4;\n'
        '\told_time = level.time;\n\n'
        '\tfor (i=1; i<level.num_characters; i++)\n'
        '\t{\n'
        '\t\tif (!level.characters[i] || level.characters[i]->health <= 0)\n'
        '\t\t\tcontinue;\n',
        '\tif (!KPX_DMHasCast ())\n'
        '\t\treturn;\n\n'
        '\tent->s.origin[2] += 4;\n'
        '\told_time = level.time;\n\n'
        '\tfor (i=1; i<level.num_characters; i++)\n'
        '\t{\n'
        '\t\tif (!level.characters[i] || !level.characters[i]->inuse || level.characters[i]->client || level.characters[i]->health <= 0)\n'
        '\t\t\tcontinue;\n',
        'g_ai_fight.c AI_AvoidDangerousEntity',
    )
    text = replace_once(
        text,
        '\t\tif (!ent || ent->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (!ent->enemy)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (ent->health <= 0)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (ent->enemy->health <= 0)\n'
        '\t\t\tcontinue;\n',
        '\t\tif (!ent || !ent->inuse || ent->client)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (!ent->enemy)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (ent->health <= 0)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (!ent->enemy->inuse || ent->enemy->health <= 0)\n'
        '\t\t{\n'
        '\t\t\tif (deathmatch->value && !ent->enemy->inuse)\n'
        '\t\t\t\tent->enemy = NULL;\n'
        '\t\t\tcontinue;\n'
        '\t\t}\n',
        'g_ai_fight.c AI_ProcessCombat',
    )
    return text


def patch_g_ai_c(text):
    if 'KPX_ValidCharIndex' in text:
        return text
    text = replace_once(
        text,
        '\t// check our current talk_ent\n'
        '\tif (self->cast_info.talk_ent)\n'
        '\t{\n'
        '\t\tif (!(cast = level.global_cast_memory[self->character_index][self->cast_info.talk_ent->character_index]))\n',
        '\t// check our current talk_ent\n'
        '\tif (self->cast_info.talk_ent)\n'
        '\t{\n'
        '\t\tif (!KPX_ValidCharIndex (self) || !KPX_ValidCharIndex (self->cast_info.talk_ent) ||\n'
        '\t\t\t!(cast = level.global_cast_memory[self->character_index][self->cast_info.talk_ent->character_index]))\n',
        'g_ai.c AI_CheckTalk talk_ent',
    )
    text = replace_once(
        text,
        '\tfor (i=1; i<=maxclients->value; i++)\n'
        '\t{\n'
        '\t\tif (g_edicts[i].client && g_edicts[i].health > 0)\n'
        '\t\t{\n\n'
        '\t\t\tcast = level.global_cast_memory[self->character_index][g_edicts[i].character_index];\n',
        '\tfor (i=1; i<=maxclients->value; i++)\n'
        '\t{\n'
        '\t\tif (g_edicts[i].inuse && g_edicts[i].client && g_edicts[i].health > 0 && g_edicts[i].solid != SOLID_NOT &&\n'
        '\t\t\tKPX_ValidCharIndex (self) && KPX_ValidCharIndex (&g_edicts[i]))\n'
        '\t\t{\n\n'
        '\t\t\tcast = level.global_cast_memory[self->character_index][g_edicts[i].character_index];\n',
        'g_ai.c AI_CheckTalk clients',
    )
    text = replace_once(
        text,
        '\tif ((talk_ent->health <= 0) || !visible(self, talk_ent) || !infront(talk_ent, self))\n'
        '\t{\n'
        '\t\tself->cast_info.talk_ent = NULL;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tmem = level.global_cast_memory[self->character_index][talk_ent->character_index];\n',
        '\tif (!talk_ent->inuse || (talk_ent->health <= 0) || !visible(self, talk_ent) || !infront(talk_ent, self) ||\n'
        '\t\t!KPX_ValidCharIndex (self) || !KPX_ValidCharIndex (talk_ent))\n'
        '\t{\n'
        '\t\tself->cast_info.talk_ent = NULL;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tmem = level.global_cast_memory[self->character_index][talk_ent->character_index];\n',
        'g_ai.c AI_TalkThink guard',
    )
    text = replace_once(
        text,
        '\t\tif (gi.inPVS( g_edicts[1].s.origin, self->s.origin ))\n',
        '\t\tif (g_edicts[1].inuse && gi.inPVS( g_edicts[1].s.origin, self->s.origin ))\n',
        'g_ai.c noroute inPVS guard',
    )
    return text


def patch_g_ai_ents_c(text):
    if 'KPX_AllowDM_AllCast' in text:
        return text
    text = replace_exact(text, 'if (deathmatch->value)', 'if (!KPX_AllowDM_AllCast ())', 10, 'g_ai_ents.c deathmatch')
    text = replace_once(
        text,
        '\t\tmem = level.global_cast_memory[i][other->character_index];\n',
        '\t\tif (!KPX_ValidCharIndex (other))\n'
        '\t\t\treturn;\n\n'
        '\t\tmem = level.global_cast_memory[i][other->character_index];\n',
        'g_ai_ents.c ai_event_hostile_touch guard',
    )
    return text


def patch_g_combat_c(text):
    if 'KPX_DM_COMBAT_GUARDS' not in text:
        text = replace_once(
            text,
            '\t\t{\n'
            '\t\t\tedict_t *player;\n'
            '\t\t\tcast_memory_t *cast_memory;\n\n'
            '\t\t\tplayer = &g_edicts[1];\n'
            '\t\t\t\n'
            '\t\t\tcast_memory = level.global_cast_memory[targ->character_index][player->character_index];\n\n'
            '\t\t\tif (cast_memory && cast_memory->flags & MEMORY_HIRED)\n'
            '\t\t\t\tplayer->client->pers.friends--;\n\n'
            '\t\t}\n',
            '\t\t/* KPX_DM_COMBAT_GUARDS: avoid g_edicts[1] client deref in DM */\n'
            '\t\tif (!deathmatch->value)\n'
            '\t\t{\n'
            '\t\t\tedict_t *player;\n'
            '\t\t\tcast_memory_t *cast_memory;\n\n'
            '\t\t\tplayer = &g_edicts[1];\n'
            '\t\t\tif (player->client && KPX_ValidCharIndex (targ) && KPX_ValidCharIndex (player))\n'
            '\t\t\t{\n'
            '\t\t\t\tcast_memory = level.global_cast_memory[targ->character_index][player->character_index];\n\n'
            '\t\t\t\tif (cast_memory && cast_memory->flags & MEMORY_HIRED)\n'
            '\t\t\t\t\tplayer->client->pers.friends--;\n'
            '\t\t\t}\n'
            '\t\t}\n',
            'g_combat.c Killed player friends guard',
        )
        text = replace_once(
            text,
            '\t\tif (attacker->client && attacker->client->gun_noise) // a guy killed with the silencer should not wake the others up\n',
            '\t\tif (attacker && attacker->client && attacker->client->gun_noise) // a guy killed with the silencer should not wake the others up\n',
            'g_combat.c Killed attacker guard',
        )
        text = replace_once(
            text,
            '\t\tif (!targ->enemy && (targ->missteam++ > 0) && level.global_cast_memory[targ->character_index][attacker->character_index])\n',
            '\t\tif (!targ->enemy && (targ->missteam++ > 0) && KPX_ValidCharIndex (targ) && KPX_ValidCharIndex (attacker) && level.global_cast_memory[targ->character_index][attacker->character_index])\n',
            'g_combat.c hired ff guard',
        )
        text = replace_exact(
            text,
            '\t\tif ((OnSameTeam (targ, attacker)) && (!targ->client->pers.friendly_vulnerable))\n',
            '\t\tif (targ->client && attacker && attacker->client && (OnSameTeam (targ, attacker)) && (!targ->client->pers.friendly_vulnerable))\n',
            2,
            'g_combat.c OnSameTeam non-client guard',
        )
    if 'kpx_jumppad' not in text:
        text = replace_once(
            text,
            '\tif (((dflags & DAMAGE_NO_KNOCKBACK)) || (targ->nokickbackflag))\n'
            '\t\tknockback = 0;\n',
            '\tif (targ->client && targ->client->kpx_jumppad)\n'
            '\t\tdflags |= DAMAGE_NO_KNOCKBACK;\n\n'
            '\tif (((dflags & DAMAGE_NO_KNOCKBACK)) || (targ->nokickbackflag))\n'
            '\t\tknockback = 0;\n',
            'g_combat.c T_Damage jumppad no knockback',
        )
    return text


def patch_g_trigger_c(text):
    if 'kpx_jumppad' not in text:
        text = replace_once(
            text,
            'void trigger_push_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tif (strcmp(other->classname, "grenade") == 0)\n'
            '\t{\n'
            '\t\tVectorScale (self->movedir, self->speed * 10, other->velocity);\n'
            '\t}\n'
            '\telse if (other->health > 0)\n'
            '\t{\n'
            '\t\tVectorScale (self->movedir, self->speed * 10, other->velocity);\n\n'
            '\t\tif (other->client)\n'
            '\t\t{\n'
            '\t\t\t// don\'t take falling damage immediately from this\n'
            '\t\t\tVectorCopy (other->velocity, other->client->oldvelocity);\n',
            'void trigger_push_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tif (strcmp(other->classname, "grenade") == 0)\n'
            '\t{\n'
            '\t\tVectorScale (self->movedir, self->speed * 10, other->velocity);\n'
            '\t}\n'
            '\telse if (other->health > 0)\n'
            '\t{\n'
            '\t\tVectorScale (self->movedir, self->speed * 10, other->velocity);\n\n'
            '\t\tif (other->client)\n'
            '\t\t{\n'
            '\t\t\t// don\'t take falling damage immediately from this\n'
            '\t\t\tVectorCopy (other->velocity, other->client->oldvelocity);\n'
            '\t\t\tif ((self->spawnflags & 2) && KPX_AllowDM_JumppadLock ())\n'
            '\t\t\t\tother->client->kpx_jumppad = 1;\n',
            'g_trigger.c trigger_push_touch jumppad lock',
        )
        text = replace_once(
            text,
            'void hurt_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tint\t\tdflags;\n\n'
            '\tif (!other->takedamage)\n'
            '\t\treturn;\n',
            'void hurt_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tint\t\tdflags;\n\n'
            '\tif (!other->takedamage)\n'
            '\t\treturn;\n\n'
            '\tif (teamplay->value && (self->style == 1 || self->style == 2) && KPX_AllowDM_ModernEntities ())\n'
            '\t{\n'
            '\t\tif (!other->client || other->client->pers.team != self->style)\n'
            '\t\t\treturn;\n'
            '\t}\n',
            'g_trigger.c hurt_touch team filter',
        )
        text = replace_once(
            text,
            '\t\t\tgi.sound(other, CHAN_VOICE, gi.soundindex("world/shock.wav"), 1, ATTN_NORM, 0);\n'
            '\t\t\tT_Damage (other, other, other, vec3_origin, other->s.origin, vec3_origin, self->dmg, self->dmg, dflags, MOD_FALLING);\t\n',
            '\t\t\tgi.sound(other, CHAN_VOICE, gi.soundindex("world/shock.wav"), 1, ATTN_NORM, 0);\n'
            '\t\t\tT_Damage (other, other, other, vec3_origin, other->s.origin, vec3_origin, self->dmg, self->dmg, dflags, KPX_AllowDM_ModernEntities () ? MOD_ELECTRIC : MOD_FALLING);\n',
            'g_trigger.c hurt_touch_electric MOD_ELECTRIC',
        )
    if 'g_unrestricted_keys' not in text:
        text = replace_once(
            text,
            '\tif (self->spawnflags & 8)\n'
            '\t\tdflags = DAMAGE_NO_PROTECTION;\n'
            '\telse\n'
            '\t\tdflags = 0;\n'
            '\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, self->dmg, dflags, MOD_TRIGGER_HURT);\n',
            '\tif (g_unrestricted_keys && g_unrestricted_keys->value && self->dmg < 0)\n'
            '\t{\n'
            '\t\tif (other->health > 0 && other->health < other->max_health)\n'
            '\t\t{\n'
            '\t\t\tother->health -= self->dmg;\n'
            '\t\t\tif (other->health > other->max_health)\n'
            '\t\t\t\tother->health = other->max_health;\n'
            '\t\t\tif (other->client)\n'
            '\t\t\t{\n'
            '\t\t\t\tother->client->bonus_alpha = 0.15f;\n'
            '\t\t\t\tother->client->bonus_alpha_color = 2;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tif (self->spawnflags & 8)\n'
            '\t\tdflags = DAMAGE_NO_PROTECTION;\n'
            '\telse\n'
            '\t\tdflags = 0;\n'
            '\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, self->dmg, dflags, MOD_TRIGGER_HURT);\n',
            'g_trigger.c hurt_touch negative dmg heal',
        )
    return text


def patch_ai_dog_c(text):
    if 'KPX_AllowDM_AllCast' in text:
        return text
    text = replace_once(
        text,
        '\tif ((talk_ent->health <= 0) || !visible(self, talk_ent) || !infront(talk_ent, self))\n'
        '\t{\n'
        '\t\tself->cast_info.talk_ent = NULL;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tmem = level.global_cast_memory[self->character_index][talk_ent->character_index];\n',
        '\tif (!talk_ent->inuse || (talk_ent->health <= 0) || !visible(self, talk_ent) || !infront(talk_ent, self) ||\n'
        '\t\t!KPX_ValidCharIndex (self) || !KPX_ValidCharIndex (talk_ent))\n'
        '\t{\n'
        '\t\tself->cast_info.talk_ent = NULL;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tmem = level.global_cast_memory[self->character_index][talk_ent->character_index];\n',
        'ai_dog.c dog_talk_think guard',
    )
    text = replace_once(text, '\tif (deathmatch->value)\n', '\tif (!KPX_AllowDM_AllCast ())\n', 'ai_dog.c SP_cast_dog')
    return text


def patch_g_joe_misc_c(text):
    if 'KPX_AllowDM_BumSit' not in text:
        text = replace_once(
            text,
            'void SP_cast_buma (edict_t *self)\n{\n\tint i;\n\n    if (deathmatch->value)\n',
            'void SP_cast_buma (edict_t *self)\n{\n\tint i;\n\n    if (!KPX_AllowDM_BumSit ())\n',
            'g_joe_misc.c SP_cast_buma',
        )
        text = replace_once(
            text,
            'void SP_cast_bumb (edict_t *self)\n{\n\tint i;\n\n\tif (deathmatch->value)\n',
            'void SP_cast_bumb (edict_t *self)\n{\n\tint i;\n\n\tif (!KPX_AllowDM_BumSit ())\n',
            'g_joe_misc.c SP_cast_bumb',
        )
    if 'KPX_AllowDM_Props' not in text:
        # All remaining if (deathmatch->value) checks in g_joe_misc.c are SP_props* and SP_elements_rain/snowcloud
        count = text.count('if (deathmatch->value)')
        if count != 119:
            raise ValueError(f'g_joe_misc.c props deathmatch checks: expected 119, found {count}')
        text = text.replace('if (deathmatch->value)', 'if (!KPX_AllowDM_Props ())')
        text = replace_once(
            text,
            'void SP_props_hydrant (edict_t *self)\n',
            'void SP_black_box (edict_t *self)\n'
            '{\n'
            '\tif (!KPX_AllowDM_ModernEntities ())\n'
            '\t{\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tself->solid = SOLID_BBOX;\n'
            '\tself->movetype = MOVETYPE_NONE;\n'
            '\tself->model = "models/box.mdx";\n'
            '\tself->s.modelindex = gi.modelindex (self->model);\n'
            '\tVectorSet (self->mins, -250, -250, -250);\n'
            '\tVectorSet (self->maxs, 250, 250, 250);\n'
            '\tself->surfacetype = SURF_CONCRETE;\n'
            '\tgi.linkentity (self);\n'
            '}\n\n'
            'void SP_props_hydrant (edict_t *self)\n',
            'g_joe_misc.c SP_black_box',
        )
    if 'g_rat_no_damage' not in text:
        text = replace_once(
            text,
            'int check_rat_hit_player(edict_t *ent)\n'
            '{\n'
            '\ttrace_t tr;\n'
            '\tvec3_t\tendpos, forward;\n',
            'int check_rat_hit_player(edict_t *ent)\n'
            '{\n'
            '\ttrace_t tr;\n'
            '\tvec3_t\tendpos, forward;\n\n'
            '\tif (ent->dmg <= 0)\n'
            '\t\treturn false;\n',
            'g_joe_misc.c check_rat_hit_player zero dmg guard',
        )
        text = replace_once(
            text,
            'void rat_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tif (!other->client)\n'
            '\t\treturn;\n',
            'void rat_touch (edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf)\n'
            '{\n'
            '\tif (!other->client)\n'
            '\t\treturn;\n\n'
            '\tif (self->dmg <= 0)\n'
            '\t\treturn;\n',
            'g_joe_misc.c rat_touch zero dmg guard',
        )
        text = replace_once(
            text,
            '\tself->cast_info.aiflags = AI_NOSTEP;\n\n'
            '\tif (!self->dmg)\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tself->think = rat_go;\n',
            '\tself->cast_info.aiflags = AI_NOSTEP;\n\n'
            '\tif (!self->dmg && !(g_rat_no_damage && g_rat_no_damage->value))\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tself->think = rat_go;\n',
            'g_joe_misc.c SP_props_rat g_rat_no_damage',
        )
        text = replace_once(
            text,
            '\tself->die = rat_die;\n'
            '\tself->touch = rat_touch;\n'
            '\tself->takedamage = DAMAGE_YES;\n'
            '\tself->cast_info.aiflags = AI_NOSTEP;\n\n'
            '\tif (!self->dmg)\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tif (self->targetname)\n',
            '\tself->die = rat_die;\n'
            '\tself->touch = rat_touch;\n'
            '\tself->takedamage = DAMAGE_YES;\n'
            '\tself->cast_info.aiflags = AI_NOSTEP;\n\n'
            '\tif (!self->dmg && !(g_rat_no_damage && g_rat_no_damage->value))\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tif (self->targetname)\n',
            'g_joe_misc.c SP_props_rat_trigger g_rat_no_damage',
        )
        text = replace_once(
            text,
            '\tself->fxdensity = self->deadticks; \n\n'
            '\tif (!self->dmg)\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tself->firetype = 0;\n\n'
            '\tself->think = rat_spawn_first_think;\n',
            '\tself->fxdensity = self->deadticks; \n\n'
            '\tif (!self->dmg && !(g_rat_no_damage && g_rat_no_damage->value))\n'
            '\t\tself->dmg = 2;\n\n'
            '\tif (!self->health)\n'
            '\t\tself->health = 10;\n\n'
            '\tself->firetype = 0;\n\n'
            '\tself->think = rat_spawn_first_think;\n',
            'g_joe_misc.c SP_props_rat_spawner g_rat_no_damage',
        )
    return text


def patch_voice_c(text):
    if 'deathmatch->value || VectorDistance( g_edicts[1].s.origin, self->s.origin ) < 1024' in text and 'if (VectorDistance( g_edicts[1].s.origin, self->s.origin ) < 1024)' not in text:
        return text
    text = replace_exact(
        text,
        'if (VectorDistance( g_edicts[1].s.origin, self->s.origin ) < 1024)',
        'if (deathmatch->value || VectorDistance( g_edicts[1].s.origin, self->s.origin ) < 1024)',
        3,
        'voice.c DM distance check',
    )
    text = replace_exact(
        text,
        'else if (other->client)',
        'else if (other && other->client)',
        4,
        'voice.c other NULL guard',
    )
    return text


CS_ITEMS_COUNTS = {
    'g_items.c': 2,
    'g_pawn.c': 6,
    'ep_posionville.c': 1,
    'ep_radiocity.c': 1,
    'ep_shipyards.c': 3,
    'ep_skidrow.c': 3,
    'ep_steeltown.c': 2,
}


def patch_p_weapon_c(text):
    if 'KPX_WeaponCancelEnabled' in text:
        return text

    helpers = (
        'static qboolean KPX_WeaponCancelEnabled (void)\n'
        '{\n'
        '\tif (sv_reload_cancel && sv_reload_cancel->modified)\n'
        '\t{\n'
        '\t\tsv_reload_cancel->modified = false;\n'
        '\t\tif (g_weapon_cancel)\n'
        '\t\t{\n'
        '\t\t\tgi.cvar_set ("g_weapon_cancel", sv_reload_cancel->value ? "1" : "0");\n'
        '\t\t\tg_weapon_cancel->modified = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (g_weapon_cancel && g_weapon_cancel->modified)\n'
        '\t{\n'
        '\t\tg_weapon_cancel->modified = false;\n'
        '\t\tif (sv_reload_cancel)\n'
        '\t\t{\n'
        '\t\t\tgi.cvar_set ("sv_reload_cancel", g_weapon_cancel->value ? "1" : "0");\n'
        '\t\t\tsv_reload_cancel->modified = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\treturn (g_weapon_cancel && g_weapon_cancel->value != 0.0f);\n'
        '}\n\n'
        'static void KPX_ClearPendingReload (gclient_t *cl)\n'
        '{\n'
        '\tif (!cl)\n'
        '\t\treturn;\n'
        '\tcl->kpx_reload_pending_max = 0;\n'
        '\tcl->kpx_reload_pending_clip = 0;\n'
        '\tcl->kpx_reload_pending_ammo = 0;\n'
        '}\n\n'
        'static void KPX_CommitPendingReload (gclient_t *cl)\n'
        '{\n'
        '\tint max_rounds, clip_idx, ammo_idx, rounds;\n'
        '\tif (!cl || cl->kpx_reload_pending_max <= 0)\n'
        '\t\treturn;\n'
        '\tmax_rounds = cl->kpx_reload_pending_max;\n'
        '\tclip_idx = cl->kpx_reload_pending_clip;\n'
        '\tammo_idx = cl->kpx_reload_pending_ammo;\n'
        '\tKPX_ClearPendingReload (cl);\n'
        '\tif (clip_idx <= 0 || ammo_idx <= 0)\n'
        '\t\treturn;\n'
        '\tcl->pers.inventory[ammo_idx] += cl->pers.weapon_clip[clip_idx];\n'
        '\tif (cl->pers.inventory[ammo_idx] < max_rounds)\n'
        '\t\trounds = cl->pers.inventory[ammo_idx];\n'
        '\telse\n'
        '\t\trounds = max_rounds;\n'
        '\tcl->pers.weapon_clip[clip_idx] = rounds;\n'
        '\tcl->pers.inventory[ammo_idx] -= rounds;\n'
        '}\n\n'
        'static void KPX_StartClipReload (edict_t *ent, int gunframe, weaponstate_t state, int max_rounds)\n'
        '{\n'
        '\tgclient_t *cl = ent->client;\n'
        '\tint rounds;\n'
        '\tcl->ps.gunframe = gunframe;\n'
        '\tcl->weaponstate = state;\n'
        '\tif (KPX_WeaponCancelEnabled ())\n'
        '\t{\n'
        '\t\tcl->kpx_reload_pending_max = max_rounds;\n'
        '\t\tcl->kpx_reload_pending_clip = cl->clip_index;\n'
        '\t\tcl->kpx_reload_pending_ammo = cl->ammo_index;\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tKPX_ClearPendingReload (cl);\n'
        '\tcl->pers.inventory[cl->ammo_index] += cl->pers.weapon_clip[cl->clip_index];\n'
        '\tif (cl->pers.inventory[cl->ammo_index] < max_rounds)\n'
        '\t\trounds = cl->pers.inventory[cl->ammo_index];\n'
        '\telse\n'
        '\t\trounds = max_rounds;\n'
        '\tcl->pers.weapon_clip[cl->clip_index] = rounds;\n'
        '\tcl->pers.inventory[cl->ammo_index] -= rounds;\n'
        '}\n\n'
        'static int KPX_WeaponRecoilTicks (gclient_t *cl)\n'
        '{\n'
        '\tif (!cl)\n'
        '\t\treturn 0;\n'
        '\tswitch (cl->clip_index)\n'
        '\t{\n'
        '\tcase CLIP_SHOTGUN:\n'
        '\t\treturn 11;\n'
        '\tcase CLIP_GRENADES:\n'
        '\t\treturn 12;\n'
        '\tcase CLIP_ROCKETS:\n'
        '\t\treturn 8;\n'
        '\tcase CLIP_SLUGS:\n'
        '\t\treturn (cl->pers.pistol_mods & WEAPON_MOD_COOLING_JACKET) ? 8 : 15;\n'
        '\tcase CLIP_PISTOL:\n'
        '\t\treturn (cl->pers.pistol_mods & WEAPON_MOD_ROF) ? 3 : 5;\n'
        '\tdefault:\n'
        '\t\treturn 0;\n'
        '\t}\n'
        '}\n\n'
        'void ChangeWeapon (edict_t *ent)\n'
    )
    text = replace_once(text, 'void ChangeWeapon (edict_t *ent)\n', helpers, 'p_weapon.c helpers')

    # Clear pending reload & reload_weapon on ChangeWeapon
    text = replace_once(
        text,
        '\tent->client->pers.weapon = ent->client->newweapon;\n'
        '\tent->client->newweapon = NULL;\n'
        '\tent->client->machinegun_shots = 0;\n',
        '\tent->client->pers.weapon = ent->client->newweapon;\n'
        '\tent->client->newweapon = NULL;\n'
        '\tent->client->machinegun_shots = 0;\n'
        '\tent->client->reload_weapon = false;\n'
        '\tKPX_ClearPendingReload (ent->client);\n',
        'p_weapon.c ChangeWeapon clear pending',
    )

    # Weapon_Generic: allow instant cancel during WEAPON_RELOADING_SPISTOL, WEAPON_RELOADING,
    # WEAPON_RELOAD_CYCLE, and WEAPON_ACTIVATING when g_weapon_cancel is enabled,
    # commit deferred clip refill upon reload completion, and enforce per-weapon recoil lock
    # so rapid swap-back cannot fire faster than stock cycle time.
    text = replace_once(
        text,
        '\tif (ent->client->weaponstate ==\tWEAPON_RELOADING_SPISTOL)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_OFFSET_FOR_SPISTOL)\n'
        '\t\t{\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST;\n'
        '\t\t\treturn;\n'
        '\t\t}\n\n'
        '\t\tent->client->ps.gunframe++;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tif (ent->client->weaponstate ==\tWEAPON_RELOADING)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_FIRE_LAST)\n'
        '\t\t{\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST;\n'
        '\t\t\treturn;\n'
        '\t\t}\n\n'
        '\t\tent->client->ps.gunframe++;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tif (ent->client->weaponstate == WEAPON_RELOAD_CYCLE)\n'
        '\t{\n'
        '\t\t/*\n'
        '\t\tif ( ((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK) )\n'
        '\t\t{\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST;\t\t\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t*/\n'
        '\t\t{\n'
        '\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t}\n',
        '\tif (ent->client->weaponstate ==\tWEAPON_RELOADING_SPISTOL)\n'
        '\t{\n'
        '\t\tif (ent->client->newweapon && KPX_WeaponCancelEnabled ())\n'
        '\t\t{\n'
        '\t\t\tKPX_ClearPendingReload (ent->client);\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tChangeWeapon (ent);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_OFFSET_FOR_SPISTOL)\n'
        '\t\t{\n'
        '\t\t\tKPX_CommitPendingReload (ent->client);\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST;\n'
        '\t\t\treturn;\n'
        '\t\t}\n\n'
        '\t\tent->client->ps.gunframe++;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tif (ent->client->weaponstate ==\tWEAPON_RELOADING)\n'
        '\t{\n'
        '\t\tif (ent->client->newweapon && KPX_WeaponCancelEnabled ())\n'
        '\t\t{\n'
        '\t\t\tKPX_ClearPendingReload (ent->client);\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tChangeWeapon (ent);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_FIRE_LAST)\n'
        '\t\t{\n'
        '\t\t\tKPX_CommitPendingReload (ent->client);\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST;\n'
        '\t\t\treturn;\n'
        '\t\t}\n\n'
        '\t\tent->client->ps.gunframe++;\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tif (ent->client->weaponstate == WEAPON_RELOAD_CYCLE)\n'
        '\t{\n'
        '\t\tif (ent->client->newweapon && KPX_WeaponCancelEnabled ())\n'
        '\t\t{\n'
        '\t\t\tKPX_ClearPendingReload (ent->client);\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tChangeWeapon (ent);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t\t{\n'
        '\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_Generic reload states',
    )

    text = replace_once(
        text,
        '\tif (ent->client->weaponstate == WEAPON_ACTIVATING)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_ACTIVATE_LAST)\n',
        '\tif (ent->client->weaponstate == WEAPON_ACTIVATING)\n'
        '\t{\n'
        '\t\tif (ent->client->newweapon && KPX_WeaponCancelEnabled ())\n'
        '\t\t{\n'
        '\t\t\tKPX_ClearPendingReload (ent->client);\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tChangeWeapon (ent);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t\tif (ent->client->ps.gunframe == FRAME_ACTIVATE_LAST)\n',
        'p_weapon.c Weapon_Generic activating cancel',
    )

    # Guard WEAPON_READY -> WEAPON_FIRING against per-weapon recoil cooldown lock (anti-exploit)
    text = replace_once(
        text,
        '\tif (ent->client->weaponstate == WEAPON_READY)\n'
        '\t{\n'
        '\t\tif ( ((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK) )\n'
        '\t\t{\n'
        '\t\t\tent->client->latched_buttons &= ~BUTTON_ATTACK;\n'
        '\t\t\t\n'
        '\t\t\tif (ent->client->clip_index == CLIP_PISTOL',
        '\tif (ent->client->weaponstate == WEAPON_READY)\n'
        '\t{\n'
        '\t\tint kpx_cidx = ent->client->clip_index;\n'
        '\t\tqboolean kpx_locked = (KPX_WeaponCancelEnabled () && kpx_cidx > 0 && kpx_cidx < 16 &&\n'
        '\t\t\tlevel.framenum < ent->client->kpx_weapon_fire_lock[kpx_cidx]);\n'
        '\t\tif (!kpx_locked && ((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK) )\n'
        '\t\t{\n'
        '\t\t\tint kpx_rticks = KPX_WeaponRecoilTicks (ent->client);\n'
        '\t\t\tent->client->latched_buttons &= ~BUTTON_ATTACK;\n'
        '\t\t\tif (kpx_rticks > 0 && kpx_cidx > 0 && kpx_cidx < 16)\n'
        '\t\t\t\tent->client->kpx_weapon_fire_lock[kpx_cidx] = level.framenum + kpx_rticks;\n'
        '\t\t\t\n'
        '\t\t\tif (ent->client->clip_index == CLIP_PISTOL',
        'p_weapon.c Weapon_Generic fire recoil lock',
    )

    # Pistol auto-reload at frame 10 inside Weapon_Pistol_Fire -> defer clip refill via WEAPON_RELOADING
    text = replace_once(
        text,
        '\telse if (ent->client->ps.gunframe == 10)\n'
        '\t{\n'
        '\t\tif (!ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t{\n'
        '\t\t\t\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tent->client->ps.gunframe++;\t\n'
        '\t\t\tif (ent->client->pers.pistol_mods & WEAPON_MOD_RELOAD)\n'
        '\t\t\t\t;//gi.dprintf ("need fast reload sound\\n");\n'
        '\t\t\telse\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n\n'
        '\t\t\tif (! ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t\t{\n'
        '\t\t\t\tif (level.time >= ent->pain_debounce_time)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\tent->pain_debounce_time = level.time + 1;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tNoAmmoWeaponChange (ent);\n'
        '\t\t\t}\n'
        '\t\t}\n',
        '\telse if (ent->client->ps.gunframe == 10)\n'
        '\t{\n'
        '\t\tif (!ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t{\n'
        '\t\t\tif (!ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\t\tif (level.time >= ent->pain_debounce_time)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\tent->pain_debounce_time = level.time + 1;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tNoAmmoWeaponChange (ent);\n'
        '\t\t\t}\n'
        '\t\t\telse if (KPX_WeaponCancelEnabled ())\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 11, WEAPON_RELOADING, MAX_PISTOL_ROUNDS);\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\t\tif (!(ent->client->pers.pistol_mods & WEAPON_MOD_RELOAD))\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n'
        '\t\t}\n',
        'p_weapon.c Weapon_Pistol_Fire auto reload',
    )

    # Pistol manual & idle-empty reload (guard against re-entering at frame 28 while WEAPON_RELOADING!)
    text = replace_once(
        text,
        '\tif (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 28 && ent->client->ps.gunframe <= 44)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 10;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 28 && ent->client->ps.gunframe <= 44)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 10;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t}\n'
        '\t}\n',
        '\tif (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate == WEAPON_READY && ent->client->ps.gunframe >= 28 && ent->client->ps.gunframe <= 44)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_PISTOL_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 10, WEAPON_RELOADING, MAX_PISTOL_ROUNDS);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 28 && ent->client->ps.gunframe <= 44)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 10, WEAPON_RELOADING, MAX_PISTOL_ROUNDS);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_Pistol reload',
    )

    # SPistol auto-reload at frame 25 inside Weapon_SPistol_Fire
    text = replace_once(
        text,
        '\telse if (ent->client->ps.gunframe == 25)\n'
        '\t{\n'
        '\t\tif (!ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t{\n'
        '\t\t\t\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tent->client->ps.gunframe++;\t\n'
        '\t\t\tif (ent->client->pers.pistol_mods & WEAPON_MOD_RELOAD)\n'
        '\t\t\t\t;//gi.dprintf ("need fast reload sound\\n");\n'
        '\t\t\telse\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n\n'
        '\t\t\tif (! ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t\t{\n'
        '\t\t\t\tif (level.time >= ent->pain_debounce_time)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\tent->pain_debounce_time = level.time + 1;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tNoAmmoWeaponChange (ent);\n'
        '\t\t\t}\n'
        '\t\t}\n',
        '\telse if (ent->client->ps.gunframe == 25)\n'
        '\t{\n'
        '\t\tif (!ent->client->pers.weapon_clip[ent->client->clip_index])\n'
        '\t\t{\n'
        '\t\t\tif (!ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\t\tif (level.time >= ent->pain_debounce_time)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\tent->pain_debounce_time = level.time + 1;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tNoAmmoWeaponChange (ent);\n'
        '\t\t\t}\n'
        '\t\t\telse if (KPX_WeaponCancelEnabled ())\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 26, WEAPON_RELOADING_SPISTOL, MAX_PISTOL_ROUNDS);\n'
        '\t\t\t\tif (!(ent->client->pers.pistol_mods & WEAPON_MOD_RELOAD))\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tent->client->ps.gunframe++;\n'
        '\t\t\t\tif (!(ent->client->pers.pistol_mods & WEAPON_MOD_RELOAD))\n'
        '\t\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n'
        '\t\t}\n',
        'p_weapon.c Weapon_SPistol_Fire auto reload',
    )

    # SPistol manual & idle-empty reload
    text = replace_once(
        text,
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 50 && ent->client->ps.gunframe <= 65)\n'
        '\t\t{\n'
        '\t\t\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 25;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING_SPISTOL;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\t\n'
        '\t\tif (ent->client->ps.gunframe >= 50 && ent->client->ps.gunframe <= 65)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 25;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING_SPISTOL;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_PISTOL_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_PISTOL_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t}\n'
        '\t}\n',
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate == WEAPON_READY && ent->client->ps.gunframe >= 50 && ent->client->ps.gunframe <= 65)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_PISTOL_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 25, WEAPON_RELOADING_SPISTOL, MAX_PISTOL_ROUNDS);\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 50 && ent->client->ps.gunframe <= 65)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 25, WEAPON_RELOADING_SPISTOL, MAX_PISTOL_ROUNDS);\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/pistol/clip_out.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_SPistol reload',
    )

    # Tommygun manual & auto reload
    text = replace_once(
        text,
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_TOMMYGUN_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 6;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_TOMMYGUN_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\trounds = MAX_TOMMYGUN_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/machinegun/machgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 6;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_TOMMYGUN_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_TOMMYGUN_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/machinegun/machgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate != WEAPON_RELOADING && ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_TOMMYGUN_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 6, WEAPON_RELOADING, MAX_TOMMYGUN_ROUNDS);\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/machinegun/machgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 6, WEAPON_RELOADING, MAX_TOMMYGUN_ROUNDS);\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/machinegun/machgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_Tommygun reload',
    )

    # Shotgun: don't trap WEAPON_ACTIVATING when cycling past empty shotgun, and allow instant cancel when switching during reload_weapon
    text = replace_once(
        text,
        '\t\telse if (ent->client->newweapon)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 33;\n'
        '\t\t\tent->client->weaponstate = WEAPON_DROPPING;\n'
        '\t\t}\n',
        '\t\telse if (ent->client->newweapon)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tif (KPX_WeaponCancelEnabled ())\n'
        '\t\t\t{\n'
        '\t\t\t\tChangeWeapon (ent);\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t\tent->client->ps.gunframe = 33;\n'
        '\t\t\tent->client->weaponstate = WEAPON_DROPPING;\n'
        '\t\t}\n',
        'p_weapon.c Weapon_Shotgun cancel',
    )
    text = replace_once(
        text,
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->weaponstate != WEAPON_DROPPING\n'
        '\t\t&& !ent->client->buttons & BUTTON_ATTACK)\n',
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->weaponstate != WEAPON_DROPPING\n'
        '\t\t&& !(KPX_WeaponCancelEnabled () && ent->client->weaponstate == WEAPON_ACTIVATING)\n'
        '\t\t&& !ent->client->buttons & BUTTON_ATTACK)\n',
        'p_weapon.c Weapon_Shotgun activating guard',
    )

    # BAR / Heavy Machinegun manual & auto reload
    text = replace_once(
        text,
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 43 && ent->client->ps.gunframe <= 53)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_BARGUN_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 20;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_BARGUN_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\trounds = MAX_BARGUN_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/hmg/hmgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 43 && ent->client->ps.gunframe <= 53)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 20;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_BARGUN_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_BARGUN_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/hmg/hmgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate != WEAPON_RELOADING && ent->client->ps.gunframe >= 43 && ent->client->ps.gunframe <= 53)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_BARGUN_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 20, WEAPON_RELOADING, MAX_BARGUN_ROUNDS);\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/hmg/hmgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 43 && ent->client->ps.gunframe <= 53)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 20, WEAPON_RELOADING, MAX_BARGUN_ROUNDS);\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/hmg/hmgcock.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_Barmachinegun reload',
    )

    # Grenade Launcher manual & auto reload
    text = replace_once(
        text,
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 33 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_GRENADE_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 17;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_GRENADE_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\trounds = MAX_GRENADE_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/grenade_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 33 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 17;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_GRENADE_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_GRENADE_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/grenade_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate != WEAPON_RELOADING && ent->client->ps.gunframe >= 33 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_GRENADE_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 17, WEAPON_RELOADING, MAX_GRENADE_ROUNDS);\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/grenade_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 33 && ent->client->ps.gunframe <= 40)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 17, WEAPON_RELOADING, MAX_GRENADE_ROUNDS);\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/grenade_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_GrenadeLauncher reload',
    )

    # Rocket Launcher / Bazooka manual & auto reload
    text = replace_once(
        text,
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 41)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_ROCKET_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->client->ps.gunframe = 14;\n'
        '\t\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n'
        '\t\t\t\t\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] += ent->client->pers.weapon_clip[ent->client->clip_index];\t\n\n'
        '\t\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_ROCKET_ROUNDS)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse \n'
        '\t\t\t\t\trounds = MAX_ROCKET_ROUNDS;\n\n'
        '\t\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/rocket_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (!ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 41)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tent->client->ps.gunframe = 14;\n'
        '\t\t\tent->client->weaponstate = WEAPON_RELOADING;\n\n'
        '\t\t\tif (ent->client->pers.inventory[ent->client->ammo_index] < MAX_ROCKET_ROUNDS)\n'
        '\t\t\t{\n'
        '\t\t\t\trounds = ent->client->pers.inventory[ent->client->ammo_index];\n'
        '\t\t\t}\n'
        '\t\t\telse \n'
        '\t\t\t\trounds = MAX_ROCKET_ROUNDS;\n\n'
        '\t\t\tent->client->pers.weapon_clip[ent->client->clip_index] = rounds;\n'
        '\t\t\tent->client->pers.inventory[ent->client->ammo_index] -= rounds;\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/rocket_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        '\telse if (ent->client->reload_weapon)\n'
        '\t{\n'
        '\t\tif (ent->client->weaponstate != WEAPON_RELOADING && ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 41)\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.weapon_clip[ent->client->clip_index] < MAX_ROCKET_ROUNDS &&\n'
        '\t\t\t\tent->client->pers.inventory[ent->client->ammo_index] > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_StartClipReload (ent, 14, WEAPON_RELOADING, MAX_ROCKET_ROUNDS);\n'
        '\t\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/rocket_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t}\n\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t}\n'
        '\t}\n'
        '\telse if (ent->client->weaponstate == WEAPON_READY && !ent->client->pers.weapon_clip[ent->client->clip_index] && ent->client->pers.inventory[ent->client->ammo_index])\n'
        '\t{\n'
        '\t\tif (ent->client->ps.gunframe >= 30 && ent->client->ps.gunframe <= 41)\n'
        '\t\t{\n'
        '\t\t\tent->client->reload_weapon = false;\n'
        '\t\t\tKPX_StartClipReload (ent, 14, WEAPON_RELOADING, MAX_ROCKET_ROUNDS);\n'
        '\t\t\tgi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/rocket_launcher/reload.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t}\n'
        '\t}\n',
        'p_weapon.c Weapon_RocketLauncher reload',
    )

    return text


# =====================================================================================================================
# KPX General (1-25) + Bagman (26-34) gameplay layer (contract: board #8). Every function is idempotent via a marker.
# =====================================================================================================================

# >>> GP_SECTION_WEAPONS
def gp_weapons_patch_g_weapon_c(text):
    if 'KPX_GP_WEAPONS_G_WEAPON' in text:
        return text

    # 1. Insert shared static helpers right after #include "rd_game_sdk.h"
    helpers = (
        '#include "rd_game_sdk.h"\n\n'
        '/* KPX_GP_WEAPONS_G_WEAPON */\n'
        'static qboolean KPX_NoWeaponRng (void)\n'
        '{\n'
        '\treturn (deathmatch && deathmatch->value && sv_no_weapon_rng && sv_no_weapon_rng->value) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_MeleeConeEnabled (void)\n'
        '{\n'
        '\treturn (deathmatch && deathmatch->value && sv_melee_cone && sv_melee_cone->value) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_FlameHitEnabled (void)\n'
        '{\n'
        '\treturn (deathmatch && deathmatch->value && sv_flame_hit && sv_flame_hit->value) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_SameTeamNoFF (edict_t *attacker, edict_t *targ)\n'
        '{\n'
        '\tif (!teamplay || !teamplay->value || !dmflags || !(((int)dmflags->value) & DF_NO_FRIENDLY_FIRE))\n'
        '\t\treturn false;\n'
        '\tif (!attacker || !attacker->client || !targ || !targ->client)\n'
        '\t\treturn false;\n'
        '\tif (targ->client->pers.friendly_vulnerable)\n'
        '\t\treturn false;\n'
        '\treturn (targ->client->pers.team && targ->client->pers.team == attacker->client->pers.team) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_IsMeleeBackstab (edict_t *attacker, edict_t *victim)\n'
        '{\n'
        '\tvec3_t yaw_angles, v_fwd;\n'
        '\tfloat dx, dy, len, dot;\n'
        '\tif (!deathmatch || !deathmatch->value || !sv_melee_balance || !sv_melee_balance->value)\n'
        '\t\treturn false;\n'
        '\tif (!attacker || !victim || !victim->client || attacker == victim)\n'
        '\t\treturn false;\n'
        '\tyaw_angles[0] = 0.0f;\n'
        '\tyaw_angles[1] = victim->client->v_angle[YAW];\n'
        '\tyaw_angles[2] = 0.0f;\n'
        '\tAngleVectors (yaw_angles, v_fwd, NULL, NULL);\n'
        '\tdx = attacker->s.origin[0] - victim->s.origin[0];\n'
        '\tdy = attacker->s.origin[1] - victim->s.origin[1];\n'
        '\tlen = (float)sqrt (dx * dx + dy * dy);\n'
        '\tif (len < 0.001f)\n'
        '\t\treturn false;\n'
        '\tdot = (v_fwd[0] * dx + v_fwd[1] * dy) / len;\n'
        '\treturn (dot < -0.3f) ? true : false;\n'
        '}\n\n'
        'static void KPX_ApplyTeamGrenadeRF2 (edict_t *grenade, edict_t *owner)\n'
        '{\n'
        '\tif (!grenade || !owner || !owner->client)\n'
        '\t\treturn;\n'
        '\tif (!deathmatch || !deathmatch->value || !teamplay || !teamplay->value)\n'
        '\t\treturn;\n'
        '\tif (!bm_team_grenades || !bm_team_grenades->value)\n'
        '\t\treturn;\n'
        '\tif (owner->client->pers.team == 1)\n'
        '\t\tgrenade->s.renderfx2 |= KPX_RF2_TEAM1;\n'
        '\telse if (owner->client->pers.team == 2)\n'
        '\t\tgrenade->s.renderfx2 |= KPX_RF2_TEAM2;\n'
        '}\n'
    )
    text = replace_once(text, '#include "rd_game_sdk.h"\n', helpers, 'g_weapon.c helpers')

    # 2. Feature 1 (sv_no_weapon_rng): refactor fire_lead -> fire_lead_ex + deterministic spread/alpha/water + shotgun pattern
    text = replace_once(
        text,
        'static void fire_lead (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int te_impact, int hspread, int vspread, int mod)\n',
        'static void fire_lead_ex (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int te_impact, int hspread, int vspread, int mod, qboolean kpx_fixed_spread, float kpx_r, float kpx_u)\n',
        'g_weapon.c fire_lead signature',
    )
    text = replace_in_func(
        text,
        'static void fire_lead_ex (',
        '\t\tif (deathmatch->value && (mod == MOD_PISTOL || mod == MOD_SILENCER))\n'
        '\t\t{\n'
        '\t\t\tr = 0.0;\n'
        '\t\t\tu = 0.0;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tr = crandom()*hspread;\n'
        '\t\t\tu = crandom()*vspread;\n'
        '\t\t}\n',
        '\t\tif (kpx_fixed_spread)\n'
        '\t\t{\n'
        '\t\t\tr = kpx_r;\n'
        '\t\t\tu = kpx_u;\n'
        '\t\t}\n'
        '\t\telse if (KPX_NoWeaponRng () && self && self->client)\n'
        '\t\t{\n'
        '\t\t\tr = 0.0f;\n'
        '\t\t\tu = 0.0f;\n'
        '\t\t}\n'
        '\t\telse if (deathmatch->value && (mod == MOD_PISTOL || mod == MOD_SILENCER))\n'
        '\t\t{\n'
        '\t\t\tr = 0.0;\n'
        '\t\t\tu = 0.0;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tr = crandom()*hspread;\n'
        '\t\t\tu = crandom()*vspread;\n'
        '\t\t}\n',
        'g_weapon.c fire_lead spread',
    )
    text = replace_in_func(
        text,
        'static void fire_lead_ex (',
        '\t\t    if (crandom() < .93)\n',
        '\t\t    if (KPX_NoWeaponRng () || (crandom() < .93))\n',
        'g_weapon.c fire_lead alpha fence',
    )
    text = replace_in_func(
        text,
        'static void fire_lead_ex (',
        '\t\t\t\tr = crandom()*hspread*2;\n'
        '\t\t\t\tu = crandom()*vspread*2;\n',
        '\t\t\t\tif (KPX_NoWeaponRng ())\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tr = 0.0f;\n'
        '\t\t\t\t\tu = 0.0f;\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tr = crandom()*hspread*2;\n'
        '\t\t\t\t\tu = crandom()*vspread*2;\n'
        '\t\t\t\t}\n',
        'g_weapon.c fire_lead water refraction',
    )
    text = replace_once(
        text,
        'void fire_bullet (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int hspread, int vspread, int mod)\n',
        'static void fire_lead (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int te_impact, int hspread, int vspread, int mod)\n'
        '{\n'
        '\tfire_lead_ex (self, start, aimdir, damage, kick, te_impact, hspread, vspread, mod, false, 0.0f, 0.0f);\n'
        '}\n\n'
        'void fire_bullet (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int hspread, int vspread, int mod)\n',
        'g_weapon.c fire_lead wrapper',
    )
    text = replace_in_func(
        text,
        'void fire_shotgun (',
        '\tfor (i = 0; i < count; i++)\n'
        '\t\t// fire_lead (self, start, aimdir, damage, kick, TE_SHOTGUN, hspread, vspread, mod);\n'
        '\tfire_lead (self, start, aimdir, damage, kick, TE_GUNSHOT, hspread, vspread, mod);\n',
        '\tif (KPX_NoWeaponRng () && self && self->client)\n'
        '\t{\n'
        '\t\tconst float ring_scale = 0.765f;\n'
        '\t\tfor (i = 0; i < count; i++)\n'
        '\t\t{\n'
        '\t\t\tfloat r_off = 0.0f;\n'
        '\t\t\tfloat u_off = 0.0f;\n'
        '\t\t\tif (i > 0 && count > 1)\n'
        '\t\t\t{\n'
        '\t\t\t\tdouble ang = 1.5707963267948966 + (6.2831853071795865 * (double)(i - 1)) / (double)(count - 1);\n'
        '\t\t\t\tr_off = (float)(cos (ang) * ring_scale * hspread);\n'
        '\t\t\t\tu_off = (float)(sin (ang) * ring_scale * vspread);\n'
        '\t\t\t}\n'
        '\t\t\tfire_lead_ex (self, start, aimdir, damage, kick, TE_GUNSHOT, hspread, vspread, mod, true, r_off, u_off);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tfor (i = 0; i < count; i++)\n'
        '\t\t// fire_lead (self, start, aimdir, damage, kick, TE_SHOTGUN, hspread, vspread, mod);\n'
        '\tfire_lead (self, start, aimdir, damage, kick, TE_GUNSHOT, hspread, vspread, mod);\n',
        'g_weapon.c fire_shotgun deterministic pattern',
    )

    # 3. Feature 1 (sv_no_weapon_rng) + Feature 28 (bm_team_grenades): grenades
    text = replace_in_func(
        text,
        'static void Grenade_Touch (',
        '\t\tif (!(crandom() < .85))\n',
        '\t\tif (!KPX_NoWeaponRng () && !(crandom() < .85))\n',
        'g_weapon.c Grenade_Touch alpha stick',
    )
    text = replace_in_func(
        text,
        'void fire_grenade (',
        '\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n'
        '\tVectorSet (grenade->avelocity, 150*(-1 + 2*(rand()%2)), 150*crandom(), 800);\n',
        '\tif (KPX_NoWeaponRng ())\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200.0f, up, grenade->velocity);\n'
        '\t\tVectorSet (grenade->avelocity, 150, 0, 800);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\t\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n'
        '\t\tVectorSet (grenade->avelocity, 150*(-1 + 2*(rand()%2)), 150*crandom(), 800);\n'
        '\t}\n',
        'g_weapon.c fire_grenade deterministic velocity',
    )
    text = replace_in_func(
        text,
        'void fire_grenade (',
        '\tgrenade->s.renderfx2 |= RF2_NOSHADOW;\n',
        '\tgrenade->s.renderfx2 |= RF2_NOSHADOW;\n'
        '\tKPX_ApplyTeamGrenadeRF2 (grenade, self);\n',
        'g_weapon.c fire_grenade team rf2',
    )
    text = replace_in_func(
        text,
        'void fire_dynamite (',
        '\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n',
        '\tif (KPX_NoWeaponRng ())\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200.0f, up, grenade->velocity);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\t\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n'
        '\t}\n',
        'g_weapon.c fire_dynamite deterministic velocity',
    )
    text = replace_in_func(
        text,
        'void fire_grenade2 (',
        '\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n',
        '\tif (KPX_NoWeaponRng ())\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200.0f, up, grenade->velocity);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tVectorMA (grenade->velocity, 200 + crandom() * 10.0, up, grenade->velocity);\n'
        '\t\tVectorMA (grenade->velocity, crandom() * 10.0, right, grenade->velocity);\n'
        '\t}\n',
        'g_weapon.c fire_grenade2 deterministic velocity',
    )
    text = replace_in_func(
        text,
        'void fire_grenade2 (',
        '\tgrenade->classname = "hgrenade";\n',
        '\tgrenade->classname = "hgrenade";\n'
        '\tKPX_ApplyTeamGrenadeRF2 (grenade, self);\n',
        'g_weapon.c fire_grenade2 team rf2',
    )

    # 4. Feature 11 (sv_flame_hit) + Feature 1 (flamethrower DM fixed mean): FlameJunc_Think + fire_flamethrower
    text = replace_in_func(
        text,
        'void FlameJunc_Think(',
        '\t\tT_RadiusDamage( self, self->owner, self->dmg * (deathmatch->value ? 3 : 1), NULL, 128, MOD_FLAMETHROWER );\n',
        '\t\t{\n'
        '\t\t\tfloat kpx_flame_dmg = (float)self->dmg * (deathmatch->value ? (KPX_NoWeaponRng () ? 2.25f : 3.0f) : 1.0f);\n'
        '\t\t\tfloat kpx_flame_rad = KPX_FlameHitEnabled () ? 72.0f : 128.0f;\n'
        '\t\t\tT_RadiusDamage( self, self->owner, kpx_flame_dmg, NULL, kpx_flame_rad, MOD_FLAMETHROWER );\n'
        '\t\t}\n',
        'g_weapon.c FlameJunc_Think radius/dmg',
    )
    flame_muzzle_helpers = (
        'static void KPX_ApplyFlameMuzzleTarget (edict_t *self, edict_t *ent, vec3_t forward, vec3_t hitpos, vec3_t normal, float d_along, float gap, float cone_rad, int damage, int kick, int mod)\n'
        '{\n'
        '\tfloat junc_dist = FLAME_START_OFFSET + FLAME_BLUE_LENGTH * 2.5f + FLAME_SPEED * FRAMETIME;\n'
        '\tfloat junc_rad = 72.0f;\n'
        '\tfloat full_dist = junc_dist - junc_rad;\n'
        '\tfloat taper, lat, flame_dmg, points;\n'
        '\tint dmg_int;\n'
        '\tif (d_along >= junc_dist)\n'
        '\t\treturn;\n'
        '\ttaper = (d_along <= full_dist) ? 1.0f : ((junc_dist - d_along) / junc_rad);\n'
        '\tif (taper <= 0.0f)\n'
        '\t\treturn;\n'
        '\tlat = (cone_rad > 0.001f) ? (1.0f - 0.5f * (gap / cone_rad)) : 1.0f;\n'
        '\tif (lat < 0.25f)\n'
        '\t\tlat = 0.25f;\n'
        '\tflame_dmg = (float)damage * (KPX_NoWeaponRng () ? 2.25f : 3.0f);\n'
        '\tpoints = flame_dmg * taper * lat;\n'
        '\tdmg_int = (int)points;\n'
        '\tif (dmg_int < 1 && taper > 0.1f)\n'
        '\t\tdmg_int = 1;\n'
        '\tif (dmg_int <= 0)\n'
        '\t\treturn;\n'
        '\tif (ent->health > 0 && (ent->client || (ent->svflags & SVF_MONSTER)) && !KPX_SameTeamNoFF (self, ent))\n'
        '\t{\n'
        '\t\tif (ent->onfiretime > 0)\n'
        '\t\t{\n'
        '\t\t\tent->onfireent = self;\n'
        '\t\t\tent->onfiretime = ent->client ? 10 : 50;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tent->onfiretime -= (int)(9.0f * taper * lat + 0.5f);\n'
        '\t\t\tif (ent->onfiretime < -20)\n'
        '\t\t\t{\n'
        '\t\t\t\tent->onfireent = self;\n'
        '\t\t\t\tent->onfiretime = ent->client ? 10 : 50;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\tT_Damage (ent, self, self, forward, hitpos, normal, dmg_int, dmg_int, DAMAGE_RADIUS, mod);\n'
        '}\n\n'
        'static void KPX_FlameMuzzleHit (edict_t *self, vec3_t forward, int damage, int kick, int mod)\n'
        '{\n'
        '\tfloat junc_dist = FLAME_START_OFFSET + FLAME_BLUE_LENGTH * 2.5f + FLAME_SPEED * FRAMETIME;\n'
        '\tvec3_t eye, cone_end, mid, dir, ray_pt, hit_pt, trace_pt, center;\n'
        '\ttrace_t tr_solid, tr_center, tr;\n'
        '\tfloat wall_dist, proj, gap, cone_rad, d_along;\n'
        '\tedict_t *ent = NULL;\n'
        '\tedict_t *direct_hit = NULL;\n'
        '\tint i;\n'
        '\tif (!self || !self->client)\n'
        '\t\treturn;\n'
        '\tVectorCopy (self->s.origin, eye);\n'
        '\teye[2] += self->viewheight;\n'
        '\tVectorCopy (forward, dir);\n'
        '\tVectorNormalize (dir);\n'
        '\tVectorMA (eye, junc_dist, dir, cone_end);\n'
        '\ttr_solid = rd_game_sdk_trace (eye, NULL, NULL, cone_end, self, MASK_SOLID);\n'
        '\twall_dist = tr_solid.fraction * junc_dist;\n'
        '\ttr_center = rd_game_sdk_trace (eye, NULL, NULL, cone_end, self, MASK_SHOT);\n'
        '\tif (tr_center.fraction < 1.0f && tr_center.ent && tr_center.ent != self && tr_center.ent->takedamage)\n'
        '\t{\n'
        '\t\tdirect_hit = tr_center.ent;\n'
        '\t\td_along = tr_center.fraction * junc_dist;\n'
        '\t\tcone_rad = 10.0f + 0.14f * d_along;\n'
        '\t\tKPX_ApplyFlameMuzzleTarget (self, direct_hit, dir, tr_center.endpos, tr_center.plane.normal, d_along, 0.0f, cone_rad, damage, kick, mod);\n'
        '\t}\n'
        '\tif (wall_dist < 1.0f)\n'
        '\t\treturn;\n'
        '\tVectorMA (eye, 0.5f * wall_dist, dir, mid);\n'
        '\twhile ((ent = findradius (ent, mid, 0.5f * wall_dist + 48.0f)) != NULL)\n'
        '\t{\n'
        '\t\tif (ent == self || ent == direct_hit)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (!ent->inuse || !ent->takedamage || ent->solid == SOLID_NOT)\n'
        '\t\t\tcontinue;\n'
        '\t\tfor (i = 0; i < 3; i++)\n'
        '\t\t\tcenter[i] = 0.5f * (ent->absmin[i] + ent->absmax[i]);\n'
        '\t\tproj = (center[0] - eye[0]) * dir[0] + (center[1] - eye[1]) * dir[1] + (center[2] - eye[2]) * dir[2];\n'
        '\t\tif (proj < -24.0f || proj > wall_dist + 24.0f)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (proj < 0.0f)\n'
        '\t\t\tproj = 0.0f;\n'
        '\t\telse if (proj > wall_dist)\n'
        '\t\t\tproj = wall_dist;\n'
        '\t\tVectorMA (eye, proj, dir, ray_pt);\n'
        '\t\tfor (i = 0; i < 3; i++)\n'
        '\t\t{\n'
        '\t\t\tfloat lo = ent->absmin[i];\n'
        '\t\t\tfloat hi = ent->absmax[i];\n'
        '\t\t\tfloat v = ray_pt[i];\n'
        '\t\t\tif (v < lo) v = lo;\n'
        '\t\t\telse if (v > hi) v = hi;\n'
        '\t\t\thit_pt[i] = v;\n'
        '\t\t\tif (hi - lo > 4.0f)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (v < lo + 2.0f) v = lo + 2.0f;\n'
        '\t\t\t\telse if (v > hi - 2.0f) v = hi - 2.0f;\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\tv = center[i];\n'
        '\t\t\t}\n'
        '\t\t\ttrace_pt[i] = v;\n'
        '\t\t}\n'
        '\t\td_along = (hit_pt[0] - eye[0]) * dir[0] + (hit_pt[1] - eye[1]) * dir[1] + (hit_pt[2] - eye[2]) * dir[2];\n'
        '\t\tif (d_along < 0.0f || d_along >= junc_dist || d_along > wall_dist)\n'
        '\t\t\tcontinue;\n'
        '\t\tgap = VectorDistance (ray_pt, hit_pt);\n'
        '\t\tcone_rad = 10.0f + 0.14f * d_along;\n'
        '\t\tif (gap > cone_rad)\n'
        '\t\t\tcontinue;\n'
        '\t\ttr = rd_game_sdk_trace (eye, NULL, NULL, trace_pt, self, MASK_SHOT);\n'
        '\t\tif (tr.ent != ent)\n'
        '\t\t\tcontinue;\n'
        '\t\tKPX_ApplyFlameMuzzleTarget (self, ent, dir, tr.endpos, tr.plane.normal, d_along, gap, cone_rad, damage, kick, mod);\n'
        '\t}\n'
        '}\n\n'
        'void fire_flamethrower (edict_t *self, vec3_t start, vec3_t forward, int damage, int kick, int mod)\n'
    )
    text = replace_once(
        text,
        'void fire_flamethrower (edict_t *self, vec3_t start, vec3_t forward, int damage, int kick, int mod)\n',
        flame_muzzle_helpers,
        'g_weapon.c KPX_FlameMuzzleHit',
    )
    text = replace_in_func(
        text,
        'void fire_flamethrower (',
        '\tjunc->think = FlameJunc_Think;\n'
        '\tjunc->nextthink = level.time + 0.1;\n',
        '\tjunc->think = FlameJunc_Think;\n'
        '\tjunc->nextthink = level.time + 0.1;\n\n'
        '\tif (KPX_FlameHitEnabled () && self && self->client)\n'
        '\t\tKPX_FlameMuzzleHit (self, forward, damage, kick, mod);\n',
        'g_weapon.c fire_flamethrower muzzle hit call',
    )

    # 5. Feature 2 (sv_melee_balance backstab on stock ray) + Feature 10 (sv_melee_cone sweep)
    text = replace_in_func(
        text,
        'static qboolean fire_concussion (',
        '\t\t\t\t\tT_Damage (tr.ent, self, self, aimdir, tr.endpos, tr.plane.normal, damage, kick, DAMAGE_BULLET, mod);\n'
        '\n'
        '\t\t\t\t\tif (check_skin_change)\n',
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tint kpx_hit_dmg = damage;\n'
        '\t\t\t\t\t\tif ((mod == MOD_BLACKJACK || mod == MOD_CROWBAR) && KPX_IsMeleeBackstab (self, tr.ent))\n'
        '\t\t\t\t\t\t\tkpx_hit_dmg *= 2;\n'
        '\t\t\t\t\t\tT_Damage (tr.ent, self, self, aimdir, tr.endpos, tr.plane.normal, kpx_hit_dmg, kick, DAMAGE_BULLET, mod);\n'
        '\t\t\t\t\t}\n'
        '\n'
        '\t\t\t\t\tif (check_skin_change)\n',
        'g_weapon.c fire_concussion melee backstab',
    )
    melee_cone_helper = (
        'static qboolean KPX_MeleeConeSweep (edict_t *self, vec3_t start, vec3_t aimdir, float range, int damage, int kick, int mod)\n'
        '{\n'
        '\tvec3_t eye, fwd, chest, to_targ, best_dir;\n'
        '\ttrace_t tr_eye, tr, best_tr;\n'
        '\tedict_t *ent, *best = NULL;\n'
        '\tfloat best_score = -9999.0f;\n'
        '\tint i, hit_dmg;\n'
        '\tif (!self || !self->client)\n'
        '\t\treturn false;\n'
        '\ttr_eye = rd_game_sdk_trace (self->s.origin, NULL, NULL, start, self, MASK_SHOT);\n'
        '\tif (tr_eye.fraction < 1.0f)\n'
        '\t\tVectorCopy (tr_eye.endpos, eye);\n'
        '\telse\n'
        '\t\tVectorCopy (start, eye);\n'
        '\tVectorCopy (aimdir, fwd);\n'
        '\tVectorNormalize (fwd);\n'
        '\tfor (i = 1; i < globals.num_edicts; i++)\n'
        '\t{\n'
        '\t\tfloat dist, dot, hit_dist, score;\n'
        '\t\tent = &g_edicts[i];\n'
        '\t\tif (!ent->inuse || ent == self || !ent->takedamage || ent->health <= 0 || ent->solid == SOLID_NOT)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (!ent->client && !(ent->svflags & SVF_MONSTER))\n'
        '\t\t\tcontinue;\n'
        '\t\tif (KPX_SameTeamNoFF (self, ent))\n'
        '\t\t\tcontinue;\n'
        '\t\tchest[0] = ent->s.origin[0];\n'
        '\t\tchest[1] = ent->s.origin[1];\n'
        '\t\tchest[2] = ent->s.origin[2] + ent->mins[2] + 0.65f * (ent->maxs[2] - ent->mins[2]);\n'
        '\t\tVectorSubtract (chest, eye, to_targ);\n'
        '\t\tdist = VectorNormalize (to_targ);\n'
        '\t\tif (dist > range + 28.0f)\n'
        '\t\t\tcontinue;\n'
        '\t\tdot = (dist > 1.0f) ? DotProduct (fwd, to_targ) : 1.0f;\n'
        '\t\tif (dot < 0.65f)\n'
        '\t\t\tcontinue;\n'
        '\t\ttr = rd_game_sdk_trace (eye, NULL, NULL, chest, self, MASK_SHOT);\n'
        '\t\tif (tr.ent != ent)\n'
        '\t\t\tcontinue;\n'
        '\t\thit_dist = VectorDistance (eye, tr.endpos);\n'
        '\t\tif (hit_dist > range)\n'
        '\t\t\tcontinue;\n'
        '\t\tscore = dot - 0.003f * hit_dist;\n'
        '\t\tif (!best || score > best_score)\n'
        '\t\t{\n'
        '\t\t\tbest = ent;\n'
        '\t\t\tbest_score = score;\n'
        '\t\t\tbest_tr = tr;\n'
        '\t\t\tVectorCopy (to_targ, best_dir);\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (!best)\n'
        '\t\treturn false;\n'
        '\tif (best->client)\n'
        '\t{\n'
        '\t\tif (infront (best, self))\n'
        '\t\t\tbest->client->kick_angles[0] = (float)(-damage);\n'
        '\t\telse\n'
        '\t\t\tbest->client->kick_angles[0] = (float)(damage);\n'
        '\t}\n'
        '\thit_dmg = damage;\n'
        '\tif (KPX_IsMeleeBackstab (self, best))\n'
        '\t\thit_dmg *= 2;\n'
        '\tif (!best->client && (best->svflags & SVF_MONSTER) && !(best->svflags & SVF_PROP))\n'
        '\t\tM_ReactToDamage (best, self, (float)hit_dmg);\n'
        '\tT_Damage (best, self, self, best_dir, best_tr.endpos, best_tr.plane.normal, hit_dmg, kick, DAMAGE_BULLET, mod);\n'
        '\tgi.sound (self, CHAN_AUTO, gi.soundindex ("weapons/melee/pipehitbody.wav"), 1, ATTN_NORM, 0);\n'
        '\treturn true;\n'
        '}\n\n'
        'qboolean fire_blackjack (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int mod)\n'
    )
    text = replace_once(
        text,
        'qboolean fire_blackjack (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int mod)\n',
        melee_cone_helper,
        'g_weapon.c KPX_MeleeConeSweep',
    )
    text = replace_in_func(
        text,
        'qboolean fire_blackjack (',
        '\tif (self->client)\n'
        '\t\trval = fire_concussion (self, start, aimdir, 48, damage, kick, TE_GUNSHOT, 0, 0, mod);\n'
        '\telse\n'
        '\t\trval = fire_concussion (self, start, aimdir, 48, damage, kick, TE_GUNSHOT, 0, 0, mod);\n',
        '\tif (KPX_MeleeConeEnabled () && self && self->client && (mod == MOD_BLACKJACK || mod == MOD_CROWBAR))\n'
        '\t{\n'
        '\t\tif (KPX_MeleeConeSweep (self, start, aimdir, 60.0f, damage, kick, mod))\n'
        '\t\t\treturn true;\n'
        '\t\treturn fire_concussion (self, start, aimdir, 60.0f, damage, kick, TE_GUNSHOT, 0, 0, mod);\n'
        '\t}\n\n'
        '\tif (self->client)\n'
        '\t\trval = fire_concussion (self, start, aimdir, 48, damage, kick, TE_GUNSHOT, 0, 0, mod);\n'
        '\telse\n'
        '\t\trval = fire_concussion (self, start, aimdir, 48, damage, kick, TE_GUNSHOT, 0, 0, mod);\n',
        'g_weapon.c fire_blackjack cone sweep',
    )
    text = replace_in_func(
        text,
        'qboolean fire_crowbar (',
        '\tif (self->client)\n'
        '\t\trval = fire_concussion (self, start, aimdir, dist, damage, kick, TE_GUNSHOT, 0, 0, mod);\n'
        '\telse\n'
        '\t\trval = fire_concussion (self, start, aimdir, dist, damage, kick, TE_GUNSHOT, 0, 0, mod);\n',
        '\tif (KPX_MeleeConeEnabled () && self && self->client && (mod == MOD_BLACKJACK || mod == MOD_CROWBAR))\n'
        '\t{\n'
        '\t\tif (KPX_MeleeConeSweep (self, start, aimdir, dist, damage, kick, mod))\n'
        '\t\t\treturn true;\n'
        '\t}\n\n'
        '\tif (self->client)\n'
        '\t\trval = fire_concussion (self, start, aimdir, dist, damage, kick, TE_GUNSHOT, 0, 0, mod);\n'
        '\telse\n'
        '\t\trval = fire_concussion (self, start, aimdir, dist, damage, kick, TE_GUNSHOT, 0, 0, mod);\n',
        'g_weapon.c fire_crowbar cone sweep',
    )

    return text


def gp_weapons_patch_gen_p_weapon_c(text):
    if 'KPX_GP_WEAPONS_P_WEAPON' in text:
        return text

    # 1. Insert helpers right before KPX_WeaponCancelEnabled
    helpers = (
        '/* KPX_GP_WEAPONS_P_WEAPON */\n'
        'static qboolean KPX_NoWeaponRng (void)\n'
        '{\n'
        '\treturn (deathmatch && deathmatch->value && sv_no_weapon_rng && sv_no_weapon_rng->value) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_MeleeConeEnabled (void)\n'
        '{\n'
        '\treturn (deathmatch && deathmatch->value && sv_melee_cone && sv_melee_cone->value) ? true : false;\n'
        '}\n\n'
        'static int KPX_MeleeCancelFrame (void)\n'
        '{\n'
        '\treturn KPX_MeleeConeEnabled () ? 10 : 9;\n'
        '}\n\n'
        'static qboolean KPX_IsPistolItem (gitem_t *item)\n'
        '{\n'
        '\tif (!item || !item->pickup_name)\n'
        '\t\treturn false;\n'
        '\treturn (!strcmp (item->pickup_name, "Pistol") || !strcmp (item->pickup_name, "SPistol")) ? true : false;\n'
        '}\n\n'
        'static qboolean KPX_WeaponCancelEnabled (void)\n'
    )
    text = replace_once(
        text,
        'static qboolean KPX_WeaponCancelEnabled (void)\n',
        helpers,
        'p_weapon.c helpers',
    )

    # 2. Feature 12 (cl_pistol_no_autoswitch): Pickup_Weapon, ChangeWeapon, Use_Weapon, Use_Weapon2
    text = replace_in_func(
        text,
        'qboolean Pickup_Weapon (',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tif (other->client->pers.weapon != ent->item && auto_reload && (other->client->pers.weapon == FindItem ("Pistol") || other->client->pers.weapon == FindItem ("Pipe") ))\n'
        '\t\t\tother->client->newweapon = ent->item;\n'
        '\t}\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tqboolean kpx_holding_pistol = (other->client->pers.weapon == FindItem ("Pistol") || other->client->pers.weapon == FindItem ("SPistol"));\n'
        '\t\tqboolean kpx_skip_switch = (other->client->kpx_pnas && kpx_holding_pistol &&\n'
        '\t\t\t((other->client->pers.pistol_mods & (WEAPON_MOD_ROF | WEAPON_MOD_RELOAD | WEAPON_MOD_DAMAGE)) || other->client->kpx_manual_pistol));\n'
        '\t\tif (!kpx_skip_switch && other->client->pers.weapon != ent->item && auto_reload && (other->client->pers.weapon == FindItem ("Pistol") || other->client->pers.weapon == FindItem ("Pipe") ))\n'
        '\t\t\tother->client->newweapon = ent->item;\n'
        '\t}\n',
        'p_weapon.c Pickup_Weapon pnas',
    )
    text = replace_in_func(
        text,
        'void ChangeWeapon (',
        '\tKPX_ClearPendingReload (ent->client);\n',
        '\tKPX_ClearPendingReload (ent->client);\n'
        '\tif (!KPX_IsPistolItem (ent->client->pers.weapon))\n'
        '\t\tent->client->kpx_manual_pistol = false;\n',
        'p_weapon.c ChangeWeapon manual pistol clear',
    )
    text = replace_in_func(
        text,
        'void Use_Weapon (',
        '\t// see if we\'re already using it\n'
        '\tif (item == ent->client->pers.weapon)\n'
        '\t\treturn;\n',
        '\t// see if we\'re already using it\n'
        '\tif (item == ent->client->pers.weapon)\n'
        '\t{\n'
        '\t\tif (KPX_IsPistolItem (item))\n'
        '\t\t\tent->client->kpx_manual_pistol = true;\n'
        '\t\treturn;\n'
        '\t}\n',
        'p_weapon.c Use_Weapon already holding pistol',
    )
    text = replace_in_func(
        text,
        'void Use_Weapon (',
        '\t// change to this weapon when down\n'
        '\tent->client->newweapon = item;\n',
        '\t// change to this weapon when down\n'
        '\tent->client->kpx_manual_pistol = KPX_IsPistolItem (item);\n'
        '\tent->client->newweapon = item;\n',
        'p_weapon.c Use_Weapon manual pistol flag',
    )
    text = replace_in_func(
        text,
        'void Use_Weapon2 (',
        '\t// see if we\'re already using it\n'
        '\tif (item == ent->client->pers.weapon)\n'
        '\t\treturn;\n',
        '\t// see if we\'re already using it\n'
        '\tif (item == ent->client->pers.weapon)\n'
        '\t{\n'
        '\t\tif (KPX_IsPistolItem (item))\n'
        '\t\t\tent->client->kpx_manual_pistol = true;\n'
        '\t\treturn;\n'
        '\t}\n',
        'p_weapon.c Use_Weapon2 already holding pistol',
    )
    text = replace_in_func(
        text,
        'void Use_Weapon2 (',
        '\t// change to this weapon when down\n'
        '\tent->client->newweapon = item;\n',
        '\t// change to this weapon when down\n'
        '\tent->client->kpx_manual_pistol = KPX_IsPistolItem (item);\n'
        '\tent->client->newweapon = item;\n',
        'p_weapon.c Use_Weapon2 manual pistol flag',
    )

    # 3. Feature 10 (sv_melee_cone): melee early-cancel frame + Blackjack/Crowbar fire_frames
    text = replace_in_func(
        text,
        'void Weapon_Generic (',
        '        if ((ent->client->ps.gunframe == 9) &&\n'
        '\t\t\t(!((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK)) &&\n'
        '\t\t\t(!strcmp(ent->client->pers.weapon->pickup_name, "Pipe")))\n'
        '\t\t{\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST+1;\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t}\n'
        '\t\t// END JOSEPH\n'
        '\n'
        '\t\t// JOSEPH 19-JAN-99\n'
        '\t\t// Crowbar hack\n'
        '        else if ((ent->client->ps.gunframe == 9) &&\n'
        '\t\t\t(!((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK)) &&\n'
        '\t\t\t(!strcmp(ent->client->pers.weapon->pickup_name, "Crowbar")))\n',
        '        if ((ent->client->ps.gunframe == KPX_MeleeCancelFrame ()) &&\n'
        '\t\t\t(!((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK)) &&\n'
        '\t\t\t(!strcmp(ent->client->pers.weapon->pickup_name, "Pipe")))\n'
        '\t\t{\n'
        '\t\t\tent->client->ps.gunframe = FRAME_IDLE_FIRST+1;\n'
        '\t\t\tent->client->weaponstate = WEAPON_READY;\n'
        '\t\t}\n'
        '\t\t// END JOSEPH\n'
        '\n'
        '\t\t// JOSEPH 19-JAN-99\n'
        '\t\t// Crowbar hack\n'
        '        else if ((ent->client->ps.gunframe == KPX_MeleeCancelFrame ()) &&\n'
        '\t\t\t(!((ent->client->latched_buttons|ent->client->buttons) & BUTTON_ATTACK)) &&\n'
        '\t\t\t(!strcmp(ent->client->pers.weapon->pickup_name, "Crowbar")))\n',
        'p_weapon.c Weapon_Generic melee cancel frame',
    )

    # 4. Feature 2 (sv_melee_balance): Blackjack DM damage 10 -> 25
    text = replace_in_func(
        text,
        'void Weapon_Blackjack_Hit (',
        '\tif (deathmatch->value)\n'
        '\t\tdamage = 10;\n',
        '\tif (deathmatch->value)\n'
        '\t\tdamage = (sv_melee_balance && sv_melee_balance->value) ? 25 : 10;\n',
        'p_weapon.c Weapon_Blackjack_Hit dm damage',
    )
    text = replace_in_func(
        text,
        'void Weapon_Blackjack (',
        '\tstatic int\tfire_frames[]\t= {8, 11, 0};\n',
        '\tstatic int\tfire_frames[]\t= {8, 11, 0};\n'
        '\tstatic int\tkpx_fire_frames[]\t= {9, 12, 0};\n',
        'p_weapon.c Weapon_Blackjack kpx_fire_frames',
    )
    text = replace_in_func(
        text,
        'void Weapon_Blackjack (',
        '\tWeapon_Generic (ent, 5, 13, 31, 36, pause_frames, fire_frames, Weapon_Blackjack_Hit);\n',
        '\tWeapon_Generic (ent, 5, 13, 31, 36, pause_frames, KPX_MeleeConeEnabled () ? kpx_fire_frames : fire_frames, Weapon_Blackjack_Hit);\n',
        'p_weapon.c Weapon_Blackjack Weapon_Generic',
    )
    text = replace_in_func(
        text,
        'void Weapon_Crowbar (',
        '\tstatic int\tfire_frames[]\t= {8, 11, 0};\n',
        '\tstatic int\tfire_frames[]\t= {8, 11, 0};\n'
        '\tstatic int\tkpx_fire_frames[]\t= {9, 12, 0};\n',
        'p_weapon.c Weapon_Crowbar kpx_fire_frames',
    )
    text = replace_in_func(
        text,
        'void Weapon_Crowbar (',
        '\tWeapon_Generic (ent, 5, 13, 31, 36, pause_frames, fire_frames, Weapon_Crowbar_Hit);\n',
        '\tWeapon_Generic (ent, 5, 13, 31, 36, pause_frames, KPX_MeleeConeEnabled () ? kpx_fire_frames : fire_frames, Weapon_Crowbar_Hit);\n',
        'p_weapon.c Weapon_Crowbar Weapon_Generic',
    )

    # 5. Feature 1 (sv_no_weapon_rng): Tommygun, Flamethrower, RocketLauncher
    text = replace_in_func(
        text,
        'void Tommygun_Fire (',
        '\t// Bounce\n'
        '\tfor (i=1 ; i<3 ; i++)\n'
        '\t{\n'
        '\t\tent->client->kick_origin[i] = crandom() * 0.22;\n'
        '\t\tent->client->kick_angles[i] = crandom() * 0.6;\n'
        '\t}\n'
        '\tent->client->kick_origin[0] = crandom() * 0.22;\n'
        '\t// ent->client->kick_angles[0] = ent->client->machinegun_shots * -.5;\n'
        '\n'
        '\t// get start / end positions\n'
        '\tVectorAdd (ent->client->v_angle, ent->client->kick_angles, angles);\n'
        '\tAngleVectors (angles, forward, right, NULL);\n'
        '\t\n'
        '\tVectorSet(offset, 0, 0, ent->viewheight-1);\n'
        '\t\n'
        '\tP_ProjectSource (ent->client, ent->s.origin, offset, forward, right, start);\n'
        '\t\n'
        '\tfire_bullet (ent, start, forward, damage, kick, DEFAULT_BULLET_HSPREAD, DEFAULT_BULLET_VSPREAD, MOD_MACHINEGUN);\n',
        '\tif (KPX_NoWeaponRng ())\n'
        '\t{\n'
        '\t\tVectorClear (ent->client->kick_origin);\n'
        '\t\tent->client->kick_origin[0] = -0.22f;\n'
        '\t\tent->client->kick_angles[1] = 0.0f;\n'
        '\t\tent->client->kick_angles[2] = 0.0f;\n'
        '\t\tVectorCopy (ent->client->v_angle, angles);\n'
        '\t\tAngleVectors (angles, forward, right, NULL);\n'
        '\t\tVectorSet(offset, 0, 0, ent->viewheight-1);\n'
        '\t\tP_ProjectSource (ent->client, ent->s.origin, offset, forward, right, start);\n'
        '\t\tfire_bullet (ent, start, forward, damage, kick, 0, 0, MOD_MACHINEGUN);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\t// Bounce\n'
        '\t\tfor (i=1 ; i<3 ; i++)\n'
        '\t\t{\n'
        '\t\t\tent->client->kick_origin[i] = crandom() * 0.22;\n'
        '\t\t\tent->client->kick_angles[i] = crandom() * 0.6;\n'
        '\t\t}\n'
        '\t\tent->client->kick_origin[0] = crandom() * 0.22;\n'
        '\t\t// ent->client->kick_angles[0] = ent->client->machinegun_shots * -.5;\n'
        '\n'
        '\t\t// get start / end positions\n'
        '\t\tVectorAdd (ent->client->v_angle, ent->client->kick_angles, angles);\n'
        '\t\tAngleVectors (angles, forward, right, NULL);\n'
        '\t\tVectorSet(offset, 0, 0, ent->viewheight-1);\n'
        '\t\tP_ProjectSource (ent->client, ent->s.origin, offset, forward, right, start);\n'
        '\t\tfire_bullet (ent, start, forward, damage, kick, DEFAULT_BULLET_HSPREAD, DEFAULT_BULLET_VSPREAD, MOD_MACHINEGUN);\n'
        '\t}\n',
        'p_weapon.c Tommygun_Fire no rng',
    )
    text = replace_in_func(
        text,
        'void FlameThrower_Fire (',
        '\tif (deathmatch->value && rand()%2)\n'
        '\t\tdamage = 1;\n',
        '\tif (deathmatch->value && !KPX_NoWeaponRng () && rand()%2)\n'
        '\t\tdamage = 1;\n',
        'p_weapon.c FlameThrower_Fire fixed dm dmg',
    )
    text = replace_in_func(
        text,
        'void weapon_rocketlauncher_fire (',
        '\tdamage = 100 + (int)(random() * 20.0);\n',
        '\tdamage = KPX_NoWeaponRng () ? 110 : (100 + (int)(random() * 20.0));\n',
        'p_weapon.c weapon_rocketlauncher_fire fixed dmg',
    )

    return text


GP_WEAPONS_PATCHERS = {
    'g_weapon.c': gp_weapons_patch_g_weapon_c,
    'gen/p_weapon.c': gp_weapons_patch_gen_p_weapon_c,
}

# <<< GP_SECTION_WEAPONS

# >>> GP_SECTION_PLAYER
def gp_player_patch_g_local_h(text):
    if 'kpx_cs_oldsvflags' in text:
        return text
    text = replace_once(
        text,
        '\t/* KPX_GP_FIELDS_PLAYER */\n',
        '\tint\t\t\t\t\tkpx_cs_oldsvflags;\n'
        '\tfloat\t\t\t\tkpx_fall_impact_vz;\n'
        '\t/* KPX_GP_FIELDS_PLAYER */\n',
        'g_local.h KPX_GP_FIELDS_PLAYER',
    )
    text = replace_once(
        text,
        '/* KPX_GP_DECLS_PLAYER */\n',
        'void KPX_CutsceneAttachClient (edict_t *cl_ent, int fov);\n'
        'void KPX_CutsceneDetachClient (edict_t *cl_ent, qboolean restore_pos);\n'
        'void KPX_CutsceneClientThink (edict_t *ent, usercmd_t *ucmd);\n'
        '/* KPX_GP_DECLS_PLAYER */\n',
        'g_local.h KPX_GP_DECLS_PLAYER',
    )
    return text


def gp_player_patch_p_view_c(text):
    if 'KPX_EncodeArmorZone' in text:
        return text

    # Feature 25: sv_fall_impact in P_FallingDamage
    text = replace_in_func(
        text,
        'void P_FallingDamage (edict_t *ent)\n',
        '\tif ((ent->client->oldvelocity[2] < 0) && (ent->velocity[2] > ent->client->oldvelocity[2]) && (!ent->groundentity))\n'
        '\t{\n'
        '\t\tdelta = ent->client->oldvelocity[2];\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tif (!ent->groundentity)\n'
        '\t\t\treturn;\n'
        '\t\tdelta = ent->velocity[2] - ent->client->oldvelocity[2];\n\n'
        '\t\t// Ridah, don\'t do damage so much as Q2 did\n'
        '\t\tif (deathmatch->value)// && ent->client->oldvelocity[2] > -400)\n'
        '\t\t{\n'
        '\t\t\tdelta *= 0.9;\n'
        '\t\t}\n'
        '\t}\n',
        '\tif (sv_fall_impact && sv_fall_impact->value)\n'
        '\t{\n'
        '\t\tfloat kpx_iv = ent->client->kpx_fall_impact_vz;\n'
        '\t\tfloat kpx_scale = deathmatch->value ? 0.9f : 1.0f;\n'
        '\t\tent->client->kpx_fall_impact_vz = 0.0f;\n'
        '\t\tif (kpx_iv <= 0.0f)\n'
        '\t\t\treturn;\n'
        '\t\tdelta = kpx_iv * kpx_scale;\n'
        '\t}\n'
        '\telse if ((ent->client->oldvelocity[2] < 0) && (ent->velocity[2] > ent->client->oldvelocity[2]) && (!ent->groundentity))\n'
        '\t{\n'
        '\t\tdelta = ent->client->oldvelocity[2];\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tif (!ent->groundentity)\n'
        '\t\t\treturn;\n'
        '\t\tdelta = ent->velocity[2] - ent->client->oldvelocity[2];\n\n'
        '\t\t// Ridah, don\'t do damage so much as Q2 did\n'
        '\t\tif (deathmatch->value)// && ent->client->oldvelocity[2] > -400)\n'
        '\t\t{\n'
        '\t\t\tdelta *= 0.9;\n'
        '\t\t}\n'
        '\t}\n',
        'p_view.c P_FallingDamage sv_fall_impact',
    )

    # Features 3, 28 (player part), 30: G_SetClientEffects
    text = replace_once(
        text,
        '/*\n===============\nG_SetClientEffects\n===============\n*/\nvoid G_SetClientEffects (edict_t *ent)\n',
        '#define KPX_RF2_PLAYER_CLEAR_MASK \\\n'
        '\t((KPX_RF2_ARMOR_MASK << KPX_RF2_ARMOR_HEAD_SHIFT) | \\\n'
        '\t (KPX_RF2_ARMOR_MASK << KPX_RF2_ARMOR_BODY_SHIFT) | \\\n'
        '\t (KPX_RF2_ARMOR_MASK << KPX_RF2_ARMOR_LEGS_SHIFT) | \\\n'
        '\t KPX_RF2_TEAM1 | KPX_RF2_TEAM2 | \\\n'
        '\t (KPX_RF2_CASH_TIER_MASK << KPX_RF2_CASH_TIER_SHIFT))\n\n'
        '#ifdef KPX_ENABLE_VISUAL_ARMOR\n'
        'static int KPX_EncodeArmorZone (gclient_t *cl, char *light_name, char *heavy_name)\n'
        '{\n'
        '\tgitem_t *it;\n'
        '\tint val = 0;\n'
        '\tqboolean heavy = false;\n\n'
        '\tit = FindItem (heavy_name);\n'
        '\tif (it && cl->pers.inventory[ITEM_INDEX(it)] > 0)\n'
        '\t{\n'
        '\t\tval = cl->pers.inventory[ITEM_INDEX(it)];\n'
        '\t\theavy = true;\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tit = FindItem (light_name);\n'
        '\t\tif (it && cl->pers.inventory[ITEM_INDEX(it)] > 0)\n'
        '\t\t\tval = cl->pers.inventory[ITEM_INDEX(it)];\n'
        '\t}\n'
        '\tif (val <= 0)\n'
        '\t\treturn 0;\n'
        '\tif (val >= 67)\n'
        '\t\treturn heavy ? 4 : 1;\n'
        '\tif (val >= 34)\n'
        '\t\treturn heavy ? 5 : 2;\n'
        '\treturn heavy ? 6 : 3;\n'
        '}\n'
        '#endif\n\n'
        '/*\n===============\nG_SetClientEffects\n===============\n*/\nvoid G_SetClientEffects (edict_t *ent)\n',
        'p_view.c KPX_EncodeArmorZone helper',
    )

    text = replace_in_func(
        text,
        'void G_SetClientEffects (edict_t *ent)\n',
        '\tent->s.effects = 0;\n\tent->s.renderfx = 0;\n',
        '\tent->s.effects = 0;\n\tent->s.renderfx = 0;\n\tent->s.renderfx2 &= ~KPX_RF2_PLAYER_CLEAR_MASK;\n',
        'p_view.c G_SetClientEffects clear bits',
    )

    text = replace_in_func(
        text,
        'void G_SetClientEffects (edict_t *ent)\n',
        '\t/* KPX_RF2_RELOADING (bit 16): authoritative 3rd-person reload indicator, ignored by retail clients */\n'
        '\tif (ent->client->weaponstate == WEAPON_RELOADING ||\n'
        '\t\tent->client->weaponstate == WEAPON_RELOADING_SPISTOL ||\n'
        '\t\tent->client->weaponstate == WEAPON_RELOAD_CYCLE)\n'
        '\t\tent->s.renderfx2 |= (1 << 16);\n'
        '\telse\n'
        '\t\tent->s.renderfx2 &= ~(1 << 16);\n',
        '\t/* KPX_RF2_RELOADING (bit 16): authoritative 3rd-person reload indicator, ignored by retail clients */\n'
        '\tif (ent->client->weaponstate == WEAPON_RELOADING ||\n'
        '\t\tent->client->weaponstate == WEAPON_RELOADING_SPISTOL ||\n'
        '\t\tent->client->weaponstate == WEAPON_RELOAD_CYCLE)\n'
        '\t\tent->s.renderfx2 |= (1 << 16);\n'
        '\telse\n'
        '\t\tent->s.renderfx2 &= ~(1 << 16);\n\n'
        '\tif (!ent->deadflag && !(ent->svflags & SVF_NOCLIENT) &&\n'
        '\t\tent->s.modelindex == 255 && !ent->client->kpx_dm_spectator)\n'
        '\t{\n'
        '#ifdef KPX_ENABLE_VISUAL_ARMOR\n'
        '\t\t/* #3 sv_visual_armor: bits 17..25 */\n'
        '\t\tif (sv_visual_armor && sv_visual_armor->value)\n'
        '\t\t{\n'
        '\t\t\tint ah = KPX_EncodeArmorZone (ent->client, "Helmet Armor", "Helmet Armor Heavy");\n'
        '\t\t\tint ab = KPX_EncodeArmorZone (ent->client, "Jacket Armor", "Jacket Armor Heavy");\n'
        '\t\t\tint al = KPX_EncodeArmorZone (ent->client, "Legs Armor", "Legs Armor Heavy");\n'
        '\t\t\tent->s.renderfx2 |= ((ah & KPX_RF2_ARMOR_MASK) << KPX_RF2_ARMOR_HEAD_SHIFT);\n'
        '\t\t\tent->s.renderfx2 |= ((ab & KPX_RF2_ARMOR_MASK) << KPX_RF2_ARMOR_BODY_SHIFT);\n'
        '\t\t\tent->s.renderfx2 |= ((al & KPX_RF2_ARMOR_MASK) << KPX_RF2_ARMOR_LEGS_SHIFT);\n'
        '\t\t}\n'
        '#endif\n'
        '\t\t/* #28 bm_team_grenades (player part) & #34 softcoll client-pred team bits: bits 26..27 */\n'
        '\t\tif (deathmatch->value && teamplay->value &&\n'
        '\t\t\t((bm_team_grenades && bm_team_grenades->value) ||\n'
        '\t\t\t ((bm_team_softcoll && bm_team_softcoll->value) || (sv_team_outline && sv_team_outline->value))))\n'
        '\t\t{\n'
        '\t\t\tif (ent->client->pers.team == 1)\n'
        '\t\t\t\tent->s.renderfx2 |= KPX_RF2_TEAM1;\n'
        '\t\t\telse if (ent->client->pers.team == 2)\n'
        '\t\t\t\tent->s.renderfx2 |= KPX_RF2_TEAM2;\n'
        '\t\t}\n'
        '\t\t/* #30 bm_cash_particles: bits 28..30 */\n'
        '\t\tif (deathmatch->value && teamplay->value && bm_cash_particles && bm_cash_particles->value)\n'
        '\t\t{\n'
        '\t\t\tint total_cash = ent->client->pers.currentcash + ent->client->pers.bagcash;\n'
        '\t\t\tint tier = 0;\n'
        '\t\t\tif (total_cash >= 500)\n'
        '\t\t\t\ttier = 5;\n'
        '\t\t\telse if (total_cash >= 300)\n'
        '\t\t\t\ttier = 4;\n'
        '\t\t\telse if (total_cash >= 200)\n'
        '\t\t\t\ttier = 3;\n'
        '\t\t\telse if (total_cash >= 150)\n'
        '\t\t\t\ttier = 2;\n'
        '\t\t\telse if (total_cash >= 100)\n'
        '\t\t\t\ttier = 1;\n'
        '\t\t\tif (tier > 0)\n'
        '\t\t\t\tent->s.renderfx2 |= ((tier & KPX_RF2_CASH_TIER_MASK) << KPX_RF2_CASH_TIER_SHIFT);\n'
        '\t\t}\n'
        '\t}\n',
        'p_view.c G_SetClientEffects encode armor/team/cash',
    )

    # Feature 24: cl_taunt_anim_fix in G_SetClientFrame
    text = replace_in_func(
        text,
        'void G_SetClientFrame (edict_t *ent)\n',
        '\t// attacking while standing?\n'
        '\tif (!client->anim_run && !client->anim_slide && (client->anim_priority == ANIM_BASIC) && (client->buttons & BUTTON_ATTACK))\n'
        '\t\tgoto newanim;\n',
        '\t/* #24 cl_taunt_anim_fix: firing/reloading immediately overrides ANIM_WAVE taunts */\n'
        '\tif (cl_taunt_anim_fix && cl_taunt_anim_fix->value)\n'
        '\t{\n'
        '\t\tqboolean kpx_weap_busy =\n'
        '\t\t\t(client->weaponstate == WEAPON_FIRING) ||\n'
        '\t\t\t(client->weaponstate == WEAPON_RELOADING) ||\n'
        '\t\t\t(client->weaponstate == WEAPON_RELOADING_SPISTOL) ||\n'
        '\t\t\t(client->weaponstate == WEAPON_RELOAD_CYCLE) ||\n'
        '\t\t\t(((client->buttons | client->latched_buttons) & BUTTON_ATTACK) != 0) ||\n'
        '\t\t\tclient->reload_weapon;\n'
        '\t\tif (client->anim_priority == ANIM_WAVE && kpx_weap_busy)\n'
        '\t\t{\n'
        '\t\t\tclient->anim_priority = ANIM_BASIC;\n'
        '\t\t\tgoto newanim;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\t// attacking while standing?\n'
        '\tif (!client->anim_run && !client->anim_slide && (client->anim_priority == ANIM_BASIC) &&\n'
        '\t\t((client->buttons & BUTTON_ATTACK) ||\n'
        '\t\t (cl_taunt_anim_fix && cl_taunt_anim_fix->value && client->weaponstate == WEAPON_FIRING)))\n'
        '\t\tgoto newanim;\n',
        'p_view.c G_SetClientFrame cl_taunt_anim_fix override',
    )

    text = replace_in_func(
        text,
        'void G_SetClientFrame (edict_t *ent)\n',
        '\telse if (client->buttons & BUTTON_ATTACK)\n'
        '\t{\t// standing attack\n',
        '\telse if ((client->buttons & BUTTON_ATTACK) ||\n'
        '\t\t(cl_taunt_anim_fix && cl_taunt_anim_fix->value && client->weaponstate == WEAPON_FIRING))\n'
        '\t{\t// standing attack\n',
        'p_view.c G_SetClientFrame standing firing anim',
    )

    return text


def gp_player_patch_p_hud_c(text):
    if 'KPX_CutsceneAttachClient' in text:
        return text

    # Cleanly end any active DM cutscene if intermission begins
    text = replace_in_func(
        text,
        'void BeginIntermission (edict_t *targ)\n',
        '\tif (level.intermissiontime)\n'
        '\t\treturn;\t\t// already activated\n',
        '\tif (level.intermissiontime)\n'
        '\t\treturn;\t\t// already activated\n\n'
        '\tif (deathmatch->value && level.cut_scene_time)\n'
        '\t\tEndCutScene (kpx_active_cutscene_cam);\n',
        'p_hud.c BeginIntermission end DM cutscene',
    )

    # Add DM cutscene helpers right before BeginCutScene
    helpers = (
        'static float kpx_cs_start_time = 0.0f;\n\n'
        'static void KPX_RestoreWeaponViewModel (edict_t *player)\n'
        '{\n'
        '\tint i;\n'
        '\tif (!player || !player->client || !player->client->pers.weapon)\n'
        '\t\treturn;\n'
        '\tif (!strcmp (player->client->pers.weapon->pickup_name, "SPistol"))\n'
        '\t{\n'
        '\t\tif ((player->client->pers.pistol_mods) && (player->client->pers.pistol_mods & WEAPON_MOD_DAMAGE))\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex("models/weapons/silencer_mdx/magnum.mdx");\n'
        '\t\telse\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex(player->client->pers.weapon->view_model);\n'
        '\t}\n'
        '\telse if (!strcmp (player->client->pers.weapon->pickup_name, "Pistol"))\n'
        '\t{\n'
        '\t\tif ((player->client->pers.pistol_mods) && (player->client->pers.pistol_mods & WEAPON_MOD_DAMAGE))\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex("models/weapons/v_colt/magnum.mdx");\n'
        '\t\telse\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex(player->client->pers.weapon->view_model);\n'
        '\t}\n'
        '\telse if (!strcmp (player->client->pers.weapon->pickup_name, "Heavy machinegun"))\n'
        '\t{\n'
        '\t\tif (player->client->pers.pistol_mods & WEAPON_MOD_COOLING_JACKET)\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex("models/weapons/v_hmgcool/hmgcool.mdx");\n'
        '\t\telse\n'
        '\t\t\tplayer->client->ps.gunindex = gi.modelindex(player->client->pers.weapon->view_model);\n'
        '\t}\n'
        '\telse\n'
        '\t\tplayer->client->ps.gunindex = gi.modelindex(player->client->pers.weapon->view_model);\n\n'
        '\tmemset(&(player->client->ps.model_parts[0]), 0, sizeof(model_part_t) * MAX_MODEL_PARTS);\n'
        '\tplayer->client->ps.num_parts = 0;\n\n'
        '\tplayer->client->ps.num_parts++;\n'
        '\tplayer->client->ps.model_parts[PART_HEAD].modelindex = player->client->ps.gunindex;\n'
        '\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\tplayer->client->ps.model_parts[PART_HEAD].skinnum[i] = 0;\n\n'
        '\tif (!strcmp(player->client->pers.weapon->pickup_name, "Shotgun"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/shotgun/hand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/shotgun/shell.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Pipe"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/blakjak/hand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Crowbar"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/crowbar/hand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "FlameThrower"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/v_flamegun/hand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Bazooka"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/v_rocket_launcher/hand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/v_rocket_launcher/shell_a.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_GUN2].modelindex = gi.modelindex("models/weapons/v_rocket_launcher/clip.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_GUN2].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "SPistol"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/silencer_mdx/handl.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/silencer_mdx/handr.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_GUN].modelindex = gi.modelindex("models/weapons/silencer_mdx/clip.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_GUN].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Pistol"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/v_colt/handl.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/v_colt/handr.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_GUN].modelindex = gi.modelindex("models/weapons/v_colt/clip.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_GUN].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Heavy machinegun"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/v_hmg/lhand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/v_hmg/clip.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t}\n'
        '\telse if (!strcmp(player->client->pers.weapon->pickup_name, "Grenade Launcher"))\n'
        '\t{\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_LEGS].modelindex = gi.modelindex("models/weapons/v_grenade_launcher/lhand.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_LEGS].skinnum[i] = 0;\n'
        '\t\tplayer->client->ps.num_parts++;\n'
        '\t\tplayer->client->ps.model_parts[PART_BODY].modelindex = gi.modelindex("models/weapons/v_grenade_launcher/clip.mdx");\n'
        '\t\tfor (i = 0; i < MAX_MODELPART_OBJECTS; i++)\n'
        '\t\t\tplayer->client->ps.model_parts[PART_BODY].skinnum[i] = 0;\n'
        '\t}\n'
        '}\n\n'
        'void KPX_CutsceneAttachClient (edict_t *cl_ent, int fov)\n'
        '{\n'
        '\tgclient_t *cl;\n'
        '\tif (!cl_ent || !cl_ent->inuse || !cl_ent->client)\n'
        '\t\treturn;\n'
        '\tcl = cl_ent->client;\n'
        '\tif (!cl->kpx_in_cutscene)\n'
        '\t{\n'
        '\t\tcl->kpx_in_cutscene = true;\n'
        '\t\tVectorCopy (cl_ent->s.origin, cl->kpx_cs_oldpos);\n'
        '\t\tVectorCopy (cl->v_angle, cl->kpx_cs_oldang);\n'
        '\t\tcl->kpx_cs_oldang[ROLL] = 0;\n'
        '\t\tcl->kpx_cs_oldfov = (cl->ps.fov >= 1.0f) ? cl->ps.fov : 90.0f;\n'
        '\t\tcl->kpx_cs_oldsolid = (int)cl_ent->solid;\n'
        '\t\tcl->kpx_cs_oldmovetype = cl_ent->movetype;\n'
        '\t\tcl->kpx_cs_oldtakedamage = cl_ent->takedamage;\n'
        '\t\tcl->kpx_cs_oldsvflags = cl_ent->svflags;\n'
        '\t}\n'
        '\tcl_ent->solid = SOLID_NOT;\n'
        '\tcl_ent->movetype = MOVETYPE_NOCLIP;\n'
        '\tcl_ent->takedamage = DAMAGE_NO;\n'
        '\tcl_ent->svflags |= SVF_NOCLIENT;\n'
        '\tVectorClear (cl_ent->velocity);\n'
        '\tKPX_SetClientPmoveVelocity (cl, vec3_origin);\n'
        '\tcl->kpx_fall_was_airborne = false;\n'
        '\tcl->kpx_fall_min_vz = 0.0f;\n'
        '\tcl->kpx_fall_impact_vz = 0.0f;\n'
        '\tMoveClientToCutSceneCamera (cl_ent, (fov > 0) ? fov : 90);\n'
        '\tgi.linkentity (cl_ent);\n'
        '}\n\n'
        'void KPX_CutsceneDetachClient (edict_t *cl_ent, qboolean restore_pos)\n'
        '{\n'
        '\tgclient_t *cl;\n'
        '\tint i;\n'
        '\tif (!cl_ent || !cl_ent->client)\n'
        '\t\treturn;\n'
        '\tcl = cl_ent->client;\n'
        '\tif (!cl->kpx_in_cutscene)\n'
        '\t\treturn;\n'
        '\tcl->kpx_in_cutscene = false;\n'
        '\tif (!restore_pos)\n'
        '\t\treturn;\n'
        '\tcl->ps.fov = (cl->kpx_cs_oldfov >= 1.0f) ? cl->kpx_cs_oldfov : 90.0f;\n'
        '\tVectorCopy (cl->kpx_cs_oldpos, cl_ent->s.origin);\n'
        '\tVectorCopy (cl->kpx_cs_oldpos, cl_ent->s.old_origin);\n'
        '\tVectorCopy (cl->kpx_cs_oldang, cl->v_angle);\n'
        '\tVectorCopy (cl->kpx_cs_oldang, cl->ps.viewangles);\n'
        '\tcl_ent->s.angles[PITCH] = 0;\n'
        '\tcl_ent->s.angles[YAW] = cl->kpx_cs_oldang[YAW];\n'
        '\tcl_ent->s.angles[ROLL] = 0;\n'
        '\tfor (i = 0; i < 3; i++)\n'
        '\t\tcl->ps.pmove.delta_angles[i] = ANGLE2SHORT(cl->kpx_cs_oldang[i] - cl->resp.cmd_angles[i]);\n'
        '\tVectorClear (cl_ent->velocity);\n'
        '\tKPX_SetClientPmoveOrigin (cl, cl_ent->s.origin);\n'
        '\tKPX_SetClientPmoveVelocity (cl, vec3_origin);\n'
        '\tcl_ent->solid = (solid_t)cl->kpx_cs_oldsolid;\n'
        '\tcl_ent->movetype = cl->kpx_cs_oldmovetype;\n'
        '\tcl_ent->takedamage = cl->kpx_cs_oldtakedamage;\n'
        '\tcl_ent->svflags = cl->kpx_cs_oldsvflags;\n'
        '\tcl->kpx_fall_was_airborne = false;\n'
        '\tcl->kpx_fall_min_vz = 0.0f;\n'
        '\tcl->kpx_fall_impact_vz = 0.0f;\n'
        '\tif (cl_ent->movetype == MOVETYPE_NOCLIP)\n'
        '\t\tcl->ps.pmove.pm_type = PM_SPECTATOR;\n'
        '\telse if (cl_ent->deadflag)\n'
        '\t\tcl->ps.pmove.pm_type = PM_DEAD;\n'
        '\telse\n'
        '\t\tcl->ps.pmove.pm_type = PM_NORMAL;\n'
        '\tgi.linkentity (cl_ent);\n'
        '\tif (!cl_ent->deadflag && !cl->kpx_dm_spectator && cl->pers.weapon)\n'
        '\t\tKPX_RestoreWeaponViewModel (cl_ent);\n'
        '}\n\n'
        'void KPX_CutsceneClientThink (edict_t *ent, usercmd_t *ucmd)\n'
        '{\n'
        '\tgclient_t *client;\n'
        '\tif (!ent || !ent->client)\n'
        '\t\treturn;\n'
        '\tclient = ent->client;\n'
        '\tif (!kpx_active_cutscene_ctrl || !kpx_active_cutscene_ctrl->inuse ||\n'
        '\t\t!kpx_active_cutscene_ctrl->think ||\n'
        '\t\t!kpx_active_cutscene_cam || !kpx_active_cutscene_cam->inuse ||\n'
        '\t\tlevel.time > level.cut_scene_time + 1.0f)\n'
        '\t{\n'
        '\t\tEndCutScene (kpx_active_cutscene_cam);\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tif (!client->kpx_in_cutscene)\n'
        '\t{\n'
        '\t\tint cs_fov = (kpx_active_cutscene_cam->deadticks > 0) ? kpx_active_cutscene_cam->deadticks : 90;\n'
        '\t\tKPX_CutsceneAttachClient (ent, cs_fov);\n'
        '\t}\n'
        '\tclient->ps.pmove.pm_type = PM_FREEZE;\n'
        '\tif (kpx_cs_start_time > level.time)\n'
        '\t\tkpx_cs_start_time = level.time;\n'
        '\tif ((level.time > kpx_cs_start_time + 5.0f) && (ucmd->buttons & BUTTON_ANY))\n'
        '\t\tEndCutScene (kpx_active_cutscene_cam);\n'
        '}\n\n'
    )

    text = replace_once(
        text,
        '// JOSEPH 23-FEB-99\nvoid BeginCutScene (edict_t *ent)\n',
        helpers + '// JOSEPH 23-FEB-99\nvoid BeginCutScene (edict_t *ent)\n',
        'p_hud.c cutscene helpers',
    )

    # BeginCutScene DM branch
    text = replace_in_func(
        text,
        '// JOSEPH 23-FEB-99\nvoid BeginCutScene (edict_t *ent)\n',
        '\tedict_t *player;\n\n'
        '\tplayer = g_edicts + 1;\n',
        '\tedict_t *player;\n\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint i;\n'
        '\t\tif (!ent)\n'
        '\t\t\treturn;\n'
        '\t\tlevel.cut_scene_camera_switch = 1;\n'
        '\t\tlevel.cut_scene_time = level.time + 0.1f;\n'
        '\t\tkpx_cs_start_time = level.time;\n'
        '\t\tkpx_active_cutscene_cam = ent;\n'
        '\t\tVectorCopy (ent->s.angles, ent->save_avel);\n'
        '\t\tVectorCopy (ent->s.origin, ent->savecameraorigin);\n'
        '\t\tif (ent->cameraangle[0]) ent->s.angles[0] += ent->cameraangle[0];\n'
        '\t\tif (ent->cameraangle[1]) ent->s.angles[1] += ent->cameraangle[1];\n'
        '\t\tif (ent->cameraangle[2]) ent->s.angles[2] += ent->cameraangle[2];\n'
        '\t\tFollowEnt (ent);\n'
        '\t\tVectorCopy (ent->s.angles, level.cut_scene_angle);\n'
        '\t\tVectorCopy (ent->s.origin, level.cut_scene_origin);\n'
        '\t\tfor (i = 0; i < game.maxclients; i++)\n'
        '\t\t{\n'
        '\t\t\tplayer = g_edicts + 1 + i;\n'
        '\t\t\tif (!player->inuse || !player->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tKPX_CutsceneAttachClient (player, ent->deadticks);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tplayer = g_edicts + 1;\n',
        'p_hud.c BeginCutScene DM',
    )

    # NewCutSceneCamera DM branch
    text = replace_in_func(
        text,
        'void NewCutSceneCamera (edict_t *ent)\n',
        '\tedict_t *player;\n\n'
        '\tplayer = g_edicts + 1;\n',
        '\tedict_t *player;\n\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint i;\n'
        '\t\tif (!ent)\n'
        '\t\t\treturn;\n'
        '\t\tlevel.cut_scene_camera_switch = 1;\n'
        '\t\tkpx_active_cutscene_cam = ent;\n'
        '\t\tVectorCopy (ent->s.angles, ent->save_avel);\n'
        '\t\tVectorCopy (ent->s.origin, ent->savecameraorigin);\n'
        '\t\tlevel.cut_scene_time = level.time + 0.1f;\n'
        '\t\tent->alphalevel = level.time + ent->reactdelay;\n'
        '\t\tif (ent->cameraangle[0]) ent->s.angles[0] += ent->cameraangle[0];\n'
        '\t\tif (ent->cameraangle[1]) ent->s.angles[1] += ent->cameraangle[1];\n'
        '\t\tif (ent->cameraangle[2]) ent->s.angles[2] += ent->cameraangle[2];\n'
        '\t\tFollowEnt (ent);\n'
        '\t\tVectorCopy (ent->s.angles, level.cut_scene_angle);\n'
        '\t\tVectorCopy (ent->s.origin, level.cut_scene_origin);\n'
        '\t\tfor (i = 0; i < game.maxclients; i++)\n'
        '\t\t{\n'
        '\t\t\tplayer = g_edicts + 1 + i;\n'
        '\t\t\tif (!player->inuse || !player->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tKPX_CutsceneAttachClient (player, ent->deadticks);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tplayer = g_edicts + 1;\n',
        'p_hud.c NewCutSceneCamera DM',
    )

    # AdjustCutSceneCamera DM branch
    text = replace_in_func(
        text,
        'void AdjustCutSceneCamera(edict_t *ent)\n',
        '    MoveClientToCutSceneCamera (player, ent->deadticks);\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint i;\n'
        '\t\tfor (i = 0; i < game.maxclients; i++)\n'
        '\t\t{\n'
        '\t\t\tplayer = g_edicts + 1 + i;\n'
        '\t\t\tif (!player->inuse || !player->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tKPX_CutsceneAttachClient (player, ent->deadticks);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n'
        '    MoveClientToCutSceneCamera (player, ent->deadticks);\n',
        'p_hud.c AdjustCutSceneCamera DM',
    )

    # EndCutScene DM branch
    text = replace_in_func(
        text,
        'void EndCutScene (edict_t *ent)\n',
        '\tedict_t *player;\n\n'
        '\tplayer = g_edicts + 1;\n',
        '\tedict_t *player;\n\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tint i;\n'
        '\t\tqboolean any_active = (level.cut_scene_time != 0.0f) ||\n'
        '\t\t\t(kpx_active_cutscene_ctrl != NULL) || (kpx_active_cutscene_cam != NULL);\n'
        '\t\tfor (i = 0; i < game.maxclients && !any_active; i++)\n'
        '\t\t{\n'
        '\t\t\tplayer = g_edicts + 1 + i;\n'
        '\t\t\tif (player->inuse && player->client && player->client->kpx_in_cutscene)\n'
        '\t\t\t\tany_active = true;\n'
        '\t\t}\n'
        '\t\tif (!any_active)\n'
        '\t\t\treturn;\n'
        '\t\tif (kpx_active_cutscene_cam && kpx_active_cutscene_cam->inuse)\n'
        '\t\t{\n'
        '\t\t\tVectorCopy (kpx_active_cutscene_cam->save_avel, kpx_active_cutscene_cam->s.angles);\n'
        '\t\t\tVectorCopy (kpx_active_cutscene_cam->savecameraorigin, kpx_active_cutscene_cam->s.origin);\n'
        '\t\t}\n'
        '\t\tif (kpx_active_cutscene_ctrl && kpx_active_cutscene_ctrl->inuse)\n'
        '\t\t{\n'
        '\t\t\tkpx_active_cutscene_ctrl->think = NULL;\n'
        '\t\t\tkpx_active_cutscene_ctrl->nextthink = 0;\n'
        '\t\t}\n'
        '\t\tkpx_active_cutscene_ctrl = NULL;\n'
        '\t\tkpx_active_cutscene_cam = NULL;\n'
        '\t\tkpx_cs_start_time = 0.0f;\n'
        '\t\tlevel.fadeendtime = 0;\n'
        '\t\tlevel.totalfade = 0;\n'
        '\t\tlevel.inversefade = 0;\n'
        '\t\tlevel.cut_scene_camera_switch = 1;\n'
        '\t\tlevel.cut_scene_end_count = 5;\n'
        '\t\tlevel.cut_scene_time = 0;\n'
        '\t\tfor (i = 0; i < game.maxclients; i++)\n'
        '\t\t{\n'
        '\t\t\tplayer = g_edicts + 1 + i;\n'
        '\t\t\tif (!player->inuse || !player->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tKPX_CutsceneDetachClient (player, true);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tplayer = g_edicts + 1;\n',
        'p_hud.c EndCutScene DM',
    )

    return text


def gp_player_patch_g_misc_c(text):
    if 'KPX_DM_CUTSCENE_MISC' in text:
        return text

    # CutSceneThink: DM safety guards, kpx_active_cutscene_cam tracking, talkent NULL check
    text = replace_in_func(
        text,
        '// END JOSEPH\nvoid CutSceneThink (edict_t *ent)\n',
        '    if (!ent->wait--)\n',
        '\t/* KPX_DM_CUTSCENE_MISC */\n'
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tif (!level.cut_scene_time || !ent->target_ent || !ent->target_ent->inuse)\n'
        '\t\t{\n'
        '\t\t\tent->think = 0;\n'
        '\t\t\tif (level.cut_scene_time)\n'
        '\t\t\t\tEndCutScene (ent->target_ent);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t}\n\n'
        '    if (!ent->wait--)\n',
        'g_misc.c CutSceneThink DM guard',
    )

    text = replace_in_func(
        text,
        '// END JOSEPH\nvoid CutSceneThink (edict_t *ent)\n',
        '\t\t\t// No more cameras\n'
        '\t\t\tif (!ent->target_ent->target)\n'
        '\t\t\t\tEndCutScene (ent->target_ent);\n',
        '\t\t\t// No more cameras\n'
        '\t\t\tif (!ent->target_ent->target)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (deathmatch->value)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tif (ent->scriptname && g_edicts[1].inuse && g_edicts[1].client)\n'
        '\t\t\t\t\t\tEP_EventScript (&g_edicts[1], ent->scriptname);\n'
        '\t\t\t\t\tent->think = 0;\n'
        '\t\t\t\t\tEndCutScene (ent->target_ent);\n'
        '\t\t\t\t\treturn;\n'
        '\t\t\t\t}\n'
        '\t\t\t\tEndCutScene (ent->target_ent);\n'
        '\t\t\t}\n',
        'g_misc.c CutSceneThink no more cameras DM',
    )

    text = replace_in_func(
        text,
        '// END JOSEPH\nvoid CutSceneThink (edict_t *ent)\n',
        '\t\t\t\tNewCutSceneCamera (ent->target_ent);\n',
        '\t\t\t\tif (deathmatch->value)\n'
        '\t\t\t\t\tkpx_active_cutscene_cam = ent->target_ent;\n'
        '\t\t\t\tNewCutSceneCamera (ent->target_ent);\n',
        'g_misc.c CutSceneThink next cam track',
    )

    text = replace_in_func(
        text,
        '// END JOSEPH\nvoid CutSceneThink (edict_t *ent)\n',
        '\t\t\t\t\t\ttalkent = EP_GetCharacterByName( ent->target_ent->sight_target );\n'
        '\t\t\t\t\t\tgi.sound( talkent, CHAN_VOICE, gi.soundindex( ent->target_ent->name ), 1.0, 1, 0);\n',
        '\t\t\t\t\t\ttalkent = EP_GetCharacterByName( ent->target_ent->sight_target );\n'
        '\t\t\t\t\t\tif (talkent)\n'
        '\t\t\t\t\t\t\tgi.sound( talkent, CHAN_VOICE, gi.soundindex( ent->target_ent->name ), 1.0, 1, 0);\n',
        'g_misc.c CutSceneThink talkent guard',
    )

    # CutSceneThinkStart: track active ctrl/cam + talkent guard
    text = replace_in_func(
        text,
        'void CutSceneThinkStart (edict_t *ent)\n{\n\tedict_t\t*e;\n',
        '\t\t\ttalkent = EP_GetCharacterByName( ent->target_ent->sight_target );\n'
        '\t\t\tgi.sound( talkent, CHAN_VOICE, gi.soundindex( ent->target_ent->name ), 1.0, 1, 0);\n',
        '\t\t\ttalkent = EP_GetCharacterByName( ent->target_ent->sight_target );\n'
        '\t\t\tif (talkent)\n'
        '\t\t\t\tgi.sound( talkent, CHAN_VOICE, gi.soundindex( ent->target_ent->name ), 1.0, 1, 0);\n',
        'g_misc.c CutSceneThinkStart talkent guard',
    )

    text = replace_in_func(
        text,
        'void CutSceneThinkStart (edict_t *ent)\n{\n\tedict_t\t*e;\n',
        '\tBeginCutScene (ent->target_ent);\n'
        '\t\n'
        '\tent->think = CutSceneThink;\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tkpx_active_cutscene_ctrl = ent;\n'
        '\t\tkpx_active_cutscene_cam = ent->target_ent;\n'
        '\t}\n'
        '\tBeginCutScene (ent->target_ent);\n'
        '\t\n'
        '\tent->think = CutSceneThink;\n',
        'g_misc.c CutSceneThinkStart track ctrl/cam',
    )

    # Don't black-screen DM servers for 60s at map spawn on cutscene trigger entities
    text = replace_in_func(
        text,
        'void SP_misc_cutscene_trigger (edict_t *self)\n',
        '\tif (self->duration)\n',
        '\tif (!deathmatch->value && self->duration)\n',
        'g_misc.c SP_misc_cutscene_trigger DM fade guard',
    )
    text = replace_in_func(
        text,
        'void SP_misc_use_cutscene (edict_t *self)\n',
        '\tif (self->duration)\n',
        '\tif (!deathmatch->value && self->duration)\n',
        'g_misc.c SP_misc_use_cutscene DM fade guard',
    )

    return text


def gp_player_patch_p_client_c(text):
    if 'KPX_SelectDeathmatchSpawnPoint' in text:
        return text

    # Feature 4 (sv_respawn_time), Feature 23 (record death origin), Feature 22 (defensive detach) in player_die
    text = replace_in_func(
        text,
        'void player_die (edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point, int mdx_part, int mdx_subobject)\n',
        '\tif (!self->deadflag && (self->health + damage > 0))\n'
        '\t{\n'
        '\t\tself->client->respawn_time = level.time + 1.0;\n',
        '\tif (!self->deadflag && (self->health + damage > 0))\n'
        '\t{\n'
        '\t\tif (deathmatch->value)\n'
        '\t\t{\n'
        '\t\t\tfloat rdelay = sv_respawn_time ? sv_respawn_time->value : 1.0f;\n'
        '\t\t\tif (rdelay < 0.0f)\n'
        '\t\t\t\trdelay = 0.0f;\n'
        '\t\t\tif (rdelay > 60.0f)\n'
        '\t\t\t\trdelay = 60.0f;\n'
        '\t\t\tif (kpx_map_respawn_time > rdelay)\n'
        '\t\t\t\trdelay = kpx_map_respawn_time;\n'
        '\t\t\tself->client->respawn_time = level.time + rdelay;\n'
        '\t\t\tVectorCopy (self->s.origin, self->client->kpx_last_death_origin);\n'
        '\t\t\tself->client->kpx_has_death_origin = true;\n'
        '\t\t\tif (self->client->kpx_in_cutscene)\n'
        '\t\t\t\tKPX_CutsceneDetachClient (self, false);\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tself->client->respawn_time = level.time + 1.0;\n'
        '\t\t}\n',
        'p_client.c player_die respawn_time + death_origin',
    )

    # Feature 14: sv_persist_pistol_mods is handled in Pickup_Pistol_Mods (g_items.c)
    # so pistol upgrade pickups stay on the map floor when DF_WEAPONS_STAY is active
    # (NOT carried across player deaths in InitClientPersistant).

    # Feature 23: sv_dm_spawn_fix
    spawn_helper = (
        'static edict_t *KPX_SelectDeathmatchSpawnPoint (edict_t *ent)\n'
        '{\n'
        '\tedict_t *spots[128];\n'
        '\tfloat scores[128];\n'
        '\tedict_t *spot, *player;\n'
        '\tint count, pass, i, n;\n'
        '\tqboolean is_team = (teamplay->value && ent && ent->client && ent->client->pers.team != 0);\n'
        '\tqboolean team_spawnbase = false;\n'
        '\tqboolean use_farthest;\n'
        '\tfloat best_score;\n\n'
        '\tif (is_team)\n'
        '\t\tteam_spawnbase = (ent->client->resp.enterframe == level.framenum) || ((rand () % 10) < 3);\n\n'
        '\tuse_farthest = is_team || (((int)dmflags->value & DF_SPAWN_FARTHEST) != 0);\n\n'
        '\tcount = 0;\n'
        '\tfor (pass = 0; pass < 3 && count == 0; pass++)\n'
        '\t{\n'
        '\t\tspot = NULL;\n'
        '\t\twhile ((spot = G_Find (spot, FOFS(classname), "info_player_deathmatch")) != NULL)\n'
        '\t\t{\n'
        '\t\t\tif (is_team)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (pass < 2 && spot->style && spot->style != ent->client->pers.team)\n'
        '\t\t\t\t\tcontinue;\n'
        '\t\t\t\tif (pass == 0)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tif (team_spawnbase)\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tif (spot->style != ent->client->pers.team)\n'
        '\t\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t\telse if (spot->style)\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t\telse if (pass == 0 && use_farthest && spot->style)\n'
        '\t\t\t{\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\t}\n'
        '\t\t\tif (count < 128)\n'
        '\t\t\t\tspots[count++] = spot;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (count == 0)\n'
        '\t\treturn NULL;\n'
        '\tif (count == 1)\n'
        '\t\treturn spots[0];\n\n'
        '\tbest_score = -1e9f;\n'
        '\tfor (i = 0; i < count; i++)\n'
        '\t{\n'
        '\t\tfloat min_dist = 9999.0f;\n'
        '\t\tqboolean has_other = false;\n'
        '\t\tfloat score;\n\n'
        '\t\tspot = spots[i];\n'
        '\t\tfor (n = 1; n <= (int)maxclients->value; n++)\n'
        '\t\t{\n'
        '\t\t\tvec3_t v;\n'
        '\t\t\tfloat d, eff_d;\n'
        '\t\t\tplayer = &g_edicts[n];\n'
        '\t\t\tif (player == ent || !player->inuse || !player->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (player->health <= 0 || player->deadflag || player->solid == SOLID_NOT || player->client->kpx_dm_spectator)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\thas_other = true;\n'
        '\t\t\tVectorSubtract (spot->s.origin, player->s.origin, v);\n'
        '\t\t\td = VectorLength (v);\n'
        '\t\t\teff_d = d;\n'
        '\t\t\tif (is_team && player->client->pers.team == ent->client->pers.team && d >= 64.0f)\n'
        '\t\t\t\teff_d = d * 1.75f;\n'
        '\t\t\tif (eff_d < min_dist)\n'
        '\t\t\t\tmin_dist = eff_d;\n'
        '\t\t}\n\n'
        '\t\tscore = has_other ? min_dist : 2048.0f;\n'
        '\t\tif (has_other && min_dist < 128.0f)\n'
        '\t\t\tscore = min_dist - 1000.0f;\n\n'
        '\t\tif (ent && ent->client && ent->client->kpx_has_death_origin)\n'
        '\t\t{\n'
        '\t\t\tvec3_t dv;\n'
        '\t\t\tfloat dd;\n'
        '\t\t\tVectorSubtract (spot->s.origin, ent->client->kpx_last_death_origin, dv);\n'
        '\t\t\tdd = VectorLength (dv);\n'
        '\t\t\tif (dd < 512.0f && score > 0.0f)\n'
        '\t\t\t\tscore *= (0.35f + 0.65f * (dd / 512.0f));\n'
        '\t\t}\n\n'
        '\t\tif (ent && ent->client && spot == ent->client->kpx_last_spawn)\n'
        '\t\t{\n'
        '\t\t\tif (score > 0.0f)\n'
        '\t\t\t\tscore = score * 0.20f - 1.0f;\n'
        '\t\t\telse\n'
        '\t\t\t\tscore -= 200.0f;\n'
        '\t\t}\n\n'
        '\t\tscore += random () * 0.5f;\n'
        '\t\tscores[i] = score;\n'
        '\t\tif (score > best_score)\n'
        '\t\t\tbest_score = score;\n'
        '\t}\n\n'
        '\tif (count == 2)\n'
        '\t{\n'
        '\t\tif (fabs (scores[0] - scores[1]) < 1.0f)\n'
        '\t\t\treturn spots[rand () & 1];\n'
        '\t\treturn (scores[0] >= scores[1]) ? spots[0] : spots[1];\n'
        '\t}\n\n'
        '\tif (use_farthest)\n'
        '\t{\n'
        '\t\tint pool[128];\n'
        '\t\tint pool_cnt = 0;\n'
        '\t\tfloat thresh = (best_score > 0.0f) ? (best_score * 0.80f) : (best_score - 128.0f);\n'
        '\t\tfor (i = 0; i < count; i++)\n'
        '\t\t{\n'
        '\t\t\tif (scores[i] >= thresh)\n'
        '\t\t\t\tpool[pool_cnt++] = i;\n'
        '\t\t}\n'
        '\t\tif (pool_cnt <= 0)\n'
        '\t\t\treturn spots[0];\n'
        '\t\treturn spots[pool[rand () % pool_cnt]];\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tint worst1 = -1, worst2 = -1;\n'
        '\t\tint pool[128];\n'
        '\t\tint pool_cnt = 0;\n'
        '\t\tfor (i = 0; i < count; i++)\n'
        '\t\t{\n'
        '\t\t\tif (worst1 < 0 || scores[i] < scores[worst1])\n'
        '\t\t\t{\n'
        '\t\t\t\tworst2 = worst1;\n'
        '\t\t\t\tworst1 = i;\n'
        '\t\t\t}\n'
        '\t\t\telse if (worst2 < 0 || scores[i] < scores[worst2])\n'
        '\t\t\t{\n'
        '\t\t\t\tworst2 = i;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tfor (i = 0; i < count; i++)\n'
        '\t\t{\n'
        '\t\t\tif (i == worst1 || i == worst2)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (ent && ent->client && spots[i] == ent->client->kpx_last_spawn)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tpool[pool_cnt++] = i;\n'
        '\t\t}\n'
        '\t\tif (pool_cnt <= 0)\n'
        '\t\t{\n'
        '\t\t\tfor (i = 0; i < count; i++)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (i != worst1 && i != worst2)\n'
        '\t\t\t\t\tpool[pool_cnt++] = i;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tif (pool_cnt <= 0)\n'
        '\t\t\treturn spots[rand () % count];\n'
        '\t\treturn spots[pool[rand () % pool_cnt]];\n'
        '\t}\n'
        '}\n\n'
    )

    text = replace_once(
        text,
        'edict_t *SelectDeathmatchSpawnPoint (edict_t *ent)\n{\n',
        spawn_helper + 'edict_t *SelectDeathmatchSpawnPoint (edict_t *ent)\n{\n'
        '\tif (sv_dm_spawn_fix && sv_dm_spawn_fix->value)\n'
        '\t\treturn KPX_SelectDeathmatchSpawnPoint (ent);\n\n',
        'p_client.c SelectDeathmatchSpawnPoint sv_dm_spawn_fix',
    )

    text = replace_in_func(
        text,
        'void\tSelectSpawnPoint (edict_t *ent, vec3_t origin, vec3_t angles)\n',
        '\tif (deathmatch->value)\n'
        '\t\tspot = SelectDeathmatchSpawnPoint (ent);\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tspot = SelectDeathmatchSpawnPoint (ent);\n'
        '\t\tif (spot && ent && ent->client)\n'
        '\t\t\tent->client->kpx_last_spawn = spot;\n'
        '\t}\n',
        'p_client.c SelectSpawnPoint record kpx_last_spawn',
    )

    # PutClientInServer: detach cutscene if needed; preserve kpx_pnas & kpx_last_spawn across memset
    text = replace_in_func(
        text,
        'void PutClientInServer (edict_t *ent)\n',
        '\t// clear everything but the persistant data\n'
        '\t{\n'
        '\t\tqboolean saved_dm_spec = client->kpx_dm_spectator;\n'
        '\t\tint saved_spec_frame = client->kpx_spec_switch_frame;\n'
        '\t\tsaved = client->pers;\n'
        '\t\tmemset (client, 0, sizeof(*client));\n'
        '\t\tclient->pers = saved;\n'
        '\t\tclient->kpx_dm_spectator = saved_dm_spec;\n'
        '\t\tclient->kpx_spec_switch_frame = saved_spec_frame;\n'
        '\t}\n',
        '\t// clear everything but the persistant data\n'
        '\t{\n'
        '\t\tqboolean saved_dm_spec = client->kpx_dm_spectator;\n'
        '\t\tint saved_spec_frame = client->kpx_spec_switch_frame;\n'
        '\t\tqboolean saved_pnas = client->kpx_pnas;\n'
        '\t\tqboolean saved_kpx_client = client->kpx_client;\n'
        '\t\tedict_t *saved_last_spawn = client->kpx_last_spawn;\n'
        '\t\tif (client->kpx_in_cutscene)\n'
        '\t\t\tKPX_CutsceneDetachClient (ent, false);\n'
        '\t\tsaved = client->pers;\n'
        '\t\tmemset (client, 0, sizeof(*client));\n'
        '\t\tclient->pers = saved;\n'
        '\t\tclient->kpx_dm_spectator = saved_dm_spec;\n'
        '\t\tclient->kpx_spec_switch_frame = saved_spec_frame;\n'
        '\t\tclient->kpx_pnas = saved_pnas;\n'
        '\t\tclient->kpx_client = saved_kpx_client;\n'
        '\t\tclient->kpx_last_spawn = saved_last_spawn;\n'
        '\t}\n',
        'p_client.c PutClientInServer preserve tail fields',
    )

    # ClientBeginDeathmatch: clear per-map client fields, attach mid-cutscene joiners, sync late-join state
    text = replace_in_func(
        text,
        'void ClientBeginDeathmatch (edict_t *ent)\n',
        '\tG_InitEdict (ent);\n\n'
        '\tInitClientResp (ent->client);\n\n'
        '\t// locate ent at a spawn point\n'
        '\tPutClientInServer (ent);\n',
        '\tG_InitEdict (ent);\n\n'
        '\tInitClientResp (ent->client);\n\n'
        '\t/* Reset per-map/per-connection KPX tail fields before initial spawn */\n'
        '\tent->client->kpx_last_spawn = NULL;\n'
        '\tent->client->kpx_has_death_origin = false;\n'
        '\tVectorClear (ent->client->kpx_last_death_origin);\n'
        '\tent->client->kpx_in_cutscene = false;\n'
        '\tent->client->kpx_fall_was_airborne = false;\n'
        '\tent->client->kpx_fall_min_vz = 0.0f;\n'
        '\tent->client->kpx_fall_impact_vz = 0.0f;\n'
        '\tent->client->pers.pistol_mods = 0;\n\n'
        '\t// locate ent at a spawn point\n'
        '\tPutClientInServer (ent);\n',
        'p_client.c ClientBeginDeathmatch reset per-map fields',
    )

    text = replace_in_func(
        text,
        'void ClientBeginDeathmatch (edict_t *ent)\n',
        '\t// make sure all view stuff is valid\n'
        '\tClientEndServerFrame (ent);\n\n'
        '\t// If they\'re using an old version, make sure they\'re aware of it\n'
        '\tif (ent->client->pers.version < 120)\n'
        '\t{\n'
        '\t\tgi.centerprintf( ent, "You are using an old version\\nof Kingpin.\\n\\nGet the upgrade at:\\n\\nhttp://www.interplay.com/kingpin" );\n'
        '\t}\n',
        '\t/* #22 sv_dm_cutscenes: attach mid-cutscene joiners cleanly */\n'
        '\tif (level.cut_scene_time && sv_dm_cutscenes && sv_dm_cutscenes->value)\n'
        '\t{\n'
        '\t\tint cs_fov = (kpx_active_cutscene_cam && kpx_active_cutscene_cam->inuse &&\n'
        '\t\t\tkpx_active_cutscene_cam->deadticks > 0) ? kpx_active_cutscene_cam->deadticks : 90;\n'
        '\t\tKPX_CutsceneAttachClient (ent, cs_fov);\n'
        '\t}\n\n'
        '\t// make sure all view stuff is valid\n'
        '\tClientEndServerFrame (ent);\n\n'
        '\t// If they\'re using an old version, make sure they\'re aware of it\n'
        '\tif (ent->client->pers.version < 120)\n'
        '\t{\n'
        '\t\tgi.centerprintf( ent, "You are using an old version\\nof Kingpin.\\n\\nGet the upgrade at:\\n\\nhttp://www.interplay.com/kingpin" );\n'
        '\t}\n\n'
        '\t/* Late-join resend of item timers / entity scales / bmwin */\n'
        '\tKPX_SyncClientState (ent);\n',
        'p_client.c ClientBeginDeathmatch cutscene attach + KPX_SyncClientState',
    )

    # Feature 12: parse userinfo pnas in ClientUserinfoChanged
    text = replace_in_func(
        text,
        'void ClientUserinfoChanged (edict_t *ent, char *userinfo)\n',
        '\t// save off the userinfo in case we want to check something later\n'
        '\tstrncpy (ent->client->pers.userinfo, userinfo, sizeof(ent->client->pers.userinfo)-1);\n',
        '\t/* #12 cl_pistol_no_autoswitch: parse userinfo pnas + KPX client capability */\n'
        '\ts = Info_ValueForKey (userinfo, "pnas");\n'
        '\tent->client->kpx_pnas = (s && atoi(s) != 0) ? true : false;\n'
        '\t{\n'
        '\t\tconst char *clzs = Info_ValueForKey (userinfo, "clzs");\n'
        '\t\tconst char *crdr = Info_ValueForKey (userinfo, "crdr");\n'
        '\t\tconst char *ver_s = Info_ValueForKey (userinfo, "ver");\n'
        '\t\tent->client->kpx_client = (kpx_active || (s && s[0]) || (clzs && clzs[0]) || (crdr && crdr[0])\n'
        '\t\t\t|| (ver_s && ver_s[0] && (strstr (ver_s, "kpx") || strstr (ver_s, "KPX")))) ? true : false;\n'
        '\t}\n\n'
        '\t// save off the userinfo in case we want to check something later\n'
        '\tstrncpy (ent->client->pers.userinfo, userinfo, sizeof(ent->client->pers.userinfo)-1);\n',
        'p_client.c ClientUserinfoChanged pnas',
    )

    # ClientDisconnect: detach cutscene & clear tail fields
    text = replace_in_func(
        text,
        'void ClientDisconnect (edict_t *ent)\n',
        '\tent->client->kpx_dm_spectator = false;\n'
        '\tent->client->kpx_spec_switch_frame = 0;\n',
        '\tKPX_CutsceneDetachClient (ent, false);\n'
        '\tKPX_DoorClearOpener (ent);\n'
        '\tent->client->kpx_dm_spectator = false;\n'
        '\tent->client->kpx_spec_switch_frame = 0;\n'
        '\tent->client->kpx_pnas = false;\n'
        '\tent->client->kpx_client = false;\n'
        '\tent->client->kpx_manual_pistol = false;\n'
        '\tent->client->kpx_last_spawn = NULL;\n'
        '\tent->client->kpx_has_death_origin = false;\n'
        '\tVectorClear (ent->client->kpx_last_death_origin);\n'
        '\tent->client->kpx_fall_was_airborne = false;\n'
        '\tent->client->kpx_fall_min_vz = 0.0f;\n'
        '\tent->client->kpx_fall_impact_vz = 0.0f;\n'
        '\tent->client->pers.pistol_mods = 0;\n',
        'p_client.c ClientDisconnect cleanup',
    )

    # Feature 22 (DM cutscene skip/safety), Feature 25 (sv_fall_impact), Feature 34 (bm_team_softcoll) in ClientThink
    text = replace_in_func(
        text,
        'void ClientThink (edict_t *ent, usercmd_t *ucmd)\n',
        '\tvec3_t\tbike_premove_vel;\n',
        '\tvec3_t\tbike_premove_vel;\n'
        '\tfloat\tkpx_pre_vz;\n'
        '\tqboolean\tkpx_pre_air;\n'
        '\tedict_t\t*kpx_sc_ents[256];\n'
        '\tint\t\tkpx_sc_count;\n'
        '\tqboolean\tkpx_softcoll_active;\n',
        'p_client.c ClientThink locals',
    )

    text = replace_in_func(
        text,
        'void ClientThink (edict_t *ent, usercmd_t *ucmd)\n',
        '\t// RAFAEL\n'
        '\telse if (level.cut_scene_time)\n'
        '\t{\n'
        '\t\tclient->ps.pmove.pm_type = PM_FREEZE;\n'
        '\t\t\n'
        '\t\t// note to self\n'
        '\t\t// need to do any precanned player move stuff\n'
        '\t\t\n'
        '\t\tif (level.time > level.cut_scene_time + 5.0 \n'
        '\t\t\t&& (ucmd->buttons & BUTTON_ANY) )\n'
        '\t\t\tlevel.cut_scene_time = 0;\n\n'
        '\t\treturn;\n'
        '\t}\n',
        '\t// RAFAEL\n'
        '\telse if (level.cut_scene_time)\n'
        '\t{\n'
        '\t\tif (deathmatch->value)\n'
        '\t\t{\n'
        '\t\t\tKPX_CutsceneClientThink (ent, ucmd);\n'
        '\t\t\treturn;\n'
        '\t\t}\n'
        '\t\tclient->ps.pmove.pm_type = PM_FREEZE;\n'
        '\t\t\n'
        '\t\t// note to self\n'
        '\t\t// need to do any precanned player move stuff\n'
        '\t\t\n'
        '\t\tif (level.time > level.cut_scene_time + 5.0 \n'
        '\t\t\t&& (ucmd->buttons & BUTTON_ANY) )\n'
        '\t\t\tlevel.cut_scene_time = 0;\n\n'
        '\t\treturn;\n'
        '\t}\n',
        'p_client.c ClientThink DM cutscene skip',
    )

    # Pre-Pmove hooks (sv_fall_impact + bm_team_softcoll) right before `if (kpx_active && kpx_PmoveEx)`
    text = replace_in_func(
        text,
        'void ClientThink (edict_t *ent, usercmd_t *ucmd)\n',
        '\tclient->ps.pmove.gravity = sv_gravity->value;\n'
        '\tpm.s = client->ps.pmove;\n\n'
        '\tif (kpx_active && kpx_PmoveEx)\n',
        '\tclient->ps.pmove.gravity = sv_gravity->value;\n'
        '\tpm.s = client->ps.pmove;\n\n'
        '\t/* #25 sv_fall_impact: capture pre-pmove vertical velocity */\n'
        '\tkpx_pre_vz = ent->velocity[2];\n'
        '\tkpx_pre_air = (ent->groundentity == NULL);\n'
        '\tif (sv_fall_impact && sv_fall_impact->value)\n'
        '\t{\n'
        '\t\tif (ent->deadflag || ent->movetype == MOVETYPE_NOCLIP || client->kpx_dm_spectator ||\n'
        '\t\t\t(ent->flags & (FL_HOVERCAR | FL_HOVERCAR_GROUND | FL_BIKE | FL_CAR)))\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_fall_was_airborne = false;\n'
        '\t\t\tclient->kpx_fall_min_vz = 0.0f;\n'
        '\t\t\tclient->kpx_fall_impact_vz = 0.0f;\n'
        '\t\t}\n'
        '\t\telse if (kpx_pre_vz > 0.0f)\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_fall_min_vz = 0.0f;\n'
        '\t\t}\n'
        '\t\telse if (kpx_pre_air && kpx_pre_vz < client->kpx_fall_min_vz)\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_fall_min_vz = kpx_pre_vz;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\t/* #34 bm_team_softcoll: temporarily disable collision with alive same-team teammates */\n'
        '\tkpx_sc_count = 0;\n'
        '\tkpx_softcoll_active = (deathmatch->value && teamplay->value &&\n'
        '\t\tbm_team_softcoll && bm_team_softcoll->value &&\n'
        '\t\t!ent->deadflag && ent->health > 0 && ent->solid == SOLID_BBOX &&\n'
        '\t\tent->movetype != MOVETYPE_NOCLIP && client->pers.team != 0 &&\n'
        '\t\t!client->kpx_dm_spectator);\n'
        '\tif (kpx_softcoll_active)\n'
        '\t{\n'
        '\t\tint max_cl = game.maxclients;\n'
        '\t\tfloat ent_feet = ent->s.origin[2] + ent->mins[2];\n'
        '\t\tfloat ent_head = ent->s.origin[2] + ent->maxs[2];\n'
        '\t\tif (max_cl > 256)\n'
        '\t\t\tmax_cl = 256;\n'
        '\t\tfor (i = 1; i <= max_cl; i++)\n'
        '\t\t{\n'
        '\t\t\tfloat oth_feet, oth_head;\n'
        '\t\t\tother = &g_edicts[i];\n'
        '\t\t\tif (other == ent || !other->inuse || !other->client)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (other->deadflag || other->health <= 0 || other->solid != SOLID_BBOX)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (other->client->pers.team != client->pers.team)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\toth_feet = other->s.origin[2] + other->mins[2];\n'
        '\t\t\toth_head = other->s.origin[2] + other->maxs[2];\n'
        '\t\t\tif (ent_feet >= oth_head - 8.0f || oth_feet >= ent_head - 8.0f)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tother->solid = SOLID_NOT;\n'
        '\t\t\tkpx_sc_ents[kpx_sc_count++] = other;\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (kpx_active && kpx_PmoveEx)\n',
        'p_client.c ClientThink pre-pmove fall + softcoll',
    )

    # Post-Pmove hooks (restore SOLID_BBOX + soft separation push + sv_fall_impact latch)
    text = replace_in_func(
        text,
        'void ClientThink (edict_t *ent, usercmd_t *ucmd)\n',
        '\tfor (i=0 ; i<3 ; i++)\n'
        '\t{\n'
        '\t\tent->s.origin[i] = pm.s.origin[i]*0.125;\n'
        '\t\tent->velocity[i] = pm.s.velocity[i]*0.125;\n'
        '\t}\n'
        '\t}\n\n'
        '\tVectorCopy (pm.mins, ent->mins);\n',
        '\tfor (i=0 ; i<3 ; i++)\n'
        '\t{\n'
        '\t\tent->s.origin[i] = pm.s.origin[i]*0.125;\n'
        '\t\tent->velocity[i] = pm.s.velocity[i]*0.125;\n'
        '\t}\n'
        '\t}\n\n'
        '\t/* #34 bm_team_softcoll: restore teammate SOLID_BBOX, slow slightly, and nudge both players aside */\n'
        '\tif (kpx_sc_count > 0)\n'
        '\t{\n'
        '\t\tfloat dt = (float)ucmd->msec * 0.001f;\n'
        '\t\tfloat push_x = 0.0f, push_y = 0.0f;\n'
        '\t\tfloat max_overlap = 0.0f;\n'
        '\t\tfloat ent_feet = ent->s.origin[2] + ent->mins[2];\n'
        '\t\tfloat ent_head = ent->s.origin[2] + ent->maxs[2];\n'
        '\t\tfor (i = 0; i < kpx_sc_count; i++)\n'
        '\t\t\tkpx_sc_ents[i]->solid = SOLID_BBOX;\n'
        '\t\tif (dt < 0.001f) dt = 0.001f;\n'
        '\t\tif (dt > 0.1f) dt = 0.1f;\n'
        '\t\tfor (i = 0; i < kpx_sc_count; i++)\n'
        '\t\t{\n'
        '\t\t\tfloat dx, dy, dist2d, rx, ry, tx, ty, side, nx, ny, nlen, frac, scale;\n'
        '\t\t\tfloat vlen, cur_proj, max_v, add_v, oth_feet, oth_head;\n'
        '\t\t\tother = kpx_sc_ents[i];\n'
        '\t\t\toth_feet = other->s.origin[2] + other->mins[2];\n'
        '\t\t\toth_head = other->s.origin[2] + other->maxs[2];\n'
        '\t\t\tif (ent_feet >= oth_head - 8.0f || oth_feet >= ent_head - 8.0f)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tdx = ent->s.origin[0] - other->s.origin[0];\n'
        '\t\t\tdy = ent->s.origin[1] - other->s.origin[1];\n'
        '\t\t\tdist2d = (float)sqrt (dx * dx + dy * dy);\n'
        '\t\t\tif (dist2d >= 32.0f)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tvlen = (float)sqrt (ent->velocity[0] * ent->velocity[0] + ent->velocity[1] * ent->velocity[1]);\n'
        '\t\t\tif (dist2d < 0.5f)\n'
        '\t\t\t{\n'
        '\t\t\t\tint pair_seed = (int)(ent - g_edicts) + (int)(other - g_edicts);\n'
        '\t\t\t\tfloat ang = (float)(pair_seed & 7) * 0.78539816f;\n'
        '\t\t\t\tfloat sgn = (ent > other) ? 1.0f : -1.0f;\n'
        '\t\t\t\trx = sgn * (float)cos (ang);\n'
        '\t\t\t\try = sgn * (float)sin (ang);\n'
        '\t\t\t\tdist2d = 0.0f;\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\trx = dx / dist2d;\n'
        '\t\t\t\try = dy / dist2d;\n'
        '\t\t\t}\n'
        '\t\t\tif (vlen > 20.0f)\n'
        '\t\t\t{\n'
        '\t\t\t\tfloat lat_pos;\n'
        '\t\t\t\ttx = -ent->velocity[1] / vlen;\n'
        '\t\t\t\tty =  ent->velocity[0] / vlen;\n'
        '\t\t\t\tlat_pos = dx * tx + dy * ty;\n'
        '\t\t\t\tif (lat_pos > 1.0f)\n'
        '\t\t\t\t\tside = 1.0f;\n'
        '\t\t\t\telse if (lat_pos < -1.0f)\n'
        '\t\t\t\t\tside = -1.0f;\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\tside = (ent > other) ? 1.0f : -1.0f;\n'
        '\t\t\t\tnx = rx * 0.25f + tx * side * 0.97f;\n'
        '\t\t\t\tny = ry * 0.25f + ty * side * 0.97f;\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\tnx = rx;\n'
        '\t\t\t\tny = ry;\n'
        '\t\t\t}\n'
        '\t\t\tnlen = (float)sqrt (nx * nx + ny * ny);\n'
        '\t\t\tif (nlen > 0.001f) { nx /= nlen; ny /= nlen; }\n'
        '\t\t\tfrac = (32.0f - dist2d) / 32.0f;\n'
        '\t\t\tif (frac > max_overlap)\n'
        '\t\t\t\tmax_overlap = frac;\n'
        '\t\t\tscale = 0.45f + 0.55f * frac;\n'
        '\t\t\tmax_v = 170.0f * scale;\n'
        '\t\t\tcur_proj = ent->velocity[0] * nx + ent->velocity[1] * ny;\n'
        '\t\t\tif (cur_proj < max_v)\n'
        '\t\t\t{\n'
        '\t\t\t\tadd_v = 1150.0f * scale * dt;\n'
        '\t\t\t\tif (cur_proj + add_v > max_v)\n'
        '\t\t\t\t\tadd_v = max_v - cur_proj;\n'
        '\t\t\t\tpush_x += nx * add_v;\n'
        '\t\t\t\tpush_y += ny * add_v;\n'
        '\t\t\t}\n'
        '\t\t\tif (other->movetype == MOVETYPE_WALK && !other->deadflag && other->health > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tfloat omax = 155.0f * scale;\n'
        '\t\t\t\tfloat oproj = -(other->velocity[0] * nx + other->velocity[1] * ny);\n'
        '\t\t\t\tif (oproj < omax)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tfloat oadd = 1050.0f * scale * dt;\n'
        '\t\t\t\t\tif (oproj + oadd > omax)\n'
        '\t\t\t\t\t\toadd = omax - oproj;\n'
        '\t\t\t\t\tother->velocity[0] -= nx * oadd;\n'
        '\t\t\t\t\tother->velocity[1] -= ny * oadd;\n'
        '\t\t\t\t\tKPX_SetClientPmoveVelocity (other->client, other->velocity);\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tif (max_overlap > 0.0f)\n'
        '\t\t{\n'
        '\t\t\tfloat damp = 1.0f - 2.8f * max_overlap * dt;\n'
        '\t\t\tif (damp < 0.75f) damp = 0.75f;\n'
        '\t\t\tent->velocity[0] *= damp;\n'
        '\t\t\tent->velocity[1] *= damp;\n'
        '\t\t}\n'
        '\t\tif (push_x != 0.0f || push_y != 0.0f || max_overlap > 0.0f)\n'
        '\t\t{\n'
        '\t\t\tent->velocity[0] += push_x;\n'
        '\t\t\tent->velocity[1] += push_y;\n'
        '\t\t\tKPX_SetClientPmoveVelocity (client, ent->velocity);\n'
        '\t\t}\n'
        '\t}\n\n'
        '\t/* #25 sv_fall_impact: update peak downward velocity and latch landing impact */\n'
        '\tif (sv_fall_impact && sv_fall_impact->value)\n'
        '\t{\n'
        '\t\tif (ent->deadflag || ent->movetype == MOVETYPE_NOCLIP || client->kpx_dm_spectator ||\n'
        '\t\t\tpm.waterlevel >= 3 || (ent->flags & (FL_HOVERCAR | FL_HOVERCAR_GROUND | FL_BIKE | FL_CAR)))\n'
        '\t\t{\n'
        '\t\t\tclient->kpx_fall_was_airborne = false;\n'
        '\t\t\tclient->kpx_fall_min_vz = 0.0f;\n'
        '\t\t\tclient->kpx_fall_impact_vz = 0.0f;\n'
        '\t\t}\n'
        '\t\telse if (pm.groundentity != NULL)\n'
        '\t\t{\n'
        '\t\t\tif (client->kpx_fall_was_airborne || kpx_pre_air)\n'
        '\t\t\t{\n'
        '\t\t\t\tfloat post_down = (ent->velocity[2] < 0.0f) ? ent->velocity[2] : 0.0f;\n'
        '\t\t\t\tfloat ground_down = (pm.groundentity->velocity[2] < 0.0f) ? pm.groundentity->velocity[2] : 0.0f;\n'
        '\t\t\t\tif (ground_down < post_down)\n'
        '\t\t\t\t\tpost_down = ground_down;\n'
        '\t\t\t\tfloat impact = post_down - client->kpx_fall_min_vz;\n'
        '\t\t\t\tif (impact > client->kpx_fall_impact_vz)\n'
        '\t\t\t\t\tclient->kpx_fall_impact_vz = impact;\n'
        '\t\t\t}\n'
        '\t\t\tclient->kpx_fall_was_airborne = false;\n'
        '\t\t\tclient->kpx_fall_min_vz = 0.0f;\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tif (client->kpx_fall_was_airborne && kpx_pre_vz < 0.0f &&\n'
        '\t\t\t\tent->velocity[2] > kpx_pre_vz + 1.0f && pm.waterlevel == 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tvec3_t fwd, endpos;\n'
        '\t\t\t\ttrace_t ltr;\n'
        '\t\t\t\tAngleVectors (pm.viewangles, fwd, NULL, NULL);\n'
        '\t\t\t\tVectorMA (ent->s.origin, 1.0f, fwd, endpos);\n'
        '\t\t\t\tltr = gi.trace (ent->s.origin, pm.mins, pm.maxs, endpos, ent, CONTENTS_LADDER);\n'
        '\t\t\t\tif (ltr.fraction < 1.0f && (ltr.contents & CONTENTS_LADDER))\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tclient->kpx_fall_was_airborne = false;\n'
        '\t\t\t\t\tclient->kpx_fall_min_vz = 0.0f;\n'
        '\t\t\t\t}\n'
        '\t\t\t\telse\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tfloat post_down = (ent->velocity[2] < 0.0f) ? ent->velocity[2] : 0.0f;\n'
        '\t\t\t\t\tfloat impact = post_down - client->kpx_fall_min_vz;\n'
        '\t\t\t\t\tif (impact > client->kpx_fall_impact_vz)\n'
        '\t\t\t\t\t\tclient->kpx_fall_impact_vz = impact;\n'
        '\t\t\t\t\tclient->kpx_fall_min_vz = post_down;\n'
        '\t\t\t\t\tclient->kpx_fall_was_airborne = true;\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t{\n'
        '\t\t\t\tclient->kpx_fall_was_airborne = true;\n'
        '\t\t\t\tif (ent->velocity[2] < client->kpx_fall_min_vz)\n'
        '\t\t\t\t\tclient->kpx_fall_min_vz = ent->velocity[2];\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tVectorCopy (pm.mins, ent->mins);\n',
        'p_client.c ClientThink post-pmove softcoll + fall',
    )

    return text


GP_PLAYER_PATCHERS = {
    'g_local.h': gp_player_patch_g_local_h,
    'p_view.c': gp_player_patch_p_view_c,
    'p_hud.c': gp_player_patch_p_hud_c,
    'g_misc.c': gp_player_patch_g_misc_c,
    'p_client.c': gp_player_patch_p_client_c,
}

# <<< GP_SECTION_PLAYER

# >>> GP_SECTION_BAGMAN
def gp_bagman_patch_gp_bagman_g_combat_c(text):
    if '/* KPX_GP_COMBAT */' in text:
        return text
    text = replace_once_loose(
        text,
        '\tint\t\t\tte_sparks;\n'
        '\tfloat\t\tdmg;\n',
        '\tint\t\t\tte_sparks;\n'
        '\tfloat\t\tdmg;\n'
        '\tqboolean\tkpx_hit_armor = false;\t/* KPX_GP_COMBAT */\n',
        'gp_bagman g_combat.c T_Damage kpx_hit_armor decl',
    )
    text = replace_once_loose(
        text,
        '\t\telse if (dflags & DAMAGE_BULLET)\n'
        '\t\t{\n'
        '\t\t\trandom = rand()%100;\n'
        '\t\t\t\t\n'
        '\t\t\tif (random < 40) // legs\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 2;\n'
        '\t\t\t}\n'
        '\t\t\telse if (random < 60) // head\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 1;\n'
        '\t\t\t}\n'
        '\t\t\telse // body\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 0;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t\trandom = rand()%3;\n',
        '\t\telse if (deathmatch->value && sv_no_weapon_rng && sv_no_weapon_rng->value)\n'
        '\t\t{\n'
        '\t\t\tfloat h = targ->maxs[2] - targ->mins[2];\n'
        '\t\t\tfloat p = (h > 1.0f && (point[0] || point[1] || point[2])) ? ((point[2] - (targ->s.origin[2] + targ->mins[2])) / h) : 0.6f;\n'
        '\t\t\tif (p >= 0.78f)\n'
        '\t\t\t\trandom = 1;\n'
        '\t\t\telse if (p <= 0.42f)\n'
        '\t\t\t\trandom = 2;\n'
        '\t\t\telse\n'
        '\t\t\t\trandom = 0;\n'
        '\t\t}\n'
        '\t\telse if (dflags & DAMAGE_BULLET)\n'
        '\t\t{\n'
        '\t\t\trandom = rand()%100;\n'
        '\n'
        '\t\t\tif (random < 40) // legs\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 2;\n'
        '\t\t\t}\n'
        '\t\t\telse if (random < 60) // head\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 1;\n'
        '\t\t\t}\n'
        '\t\t\telse // body\n'
        '\t\t\t{\n'
        '\t\t\t\trandom = 0;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t\trandom = rand()%3;\n',
        'gp_bagman g_combat.c T_Damage deterministic Z armor zone',
    )
    text = replace_once_loose(
        text,
        '\t    if ((item) && (targ->client->pers.inventory[ITEM_INDEX(item)]))\n'
        '\t\t{\n'
        '\t\t\tint takehealth;\n'
        '\t\t\tint takeshield;\n',
        '\t    if ((item) && (targ->client->pers.inventory[ITEM_INDEX(item)]))\n'
        '\t\t{\n'
        '\t\t\tint takehealth;\n'
        '\t\t\tint takeshield;\n'
        '\t\t\tkpx_hit_armor = true;\n',
        'gp_bagman g_combat.c T_Damage flag kpx_hit_armor',
    )
    text = replace_in_func(
        text,
        'void T_Damage (',
        '\t\t\tif ((targ->svflags & SVF_MONSTER) || (client))\n'
        '\t\t\t\tSpawnDamage (targ, TE_BLOOD, point, normal, take);\n'
        '\t\t\telse\n'
        '\t\t\t\tSpawnDamage (targ, te_sparks, point, normal, take);\n',
        '\t\t\tif (kpx_hit_armor && mod != MOD_FALLING)\n'
        '\t\t\t\tKPX_EmitArmorHit (targ, point, normal, (int)dmg);\n'
        '\t\t\telse if ((targ->svflags & SVF_MONSTER) || (client))\n'
        '\t\t\t\tSpawnDamage (targ, TE_BLOOD, point, normal, take);\n'
        '\t\t\telse\n'
        '\t\t\t\tSpawnDamage (targ, te_sparks, point, normal, take);\n',
        'gp_bagman g_combat.c T_Damage emit armor hit',
    )
    text = replace_in_func(
        text,
        'void T_DamageMDX (',
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tint rval;\n'
        '\t\t\t\t\t\trval = rand();\n'
        '\t\t\t\t\t\t\n'
        '\t\t\t\t\t\tif (rval > 66)\n'
        '\t\t\t\t\t\t\tgi.sound(targ, CHAN_VOICE, gi.soundindex("weapons/bullethit_armor1.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t\telse if (rval > 33)\n'
        '\t\t\t\t\t\t\tgi.sound(targ, CHAN_VOICE, gi.soundindex("weapons/bullethit_armor2.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t\telse\n'
        '\t\t\t\t\t\t\tgi.sound(targ, CHAN_VOICE, gi.soundindex("weapons/bullethit_armor3.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t}\n',
        '\t\t\t\t\tKPX_EmitArmorHit (targ, point, normal, damage);\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tint rval = rand () % 3;\n'
        '\t\t\t\t\t\tif (rval == 0)\n'
        '\t\t\t\t\t\t\tgi.sound (targ, CHAN_VOICE, gi.soundindex ("weapons/bullethit_armor1.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t\telse if (rval == 1)\n'
        '\t\t\t\t\t\t\tgi.sound (targ, CHAN_VOICE, gi.soundindex ("weapons/bullethit_armor2.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t\telse\n'
        '\t\t\t\t\t\t\tgi.sound (targ, CHAN_VOICE, gi.soundindex ("weapons/bullethit_armor3.wav"), 1, ATTN_NORM, 0);\n'
        '\t\t\t\t\t}\n',
        'gp_bagman g_combat.c T_DamageMDX emit armor hit',
    )
    return text


def gp_bagman_patch_gp_bagman_g_items_c(text):
    if '/* KPX_GP_ITEMS */' in text:
        return text
    item_helpers = (
        '/* KPX_GP_ITEMS */\n'
        'qboolean Pickup_Health (edict_t *ent, edict_t *other);\n'
        'qboolean Pickup_Pistol_Mods (edict_t *ent, edict_t *other);\n\n'
        'int KPX_ItemCategory (const edict_t *ent)\n'
        '{\n'
        '\tif (!ent || !ent->item)\n'
        '\t\treturn -1;\n'
        '\tif (ent->item->flags & IT_ARMOR)\n'
        '\t\treturn 0;\n'
        '\tif (ent->item->pickup == Pickup_Health || (ent->item->pickup_name && !Q_stricmp (ent->item->pickup_name, "Health")))\n'
        '\t\treturn 1;\n'
        '\tif (ent->item->pickup == Pickup_Pistol_Mods || (ent->item->pickup_name && !Q_stricmp (ent->item->pickup_name, "Pistol_Mods")))\n'
        '\t\treturn 2;\n'
        '\tif (ent->item->flags & IT_WEAPON)\n'
        '\t\treturn 3;\n'
        '\tif (ent->item->flags & IT_AMMO)\n'
        '\t\treturn 4;\n'
        '\tif (ent->item->flags & IT_KEY)\n'
        '\t\treturn -1;\n'
        '\treturn 5;\n'
        '}\n\n'
        'float KPX_ItemRespawnDelay (const edict_t *ent, float default_delay)\n'
        '{\n'
        '\tint cat = KPX_ItemCategory (ent);\n'
        '\tcvar_t *c = NULL;\n'
        '\tswitch (cat)\n'
        '\t{\n'
        '\tcase 0: c = sv_respawn_armor; break;\n'
        '\tcase 1: c = sv_respawn_health; break;\n'
        '\tcase 2: c = sv_respawn_mods; break;\n'
        '\tcase 3: c = sv_respawn_weapons; break;\n'
        '\tcase 4: c = sv_respawn_ammo; break;\n'
        '\tcase 5: c = sv_respawn_powerups; break;\n'
        '\tdefault: return default_delay;\n'
        '\t}\n'
        '\tif (c && c->value >= 0.0f)\n'
        '\t\treturn (c->value < 0.1f) ? 0.1f : c->value;\n'
        '\treturn default_delay;\n'
        '}\n\n'
        'void DoRespawn (edict_t *ent)\n'
        '{\n'
        '\tedict_t\t*kpx_orig = ent;\n'
    )
    text = replace_once(
        text,
        'void DoRespawn (edict_t *ent)\n{\n',
        item_helpers,
        'gp_bagman g_items.c DoRespawn + helpers',
    )
    text = replace_in_func(
        text,
        'void DoRespawn (',
        '\t// send an effect\n'
        '\tent->s.event = EV_ITEM_RESPAWN;\n',
        '\tKPX_ItemTimerClear (kpx_orig);\n'
        '\tif (ent != kpx_orig)\n'
        '\t\tKPX_ItemTimerClear (ent);\n\n'
        '\t// send an effect\n'
        '\tent->s.event = EV_ITEM_RESPAWN;\n',
        'gp_bagman g_items.c DoRespawn timer clear',
    )
    text = replace_once_loose(
        text,
        'void SetRespawn (edict_t *ent, float delay)\n'
        '{\n'
        '\tent->flags |= FL_RESPAWN;\n'
        '\tent->svflags |= SVF_NOCLIENT;\n'
        '\tent->solid = SOLID_NOT;\n'
        '\tent->nextthink = level.time + delay;\n'
        '\tent->think = DoRespawn;\n'
        '\tgi.linkentity (ent);\n'
        '}\n',
        'void SetRespawn (edict_t *ent, float delay)\n'
        '{\n'
        '\tif (deathmatch->value)\n'
        '\t\tdelay = KPX_ItemRespawnDelay (ent, delay);\n'
        '\tent->flags |= FL_RESPAWN;\n'
        '\tent->svflags |= SVF_NOCLIENT;\n'
        '\tent->solid = SOLID_NOT;\n'
        '\tent->nextthink = level.time + delay;\n'
        '\tent->think = DoRespawn;\n'
        '\tgi.linkentity (ent);\n'
        '\tif (deathmatch->value && sv_item_timers && sv_item_timers->value)\n'
        '\t{\n'
        '\t\tint cat = KPX_ItemCategory (ent);\n'
        '\t\tif (cat >= 0)\n'
        '\t\t\tKPX_ItemTimerStart (ent, delay, cat);\n'
        '\t}\n'
        '}\n',
        'gp_bagman g_items.c SetRespawn delay + timer',
    )
    text = replace_in_func(
        text,
        'qboolean Pickup_Cash (',
        '\telse\t// negative money is bagged money (used in Teamplay)\n'
        '\t{\n'
        '\t\tif (teamplay->value && (teamplay_mode == TM_GRABDALOOT))\n'
        '\t\t{\n'
        '\t\t\tif (other->client->pers.bagcash > MAX_BAGCASH_PLAYER)\n'
        '\t\t\t\tother->client->pers.bagcash = MAX_BAGCASH_PLAYER;\n'
        '\t\t}\n\n'
        '\t\tent->currentcash = -ent->currentcash;\n'
        '\t\tother->client->pers.bagcash += ent->currentcash;\n\n'
        '\t\tif (teamplay->value && (teamplay_mode == TM_GRABDALOOT))\n'
        '\t\t{\n'
        '\t\t\tif (other->client->pers.bagcash > MAX_BAGCASH_PLAYER)\n'
        '\t\t\t{\n'
        '\t\t\t\tedict_t *cash;\n\n'
        '\t\t\t\t// leave the left-over money here in a smaller bag\n'
        '\t\t\t\tif ((other->client->pers.bagcash - MAX_BAGCASH_PLAYER) > 100)\n'
        '\t\t\t\t\tcash = SpawnTheWeapon( other, "item_cashbaglarge" );\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\tcash = SpawnTheWeapon( other, "item_cashbagsmall" );\n\n'
        '\t\t\t\tcash->currentcash = -(other->client->pers.bagcash - MAX_BAGCASH_PLAYER);\n\n'
        '\t\t\t\tother->client->pers.bagcash = MAX_BAGCASH_PLAYER;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        '\telse\t// negative money is bagged money (used in Teamplay)\n'
        '\t{\n'
        '\t\tint src_team = ent->style;\n'
        '\t\tif (teamplay->value && (teamplay_mode == TM_GRABDALOOT))\n'
        '\t\t{\n'
        '\t\t\tif (other->client->pers.bagcash >= MAX_BAGCASH_PLAYER)\n'
        '\t\t\t\treturn false;\n'
        '\t\t}\n\n'
        '\t\tent->currentcash = -ent->currentcash;\n'
        '\t\tother->client->pers.bagcash += ent->currentcash;\n'
        '\t\tif (src_team == 1 || src_team == 2)\n'
        '\t\t\tother->client->kpx_bag_source_team = src_team;\n\n'
        '\t\tif (teamplay->value && (teamplay_mode == TM_GRABDALOOT))\n'
        '\t\t{\n'
        '\t\t\tif (other->client->pers.bagcash > MAX_BAGCASH_PLAYER)\n'
        '\t\t\t{\n'
        '\t\t\t\tedict_t *cash;\n'
        '\t\t\t\tint leftover = other->client->pers.bagcash - MAX_BAGCASH_PLAYER;\n\n'
        '\t\t\t\t// leave the left-over money here in a smaller bag\n'
        '\t\t\t\tcash = SpawnTheWeapon( other, KPX_CashItemName( leftover, true ) );\n'
        '\t\t\t\tcash->currentcash = -leftover;\n'
        '\t\t\t\tif ((src_team == 1 || src_team == 2) &&\n'
        '\t\t\t\t\t((bm_bag_return_near && bm_bag_return_near->value) || (bm_bag_return_auto && bm_bag_return_auto->value)))\n'
        '\t\t\t\t\tKPX_SetupStolenBag( cash, src_team );\n\n'
        '\t\t\t\tother->client->pers.bagcash = MAX_BAGCASH_PLAYER;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        'gp_bagman g_items.c Pickup_Cash models + stolen bag tracking',
    )
    text = replace_in_func(
        text,
        'qboolean Pickup_Pistol_Mods (edict_t *ent, edict_t *other)\n{',
        '\tif (ent->count == 1)\n'
        '\t{\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_ROF;\n'
        '\t\t//gi.dprintf ("Pistol Mod: Faster ROF\\n");\n'
        '\t}\n'
        '\telse if (ent->count == 2)\n'
        '\t{\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_RELOAD;\n'
        '\t\t//gi.dprintf ("Pistol Mod: Faster Reload\\n");\n'
        '\t}\n'
        '\telse if (ent->count == 3)\n'
        '\t{\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_DAMAGE;\n',
        '\tqboolean\tpersist_mod;\n\n'
        '\tpersist_mod = (deathmatch->value && sv_persist_pistol_mods && sv_persist_pistol_mods->value &&\n'
        '\t\t((int)(dmflags->value) & DF_WEAPONS_STAY) &&\n'
        '\t\t!(ent->spawnflags & (DROPPED_ITEM | DROPPED_PLAYER_ITEM))) ? true : false;\n\n'
        '\tif (ent->count == 1)\n'
        '\t{\n'
        '\t\tif (persist_mod && (other->client->pers.pistol_mods & WEAPON_MOD_ROF))\n'
        '\t\t\treturn false;\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_ROF;\n'
        '\t\t//gi.dprintf ("Pistol Mod: Faster ROF\\n");\n'
        '\t}\n'
        '\telse if (ent->count == 2)\n'
        '\t{\n'
        '\t\tif (persist_mod && (other->client->pers.pistol_mods & WEAPON_MOD_RELOAD))\n'
        '\t\t\treturn false;\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_RELOAD;\n'
        '\t\t//gi.dprintf ("Pistol Mod: Faster Reload\\n");\n'
        '\t}\n'
        '\telse if (ent->count == 3)\n'
        '\t{\n'
        '\t\tif (persist_mod && (other->client->pers.pistol_mods & WEAPON_MOD_DAMAGE))\n'
        '\t\t\treturn false;\n'
        '\t\tother->client->pers.pistol_mods |= WEAPON_MOD_DAMAGE;\n'
        '\t\tif (deathmatch->value && sv_magmod_drop_invuln && sv_magmod_drop_invuln->value)\n'
        '\t\t\tother->client->invincible_framenum = 0;\n',
        'gp_bagman g_items.c Pickup_Pistol_Mods magmod drop invuln + weapons stay',
    )
    text = replace_in_func(
        text,
        'qboolean Pickup_Pistol_Mods (edict_t *ent, edict_t *other)\n{',
        '\tif (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))\n'
        '\t\t\tSetRespawn (ent, 30);\n',
        '\tif (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))\n'
        '\t{\n'
        '\t\tif (persist_mod && ent->count <= 3)\n'
        '\t\t\tent->flags |= FL_RESPAWN;\n'
        '\t\telse\n'
        '\t\t\tSetRespawn (ent, 30);\n'
        '\t}\n',
        'gp_bagman g_items.c Pickup_Pistol_Mods weapons stay FL_RESPAWN',
    )
    text = replace_in_func(
        text,
        'static void drop_make_touchable (',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tent->nextthink = level.time + 30;\n'
        '\t\tent->think = G_FreeEdict;\n'
        '\t}\n',
        '\tif (deathmatch->value)\n'
        '\t{\n'
        '\t\tif (ent->currentcash < 0 && teamplay->value && teamplay_mode == TM_GRABDALOOT &&\n'
        '\t\t\t((bm_bag_return_near && bm_bag_return_near->value) || (bm_bag_return_auto && bm_bag_return_auto->value)))\n'
        '\t\t{\n'
        '\t\t\tKPX_SetupStolenBag (ent, ent->style);\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tent->nextthink = level.time + 30;\n'
        '\t\t\tent->think = G_FreeEdict;\n'
        '\t\t}\n'
        '\t}\n',
        'gp_bagman g_items.c drop_make_touchable preserve stolen bags',
    )
    return text


def gp_bagman_patch_gp_bagman_g_teamplay_c(text):
    if '/* KPX_GP_TEAMPLAY */' not in text:
        text = replace_in_func(
            text,
            'void safebag_touch(',
            '\t\t\tother->client->pers.currentcash = 0;\n'
            '\t\t\tother->client->pers.bagcash = 0;\n',
            '\t\t\tother->client->pers.currentcash = 0;\n'
            '\t\t\tother->client->pers.bagcash = 0;\n'
            '\t\t\tother->client->kpx_bag_source_team = 0;\n',
            'gp_bagman g_teamplay.c safebag_touch clear source team on deposit',
        )
        text = replace_in_func(
            text,
            'void safebag_touch(',
            '\t\t\t// let everyone know how much was stolen\n'
            '\t\t\tamount = precash - team_cash[self->style];\n',
            '\t\t\tother->client->kpx_bag_source_team = self->style;\n\n'
            '\t\t\t// let everyone know how much was stolen\n'
            '\t\t\tamount = precash - team_cash[self->style];\n',
            'gp_bagman g_teamplay.c safebag_touch record source team on steal',
        )
        text = replace_in_func(
            text,
            'void safebag_touch(',
            '\t\t\t// let everyone know how much was deposited\n'
            '\t\t\tamount = team_cash[self->style] - precash;\n'
            '\t\t\tgi.bprintf( PRINT_MEDIUM, "%s deposited $%i\\n", other->client->pers.netname, amount );\n',
            '\t\t\t// let everyone know how much was deposited\n'
            '\t\t\tamount = team_cash[self->style] - precash;\n'
            '\t\t\tgi.bprintf( PRINT_MEDIUM, "%s deposited $%i\\n", other->client->pers.netname, amount );\n'
            '\t\t\t{\n'
            '\t\t\t\tchar kpx_tot[32];\n'
            '\t\t\t\tint tot = team_cash[self->style];\n'
            '\t\t\t\tif (tot >= 1000)\n'
            '\t\t\t\t\tCom_sprintf (kpx_tot, sizeof(kpx_tot), "%i,%03i", tot / 1000, tot % 1000);\n'
            '\t\t\t\telse\n'
            '\t\t\t\t\tCom_sprintf (kpx_tot, sizeof(kpx_tot), "%i", tot);\n'
            '\t\t\t\tgi.centerprintf (other, "You deposited $%i\\n%s: $%s\\n", amount, team_names[self->style], kpx_tot);\n'
            '\t\t\t}\n',
            'gp_bagman g_teamplay.c safebag_touch deposit centerprintf',
        )
        bag_helpers = (
            '\n/* KPX_GP_TEAMPLAY */\n'
            'static void KPX_ReturnStolenBag (edict_t *bag, edict_t *safe)\n'
            '{\n'
            '\tint amount = -bag->currentcash;\n'
            '\tif (amount > 0 && (bag->style == 1 || bag->style == 2))\n'
            '\t{\n'
            '\t\tteam_cash[bag->style] += amount;\n'
            '\t\tlast_safe_deposit[bag->style] = level.time;\n'
            '\t\tif (safe)\n'
            '\t\t\tgi.positioned_sound (safe->s.origin, safe, CHAN_ITEM, gi.soundindex ("world/doors/dr1_end.wav"), 1, 1, 0);\n'
            '\t}\n'
            '\tG_FreeEdict (bag);\n'
            '}\n\n'
            'static void KPX_StolenBagThink (edict_t *self)\n'
            '{\n'
            '\tedict_t *safe = NULL;\n'
            '\tfloat dt, dist;\n'
            '\tvec3_t probe;\n'
            '\tint pc;\n'
            '\tqboolean in_hazard;\n'
            '\tif (!self->inuse)\n'
            '\t\treturn;\n'
            '\tif (self->currentcash >= 0)\n'
            '\t{\n'
            '\t\tG_FreeEdict (self);\n'
            '\t\treturn;\n'
            '\t}\n'
            '\tdt = self->count ? 0.5f : 0.2f;\n'
            '\tif (!self->count && level.time >= self->timestamp + 1.0f)\n'
            '\t{\n'
            '\t\tself->touch = Touch_Item;\n'
            '\t\tself->nav_data.flags |= ND_STATIC;\n'
            '\t\tself->count = 1;\n'
            '\t}\n'
            '\tif (self->style == 1 || self->style == 2)\n'
            '\t{\n'
            '\t\twhile ((safe = G_Find (safe, FOFS(classname), "dm_safebag")) != NULL)\n'
            '\t\t{\n'
            '\t\t\tif (safe->style == self->style)\n'
            '\t\t\t\tbreak;\n'
            '\t\t}\n'
            '\t}\n'
            '\tif (safe)\n'
            '\t{\n'
            '\t\tdist = VectorDistance (self->s.origin, safe->s.origin);\n'
            '\t\tif (bm_bag_return_auto && bm_bag_return_auto->value && dist <= 120.0f)\n'
            '\t\t{\n'
            '\t\t\tKPX_ReturnStolenBag (self, safe);\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t\tVectorCopy (self->s.origin, probe);\n'
            '\t\tprobe[2] -= 16.0f;\n'
            '\t\tpc = gi.pointcontents (self->s.origin) | gi.pointcontents (probe);\n'
            '\t\tin_hazard = (pc & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) != 0;\n'
            '\t\tif (bm_bag_return_near && bm_bag_return_near->value && (dist <= 400.0f || in_hazard))\n'
            '\t\t{\n'
            '\t\t\tself->delay += in_hazard ? (dt * 4.0f) : dt;\n'
            '\t\t\tif (self->delay >= 60.0f)\n'
            '\t\t\t{\n'
            '\t\t\t\tKPX_ReturnStolenBag (self, safe);\n'
            '\t\t\t\treturn;\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t}\n'
            '\tself->nextthink = level.time + (self->count ? 0.5f : 0.2f);\n'
            '}\n\n'
            'void KPX_SetupStolenBag (edict_t *bag, int src_team)\n'
            '{\n'
            '\tif (!bag)\n'
            '\t\treturn;\n'
            '\tif (src_team == 1 || src_team == 2)\n'
            '\t\tbag->style = src_team;\n'
            '\tbag->delay = 0.0f;\n'
            '\tbag->timestamp = level.time;\n'
            '\tbag->count = (bag->touch == Touch_Item) ? 1 : 0;\n'
            '\tbag->think = KPX_StolenBagThink;\n'
            '\tbag->nextthink = level.time + 0.2f;\n'
            '}\n'
        )
        text = text + bag_helpers
    if 'KPX_StockBal_Init' not in text:
        text = replace_once(
            text,
            '#include "g_local.h"\n',
            '#include "g_local.h"\n#include "kpx_balance.h"\n',
            'gp_bagman g_teamplay.c include kpx_balance.h',
        )
        text = replace_in_func(
            text,
            'void safebag_touch(',
            '\t\t\t// let everyone know how much was stolen\n'
            '\t\t\tamount = precash - team_cash[self->style];\n',
            '\t\t\t// let everyone know how much was stolen\n'
            '\t\t\tamount = precash - team_cash[self->style];\n'
            '\t\t\tKPX_StockBal_NoteCash (other, 0, amount);\n',
            'gp_bagman g_teamplay.c safebag_touch note stolen cash',
        )
        text = replace_in_func(
            text,
            'void safebag_touch(',
            '\t\t\t// let everyone know how much was deposited\n'
            '\t\t\tamount = team_cash[self->style] - precash;\n'
            '\t\t\tgi.bprintf( PRINT_MEDIUM, "%s deposited $%i\\n", other->client->pers.netname, amount );\n',
            '\t\t\t// let everyone know how much was deposited\n'
            '\t\t\tamount = team_cash[self->style] - precash;\n'
            '\t\t\tKPX_StockBal_NoteCash (other, amount, 0);\n'
            '\t\t\tgi.bprintf( PRINT_MEDIUM, "%s deposited $%i\\n", other->client->pers.netname, amount );\n',
            'gp_bagman g_teamplay.c safebag_touch note deposited cash',
        )
        text = replace_in_func(
            text,
            'void Teamplay_AutoJoinTeam(',
            '\t// count number of players on each team, assign the team with least players\n',
            '\tif (sv_auto_balance && sv_auto_balance->value)\n'
            '\t{\n'
            '\t\tself->client->pers.team = KPX_StockBal_PickJoinTeam (self);\n'
            '\t\tTeamplay_ValidateJoinTeam (self, self->client->pers.team);\n'
            '\t\treturn;\n'
            '\t}\n\n'
            '\t// count number of players on each team, assign the team with least players\n',
            'gp_bagman g_teamplay.c Teamplay_AutoJoinTeam balance tiebreaker',
        )
        bal_helpers = (
            '\nstatic kpx_bal_store_t s_stock_bal;\n'
            'static int s_stock_dep[KPX_BAL_MAX_SLOTS];\n'
            'static int s_stock_stole[KPX_BAL_MAX_SLOTS];\n'
            'static qboolean s_stock_recorded = false;\n\n'
            'void KPX_StockBal_Init (void)\n'
            '{\n'
            '\tcvar_t *gd = gi.cvar ("game", "", 0);\n'
            '\tcvar_t *wd = gi.cvar ("kp_writedir", "", 0);\n'
            '\tcvar_t *bd = gi.cvar ("basedir", "", 0);\n'
            '\tconst char *dir = (gd && gd->string && gd->string[0]) ? gd->string : "main";\n'
            '\tconst char *root = (wd && wd->string && wd->string[0]) ? wd->string\n'
            '\t\t: ((bd && bd->string && bd->string[0] && strcmp (bd->string, ".") != 0) ? bd->string : "");\n'
            '\tchar path[260];\n'
            '\tif (root[0])\n'
            '\t\tCom_sprintf (path, sizeof(path), "%s/%s/kpx_balance.dat", root, dir);\n'
            '\telse\n'
            '\t\tCom_sprintf (path, sizeof(path), "%s/kpx_balance.dat", dir);\n'
            '\tKPX_Bal_Init (&s_stock_bal, path);\n'
            '\tKPX_Bal_Load (&s_stock_bal, path);\n'
            '\tmemset (s_stock_dep, 0, sizeof(s_stock_dep));\n'
            '\tmemset (s_stock_stole, 0, sizeof(s_stock_stole));\n'
            '\ts_stock_recorded = false;\n'
            '}\n\n'
            'void KPX_StockBal_OnDisconnect (edict_t *ent)\n'
            '{\n'
            '\tint slot;\n'
            '\tif (!ent || !ent->client) return;\n'
            '\tslot = (int)(ent - g_edicts - 1);\n'
            '\tKPX_Bal_ResetSlot (&s_stock_bal, slot);\n'
            '\tif (slot >= 0 && slot < KPX_BAL_MAX_SLOTS) { s_stock_dep[slot] = 0; s_stock_stole[slot] = 0; }\n'
            '}\n\n'
            'void KPX_StockBal_NoteDeath (edict_t *ent)\n'
            '{\n'
            '\tint slot;\n'
            '\tif (!ent || !ent->client) return;\n'
            '\tslot = (int)(ent - g_edicts - 1);\n'
            '\tKPX_Bal_NoteDeath (&s_stock_bal, slot, ent->client->pers.netname);\n'
            '}\n\n'
            'void KPX_StockBal_NoteCash (edict_t *ent, int deposited, int stolen)\n'
            '{\n'
            '\tint slot;\n'
            '\tif (!ent || !ent->client) return;\n'
            '\tslot = (int)(ent - g_edicts - 1);\n'
            '\tif (slot >= 0 && slot < KPX_BAL_MAX_SLOTS)\n'
            '\t{\n'
            '\t\tif (deposited > 0) s_stock_dep[slot] += deposited;\n'
            '\t\tif (stolen > 0) s_stock_stole[slot] += stolen;\n'
            '\t}\n'
            '}\n\n'
            'void KPX_StockBal_OnMatchEnd (void)\n'
            '{\n'
            '\tint i, winner = 0, recorded = 0;\n'
            '\tif (!deathmatch->value || !teamplay->value || s_stock_recorded)\n'
            '\t\treturn;\n'
            '\tif (level.framenum < 150)\n'
            '\t\treturn;\n'
            '\tif (!s_stock_bal.loaded)\n'
            '\t\tKPX_StockBal_Init ();\n'
            '\tif (team_cash[1] > team_cash[2]) winner = 1;\n'
            '\telse if (team_cash[2] > team_cash[1]) winner = 2;\n'
            '\tfor (i = 0; i < (int)maxclients->value && i < KPX_BAL_MAX_SLOTS; i++)\n'
            '\t{\n'
            '\t\tedict_t *ent = g_edicts + 1 + i;\n'
            '\t\tint team, frags, deaths, dep, stole, won;\n'
            '\t\tfloat minutes, perf;\n'
            '\t\tif (!ent->inuse || !ent->client || !ent->client->pers.connected)\n'
            '\t\t\tcontinue;\n'
            '\t\tteam = ent->client->pers.team;\n'
            '\t\tif (team != 1 && team != 2)\n'
            '\t\t\tcontinue;\n'
            '\t\tfrags = ent->client->resp.score;\n'
            '\t\tdeaths = s_stock_bal.slots[i].deaths_accum;\n'
            '\t\tdep = s_stock_dep[i];\n'
            '\t\tstole = s_stock_stole[i];\n'
            '\t\tminutes = (float)(level.framenum - ent->client->resp.enterframe) / 600.0f;\n'
            '\t\tif (minutes < 0.5f && frags == 0 && deaths == 0 && dep == 0 && stole == 0)\n'
            '\t\t\tcontinue;\n'
            '\t\tif (minutes < 0.5f) minutes = 0.5f;\n'
            '\t\twon = (winner == 0) ? 0 : ((team == winner) ? 1 : -1);\n'
            '\t\tif ((int)teamplay->value == 1)\n'
            '\t\t\tperf = KPX_Bal_ComputePerfBagman (frags, deaths, dep, stole, minutes, won);\n'
            '\t\telse\n'
            '\t\t\tperf = KPX_Bal_ComputePerfTDM (frags, deaths, minutes, won);\n'
            '\t\tKPX_Bal_RecordPerformance (&s_stock_bal, i, ent->client->pers.netname, 0, perf, frags, deaths, dep + stole, won, 0);\n'
            '\t\trecorded++;\n'
            '\t}\n'
            '\ts_stock_recorded = true;\n'
            '\tif (recorded > 0)\n'
            '\t\tKPX_Bal_Save (&s_stock_bal);\n'
            '}\n\n'
            'void KPX_StockBal_BetweenMatches (void)\n'
            '{\n'
            '\tkpx_bal_player_t list[KPX_BAL_MAX_SLOTS];\n'
            '\tedict_t *ents[KPX_BAL_MAX_SLOTS];\n'
            '\tkpx_bal_result_t res;\n'
            '\tint i, n = 0, swaps;\n'
            '\ts_stock_recorded = false;\n'
            '\tfor (i = 0; i < KPX_BAL_MAX_SLOTS; i++) { s_stock_bal.slots[i].deaths_accum = 0; s_stock_dep[i] = 0; s_stock_stole[i] = 0; }\n'
            '\tif (!deathmatch->value || !teamplay->value || !sv_auto_balance || !sv_auto_balance->value)\n'
            '\t\treturn;\n'
            '\tif (!s_stock_bal.loaded)\n'
            '\t\tKPX_StockBal_Init ();\n'
            '\tfor (i = 0; i < (int)maxclients->value && n < KPX_BAL_MAX_SLOTS; i++)\n'
            '\t{\n'
            '\t\tedict_t *ent = g_edicts + 1 + i;\n'
            '\t\tif (!ent->inuse || !ent->client || !ent->client->pers.connected)\n'
            '\t\t\tcontinue;\n'
            '\t\tif (ent->client->pers.team != 1 && ent->client->pers.team != 2)\n'
            '\t\t\tcontinue;\n'
            '\t\tmemset (&list[n], 0, sizeof(list[n]));\n'
            '\t\tlist[n].slot = i;\n'
            '\t\tlist[n].name = ent->client->pers.netname;\n'
            '\t\tlist[n].team = ent->client->pers.team;\n'
            '\t\tlist[n].is_bot = KPX_Bal_IsBotName (ent->client->pers.netname);\n'
            '\t\tents[n] = ent;\n'
            '\t\tn++;\n'
            '\t}\n'
            '\tif (n < 2)\n'
            '\t\treturn;\n'
            '\tswaps = KPX_Bal_ComputeBalance (&s_stock_bal, list, n, &res);\n'
            '\tif (swaps <= 0)\n'
            '\t\treturn;\n'
            '\tfor (i = 0; i < n; i++)\n'
            '\t{\n'
            '\t\tif (!list[i].swapped)\n'
            '\t\t\tcontinue;\n'
            '\t\tents[i]->client->pers.team = list[i].team;\n'
            '\t\tClientUserinfoChanged (ents[i], ents[i]->client->pers.userinfo);\n'
            '\t\tgi.bprintf (PRINT_HIGH, "Auto-balance: moved %s to %s\\n", ents[i]->client->pers.netname, team_names[list[i].team]);\n'
            '\t}\n'
            '}\n\n'
            'int KPX_StockBal_PickJoinTeam (edict_t *self)\n'
            '{\n'
            '\tkpx_bal_player_t existing[KPX_BAL_MAX_SLOTS];\n'
            '\tint i, n = 0;\n'
            '\tif (!s_stock_bal.loaded)\n'
            '\t\tKPX_StockBal_Init ();\n'
            '\tfor (i = 1; i <= (int)maxclients->value && n < KPX_BAL_MAX_SLOTS; i++)\n'
            '\t{\n'
            '\t\tedict_t *ent = &g_edicts[i];\n'
            '\t\tif (!ent->inuse || !ent->client || ent == self)\n'
            '\t\t\tcontinue;\n'
            '\t\tif (ent->client->pers.team != 1 && ent->client->pers.team != 2)\n'
            '\t\t\tcontinue;\n'
            '\t\tmemset (&existing[n], 0, sizeof(existing[n]));\n'
            '\t\texisting[n].slot = i - 1;\n'
            '\t\texisting[n].name = ent->client->pers.netname;\n'
            '\t\texisting[n].team = ent->client->pers.team;\n'
            '\t\texisting[n].is_bot = KPX_Bal_IsBotName (ent->client->pers.netname);\n'
            '\t\tn++;\n'
            '\t}\n'
            '\treturn KPX_Bal_PickJoinTeam (&s_stock_bal, existing, n, self->client->pers.netname, KPX_Bal_IsBotName (self->client->pers.netname));\n'
            '}\n'
        )
        text = text + bal_helpers
    if '/* KPX_BANNER_SCALE_FIX */' not in text:
        text = replace_in_func(
            text,
            'void SP_dm_props_banner',
            '\t\tself->cast_info.scale *= 0.3;\n',
            '\t\t/* KPX_BANNER_SCALE_FIX: keep cast_info.scale at actual scale (dead 0.3x broke post-spawn scale hook) */\n',
            'gp_bagman g_teamplay.c SP_dm_props_banner remove dead 0.3x scale mutation',
        )
    return text


def gp_bagman_patch_gp_bagman_p_client_c(text):
    if '/* KPX_GP_BAGMAN_CLIENT */' in text:
        return text
    text = replace_in_func(
        text,
        'void player_die (',
        '\t\t\tif (self->client->pers.currentcash)\n'
        '\t\t\t{\n'
        '\t\t\t\tcash = SpawnTheWeapon( self, "item_cashroll" );\n'
        '\t\t\t\tcash->currentcash = self->client->pers.currentcash;\n'
        '\t\t\t\tself->client->pers.currentcash = 0;\n\n'
        '\t\t\t\tcash->velocity[0] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[1] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[2] = 0;\n\n'
        '\t\t\t\tVectorNormalize( cash->velocity );\n'
        '\t\t\t\tVectorScale( cash->velocity, 100, cash->velocity );\n'
        '\t\t\t\tcash->velocity[2] = 300;\n'
        '\t\t\t}\n\n'
        '\t\t\tif (self->client->pers.bagcash)\n'
        '\t\t\t{\n'
        '\t\t\t\tif (self->client->pers.bagcash > 100)\n'
        '\t\t\t\t\tcash = SpawnTheWeapon( self, "item_cashbaglarge" );\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\tcash = SpawnTheWeapon( self, "item_cashbagsmall" );\n\n'
        '\t\t\t\tcash->nextthink = level.time + 120;\n\n'
        '\t\t\t\tcash->currentcash = -self->client->pers.bagcash;\n'
        '\t\t\t\tself->client->pers.bagcash = 0;\n\n'
        '\t\t\t\tcash->velocity[0] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[1] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[2] = 0;\n\n'
        '\t\t\t\tVectorNormalize( cash->velocity );\n'
        '\t\t\t\tVectorScale( cash->velocity, 100, cash->velocity );\n'
        '\t\t\t\tcash->velocity[2] = 300;\n'
        '\t\t\t}\n'
        '\t\t}\n',
        '\t\t\t/* KPX_GP_BAGMAN_CLIENT */\n'
        '\t\t\tif (self->client->pers.currentcash)\n'
        '\t\t\t{\n'
        '\t\t\t\tcash = SpawnTheWeapon( self, KPX_CashItemName( self->client->pers.currentcash, false ) );\n'
        '\t\t\t\tcash->currentcash = self->client->pers.currentcash;\n'
        '\t\t\t\tself->client->pers.currentcash = 0;\n\n'
        '\t\t\t\tcash->velocity[0] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[1] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[2] = 0;\n\n'
        '\t\t\t\tVectorNormalize( cash->velocity );\n'
        '\t\t\t\tVectorScale( cash->velocity, 100, cash->velocity );\n'
        '\t\t\t\tcash->velocity[2] = 300;\n'
        '\t\t\t}\n\n'
        '\t\t\tif (self->client->pers.bagcash)\n'
        '\t\t\t{\n'
        '\t\t\t\tint src_team = self->client->kpx_bag_source_team;\n'
        '\t\t\t\tqboolean kpx_ret = (teamplay->value && teamplay_mode == TM_GRABDALOOT &&\n'
        '\t\t\t\t\t((bm_bag_return_near && bm_bag_return_near->value) || (bm_bag_return_auto && bm_bag_return_auto->value)));\n'
        '\t\t\t\tif (src_team != 1 && src_team != 2)\n'
        '\t\t\t\t\tsrc_team = (self->client->pers.team == 1) ? 2 : ((self->client->pers.team == 2) ? 1 : 0);\n'
        '\t\t\t\tcash = SpawnTheWeapon( self, KPX_CashItemName( self->client->pers.bagcash, true ) );\n'
        '\t\t\t\tcash->currentcash = -self->client->pers.bagcash;\n'
        '\t\t\t\tself->client->pers.bagcash = 0;\n'
        '\t\t\t\tself->client->kpx_bag_source_team = 0;\n'
        '\t\t\t\tif (kpx_ret)\n'
        '\t\t\t\t\tKPX_SetupStolenBag( cash, src_team );\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\tcash->nextthink = level.time + 120;\n\n'
        '\t\t\t\tcash->velocity[0] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[1] = crandom() * 100;\n'
        '\t\t\t\tcash->velocity[2] = 0;\n\n'
        '\t\t\t\tVectorNormalize( cash->velocity );\n'
        '\t\t\t\tVectorScale( cash->velocity, 100, cash->velocity );\n'
        '\t\t\t\tcash->velocity[2] = 300;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\telse if (deathmatch->value && self->client->pers.bagcash > 0 &&\n'
        '\t\t\tteamplay->value && teamplay_mode == TM_GRABDALOOT &&\n'
        '\t\t\t((bm_bag_return_near && bm_bag_return_near->value) || (bm_bag_return_auto && bm_bag_return_auto->value)))\n'
        '\t\t{\n'
        '\t\t\t/* Preserve stolen team cash on suicide/self-kill instead of destroying it */\n'
        '\t\t\tint src_team = self->client->kpx_bag_source_team;\n'
        '\t\t\tedict_t *cash;\n'
        '\t\t\tif (src_team != 1 && src_team != 2)\n'
        '\t\t\t\tsrc_team = (self->client->pers.team == 1) ? 2 : ((self->client->pers.team == 2) ? 1 : 0);\n'
        '\t\t\tcash = SpawnTheWeapon( self, KPX_CashItemName( self->client->pers.bagcash, true ) );\n'
        '\t\t\tcash->currentcash = -self->client->pers.bagcash;\n'
        '\t\t\tself->client->pers.bagcash = 0;\n'
        '\t\t\tself->client->kpx_bag_source_team = 0;\n'
        '\t\t\tKPX_SetupStolenBag( cash, src_team );\n'
        '\t\t\tVectorSet( cash->velocity, 0, 0, 150 );\n'
        '\t\t}\n',
        'gp_bagman p_client.c player_die cash models + stolen bag return',
    )
    return text


def gp_bagman_patch_gp_bagman_p_hud_c(text):
    if '/* KPX_GP_BMWIN */' in text:
        return text
    winner_fn = (
        '/* KPX_GP_BMWIN */\n'
        'static void KPX_SanitizeWireField (char *dst, size_t dst_sz, const char *src)\n'
        '{\n'
        '\tsize_t n = 0;\n'
        '\tif (!dst || !dst_sz)\n'
        '\t\treturn;\n'
        '\tif (src)\n'
        '\t{\n'
        '\t\twhile (*src && n + 1 < dst_sz)\n'
        '\t\t{\n'
        '\t\t\tunsigned char c = (unsigned char)*src++;\n'
        '\t\t\tif (c < 32 || c == \'|\' || c == \'"\' || c == \'\\\\\' || c == \';\')\n'
        '\t\t\t\tc = \' \';\n'
        '\t\t\tdst[n++] = (char)c;\n'
        '\t\t}\n'
        '\t}\n'
        '\tdst[n] = 0;\n'
        '\tif (!dst[0])\n'
        '\t\tstrcpy (dst, "None");\n'
        '}\n\n'
        'static void KPX_FormatDollars (int amount, char *out, size_t out_sz)\n'
        '{\n'
        '\tchar raw[32], buf[48];\n'
        '\tint len, i, j = 0, rem;\n'
        '\tif (!out || !out_sz)\n'
        '\t\treturn;\n'
        '\tif (amount < 0)\n'
        '\t\tamount = -amount;\n'
        '\tCom_sprintf (raw, sizeof(raw), "%i", amount);\n'
        '\tlen = (int)strlen (raw);\n'
        '\trem = len % 3;\n'
        '\tfor (i = 0; i < len && j + 2 < (int)sizeof(buf); i++)\n'
        '\t{\n'
        '\t\tif (i > 0 && ((i - rem) % 3 == 0))\n'
        '\t\t\tbuf[j++] = \',\';\n'
        '\t\tbuf[j++] = raw[i];\n'
        '\t}\n'
        '\tbuf[j] = 0;\n'
        '\tstrncpy (out, buf, out_sz - 1);\n'
        '\tout[out_sz - 1] = 0;\n'
        '}\n\n'
        'static void KPX_ComputeBagmanWinner (int *out_win, int *out_t1, int *out_t2, int *out_mvp_team, char *out_mvp, size_t mvp_sz, int *out_mvp_dep)\n'
        '{\n'
        '\tint i, t1, t2, win_team, best_idx = -1, best_dep = -1, best_score = -999999;\n'
        '\tt1 = team_cash[1];\n'
        '\tt2 = team_cash[2];\n'
        '\twin_team = (t1 > t2) ? 1 : ((t2 > t1) ? 2 : 0);\n'
        '\tfor (i = 0; i < game.maxclients; i++)\n'
        '\t{\n'
        '\t\tedict_t *cl_ent = g_edicts + 1 + i;\n'
        '\t\tgclient_t *cl;\n'
        '\t\tif (!cl_ent->inuse || !cl_ent->client)\n'
        '\t\t\tcontinue;\n'
        '\t\tcl = cl_ent->client;\n'
        '\t\tif (win_team ? (cl->pers.team != win_team) : (cl->pers.team != 1 && cl->pers.team != 2))\n'
        '\t\t\tcontinue;\n'
        '\t\tif (cl->resp.deposited <= 0 && cl->resp.score <= 0)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (cl->resp.deposited > best_dep || (cl->resp.deposited == best_dep && cl->resp.score > best_score))\n'
        '\t\t{\n'
        '\t\t\tbest_dep = cl->resp.deposited;\n'
        '\t\t\tbest_score = cl->resp.score;\n'
        '\t\t\tbest_idx = i;\n'
        '\t\t}\n'
        '\t}\n'
        '\t*out_win = win_team;\n'
        '\t*out_t1 = t1;\n'
        '\t*out_t2 = t2;\n'
        '\tif (best_idx >= 0)\n'
        '\t{\n'
        '\t\t*out_mvp_team = game.clients[best_idx].pers.team;\n'
        '\t\t*out_mvp_dep = best_dep;\n'
        '\t\tKPX_SanitizeWireField (out_mvp, mvp_sz, game.clients[best_idx].pers.netname);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\t*out_mvp_team = win_team;\n'
        '\t\t*out_mvp_dep = 0;\n'
        '\t\tKPX_SanitizeWireField (out_mvp, mvp_sz, "None");\n'
        '\t}\n'
        '}\n\n'
        'void KPX_EmitBagmanWinner (void)\n'
        '{\n'
        '\tint win_team, t1, t2, mvp_team, mvp_dep;\n'
        '\tchar mvp_name[48], team_str[48], cmd[256];\n'
        '\tif (!deathmatch->value || !teamplay->value || teamplay_mode != TM_GRABDALOOT)\n'
        '\t\treturn;\n'
        '\tKPX_ComputeBagmanWinner (&win_team, &t1, &t2, &mvp_team, mvp_name, sizeof(mvp_name), &mvp_dep);\n'
        '\tKPX_SanitizeWireField (team_str, sizeof(team_str), win_team ? team_names[win_team] : "TIE GAME");\n'
        '\tCom_sprintf (cmd, sizeof(cmd), "\\x7Fp bmwin %i %i %i %i %s|%s\\n", win_team, t1, t2, mvp_team, mvp_name, team_str);\n'
        '\tKPX_SetLastBmWin (cmd);\n'
        '\tKPX_SendPatchCmdAll (cmd);\n'
        '}\n\n'
        'void BeginIntermission (edict_t *targ)\n'
    )
    text = replace_once(
        text,
        'void BeginIntermission (edict_t *targ)\n',
        winner_fn,
        'gp_bagman p_hud.c KPX_EmitBagmanWinner def',
    )
    text = replace_in_func(
        text,
        'void BeginIntermission (',
        '\t\tMoveClientToIntermission (client);\n'
        '\t}\n',
        '\t\tMoveClientToIntermission (client);\n'
        '\t}\n\n'
        '\tKPX_EmitBagmanWinner ();\n',
        'gp_bagman p_hud.c BeginIntermission emit bmwin',
    )
    text = replace_in_func(
        text,
        'void GrabDaLootScoreboardMessage (',
        '\tif (!ent->client->showscores)\n'
        '\t\tgoto skipscores;\n',
        '\tif (!ent->client->showscores)\n'
        '\t\tgoto skipscores;\n\n'
        '\tif (level.intermissiontime > 0 && cl_bm_winner && cl_bm_winner->value)\n'
        '\t{\n'
        '\t\tqboolean kpx_cl = (kpx_active || ent->client->kpx_pnas ||\n'
        '\t\t\tInfo_ValueForKey (ent->client->pers.userinfo, "pnas")[0] ||\n'
        '\t\t\tInfo_ValueForKey (ent->client->pers.userinfo, "clzs")[0] ||\n'
        '\t\t\tInfo_ValueForKey (ent->client->pers.userinfo, "crdr")[0] ||\n'
        '\t\t\tstrstr (Info_ValueForKey (ent->client->pers.userinfo, "ver"), "p12") != NULL);\n'
        '\t\tyofs += 44;\n'
        '\t\tif (!kpx_cl)\n'
        '\t\t{\n'
        '\t\t\tint win_team, t1, t2, mvp_team, mvp_dep, diff;\n'
        '\t\t\tchar mvp_name[48], diff_str[32], hdr[128], sub[128];\n'
        '\t\t\tconst char *col;\n'
        '\t\t\tKPX_ComputeBagmanWinner (&win_team, &t1, &t2, &mvp_team, mvp_name, sizeof(mvp_name), &mvp_dep);\n'
        '\t\t\tcol = (win_team == 1) ? "933" : ((win_team == 2) ? "469" : "994");\n'
        '\t\t\tdiff = (t1 >= t2) ? (t1 - t2) : (t2 - t1);\n'
        '\t\t\tif (win_team)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_FormatDollars (diff, diff_str, sizeof(diff_str));\n'
        '\t\t\t\tCom_sprintf (hdr, sizeof(hdr), "%s win! (+$%s)", team_names[win_team], diff_str);\n'
        '\t\t\t}\n'
        '\t\t\telse\n'
        '\t\t\t\tCom_sprintf (hdr, sizeof(hdr), "Tie game!");\n'
        '\t\t\tif (mvp_name[0] && Q_stricmp (mvp_name, "None") != 0)\n'
        '\t\t\t\tCom_sprintf (sub, sizeof(sub), "%s\'s house", mvp_name);\n'
        '\t\t\telse\n'
        '\t\t\t\tCom_sprintf (sub, sizeof(sub), "No one\'s home");\n'
        '\t\t\tCom_sprintf (entry, sizeof(entry),\n'
        '\t\t\t\t"xm %i yt 24 dmstr %s \\"%s\\" xm %i yt 44 dmstr %s \\"%s\\" ",\n'
        '\t\t\t\t-5 * (int)strlen(hdr), col, hdr,\n'
        '\t\t\t\t-5 * (int)strlen(sub), col, sub);\n'
        '\t\t\tj = (int)strlen(entry);\n'
        '\t\t\tif (stringlength + j < max_layout)\n'
        '\t\t\t{\n'
        '\t\t\t\tstrcpy (string + stringlength, entry);\n'
        '\t\t\t\tstringlength += j;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        'gp_bagman p_hud.c GrabDaLootScoreboardMessage fallback banner',
    )
    return text


def gp_bagman_patch_gp_bagman_g_cmds_c(text):
    if '/* KPX_GP_ACTIVATE */' in text:
        return text
    text = replace_in_func(
        text,
        'void Cmd_Activate_f (',
        '\t\twhile (trav = findradius( trav, ent->s.origin, 80 ))\n',
        '\t\t/* KPX_GP_ACTIVATE */\n'
        '\t\twhile (trav = findradius( trav, ent->s.origin, (sv_activate_range && sv_activate_range->value) ? 56.0f : 80.0f ))\n',
        'gp_bagman g_cmds.c corpse loot activate range',
    )
    # Direct eye ray check BEFORE findradius so large func_door/func_button brushes whose bbox center is >56u away
    # still activate cleanly when the player stands within 1m (56u from eye == 40u reach from bbox face).
    text = replace_in_func(
        text,
        'void Cmd_Activate_f (',
        '\t\ttarget = NULL;\n'
        '\t\ttoptarget = NULL;\n'
        '\t\ttopdistance = 10000;\n'
        '\t\tdirecttarget = 0;\n\n'
        '\t\twhile (((target = findradius(target, ent->s.origin, (sv_activate_range && sv_activate_range->value) ? 56.0f : (float)(DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0))))) || toptarget) && !directtarget)\n',
        '\t\ttarget = NULL;\n'
        '\t\ttoptarget = NULL;\n'
        '\t\ttopdistance = 10000;\n'
        '\t\tdirecttarget = 0;\n\n'
        '\t\tif (sv_activate_range && sv_activate_range->value)\n'
        '\t\t{\n'
        '\t\t\tVectorCopy (ent->s.origin, neworigin);\n'
        '\t\t\tneworigin[2] += ent->viewheight;\n'
        '\t\t\tAngleVectors (ent->client->ps.viewangles, dir, NULL, NULL);\n'
        '\t\t\tVectorMA (neworigin, 56.0f, dir, dest);\n'
        '\t\t\ttrace = gi.trace (neworigin, vec3_origin, vec3_origin, dest, ent, MASK_SOLID);\n'
        '\t\t\tif (trace.ent && trace.ent != world && (trace.ent->activate_flags & ACTIVATE_GENERAL) &&\n'
        '\t\t\t\t(!trace.ent->targetname || trace.ent->key == -1))\n'
        '\t\t\t{\n'
        '\t\t\t\tdirecttarget = 1;\n'
        '\t\t\t\tif ((trace.ent->classname && (!strcmp (trace.ent->classname, "func_door") || !strcmp (trace.ent->classname, "func_door_rotating"))) &&\n'
        '\t\t\t\t\ttrace.ent->team && trace.ent->teammaster)\n'
        '\t\t\t\t\ttoptarget = trace.ent->teammaster;\n'
        '\t\t\t\telse\n'
        '\t\t\t\t\ttoptarget = trace.ent;\n'
        '\t\t\t\tgoto startyourtriggers;\n'
        '\t\t\t}\n'
        '\t\t\telse if (trace.ent && trace.ent->classname && !strcmp (trace.ent->classname, "func_lift"))\n'
        '\t\t\t{\n'
        '\t\t\t\tedict_t *targetL = NULL;\n'
        '\t\t\t\twhile ((targetL = findradius (targetL, trace.endpos, 16)) != NULL)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tif (!(targetL->activate_flags & ACTIVATE_GENERAL))\n'
        '\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\tif (targetL->targetname && targetL->key != -1)\n'
        '\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\tif (targetL->classname && !strcmp (targetL->classname, "func_button"))\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\ttoptarget = targetL;\n'
        '\t\t\t\t\t\tgoto startyourtriggers;\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n\n'
        '\t\twhile (((target = findradius(target, ent->s.origin, (sv_activate_range && sv_activate_range->value) ? 56.0f : (float)(DREWACTIVATEDISTANCE * (1 + (deathmatch->value != 0))))) || toptarget) && !directtarget)\n',
        'gp_bagman g_cmds.c direct ray activate check',
    )
    return text


def gp_bagman_patch_gp_bagman_g_spawn_c(text):
    if '/* KPX_GP_SCALE */' in text:
        return text
    text = replace_once_loose(
        text,
        '\t\t\tSpawnItem (ent, item);\n'
        '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
        '\t\t\t\tent->solid != SOLID_BSP && (ent->s.modelindex || ent->s.num_parts))\n',
        '\t\t\tSpawnItem (ent, item);\n'
        '\t\t\t/* KPX_GP_SCALE */\n'
        '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
        '\t\t\t\tent->solid != SOLID_BSP && ent->item)\n',
        'gp_bagman g_spawn.c item scale before droptofloor',
    )
    text = replace_once_loose(
        text,
        '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
        '\t\t\t\tent->solid != SOLID_BSP && (ent->s.modelindex || ent->s.num_parts) &&\n'
        '\t\t\t\t!(ent->svflags & SVF_MONSTER) && !ent->client && Q_strncasecmp (ent->classname, "cast_", 5))\n'
        '\t\t\t{\n'
        '\t\t\t\tfloat eff_s = ent->cast_info.scale;\n'
        '\t\t\t\tfloat s_delta = eff_s - 1.0f;\n'
        '\t\t\t\tent->s.scale = s_delta;\n'
        '\t\t\t\tent->s.renderfx2 |= KPX_RF2_SCALE_NO_ZOFF;\n'
        '\t\t\t\tif (ent->solid == SOLID_BBOX)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tVectorScale (ent->mins, eff_s, ent->mins);\n'
        '\t\t\t\t\tVectorScale (ent->maxs, eff_s, ent->maxs);\n'
        '\t\t\t\t\tgi.linkentity (ent);\n'
        '\t\t\t\t}\n'
        '\t\t\t\tif (s_delta > 1.0f || s_delta < -0.99f)\n'
        '\t\t\t\t\tKPX_RecordEntityScale (ent, s_delta);\n'
        '\t\t\t}\n',
        '\t\t\tif (g_entity_scale && g_entity_scale->value && ent->inuse && ent->cast_info.scale > 0.0f &&\n'
        '\t\t\t\tent->solid != SOLID_BSP && (ent->s.modelindex || ent->s.num_parts || ent->item))\n'
        '\t\t\t{\n'
        '\t\t\t\tfloat eff_s = ent->cast_info.scale;\n'
        '\t\t\t\tfloat s_delta = eff_s - 1.0f;\n'
        '\t\t\t\tqboolean is_actor = ((ent->svflags & SVF_MONSTER) != 0 || ent->client != NULL || !Q_strncasecmp (ent->classname, "cast_", 5));\n'
        '\t\t\t\tqboolean is_banner = (ent->classname != NULL && !Q_stricmp (ent->classname, "dm_props_banner"));\n'
        '\t\t\t\tif (!is_actor && !is_banner)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->s.scale = s_delta;\n'
        '\t\t\t\t\tent->s.renderfx2 |= KPX_RF2_SCALE_NO_ZOFF;\n'
        '\t\t\t\t\tif (ent->solid == SOLID_BBOX)\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tVectorScale (ent->mins, eff_s, ent->mins);\n'
        '\t\t\t\t\t\tVectorScale (ent->maxs, eff_s, ent->maxs);\n'
        '\t\t\t\t\t\tgi.linkentity (ent);\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t}\n'
        '\t\t\t\tif (ent->s.scale > 1.0f || ent->s.scale < -0.99f)\n'
        '\t\t\t\t\tKPX_RecordEntityScale (ent, ent->s.scale);\n'
        '\t\t\t}\n',
        'gp_bagman g_spawn.c spawn scale actors + items',
    )
    return text


def gp_bagman_patch_gp_bagman_g_target_c(text):
    if '/* KPX_GP_TARGET */' in text:
        return text
    text = replace_once(
        text,
        '\t\t\tif (!(g_unrestricted_keys && g_unrestricted_keys->value) && self->fxdensity > 100)\n'
        '\t\t\t\tself->fxdensity = 100;\n',
        '\t\t\t/* KPX_GP_TARGET */\n'
        '\t\t\tif (!(g_unrestricted_keys && g_unrestricted_keys->value) && self->fxdensity > 100)\n'
        '\t\t\t\tself->fxdensity = 100;\n'
        '\t\t\telse if (self->fxdensity > 255)\n'
        '\t\t\t\tself->fxdensity = 255;\n',
        'gp_bagman g_target.c fxdensity byte bound',
    )
    return text


def gp_bagman_patch_gp_bagman_g_joe_misc_c(text):
    if '/* KPX_GP_JOE_MISC */' in text:
        return text
    text = replace_exact(
        text,
        '\telse if (self->fxdensity > 1000)\n'
        '\t\tself->fxdensity = 1000;\t\n',
        '\telse if (!(g_unrestricted_keys && g_unrestricted_keys->value) && self->fxdensity > 1000)\n'
        '\t\tself->fxdensity = 1000;\t/* KPX_GP_JOE_MISC */\n'
        '\telse if (self->fxdensity > 32000)\n'
        '\t\tself->fxdensity = 32000;\n',
        2,
        'gp_bagman g_joe_misc.c weather fxdensity unrestricted',
    )
    return text


def gp_bagman_patch_gp_bagman_g_func_c(text):
    if '/* KPX_GP_FUNC */' in text:
        return text
    text = replace_exact(
        text,
        '\tif (VectorDistance( self->absmin, self->absmax) > 200)\n'
        '\t\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, 1, 0, MOD_CRUSH);\n',
        '\tif (VectorDistance( self->absmin, self->absmax) > 200 &&\n'
        '\t\t(!(g_unrestricted_keys && g_unrestricted_keys->value) || self->dmg > 0))\n'
        '\t\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, 1, 0, MOD_CRUSH); /* KPX_GP_FUNC */\n',
        5,
        'gp_bagman g_func.c blocked non-negative dmg (indent 1)',
    )
    text = replace_once(
        text,
        '\t\tif (VectorDistance( self->absmin, self->absmax) > 200)\n'
        '\t\t\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, 1, 0, MOD_CRUSH);\n',
        '\t\tif (VectorDistance( self->absmin, self->absmax) > 200 &&\n'
        '\t\t\t(!(g_unrestricted_keys && g_unrestricted_keys->value) || self->dmg > 0))\n'
        '\t\t\tT_Damage (other, self, self, vec3_origin, other->s.origin, vec3_origin, self->dmg, 1, 0, MOD_CRUSH);\n',
        'gp_bagman g_func.c door_blocked non-negative dmg',
    )
    return text


GP_BAGMAN_PATCHERS = {
    'g_combat.c': gp_bagman_patch_gp_bagman_g_combat_c,
    'g_items.c': gp_bagman_patch_gp_bagman_g_items_c,
    'g_teamplay.c': gp_bagman_patch_gp_bagman_g_teamplay_c,
    'p_client.c': gp_bagman_patch_gp_bagman_p_client_c,
    'p_hud.c': gp_bagman_patch_gp_bagman_p_hud_c,
    'g_cmds.c': gp_bagman_patch_gp_bagman_g_cmds_c,
    'g_spawn.c': gp_bagman_patch_gp_bagman_g_spawn_c,
    'g_target.c': gp_bagman_patch_gp_bagman_g_target_c,
    'g_joe_misc.c': gp_bagman_patch_gp_bagman_g_joe_misc_c,
    'g_func.c': gp_bagman_patch_gp_bagman_g_func_c,
}

# <<< GP_SECTION_BAGMAN

def gp_doors_patch_g_cmds_c(text):
    if 'KPX_IsDoorEntity' in text:
        return text
    if '#include "g_func.h"' not in text:
        text = replace_once(
            text,
            '#include "g_local.h"\n',
            '#include "g_local.h"\n#include "g_func.h"\n',
            'gp_doors g_cmds.c include g_func.h',
        )
    text = replace_once(
        text,
        'void Cmd_Activate_f (edict_t *ent)\n',
        'static qboolean KPX_IsClosedBidirRotatingDoor (edict_t *target)\n'
        '{\n'
        '\tedict_t\t*master;\n'
        '\tif (!target || !target->inuse || !target->classname)\n'
        '\t\treturn false;\n'
        '\tif (strcmp (target->classname, "func_door_rotating") != 0)\n'
        '\t\treturn false;\n'
        '\tmaster = ((target->flags & FL_TEAMSLAVE) && target->teammaster) ? target->teammaster : target;\n'
        '\tif (!master || !master->inuse)\n'
        '\t\treturn false;\n'
        '\tif (master->style != 0)\n'
        '\t\treturn false;\n'
        '\tif (master->spawnflags & DOOR_START_OPEN)\n'
        '\t\treturn false;\n'
        '\tif (master->key != 0)\n'
        '\t\treturn false;\n'
        '\tif (master->moveinfo.state != STATE_BOTTOM)\n'
        '\t\treturn false;\n'
        '\treturn true;\n'
        '}\n\n'
        'static qboolean KPX_IsDoorEntity (edict_t *target)\n'
        '{\n'
        '\tif (!target || !target->inuse || !target->classname)\n'
        '\t\treturn false;\n'
        '\treturn (strcmp (target->classname, "func_door") == 0\n'
        '\t\t|| strcmp (target->classname, "func_door_rotating") == 0);\n'
        '}\n\n'
        'void KPX_ClearDoorHold (edict_t *ent)\n'
        '{\n'
        '\tif (!ent || !ent->client)\n'
        '\t\treturn;\n'
        '\tent->client->kpx_door_hold_ent = NULL;\n'
        '\tent->client->kpx_door_hold_start = 0.0f;\n'
        '\tent->client->kpx_activate_held = false;\n'
        '}\n\n'
        'void KPX_UpdateDoorHold (edict_t *ent)\n'
        '{\n'
        '\t(void)ent;\n'
        '}\n\n'
        'void Cmd_Activate_f (edict_t *ent)\n',
        'gp_doors g_cmds.c helpers',
    )
    text = replace_once(
        text,
        '\t\t\t// we have a valid one so lets flag it\n'
        '\t\t\ttarget->activate_flags |= ACTIVATE_AND_OPEN;\n'
        '\t\t\tbreak;\n',
        '\t\t\t// we have a valid one so lets flag it\n'
        '\t\t\tif (KPX_IsDoorEntity (target))\n'
        '\t\t\t{\n'
        '\t\t\t\tedict_t *master = ((target->flags & FL_TEAMSLAVE) && target->teammaster) ? target->teammaster : target;\n'
        '\t\t\t\tmaster->activate_flags &= ~(ACTIVATE_PULL_OPEN | ACTIVATE_STEALTH_OPEN);\n'
        '\t\t\t\tif (sv_pull_doors && sv_pull_doors->value\n'
        '\t\t\t\t\t&& KPX_IsClosedBidirRotatingDoor (master)\n'
        '\t\t\t\t\t&& ent->client->kpx_last_forwardmove < 0)\n'
        '\t\t\t\t\tmaster->activate_flags |= ACTIVATE_PULL_OPEN;\n'
        '\t\t\t\tif (sv_stealth_doors && sv_stealth_doors->value)\n'
        '\t\t\t\t\tmaster->activate_flags |= ACTIVATE_STEALTH_OPEN;\n'
        '\t\t\t\tmaster->activate_flags |= ACTIVATE_AND_OPEN;\n'
        '\t\t\t\ttarget = master;\n'
        '\t\t\t\tbreak;\n'
        '\t\t\t}\n'
        '\t\t\ttarget->activate_flags |= ACTIVATE_AND_OPEN;\n'
        '\t\t\tbreak;\n',
        'gp_doors g_cmds.c Cmd_Activate_f',
    )
    text = replace_once(
        text,
        '\telse if (Q_stricmp (cmd, "+activate") == 0)\n'
        '\t\tCmd_Activate_f (ent);\n',
        '\telse if (Q_stricmp (cmd, "+activate") == 0)\n'
        '\t{\n'
        '\t\tif (ent->client && !ent->deadflag && ent->health > 0 && !ent->client->kpx_seen_btn_activate)\n'
        '\t\t\tent->client->kpx_activate_held = true;\n'
        '\t\tCmd_Activate_f (ent);\n'
        '\t}\n'
        '\telse if (Q_stricmp (cmd, "-activate") == 0)\n'
        '\t{\n'
        '\t\tif (ent->client)\n'
        '\t\t\tent->client->kpx_activate_held = false;\n'
        '\t\treturn;\n'
        '\t}\n',
        'gp_doors g_cmds.c +/-activate',
    )
    return text


def gp_doors_patch_p_client_c(text):
    if 'KPX_DoorNoteClientThink' in text:
        return text
    text = replace_once(
        text,
        '\tself->s.sound = 0;\n\tself->client->weapon_sound = 0;\n',
        '\tself->s.sound = 0;\n\tself->client->weapon_sound = 0;\n\tKPX_ClearDoorHold (self);\n\tKPX_DoorClearOpener (self);\n',
        'gp_doors p_client.c player_die',
    )
    text = replace_once(
        text,
        '\tclient->oldbuttons = client->buttons;\n'
        '\tclient->buttons = ucmd->buttons;\n'
        '\tclient->latched_buttons |= client->buttons & ~client->oldbuttons;\n',
        '\tclient->oldbuttons = client->buttons;\n'
        '\tclient->buttons = ucmd->buttons;\n'
        '\tclient->latched_buttons |= client->buttons & ~client->oldbuttons;\n'
        '\tclient->kpx_last_forwardmove = ucmd->forwardmove;\n'
        '\tif (client->buttons & BUTTON_ACTIVATE)\n'
        '\t{\n'
        '\t\tclient->kpx_seen_btn_activate = true;\n'
        '\t\tclient->kpx_activate_held = false;\n'
        '\t}\n'
        '\tKPX_DoorNoteClientThink (ent);\n'
        '\tKPX_UpdateDoorHold (ent);\n',
        'gp_doors p_client.c ClientThink',
    )
    text = replace_once(
        text,
        '\tThink_FlashLight (ent);\n\n\tif (ent->deadflag)\n',
        '\tKPX_UpdateDoorHold (ent);\n\tThink_FlashLight (ent);\n\n\tif (ent->deadflag)\n',
        'gp_doors p_client.c ClientBeginServerFrame',
    )
    return text


def gp_doors_patch_g_func_c(text):
    if 'KPX_DoorStealthThink' in text:
        return text
    stealth_helpers = (
        'void door_go_down (edict_t *self);\n'
        'void door_hit_top (edict_t *self);\n'
        'void door_hit_bottom (edict_t *self);\n\n'
        '#define KPX_MAX_DOOR_MODS 64\n'
        'typedef struct {\n'
        '\tedict_t *door;\n'
        '\tqboolean active, stealth, suppress_end, going_up, is_rot, is_bidir, seen_hold, pull_recheck, pulled, swing_through, swing_through_pulled;\n'
        '\tedict_t *opener;\n'
        '\tfloat start_time, total_dist, normal_speed, normal_accel, normal_decel;\n'
        '\tint sound_start, sound_middle;\n'
        '\tvec3_t away_angles, toward_angles;\n'
        '} kpx_door_mod_t;\n'
        'static kpx_door_mod_t kpx_door_mods[KPX_MAX_DOOR_MODS];\n\n'
        'static qboolean KPX_ClientHoldingActivate (edict_t *ent)\n'
        '{\n'
        '\tif (!ent || !ent->inuse || !ent->client || ent->health <= 0 || ent->deadflag) return false;\n'
        '\treturn ((ent->client->buttons & BUTTON_ACTIVATE) || ent->client->kpx_activate_held) ? true : false;\n'
        '}\n'
        'static edict_t *KPX_DoorMaster (edict_t *door)\n'
        '{\n'
        '\tif (!door) return NULL;\n'
        '\treturn ((door->flags & FL_TEAMSLAVE) && door->teammaster) ? door->teammaster : door;\n'
        '}\n'
        'static void KPX_RotateByAngles (const vec3_t in, const vec3_t angles, vec3_t out)\n'
        '{\n'
        '\tvec3_t neg, fwd, rt, up;\n'
        '\tVectorSubtract (vec3_origin, angles, neg);\n'
        '\tAngleVectors (neg, fwd, rt, up);\n'
        '\tout[0] = DotProduct (in, fwd); out[1] = -DotProduct (in, rt); out[2] = DotProduct (in, up);\n'
        '}\n'
        'static void KPX_RotDoorClosedLever (const edict_t *door, vec3_t r_out)\n'
        '{\n'
        '\tVectorAdd (door->mins, door->maxs, r_out);\n'
        '\tVectorScale (r_out, 0.5f, r_out);\n'
        '\tif (VectorLength (r_out) < 1.0f) {\n'
        '\t\tvec3_t center; VectorAdd (door->absmin, door->absmax, center); VectorScale (center, 0.5f, center); VectorSubtract (center, door->s.origin, r_out);\n'
        '\t}\n'
        '}\n'
        'static qboolean KPX_RotDoorSwingUnit (const edict_t *door, const vec3_t target_end, vec3_t swing_out)\n'
        '{\n'
        '\tvec3_t r, delta, small_d, r1; float dlen, slen;\n'
        '\tKPX_RotDoorClosedLever (door, r);\n'
        '\tif (VectorLength (r) < 1.0f) { VectorClear (swing_out); return false; }\n'
        '\tVectorSubtract (target_end, door->moveinfo.start_angles, delta);\n'
        '\tdlen = VectorLength (delta);\n'
        '\tif (dlen < 1.0f) { VectorClear (swing_out); return false; }\n'
        '\tVectorScale (delta, 5.0f / dlen, small_d);\n'
        '\tKPX_RotateByAngles (r, small_d, r1);\n'
        '\tVectorSubtract (r1, r, swing_out);\n'
        '\tslen = VectorNormalize (swing_out);\n'
        '\treturn (slen >= 0.001f) ? true : false;\n'
        '}\n'
        'static void KPX_ReflectAnglesAroundStart (const vec3_t start_ang, const vec3_t end_ang, vec3_t out)\n'
        '{\n'
        '\tout[0] = 2.0f * start_ang[0] - end_ang[0];\n'
        '\tout[1] = 2.0f * start_ang[1] - end_ang[1];\n'
        '\tout[2] = 2.0f * start_ang[2] - end_ang[2];\n'
        '}\n'
        'static void KPX_RotDoorComputeAwayAngles (const edict_t *door, const edict_t *activator, vec3_t out_away)\n'
        '{\n'
        '\tvec3_t r, closed_center, to_door, swing_v; float away_dot;\n'
        '\tVectorCopy (door->moveinfo.end_angles, out_away);\n'
        '\tif (!activator || !KPX_RotDoorSwingUnit (door, out_away, swing_v)) return;\n'
        '\tKPX_RotDoorClosedLever (door, r);\n'
        '\tVectorAdd (door->s.origin, r, closed_center);\n'
        '\tVectorSubtract (closed_center, activator->s.origin, to_door);\n'
        '\taway_dot = DotProduct (swing_v, to_door);\n'
        '\tif (fabs (away_dot) < 2.0f && activator->client) { vec3_t fwd; AngleVectors (activator->client->v_angle, fwd, NULL, NULL); away_dot = DotProduct (swing_v, fwd); }\n'
        '\tif (away_dot < 0.0f) KPX_ReflectAnglesAroundStart (door->moveinfo.start_angles, out_away, out_away);\n'
        '}\n'
        'static kpx_door_mod_t *KPX_DoorFindMod (edict_t *door)\n'
        '{\n'
        '\tint i;\n'
        '\tif (!door) return NULL;\n'
        '\tfor (i = 0; i < KPX_MAX_DOOR_MODS; i++) {\n'
        '\t\tkpx_door_mod_t *m = &kpx_door_mods[i];\n'
        '\t\tif (!m->active) continue;\n'
        '\t\tif (!m->door || !m->door->inuse || level.time < m->start_time - 0.5f) { memset (m, 0, sizeof(*m)); continue; }\n'
        '\t\tif (m->door == door) return m;\n'
        '\t}\n'
        '\treturn NULL;\n'
        '}\n'
        'static kpx_door_mod_t *KPX_DoorAllocMod (edict_t *door)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorFindMod (door);\n'
        '\tint i;\n'
        '\tif (m) return m;\n'
        '\tfor (i = 0; i < KPX_MAX_DOOR_MODS; i++) {\n'
        '\t\tif (!kpx_door_mods[i].active) {\n'
        '\t\t\tmemset (&kpx_door_mods[i], 0, sizeof(kpx_door_mods[i]));\n'
        '\t\t\tkpx_door_mods[i].door = door;\n'
        '\t\t\tkpx_door_mods[i].active = true;\n'
        '\t\t\treturn &kpx_door_mods[i];\n'
        '\t\t}\n'
        '\t}\n'
        '\treturn NULL;\n'
        '}\n'
        'static void KPX_DoorRestoreSpeed (edict_t *door)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorFindMod (door);\n'
        '\tif (!m) return;\n'
        '\tif (m->normal_speed > 0.0f) {\n'
        '\t\tdoor->moveinfo.speed = m->normal_speed;\n'
        '\t\tdoor->moveinfo.accel = m->normal_accel;\n'
        '\t\tdoor->moveinfo.decel = m->normal_decel;\n'
        '\t}\n'
        '\tmemset (m, 0, sizeof(*m));\n'
        '}\n'
        'static qboolean KPX_DoorConsumeSuppressEnd (edict_t *door)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorFindMod (door);\n'
        '\tqboolean suppress = false;\n'
        '\tif (!m) return false;\n'
        '\tsuppress = m->suppress_end;\n'
        '\tif (m->normal_speed > 0.0f) {\n'
        '\t\tdoor->moveinfo.speed = m->normal_speed;\n'
        '\t\tdoor->moveinfo.accel = m->normal_accel;\n'
        '\t\tdoor->moveinfo.decel = m->normal_decel;\n'
        '\t}\n'
        '\tmemset (m, 0, sizeof(*m));\n'
        '\treturn suppress;\n'
        '}\n'
        'static void KPX_DoorEmitOffsetSound (edict_t *door, int sound_idx, int offset_ms)\n'
        '{\n'
        '\tint i;\n'
        '\tvec3_t center;\n'
        '\tchar pkt[96];\n'
        '\tif (!door || sound_idx <= 0) return;\n'
        '\tif (offset_ms < 25) { gi.sound (door, CHAN_NO_PHS_ADD + CHAN_VOICE, sound_idx, 1, ATTN_STATIC, 0); return; }\n'
        '\tVectorAdd (door->absmin, door->absmax, center);\n'
        '\tVectorScale (center, 0.5f, center);\n'
        '\tCom_sprintf (pkt, sizeof(pkt), "\\x7fp sndofs %d %d %d 1.0 3.0 %d\\n", (int)(door - g_edicts), CHAN_VOICE, sound_idx, offset_ms);\n'
        '\tfor (i = 1; i <= (int)maxclients->value; i++) {\n'
        '\t\tedict_t *cl = &g_edicts[i];\n'
        '\t\tif (!cl->inuse || !cl->client || !cl->client->pers.connected) continue;\n'
        '\t\tif (!cl->client->kpx_client && deathmatch->value) continue;\n'
        '\t\tif (!gi.inPHS (center, cl->s.origin)) continue;\n'
        '\t\tgi.WriteByte (svc_stufftext);\n'
        '\t\tgi.WriteString (pkt);\n'
        '\t\tgi.unicast (cl, false);\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorStealthThink (edict_t *self);\n'
        'static void KPX_DoorStealthDone (edict_t *self);\n'
        'static void KPX_DoorUpdateModSounds (edict_t *ent, kpx_door_mod_t *m)\n'
        '{\n'
        '\tif (!ent || !m) return;\n'
        '\tif (m->going_up) { m->sound_start = ent->moveinfo.sound_start; m->sound_middle = ent->moveinfo.sound_middle; }\n'
        '\telse { m->sound_start = ent->moveinfo.sound_start2 ? ent->moveinfo.sound_start2 : ent->moveinfo.sound_start; m->sound_middle = ent->moveinfo.sound_middle2 ? ent->moveinfo.sound_middle2 : ent->moveinfo.sound_middle; }\n'
        '}\n'
        'static float KPX_DoorProgressFrac (edict_t *door, const kpx_door_mod_t *m)\n'
        '{\n'
        '\tvec3_t delta; float rem, frac;\n'
        '\tif (!door || !m || m->total_dist <= 0.01f) return 1.0f;\n'
        '\tif (m->is_rot) { vec_t *goal = m->going_up ? door->moveinfo.end_angles : door->moveinfo.start_angles; VectorSubtract (goal, door->s.angles, delta); }\n'
        '\telse { vec_t *goal = m->going_up ? door->moveinfo.end_origin : door->moveinfo.start_origin; VectorSubtract (goal, door->s.origin, delta); }\n'
        '\trem = VectorLength (delta); frac = 1.0f - rem / m->total_dist;\n'
        '\tif (frac < 0.0f) frac = 0.0f; else if (frac > 1.0f) frac = 1.0f;\n'
        '\treturn frac;\n'
        '}\n'
        'static void KPX_DoorSetStealthVelocity (edict_t *ent, kpx_door_mod_t *m)\n'
        '{\n'
        '\tvec3_t delta; float rem, stealth_spd;\n'
        '\tif (m->is_rot) { vec_t *goal = m->going_up ? ent->moveinfo.end_angles : ent->moveinfo.start_angles; VectorSubtract (goal, ent->s.angles, delta); }\n'
        '\telse { vec_t *goal = m->going_up ? ent->moveinfo.end_origin : ent->moveinfo.start_origin; VectorSubtract (goal, ent->s.origin, delta); }\n'
        '\trem = VectorLength (delta); stealth_spd = m->normal_speed * 0.25f; if (stealth_spd < 1.0f) stealth_spd = 1.0f;\n'
        '\tif (rem <= stealth_spd * FRAMETIME * 1.05f) {\n'
        '\t\tif (m->is_rot) VectorScale (delta, 1.0f / FRAMETIME, ent->avelocity); else VectorScale (delta, 1.0f / FRAMETIME, ent->velocity);\n'
        '\t\tent->think = KPX_DoorStealthDone; ent->nextthink = level.time + FRAMETIME;\n'
        '\t} else {\n'
        '\t\tif (m->is_rot) VectorScale (delta, stealth_spd / rem, ent->avelocity); else VectorScale (delta, stealth_spd / rem, ent->velocity);\n'
        '\t\tent->think = KPX_DoorStealthThink; ent->nextthink = level.time + FRAMETIME;\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorStealthDone (edict_t *self)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorFindMod (self);\n'
        '\tqboolean still_held = (m && m->stealth) ? KPX_ClientHoldingActivate (m->opener) : false;\n'
        '\tif (m && m->stealth && m->is_rot && m->is_bidir && !m->going_up && m->swing_through && still_held\n'
        '\t\t&& (sv_stealth_doors && sv_stealth_doors->value) && (sv_pull_doors && sv_pull_doors->value)) {\n'
        '\t\tqboolean target_pull = m->swing_through_pulled; vec3_t span;\n'
        '\t\tVectorCopy (self->moveinfo.start_angles, self->s.angles); gi.linkentity (self);\n'
        '\t\tm->going_up = true; m->pulled = target_pull; m->pull_recheck = false; m->swing_through = false; m->suppress_end = true;\n'
        '\t\tself->moveinfo.state = STATE_UP; self->moveinfo.endfunc = door_hit_top;\n'
        '\t\tif (target_pull) { VectorCopy (m->toward_angles, self->moveinfo.end_angles); self->activate_flags |= ACTIVATE_PULLED_THIS_SWING; }\n'
        '\t\telse { VectorCopy (m->away_angles, self->moveinfo.end_angles); self->activate_flags &= ~ACTIVATE_PULLED_THIS_SWING; }\n'
        '\t\tVectorSubtract (self->moveinfo.end_angles, self->moveinfo.start_angles, span); m->total_dist = VectorLength (span);\n'
        '\t\tKPX_DoorUpdateModSounds (self, m); KPX_DoorSetStealthVelocity (self, m); return;\n'
        '\t}\n'
        '\tif (m && m->stealth && !still_held && (m->seen_hold || level.time >= m->start_time + 0.12f)) m->suppress_end = false;\n'
        '\tif (m && m->is_rot) { vec_t *goal = m->going_up ? self->moveinfo.end_angles : self->moveinfo.start_angles; VectorCopy (goal, self->s.angles); VectorClear (self->avelocity); gi.linkentity (self); }\n'
        '\telse if (m) { vec_t *goal = m->going_up ? self->moveinfo.end_origin : self->moveinfo.start_origin; VectorCopy (goal, self->s.origin); VectorClear (self->velocity); gi.linkentity (self); }\n'
        '\telse VectorClear (self->velocity);\n'
        '\tif (self->moveinfo.endfunc) self->moveinfo.endfunc (self);\n'
        '}\n'
        'static void KPX_DoorReleaseStealth (edict_t *master)\n'
        '{\n'
        '\tkpx_door_mod_t *mm;\n'
        '\tedict_t *ent;\n'
        '\tint sound_start = 0, sound_middle = 0, offset_ms = 0;\n'
        '\tif (!master) return;\n'
        '\tmm = KPX_DoorFindMod (master);\n'
        '\tif (mm) {\n'
        '\t\tfloat master_frac = KPX_DoorProgressFrac (master, mm);\n'
        '\t\tfloat normal_dur = (mm->normal_speed > 0.01f) ? (mm->total_dist / mm->normal_speed) : 0.0f;\n'
        '\t\toffset_ms = (int)(master_frac * normal_dur * 1000.0f + 0.5f);\n'
        '\t\tsound_start = mm->sound_start;\n'
        '\t\tsound_middle = mm->sound_middle;\n'
        '\t}\n'
        '\tfor (ent = master; ent; ent = ent->teamchain) {\n'
        '\t\tkpx_door_mod_t *m = KPX_DoorFindMod (ent);\n'
        '\t\tqboolean is_rot, going_up;\n'
        '\t\tif (!m || !m->stealth) continue;\n'
        '\t\tis_rot = m->is_rot; going_up = m->going_up;\n'
        '\t\tif (m->normal_speed > 0.0f) {\n'
        '\t\t\tent->moveinfo.speed = m->normal_speed;\n'
        '\t\t\tent->moveinfo.accel = m->normal_accel;\n'
        '\t\t\tent->moveinfo.decel = m->normal_decel;\n'
        '\t\t}\n'
        '\t\tmemset (m, 0, sizeof(*m));\n'
        '\t\tif (is_rot) { ent->moveinfo.endfunc = going_up ? door_hit_top : door_hit_bottom; AngleMove_Begin (ent); }\n'
        '\t\telse { vec3_t dest; vec_t *goal = going_up ? ent->moveinfo.end_origin : ent->moveinfo.start_origin; VectorCopy (goal, dest); Move_Calc (ent, dest, going_up ? door_hit_top : door_hit_bottom); }\n'
        '\t}\n'
        '\tif (!(master->flags & FL_TEAMSLAVE)) {\n'
        '\t\tmaster->s.sound = sound_middle;\n'
        '\t\tif (sound_start > 0) KPX_DoorEmitOffsetSound (master, sound_start, offset_ms);\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorApplyTeamDirection (edict_t *master, qboolean want_pull)\n'
        '{\n'
        '\tedict_t *ent;\n'
        '\tif (want_pull && (!sv_pull_doors || !sv_pull_doors->value)) return;\n'
        '\tfor (ent = master; ent; ent = ent->teamchain) {\n'
        '\t\tkpx_door_mod_t *m = KPX_DoorFindMod (ent); vec3_t span;\n'
        '\t\tif (!m || !m->is_rot || !m->is_bidir) continue;\n'
        '\t\tm->pulled = want_pull; m->pull_recheck = false; m->swing_through = false; m->going_up = true;\n'
        '\t\tent->moveinfo.state = STATE_UP; ent->moveinfo.endfunc = door_hit_top;\n'
        '\t\tif (want_pull) { VectorCopy (m->toward_angles, ent->moveinfo.end_angles); ent->activate_flags |= ACTIVATE_PULLED_THIS_SWING; }\n'
        '\t\telse { VectorCopy (m->away_angles, ent->moveinfo.end_angles); ent->activate_flags &= ~ACTIVATE_PULLED_THIS_SWING; }\n'
        '\t\tVectorSubtract (ent->moveinfo.end_angles, ent->moveinfo.start_angles, span); m->total_dist = VectorLength (span);\n'
        '\t\tKPX_DoorUpdateModSounds (ent, m);\n'
        '\t\tif (m->stealth) KPX_DoorSetStealthVelocity (ent, m);\n'
        '\t\telse if (ent->avelocity[0] || ent->avelocity[1] || ent->avelocity[2]) AngleMove_Begin (ent);\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorReverseTeamToClose (edict_t *master, qboolean swing_through, qboolean target_pull)\n'
        '{\n'
        '\tedict_t *ent;\n'
        '\tfor (ent = master; ent; ent = ent->teamchain) {\n'
        '\t\tkpx_door_mod_t *m = KPX_DoorFindMod (ent);\n'
        '\t\tif (!m || !m->stealth || !m->is_rot || !m->is_bidir) continue;\n'
        '\t\tm->going_up = false; m->pull_recheck = false; m->swing_through = swing_through; m->swing_through_pulled = target_pull;\n'
        '\t\tent->moveinfo.state = STATE_DOWN; ent->moveinfo.endfunc = door_hit_bottom;\n'
        '\t\tKPX_DoorUpdateModSounds (ent, m); KPX_DoorSetStealthVelocity (ent, m);\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorStealthCheckReverse (edict_t *master)\n'
        '{\n'
        '\tkpx_door_mod_t *mm; int fm; qboolean want_pull;\n'
        '\tif (!master || !sv_pull_doors || !sv_pull_doors->value) return;\n'
        '\tmm = KPX_DoorFindMod (master);\n'
        '\tif (!mm || !mm->active || !mm->stealth || !mm->is_rot || !mm->is_bidir) return;\n'
        '\tif (!mm->opener || !KPX_ClientHoldingActivate (mm->opener)) return;\n'
        '\tfm = mm->opener->client->kpx_last_forwardmove; if (fm == 0) return;\n'
        '\twant_pull = (fm < 0) ? true : false;\n'
        '\tif (mm->going_up) {\n'
        '\t\tif (want_pull != mm->pulled) {\n'
        '\t\t\tvec3_t cur_ofs; VectorSubtract (master->s.angles, master->moveinfo.start_angles, cur_ofs);\n'
        '\t\t\tif (VectorLength (cur_ofs) <= 1.0f) KPX_DoorApplyTeamDirection (master, want_pull);\n'
        '\t\t\telse KPX_DoorReverseTeamToClose (master, true, want_pull);\n'
        '\t\t}\n'
        '\t} else {\n'
        '\t\tif (want_pull == mm->pulled) KPX_DoorApplyTeamDirection (master, want_pull);\n'
        '\t\telse if (!mm->swing_through || mm->swing_through_pulled != want_pull) {\n'
        '\t\t\tedict_t *ent;\n'
        '\t\t\tfor (ent = master; ent; ent = ent->teamchain) {\n'
        '\t\t\t\tkpx_door_mod_t *m = KPX_DoorFindMod (ent);\n'
        '\t\t\t\tif (!m || !m->stealth || !m->is_rot || !m->is_bidir) continue;\n'
        '\t\t\t\tm->swing_through = true; m->swing_through_pulled = want_pull;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '}\n'
        'static void KPX_DoorStealthThink (edict_t *self)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorFindMod (self);\n'
        '\tedict_t *master; qboolean still_held, should_release;\n'
        '\tif (!m || !m->stealth) return;\n'
        '\tmaster = KPX_DoorMaster (self);\n'
        '\tif (!sv_stealth_doors || !sv_stealth_doors->value) { KPX_DoorReleaseStealth (master); return; }\n'
        '\tstill_held = KPX_ClientHoldingActivate (m->opener);\n'
        '\tif (still_held) { edict_t *e; for (e = master; e; e = e->teamchain) { kpx_door_mod_t *em = KPX_DoorFindMod (e); if (em && em->stealth) em->seen_hold = true; } }\n'
        '\tif (m->pull_recheck && m->going_up && level.time <= m->start_time + 0.12f && KPX_DoorProgressFrac (self, m) < 0.05f\n'
        '\t\t&& (sv_pull_doors && sv_pull_doors->value) && m->opener && m->opener->inuse && m->opener->client && m->opener->client->kpx_last_forwardmove < 0)\n'
        '\t\tKPX_DoorApplyTeamDirection (master, true);\n'
        '\telse if (still_held && self == master)\n'
        '\t\tKPX_DoorStealthCheckReverse (master);\n'
        '\tm = KPX_DoorFindMod (self); if (!m || !m->stealth) return;\n'
        '\tshould_release = (!still_held && (m->seen_hold || level.time >= m->start_time + 0.12f));\n'
        '\tif (should_release) { KPX_DoorReleaseStealth (master); return; }\n'
        '\tKPX_DoorSetStealthVelocity (self, m);\n'
        '}\n'
        'static void KPX_DoorStartStealth (edict_t *self, edict_t *opener, qboolean is_rot, qboolean going_up, int sound_start, int sound_middle, qboolean is_bidir, qboolean pulled, const vec3_t away_angles, const vec3_t toward_angles)\n'
        '{\n'
        '\tkpx_door_mod_t *m = KPX_DoorAllocMod (self);\n'
        '\tvec3_t delta, span; float rem, total_dist;\n'
        '\tif (is_rot) { vec_t *goal = going_up ? self->moveinfo.end_angles : self->moveinfo.start_angles; VectorSubtract (goal, self->s.angles, delta); VectorSubtract (self->moveinfo.end_angles, self->moveinfo.start_angles, span); }\n'
        '\telse { vec_t *goal = going_up ? self->moveinfo.end_origin : self->moveinfo.start_origin; VectorSubtract (goal, self->s.origin, delta); VectorSubtract (self->moveinfo.end_origin, self->moveinfo.start_origin, span); }\n'
        '\trem = VectorLength (delta); total_dist = VectorLength (span); if (total_dist < 0.01f) total_dist = rem;\n'
        '\tif (!m || rem < 0.01f || (!is_rot && self->moveinfo.speed >= 500.0f)) {\n'
        '\t\tif (m) memset (m, 0, sizeof(*m));\n'
        '\t\tif (is_rot) AngleMove_Calc (self, going_up ? door_hit_top : door_hit_bottom);\n'
        '\t\telse Move_Calc (self, going_up ? self->moveinfo.end_origin : self->moveinfo.start_origin, going_up ? door_hit_top : door_hit_bottom);\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tm->stealth = true; m->suppress_end = true; m->going_up = going_up; m->is_rot = is_rot; m->is_bidir = is_bidir; m->pulled = pulled;\n'
        '\tm->swing_through = false; m->swing_through_pulled = false;\n'
        '\tm->opener = opener; m->start_time = level.time; m->seen_hold = KPX_ClientHoldingActivate (opener);\n'
        '\tm->pull_recheck = (sv_pull_doors && sv_pull_doors->value && is_rot && is_bidir && going_up && !pulled) ? true : false;\n'
        '\tm->total_dist = total_dist; m->normal_speed = self->moveinfo.speed; m->normal_accel = self->moveinfo.accel; m->normal_decel = self->moveinfo.decel;\n'
        '\tm->sound_start = sound_start; m->sound_middle = sound_middle;\n'
        '\tif (is_bidir && away_angles && toward_angles) { VectorCopy (away_angles, m->away_angles); VectorCopy (toward_angles, m->toward_angles); }\n'
        '\tself->moveinfo.endfunc = going_up ? door_hit_top : door_hit_bottom;\n'
        '\tif (level.current_entity == ((self->flags & FL_TEAMSLAVE) ? self->teammaster : self))\n'
        '\t\tKPX_DoorSetStealthVelocity (self, m);\n'
        '\telse {\n'
        '\t\tif (is_rot) VectorClear (self->avelocity); else VectorClear (self->velocity);\n'
        '\t\tself->think = KPX_DoorStealthThink; self->nextthink = level.time + FRAMETIME;\n'
        '\t}\n'
        '}\n'
        'void KPX_DoorNoteClientThink (edict_t *ent)\n'
        '{\n'
        '\tint i; qboolean holding;\n'
        '\tif (!ent || !ent->client) return;\n'
        '\tholding = KPX_ClientHoldingActivate (ent);\n'
        '\tfor (i = 0; i < KPX_MAX_DOOR_MODS; i++) {\n'
        '\t\tkpx_door_mod_t *m = &kpx_door_mods[i]; edict_t *master;\n'
        '\t\tif (!m->active || !m->stealth || m->opener != ent) continue;\n'
        '\t\tif (!m->door || !m->door->inuse) { memset (m, 0, sizeof(*m)); continue; }\n'
        '\t\tmaster = KPX_DoorMaster (m->door);\n'
        '\t\tif (m->door != master && KPX_DoorFindMod (master)) continue;\n'
        '\t\tif (!sv_stealth_doors || !sv_stealth_doors->value) { KPX_DoorReleaseStealth (master); continue; }\n'
        '\t\tif (holding) {\n'
        '\t\t\tedict_t *e; for (e = master; e; e = e->teamchain) { kpx_door_mod_t *em = KPX_DoorFindMod (e); if (em && em->stealth) em->seen_hold = true; }\n'
        '\t\t\tif (m->pull_recheck && m->going_up && level.time <= m->start_time + 0.12f && KPX_DoorProgressFrac (master, m) < 0.05f\n'
        '\t\t\t\t&& (sv_pull_doors && sv_pull_doors->value) && ent->client->kpx_last_forwardmove < 0)\n'
        '\t\t\t\tKPX_DoorApplyTeamDirection (master, true);\n'
        '\t\t\telse KPX_DoorStealthCheckReverse (master);\n'
        '\t\t} else if (m->seen_hold || level.time >= m->start_time + 0.12f) {\n'
        '\t\t\tif (m->pull_recheck && m->going_up && level.time <= m->start_time + 0.12f && KPX_DoorProgressFrac (master, m) < 0.05f\n'
        '\t\t\t\t&& (sv_pull_doors && sv_pull_doors->value) && ent->client->kpx_last_forwardmove < 0)\n'
        '\t\t\t\tKPX_DoorApplyTeamDirection (master, true);\n'
        '\t\t\tKPX_DoorReleaseStealth (master);\n'
        '\t\t}\n'
        '\t}\n'
        '}\n'
        'void KPX_DoorClearOpener (edict_t *ent)\n'
        '{\n'
        '\tint i;\n'
        '\tif (!ent) return;\n'
        '\tfor (i = 0; i < KPX_MAX_DOOR_MODS; i++) {\n'
        '\t\tkpx_door_mod_t *m = &kpx_door_mods[i];\n'
        '\t\tif (m->active && m->stealth && m->opener == ent) { m->opener = NULL; m->seen_hold = true; }\n'
        '\t}\n'
        '}\n'
    )
    text = replace_once(
        text,
        'void door_go_down (edict_t *self);\n\n'
        '// JOSEPH 7-OCT-98\n'
        'void door_hit_top (edict_t *self)\n'
        '{\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (self->moveinfo.sound_end)\n'
        '\t\t\t// Open end\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end, 1, ATTN_STATIC, 0);\n'
        '\t\tself->s.sound = 0;\n'
        '\t}\n',
        stealth_helpers + '\n// JOSEPH 7-OCT-98\n'
        'void door_hit_top (edict_t *self)\n'
        '{\n'
        '\tqboolean suppress_end = KPX_DoorConsumeSuppressEnd (self);\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (!suppress_end && self->moveinfo.sound_end)\n'
        '\t\t\t// Open end\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end, 1, ATTN_STATIC, 0);\n'
        '\t\tself->s.sound = 0;\n'
        '\t}\n',
        'gp_doors g_func.c door_hit_top',
    )
    text = replace_once(
        text,
        'void door_hit_bottom (edict_t *self)\n'
        '{\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (self->moveinfo.sound_end2)\n'
        '\t\t\t// Close end\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end2, 1, ATTN_STATIC, 0);\n'
        '\t\telse if (self->moveinfo.sound_end)\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end, 1, ATTN_STATIC, 0);\t\t\n'
        '\t\tself->s.sound = 0;\n'
        '\t}\n'
        '\tself->moveinfo.state = STATE_BOTTOM;\n'
        '\tdoor_use_areaportals (self, false);\n'
        '}\n',
        'void door_hit_bottom (edict_t *self)\n'
        '{\n'
        '\tqboolean suppress_end = KPX_DoorConsumeSuppressEnd (self);\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (!suppress_end)\n'
        '\t\t{\n'
        '\t\t\tif (self->moveinfo.sound_end2)\n'
        '\t\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end2, 1, ATTN_STATIC, 0);\n'
        '\t\t\telse if (self->moveinfo.sound_end)\n'
        '\t\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_end, 1, ATTN_STATIC, 0);\n'
        '\t\t}\n'
        '\t\tself->s.sound = 0;\n'
        '\t}\n'
        '\tself->moveinfo.state = STATE_BOTTOM;\n'
        '\tself->activate_flags &= ~(ACTIVATE_PULL_OPEN | ACTIVATE_PULLED_THIS_SWING | ACTIVATE_STEALTH_OPEN);\n'
        '\tdoor_use_areaportals (self, false);\n'
        '}\n',
        'gp_doors g_func.c door_hit_bottom',
    )
    text = replace_once(
        text,
        'void door_go_down (edict_t *self)\n'
        '{\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (self->moveinfo.sound_start2)\n'
        '\t\t\t// Close start\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_start2, 1, ATTN_STATIC, 0);\n'
        '\t\telse if (self->moveinfo.sound_start)\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_start, 1, ATTN_STATIC, 0); \n'
        '\t\tif (self->moveinfo.sound_middle2)\n'
        '\t\t\tself->s.sound = self->moveinfo.sound_middle2;\n'
        '\t\telse\n'
        '\t\t\tself->s.sound = self->moveinfo.sound_middle;\n'
        '\t}\n'
        '\tif (self->max_health)\n'
        '\t{\n'
        '\t\tself->takedamage = DAMAGE_YES;\n'
        '\t\tself->health = self->max_health;\n'
        '\t}\n'
        '\t\n'
        '\tself->moveinfo.state = STATE_DOWN;\n'
        '\tif (strcmp(self->classname, "func_door") == 0)\n'
        '\t\tMove_Calc (self, self->moveinfo.start_origin, door_hit_bottom);\n'
        '\telse if (strcmp(self->classname, "func_door_rotating") == 0)\n'
        '\t\tAngleMove_Calc (self, door_hit_bottom);\n',
        'void door_go_down (edict_t *self)\n'
        '{\n'
        '\tqboolean stealth = false;\n'
        '\tqboolean is_door = (strcmp (self->classname, "func_door") == 0);\n'
        '\tqboolean is_rot = (strcmp (self->classname, "func_door_rotating") == 0);\n'
        '\tint snd_start = self->moveinfo.sound_start2 ? self->moveinfo.sound_start2 : self->moveinfo.sound_start;\n'
        '\tint snd_mid = self->moveinfo.sound_middle2 ? self->moveinfo.sound_middle2 : self->moveinfo.sound_middle;\n'
        '\tKPX_DoorRestoreSpeed (self);\n'
        '\tif ((self->activate_flags & ACTIVATE_STEALTH_OPEN) && (sv_stealth_doors && sv_stealth_doors->value)\n'
        '\t\t&& (is_door || is_rot) && self->target_ent && self->target_ent->client)\n'
        '\t\tstealth = true;\n'
        '\tself->activate_flags &= ~ACTIVATE_STEALTH_OPEN;\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (!stealth) {\n'
        '\t\t\tif (snd_start) gi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, snd_start, 1, ATTN_STATIC, 0);\n'
        '\t\t\tself->s.sound = snd_mid;\n'
        '\t\t} else {\n'
        '\t\t\tself->s.sound = 0;\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (self->max_health)\n'
        '\t{\n'
        '\t\tself->takedamage = DAMAGE_YES;\n'
        '\t\tself->health = self->max_health;\n'
        '\t}\n'
        '\tself->moveinfo.state = STATE_DOWN;\n'
        '\tif (stealth) {\n'
        '\t\tqboolean is_bidir = (is_rot && self->style == 0 && !(self->spawnflags & DOOR_START_OPEN)) ? true : false;\n'
        '\t\tqboolean cur_pulled = false;\n'
        '\t\tvec3_t away_ang, tow_ang;\n'
        '\t\tVectorClear (away_ang); VectorClear (tow_ang);\n'
        '\t\tif (is_bidir && self->target_ent) {\n'
        '\t\t\tvec3_t cur_ofs, away_ofs;\n'
        '\t\t\tKPX_RotDoorComputeAwayAngles (self, self->target_ent, away_ang);\n'
        '\t\t\tKPX_ReflectAnglesAroundStart (self->moveinfo.start_angles, away_ang, tow_ang);\n'
        '\t\t\tVectorSubtract (self->s.angles, self->moveinfo.start_angles, cur_ofs);\n'
        '\t\t\tVectorSubtract (away_ang, self->moveinfo.start_angles, away_ofs);\n'
        '\t\t\tcur_pulled = (DotProduct (cur_ofs, away_ofs) < 0.0f) ? true : false;\n'
        '\t\t}\n'
        '\t\tKPX_DoorStartStealth (self, self->target_ent, is_rot, false, snd_start, snd_mid, is_bidir, cur_pulled, away_ang, tow_ang);\n'
        '\t}\n'
        '\telse if (is_door)\n'
        '\t\tMove_Calc (self, self->moveinfo.start_origin, door_hit_bottom);\n'
        '\telse if (is_rot)\n'
        '\t\tAngleMove_Calc (self, door_hit_bottom);\n',
        'gp_doors g_func.c door_go_down',
    )
    text = replace_once(
        text,
        'void door_go_up (edict_t *self, edict_t *activator)\n'
        '{\n'
        ' \tif (self->moveinfo.state == STATE_UP)\n'
        '\t\treturn;\t\t// already going up\n\n'
        '\tif (self->moveinfo.state == STATE_TOP)\n'
        '\t{\t// reset top wait time\n'
        '\t\tif (self->moveinfo.wait >= 0)\n'
        '\t\t\tself->nextthink = level.time + self->moveinfo.wait;\n'
        '\t\treturn;\n'
        '\t}\n'
        '\t\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (self->moveinfo.sound_start)\n'
        '\t\t\t// Open start\n'
        '\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_start, 1, ATTN_STATIC, 0);\n'
        '\t\tself->s.sound = self->moveinfo.sound_middle;\n'
        '\t}\n'
        '\tself->moveinfo.state = STATE_UP;\n'
        '\tif (strcmp(self->classname, "func_door") == 0)\n'
        '\t\tMove_Calc (self, self->moveinfo.end_origin, door_hit_top);\n'
        '\telse if (strcmp(self->classname, "func_door_rotating") == 0)\n',
        'void door_go_up (edict_t *self, edict_t *activator)\n'
        '{\n'
        '\tqboolean stealth = false;\n'
        '\tqboolean is_door = (strcmp (self->classname, "func_door") == 0);\n'
        '\tqboolean is_rot = (strcmp (self->classname, "func_door_rotating") == 0);\n'
        ' \tif (self->moveinfo.state == STATE_UP)\n'
        '\t\treturn;\t\t// already going up\n\n'
        '\tif (self->moveinfo.state == STATE_TOP)\n'
        '\t{\t// reset top wait time\n'
        '\t\tif (self->moveinfo.wait >= 0)\n'
        '\t\t\tself->nextthink = level.time + self->moveinfo.wait;\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tKPX_DoorRestoreSpeed (self);\n'
        '\tif ((self->activate_flags & ACTIVATE_STEALTH_OPEN) && (sv_stealth_doors && sv_stealth_doors->value)\n'
        '\t\t&& (is_door || is_rot) && activator && activator->client)\n'
        '\t\tstealth = true;\n'
        '\tself->activate_flags &= ~ACTIVATE_STEALTH_OPEN;\n'
        '\tif (!(self->flags & FL_TEAMSLAVE))\n'
        '\t{\n'
        '\t\tif (!stealth) {\n'
        '\t\t\tif (self->moveinfo.sound_start)\n'
        '\t\t\t\tgi.sound (self, CHAN_NO_PHS_ADD+CHAN_VOICE, self->moveinfo.sound_start, 1, ATTN_STATIC, 0);\n'
        '\t\t\tself->s.sound = self->moveinfo.sound_middle;\n'
        '\t\t} else {\n'
        '\t\t\tself->s.sound = 0;\n'
        '\t\t}\n'
        '\t}\n'
        '\tself->moveinfo.state = STATE_UP;\n'
        '\tif (is_door)\n'
        '\t{\n'
        '\t\tif (stealth) KPX_DoorStartStealth (self, activator, false, true, self->moveinfo.sound_start, self->moveinfo.sound_middle, false, false, NULL, NULL);\n'
        '\t\telse Move_Calc (self, self->moveinfo.end_origin, door_hit_top);\n'
        '\t}\n'
        '\telse if (is_rot)\n',
        'gp_doors g_func.c door_go_up head',
    )
    text = replace_once(
        text,
        '\t\t\t\t// move it back\n'
        '\t\t\t\tVectorClear (self->s.angles);\n'
        '\t\t\t\tgi.linkentity(self);\n'
        '\t\t\t}\n'
        '\t\t}\n\n'
        '\t\tAngleMove_Calc (self, door_hit_top);\n',
        '\t\t\t\t// move it back\n'
        '\t\t\t\tVectorClear (self->s.angles);\n'
        '\t\t\t\tgi.linkentity(self);\n'
        '\t\t\t}\n'
        '\t\t}\n\n'
        '\t\t{\n'
        '\t\t\tqboolean is_bidir = (self->style == 0 && !(self->spawnflags & DOOR_START_OPEN)) ? true : false;\n'
        '\t\t\tqboolean pulled = false;\n'
        '\t\t\tvec3_t away_ang, tow_ang;\n'
        '\t\t\tedict_t *ref_ent = activator ? activator : self->target_ent;\n'
        '\t\t\tVectorClear (away_ang); VectorClear (tow_ang);\n'
        '\t\t\tif (is_bidir && ref_ent) {\n'
        '\t\t\t\tKPX_RotDoorComputeAwayAngles (self, ref_ent, away_ang);\n'
        '\t\t\t\tKPX_ReflectAnglesAroundStart (self->moveinfo.start_angles, away_ang, tow_ang);\n'
        '\t\t\t\tif (!self->avelocity[0] && !self->avelocity[1] && !self->avelocity[2]) {\n'
        '\t\t\t\t\tif ((self->activate_flags & ACTIVATE_PULL_OPEN) && sv_pull_doors && sv_pull_doors->value) {\n'
        '\t\t\t\t\t\tself->activate_flags &= ~ACTIVATE_PULL_OPEN;\n'
        '\t\t\t\t\t\tself->activate_flags |= ACTIVATE_PULLED_THIS_SWING;\n'
        '\t\t\t\t\t\tVectorCopy (tow_ang, self->moveinfo.end_angles);\n'
        '\t\t\t\t\t\tpulled = true;\n'
        '\t\t\t\t\t} else {\n'
        '\t\t\t\t\t\tself->activate_flags &= ~(ACTIVATE_PULL_OPEN | ACTIVATE_PULLED_THIS_SWING);\n'
        '\t\t\t\t\t\tVectorCopy (away_ang, self->moveinfo.end_angles);\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t} else {\n'
        '\t\t\t\t\tvec3_t cur_ofs, away_ofs;\n'
        '\t\t\t\t\tVectorSubtract (self->moveinfo.end_angles, self->moveinfo.start_angles, cur_ofs);\n'
        '\t\t\t\t\tVectorSubtract (away_ang, self->moveinfo.start_angles, away_ofs);\n'
        '\t\t\t\t\tpulled = (DotProduct (cur_ofs, away_ofs) < 0.0f) ? true : false;\n'
        '\t\t\t\t}\n'
        '\t\t\t} else {\n'
        '\t\t\t\tself->activate_flags &= ~(ACTIVATE_PULL_OPEN | ACTIVATE_PULLED_THIS_SWING);\n'
        '\t\t\t}\n'
        '\t\t\tif (stealth) KPX_DoorStartStealth (self, activator, true, true, self->moveinfo.sound_start, self->moveinfo.sound_middle, is_bidir, pulled, away_ang, tow_ang);\n'
        '\t\t\telse AngleMove_Calc (self, door_hit_top);\n'
        '\t\t}\n',
        'gp_doors g_func.c door_go_up rot',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\tedict_t\t*ent;\n\n\n\t// RAFAEL\n\tif (activator)\n\t{\n\t\tif (self->activate_flags & ACTIVATE_GENERAL && (activator->client))\n\t\t{\n\t\t\tif (!(self->activate_flags & ACTIVATE_AND_OPEN))\n\t\t\t{\n\t\t\t\t//gi.dprintf ("activator: %s next to door\\n", activator->classname);\n\t\t\t\treturn;\n\t\t\t}\n\t\t\telse\n\t\t\t{\n\t\t\t\tself->activate_flags &= ~ACTIVATE_AND_OPEN;\n\t\t\t\t//gi.dprintf ("activator: %s used the door\\n", activator->classname);\n\t\t\t}\n\t\t}\n',
        '\tedict_t\t*ent;\n\tqboolean\tpull_open = false;\n\tqboolean\tstealth_open = false;\n\n\t// RAFAEL\n\tif (activator)\n\t{\n\t\tif (self->activate_flags & ACTIVATE_GENERAL && (activator->client))\n\t\t{\n\t\t\tif (!(self->activate_flags & ACTIVATE_AND_OPEN))\n\t\t\t{\n\t\t\t\treturn;\n\t\t\t}\n\t\t\telse\n\t\t\t{\n\t\t\t\tpull_open = (self->activate_flags & ACTIVATE_PULL_OPEN) != 0;\n\t\t\t\tstealth_open = (self->activate_flags & ACTIVATE_STEALTH_OPEN) != 0;\n\t\t\t\tself->activate_flags &= ~(ACTIVATE_AND_OPEN | ACTIVATE_PULL_OPEN | ACTIVATE_STEALTH_OPEN);\n\t\t\t}\n\t\t}\n',
        'gp_doors g_func.c door_use flag',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\t\telse if (activator->movetype == MOVETYPE_FLYMISSILE)\n\t\t\treturn;\n\t}\n',
        '\t\telse if (activator->movetype == MOVETYPE_FLYMISSILE)\n\t\t\treturn;\n\t\telse if (activator->client)\n\t\t{\n\t\t\tpull_open = (self->activate_flags & ACTIVATE_PULL_OPEN) != 0;\n\t\t\tstealth_open = (self->activate_flags & ACTIVATE_STEALTH_OPEN) != 0;\n\t\t\tself->activate_flags &= ~(ACTIVATE_PULL_OPEN | ACTIVATE_STEALTH_OPEN);\n\t\t}\n\t}\n',
        'gp_doors g_func.c door_use autoopen flag',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\t\t\t\t\t\t\tent->message = NULL;\n\t\t\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\t\t\tdoor_go_down (ent);\n',
        '\t\t\t\t\t\t\tent->target_ent = activator;\n\t\t\t\t\t\t\tent->message = NULL;\n\t\t\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\t\t\tif (stealth_open) ent->activate_flags |= ACTIVATE_STEALTH_OPEN;\n\t\t\t\t\t\t\tdoor_go_down (ent);\n',
        'gp_doors g_func.c door_use slave toggle down',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\t\t\t\t\tent->message = NULL;\n\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\tdoor_go_up (ent, activator);\n',
        '\t\t\t\t\tent->message = NULL;\n\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\tif (stealth_open) ent->activate_flags |= ACTIVATE_STEALTH_OPEN;\n\t\t\t\t\telse ent->activate_flags &= ~ACTIVATE_STEALTH_OPEN;\n\t\t\t\t\tdoor_go_up (ent, activator);\n',
        'gp_doors g_func.c door_use slave up',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\t\t\t\tfor (ent = self ; ent ; ent = ent->teamchain)\n\t\t\t\t{\n\t\t\t\t\tent->message = NULL;\n\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\tdoor_go_down (ent);\n',
        '\t\t\t\tfor (ent = self ; ent ; ent = ent->teamchain)\n\t\t\t\t{\n\t\t\t\t\tent->target_ent = activator;\n\t\t\t\t\tent->message = NULL;\n\t\t\t\t\tent->touch = NULL;\n\t\t\t\t\tif (stealth_open) ent->activate_flags |= ACTIVATE_STEALTH_OPEN;\n\t\t\t\t\tdoor_go_down (ent);\n',
        'gp_doors g_func.c door_use master toggle down',
    )
    text = replace_in_func(
        text,
        '#endif\n\nvoid door_use (edict_t *self, edict_t *other, edict_t *activator)\n',
        '\t\t\tent->message = NULL;\n\t\t\tent->touch = NULL;\n\t\t\tdoor_go_up (ent, activator);\n\n\t\t}\n\t}\n',
        '\t\t\tent->message = NULL;\n\t\t\tent->touch = NULL;\n\t\t\tif (pull_open && !ent->style && strcmp (ent->classname, "func_door_rotating") == 0)\n\t\t\t\tent->activate_flags |= ACTIVATE_PULL_OPEN;\n\t\t\telse\n\t\t\t\tent->activate_flags &= ~ACTIVATE_PULL_OPEN;\n\t\t\tif (stealth_open)\n\t\t\t\tent->activate_flags |= ACTIVATE_STEALTH_OPEN;\n\t\t\telse\n\t\t\t\tent->activate_flags &= ~ACTIVATE_STEALTH_OPEN;\n\t\t\tdoor_go_up (ent, activator);\n\n\t\t}\n\t}\n',
        'gp_doors g_func.c door_use propagate',
    )
    text = replace_once(
        text,
        '\tif (level.time < self->touch_debounce_time)\n'
        '\t\treturn;\n'
        '\tself->touch_debounce_time = level.time + 1.0;\n\n'
        '\tdoor_use (self->owner, other, other);\n',
        '\tif (level.time < self->touch_debounce_time)\n'
        '\t\treturn;\n'
        '\tself->touch_debounce_time = level.time + 1.0;\n\n'
        '\tif (other->client && KPX_ClientHoldingActivate (other) && self->owner && !KPX_DoorFindMod (self->owner) && (self->owner->moveinfo.state == STATE_BOTTOM || self->owner->moveinfo.state == STATE_TOP)) {\n'
        '\t\tif (sv_stealth_doors && sv_stealth_doors->value)\n'
        '\t\t\tself->owner->activate_flags |= ACTIVATE_STEALTH_OPEN;\n'
        '\t\tif (sv_pull_doors && sv_pull_doors->value && other->client->kpx_last_forwardmove < 0\n'
        '\t\t\t&& !self->owner->style && !(self->owner->spawnflags & DOOR_START_OPEN)\n'
        '\t\t\t&& strcmp (self->owner->classname, "func_door_rotating") == 0)\n'
        '\t\t\tself->owner->activate_flags |= ACTIVATE_PULL_OPEN;\n'
        '\t}\n'
        '\tdoor_use (self->owner, other, other);\n',
        'gp_doors g_func.c Touch_DoorTrigger',
    )
    text = replace_once(
        text,
        '\tif (self->moveinfo.wait >= 0)\n'
        '\t{\n'
        '\t\tif (self->moveinfo.state == STATE_DOWN)\n'
        '\t\t{\n'
        '\t\t\tfor (ent = self->teammaster ; ent ; ent = ent->teamchain)\n'
        '\t\t\t\tdoor_go_up (ent, ent->activator);\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tfor (ent = self->teammaster ; ent ; ent = ent->teamchain)\n'
        '\t\t\t\tdoor_go_down (ent);\n'
        '\t\t}\n'
        '\t}\n',
        '\t{ kpx_door_mod_t *bm = KPX_DoorFindMod (self); if (bm && bm->stealth && bm->opener == other && KPX_ClientHoldingActivate (other)) return; }\n'
        '\tif (self->moveinfo.wait >= 0 || (self->activate_flags & ACTIVATE_PULLED_THIS_SWING))\n'
        '\t{\n'
        '\t\tif (self->moveinfo.state == STATE_DOWN)\n'
        '\t\t{\n'
        '\t\t\tfor (ent = self->teammaster ; ent ; ent = ent->teamchain) {\n'
        '\t\t\t\tKPX_DoorRestoreSpeed (ent);\n'
        '\t\t\t\tdoor_go_up (ent, ent->activator);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tfor (ent = self->teammaster ; ent ; ent = ent->teamchain)\n'
        '\t\t\t{\n'
        '\t\t\t\tKPX_DoorRestoreSpeed (ent);\n'
        '\t\t\t\tent->activate_flags &= ~ACTIVATE_PULLED_THIS_SWING;\n'
        '\t\t\t\tdoor_go_down (ent);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        'gp_doors g_func.c door_blocked',
    )
    return text


def gp_vr_patch_g_cmds_c(text):
    if 'Cmd_VRActOrReload_f' in text:
        return text

    # 1. Track whether Cmd_Activate_f activated anything so Right B can fall back to Reload cleanly
    text = replace_once(
        text,
        'void Cmd_Activate_f (edict_t *ent)\n{\n'
        '\tedict_t\t\t*trav, *best;\n'
        '\tfloat\t\tbest_dist=9999, this_dist;\n',
        'static qboolean kpx_activate_did_something = false;\n\n'
        'void Cmd_Activate_f (edict_t *ent)\n{\n'
        '\tedict_t\t\t*trav, *best;\n'
        '\tfloat\t\tbest_dist=9999, this_dist;\n\n'
        '\tkpx_activate_did_something = false;\n',
        'gp_vr g_cmds.c Cmd_Activate_f flag init',
    )
    text = replace_in_func(
        text,
        'void Cmd_Activate_f (edict_t *ent)\n',
        '\tif (ent->movetype == MOVETYPE_NOCLIP)\n\t{\n',
        '\tif (ent->movetype == MOVETYPE_NOCLIP)\n\t{\n'
        '\t\tkpx_activate_did_something = true;\n',
        'gp_vr g_cmds.c Cmd_Activate_f noclip flag',
        loose=False,
    )
    text = replace_once(
        text,
        '\t\t\tif (total_x > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tmate->client->ps.stats[STAT_CASH_PICKUP] = total_x;\n',
        '\t\t\tif (total_x > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tkpx_activate_did_something = true;\n'
        '\t\t\t\tmate->client->ps.stats[STAT_CASH_PICKUP] = total_x;\n',
        'gp_vr g_cmds.c Cmd_Activate_f bagman cash flag',
    )
    text = replace_once(
        text,
        '\t\tif ((best) && (best->currentcash > 0) && best->health <= 0)\n'
        '\t\t// END JOSEPH\n'
        '\t\t{\n',
        '\t\tif ((best) && (best->currentcash > 0) && best->health <= 0)\n'
        '\t\t// END JOSEPH\n'
        '\t\t{\n'
        '\t\t\tkpx_activate_did_something = true;\n',
        'gp_vr g_cmds.c Cmd_Activate_f corpse cash flag',
    )
    text = replace_once(
        text,
        '\t\t\t// If it must be trigger unlocked\n'
        '\t\t\tif (target->key < 0)\n'
        '\t\t\t{\n',
        '\t\t\tkpx_activate_did_something = true;\n'
        '\t\t\t// If it must be trigger unlocked\n'
        '\t\t\tif (target->key < 0)\n'
        '\t\t\t{\n',
        'gp_vr g_cmds.c Cmd_Activate_f target hit flag',
    )
    text = replace_once(
        text,
        '\t\t\tent->moveout_ent = tr.ent;\n',
        '\t\t\tkpx_activate_did_something = true;\n'
        '\t\t\tent->moveout_ent = tr.ent;\n',
        'gp_vr g_cmds.c Cmd_Activate_f moveout flag',
    )

    # 2. Sync authoritative local flashlight state to KPX clients on toggle
    text = replace_once(
        text,
        '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n'
        '\t\tent->client->flashlight = true;\n'
        '\telse\n'
        '\t\tent->client->flashlight = false;\n'
        '}\n',
        '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n'
        '\t\tent->client->flashlight = true;\n'
        '\telse\n'
        '\t\tent->client->flashlight = false;\n'
        '\tif (ent->client->kpx_client || !deathmatch->value)\n'
        '\t\tKPX_SendPatchCmdOne (ent, ent->client->flashlight ? "\\x7Fp vrfl 1\\n" : "\\x7Fp vrfl 0\\n");\n'
        '}\n',
        'gp_vr g_cmds.c Cmd_Flashlight_f sync vrfl',
    )

    # 3. Always show the weapon being readied at the bottom HUD when cycling (both SP & DM, including Pipe)
    text = replace_in_func(
        text,
        'void Cmd_WeapPrev_f (edict_t *ent)\n',
        '\t// Ridah, if already changing weapons, start from the next weapon, for faster cycling\n'
        '\tif (ent->client->weaponstate == WEAPON_DROPPING)\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->newweapon);\n'
        '\telse\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->pers.weapon);\n\n'
        '\t// scan  for the next valid one\n'
        '\tfor (i=1 ; i<=MAX_ITEMS ; i++)\n'
        '\t{\n'
        '\t\tindex = (selected_weapon + i)%MAX_ITEMS;\n'
        '\t\tif (!cl->pers.inventory[index])\n'
        '\t\t\tcontinue;\n'
        '\t\tit = &itemlist[index];\n'
        '\t\tif (!it->use)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (! (it->flags & IT_WEAPON) )\n'
        '\t\t\tcontinue;\n'
        '\t\tif (selected_weapon == ITEM_INDEX(it) && cl->newweapon)\n'
        '\t\t{\n'
        '\t\t\t// Ridah, show the current weapon on the hud, for easy scrolling\n'
        '\t\t\tif (deathmatch->value && !strstr(cl->newweapon->icon, "pipe"))\n'
        '\t\t\t{\n'
        '\t\t\t\tit = cl->newweapon;\n'
        '\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\tent->client->pickup_msg_time = level.time + 5.5;\n'
        '\t\t\t}\n\n'
        '\t\t\treturn;\t// successful\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tit->use (ent, it);\n'
        '\t\t}\n'
        '\t}\n',
        '\t// Start from queued weapon (if any) so rapid swipes advance smoothly every tap\n'
        '\tif (cl->newweapon)\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->newweapon);\n'
        '\telse\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->pers.weapon);\n\n'
        '\t// scan for the next valid weapon and immediately display the weapon being readied\n'
        '\t{\n'
        '\t\tgitem_t *prev_new = cl->newweapon;\n'
        '\t\tfor (i=1 ; i<MAX_ITEMS ; i++)\n'
        '\t\t{\n'
        '\t\t\tindex = (selected_weapon + i)%MAX_ITEMS;\n'
        '\t\t\tif (!cl->pers.inventory[index])\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tit = &itemlist[index];\n'
        '\t\t\tif (!it->use)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (! (it->flags & IT_WEAPON) )\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (prev_new && it == cl->pers.weapon)\n'
        '\t\t\t{\n'
        '\t\t\t\tcl->newweapon = NULL;\n'
        '\t\t\t\tif (it->icon && it->icon[0])\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_CASH_PICKUP] = 0;\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\t\tent->client->pickup_msg_time = level.time + 3.0;\n'
        '\t\t\t\t}\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t\tit->use (ent, it);\n'
        '\t\t\tif (cl->newweapon && cl->newweapon != prev_new)\n'
        '\t\t\t{\n'
        '\t\t\t\tit = cl->newweapon;\n'
        '\t\t\t\tif (it->icon && it->icon[0])\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_CASH_PICKUP] = 0;\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\t\tent->client->pickup_msg_time = level.time + 3.0;\n'
        '\t\t\t\t}\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        'gp_vr g_cmds.c Cmd_WeapPrev_f ready icon',
        loose=False,
    )
    text = replace_in_func(
        text,
        'void Cmd_WeapNext_f (edict_t *ent)\n',
        '\t// Ridah, if already changing weapons, start from the next weapon, for faster cycling\n'
        '\tif (ent->client->weaponstate == WEAPON_DROPPING)\n'
        '\t{\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->newweapon);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->pers.weapon);\n'
        '\t}\n\n'
        '\t// scan  for the next valid one\n'
        '\tfor (i=1 ; i<=MAX_ITEMS ; i++)\n'
        '\t{\n'
        '\t\tindex = (selected_weapon + MAX_ITEMS - i)%MAX_ITEMS;\n'
        '\t\t\n'
        '\t\tif (!cl->pers.inventory[index])\n'
        '\t\t\tcontinue;\n'
        '\t\tit = &itemlist[index];\n'
        '\t\tif (!it->use)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (! (it->flags & IT_WEAPON) )\n'
        '\t\t\tcontinue;\n'
        '\t\tif (selected_weapon == ITEM_INDEX(it) && cl->newweapon)\n'
        '\t\t{\n'
        '\t\t\t// Ridah, show the current weapon on the hud, for easy scrolling\n'
        '\t\t\tif (deathmatch->value && !strstr(cl->newweapon->icon, "pipe"))\n'
        '\t\t\t{\n'
        '\t\t\t\tit = cl->newweapon;\n'
        '\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\tent->client->pickup_msg_time = level.time + 5.5;\n'
        '\t\t\t}\n\n'
        '\t\t\treturn;\t// successful\n'
        '\t\t}\n'
        '\t\telse\n'
        '\t\t{\n'
        '\t\t\tit->use (ent, it);\n'
        '\t\t}\n'
        '\t}\n',
        '\t// Start from queued weapon (if any) so rapid swipes advance smoothly every tap\n'
        '\tif (cl->newweapon)\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->newweapon);\n'
        '\telse\n'
        '\t\tselected_weapon = ITEM_INDEX(cl->pers.weapon);\n\n'
        '\t// scan for the next valid weapon and immediately display the weapon being readied\n'
        '\t{\n'
        '\t\tgitem_t *prev_new = cl->newweapon;\n'
        '\t\tfor (i=1 ; i<MAX_ITEMS ; i++)\n'
        '\t\t{\n'
        '\t\t\tindex = (selected_weapon + MAX_ITEMS - i)%MAX_ITEMS;\n'
        '\t\t\tif (!cl->pers.inventory[index])\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tit = &itemlist[index];\n'
        '\t\t\tif (!it->use)\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (! (it->flags & IT_WEAPON) )\n'
        '\t\t\t\tcontinue;\n'
        '\t\t\tif (prev_new && it == cl->pers.weapon)\n'
        '\t\t\t{\n'
        '\t\t\t\tcl->newweapon = NULL;\n'
        '\t\t\t\tif (it->icon && it->icon[0])\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_CASH_PICKUP] = 0;\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\t\tent->client->pickup_msg_time = level.time + 3.0;\n'
        '\t\t\t\t}\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t\tit->use (ent, it);\n'
        '\t\t\tif (cl->newweapon && cl->newweapon != prev_new)\n'
        '\t\t\t{\n'
        '\t\t\t\tit = cl->newweapon;\n'
        '\t\t\t\tif (it->icon && it->icon[0])\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_CASH_PICKUP] = 0;\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\t\t\t\tent->client->pickup_msg_time = level.time + 3.0;\n'
        '\t\t\t\t}\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n',
        'gp_vr g_cmds.c Cmd_WeapNext_f ready icon',
        loose=False,
    )
    text = replace_in_func(
        text,
        'void Cmd_WeapLast_f (edict_t *ent)\n',
        '\t// Ridah, show the current weapon on the hud, for easy scrolling\n'
        '\tif (deathmatch && !strstr(it->icon, "pipe"))\n'
        '\t{\n'
        '\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\tent->client->pickup_msg_time = level.time + 5.5;\n'
        '\t}\n',
        '\t// Show the weapon being readied at bottom HUD (both SP & DM, including Pipe)\n'
        '\tif (it->icon && it->icon[0])\n'
        '\t{\n'
        '\t\tent->client->ps.stats[STAT_CASH_PICKUP] = 0;\n'
        '\t\tent->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(it->icon);\n'
        '\t\tent->client->ps.stats[STAT_PICKUP_STRING] = KPX_CS_ITEMS()+ITEM_INDEX(it);\n'
        '\t\tent->client->pickup_msg_time = level.time + 3.0;\n'
        '\t}\n',
        'gp_vr g_cmds.c Cmd_WeapLast_f ready icon',
        loose=False,
    )

    # 4. Add Cmd_VRActOrReload_f, Cmd_VRLeftTrigger_f, and Cmd_VRMelee_f right before ClientCommand
    vr_helpers = (
        'extern void Blackjack_Hit (edict_t *ent, vec3_t vorigin, int damage);\n'
        'extern void Crowbar_Hit (edict_t *ent, vec3_t vorigin, int damage);\n'
        'extern qboolean fire_blackjack (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int mod);\n'
        'extern qboolean fire_crowbar (edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int mod);\n'
        'extern void M_ReactToDamage (edict_t *targ, edict_t *attacker, float damage);\n\n'
        'static void KPX_VRClampPointToBox (const vec3_t pt, const vec3_t bmin, const vec3_t bmax, vec3_t out)\n'
        '{\n'
        '\tint i;\n'
        '\tfor (i = 0; i < 3; i++)\n'
        '\t{\n'
        '\t\tif (pt[i] < bmin[i]) out[i] = bmin[i];\n'
        '\t\telse if (pt[i] > bmax[i]) out[i] = bmax[i];\n'
        '\t\telse out[i] = pt[i];\n'
        '\t}\n'
        '}\n\n'
        'static void KPX_VRMeleeHit (edict_t *ent, vec3_t head_angles, vec3_t hand_off,\n'
        '\tqboolean has_hand_off, int damage, int kick, int mod)\n'
        '{\n'
        '\tvec3_t head_fwd, hfwd, chest_org, hand_org;\n'
        '\tfloat reach = (mod == MOD_CROWBAR && deathmatch->value) ? 68.0f : 62.0f;\n'
        '\tedict_t *best = NULL;\n'
        '\tvec3_t best_pt;\n'
        '\tfloat best_score = 1e9f;\n'
        '\tint i;\n\n'
        '\tAngleVectors (head_angles, head_fwd, NULL, NULL);\n'
        '\tVectorSet (hfwd, head_fwd[0], head_fwd[1], 0.0f);\n'
        '\tif (VectorNormalize (hfwd) < 0.01f)\n'
        '\t{\n'
        '\t\tvec3_t yaw_ang = { 0.0f, head_angles[YAW], 0.0f };\n'
        '\t\tAngleVectors (yaw_ang, hfwd, NULL, NULL);\n'
        '\t}\n\n'
        '\tVectorCopy (ent->s.origin, chest_org);\n'
        '\tchest_org[2] += (ent->viewheight > 0) ? ((float)ent->viewheight * 0.72f) : 24.0f;\n'
        '\tif (has_hand_off)\n'
        '\t\tVectorAdd (ent->s.origin, hand_off, hand_org);\n'
        '\telse\n'
        '\t\tVectorMA (chest_org, 20.0f, head_fwd, hand_org);\n\n'
        '\tfor (i = 1; i < globals.num_edicts; i++)\n'
        '\t{\n'
        '\t\tedict_t *t = &g_edicts[i];\n'
        '\t\tvec3_t cp_chest, cp_hand, hit_pt, to_h;\n'
        '\t\tfloat d_chest, d_hand, hdist, dot_h, d_min, score;\n'
        '\t\tqboolean point_blank;\n'
        '\t\ttrace_t wtr;\n\n'
        '\t\tif (!t->inuse || t == ent || !t->takedamage || t->health <= 0 || t->solid == SOLID_NOT)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (!t->client && !(t->svflags & SVF_MONSTER))\n'
        '\t\t\tcontinue;\n'
        '\t\tif (deathmatch->value && teamplay->value && (((int)dmflags->value) & DF_NO_FRIENDLY_FIRE) && OnSameTeam (ent, t))\n'
        '\t\t\tcontinue;\n\n'
        '\t\tKPX_VRClampPointToBox (chest_org, t->absmin, t->absmax, cp_chest);\n'
        '\t\tKPX_VRClampPointToBox (hand_org,  t->absmin, t->absmax, cp_hand);\n'
        '\t\td_chest = VectorDistance (chest_org, cp_chest);\n'
        '\t\td_hand  = VectorDistance (hand_org,  cp_hand);\n'
        '\t\tif (d_chest > reach && d_hand > 34.0f)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tVectorSet (to_h, t->s.origin[0] - ent->s.origin[0], t->s.origin[1] - ent->s.origin[1], 0.0f);\n'
        '\t\thdist = VectorNormalize (to_h);\n'
        '\t\tdot_h = (hdist > 1.0f) ? DotProduct (hfwd, to_h) : 1.0f;\n'
        '\t\tpoint_blank = (d_chest <= 24.0f || d_hand <= 22.0f) ? true : false;\n'
        '\t\tif (!point_blank && dot_h < 0.25f)\n'
        '\t\t\tcontinue;\n\n'
        '\t\tif (d_hand <= 34.0f)\n'
        '\t\t\tVectorCopy (cp_hand, hit_pt);\n'
        '\t\telse\n'
        '\t\t\tVectorCopy (cp_chest, hit_pt);\n\n'
        '\t\t/* World-only LOS check prevents swinging through brick walls without point-blank startsolid */\n'
        '\t\twtr = gi.trace (chest_org, NULL, NULL, hit_pt, ent, MASK_SOLID);\n'
        '\t\tif (wtr.fraction < 0.98f)\n'
        '\t\t\tcontinue;\n\n'
        '\t\td_min = (d_hand < d_chest) ? d_hand : d_chest;\n'
        '\t\tscore = d_min - dot_h * 16.0f;\n'
        '\t\tif (!best || score < best_score)\n'
        '\t\t{\n'
        '\t\t\tbest = t;\n'
        '\t\t\tbest_score = score;\n'
        '\t\t\tVectorCopy (hit_pt, best_pt);\n'
        '\t\t}\n'
        '\t}\n\n'
        '\tif (best)\n'
        '\t{\n'
        '\t\tvec3_t hit_dir, hit_norm;\n'
        '\t\tint hit_dmg = damage;\n'
        '\t\tif (ent->client->quad_framenum > level.framenum)\n'
        '\t\t\thit_dmg *= 4;\n'
        '\t\tif (deathmatch->value && sv_melee_balance && sv_melee_balance->value && best->client && !infront (best, ent))\n'
        '\t\t\thit_dmg *= 2;\n'
        '\t\tif (best->client)\n'
        '\t\t\tbest->client->kick_angles[0] = infront (best, ent) ? (float)(-hit_dmg) : (float)(hit_dmg);\n'
        '\t\tif (!best->client && (best->svflags & SVF_MONSTER) && !(best->svflags & SVF_PROP))\n'
        '\t\t\tM_ReactToDamage (best, ent, (float)hit_dmg);\n'
        '\t\tVectorSubtract (best_pt, chest_org, hit_dir);\n'
        '\t\tif (VectorNormalize (hit_dir) < 0.01f)\n'
        '\t\t\tVectorCopy (head_fwd, hit_dir);\n'
        '\t\tVectorNegate (hit_dir, hit_norm);\n'
        '\t\tT_Damage (best, ent, ent, hit_dir, best_pt, hit_norm, hit_dmg, kick, DAMAGE_BULLET, mod);\n'
        '\t\tent->client->ps.weapon_usage++;\n'
        '\t\tif (ent->client->ps.weapon_usage > 20)\n'
        '\t\t{\n'
        '\t\t\tent->client->ps.rdflags &= ~RDF_SKINPLUS;\n'
        '\t\t\tent->client->ps.rdflags |= RDF_SKINPLUSPLUS;\n'
        '\t\t}\n'
        '\t\telse if (ent->client->ps.weapon_usage > 10)\n'
        '\t\t\tent->client->ps.rdflags |= RDF_SKINPLUS;\n'
        '\t\tgi.sound (ent, CHAN_AUTO, gi.soundindex ("weapons/melee/pipehitbody.wav"), 1, ATTN_NORM, 0);\n'
        '\t\tgi.WriteByte (svc_muzzleflash);\n'
        '\t\tgi.WriteShort (ent - g_edicts);\n'
        '\t\tgi.WriteByte (mod == MOD_CROWBAR ? MZ_CROWBAR_HIT : MZ_BLACKJACK_HIT);\n'
        '\t\tgi.multicast (ent->s.origin, MULTICAST_PVS);\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\t/* No enemy hit: still allow breaking crates/glass/barrels in front of the player */\n'
        '\tif (mod == MOD_CROWBAR)\n'
        '\t\tfire_crowbar (ent, chest_org, head_fwd, damage, kick, mod);\n'
        '\telse\n'
        '\t\tfire_blackjack (ent, chest_org, head_fwd, damage, kick, mod);\n'
        '\tgi.WriteByte (svc_muzzleflash);\n'
        '\tgi.WriteShort (ent - g_edicts);\n'
        '\tgi.WriteByte (mod == MOD_CROWBAR ? MZ_CROWBAR_SWING : MZ_BLACKJACK_SWING);\n'
        '\tgi.multicast (ent->s.origin, MULTICAST_PVS);\n'
        '}\n\n'
        'static void Cmd_VRActOrReload_f (edict_t *ent)\n'
        '{\n'
        '\tif (!ent || !ent->client || ent->deadflag || ent->health <= 0)\n'
        '\t\treturn;\n'
        '\tkpx_activate_did_something = false;\n'
        '\tCmd_Activate_f (ent);\n'
        '\tif (!kpx_activate_did_something)\n'
        '\t\tCmd_Reload_f (ent);\n'
        '}\n\n'
        'static void Cmd_VRLeftTrigger_f (edict_t *ent)\n'
        '{\n'
        '\tif (!ent || !ent->client || ent->deadflag || ent->health <= 0)\n'
        '\t\treturn;\n'
        '\tif (!deathmatch->value && ent->solid != SOLID_NOT)\n'
        '\t{\n'
        '\t\tvec3_t cand_ang[2];\n'
        '\t\tint num_cand = 0, ci;\n'
        '\t\tvec3_t start;\n\n'
        '\t\tif (gi.argc() >= 3)\n'
        '\t\t{\n'
        '\t\t\tcand_ang[num_cand][PITCH] = (float)atof(gi.argv(1));\n'
        '\t\t\tcand_ang[num_cand][YAW]   = (float)atof(gi.argv(2));\n'
        '\t\t\tcand_ang[num_cand][ROLL]  = 0.0f;\n'
        '\t\t\tnum_cand++;\n'
        '\t\t}\n'
        '\t\tVectorCopy (ent->client->v_angle, cand_ang[num_cand]);\n'
        '\t\tnum_cand++;\n\n'
        '\t\tVectorCopy (ent->s.origin, start);\n'
        '\t\tstart[2] += ent->viewheight;\n\n'
        '\t\t/* 1. If a goon is awaiting a target (AI_MOVEOUT / AI_DOKEY) and we point at an enemy -> Attack that guy */\n'
        '\t\tif ((ent->cast_info.aiflags & (AI_DOKEY | AI_MOVEOUT)) && ent->client->pers.friends > 0)\n'
        '\t\t{\n'
        '\t\t\tfor (ci = 0; ci < num_cand; ci++)\n'
        '\t\t\t{\n'
        '\t\t\t\tvec3_t dir, end;\n'
        '\t\t\t\ttrace_t tr;\n'
        '\t\t\t\tAngleVectors (cand_ang[ci], dir, NULL, NULL);\n'
        '\t\t\t\tVectorMA (start, 2048.0f, dir, end);\n'
        '\t\t\t\ttr = gi.trace (start, NULL, NULL, end, ent, MASK_SHOT);\n'
        '\t\t\t\tif (tr.fraction < 1.0f && tr.ent && (tr.ent->svflags & SVF_MONSTER)\n'
        '\t\t\t\t\t&& tr.ent->health > 0 && tr.ent->cast_group != ent->cast_group)\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tint i;\n'
        '\t\t\t\t\tent->moveout_ent = tr.ent;\n'
        '\t\t\t\t\tfor (i = 0; i < level.num_characters; i++)\n'
        '\t\t\t\t\t{\n'
        '\t\t\t\t\t\tif (!level.characters[i] || level.characters[i]->health <= 0)\n'
        '\t\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\t\tif (level.characters[i]->leader != ent)\n'
        '\t\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\t\tif (!(level.characters[i]->cast_info.aiflags & AI_MOVEOUT))\n'
        '\t\t\t\t\t\t\tcontinue;\n'
        '\t\t\t\t\t\tVoice_Random (ent, level.characters[i], hiredguy_combat_moveout, NUM_HIREDGUY_COMBAT_MOVEOUT);\n'
        '\t\t\t\t\t\tbreak;\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t\treturn;\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n\n'
        '\t\t/* 2. If pointing at a hired friendly goon -> Give Order (key2 / ORDER_MOVE) */\n'
        '\t\tfor (ci = 0; ci < num_cand; ci++)\n'
        '\t\t{\n'
        '\t\t\tvec3_t dir, end;\n'
        '\t\t\ttrace_t tr;\n'
        '\t\t\tAngleVectors (cand_ang[ci], dir, NULL, NULL);\n'
        '\t\t\tVectorMA (start, 512.0f, dir, end);\n'
        '\t\t\ttr = gi.trace (start, NULL, NULL, end, ent, MASK_SHOT);\n'
        '\t\t\tif (tr.fraction < 1.0f && tr.ent && (tr.ent->svflags & SVF_MONSTER) && tr.ent->health > 0)\n'
        '\t\t\t{\n'
        '\t\t\t\tcast_memory_t *mem = level.global_cast_memory[tr.ent->character_index][ent->character_index];\n'
        '\t\t\t\tif (mem && mem->memory_type == MEMORY_TYPE_FRIEND && ((mem->flags & MEMORY_HIRED) || tr.ent->leader == ent))\n'
        '\t\t\t\t{\n'
        '\t\t\t\t\tent->client->ps.stats[STAT_HUD_SELF_TALK] = TT_COMMAND;\n'
        '\t\t\t\t\tent->client->hud_self_talk_time = level.time + 2.0f;\n'
        '\t\t\t\t\tCmd_Order_f (ent, tr.ent, "key2");\n'
        '\t\t\t\t\tif (tr.ent->targetname)\n'
        '\t\t\t\t\t\ttr.ent->targetname = 0;\n'
        '\t\t\t\t\tif (tr.ent->spawnflags & 2)\n'
        '\t\t\t\t\t\ttr.ent->spawnflags &= ~2;\n'
        '\t\t\t\t\tlevel.speaktime = level.time + 0.5f;\n'
        '\t\t\t\t\treturn;\n'
        '\t\t\t\t}\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n\n'
        '\t/* 3. Default: toggle flashlight */\n'
        '\tCmd_Flashlight_f (ent);\n'
        '}\n\n'
        'static void Cmd_VRMelee_f (edict_t *ent)\n'
        '{\n'
        '\tstatic float vr_melee_next[256];\n'
        '\tint slot;\n'
        '\tqboolean is_crowbar;\n'
        '\tint damage;\n'
        '\tvec3_t head_angles, hand_off;\n'
        '\tqboolean has_hand_off = false;\n\n'
        '\tif (!ent || !ent->client || ent->deadflag || ent->health <= 0)\n'
        '\t\treturn;\n'
        '\tif (!ent->client->pers.weapon)\n'
        '\t\treturn;\n'
        '\tif (ent->solid == SOLID_NOT || ent->movetype == MOVETYPE_NOCLIP || level.bar_lvl)\n'
        '\t\treturn;\n'
        '\tif (ent->client->ps.pmove.pm_type >= PM_DEAD)\n'
        '\t\treturn;\n'
        '\tslot = (int)(ent - g_edicts) - 1;\n'
        '\tif (slot < 0 || slot >= 256)\n'
        '\t\treturn;\n'
        '\tif (vr_melee_next[slot] > level.time + 2.0f)\n'
        '\t\tvr_melee_next[slot] = 0.0f;\n'
        '\tif (level.time < vr_melee_next[slot])\n'
        '\t\treturn;\n'
        '\tvr_melee_next[slot] = level.time + 0.35f;\n\n'
        '\tif (gi.argc() >= 3)\n'
        '\t{\n'
        '\t\thead_angles[PITCH] = (float)atof(gi.argv(1));\n'
        '\t\thead_angles[YAW]   = (float)atof(gi.argv(2));\n'
        '\t\thead_angles[ROLL]  = 0.0f;\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tVectorCopy (ent->client->v_angle, head_angles);\n'
        '\t}\n'
        '\tVectorClear (hand_off);\n'
        '\tif (gi.argc() >= 6)\n'
        '\t{\n'
        '\t\tfloat hlen;\n'
        '\t\thand_off[0] = (float)atof(gi.argv(3));\n'
        '\t\thand_off[1] = (float)atof(gi.argv(4));\n'
        '\t\thand_off[2] = (float)atof(gi.argv(5));\n'
        '\t\thlen = VectorLength (hand_off);\n'
        '\t\tif (hlen > 48.0f && hlen > 0.01f)\n'
        '\t\t\tVectorScale (hand_off, 48.0f / hlen, hand_off);\n'
        '\t\thas_hand_off = true;\n'
        '\t}\n\n'
        '\tis_crowbar = (ent->client->pers.weapon && ent->client->pers.weapon->pickup_name\n'
        '\t\t&& !Q_stricmp (ent->client->pers.weapon->pickup_name, "Crowbar")) ? true : false;\n'
        '\tif (is_crowbar)\n'
        '\t{\n'
        '\t\tdamage = deathmatch->value ? 50 : 12;\n'
        '\t\tKPX_VRMeleeHit (ent, head_angles, hand_off, has_hand_off, damage, 2, MOD_CROWBAR);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\t/* Pipe and all guns do pipe-level melee damage on a motion swing */\n'
        '\t\tdamage = deathmatch->value ? ((sv_melee_balance && sv_melee_balance->value) ? 25 : 10) : 8;\n'
        '\t\tKPX_VRMeleeHit (ent, head_angles, hand_off, has_hand_off, damage, 2, MOD_BLACKJACK);\n'
        '\t}\n'
        '}\n\n'
        '/*\n=================\nClientCommand\n'
    )
    text = replace_once(
        text,
        '/*\n=================\nClientCommand\n',
        vr_helpers,
        'gp_vr g_cmds.c VR helper commands',
    )
    text = replace_once(
        text,
        '\telse if (Q_stricmp (cmd, "reload") == 0)\n'
        '\t\tCmd_Reload_f (ent);\n',
        '\telse if (Q_stricmp (cmd, "reload") == 0)\n'
        '\t\tCmd_Reload_f (ent);\n'
        '\telse if (Q_stricmp (cmd, "vr_act_or_reload") == 0)\n'
        '\t\tCmd_VRActOrReload_f (ent);\n'
        '\telse if (Q_stricmp (cmd, "vr_left_trigger") == 0)\n'
        '\t\tCmd_VRLeftTrigger_f (ent);\n'
        '\telse if (Q_stricmp (cmd, "vr_melee") == 0)\n'
        '\t\tCmd_VRMelee_f (ent);\n',
        'gp_vr g_cmds.c ClientCommand dispatch',
    )
    return text


def gp_vr_patch_p_view_c(text):
    if 'KPX_VRSyncClientFrame' in text:
        return text
    vr_sync_fn = (
        'static int   kpx_vr_api_sent[256];\n'
        'static int   kpx_vr_last_fl[256];\n'
        'static int   kpx_vr_last_ef[256];\n'
        'static float kpx_vr_last_time = -1.0f;\n\n'
        'void KPX_VRResetClientSlot (edict_t *ent)\n'
        '{\n'
        '\tint slot;\n\n'
        '\tif (!ent || !g_edicts)\n'
        '\t\treturn;\n'
        '\tslot = (int)(ent - g_edicts) - 1;\n'
        '\tif (slot < 0 || slot >= 256)\n'
        '\t\treturn;\n'
        '\tkpx_vr_api_sent[slot] = 0;\n'
        '\tkpx_vr_last_fl[slot] = 0;\n'
        '\tkpx_vr_last_ef[slot] = 0;\n'
        '}\n\n'
        'static void KPX_VRSyncClientFrame (edict_t *ent)\n'
        '{\n'
        '\tint slot, cur_fl, cur_ef;\n\n'
        '\tif (!ent || !ent->inuse || !ent->client)\n'
        '\t\treturn;\n'
        '\tif (level.framenum <= 2 || level.time < kpx_vr_last_time - 0.05f || level.time > kpx_vr_last_time + 1.5f)\n'
        '\t{\n'
        '\t\tmemset (kpx_vr_api_sent, 0, sizeof(kpx_vr_api_sent));\n'
        '\t\tmemset (kpx_vr_last_fl, 0, sizeof(kpx_vr_last_fl));\n'
        '\t\tmemset (kpx_vr_last_ef, 0, sizeof(kpx_vr_last_ef));\n'
        '\t}\n'
        '\tkpx_vr_last_time = level.time;\n'
        '\tslot = (int)(ent - g_edicts) - 1;\n'
        '\tif (slot < 0 || slot >= 256)\n'
        '\t\treturn;\n'
        '\tif (deathmatch->value && !ent->client->kpx_client)\n'
        '\t\treturn;\n'
        '\tcur_ef = ent->client->resp.enterframe + 1;\n'
        '\tif (kpx_vr_last_ef[slot] != cur_ef)\n'
        '\t{\n'
        '\t\tkpx_vr_last_ef[slot] = cur_ef;\n'
        '\t\tkpx_vr_api_sent[slot] = 0;\n'
        '\t\tkpx_vr_last_fl[slot] = 0;\n'
        '\t}\n'
        '\tif (!kpx_vr_api_sent[slot])\n'
        '\t{\n'
        '\t\tkpx_vr_api_sent[slot] = 1;\n'
        '\t\tKPX_SendPatchCmdOne (ent, "\\x7Fp vrapi 1\\n");\n'
        '\t}\n'
        '\tcur_fl = (ent->health > 0 && ent->solid != SOLID_NOT && ent->client->flashlight) ? 2 : 1;\n'
        '\tif (kpx_vr_last_fl[slot] != cur_fl)\n'
        '\t{\n'
        '\t\tkpx_vr_last_fl[slot] = cur_fl;\n'
        '\t\tKPX_SendPatchCmdOne (ent, (cur_fl == 2) ? "\\x7Fp vrfl 1\\n" : "\\x7Fp vrfl 0\\n");\n'
        '\t}\n'
        '}\n\n'
        'void ClientEndServerFrame (edict_t *ent)\n'
    )
    text = replace_once(
        text,
        'void ClientEndServerFrame (edict_t *ent)\n',
        vr_sync_fn,
        'gp_vr p_view.c KPX_VRSyncClientFrame helper',
    )
    text = replace_once(
        text,
        '\tcurrent_player = ent;\n\tcurrent_client = ent->client;\n',
        '\tcurrent_player = ent;\n\tcurrent_client = ent->client;\n\tKPX_VRSyncClientFrame (ent);\n',
        'gp_vr p_view.c ClientEndServerFrame sync call',
    )
    return text


GP_VR_PATCHERS = {
    'g_cmds.c': gp_vr_patch_g_cmds_c,
    'p_view.c': gp_vr_patch_p_view_c,
}


def gp_fl_patch_g_local_h(text):
    if 'KPX_FL_ENCODE_OWNER' in text:
        return text
    return replace_once(
        text,
        'void KPX_ResetLevelState (void);\n',
        'void KPX_ResetLevelState (void);\n'
        '#define KPX_FL_FRAME_MAGIC 0x4C00\n'
        '#define KPX_FL_ENCODE_OWNER(entnum) (((entnum) > 0 && (entnum) < 1024) ? (KPX_FL_FRAME_MAGIC | ((entnum) & 0x03FF)) : 0)\n'
        'void KPX_ClearClientFlashlight (edict_t *ent);\n'
        'void KPX_FlashlightResetLevel (void);\n'
        'void KPX_FlashlightOnLoadLevel (void);\n'
        'void KPX_VRResetClientSlot (edict_t *ent);\n',
        'gp_fl g_local.h decls',
    )


def gp_fl_patch_g_main_c(text):
    if 'KPX_FlashlightResetLevel' in text:
        return text
    return replace_once(
        text,
        '\tkpx_last_bmwin[0] = 0;\n}',
        '\tkpx_last_bmwin[0] = 0;\n\tKPX_FlashlightResetLevel ();\n}',
        'gp_fl g_main.c KPX_ResetLevelState',
    )


def gp_fl_patch_p_weapon_c(text):
    if 'KPX_ClearClientFlashlight' in text:
        return text
    new_fl = (
        '/*\nThink_FlashLight\n*/\n'
        'static edict_t *kpx_fl_edicts[256];\n'
        'static float    kpx_fl_last_level_time = -1.0f;\n\n'
        'void KPX_FlashlightResetLevel (void)\n'
        '{\n'
        '\tmemset (kpx_fl_edicts, 0, sizeof(kpx_fl_edicts));\n'
        '\tkpx_fl_last_level_time = -1.0f;\n'
        '}\n\n'
        'void KPX_FlashlightOnLoadLevel (void)\n'
        '{\n'
        '\tint i;\n\n'
        '\tmemset (kpx_fl_edicts, 0, sizeof(kpx_fl_edicts));\n'
        '\tkpx_fl_last_level_time = level.time;\n'
        '\tif (!g_edicts)\n'
        '\t\treturn;\n'
        '\tfor (i = 1; i < globals.num_edicts; i++)\n'
        '\t{\n'
        '\t\tedict_t *ed = &g_edicts[i];\n'
        '\t\tint slot;\n'
        '\t\tif (!ed->inuse || !(ed->s.effects & EF_FLASHLIGHT))\n'
        '\t\t\tcontinue;\n'
        '\t\tif (!ed->owner || ed->owner < g_edicts + 1 || ed->owner > g_edicts + game.maxclients)\n'
        '\t\t\tcontinue;\n'
        '\t\tslot = (int)(ed->owner - g_edicts) - 1;\n'
        '\t\tif (slot < 0 || slot >= 256)\n'
        '\t\t\tcontinue;\n'
        '\t\tif (!kpx_fl_edicts[slot])\n'
        '\t\t\tkpx_fl_edicts[slot] = ed;\n'
        '\t\telse\n'
        '\t\t\tG_FreeEdict (ed);\n'
        '\t}\n'
        '}\n\n'
        'void KPX_ClearClientFlashlight (edict_t *ent)\n'
        '{\n'
        '\tint slot;\n'
        '\tedict_t *light;\n\n'
        '\tif (!ent || !g_edicts)\n'
        '\t\treturn;\n'
        '\tif (ent->client)\n'
        '\t\tent->client->flashlight = false;\n'
        '\tslot = (int)(ent - g_edicts) - 1;\n'
        '\tif (slot < 0 || slot >= 256)\n'
        '\t\treturn;\n'
        '\tlight = kpx_fl_edicts[slot];\n'
        '\tkpx_fl_edicts[slot] = NULL;\n'
        '\tif (light && light >= g_edicts && light < g_edicts + globals.num_edicts &&\n'
        '\t\tlight->inuse && light->owner == ent && (light->s.effects & EF_FLASHLIGHT))\n'
        '\t{\n'
        '\t\tG_FreeEdict (light);\n'
        '\t}\n'
        '}\n\n'
        'void Think_FlashLight (edict_t *ent)\n'
        '{\n'
        '\ttrace_t tr;\n'
        '\tvec3_t\tforward;\n'
        '\tvec3_t\tend;\n'
        '\tvec3_t\tmins, maxs;\n'
        '\tedict_t\t*light;\n'
        '\tvec3_t\tangles, origin;\n'
        '\tint\t\tslot;\n\n'
        '\tif (!ent || !ent->client || !g_edicts)\n'
        '\t\treturn;\n'
        '\tif (level.time < kpx_fl_last_level_time - 0.05f || level.time > kpx_fl_last_level_time + 2.0f)\n'
        '\t\tmemset (kpx_fl_edicts, 0, sizeof(kpx_fl_edicts));\n'
        '\tkpx_fl_last_level_time = level.time;\n\n'
        '\tslot = (int)(ent - g_edicts) - 1;\n'
        '\tif (slot < 0 || slot >= 256)\n'
        '\t\treturn;\n\n'
        '\tif (!ent->inuse || ent->health < 1 || ent->deadflag || ent->solid == SOLID_NOT || !ent->client->flashlight)\n'
        '\t{\n'
        '\t\tif (!ent->inuse || ent->health < 1 || ent->deadflag || ent->solid == SOLID_NOT)\n'
        '\t\t\tent->client->flashlight = false;\n'
        '\t\tlight = kpx_fl_edicts[slot];\n'
        '\t\tkpx_fl_edicts[slot] = NULL;\n'
        '\t\tif (light && light >= g_edicts && light < g_edicts + globals.num_edicts &&\n'
        '\t\t\tlight->inuse && light->owner == ent && (light->s.effects & EF_FLASHLIGHT))\n'
        '\t\t{\n'
        '\t\t\tG_FreeEdict (light);\n'
        '\t\t}\n'
        '\t\treturn;\n'
        '\t}\n\n'
        '\tVectorCopy (ent->client->v_angle, angles);\n'
        '\tVectorCopy (ent->s.origin, origin);\n'
        '\torigin[2] += ent->viewheight;\n'
        '\tAngleVectors (angles, forward, NULL, NULL);\n'
        '\tVectorCopy (origin, end);\n'
        '\tVectorMA (end, 8194, forward, end);\n\n'
        '\tVectorSet (mins, -2, -2, -2);\n'
        '\tVectorSet (maxs, 2, 2, 2);\n\n'
        '\ttr = gi.trace (origin, mins, maxs, end, ent, MASK_SHOT);\n\n'
        '\tif (((tr.ent) && (tr.ent->s.renderfx2 & RF2_SURF_ALPHA)) || ((tr.contents & MASK_ALPHA)))\n'
        '\t{\n'
        '\t\tvec3_t\tstart;\n'
        '\t\tVectorCopy (tr.endpos, start);\n'
        '\t\tVectorMA (start, 8, forward, start);\n'
        '\t\ttr = gi.trace (start, mins, maxs, end, ent, MASK_SHOT);\n'
        '\t}\n\n'
        '\tlight = kpx_fl_edicts[slot];\n'
        '\tif (!light || light < g_edicts || light >= g_edicts + globals.num_edicts ||\n'
        '\t\t!light->inuse || light->owner != ent || !(light->s.effects & EF_FLASHLIGHT))\n'
        '\t{\n'
        '\t\tlight = G_Spawn ();\n'
        '\t\tlight->classname = "flashlight";\n'
        '\t\tlight->owner = ent;\n'
        '\t\tkpx_fl_edicts[slot] = light;\n'
        '\t}\n\n'
        '\tVectorCopy (tr.endpos, light->s.origin);\n'
        '\tlight->owner = ent;\n'
        '\tlight->s.renderfx |= RF_BEAM;\n'
        '\tlight->s.effects |= EF_FLASHLIGHT;\n'
        '\tlight->s.frame = KPX_FL_ENCODE_OWNER((int)(ent - g_edicts));\n'
        '\tlight->nextthink = level.time + 0.5f;\n'
        '\tlight->think = G_FreeEdict;\n'
        '\tgi.linkentity (light);\n'
        '}'
    )
    old_fl = (
        '/*\nThink_FlashLight\n*/\n'
        'void Think_FlashLight (edict_t *ent)\n'
        '{\n\n'
        '\ttrace_t tr;\n'
        '\tvec3_t\tforward;\n'
        '\tvec3_t\tend;\n'
        '\tvec3_t\tmins, maxs;\n'
        '\tedict_t\t*light;\n'
        '\tvec3_t\tangles, origin;\n\n'
        '\tif (ent->health < 1)\n'
        '\t\treturn;\n\n'
        '\tif (ent->client->flashlight)\n'
        '\t{\n'
        '\t\tVectorCopy (ent->client->v_angle, angles);\n'
        '\t\tVectorCopy (ent->s.origin, origin);\n'
        '\t\tAngleVectors (angles, forward, NULL, NULL);\n'
        '\t\tVectorCopy (origin, end);\n'
        '\t\tVectorMA (end, 8194, forward, end);\n\n'
        '\t\tVectorSet (mins, -8, -8, -8 );\n'
        '\t\tVectorSet (maxs, 8, 8, 8);\n\n'
        '\t\ttr = gi.trace (ent->s.origin, mins, maxs, end, ent, MASK_SHOT);\n\n'
        '\t\tif (((tr.ent) && (tr.ent->s.renderfx2 & RF2_SURF_ALPHA)) || ((tr.contents & MASK_ALPHA))) \n'
        '\t\t{\n'
        '\t\t\tvec3_t\tstart;\n'
        '\t\t\tVectorCopy (tr.endpos, start);\n'
        '\t\t\tVectorMA (start, 8, forward, start);\n'
        '\t\t\ttr = gi.trace (start, mins, maxs, end, ent, MASK_SHOT);\n'
        '\t\t}\n\n'
        '\t\tlight = G_Spawn();\n'
        '\t\tVectorCopy (tr.endpos, light->s.origin);\n'
        '\t\tlight->s.renderfx |= RF_BEAM;\n'
        '\t\tlight->s.effects |= EF_FLASHLIGHT;\n'
        '\t\tlight->nextthink = level.time + 0.1;\n'
        '\t\tlight->think = G_FreeEdict;\n'
        '\t\tgi.linkentity (light);\n'
        '\t}\n\n\n'
        '}'
    )
    return replace_once_loose(text, old_fl, new_fl, 'gp_fl p_weapon.c Think_FlashLight')


def gp_fl_patch_g_ai_c(text):
    if 'KPX_FL_ENCODE_OWNER' in text:
        return text
    return replace_in_func(
        text,
        'void ai_runFLASHLIGHT ( edict_t *self, float dist )\n',
        '\tlight = G_Spawn();\n'
        '\tVectorCopy (tr.endpos, light->s.origin);\n'
        '\tlight->s.renderfx |= RF_BEAM;\n'
        '\tlight->s.effects |= EF_FLASHLIGHT;\n'
        '\tlight->nextthink = level.time + 0.1;\n',
        '\tlight = G_Spawn();\n'
        '\tVectorCopy (tr.endpos, light->s.origin);\n'
        '\tlight->s.renderfx |= RF_BEAM;\n'
        '\tlight->s.effects |= EF_FLASHLIGHT;\n'
        '\tlight->s.frame = KPX_FL_ENCODE_OWNER((int)(self - g_edicts));\n'
        '\tlight->nextthink = level.time + 0.1;\n',
        'gp_fl g_ai.c ai_runFLASHLIGHT owner tag',
    )


def gp_fl_patch_g_cmds_c(text):
    if 'KPX_ClearClientFlashlight' in text:
        return text
    return replace_once(
        text,
        'void Cmd_Flashlight_f (edict_t *ent)\n'
        '{\n'
        '\tif (ent->solid == SOLID_NOT)\n'
        '\t\treturn;\n'
        '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n'
        '\t\tent->client->flashlight = true;\n'
        '\telse\n'
        '\t\tent->client->flashlight = false;\n'
        '\tif (ent->client->kpx_client || !deathmatch->value)\n'
        '\t\tKPX_SendPatchCmdOne (ent, ent->client->flashlight ? "\\x7Fp vrfl 1\\n" : "\\x7Fp vrfl 0\\n");\n'
        '}\n',
        'void Cmd_Flashlight_f (edict_t *ent)\n'
        '{\n'
        '\tif (ent->solid == SOLID_NOT || ent->deadflag || ent->health < 1)\n'
        '\t{\n'
        '\t\tKPX_ClearClientFlashlight (ent);\n'
        '\t\tif (ent->client->kpx_client || !deathmatch->value)\n'
        '\t\t\tKPX_SendPatchCmdOne (ent, "\\x7Fp vrfl 0\\n");\n'
        '\t\treturn;\n'
        '\t}\n'
        '\tif (!ent->client->flashlight && ent->client->pers.inventory[ITEM_INDEX(FindItem("Flashlight"))])\n'
        '\t{\n'
        '\t\tent->client->flashlight = true;\n'
        '\t\tThink_FlashLight (ent);\n'
        '\t}\n'
        '\telse\n'
        '\t{\n'
        '\t\tKPX_ClearClientFlashlight (ent);\n'
        '\t}\n'
        '\tif (ent->client->kpx_client || !deathmatch->value)\n'
        '\t\tKPX_SendPatchCmdOne (ent, ent->client->flashlight ? "\\x7Fp vrfl 1\\n" : "\\x7Fp vrfl 0\\n");\n'
        '}\n',
        'gp_fl g_cmds.c Cmd_Flashlight_f',
    )


def gp_fl_patch_p_client_c(text):
    if 'KPX_ClearClientFlashlight' in text:
        return text
    text = replace_in_func(
        text,
        'void player_die (edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point, int mdx_part, int mdx_subobject)\n',
        '\tVectorClear (self->avelocity);\n',
        '\tVectorClear (self->avelocity);\n\tKPX_ClearClientFlashlight (self);\n',
        'gp_fl p_client.c player_die',
    )
    text = replace_in_func(
        text,
        'void PutClientInServer (edict_t *ent)\n',
        '\tSelectSpawnPoint (ent, spawn_origin, spawn_angles);\n',
        '\tKPX_ClearClientFlashlight (ent);\n\tSelectSpawnPoint (ent, spawn_origin, spawn_angles);\n',
        'gp_fl p_client.c PutClientInServer',
    )
    text = replace_in_func(
        text,
        'qboolean ClientConnect (edict_t *ent, char *userinfo)\n',
        '\tvalue = Info_ValueForKey (userinfo, "ip");\n',
        '\tKPX_VRResetClientSlot (ent);\n\tvalue = Info_ValueForKey (userinfo, "ip");\n',
        'gp_fl p_client.c ClientConnect',
    )
    text = replace_in_func(
        text,
        'void ClientDisconnect (edict_t *ent)\n',
        '\tif (!ent->client)\n\t\treturn;\n',
        '\tif (!ent->client)\n\t\treturn;\n\tKPX_ClearClientFlashlight (ent);\n\tKPX_VRResetClientSlot (ent);\n',
        'gp_fl p_client.c ClientDisconnect',
    )
    text = replace_once(
        text,
        '\tself->client->flashlight = false;\n',
        '\tKPX_ClearClientFlashlight (self);\n',
        'gp_fl p_client.c KPX_EnterDMSpectator',
    )
    return text


def gp_fl_patch_p_hud_c(text):
    if 'KPX_ClearClientFlashlight' in text:
        return text
    return replace_in_func(
        text,
        'void MoveClientToIntermission (edict_t *ent)\n',
        '\tent->solid = SOLID_NOT;\n',
        '\tent->solid = SOLID_NOT;\n\tKPX_ClearClientFlashlight (ent);\n',
        'gp_fl p_hud.c MoveClientToIntermission',
    )


def gp_fl_patch_p_view_c(text):
    if 'ent->solid != SOLID_NOT && ent->client->flashlight' in text:
        return text
    return replace_once(
        text,
        '\tcur_fl = (ent->health > 0 && ent->client->flashlight) ? 2 : 1;\n',
        '\tcur_fl = (ent->health > 0 && ent->solid != SOLID_NOT && ent->client->flashlight) ? 2 : 1;\n',
        'gp_fl p_view.c KPX_VRSyncClientFrame solid guard',
    )


GP_FLASHLIGHT_PATCHERS = {
    'g_local.h': gp_fl_patch_g_local_h,
    'g_main.c': gp_fl_patch_g_main_c,
    'gen/p_weapon.c': gp_fl_patch_p_weapon_c,
    'g_ai.c': gp_fl_patch_g_ai_c,
    'g_cmds.c': gp_fl_patch_g_cmds_c,
    'p_client.c': gp_fl_patch_p_client_c,
    'p_hud.c': gp_fl_patch_p_hud_c,
    'p_view.c': gp_fl_patch_p_view_c,
}

GP_DOORS_RELOAD_PATCHERS = {
    'g_cmds.c': gp_doors_patch_g_cmds_c,
    'p_client.c': gp_doors_patch_p_client_c,
    'g_func.c': gp_doors_patch_g_func_c,
}

GAMEPLAY_PATCHERS = {}


def _gp_register(table):
    for fname, fn in table.items():
        GAMEPLAY_PATCHERS.setdefault(fname, []).append(fn)


for _name in ('GP_WEAPONS_PATCHERS', 'GP_PLAYER_PATCHERS', 'GP_BAGMAN_PATCHERS', 'GP_DOORS_RELOAD_PATCHERS', 'GP_VR_PATCHERS', 'GP_FLASHLIGHT_PATCHERS'):
    if _name in globals():
        _gp_register(globals()[_name])


def _apply_chain(text, fns):
    for fn in fns:
        text = fn(text)
    return text


def main():
    parser = argparse.ArgumentParser(description='Apply KPX Layer B dual-ABI overlay to staged SDK + g_save.c.')
    parser.add_argument('--sdk', required=True, help='Target ragdoll SDK directory')
    parser.add_argument('--save', required=True, help='Target generated g_save.c')
    parser.add_argument('--pweapon', default='', help='Target generated p_weapon.c (optional, defaults to sibling of --save)')
    args = parser.parse_args()

    sdk_dir = Path(args.sdk)
    save_path = Path(args.save)
    pweapon_path = Path(args.pweapon) if args.pweapon else (save_path.parent / 'p_weapon.c')
    if not sdk_dir.is_dir():
        raise SystemExit(f'Missing SDK directory: {sdk_dir}')
    if not save_path.is_file():
        raise SystemExit(f'Missing g_save.c: {save_path}')

    patchers = {
        'g_local.h': patch_g_local_h,
        'voice.h': patch_voice_h,
        'voice.c': patch_voice_c,
        'g_main.c': patch_g_main_c,
        'g_phys.c': patch_g_phys_c,
        'g_utils.c': patch_g_utils_c,
        'g_misc.c': patch_g_misc_c,
        'g_spawn.c': patch_g_spawn_c,
        'g_target.c': patch_g_target_c,
        'g_cast.c': patch_g_cast_c,
        'g_chase.c': patch_g_chase_c,
        'g_ai_memory.c': patch_g_ai_memory_c,
        'g_ai_fight.c': patch_g_ai_fight_c,
        'g_ai.c': patch_g_ai_c,
        'g_ai_ents.c': patch_g_ai_ents_c,
        'g_combat.c': patch_g_combat_c,
        'g_trigger.c': patch_g_trigger_c,
        'g_joe_misc.c': patch_g_joe_misc_c,
        'ai_dog.c': patch_ai_dog_c,
        'ai_bum_sit.c': lambda t: replace_once(t, '\tif (deathmatch->value)\n', '\tif (!KPX_AllowDM_BumSit ())\n', 'ai_bum_sit.c SP_cast_bum_sit') if 'KPX_AllowDM_BumSit' not in t else t,
        'p_client.c': patch_p_client_c,
        'p_view.c': patch_p_view_c,
        'p_hud.c': patch_p_hud_c,
        'g_cmds.c': patch_g_cmds_c,
        'vehicles.c': patch_vehicles_c,
    }
    for cname in ('ai_bitch.c', 'ai_punk.c', 'ai_runt.c', 'ai_shorty.c', 'ai_thug.c', 'ai_thug_sit.c', 'ai_whore.c'):
        patchers[cname] = (
            lambda n: lambda t: replace_once(t, '\tif (deathmatch->value)\n', '\tif (!KPX_AllowDM_AllCast ())\n', f'{n} SP_cast') if 'KPX_AllowDM_AllCast' not in t else t
        )(cname)
    for fname, expected in CS_ITEMS_COUNTS.items():
        patchers[fname] = (
            lambda e, n: lambda t: replace_exact(t, 'CS_ITEMS+', 'KPX_CS_ITEMS()+', e, f'{n} CS_ITEMS') if 'KPX_CS_ITEMS()' not in t else t
        )(expected, fname)
    # KPX General + Bagman gameplay layers run after the base overlay of each file.
    for fname, fns in GAMEPLAY_PATCHERS.items():
        if fname == 'gen/p_weapon.c':
            continue
        base = patchers.get(fname, lambda t: t)
        patchers[fname] = (lambda b, fs: lambda t: _apply_chain(b(t), fs))(base, fns)

    updated = 0
    for fname, fn in patchers.items():
        fpath = sdk_dir / fname
        text, nl = read_norm(fpath)
        out = fn(text)
        if write_if_changed(fpath, out, nl):
            updated += 1

    stext, snl = read_norm(save_path)
    sout = patch_g_save_c(stext)
    if write_if_changed(save_path, sout, snl):
        updated += 1

    checked = len(patchers) + 1
    if pweapon_path.is_file():
        pwtext, pwnl = read_norm(pweapon_path)
        pwout = patch_p_weapon_c(pwtext)
        pwout = _apply_chain(pwout, GAMEPLAY_PATCHERS.get('gen/p_weapon.c', ()))
        if write_if_changed(pweapon_path, pwout, pwnl):
            updated += 1
        checked += 1

    print(f'kpx_game_overlay: {checked} files checked, {updated} updated')


if __name__ == '__main__':
    main()
