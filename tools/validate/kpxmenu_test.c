/*
 * kpxmenu_test.c: Standalone unit tests for Options -> KPX Features core logic:
 *   - Eligible feature filtering & category aggregation
 *   - Case-insensitive search across label, cvar, and description
 *   - Scroll clamping & selection visibility
 *   - Default-label formatting across Full KPX, Patched, Vanilla, and Custom
 *   - Numeric stepping, apply labels, and footer word-wrapping
 *   - Two-way active.cfg profile sync (launcher field preservation, Custom divergence
 *     & preset restoration, KP_APPLY_STARTUP features, numeric float features,
 *     prerequisite chains, preset switching, and dual main+mod sync)
 */
#include "cl_kpxmenucore.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif

extern int         KP_Menu_SearchHandleChar (char *buf, int buf_cap, int *io_len, int *io_focused, int ch);
extern int         KP_Menu_SearchBackspace (char *buf, int *io_len, int *io_focused);
extern int         KP_Menu_SearchClear (char *buf, int *io_len, int *io_focused);
extern int         KP_Menu_HandleEscape (char *buf, int *io_len, int *io_focused);
extern void        KP_Menu_NavMove (int *io_sel, int *io_scroll, int total_items, int visible_rows, int action);
extern int         KP_Menu_FeatureDiffersFromPreset (const kp_profile_t *prof, int fidx, kp_preset_t base_preset);
extern int         KP_Menu_CountModifiedEligible (const kp_profile_t *prof, kp_preset_t base_preset);
extern kp_preset_t KP_Menu_ClosestPreset (const kp_profile_t *prof);
extern void        KP_Menu_FormatMatchCount (int shown, int total, int is_filtering, char *out, int out_size);

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static int idx_in_list (const int *list, int count, int target)
{
    int i;
    for (i = 0; i < count; i++)
        if (list[i] == target)
            return 1;
    return 0;
}

static void test_categories_and_eligibility (void)
{
    kp_menu_category_t cats[KP_MENU_MAX_CATEGORIES];
    int ncats = KP_Menu_CollectCategories(cats, KP_MENU_MAX_CATEGORIES);
    int i, j, sum = 0, manual_elig = 0, total = KP_FeatureCount();
    int found_gfx = 0, found_audio = 0, found_game = 0, found_crash = 0, found_ctrl = 0, found_net = 0;

    CHECK(ncats >= 6, "collected multiple feature categories");
    CHECK(strcmp(cats[0].name, "All") == 0, "category 0 is All");

    for (i = 0; i < total; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        if (f && (f->scope == KP_SCOPE_CLIENT || f->scope == KP_SCOPE_BOTH))
            manual_elig++;
    }
    CHECK(cats[0].count == manual_elig, "All count matches CLIENT+BOTH eligible count");
    CHECK(manual_elig > 50, "substantial number of eligible features");

    for (i = 1; i < ncats; i++)
    {
        CHECK(cats[i].count > 0, "every category has count > 0");
        sum += cats[i].count;
        if (strcmp(cats[i].name, "Graphics") == 0) found_gfx = 1;
        if (strcmp(cats[i].name, "Audio") == 0) found_audio = 1;
        if (strcmp(cats[i].name, "Gameplay") == 0) found_game = 1;
        if (strcmp(cats[i].name, "Crash") == 0) found_crash = 1;
        if (strcmp(cats[i].name, "Controls") == 0) found_ctrl = 1;
        if (strcmp(cats[i].name, "Network") == 0) found_net = 1;
        for (j = i + 1; j < ncats; j++)
            CHECK(strcmp(cats[i].name, cats[j].name) != 0, "no duplicate category names");
    }
    CHECK(sum == cats[0].count, "sum of category counts equals All count");
    CHECK(found_gfx && found_audio && found_game && found_crash && found_ctrl && found_net,
          "core categories Graphics/Audio/Gameplay/Crash/Controls/Network present");

    /* Verify kpded2-only and mmod-only features are excluded */
    {
        int i_comp = KP_FeatureFind("sv_compress");
        int i_gore = KP_FeatureFind("dm_gore");
        int i_bloom = KP_FeatureFind("r_bloom");
        CHECK(i_comp >= 0 && !KP_Menu_IsEligibleFeature(KP_FeatureGet(i_comp)), "kpded2 feature excluded");
        CHECK(i_gore >= 0 && !KP_Menu_IsEligibleFeature(KP_FeatureGet(i_gore)), "mmod feature excluded");
        CHECK(i_bloom >= 0 && KP_Menu_IsEligibleFeature(KP_FeatureGet(i_bloom)), "client feature eligible");
    }
}

