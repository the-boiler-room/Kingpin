/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_kpxmenucore.h: Standalone pure-C core logic for the in-game KPX Features
 * modal window: feature eligibility, category aggregation, case-insensitive
 * filtering, scroll clamping, default-label formatting, word-wrapping, and
 * two-way active.cfg launcher profile synchronization.
 */
#ifndef CL_KPXMENUCORE_H
#define CL_KPXMENUCORE_H

#include "../qcommon/kp_features.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KP_MENU_MAX_CATEGORIES  32
#define KP_MENU_CAT_NAME_LEN    48
#define KP_MENU_WRAP_LINE_LEN   160

typedef struct {
    char    name[KP_MENU_CAT_NAME_LEN]; /* index 0 = "All", then unique categories in registry order */
    int     count;                      /* eligible (CLIENT / BOTH) feature count in this category */
} kp_menu_category_t;

/* Returns 1 if feature f belongs in the in-game client KPX Features menu (KP_SCOPE_CLIENT or KP_SCOPE_BOTH). */
int         KP_Menu_IsEligibleFeature (const kp_feature_t *f);

/* Collects "All" (index 0) plus every unique category from eligible features with counts. Returns category count. */
int         KP_Menu_CollectCategories (kp_menu_category_t *out_cats, int max_cats);

/* Returns 1 if feature f is eligible and matches category (NULL/""/"All" = any) and search substring
 * (case-insensitive against label, cvar, or description). */
int         KP_Menu_FeatureMatchesFilter (const kp_feature_t *f, const char *category, const char *search);

/* Populates out_indices[] with kp_features table indices matching category and search. Returns count written. */
int         KP_Menu_FilterFeatures (const char *category, const char *search, int *out_indices, int max_out);

/* Clamps scroll offset to [0, max(0, total_items - visible_rows)]. */
int         KP_Menu_ClampScroll (int scroll, int total_items, int visible_rows);

/* Adjusts scroll offset so row sel stays inside [scroll, scroll + visible_rows - 1], then clamps. */
int         KP_Menu_EnsureSelVisible (int sel, int scroll, int total_items, int visible_rows);

/* Formats the muted italic default indicator beside each row control:
 *   - Boolean features: "default ON" or "default OFF"
 *   - Numeric features: "default <val>"
 * Derived from active_preset when Vanilla/Patched/Full KPX, or Full KPX baseline when Custom. */
void        KP_Menu_FormatDefaultLabel (const kp_feature_t *f, kp_preset_t active_preset, char *out, int out_size);

/* Computes the next stepped numeric value for dir (-1 or +1), respecting -1 stock sentinels and [min_val, max_val]. */
float       KP_Menu_StepNumericValue (const kp_feature_t *f, float cur, int dir);

/* User-facing apply behavior label ("Live", "Map Load", "Video Restart", "Audio Restart", "Next Launch"). */
const char *KP_Menu_ApplyDisplayLabel (kp_feat_apply_t apply);

/* Word-wraps text cleanly across up to max_lines lines (each <= max_chars), adding "..." if truncated on the last line. */
int         KP_Menu_WrapText (const char *text, int max_chars, char out_lines[][KP_MENU_WRAP_LINE_LEN], int max_lines);

/* Mutates an in-memory profile for one feature change (walking requires_cvar when enabling a bool feature)
 * and runs KP_ProfileNormalize() so prof->preset updates accurately. */
void        KP_Menu_ApplyFeatureToProfile (kp_profile_t *prof, const char *cvar, const char *new_val, int is_bool_on);

/* Applies a preset (Vanilla / Patched / Full KPX) to prof while preserving ALL launcher-only fields
 * (target, gamedir, map, maxclients, port, extra_args, num_packs, pack_dirs, pack_enabled). */
void        KP_Menu_ApplyPresetToProfile (kp_profile_t *prof, kp_preset_t preset);

/* Loads existing active.cfg (or initializes Full KPX/Client if missing), applies one feature change while
 * preserving all launcher-only fields, normalizes & detects preset, and saves back to profile_path. */
int         KP_Menu_SyncFeatureToProfileFile (const char *profile_path, const char *cvar,
                                              const char *new_val, int is_bool_on,
                                              kp_profile_t *out_prof);

/* Loads existing active.cfg (or initializes Full KPX/Client if missing), applies preset while preserving
 * all launcher-only fields, normalizes, and saves back to profile_path. */
int         KP_Menu_SyncPresetToProfileFile (const char *profile_path, kp_preset_t preset,
                                             kp_profile_t *out_prof);

/* Saves an already-prepared profile to main_profile_path and (when non-empty and distinct) mod_profile_path. */
int         KP_Menu_SyncActiveProfile (const char *main_profile_path, const char *mod_profile_path,
                                       const kp_profile_t *in_prof);

/* Two-path sync helper for in-game feature toggles: loads existing profile from mod_profile_path (fallback
 * main_profile_path, fallback Full KPX), applies the feature change, and writes both main and mod active.cfg. */
int         KP_Menu_SyncFeatureChange (const char *main_profile_path, const char *mod_profile_path,
                                       const char *cvar, const char *new_val, int is_bool_on,
                                       kp_profile_t *out_prof);

/* Two-path sync helper for in-game preset selection: preserves launcher fields and writes both main and mod active.cfg. */
int         KP_Menu_SyncPresetChange (const char *main_profile_path, const char *mod_profile_path,
                                      kp_preset_t preset, kp_profile_t *out_prof);

#ifdef __cplusplus
}
#endif

#endif /* CL_KPXMENUCORE_H */
