/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_kpxmenucore.c: Pure standalone core logic for Options -> KPX Features.
 * No engine, renderer, or OS-UI dependencies; directly unit-tested by kpxmenu_test.c.
 */
#include "cl_kpxmenucore.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef _WIN32
#define _snprintf snprintf
#endif

static int kpm_stricmp (const char *a, const char *b)
{
    unsigned char ca, cb;

    if (!a || !b)
        return (a == b) ? 0 : (a ? 1 : -1);
    while (*a || *b)
    {
        ca = (unsigned char)tolower((unsigned char)*a);
        cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb)
            return (int)ca - (int)cb;
        a++;
        b++;
    }
    return 0;
}

static int kpm_strnicmp (const char *a, const char *b, size_t n)
{
    size_t i;

    if (!a || !b)
        return (a == b) ? 0 : (a ? 1 : -1);
    for (i = 0; i < n; i++)
    {
        unsigned char ca = (unsigned char)tolower((unsigned char)a[i]);
        unsigned char cb = (unsigned char)tolower((unsigned char)b[i]);
        if (ca != cb)
            return (int)ca - (int)cb;
        if (ca == 0)
            return 0;
    }
    return 0;
}

static int kpm_contains_ci_n (const char *hay, const char *needle, size_t nlen)
{
    if (!needle || nlen == 0)
        return 1;
    if (!hay || !hay[0])
        return 0;
    for (; *hay; hay++)
    {
        if (kpm_strnicmp(hay, needle, nlen) == 0)
            return 1;
    }
    return 0;
}

static void kpm_copy_str (char *dst, int dst_size, const char *src)
{
    size_t len;

    if (!dst || dst_size <= 0)
        return;
    if (!src)
    {
        dst[0] = 0;
        return;
    }
    len = strlen(src);
    if ((int)len >= dst_size)
        len = (size_t)(dst_size - 1);
    memcpy(dst, src, len);
    dst[len] = 0;
}

static int kpm_paths_same (const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a || *b)
    {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
        if (tolower(ca) != tolower(cb))
            return 0;
        a++;
        b++;
    }
    return 1;
}

int KP_Menu_IsEligibleFeature (const kp_feature_t *f)
{
    if (!f)
        return 0;
    return (f->scope == KP_SCOPE_CLIENT || f->scope == KP_SCOPE_BOTH) ? 1 : 0;
}

int KP_Menu_CollectCategories (kp_menu_category_t *out_cats, int max_cats)
{
    int i, j, count, ncats = 0;

    if (!out_cats || max_cats <= 0)
        return 0;

    kpm_copy_str(out_cats[0].name, KP_MENU_CAT_NAME_LEN, "All");
    out_cats[0].count = 0;
    ncats = 1;

    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        const char *cat;
        int found = -1;

        if (!KP_Menu_IsEligibleFeature(f))
            continue;
        out_cats[0].count++;

        cat = (f->category && f->category[0]) ? f->category : "General";
        for (j = 1; j < ncats; j++)
        {
            if (kpm_stricmp(out_cats[j].name, cat) == 0)
            {
                found = j;
                break;
            }
        }
        if (found >= 0)
        {
            out_cats[found].count++;
        }
        else if (ncats < max_cats)
        {
            kpm_copy_str(out_cats[ncats].name, KP_MENU_CAT_NAME_LEN, cat);
            out_cats[ncats].count = 1;
            ncats++;
        }
    }

    return ncats;
}

int KP_Menu_FeatureMatchesFilter (const kp_feature_t *f, const char *category, const char *search)
{
    const char *cat;

    if (!KP_Menu_IsEligibleFeature(f))
        return 0;

    if (category && category[0] && kpm_stricmp(category, "All") != 0)
    {
        cat = (f->category && f->category[0]) ? f->category : "General";
        if (kpm_stricmp(cat, category) != 0)
            return 0;
    }

    if (search && search[0])
    {
        const char *p = search;
        while (*p)
        {
            const char *tok;
            size_t tlen = 0;

            while (*p == ' ' || *p == '\t')
                p++;
            if (!*p)
                break;
            tok = p;
            while (*p && *p != ' ' && *p != '\t')
            {
                p++;
                tlen++;
            }
            if (!kpm_contains_ci_n(f->label, tok, tlen) &&
                !kpm_contains_ci_n(f->cvar, tok, tlen) &&
                !kpm_contains_ci_n(f->category, tok, tlen) &&
                !kpm_contains_ci_n(f->description, tok, tlen) &&
                !kpm_contains_ci_n(f->contributor, tok, tlen))
                return 0;
        }
    }

    return 1;
}