static void test_filtering (void)
{
    kp_menu_category_t cats[KP_MENU_MAX_CATEGORIES];
    int ncats = KP_Menu_CollectCategories(cats, KP_MENU_MAX_CATEGORIES);
    int out[KP_MAX_FEATURES];
    int n, i, gfx_count = 0;
    int i_bloom = KP_FeatureFind("r_bloom");
    int i_pbr = KP_FeatureFind("r_pbr");
    int i_proj = KP_FeatureFind("r_flashlight_projected");
    int i_prec = KP_FeatureFind("sys_precisetiming");
    int i_armor = KP_FeatureFind("sv_respawn_armor");

    for (i = 1; i < ncats; i++)
        if (strcmp(cats[i].name, "Graphics") == 0)
            gfx_count = cats[i].count;

    n = KP_Menu_FilterFeatures("All", "", out, KP_MAX_FEATURES);
    CHECK(n == cats[0].count, "All + empty search returns all eligible features");

    n = KP_Menu_FilterFeatures(NULL, NULL, out, KP_MAX_FEATURES);
    CHECK(n == cats[0].count, "NULL category + NULL search returns all eligible features");

    n = KP_Menu_FilterFeatures("graphics", "", out, KP_MAX_FEATURES);
    CHECK(n == gfx_count && gfx_count > 10, "case-insensitive category filter returns Graphics count");
    CHECK(idx_in_list(out, n, i_bloom), "Graphics contains r_bloom");
    CHECK(!idx_in_list(out, n, i_armor), "Graphics does not contain Gameplay sv_respawn_armor");

    /* Search by label (case-insensitive) */
    n = KP_Menu_FilterFeatures("All", "POST-FRAME GLOW", out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_bloom), "search by label matches r_bloom");

    /* Search by cvar (case-insensitive) */
    n = KP_Menu_FilterFeatures("All", "R_PBR", out, KP_MAX_FEATURES);
    CHECK(n == 1 && out[0] == i_pbr, "search by exact cvar matches r_pbr");

    /* Search by description (case-insensitive) */
    n = KP_Menu_FilterFeatures("All", "queryperformancecounter", out, KP_MAX_FEATURES);
    CHECK(n == 1 && out[0] == i_prec, "search by description matches sys_precisetiming");

    n = KP_Menu_FilterFeatures("All", "doom 3", out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_proj), "search by description matches projected flashlight");

    /* Combined category + search */
    n = KP_Menu_FilterFeatures("Graphics", "flashlight", out, KP_MAX_FEATURES);
    CHECK(n >= 2 && idx_in_list(out, n, i_proj), "Graphics + flashlight finds flashlight features");

    n = KP_Menu_FilterFeatures("Audio", "flashlight", out, KP_MAX_FEATURES);
    CHECK(n == 0, "Audio + flashlight returns 0");

    n = KP_Menu_FilterFeatures("All", "zz_definitely_no_such_kpx_feature_999", out, KP_MAX_FEATURES);
    CHECK(n == 0, "non-matching search returns 0");
}

static void test_scroll_clamping (void)
{
    CHECK(KP_Menu_ClampScroll(-5, 100, 20) == 0, "negative scroll clamps to 0");
    CHECK(KP_Menu_ClampScroll(0, 100, 20) == 0, "zero scroll stays 0");
    CHECK(KP_Menu_ClampScroll(50, 100, 20) == 50, "mid scroll preserved");
    CHECK(KP_Menu_ClampScroll(95, 100, 20) == 80, "overscroll clamps to total - vis");
    CHECK(KP_Menu_ClampScroll(10, 12, 20) == 0, "scroll clamps to 0 when total < vis");
    CHECK(KP_Menu_ClampScroll(5, 0, 20) == 0, "empty list clamps to 0");
    CHECK(KP_Menu_ClampScroll(5, 20, 0) == 0, "zero visible rows clamps to 0");

    CHECK(KP_Menu_EnsureSelVisible(25, 0, 100, 20) == 6, "EnsureSelVisible scrolls down to reveal sel 25");
    CHECK(KP_Menu_EnsureSelVisible(3, 10, 100, 20) == 3, "EnsureSelVisible scrolls up to reveal sel 3");
    CHECK(KP_Menu_EnsureSelVisible(15, 10, 100, 20) == 10, "EnsureSelVisible leaves scroll unchanged when visible");
    CHECK(KP_Menu_EnsureSelVisible(99, 10, 100, 20) == 80, "EnsureSelVisible at end clamps cleanly");
}

