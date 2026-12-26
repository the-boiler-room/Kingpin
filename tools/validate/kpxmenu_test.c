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

int main (void)
{
    test_categories_and_eligibility();
    test_filtering();
    test_scroll_clamping();
    test_default_labels();
    test_numeric_step_and_wrap();
    test_profile_sync_roundtrip();

    if (g_fails == 0)
    {
        printf("kpxmenu_test: ALL %d checks PASSED!\n", g_checks);
        return 0;
    }
    fprintf(stderr, "kpxmenu_test: %d/%d checks FAILED.\n", g_fails, g_checks);
    return 1;
}