int KP_Menu_FilterFeatures (const char *category, const char *search, int *out_indices, int max_out)
{
    int i, count, written = 0;

    if (!out_indices || max_out <= 0)
        return 0;

    count = KP_FeatureCount();
    for (i = 0; i < count && written < max_out; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        if (KP_Menu_FeatureMatchesFilter(f, category, search))
            out_indices[written++] = i;
    }

    return written;
}

int KP_Menu_ClampScroll (int scroll, int total_items, int visible_rows)
{
    int max_scroll;

    if (total_items <= 0 || visible_rows <= 0)
        return 0;
    max_scroll = total_items - visible_rows;
    if (max_scroll < 0)
        max_scroll = 0;
    if (scroll < 0)
        scroll = 0;
    if (scroll > max_scroll)
        scroll = max_scroll;
    return scroll;
}

int KP_Menu_EnsureSelVisible (int sel, int scroll, int total_items, int visible_rows)
{
    if (total_items <= 0 || visible_rows <= 0)
        return 0;
    if (sel < 0)
        sel = 0;
    if (sel >= total_items)
        sel = total_items - 1;
    if (sel < scroll)
        scroll = sel;
    else if (sel >= scroll + visible_rows)
        scroll = sel - visible_rows + 1;
    return KP_Menu_ClampScroll(scroll, total_items, visible_rows);
}

void KP_Menu_FormatDefaultLabel (const kp_feature_t *f, kp_preset_t active_preset, char *out, int out_size)
{
    kp_preset_t base;
    int preset_on;

    if (!out || out_size <= 0)
        return;
    out[0] = 0;
    if (!f)
        return;

    /* Use the active preset when Vanilla/Patched/Full KPX; fall back to Full KPX baseline when Custom. */
    if (active_preset == KP_PRESET_VANILLA ||
        active_preset == KP_PRESET_MODERN_ONLINE ||
        active_preset == KP_PRESET_EXT_FULL)
        base = active_preset;
    else
        base = KP_PRESET_EXT_FULL;

    preset_on = (f->preset_on_mask & (1u << (unsigned)base)) ? 1 : 0;

    if (KP_FeatureIsNumeric(f))
    {
        const char *val_str;
        if (!preset_on && f->val_off && f->val_off[0])
            val_str = f->val_off;
        else if (f->val_default && f->val_default[0])
            val_str = f->val_default;
        else if (f->val_off && f->val_off[0])
            val_str = f->val_off;
        else
            val_str = "0";
        _snprintf(out, (size_t)out_size, "default %s", val_str);
        out[out_size - 1] = 0;
    }
    else
    {
        kpm_copy_str(out, out_size, preset_on ? "default ON" : "default OFF");
    }
}

float KP_Menu_StepNumericValue (const kp_feature_t *f, float cur, int dir)
{
    float step, next;

    if (!f)
        return cur;
    step = (f->step > 0.0f) ? f->step : 1.0f;
    if (dir < 0)
    {
        if (f->min_val < 0.0f && cur <= 0.0f)
            next = f->min_val;
        else if (f->min_val < 0.0f && cur < step)
            next = 0.0f;
        else
            next = cur - step;
    }
    else if (dir > 0)
    {
        if (f->min_val < 0.0f && cur < 0.0f)
            next = 0.0f;
        else
            next = cur + step;
    }
    else
    {
        next = cur;
    }

    if (f->max_val > f->min_val)
    {
        if (next < f->min_val)
            next = f->min_val;
        if (next > f->max_val)
            next = f->max_val;
    }
    if (fabs((double)next) < 0.0005)
        next = 0.0f;
    return next;
}

const char *KP_Menu_ApplyDisplayLabel (kp_feat_apply_t apply)
{
    switch (apply)
    {
    case KP_APPLY_LIVE:    return "Live";
    case KP_APPLY_MAP:     return "Map Load";
    case KP_APPLY_VID:     return "Video Restart";
    case KP_APPLY_SND:     return "Audio Restart";
    case KP_APPLY_STARTUP: return "Next Launch";
    default:               return "Live";
    }
}