static void test_default_labels (void)
{
    char buf[48];
    const kp_feature_t *f_bloom = KP_FeatureGet(KP_FeatureFind("r_bloom"));
    const kp_feature_t *f_pow2  = KP_FeatureGet(KP_FeatureFind("gl_pow2"));
    const kp_feature_t *f_hires = KP_FeatureGet(KP_FeatureFind("r_hires"));
    const kp_feature_t *f_outl  = KP_FeatureGet(KP_FeatureFind("sv_team_outline"));
    const kp_feature_t *f_abal  = KP_FeatureGet(KP_FeatureFind("sv_auto_balance"));
    const kp_feature_t *f_arm   = KP_FeatureGet(KP_FeatureFind("sv_respawn_armor"));

    CHECK(f_bloom && f_pow2 && f_hires && f_outl && f_abal && f_arm, "test features found");

    /* Full KPX defaults */
    KP_Menu_FormatDefaultLabel(f_bloom, KP_PRESET_EXT_FULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "default ON") == 0, "Full KPX: r_bloom -> default ON");
    KP_Menu_FormatDefaultLabel(f_pow2, KP_PRESET_EXT_FULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Full KPX: gl_pow2 -> default OFF");
    KP_Menu_FormatDefaultLabel(f_outl, KP_PRESET_EXT_FULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Full KPX: sv_team_outline -> default OFF");
    KP_Menu_FormatDefaultLabel(f_abal, KP_PRESET_EXT_FULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "default 1") == 0, "Full KPX: sv_auto_balance -> default 1");
    KP_Menu_FormatDefaultLabel(f_arm, KP_PRESET_EXT_FULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "default -1") == 0, "Full KPX: sv_respawn_armor -> default -1");

    /* Custom falls back to Full KPX baseline */
    KP_Menu_FormatDefaultLabel(f_bloom, KP_PRESET_CUSTOM, buf, sizeof(buf));
    CHECK(strcmp(buf, "default ON") == 0, "Custom: r_bloom -> default ON (Full KPX baseline)");
    KP_Menu_FormatDefaultLabel(f_pow2, KP_PRESET_CUSTOM, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Custom: gl_pow2 -> default OFF (Full KPX baseline)");
    KP_Menu_FormatDefaultLabel(f_abal, KP_PRESET_CUSTOM, buf, sizeof(buf));
    CHECK(strcmp(buf, "default 1") == 0, "Custom: sv_auto_balance -> default 1 (Full KPX baseline)");

    /* Vanilla defaults */
    KP_Menu_FormatDefaultLabel(f_bloom, KP_PRESET_VANILLA, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Vanilla: r_bloom -> default OFF");
    KP_Menu_FormatDefaultLabel(f_pow2, KP_PRESET_VANILLA, buf, sizeof(buf));
    CHECK(strcmp(buf, "default ON") == 0, "Vanilla: gl_pow2 -> default ON");
    KP_Menu_FormatDefaultLabel(f_abal, KP_PRESET_VANILLA, buf, sizeof(buf));
    CHECK(strcmp(buf, "default 0") == 0, "Vanilla: sv_auto_balance -> default 0");

    /* Patched defaults */
    KP_Menu_FormatDefaultLabel(f_hires, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
    CHECK(strcmp(buf, "default ON") == 0, "Patched: r_hires -> default ON");
    KP_Menu_FormatDefaultLabel(f_bloom, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Patched: r_bloom -> default OFF");
    KP_Menu_FormatDefaultLabel(f_pow2, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
    CHECK(strcmp(buf, "default OFF") == 0, "Patched: gl_pow2 -> default OFF");

    /* Preset-purity defaults for gl_anisotropy, m_interpolate, vr_laser, r_post, s_reverb */
    {
        const kp_feature_t *f_aniso = KP_FeatureGet(KP_FeatureFind("gl_anisotropy"));
        const kp_feature_t *f_mi    = KP_FeatureGet(KP_FeatureFind("m_interpolate"));
        const kp_feature_t *f_vrl   = KP_FeatureGet(KP_FeatureFind("vr_laser"));
        const kp_feature_t *f_rev   = KP_FeatureGet(KP_FeatureFind("s_reverb"));
        CHECK(f_aniso && f_mi && f_vrl && f_rev, "purity features found for default labels");
        KP_Menu_FormatDefaultLabel(f_aniso, KP_PRESET_VANILLA, buf, sizeof(buf));
        CHECK(strcmp(buf, "default 1") == 0, "Vanilla: gl_anisotropy -> default 1");
        KP_Menu_FormatDefaultLabel(f_aniso, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
        CHECK(strcmp(buf, "default 1") == 0, "Patched: gl_anisotropy -> default 1");
        KP_Menu_FormatDefaultLabel(f_aniso, KP_PRESET_EXT_FULL, buf, sizeof(buf));
        CHECK(strcmp(buf, "default 16") == 0, "Full KPX: gl_anisotropy -> default 16");
        KP_Menu_FormatDefaultLabel(f_mi, KP_PRESET_VANILLA, buf, sizeof(buf));
        CHECK(strcmp(buf, "default ON") == 0, "Vanilla: m_interpolate -> default ON");
        KP_Menu_FormatDefaultLabel(f_mi, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
        CHECK(strcmp(buf, "default OFF") == 0, "Patched: m_interpolate -> default OFF");
        KP_Menu_FormatDefaultLabel(f_vrl, KP_PRESET_EXT_FULL, buf, sizeof(buf));
        CHECK(strcmp(buf, "default OFF") == 0, "Full KPX: vr_laser -> default OFF");
        KP_Menu_FormatDefaultLabel(f_rev, KP_PRESET_VANILLA, buf, sizeof(buf));
        CHECK(strcmp(buf, "default 1") == 0, "Vanilla: s_reverb -> default 1");
        KP_Menu_FormatDefaultLabel(f_rev, KP_PRESET_MODERN_ONLINE, buf, sizeof(buf));
        CHECK(strcmp(buf, "default 2") == 0, "Patched: s_reverb -> default 2");
    }
}

static void test_numeric_step_and_wrap (void)
{
    const kp_feature_t *f_arm = KP_FeatureGet(KP_FeatureFind("sv_respawn_armor"));
    const kp_feature_t *f_abal = KP_FeatureGet(KP_FeatureFind("sv_auto_balance"));
    const kp_feature_t *f_clar = KP_FeatureGet(KP_FeatureFind("cl_autorecord"));
    char lines[2][KP_MENU_WRAP_LINE_LEN];
    int n;

    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_arm, -1.0f, +1) - 0.0f)) < 0.001, "armor -1 +1 -> 0");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_arm, 0.0f, +1) - 5.0f)) < 0.001, "armor 0 +1 -> 5");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_arm, 5.0f, -1) - 0.0f)) < 0.001, "armor 5 -1 -> 0");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_arm, 0.0f, -1) - (-1.0f))) < 0.001, "armor 0 -1 -> -1");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_arm, -1.0f, -1) - (-1.0f))) < 0.001, "armor -1 -1 clamps at -1");

    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_clar, 0.0f, -1) - (-1.0f))) < 0.001, "cl_autorecord 0 -1 -> -1 (no cap)");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_clar, -1.0f, +1) - 0.0f)) < 0.001, "cl_autorecord -1 +1 -> 0 (off)");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_clar, 0.0f, +1) - 5.0f)) < 0.001, "cl_autorecord 0 +1 -> 5");

    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_abal, 1.0f, +1) - 2.0f)) < 0.001, "autobal 1 +1 -> 2");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_abal, 2.0f, +1) - 2.0f)) < 0.001, "autobal 2 +1 clamps at 2");
    CHECK(fabs((double)(KP_Menu_StepNumericValue(f_abal, 0.0f, -1) - 0.0f)) < 0.001, "autobal 0 -1 clamps at 0");

    CHECK(strcmp(KP_Menu_ApplyDisplayLabel(KP_APPLY_LIVE), "Live") == 0, "apply Live");
    CHECK(strcmp(KP_Menu_ApplyDisplayLabel(KP_APPLY_MAP), "Map Load") == 0, "apply Map Load");
    CHECK(strcmp(KP_Menu_ApplyDisplayLabel(KP_APPLY_VID), "Video Restart") == 0, "apply Video Restart");
    CHECK(strcmp(KP_Menu_ApplyDisplayLabel(KP_APPLY_SND), "Audio Restart") == 0, "apply Audio Restart");
    CHECK(strcmp(KP_Menu_ApplyDisplayLabel(KP_APPLY_STARTUP), "Next Launch") == 0, "apply Next Launch");

    n = KP_Menu_WrapText("Short description.", 40, lines, 2);
    CHECK(n == 1 && strcmp(lines[0], "Short description.") == 0, "short text fits on 1 line");

    n = KP_Menu_WrapText("This is a longer description that should wrap cleanly onto two separate lines without breaking mid-word.", 40, lines, 2);
    CHECK(n == 2, "long text wraps into 2 lines");
    CHECK((int)strlen(lines[0]) <= 40 && (int)strlen(lines[1]) <= 40, "wrapped lines obey max_chars");
    CHECK(strstr(lines[1], "...") != NULL, "overflow past 2 lines gets clean ellipsis");
}