int KP_Menu_WrapText (const char *text, int max_chars, char out_lines[][KP_MENU_WRAP_LINE_LEN], int max_lines)
{
    int line_idx = 0;
    const char *p;

    if (!out_lines || max_lines <= 0 || max_chars <= 0)
        return 0;
    if (max_chars >= KP_MENU_WRAP_LINE_LEN)
        max_chars = KP_MENU_WRAP_LINE_LEN - 1;
    if (!text || !text[0])
    {
        out_lines[0][0] = 0;
        return 0;
    }

    p = text;
    while (*p && line_idx < max_lines)
    {
        int len, take, last_space;

        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;

        len = (int)strlen(p);
        if (len <= max_chars)
        {
            memcpy(out_lines[line_idx], p, (size_t)len);
            out_lines[line_idx][len] = 0;
            line_idx++;
            p += len;
            break;
        }

        if (line_idx == max_lines - 1)
        {
            /* Final line: fit as much as possible with clean "..." ellipsis */
            int lim = max_chars;
            if (lim > 3)
            {
                int cut = lim - 3;
                last_space = -1;
                for (take = 0; take <= cut; take++)
                {
                    if (p[take] == ' ' || p[take] == '\t')
                        last_space = take;
                }
                if (last_space >= cut / 2 && last_space > 0)
                    cut = last_space;
                while (cut > 0 && (p[cut - 1] == ' ' || p[cut - 1] == '\t'))
                    cut--;
                memcpy(out_lines[line_idx], p, (size_t)cut);
                out_lines[line_idx][cut] = '.';
                out_lines[line_idx][cut + 1] = '.';
                out_lines[line_idx][cut + 2] = '.';
                out_lines[line_idx][cut + 3] = 0;
            }
            else
            {
                memcpy(out_lines[line_idx], p, (size_t)lim);
                out_lines[line_idx][lim] = 0;
            }
            line_idx++;
            break;
        }

        last_space = -1;
        for (take = 0; take <= max_chars; take++)
        {
            if (p[take] == ' ' || p[take] == '\t')
                last_space = take;
        }
        if (last_space > 0)
            take = last_space;
        else
            take = max_chars;

        {
            int trimmed = take;
            while (trimmed > 0 && (p[trimmed - 1] == ' ' || p[trimmed - 1] == '\t'))
                trimmed--;
            memcpy(out_lines[line_idx], p, (size_t)trimmed);
            out_lines[line_idx][trimmed] = 0;
        }
        line_idx++;
        p += take;
    }

    return line_idx;
}

void KP_Menu_ApplyFeatureToProfile (kp_profile_t *prof, const char *cvar, const char *new_val, int is_bool_on)
{
    int idx;
    const kp_feature_t *f;

    if (!prof || !cvar || !cvar[0])
        return;
    idx = KP_FeatureFind(cvar);
    if (idx < 0)
        return;
    f = KP_FeatureGet(idx);
    if (!f)
        return;

    if (KP_FeatureIsNumeric(f))
    {
        float v;
        if (new_val && new_val[0])
            v = (float)atof(new_val);
        else if (is_bool_on)
            v = (float)atof(f->val_default ? f->val_default : f->val_on);
        else
            v = (float)atof(f->val_off);
        KP_ProfileSetFloat(prof, idx, v);
    }
    else
    {
        int on;
        if (new_val && new_val[0])
        {
            if (kpm_stricmp(new_val, f->val_on) == 0)
                on = 1;
            else if (kpm_stricmp(new_val, f->val_off) == 0)
                on = 0;
            else
                on = (atof(new_val) != 0.0) ? 1 : 0;
        }
        else
        {
            on = is_bool_on ? 1 : 0;
        }

        prof->enabled[idx] = on ? 1 : 0;
        prof->has_custom[idx] = 0;
        prof->custom_val[idx][0] = 0;

        /* When enabling r_bloom, also enable r_post auto-bypass so bloom actually renders. */
        if (on && kpm_stricmp(f->cvar, "r_bloom") == 0)
        {
            int post_idx = KP_FeatureFind("r_post");
            if (post_idx >= 0)
            {
                prof->enabled[post_idx] = 1;
                prof->has_custom[post_idx] = 0;
                prof->custom_val[post_idx][0] = 0;
            }
        }

        /* When enabling a dependent feature, enable its prerequisite chain so KP_ProfileNormalize preserves it. */
        if (on)
        {
            int cur_idx = idx;
            int hop;
            for (hop = 0; hop < 4; hop++)
            {
                const kp_feature_t *cf = KP_FeatureGet(cur_idx);
                int req_idx;
                if (!cf || !cf->requires_cvar)
                    break;
                req_idx = KP_FeatureFind(cf->requires_cvar);
                if (req_idx < 0)
                    break;
                prof->enabled[req_idx] = 1;
                prof->has_custom[req_idx] = 0;
                prof->custom_val[req_idx][0] = 0;
                cur_idx = req_idx;
            }
        }
    }

    KP_ProfileNormalize(prof);
}

void KP_Menu_ApplyPresetToProfile (kp_profile_t *prof, kp_preset_t preset)
{
    int i, count;
    unsigned bit;

    if (!prof)
        return;
    if (preset == KP_PRESET_VANILLA ||
        preset == KP_PRESET_MODERN_ONLINE ||
        preset == KP_PRESET_EXT_FULL)
    {
        bit = 1u << (unsigned)preset;
        count = KP_FeatureCount();
        for (i = 0; i < count; i++)
        {
            const kp_feature_t *f = KP_FeatureGet(i);
            prof->enabled[i] = (f && (f->preset_on_mask & bit)) ? 1 : 0;
            prof->has_custom[i] = 0;
            prof->custom_val[i][0] = 0;
        }
    }
    KP_ProfileNormalize(prof);
}

static long long kpm_file_mtime (const char *path)
{
    if (!path || !path[0])
        return 0;
#ifdef _WIN32
    {
        struct __stat64 st;
        if (_stat64(path, &st) == 0 && st.st_size > 0)
            return (long long)st.st_mtime;
    }
#else
    {
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 0)
            return (long long)st.st_mtime;
    }
#endif
    return 0;
}

static void kpm_load_or_init_profile (kp_profile_t *prof, const char *primary_path, const char *fallback_path)
{
    const char *first = primary_path;
    const char *second = fallback_path;

    if (primary_path && primary_path[0] && fallback_path && fallback_path[0]
        && !kpm_paths_same(primary_path, fallback_path))
    {
        long long mt_pri = kpm_file_mtime(primary_path);
        long long mt_fb = kpm_file_mtime(fallback_path);
        if (mt_fb > mt_pri)
        {
            first = fallback_path;
            second = primary_path;
        }
    }

    if (first && first[0] && KP_ProfileLoad(prof, first))
        return;
    if (second && second[0] && KP_ProfileLoad(prof, second))
        return;
    KP_ProfileInitPreset(prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
}

int KP_Menu_SyncFeatureToProfileFile (const char *profile_path, const char *cvar,
                                      const char *new_val, int is_bool_on,
                                      kp_profile_t *out_prof)
{
    kp_profile_t prof;
    int ok;

    if (!profile_path || !profile_path[0] || !cvar || !cvar[0])
        return 0;

    kpm_load_or_init_profile(&prof, profile_path, NULL);
    KP_Menu_ApplyFeatureToProfile(&prof, cvar, new_val, is_bool_on);
    ok = KP_ProfileSave(&prof, profile_path);
    if (out_prof)
        *out_prof = prof;
    return ok;
}

int KP_Menu_SyncPresetToProfileFile (const char *profile_path, kp_preset_t preset,
                                     kp_profile_t *out_prof)
{
    kp_profile_t prof;
    int ok;

    if (!profile_path || !profile_path[0])
        return 0;

    kpm_load_or_init_profile(&prof, profile_path, NULL);
    KP_Menu_ApplyPresetToProfile(&prof, preset);
    ok = KP_ProfileSave(&prof, profile_path);
    if (out_prof)
        *out_prof = prof;
    return ok;
}

int KP_Menu_SyncActiveProfile (const char *main_profile_path, const char *mod_profile_path,
                               const kp_profile_t *in_prof)
{
    int ok = 0;

    if (!in_prof)
        return 0;
    if (main_profile_path && main_profile_path[0])
        ok = KP_ProfileSave(in_prof, main_profile_path);
    if (mod_profile_path && mod_profile_path[0] &&
        (!main_profile_path || !main_profile_path[0] || !kpm_paths_same(main_profile_path, mod_profile_path)))
    {
        int ok2 = KP_ProfileSave(in_prof, mod_profile_path);
        if (!ok)
            ok = ok2;
    }
    return ok;
}

int KP_Menu_SyncFeatureChange (const char *main_profile_path, const char *mod_profile_path,
                               const char *cvar, const char *new_val, int is_bool_on,
                               kp_profile_t *out_prof)
{
    kp_profile_t prof;
    int ok;

    if (!cvar || !cvar[0])
        return 0;
    if ((!main_profile_path || !main_profile_path[0]) && (!mod_profile_path || !mod_profile_path[0]))
        return 0;

    kpm_load_or_init_profile(&prof, mod_profile_path, main_profile_path);
    KP_Menu_ApplyFeatureToProfile(&prof, cvar, new_val, is_bool_on);
    ok = KP_Menu_SyncActiveProfile(main_profile_path, mod_profile_path, &prof);
    if (out_prof)
        *out_prof = prof;
    return ok;
}

int KP_Menu_SyncPresetChange (const char *main_profile_path, const char *mod_profile_path,
                              kp_preset_t preset, kp_profile_t *out_prof)
{
    kp_profile_t prof;
    int ok;

    if ((!main_profile_path || !main_profile_path[0]) && (!mod_profile_path || !mod_profile_path[0]))
        return 0;

    kpm_load_or_init_profile(&prof, mod_profile_path, main_profile_path);
    KP_Menu_ApplyPresetToProfile(&prof, preset);
    ok = KP_Menu_SyncActiveProfile(main_profile_path, mod_profile_path, &prof);
    if (out_prof)
        *out_prof = prof;
    return ok;
}

/*
 * Live type-to-filter search input state machine:
 *   Returns 0 = ignored, 1 = focused only (e.g. '/' hotkey), 2 = query text changed.
 */
int KP_Menu_SearchHandleChar (char *buf, int buf_cap, int *io_len, int *io_focused, int ch)
{
    int len, focused;

    if (!buf || buf_cap <= 1 || !io_len || !io_focused)
        return 0;

    len = *io_len;
    if (len < 0)
        len = 0;
    if (len >= buf_cap)
        len = buf_cap - 1;
    buf[len] = '\0';
    *io_len = len;
    focused = (*io_focused != 0) ? 1 : 0;

    if (ch < 32 || ch >= 127 || ch == '`' || ch == '~')
        return 0;

    /* '/' focuses the search bar cleanly without inserting a leading slash. */
    if (ch == '/')
    {
        if (!focused || len == 0)
        {
            *io_focused = 1;
            return 1;
        }
    }

    /* Leading space toggles the selected feature rather than inserting whitespace. */
    if (ch == ' ' && (!focused || len == 0))
        return 0;

    *io_focused = 1;
    if (len + 1 < buf_cap)
    {
        buf[len++] = (char)ch;
        buf[len] = '\0';
        *io_len = len;
        return 2;
    }
    return 0;
}

int KP_Menu_SearchBackspace (char *buf, int *io_len, int *io_focused)
{
    if (!buf || !io_len || *io_len <= 0)
        return 0;
    (*io_len)--;
    buf[*io_len] = '\0';
    (void)io_focused;
    return 1;
}

int KP_Menu_SearchClear (char *buf, int *io_len, int *io_focused)
{
    int had = (io_len && *io_len > 0) ? 1 : 0;
    if (buf)
        buf[0] = '\0';
    if (io_len)
        *io_len = 0;
    if (io_focused)
        *io_focused = 0;
    return had;
}

/*
 * Two-step Escape handling:
 *   - If a search filter is active (*io_len > 0), clears it and returns 1 (stay in menu).
 *   - Otherwise clears focus and returns 0 (close menu).
 */
int KP_Menu_HandleEscape (char *buf, int *io_len, int *io_focused)
{
    if (io_len && *io_len > 0)
    {
        KP_Menu_SearchClear(buf, io_len, io_focused);
        return 1;
    }
    if (io_focused)
        *io_focused = 0;
    return 0;
}

/*
 * List navigation helper with safe bounds on empty and filtered lists:
 *   action: 0=UP, 1=DOWN, 2=PGUP, 3=PGDN, 4=HOME, 5=END, 6=CLAMP
 */
void KP_Menu_NavMove (int *io_sel, int *io_scroll, int total_items, int visible_rows, int action)
{
    int sel;

    if (!io_sel || !io_scroll)
        return;
    if (total_items <= 0)
    {
        *io_sel = 0;
        *io_scroll = 0;
        return;
    }
    if (visible_rows < 1)
        visible_rows = 1;

    sel = *io_sel;
    if (sel < 0)
        sel = 0;
    if (sel >= total_items)
        sel = total_items - 1;

    switch (action)
    {
    case 0: /* UP */
        sel = (sel - 1 + total_items) % total_items;
        break;
    case 1: /* DOWN */
        sel = (sel + 1) % total_items;
        break;
    case 2: /* PGUP */
        sel -= visible_rows;
        if (sel < 0)
            sel = 0;
        break;
    case 3: /* PGDN */
        sel += visible_rows;
        if (sel >= total_items)
            sel = total_items - 1;
        break;
    case 4: /* HOME */
        sel = 0;
        break;
    case 5: /* END */
        sel = total_items - 1;
        break;
    default: /* 6=CLAMP */
        break;
    }

    *io_sel = sel;
    *io_scroll = KP_Menu_EnsureSelVisible(sel, *io_scroll, total_items, visible_rows);
}

int KP_Menu_FeatureDiffersFromPreset (const kp_profile_t *prof, int fidx, kp_preset_t base_preset)
{
    const kp_feature_t *f;
    kp_preset_t base;
    unsigned bit;
    int want;

    if (!prof)
        return 0;
    f = KP_FeatureGet(fidx);
    if (!f)
        return 0;

    if (base_preset == KP_PRESET_VANILLA ||
        base_preset == KP_PRESET_MODERN_ONLINE ||
        base_preset == KP_PRESET_EXT_FULL)
        base = base_preset;
    else
        base = KP_PRESET_EXT_FULL;

    bit = 1u << (unsigned)base;
    want = (f->preset_on_mask & bit) ? 1 : 0;

    if (KP_FeatureIsNumeric(f))
    {
        const char *exp_str;
        float cur, expected;
        if (!want && f->val_off && f->val_off[0])
            exp_str = f->val_off;
        else if (f->val_default && f->val_default[0])
            exp_str = f->val_default;
        else
            exp_str = f->val_off;
        expected = exp_str ? (float)atof(exp_str) : 0.0f;
        cur = KP_ProfileGetFloat(prof, fidx);
        return (fabs((double)(cur - expected)) >= 0.0005) ? 1 : 0;
    }

    return ((prof->enabled[fidx] ? 1 : 0) != want) ? 1 : 0;
}

int KP_Menu_CountModifiedEligible (const kp_profile_t *prof, kp_preset_t base_preset)
{
    int i, total, diffs = 0;

    if (!prof)
        return 0;
    total = KP_FeatureCount();
    for (i = 0; i < total; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        if (!KP_Menu_IsEligibleFeature(f))
            continue;
        if (KP_Menu_FeatureDiffersFromPreset(prof, i, base_preset))
            diffs++;
    }
    return diffs;
}

kp_preset_t KP_Menu_ClosestPreset (const kp_profile_t *prof)
{
    static const kp_preset_t order[3] = {
        KP_PRESET_EXT_FULL,
        KP_PRESET_MODERN_ONLINE,
        KP_PRESET_VANILLA
    };
    kp_preset_t detected, best = KP_PRESET_EXT_FULL;
    int best_diffs = 0x7fffffff, i;

    if (!prof)
        return KP_PRESET_EXT_FULL;

    detected = KP_ProfileDetectPreset(prof);
    if (detected == KP_PRESET_VANILLA ||
        detected == KP_PRESET_MODERN_ONLINE ||
        detected == KP_PRESET_EXT_FULL)
        return detected;

    for (i = 0; i < 3; i++)
    {
        int d = KP_Menu_CountModifiedEligible(prof, order[i]);
        if (d < best_diffs)
        {
            best_diffs = d;
            best = order[i];
        }
    }
    return best;
}

void KP_Menu_FormatMatchCount (int shown, int total, int is_filtering, char *out, int out_size)
{
    (void)is_filtering;
    if (!out || out_size <= 0)
        return;
    if (shown < 0) shown = 0;
    if (total < 0) total = 0;
    _snprintf(out, (size_t)out_size, "%d / %d", shown, total);
    out[out_size - 1] = 0;
}