static void check_launcher_fields_preserved (const kp_profile_t *p, const char *ctx)
{
    CHECK(p->target == KP_TARGET_LISTEN, ctx);
    CHECK(strcmp(p->gamedir, "mmod") == 0, ctx);
    CHECK(strcmp(p->map, "team_fucked") == 0, ctx);
    CHECK(p->maxclients == 16, ctx);
    CHECK(p->port == 31512, ctx);
    CHECK(strcmp(p->extra_args, "+set r_maxfps 250 +set cl_maxfps 125") == 0, ctx);
    CHECK(p->num_packs == 3, ctx);
    CHECK(strcmp(p->pack_dirs[0], "hd_textures") == 0 && p->pack_enabled[0] == 1, ctx);
    CHECK(strcmp(p->pack_dirs[1], "custom_maps") == 0 && p->pack_enabled[1] == 0, ctx);
    CHECK(strcmp(p->pack_dirs[2], "sound_overhaul") == 0 && p->pack_enabled[2] == 1, ctx);
}

static void test_profile_sync_roundtrip (void)
{
    const char *p_main = "kpxmenu_test_main_active.cfg";
    const char *p_mod  = "kpxmenu_test_mod_active.cfg";
    const char *p_new  = "kpxmenu_test_new_active.cfg";
    kp_profile_t seed, out, reloaded, reloaded_mod;
    int i_bloom = KP_FeatureFind("r_bloom");
    int i_ew = KP_FeatureFind("kp_extlimits_world");
    int i_eg = KP_FeatureFind("kp_extlimits_game");
    int i_zf = KP_FeatureFind("kp_zfar");
    int i_arm = KP_FeatureFind("sv_respawn_armor");

    remove(p_main);
    remove(p_mod);
    remove(p_new);

    /* 1. Seed active.cfg with launcher-specific metadata and packs */
    KP_ProfileInitPreset(&seed, KP_PRESET_EXT_FULL, KP_TARGET_LISTEN);
    strcpy(seed.gamedir, "mmod");
    strcpy(seed.map, "team_fucked");
    seed.maxclients = 16;
    seed.port = 31512;
    strcpy(seed.extra_args, "+set r_maxfps 250 +set cl_maxfps 125");
    seed.num_packs = 3;
    strcpy(seed.pack_dirs[0], "hd_textures");    seed.pack_enabled[0] = 1;
    strcpy(seed.pack_dirs[1], "custom_maps");    seed.pack_enabled[1] = 0;
    strcpy(seed.pack_dirs[2], "sound_overhaul"); seed.pack_enabled[2] = 1;
    CHECK(KP_ProfileSave(&seed, p_main) == 1, "saved initial seeded active.cfg");

    /* 2. Toggle r_bloom OFF -> switches to Custom, preserves all launcher metadata */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "r_bloom", "0", 0, &out) == 1, "sync r_bloom=0 succeeded");
    CHECK(out.enabled[i_bloom] == 0, "returned prof has r_bloom=0");
    CHECK(out.preset == KP_PRESET_CUSTOM, "diverging from Full KPX switches preset to Custom");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded active.cfg after r_bloom=0");
    CHECK(reloaded.enabled[i_bloom] == 0, "reloaded active.cfg has r_bloom=0");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_CUSTOM, "reloaded preset is Custom");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after bool toggle OFF");

    /* 3. Toggle r_bloom BACK ON -> restores Full KPX preset cleanly */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "r_bloom", "1", 1, &out) == 1, "sync r_bloom=1 succeeded");
    CHECK(out.enabled[i_bloom] == 1 && out.preset == KP_PRESET_EXT_FULL, "toggling back restores Full KPX");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded active.cfg after r_bloom=1");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_EXT_FULL, "reloaded preset restored to Full KPX");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after bool toggle back ON");

    /* 4. Startup-only (KP_APPLY_STARTUP) feature & prerequisite cascade round-trip */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "kp_extlimits_world", "0", 0, &out) == 1,
          "sync KP_APPLY_STARTUP kp_extlimits_world=0 succeeded");
    CHECK(out.enabled[i_ew] == 0 && out.enabled[i_eg] == 0 && out.enabled[i_zf] == 0,
          "disabling kp_extlimits_world cascades to kp_extlimits_game and kp_zfar");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded after startup toggle");
    CHECK(reloaded.enabled[i_ew] == 0 && reloaded.enabled[i_eg] == 0, "reloaded startup feature OFF");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after startup toggle");

    /* Re-enabling kp_extlimits_game automatically enables its prerequisite kp_extlimits_world */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "kp_extlimits_game", "1", 1, &out) == 1,
          "sync kp_extlimits_game=1 succeeded");
    CHECK(out.enabled[i_eg] == 1 && out.enabled[i_ew] == 1,
          "enabling dependent startup feature enables requires_cvar prerequisite");
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "kp_zfar", "32768", 1, &out) == 1,
          "sync kp_zfar=32768 restores Full KPX");
    CHECK(out.preset == KP_PRESET_EXT_FULL, "all Layer A/B re-enabled restores Full KPX");

    /* 5. Numeric float feature sync & restoration */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "sv_respawn_armor", "25", 1, &out) == 1,
          "sync numeric sv_respawn_armor=25 succeeded");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded after numeric sync");
    CHECK(reloaded.has_custom[i_arm] == 1 && fabs((double)(KP_ProfileGetFloat(&reloaded, i_arm) - 25.0f)) < 0.001,
          "numeric custom value 25 round-tripped");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_CUSTOM, "numeric override switches preset to Custom");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after numeric edit");

    CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "sv_respawn_armor", "-1", 1, &out) == 1,
          "sync numeric sv_respawn_armor=-1 restores default");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded after numeric reset");
    CHECK(reloaded.has_custom[i_arm] == 0 && fabs((double)(KP_ProfileGetFloat(&reloaded, i_arm) - (-1.0f))) < 0.001,
          "numeric default -1 cleared has_custom");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_EXT_FULL, "resetting numeric value restores Full KPX");

    /* 6. Preset switch preserves all launcher-only fields */
    CHECK(KP_Menu_SyncPresetToProfileFile(p_main, KP_PRESET_VANILLA, &out) == 1, "sync preset Vanilla succeeded");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded after Vanilla preset");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_VANILLA, "reloaded preset is Vanilla");
    CHECK(reloaded.enabled[i_bloom] == 0, "Vanilla turns r_bloom off");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after Vanilla preset");

    CHECK(KP_Menu_SyncPresetToProfileFile(p_main, KP_PRESET_EXT_FULL, &out) == 1, "sync preset Full KPX succeeded");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1, "reloaded after Full KPX preset");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_EXT_FULL, "reloaded preset is Full KPX");
    check_launcher_fields_preserved(&reloaded, "launcher fields preserved after Full KPX preset");

    /* 7. Dual main + mod active.cfg sync */
    CHECK(KP_Menu_SyncFeatureChange(p_main, p_mod, "r_bloom", "0", 0, &out) == 1, "dual-path sync succeeded");
    CHECK(KP_ProfileLoad(&reloaded, p_main) == 1 && KP_ProfileLoad(&reloaded_mod, p_mod) == 1,
          "both main and mod active.cfg written");
    CHECK(reloaded.enabled[i_bloom] == 0 && reloaded_mod.enabled[i_bloom] == 0, "both paths reflect r_bloom=0");
    check_launcher_fields_preserved(&reloaded, "main active.cfg preserves launcher fields");
    check_launcher_fields_preserved(&reloaded_mod, "mod active.cfg preserves launcher fields");

    /* 8. Sync when active.cfg does not exist yet initializes cleanly from Full KPX */
    CHECK(KP_Menu_SyncFeatureToProfileFile(p_new, "r_bloom", "0", 0, &out) == 1, "sync creates missing active.cfg");
    CHECK(KP_ProfileLoad(&reloaded, p_new) == 1, "reloaded newly created active.cfg");
    CHECK(reloaded.target == KP_TARGET_CLIENT && reloaded.enabled[i_bloom] == 0,
          "new active.cfg defaults to client target with toggled feature");
    CHECK(KP_ProfileDetectPreset(&reloaded) == KP_PRESET_CUSTOM, "new active.cfg with toggle is Custom");

    /* 9. Custom cliff elimination: Full KPX -> Custom keeps kp_client_kpx_opts=1; Patched -> Custom keeps 0 */
    {
        int i_kpxopts = KP_FeatureFind("kp_client_kpx_opts");
        int i_hurt = KP_FeatureFind("cl_hurt_indicator");
        CHECK(i_kpxopts >= 0 && i_hurt >= 0, "kp_client_kpx_opts and cl_hurt_indicator present");
        CHECK(KP_Menu_SyncPresetToProfileFile(p_main, KP_PRESET_MODERN_ONLINE, &out) == 1, "reset p_main to Patched");
        CHECK(out.enabled[i_kpxopts] == 0, "Patched sets kp_client_kpx_opts=0");
        CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "cl_hurt_indicator", "1", 1, &out) == 1, "toggle cl_hurt_indicator in Patched");
        CHECK(out.preset == KP_PRESET_CUSTOM && out.enabled[i_kpxopts] == 0,
              "Patched -> Custom preserves kp_client_kpx_opts=0 (no Custom cliff)");

        CHECK(KP_Menu_SyncPresetToProfileFile(p_main, KP_PRESET_EXT_FULL, &out) == 1, "reset p_main to Full KPX");
        CHECK(out.enabled[i_kpxopts] == 1, "Full KPX sets kp_client_kpx_opts=1");
        CHECK(KP_Menu_SyncFeatureToProfileFile(p_main, "cl_hurt_indicator", "0", 0, &out) == 1, "toggle cl_hurt_indicator in Full KPX");
        CHECK(out.preset == KP_PRESET_CUSTOM && out.enabled[i_kpxopts] == 1,
              "Full KPX -> Custom preserves kp_client_kpx_opts=1 (no Custom cliff)");
    }

    /* 10. mtime-based two-way sync: newer main/active.cfg wins over older mod/active.cfg (F-09) */
    {
        kp_profile_t p_v, p_f;
#ifdef _WIN32
        struct _utimbuf tb_old, tb_new;
#else
        struct utimbuf tb_old, tb_new;
#endif
        KP_ProfileInitPreset(&p_v, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
        KP_ProfileInitPreset(&p_f, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        CHECK(KP_ProfileSave(&p_v, p_mod) == 1, "write stale Vanilla mod active.cfg");
        CHECK(KP_ProfileSave(&p_f, p_main) == 1, "write newer Full KPX main active.cfg");
        tb_old.actime = tb_old.modtime = 1700000000;
        tb_new.actime = tb_new.modtime = 1700003600;
#ifdef _WIN32
        _utime(p_mod, &tb_old);
        _utime(p_main, &tb_new);
#else
        utime(p_mod, &tb_old);
        utime(p_main, &tb_new);
#endif
        CHECK(KP_Menu_SyncFeatureChange(p_main, p_mod, "cl_hurt_indicator", "0", 0, &out) == 1,
              "mtime-aware dual sync succeeds");
        CHECK(out.enabled[i_bloom] == 1,
              "newer main active.cfg (Full KPX) wins over older mod active.cfg (Vanilla)");
    }

    remove(p_main);
    remove("kpxmenu_test_main_active.cfg.bak");
    remove(p_mod);
    remove("kpxmenu_test_mod_active.cfg.bak");
    remove(p_new);
    remove("kpxmenu_test_new_active.cfg.bak");
}

static void test_live_search_escape_nav_and_status (void)
{
    char search[16];
    int slen = 0, focused = 0;
    int out[KP_MAX_FEATURES];
    int n, total_elig;
    int sel = 0, scroll = 0;
    int i_bloom = KP_FeatureFind("r_bloom");
    int i_proj  = KP_FeatureFind("r_flashlight_projected");
    int i_ogg   = KP_FeatureFind("ogg_enable");
    int i_arm   = KP_FeatureFind("sv_respawn_armor");
    char mcnt[32];
    kp_profile_t prof;

    search[0] = '\0';
    total_elig = KP_Menu_FilterFeatures("All", "", out, KP_MAX_FEATURES);
    CHECK(total_elig > 100, "eligible feature count > 100");

    /* 1. Multi-token search across label/cvar/category/description/contributor + whitespace-only query */
    n = KP_Menu_FilterFeatures("All", "   \t  ", out, KP_MAX_FEATURES);
    CHECK(n == total_elig, "whitespace-only query matches all eligible features");

    n = KP_Menu_FilterFeatures("All", "graphics bloom", out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_bloom), "multi-token 'graphics bloom' matches r_bloom");

    n = KP_Menu_FilterFeatures("All", "spotlight doom", out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_proj), "multi-token 'spotlight doom' matches r_flashlight_projected");

    n = KP_Menu_FilterFeatures("All", "bloom audio_no_such_token", out, KP_MAX_FEATURES);
    CHECK(n == 0, "multi-token search requires ALL tokens to match");

    /* 2. '/' focuses search bar without inserting '/', leading space ignored, console keys ignored */
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, ' ') == 0 && !focused && slen == 0,
          "leading space while unfocused is ignored");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, '`') == 0 && !focused,
          "console backtick is ignored");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, '~') == 0 && !focused,
          "tilde is ignored");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 1) == 0 && !focused,
          "control chars are ignored");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, '/') == 1 && focused && slen == 0 && search[0] == '\0',
          "'/' focuses search without inserting slash");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, '/') == 1 && focused && slen == 0,
          "second '/' on empty search keeps focus without inserting slash");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, ' ') == 0 && slen == 0,
          "leading space on focused empty search is ignored");

    /* 3. Typing printable chars filters in real time, mid-query space and '/' allowed */
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'b') == 2, "type 'b'");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'l') == 2, "type 'l'");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'o') == 2, "type 'o'");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'o') == 2, "type 'o'");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'm') == 2, "type 'm'");
    CHECK(strcmp(search, "bloom") == 0 && slen == 5 && focused == 1, "search buffer holds 'bloom'");

    n = KP_Menu_FilterFeatures("All", search, out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_bloom), "live filter 'bloom' finds r_bloom");

    /* Mid-query space works for multi-token filtering */
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, ' ') == 2 && strcmp(search, "bloom ") == 0,
          "mid-query space appended cleanly");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'q') == 2 && strcmp(search, "bloom q") == 0,
          "second token char 'q' appended");
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'z') == 2 && strcmp(search, "bloom qz") == 0,
          "second token char 'z' appended");
    CHECK(KP_Menu_FilterFeatures("All", search, out, KP_MAX_FEATURES) == 0,
          "'bloom qz' narrows to 0 matches");

    /* 4. Backspace deletes last chars and restores matches without losing focus */
    CHECK(KP_Menu_SearchBackspace(search, &slen, &focused) == 1 && strcmp(search, "bloom q") == 0 && slen == 7 && focused == 1,
          "Backspace deletes 'z' and preserves focus");
    CHECK(KP_Menu_SearchBackspace(search, &slen, &focused) == 1 && strcmp(search, "bloom ") == 0 && slen == 6 && focused == 1,
          "Backspace deletes 'q' and preserves focus");
    CHECK(KP_Menu_SearchBackspace(search, &slen, &focused) == 1 && strcmp(search, "bloom") == 0 && slen == 5,
          "Backspace deletes trailing space");
    n = KP_Menu_FilterFeatures("All", search, out, KP_MAX_FEATURES);
    CHECK(n >= 1 && idx_in_list(out, n, i_bloom), "matches restored after Backspace");

    /* 5. Escape clears active search filter FIRST (returns 1), second Escape exits menu (returns 0) */
    CHECK(KP_Menu_HandleEscape(search, &slen, &focused) == 1, "first Esc clears active search filter");
    CHECK(slen == 0 && search[0] == '\0' && focused == 0, "Esc cleared buffer, length, and focus");
    CHECK(KP_Menu_HandleEscape(search, &slen, &focused) == 0, "second Esc signals close menu");

    /* Typing printable char directly while unfocused auto-focuses and appends */
    CHECK(KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'p') == 2 && focused == 1 && strcmp(search, "p") == 0,
          "printable char while unfocused auto-focuses and filters");
    CHECK(KP_Menu_SearchClear(search, &slen, &focused) == 1 && slen == 0 && !focused, "SearchClear resets non-empty search");
    CHECK(KP_Menu_SearchClear(search, &slen, &focused) == 0, "SearchClear on empty returns 0");
    CHECK(KP_Menu_SearchBackspace(search, &slen, &focused) == 0 && slen == 0, "Backspace on empty search is safe no-op");

    /* Capacity clamp: never overflows small search buffer */
    {
        int k;
        for (k = 0; k < 25; k++)
            KP_Menu_SearchHandleChar(search, (int)sizeof(search), &slen, &focused, 'a');
        CHECK(slen == (int)sizeof(search) - 1 && search[sizeof(search) - 1] == '\0',
              "search buffer strictly bounded by buf_cap - 1");
        KP_Menu_SearchClear(search, &slen, &focused);
    }

    /* 6. Navigation bounds on empty (0), single-item (1), and multi-item filtered lists */
    sel = 5; scroll = 3;
    KP_Menu_NavMove(&sel, &scroll, 0, 10, 0); /* UP on empty */
    CHECK(sel == 0 && scroll == 0, "UP on empty list clamps sel=0, scroll=0");
    KP_Menu_NavMove(&sel, &scroll, 0, 10, 1); /* DOWN on empty */
    CHECK(sel == 0 && scroll == 0, "DOWN on empty list clamps sel=0, scroll=0");
    KP_Menu_NavMove(&sel, &scroll, 0, 10, 5); /* END on empty */
    CHECK(sel == 0 && scroll == 0, "END on empty list clamps sel=0, scroll=0");

    /* Single-item filtered result */
    sel = 4; scroll = 2;
    KP_Menu_NavMove(&sel, &scroll, 1, 10, 1); /* DOWN wraps 0 -> 0 */
    CHECK(sel == 0 && scroll == 0, "DOWN on 1-item list stays at 0");
    KP_Menu_NavMove(&sel, &scroll, 1, 10, 0); /* UP wraps 0 -> 0 */
    CHECK(sel == 0 && scroll == 0, "UP on 1-item list stays at 0");

    /* Multi-item filtered list (12 items, 5 visible rows) */
    sel = 0; scroll = 0;
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 0); /* UP wraps 0 -> 11 */
    CHECK(sel == 11 && scroll == 7, "UP from 0 wraps to last item and scrolls to bottom");
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 1); /* DOWN wraps 11 -> 0 */
    CHECK(sel == 0 && scroll == 0, "DOWN from last item wraps to 0 and scrolls to top");
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 3); /* PGDN 0 -> 5 */
    CHECK(sel == 5 && scroll == 1, "PGDN advances by visible_rows and reveals sel");
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 5); /* END -> 11 */
    CHECK(sel == 11 && scroll == 7, "END jumps to last item");
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 2); /* PGUP 11 -> 6 */
    CHECK(sel == 6 && scroll == 6, "PGUP steps up cleanly");
    KP_Menu_NavMove(&sel, &scroll, 12, 5, 4); /* HOME -> 0 */
    CHECK(sel == 0 && scroll == 0, "HOME jumps to 0");

    /* 7. Clean status cues: match count formatting, modified-from-preset count, closest preset */
    KP_Menu_FormatMatchCount(4, total_elig, 1, mcnt, sizeof(mcnt));
    CHECK(strncmp(mcnt, "4 / ", 4) == 0 && atoi(mcnt + 4) == total_elig, "match count formats as 'X / N'");
    KP_Menu_FormatMatchCount(0, total_elig, 1, mcnt, sizeof(mcnt));
    CHECK(strncmp(mcnt, "0 / ", 4) == 0, "zero match count formats cleanly");

    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    CHECK(KP_Menu_CountModifiedEligible(&prof, KP_PRESET_EXT_FULL) == 0, "pure Full KPX has 0 modified features");
    CHECK(KP_Menu_ClosestPreset(&prof) == KP_PRESET_EXT_FULL, "closest preset for Full KPX is Full KPX");

    KP_Menu_ApplyFeatureToProfile(&prof, "r_bloom", "0", 0);
    CHECK(KP_Menu_FeatureDiffersFromPreset(&prof, i_bloom, KP_PRESET_EXT_FULL) == 1, "r_bloom=0 differs from Full KPX");
    CHECK(KP_Menu_CountModifiedEligible(&prof, KP_PRESET_EXT_FULL) == 1, "1 modified feature after toggling r_bloom");
    CHECK(KP_Menu_ClosestPreset(&prof) == KP_PRESET_EXT_FULL, "closest preset stays Full KPX after 1 tweak");

    KP_Menu_ApplyFeatureToProfile(&prof, "sv_respawn_armor", "25", 1);
    CHECK(KP_Menu_FeatureDiffersFromPreset(&prof, i_arm, KP_PRESET_EXT_FULL) == 1, "numeric sv_respawn_armor=25 differs from Full KPX");
    CHECK(KP_Menu_CountModifiedEligible(&prof, KP_PRESET_EXT_FULL) == 2, "2 modified features after bool + numeric tweak");

    KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
    CHECK(KP_Menu_CountModifiedEligible(&prof, KP_PRESET_VANILLA) == 0, "pure Vanilla has 0 modified features");
    KP_Menu_ApplyFeatureToProfile(&prof, "ogg_enable", "1", 1);
    CHECK(KP_Menu_FeatureDiffersFromPreset(&prof, i_ogg, KP_PRESET_VANILLA) == 1, "ogg_enable=1 differs from Vanilla");
    CHECK(KP_Menu_CountModifiedEligible(&prof, KP_PRESET_VANILLA) == 1, "Vanilla + 1 tweak reports 1 modified feature");
    CHECK(KP_Menu_ClosestPreset(&prof) == KP_PRESET_VANILLA, "closest preset for Vanilla + 1 tweak is Vanilla");
}

int main (void)
{
    test_categories_and_eligibility();
    test_filtering();
    test_scroll_clamping();
    test_default_labels();
    test_numeric_step_and_wrap();
    test_profile_sync_roundtrip();
    test_live_search_escape_nav_and_status();

    if (g_fails == 0)
    {
        printf("kpxmenu_test: ALL %d checks PASSED!\n", g_checks);
        return 0;
    }
    fprintf(stderr, "kpxmenu_test: %d/%d checks FAILED.\n", g_fails, g_checks);
    return 1;
}
