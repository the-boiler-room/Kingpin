/*
 * feat_test.c: Offline unit tests for kp_features registry, presets, dependency
 * normalization, ordered asset packs, profile save/load round-trip, and JSON export.
 */
#include "kp_features.h"
#include "kp_svopts.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static void test_registry_integrity (void)
{
    int i, j, count = KP_FeatureCount();

    CHECK(count > 15 && count < KP_MAX_FEATURES, "feature count in bounds");
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *a = KP_FeatureGet(i);
        CHECK(a != NULL, "non-null feature");
        CHECK(a->cvar && a->cvar[0], "cvar non-empty");
        CHECK(a->label && a->label[0], "label non-empty");
        CHECK(a->contributor && a->contributor[0], "contributor non-empty");
        CHECK(a->val_off && a->val_on, "val_off/val_on present");
        if (a->requires_cvar)
            CHECK(KP_FeatureFind(a->requires_cvar) >= 0, "requires_cvar exists");
        if (a->conflicts_cvar)
            CHECK(KP_FeatureFind(a->conflicts_cvar) >= 0, "conflicts_cvar exists");
        for (j = i + 1; j < count; j++)
        {
            const kp_feature_t *b = KP_FeatureGet(j);
            CHECK(_stricmp(a->cvar, b->cvar) != 0, "no duplicate cvar names");
        }
    }
}

static void test_presets_and_normalization (void)
{
    kp_profile_t prof;
    int i_pow2 = KP_FeatureFind("gl_pow2");
    int i_bloom = KP_FeatureFind("r_bloom");
    int i_ew = KP_FeatureFind("kp_extlimits_world");
    int i_eg = KP_FeatureFind("kp_extlimits_game");
    int i_zf = KP_FeatureFind("kp_zfar");
    int i_pbr = KP_FeatureFind("r_pbr");
    int i_gltf = KP_FeatureFind("r_gltf");
    int i_rag = KP_FeatureFind("cl_ragdoll");
    int i_drc = KP_FeatureFind("dm_ragdoll_corpses");
    int i_dgore = KP_FeatureFind("dm_gore");
    int i_fl = KP_FeatureFind("cl_flashlight_smooth");
    int i_hurt = KP_FeatureFind("cl_hurt_indicator");
    int i_kill = KP_FeatureFind("cl_kill_highlight");
    int i_vote = KP_FeatureFind("cl_vote_menu");
    int i_svv = KP_FeatureFind("sv_allow_vote");
    int i_svvs = KP_FeatureFind("sv_allow_vote_server");
    int i_svkf = KP_FeatureFind("sv_kpx_force");
    int i_fov = KP_FeatureFind("cl_adjustfov");
    int i_async = KP_FeatureFind("cl_async");

    CHECK(i_pow2 >= 0 && i_bloom >= 0 && i_ew >= 0 && i_eg >= 0 && i_zf >= 0, "core cvars present");
    CHECK(i_rag >= 0 && i_drc >= 0 && i_dgore >= 0, "ragdoll and gore cvars present");
    CHECK(i_fl >= 0 && i_hurt >= 0 && i_kill >= 0 && i_vote >= 0 && i_svv >= 0 && i_svvs >= 0 && i_svkf >= 0,
          "new KPX HUD/QoL and server vote cvars present");

    KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
    CHECK(prof.enabled[i_pow2] == 1, "vanilla enables gl_pow2");
    CHECK(prof.enabled[i_bloom] == 0, "vanilla disables r_bloom");
    CHECK(prof.enabled[i_ew] == 0 && prof.enabled[i_eg] == 0, "vanilla disables KPX");
    CHECK(prof.enabled[i_rag] == 0 && prof.enabled[i_drc] == 0 && prof.enabled[i_dgore] == 0, "vanilla disables ragdoll/gore");
    CHECK(prof.enabled[i_fl] == 0 && prof.enabled[i_hurt] == 0 && prof.enabled[i_kill] == 0 && prof.enabled[i_vote] == 0,
          "vanilla disables KPX HUD/QoL features");

    /* Patched = Vanilla + Community Patch only (nothing more) */
    KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
    CHECK(prof.enabled[i_pow2] == 0 && prof.enabled[i_fov] == 1 && prof.enabled[i_async] == 1, "patched enables community patch features");
    CHECK(prof.enabled[i_bloom] == 0 && prof.enabled[i_rag] == 0 && prof.enabled[i_drc] == 0 && prof.enabled[i_dgore] == 0,
          "patched keeps post-CP bloom/ragdoll/gore off");
    CHECK(prof.enabled[i_fl] == 0 && prof.enabled[i_hurt] == 0 && prof.enabled[i_kill] == 0 && prof.enabled[i_vote] == 0,
          "patched keeps KPX HUD/QoL features off");
    CHECK(prof.enabled[i_ew] == 0 && prof.enabled[i_eg] == 0 && prof.enabled[i_svv] == 0 && prof.enabled[i_svvs] == 0,
          "patched disables KPX limits and voting");
    CHECK(strncmp(KP_PresetName(KP_PRESET_MODERN_ONLINE), "Patched (", 9) == 0, "patched preset named Patched");

    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    CHECK(prof.enabled[i_ew] == 1 && prof.enabled[i_eg] == 1 && prof.enabled[i_zf] == 1, "ext_full enables Layer A+B");
    CHECK(prof.enabled[i_bloom] == 1 && prof.enabled[i_rag] == 1 && prof.enabled[i_drc] == 1 && prof.enabled[i_dgore] == 1,
          "ext_full enables bloom/ragdoll/gore");
    CHECK(prof.enabled[i_fl] == 1 && prof.enabled[i_hurt] == 1 && prof.enabled[i_kill] == 1 && prof.enabled[i_vote] == 1,
          "ext_full enables KPX HUD/QoL features");
    CHECK(prof.enabled[i_svv] == 1 && prof.enabled[i_svvs] == 1 && prof.enabled[i_svkf] == 0,
          "ext_full enables server voting and keeps sv_kpx_force off by default");
    CHECK(strncmp(KP_PresetName(KP_PRESET_EXT_FULL), "Full KPX (", 10) == 0, "ext_full preset named Full KPX");

    /* Turning off Layer A must turn off Layer B and zfar */
    prof.enabled[i_ew] = 0;
    KP_ProfileNormalize(&prof);
    CHECK(prof.enabled[i_eg] == 0 && prof.enabled[i_zf] == 0, "requires_cvar cascade");

    /* Turning off gltf must turn off pbr */
    prof.enabled[i_gltf] = 0;
    KP_ProfileNormalize(&prof);
    CHECK(prof.enabled[i_pbr] == 0, "pbr requires gltf");

    /* Stock kpded2 target strips KPX limits */
    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_KPDED2_STOCK);
    CHECK(prof.enabled[i_ew] == 0 && prof.enabled[i_eg] == 0, "stock kpded2 strips KPX");

    CHECK(KP_FeatureFind("sv_plugins_autoload") >= 0, "sv_plugins_autoload feature present");

    /* Verify new KPX-only features are individually toggleable, ON in Full KPX, and OFF in Vanilla & Patched */
    {
        const char *kpx_only_feats[] = {
            "r_flashlight_projected",
            "r_flashlight_shadows",
            "cl_mp_hands",
            "cl_reload_anim",
            "g_weapon_cancel",
            "dm_cast",
            "sv_kpx_advertise",
            "cl_kill_stats",
            "cl_server_feed",
            "cl_bot_icon",
            "cl_chat_glow",
            "sv_killer_armor",
            "sv_stealth_doors",
            "sv_pull_doors",
            "sv_auto_balance",
            "crash_kick",
            "crash_radar_teammates",
            "crash_melee_50",
            "crash_backstab",
            "crash_weap_order",
            "crash_round_hold",
            "cl_crash_scope",
            "cl_crash_team_arms",
            "cl_crash_controls",
            "cl_flashlight_model",
            "r_async",
            "r_finelightmaps",
            "r_md3",
            "r_world_normals",
            "s_spatial_eq",
            "s_doppler",
            "s_jump_timing",
            "cl_fps_physics",
            "cl_interp_auto"
        };
        const char *patched_mp_feats[] = {
            "dm_lightramp",
            "dm_cast_bum",
            "dm_jumppad_lock",
            "dm_props",
            "dm_modern_entities"
        };
        int fi;
        int i_flp = KP_FeatureFind("r_flashlight_projected");
        int i_fls = KP_FeatureFind("r_flashlight_shadows");

        for (fi = 0; fi < (int)(sizeof(patched_mp_feats) / sizeof(patched_mp_feats[0])); fi++)
        {
            int idx = KP_FeatureFind(patched_mp_feats[fi]);
            CHECK(idx >= 0, "patched MP feature registered");
            if (idx < 0)
                continue;

            KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 0, "vanilla omits patched MP feature");

            KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 1, "patched enables patched MP feature");

            KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 1, "Full KPX enables patched MP feature");

            prof.enabled[idx] = 0;
            KP_ProfileNormalize(&prof);
            CHECK(prof.enabled[idx] == 0 && prof.preset == KP_PRESET_CUSTOM, "patched MP feature individually toggleable");
        }

        for (fi = 0; fi < (int)(sizeof(kpx_only_feats) / sizeof(kpx_only_feats[0])); fi++)
        {
            int idx = KP_FeatureFind(kpx_only_feats[fi]);
            CHECK(idx >= 0, "new KPX feature registered");
            if (idx < 0)
                continue;

            KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 0, "vanilla omits new KPX feature");

            KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 0, "patched omits new KPX feature");

            KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
            CHECK(prof.enabled[idx] == 1, "Full KPX enables new KPX feature");

            /* Individually toggling one feature moves profile to Custom cleanly */
            prof.enabled[idx] = 0;
            KP_ProfileNormalize(&prof);
            CHECK(prof.enabled[idx] == 0 && prof.preset == KP_PRESET_CUSTOM, "individual toggle works");
        }

        /* Turning off projected flashlight cascades off dynamic flashlight shadows */
        KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        prof.enabled[i_flp] = 0;
        KP_ProfileNormalize(&prof);
        CHECK(prof.enabled[i_fls] == 0, "r_flashlight_shadows requires r_flashlight_projected");

        /* sv_require_kpx defaults OFF in all presets, does not require Protocol 33, and toggles cleanly */
        {
            int i_rk = KP_FeatureFind("sv_require_kpx");
            const kp_feature_t *f_rk = KP_FeatureGet(i_rk);
            CHECK(i_rk >= 0 && f_rk != NULL, "sv_require_kpx registered");
            if (f_rk)
            {
                CHECK(!KP_FeatureIsNumeric(f_rk), "sv_require_kpx is KP_FEAT_BOOL");
                CHECK(f_rk->apply == KP_APPLY_LIVE, "sv_require_kpx is KP_APPLY_LIVE");
                CHECK(f_rk->requires_cvar == NULL, "sv_require_kpx does not require kp_extlimits_game");
                KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_rk] == 0, "vanilla keeps sv_require_kpx OFF");
                KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_rk] == 0, "patched keeps sv_require_kpx OFF");
                KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_rk] == 0, "Full KPX keeps sv_require_kpx OFF");
                prof.enabled[i_ew] = 0;
                prof.enabled[i_eg] = 0;
                prof.enabled[i_rk] = 1;
                KP_ProfileNormalize(&prof);
                CHECK(prof.enabled[i_rk] == 1 && prof.enabled[i_eg] == 0 && prof.preset == KP_PRESET_CUSTOM,
                      "sv_require_kpx toggles ON independently without forcing Protocol 33");
            }
        }

        /* sv_killer_health defaults ON in Full KPX (OFF in Vanilla/Patched) and synced from server */
        {
            int i_kh = KP_FeatureFind("sv_killer_health");
            int i_ka = KP_FeatureFind("sv_killer_armor");
            CHECK(i_kh >= 0 && KP_FeatureIsServerOpt(KP_FeatureGet(i_kh)) == 1, "sv_killer_health registered as KP_SYNC_SERVER_OPT");
            CHECK(i_ka >= 0 && KP_FeatureIsServerOpt(KP_FeatureGet(i_ka)) == 1, "sv_killer_armor registered as KP_SYNC_SERVER_OPT");
            if (i_kh >= 0)
            {
                KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_kh] == 0, "sv_killer_health defaults OFF in Vanilla");
                KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_kh] == 0, "sv_killer_health defaults OFF in Patched");
                KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                CHECK(prof.enabled[i_kh] == 1, "sv_killer_health defaults ON in Full KPX");
                prof.enabled[i_kh] = 0;
                KP_ProfileNormalize(&prof);
                CHECK(prof.enabled[i_kh] == 0 && prof.preset == KP_PRESET_CUSTOM, "sv_killer_health individually toggleable");
            }
            /* Verify Joyeuse team arms, default-OFF G-Man VIP (hypov8), omitted hypov8 weapons pack, and new Crash opts */
            {
                int i_hv = KP_FeatureFind("cl_crash_hypov8_weapons");
                int i_ta = KP_FeatureFind("cl_crash_team_arms");
                const kp_feature_t *f_ta = KP_FeatureGet(i_ta);
                int i_gm = KP_FeatureFind("cl_crash_gman_vip");
                const kp_feature_t *f_gm = KP_FeatureGet(i_gm);
                int i_wo = KP_FeatureFind("crash_weap_order");
                const kp_feature_t *f_wo = KP_FeatureGet(i_wo);
                int i_rh = KP_FeatureFind("crash_round_hold");
                const kp_feature_t *f_rh = KP_FeatureGet(i_rh);
                CHECK(i_hv < 0, "cl_crash_hypov8_weapons omitted from feature registry");
                {
                    int i_pb = KP_FeatureFind("crash_pointblank_2x");
                    const kp_feature_t *f_pb = KP_FeatureGet(i_pb);
                    CHECK(i_pb >= 0 && f_pb != NULL, "crash_pointblank_2x registered");
                    if (f_pb)
                    {
                        CHECK(KP_FeatureIsNumeric(f_pb), "crash_pointblank_2x is numeric (0..2)");
                        CHECK(KP_FeatureIsServerOpt(f_pb), "crash_pointblank_2x is KP_SYNC_SERVER_OPT");
                        KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                        CHECK(prof.enabled[i_pb] == 0 && fabs((double)KP_ProfileGetFloat(&prof, i_pb)) < 0.001,
                              "vanilla keeps crash_pointblank_2x = 0");
                        KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                        CHECK(prof.enabled[i_pb] == 0 && fabs((double)KP_ProfileGetFloat(&prof, i_pb)) < 0.001,
                              "patched keeps crash_pointblank_2x = 0");
                        KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                        CHECK(prof.enabled[i_pb] == 1 && fabs((double)(KP_ProfileGetFloat(&prof, i_pb) - 1.0f)) < 0.001,
                              "Full KPX defaults crash_pointblank_2x = 1");
                        KP_ProfileSetFloat(&prof, i_pb, 2.0f);
                        KP_ProfileNormalize(&prof);
                        CHECK(fabs((double)(KP_ProfileGetFloat(&prof, i_pb) - 2.0f)) < 0.001 && prof.preset == KP_PRESET_CUSTOM,
                              "crash_pointblank_2x=2 sets Custom");
                    }
                }
                CHECK(i_ta >= 0 && f_ta != NULL, "cl_crash_team_arms registered");
                if (f_ta)
                {
                    CHECK(_stricmp(f_ta->contributor, "Joyeuse") == 0, "cl_crash_team_arms credits Joyeuse");
                    CHECK(strstr(f_ta->label, "hypov8") == NULL && strstr(f_ta->description, "hypov8") == NULL,
                          "cl_crash_team_arms does not mention hypov8");
                    CHECK(strstr(f_ta->description, "team") != NULL && strstr(f_ta->description, "thug") != NULL,
                          "cl_crash_team_arms describes player model and team/VIP view arms");
                    KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_ta] == 0, "vanilla keeps cl_crash_team_arms OFF");
                    KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_ta] == 0, "patched keeps cl_crash_team_arms OFF");
                    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_ta] == 1, "Full KPX enables cl_crash_team_arms ON");
                }
                CHECK(i_gm >= 0 && f_gm != NULL, "cl_crash_gman_vip registered");
                if (f_gm)
                {
                    CHECK(_stricmp(f_gm->contributor, "hypov8") == 0, "cl_crash_gman_vip credits hypov8");
                    KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_gm] == 0, "vanilla keeps cl_crash_gman_vip OFF");
                    KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_gm] == 0, "patched keeps cl_crash_gman_vip OFF");
                    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                    CHECK(prof.enabled[i_gm] == 0, "Full KPX keeps cl_crash_gman_vip OFF");
                    prof.enabled[i_gm] = 1;
                    KP_ProfileNormalize(&prof);
                    CHECK(prof.enabled[i_gm] == 1 && prof.preset == KP_PRESET_CUSTOM,
                          "cl_crash_gman_vip toggles ON independently");
                }
                CHECK(i_wo >= 0 && f_wo != NULL, "crash_weap_order registered");
                if (f_wo)
                {
                    CHECK(_stricmp(f_wo->category, "Crash") == 0, "crash_weap_order in Crash category");
                    CHECK(_stricmp(f_wo->contributor, "Joyeuse") == 0, "crash_weap_order credits Joyeuse");
                    CHECK(f_wo->scope == KP_SCOPE_BOTH, "crash_weap_order scope BOTH");
                    CHECK(f_wo->apply == KP_APPLY_LIVE, "crash_weap_order applies live");
                    CHECK(!KP_FeatureIsNumeric(f_wo), "crash_weap_order is KP_FEAT_BOOL");
                    CHECK(KP_FeatureIsServerOpt(f_wo), "crash_weap_order is KP_SYNC_SERVER_OPT");
                }
                CHECK(i_rh >= 0 && f_rh != NULL, "crash_round_hold registered");
                if (f_rh)
                {
                    CHECK(_stricmp(f_rh->category, "Crash") == 0, "crash_round_hold in Crash category");
                    CHECK(_stricmp(f_rh->contributor, "Joyeuse") == 0, "crash_round_hold credits Joyeuse");
                    CHECK(f_rh->scope == KP_SCOPE_BOTH, "crash_round_hold scope BOTH");
                    CHECK(f_rh->apply == KP_APPLY_LIVE, "crash_round_hold applies live");
                    CHECK(!KP_FeatureIsNumeric(f_rh), "crash_round_hold is KP_FEAT_BOOL");
                    CHECK(KP_FeatureIsServerOpt(f_rh), "crash_round_hold is KP_SYNC_SERVER_OPT");
                }
                {
                    int i_cc = KP_FeatureFind("cl_crash_controls");
                    const kp_feature_t *f_cc = KP_FeatureGet(i_cc);
                    CHECK(i_cc >= 0 && f_cc != NULL, "cl_crash_controls registered");
                    if (f_cc)
                    {
                        CHECK(f_cc->scope == KP_SCOPE_CLIENT, "cl_crash_controls is client-only");
                        CHECK(f_cc->apply == KP_APPLY_LIVE, "cl_crash_controls applies live");
                        CHECK(f_cc->sync == KP_SYNC_CLIENT, "cl_crash_controls is KP_SYNC_CLIENT");
                        CHECK(_stricmp(f_cc->category, "Crash") == 0, "cl_crash_controls in Crash category");
                        CHECK(strstr(f_cc->description, "Q") != NULL && strstr(f_cc->description, "Z") != NULL
                              && strstr(f_cc->description, "G") != NULL,
                              "cl_crash_controls documents default Q/Z/G keys");
                    }
                }
                {
                    const char *audio_fx[2] = { "s_spatial_eq", "s_doppler" };
                    int ai;
                    for (ai = 0; ai < 2; ai++)
                    {
                        int idx = KP_FeatureFind(audio_fx[ai]);
                        const kp_feature_t *fa = KP_FeatureGet(idx);
                        CHECK(idx >= 0 && fa != NULL, "spatial audio feature registered");
                        if (fa)
                        {
                            CHECK(fa->scope == KP_SCOPE_CLIENT, "spatial audio feature is client-only");
                            CHECK(fa->apply == KP_APPLY_LIVE, "spatial audio feature applies live");
                            CHECK(fa->sync == KP_SYNC_CLIENT, "spatial audio feature is KP_SYNC_CLIENT");
                            CHECK(!KP_FeatureIsNumeric(fa), "spatial audio feature is KP_FEAT_BOOL");
                            CHECK(_stricmp(fa->category, "Audio") == 0, "spatial audio feature in Audio category");
                            CHECK(_stricmp(fa->contributor, "Joyeuse") == 0, "spatial audio feature credits Joyeuse");
                        }
                    }
                }
            }
        }
    }
}

static void test_roundtrip_and_cli (void)
{
    kp_profile_t a, b;
    char packs[256], exe[64], args[1024];
    const char *tmp_path = "build-opt\\feattest\\test_profile.cfg";
    const char *json_path = "build-opt\\feattest\\test_features.json";
    int toks = 0, in_tok = 0, i;
    FILE *jf;
    char head[16] = {0};

    KP_ProfileInitPreset(&a, KP_PRESET_EXT_FULL, KP_TARGET_KPDED2_KPX);
    strcpy(a.gamedir, "mmod");
    strcpy(a.map, "kpdm1");
    a.maxclients = 64;
    a.port = 31520;
    strcpy(a.extra_args, "+set developer 1");
    a.num_packs = 3;
    strcpy(a.pack_dirs[0], "packs/hd_textures");
    a.pack_enabled[0] = 1;
    strcpy(a.pack_dirs[1], "packs/disabled_pack");
    a.pack_enabled[1] = 0;
    strcpy(a.pack_dirs[2], "packs/audio_overhaul");
    a.pack_enabled[2] = 1;

    CHECK(KP_ProfileSave(&a, tmp_path) == 1, "save profile");
    CHECK(KP_ProfileLoad(&b, tmp_path) == 1, "load profile");

    CHECK(b.target == a.target, "roundtrip target");
    CHECK(strcmp(b.gamedir, "mmod") == 0, "roundtrip gamedir");
    CHECK(strcmp(b.map, "kpdm1") == 0, "roundtrip map");
    CHECK(b.maxclients == 64 && b.port == 31520, "roundtrip server opts");
    CHECK(strcmp(b.extra_args, "+set developer 1") == 0, "roundtrip extra_args");
    CHECK(b.num_packs == 3 && b.pack_enabled[0] == 1 && b.pack_enabled[1] == 0 && b.pack_enabled[2] == 1, "roundtrip packs");
    CHECK(KP_ProfileMatchesPreset(&b, KP_PRESET_EXT_FULL), "roundtrip preset match");

    KP_ProfileFormatPackDirs(&b, packs, sizeof(packs));
    CHECK(strcmp(packs, "packs/hd_textures;packs/audio_overhaul") == 0, "pack order formatting");

    /* kpded2 kpx target includes kp_packdirs; stock kpded2 omits it */
    b.target = KP_TARGET_KPDED2_KPX;
    CHECK(KP_ProfileBuildArgs(&b, "profiles/active.cfg", exe, sizeof(exe), args, sizeof(args)) == 1, "build kpded2 kpx args");
    CHECK(strcmp(exe, "kpded2.exe") == 0, "kpded2 kpx exe");
    CHECK(strstr(args, "+set kp_packdirs packs/hd_textures;packs/audio_overhaul") != NULL, "kpded2 kpx emits kp_packdirs");
    CHECK(strchr(args, '"') == NULL, "no quotes in kpded2 kpx args");

    b.target = KP_TARGET_KPDED2_STOCK;
    CHECK(KP_ProfileBuildArgs(&b, "profiles/active.cfg", exe, sizeof(exe), args, sizeof(args)) == 1, "build kpded2 stock args");
    CHECK(strstr(args, "kp_packdirs") == NULL, "stock kpded2 omits kp_packdirs");

    /* Client build args check */
    b.target = KP_TARGET_CLIENT;
    CHECK(KP_ProfileBuildArgs(&b, "profiles/active.cfg", exe, sizeof(exe), args, sizeof(args)) == 1, "build args");
    CHECK(strcmp(exe, "kingpin.exe") == 0, "client exe");
    CHECK(strchr(args, '"') == NULL, "no quotes in sys_win ParseCommandLine args");
    for (i = 0; args[i]; i++)
    {
        if (args[i] == ' ' || args[i] == '\t')
            in_tok = 0;
        else if (!in_tok)
        {
            in_tok = 1;
            toks++;
        }
    }
    CHECK(toks < 20, "args stay well below MAX_NUM_ARGVS=50");

    CHECK(KP_FeaturesWriteJSON(json_path) == 1, "write json");
    jf = fopen(json_path, "r");
    CHECK(jf != NULL, "open json");
    if (jf)
    {
        fread(head, 1, 1, jf);
        fclose(jf);
        CHECK(head[0] == '{', "json starts with brace");
    }

    /* Verify KP_ProfileSave emits schema=5 tag */
    {
        FILE *sf = fopen(tmp_path, "r");
        char buf[16384];
        size_t n = 0;
        CHECK(sf != NULL, "reopen saved profile for schema check");
        if (sf)
        {
            n = fread(buf, 1, sizeof(buf) - 1, sf);
            buf[n] = 0;
            fclose(sf);
            CHECK(strstr(buf, "// kp_meta schema=5") != NULL, "KP_ProfileSave writes schema=5 tag");
        }
    }

    /* Verify long kp_packdirs (>260 chars across 12 packs) does NOT truncate in KP_ProfileBuildArgs */
    {
        kp_profile_t lp;
        char lex[64], largs[2048];
        int pi;

        KP_ProfileInitPreset(&lp, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        lp.num_packs = 12;
        for (pi = 0; pi < 12; pi++)
        {
            sprintf(lp.pack_dirs[pi], "packs/deep_asset_pack_number_%02d", pi + 1);
            lp.pack_enabled[pi] = 1;
        }
        CHECK(KP_ProfileBuildArgs(&lp, "profiles/active.cfg", lex, sizeof(lex), largs, sizeof(largs)) == 1,
              "build args with 12 long packdirs succeeds");
        CHECK(strstr(largs, "packs/deep_asset_pack_number_01") != NULL &&
              strstr(largs, "packs/deep_asset_pack_number_12") != NULL,
              "all 12 long packdirs preserved in KP_ProfileBuildArgs without 256-byte truncation");
    }

    /* Verify atomic KP_ProfileSave .bak creation & automatic recovery on 0-byte/truncated active.cfg */
    {
        const char *bak_test_path = "build-opt\\feattest\\test_atomic_bak.cfg";
        const char *bak_file_path = "build-opt\\feattest\\test_atomic_bak.cfg.bak";
        const char *empty_only_path = "build-opt\\feattest\\test_empty_no_bak.cfg";
        kp_profile_t p_van, p_pat, p_rec;
        FILE *zf;

        remove(bak_test_path);
        remove(bak_file_path);
        remove(empty_only_path);

        KP_ProfileInitPreset(&p_van, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
        KP_ProfileInitPreset(&p_pat, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
        CHECK(KP_ProfileSave(&p_van, bak_test_path) == 1, "initial atomic save (Vanilla)");
        CHECK(KP_ProfileSave(&p_pat, bak_test_path) == 1, "second atomic save (Patched -> backs up Vanilla to .bak)");
        CHECK(KP_ProfileSave(&p_pat, bak_test_path) == 1, "third atomic save (backs up Patched to .bak)");

        /* Corrupt active.cfg to 0 bytes -> KP_ProfileLoad MUST recover Patched from .bak */
        zf = fopen(bak_test_path, "wb");
        CHECK(zf != NULL, "truncate active.cfg to 0 bytes");
        if (zf) fclose(zf);

        CHECK(KP_ProfileLoad(&p_rec, bak_test_path) == 1, "KP_ProfileLoad recovers 0-byte active.cfg from .bak");
        CHECK(KP_ProfileLastLoadRecoveredFromBak() == 1, "KP_ProfileLastLoadRecoveredFromBak reports recovery");
        CHECK(p_rec.preset == KP_PRESET_MODERN_ONLINE && KP_ProfileMatchesPreset(&p_rec, KP_PRESET_MODERN_ONLINE),
              "0-byte active.cfg recovered exact Patched preset instead of silently resetting to Full KPX");

        /* 0-byte file with NO .bak MUST fail cleanly (return 0) */
        zf = fopen(empty_only_path, "wb");
        if (zf) fclose(zf);
        CHECK(KP_ProfileLoad(&p_rec, empty_only_path) == 0, "0-byte profile without .bak fails cleanly");
        remove(bak_test_path);
        remove(bak_file_path);
        remove(empty_only_path);
    }

    /* Verify schema=4 -> schema=5 migration keeps Full KPX intact despite vr_laser moving to default OFF */
    {
        const char *s4_path = "build-opt\\feattest\\test_schema4_vrlaser.cfg";
        kp_profile_t s4;
        int i_vrl = KP_FeatureFind("vr_laser");
        FILE *f4 = fopen(s4_path, "w");
        CHECK(f4 != NULL && i_vrl >= 0, "write schema=4 Full KPX cfg with legacy vr_laser=1");
        if (f4)
        {
            fprintf(f4, "// kp_meta schema=4\n// kp_meta target=0\n// kp_meta preset=2\nset vr_laser \"1\"\n");
            fclose(f4);
            CHECK(KP_ProfileLoad(&s4, s4_path) == 1, "load schema=4 Full KPX cfg");
            CHECK(s4.preset == KP_PRESET_EXT_FULL && s4.enabled[i_vrl] == 0,
                  "schema=4 Full KPX migrates legacy dead vr_laser=1 to 0 without flipping to Custom");
            remove(s4_path);
        }
    }

    /* Verify legacy pre-schema-2 upgrade migration (no schema tag or schema < 2):
       resets all feature toggles to Full KPX while preserving non-feature fields
       (target, gamedir, map, maxclients, port, extra_args, and pack_dirs/pack_enabled). */
    {
        const char *mig_path = "build-opt\\feattest\\test_legacy_schema.cfg";
        kp_profile_t m;
        int i_ew = KP_FeatureFind("kp_extlimits_world");
        int i_eg = KP_FeatureFind("kp_extlimits_game");
        int i_bloom = KP_FeatureFind("r_bloom");
        int i_pow2 = KP_FeatureFind("gl_pow2");
        int i_flp = KP_FeatureFind("r_flashlight_projected");
        FILE *mf;

        /* Case 1: Legacy profile with NO schema tag (old Patched/Vanilla/Custom cvars) */
        mf = fopen(mig_path, "w");
        CHECK(mf != NULL, "write legacy no-schema cfg");
        if (mf)
        {
            fprintf(mf,
                "// Kingpin Extended Launcher Profile\n"
                "// kp_meta target=1\n"
                "// kp_meta preset=1\n"
                "// kp_meta gamedir=mmod\n"
                "// kp_meta map=team_terra_firma_b13\n"
                "// kp_meta maxclients=16\n"
                "// kp_meta port=31555\n"
                "// kp_meta extra_args=+set developer 1\n"
                "// kp_meta pack=1:packs/hd_tex\n"
                "// kp_meta pack=0:packs/disabled_mod\n"
                "// kp_meta pack=1:packs/sounds\n"
                "set gl_pow2 \"1\"\n"
                "set r_bloom \"0\"\n"
                "set kp_extlimits_world \"0\"\n"
                "set kp_extlimits_game \"0\"\n"
                "set r_flashlight_projected \"0\"\n");
            fclose(mf);
            CHECK(KP_ProfileLoad(&m, mig_path) == 1, "load legacy no-schema cfg");
            CHECK(m.preset == KP_PRESET_EXT_FULL && KP_ProfileMatchesPreset(&m, KP_PRESET_EXT_FULL),
                  "legacy no-schema migrates features to Full KPX");
            CHECK(m.enabled[i_ew] == 1 && m.enabled[i_eg] == 1 && m.enabled[i_bloom] == 1 &&
                  m.enabled[i_pow2] == 0 && m.enabled[i_flp] == 1,
                  "legacy no-schema enables all Full KPX toggles");
            CHECK(m.target == KP_TARGET_LISTEN, "legacy migration preserves target");
            CHECK(strcmp(m.gamedir, "mmod") == 0, "legacy migration preserves gamedir");
            CHECK(strcmp(m.map, "team_terra_firma_b13") == 0, "legacy migration preserves map");
            CHECK(m.maxclients == 16 && m.port == 31555, "legacy migration preserves maxclients/port");
            CHECK(strcmp(m.extra_args, "+set developer 1") == 0, "legacy migration preserves extra_args");
            CHECK(m.num_packs == 3 &&
                  m.pack_enabled[0] == 1 && strcmp(m.pack_dirs[0], "packs/hd_tex") == 0 &&
                  m.pack_enabled[1] == 0 && strcmp(m.pack_dirs[1], "packs/disabled_mod") == 0 &&
                  m.pack_enabled[2] == 1 && strcmp(m.pack_dirs[2], "packs/sounds") == 0,
                  "legacy migration preserves pack_dirs and pack_enabled");
        }

        /* Case 2: Explicit schema=1 profile also performs one-time upgrade to Full KPX */
        mf = fopen(mig_path, "w");
        CHECK(mf != NULL, "write legacy schema=1 cfg");
        if (mf)
        {
            fprintf(mf,
                "// kp_meta schema=1\n"
                "// kp_meta target=0\n"
                "// kp_meta preset=0\n"
                "// kp_meta gamedir=compbots\n"
                "// kp_meta pack=1:packs/my_pack\n"
                "set kp_extlimits_world \"0\"\n"
                "set kp_extlimits_game \"0\"\n");
            fclose(mf);
            CHECK(KP_ProfileLoad(&m, mig_path) == 1, "load legacy schema=1 cfg");
            CHECK(m.preset == KP_PRESET_EXT_FULL && KP_ProfileMatchesPreset(&m, KP_PRESET_EXT_FULL),
                  "legacy schema=1 migrates features to Full KPX");
            CHECK(strcmp(m.gamedir, "compbots") == 0 && m.num_packs == 1 &&
                  m.pack_enabled[0] == 1 && strcmp(m.pack_dirs[0], "packs/my_pack") == 0,
                  "legacy schema=1 preserves gamedir and packs");
        }

        /* Case 3: Schema=2 Vanilla, Patched, and Full KPX round-trips with newly added missing toggles
           (simulates loading a schema=2 profile written before new toggles were added to the registry). */
        {
            kp_preset_t presets[3] = { KP_PRESET_VANILLA, KP_PRESET_MODERN_ONLINE, KP_PRESET_EXT_FULL };
            int pi;
            for (pi = 0; pi < 3; pi++)
            {
                kp_preset_t pr = presets[pi];
                kp_profile_t src, dst;
                const char *full_path = "build-opt\\feattest\\test_schema2_full.cfg";
                const char *trim_path = "build-opt\\feattest\\test_schema2_missing.cfg";
                FILE *in_f, *out_f;
                char lbuf[1024];

                KP_ProfileInitPreset(&src, pr, KP_TARGET_CLIENT);
                strcpy(src.gamedir, "main");
                CHECK(KP_ProfileSave(&src, full_path) == 1, "save schema=2 preset");

                /* Strip several recently added feature lines to simulate future new toggles not yet in file */
                in_f = fopen(full_path, "r");
                out_f = fopen(trim_path, "w");
                CHECK(in_f != NULL && out_f != NULL, "open schema=2 trim files");
                if (in_f && out_f)
                {
                    while (fgets(lbuf, sizeof(lbuf), in_f))
                    {
                        if (strstr(lbuf, "dm_jumppad_lock") ||
                            strstr(lbuf, "dm_modern_entities") ||
                            strstr(lbuf, "r_flashlight_projected") ||
                            strstr(lbuf, "r_flashlight_shadows") ||
                            strstr(lbuf, "dm_cast "))
                            continue;
                        fputs(lbuf, out_f);
                    }
                    fclose(in_f);
                    fclose(out_f);

                    CHECK(KP_ProfileLoad(&dst, trim_path) == 1, "load schema=2 preset with missing toggles");
                    CHECK(dst.preset == pr && KP_ProfileMatchesPreset(&dst, pr),
                          "schema=2 preset seeds missing toggles without flipping to Custom");
                }
            }
        }

        /* Case 4: Schema=2 explicit Custom profile preserves custom overrides */
        mf = fopen(mig_path, "w");
        CHECK(mf != NULL, "write schema=2 custom cfg");
        if (mf)
        {
            fprintf(mf,
                "// kp_meta schema=2\n"
                "// kp_meta target=0\n"
                "// kp_meta preset=3\n"
                "set kp_extlimits_world \"1\"\n"
                "set kp_extlimits_game \"0\"\n");
            fclose(mf);
            CHECK(KP_ProfileLoad(&m, mig_path) == 1, "load schema=2 custom cfg");
            CHECK(m.enabled[i_ew] == 1 && m.enabled[i_eg] == 0 && m.preset == KP_PRESET_CUSTOM,
                  "schema=2 explicit Custom stays Custom");
        }

        /* Case 5: Schema=2 preset=1 (Patched) with one explicit override applies override on top of Patched defaults */
        mf = fopen(mig_path, "w");
        CHECK(mf != NULL, "write schema=2 patched+override cfg");
        if (mf)
        {
            fprintf(mf,
                "// kp_meta schema=2\n"
                "// kp_meta target=0\n"
                "// kp_meta preset=1\n"
                "set r_bloom \"1\"\n");
            fclose(mf);
            CHECK(KP_ProfileLoad(&m, mig_path) == 1, "load schema=2 patched+override cfg");
            CHECK(m.enabled[i_bloom] == 1 && m.enabled[i_ew] == 0 && m.enabled[i_flp] == 0 &&
                  m.preset == KP_PRESET_CUSTOM,
                  "schema=2 applies per-cvar overrides on top of seeded preset");
        }

        /* Case 6: Schema=2 -> Schema=3 clean migration preserves Vanilla/Patched/Full KPX without flipping to Custom */
        {
            kp_preset_t prs[3] = { KP_PRESET_VANILLA, KP_PRESET_MODERN_ONLINE, KP_PRESET_EXT_FULL };
            int pi;
            for (pi = 0; pi < 3; pi++)
            {
                mf = fopen(mig_path, "w");
                CHECK(mf != NULL, "write schema=2 migration preset cfg");
                if (mf)
                {
                    fprintf(mf,
                        "// kp_meta schema=2\n"
                        "// kp_meta target=0\n"
                        "// kp_meta preset=%d\n", (int)prs[pi]);
                    fclose(mf);
                    CHECK(KP_ProfileLoad(&m, mig_path) == 1, "load schema=2 migration preset cfg");
                    CHECK(m.preset == prs[pi] && KP_ProfileMatchesPreset(&m, prs[pi]),
                          "schema=2 -> schema=3 keeps saved preset intact with numeric defaults");
                }
            }
        }
    }
}

static void test_v0422_features_and_numerics (void)
{
    kp_profile_t prof, loaded;
    const char *num_path = "build-opt\\feattest\\test_numeric_profile.cfg";
    static const struct {
        const char *cvar;
        kp_feat_sync_t sync;
    } bool_feats[] = {
        { "sv_no_weapon_rng",        KP_SYNC_SERVER_OPT },
        { "sv_melee_balance",        KP_SYNC_SERVER_OPT },
        { "sv_killer_armor",         KP_SYNC_SERVER_OPT },
        { "sv_item_timers",          KP_SYNC_SERVER_OPT },
        { "cl_armor_puff",           KP_SYNC_CLIENT     },
        { "r_blood_lighting",        KP_SYNC_CLIENT     },
        { "sv_activate_range",       KP_SYNC_SERVER_OPT },
        { "sv_melee_cone",           KP_SYNC_SERVER_OPT },
        { "sv_flame_hit",            KP_SYNC_SERVER_OPT },
        { "cl_pistol_no_autoswitch", KP_SYNC_CLIENT     },
        { "sv_magmod_drop_invuln",   KP_SYNC_SERVER_OPT },
        { "sv_persist_pistol_mods",  KP_SYNC_SERVER_OPT },
        { "cl_hmg_muzzle",           KP_SYNC_CLIENT     },
        { "cl_hmg_sfx",              KP_SYNC_CLIENT     },
        { "s_ext_audio",             KP_SYNC_CLIENT     },
        { "g_props_model",           KP_SYNC_SERVER_OPT },
        { "g_entity_scale",          KP_SYNC_SERVER_OPT },
        { "sv_allow_dm_entities",    KP_SYNC_SERVER_OPT },
        { "g_unrestricted_keys",     KP_SYNC_SERVER_OPT },
        { "g_rat_no_damage",         KP_SYNC_SERVER_OPT },
        { "sv_dm_cutscenes",         KP_SYNC_SERVER_OPT },
        { "sv_dm_spawn_fix",         KP_SYNC_SERVER_OPT },
        { "cl_taunt_anim_fix",       KP_SYNC_CLIENT     },
        { "sv_fall_impact",          KP_SYNC_SERVER_OPT },
        { "bm_cash_transfer",        KP_SYNC_SERVER_OPT },
        { "bm_cash_models",          KP_SYNC_SERVER_OPT },
        { "bm_team_grenades",        KP_SYNC_SERVER_OPT },
        { "cl_bag_view",             KP_SYNC_CLIENT     },
        { "bm_cash_particles",       KP_SYNC_SERVER_OPT },
        { "bm_bag_return_near",      KP_SYNC_SERVER_OPT },
        { "bm_bag_return_auto",      KP_SYNC_SERVER_OPT },
        { "cl_bm_winner",            KP_SYNC_CLIENT     },
        { "bm_team_softcoll",        KP_SYNC_SERVER_OPT },
        { "cl_zoom_sens",            KP_SYNC_CLIENT     },
        { "crash_quick_nade",        KP_SYNC_SERVER_OPT },
        { "cl_crash_radar",          KP_SYNC_CLIENT     },
        { "crash_fast_equip",        KP_SYNC_SERVER_OPT },
        { "crash_nade_sync",         KP_SYNC_SERVER_OPT },
        { "crash_extra_models",      KP_SYNC_SERVER_OPT },
        { "crash_fix_corpses",       KP_SYNC_SERVER_OPT },
        { "crash_easy_bomb",         KP_SYNC_SERVER_OPT },
        { "cl_crash_bomb_lower",     KP_SYNC_CLIENT     },
        { "crash_bomb_retract",      KP_SYNC_SERVER_OPT },
        { "crash_weap_order",        KP_SYNC_SERVER_OPT },
        { "crash_round_hold",        KP_SYNC_SERVER_OPT },
        { "cl_bot_icon",             KP_SYNC_CLIENT     },
        { "cl_chat_glow",            KP_SYNC_CLIENT     }
    };
    static const struct {
        const char *cvar;
        float def_val;
        float min_val;
        float max_val;
    } num_feats[] = {
        { "sv_respawn_time",     1.0f,  0.0f,  60.0f },
        { "sv_respawn_armor",   -1.0f, -1.0f, 600.0f },
        { "sv_respawn_health",  -1.0f, -1.0f, 600.0f },
        { "sv_respawn_mods",    -1.0f, -1.0f, 600.0f },
        { "sv_respawn_weapons", -1.0f, -1.0f, 600.0f },
        { "sv_respawn_ammo",    -1.0f, -1.0f, 600.0f },
        { "sv_respawn_powerups",-1.0f, -1.0f, 600.0f }
    };
    int i, i_rt, i_ra;
    char vbuf[32];

    for (i = 0; i < (int)(sizeof(bool_feats) / sizeof(bool_feats[0])); i++)
    {
        int idx = KP_FeatureFind(bool_feats[i].cvar);
        const kp_feature_t *f = KP_FeatureGet(idx);
        CHECK(idx >= 0 && f != NULL, "v0.4.22 bool feature registered");
        if (!f)
            continue;
        CHECK(!KP_FeatureIsNumeric(f), "bool feature has KP_FEAT_BOOL");
        CHECK(f->sync == bool_feats[i].sync, "bool feature sync class matches contract");

        KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
        CHECK(prof.enabled[idx] == 0, "vanilla keeps post-MonkeyMod KPX bool feature OFF");

        KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
        CHECK(prof.enabled[idx] == 0, "patched omits post-MonkeyMod KPX bool feature");

        KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        CHECK(prof.enabled[idx] == 1, "Full KPX enables post-MonkeyMod KPX bool feature");
    }

    for (i = 0; i < (int)(sizeof(num_feats) / sizeof(num_feats[0])); i++)
    {
        int idx = KP_FeatureFind(num_feats[i].cvar);
        const kp_feature_t *f = KP_FeatureGet(idx);
        CHECK(idx >= 0 && f != NULL, "v0.4.22 numeric feature registered");
        if (!f)
            continue;
        CHECK(KP_FeatureIsNumeric(f), "numeric feature has KP_FEAT_FLOAT");
        CHECK(KP_FeatureIsServerOpt(f), "numeric timer is KP_SYNC_SERVER_OPT");
        CHECK(fabs((double)(f->min_val - num_feats[i].min_val)) < 0.001, "numeric min_val matches contract");
        CHECK(fabs((double)(f->max_val - num_feats[i].max_val)) < 0.001, "numeric max_val matches contract");

        KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
        CHECK(fabs((double)(KP_ProfileGetFloat(&prof, idx) - num_feats[i].def_val)) < 0.001, "vanilla numeric default");
        KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
        CHECK(prof.enabled[idx] == 0, "patched keeps numeric timer unchecked");
        CHECK(fabs((double)(KP_ProfileGetFloat(&prof, idx) - num_feats[i].def_val)) < 0.001, "patched numeric default");
        KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        CHECK(fabs((double)(KP_ProfileGetFloat(&prof, idx) - num_feats[i].def_val)) < 0.001, "Full KPX numeric default");
    }

    /* OFF-by-default server options MUST default OFF=0 in ALL presets (Vanilla, Patched, Full KPX) */
    {
        const char *off_by_def[] = { "crash_sniper_hs", "sv_team_outline", "crash_team_outline", "jb_crash_bot_vip", "jb_crash_bot_bomb" };
        int oi;
        for (oi = 0; oi < (int)(sizeof(off_by_def) / sizeof(off_by_def[0])); oi++)
        {
            int idx = KP_FeatureFind(off_by_def[oi]);
            const kp_feature_t *f = KP_FeatureGet(idx);
            CHECK(idx >= 0 && f != NULL, "off-by-default server opt registered");
            if (f)
            {
                CHECK(!KP_FeatureIsNumeric(f), "off-by-default server opt is KP_FEAT_BOOL");
                CHECK(f->sync == KP_SYNC_SERVER_OPT, "off-by-default server opt is KP_SYNC_SERVER_OPT");
                KP_ProfileInitPreset(&prof, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
                CHECK(prof.enabled[idx] == 0, "vanilla keeps off-by-default server opt OFF");
                KP_ProfileInitPreset(&prof, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
                CHECK(prof.enabled[idx] == 0, "patched keeps off-by-default server opt OFF");
                KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
                CHECK(prof.enabled[idx] == 0, "Full KPX keeps off-by-default server opt OFF");
                prof.enabled[idx] = 1;
                KP_ProfileNormalize(&prof);
                CHECK(prof.enabled[idx] == 1 && prof.preset == KP_PRESET_CUSTOM, "off-by-default server opt toggles ON");
            }
        }
    }

    /* Custom numeric values round-trip via schema=3 and clamp cleanly */
    i_rt = KP_FeatureFind("sv_respawn_time");
    i_ra = KP_FeatureFind("sv_respawn_armor");
    KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    KP_ProfileSetFloat(&prof, i_rt, 3.5f);
    KP_ProfileSetFloat(&prof, i_ra, 9999.0f); /* clamps to 600 */
    KP_ProfileNormalize(&prof);
    CHECK(prof.preset == KP_PRESET_CUSTOM, "custom numeric value switches preset to Custom");
    CHECK(fabs((double)(KP_ProfileGetFloat(&prof, i_rt) - 3.5f)) < 0.001, "sv_respawn_time custom float");
    CHECK(fabs((double)(KP_ProfileGetFloat(&prof, i_ra) - 600.0f)) < 0.001, "sv_respawn_armor clamps to max 600");

    CHECK(KP_ProfileSave(&prof, num_path) == 1, "save numeric schema=3 profile");
    CHECK(KP_ProfileLoad(&loaded, num_path) == 1, "load numeric schema=3 profile");
    CHECK(loaded.preset == KP_PRESET_CUSTOM, "loaded custom numeric stays Custom");
    CHECK(fabs((double)(KP_ProfileGetFloat(&loaded, i_rt) - 3.5f)) < 0.001, "roundtrip sv_respawn_time=3.5");
    CHECK(fabs((double)(KP_ProfileGetFloat(&loaded, i_ra) - 600.0f)) < 0.001, "roundtrip sv_respawn_armor=600");
    KP_ProfileGetValue(&loaded, i_rt, vbuf, sizeof(vbuf));
    CHECK(strcmp(vbuf, "3.5") == 0, "KP_ProfileGetValue formats 3.5 cleanly");

    /* Resetting numeric overrides restores preset match */
    KP_ProfileResetFeature(&loaded, i_rt);
    KP_ProfileResetFeature(&loaded, i_ra);
    KP_ProfileNormalize(&loaded);
    CHECK(loaded.preset == KP_PRESET_EXT_FULL, "resetting numeric features restores Full KPX preset");

    /* Configurable auto-record demo caps (0 = off default, >0 = cap, -1 = no cap) + schema 3->4 migration */
    {
        int i_clar = KP_FeatureFind("cl_autorecord");
        int i_svar = KP_FeatureFind("sv_autorecord");
        const char *ar_path = "build-opt\\feattest\\test_autorecord.cfg";
        const char *s3_path = "build-opt\\feattest\\test_schema3_ar.cfg";
        FILE *f3;

        CHECK(i_clar >= 0 && KP_FeatureIsNumeric(KP_FeatureGet(i_clar)), "cl_autorecord is numeric cap");
        CHECK(i_svar >= 0 && KP_FeatureIsNumeric(KP_FeatureGet(i_svar)), "sv_autorecord is numeric cap");

        KP_ProfileInitPreset(&prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        CHECK(prof.enabled[i_clar] == 0 && KP_ProfileGetFloat(&prof, i_clar) == 0.0f, "Full KPX cl_autorecord defaults to 0 (off)");
        CHECK(prof.enabled[i_svar] == 1 && KP_ProfileGetFloat(&prof, i_svar) == 50.0f, "Full KPX sv_autorecord defaults to 50");

        KP_ProfileSetFloat(&prof, i_clar, -1.0f);
        KP_ProfileNormalize(&prof);
        CHECK(prof.enabled[i_clar] == 1 && KP_ProfileGetFloat(&prof, i_clar) == -1.0f && prof.preset == KP_PRESET_CUSTOM,
              "cl_autorecord=-1 enables unlimited no-cap mode");

        CHECK(KP_ProfileSave(&prof, ar_path) == 1, "save cl_autorecord=-1 profile");
        CHECK(KP_ProfileLoad(&loaded, ar_path) == 1, "load cl_autorecord=-1 profile");
        CHECK(loaded.enabled[i_clar] == 1 && KP_ProfileGetFloat(&loaded, i_clar) == -1.0f, "roundtrip cl_autorecord=-1");

        KP_ProfileSetFloat(&loaded, i_clar, 0.0f);
        KP_ProfileNormalize(&loaded);
        CHECK(loaded.enabled[i_clar] == 0 && KP_ProfileGetFloat(&loaded, i_clar) == 0.0f && loaded.preset == KP_PRESET_EXT_FULL,
              "setting cl_autorecord back to 0 clears enabled and restores Full KPX preset");

        /* Schema=3 boolean "1" migrates cleanly to 20 (cl) / 50 (sv) without flipping Full KPX to Custom */
        f3 = fopen(s3_path, "w");
        CHECK(f3 != NULL, "write schema=3 autorecord migration cfg");
        if (f3)
        {
            fprintf(f3, "// kp_meta schema=3\n// kp_meta target=0\n// kp_meta preset=2\nset cl_autorecord \"0\"\nset sv_autorecord \"1\"\n");
            fclose(f3);
            CHECK(KP_ProfileLoad(&loaded, s3_path) == 1, "load schema=3 Full KPX autorecord cfg");
            CHECK(loaded.preset == KP_PRESET_EXT_FULL && KP_ProfileGetFloat(&loaded, i_svar) == 50.0f,
                  "schema=3 sv_autorecord=1 upgrades to 50 and preserves Full KPX preset");
        }
        f3 = fopen(s3_path, "w");
        if (f3)
        {
            fprintf(f3, "// kp_meta schema=3\n// kp_meta target=0\n// kp_meta preset=2\nset cl_autorecord \"1\"\nset sv_autorecord \"1\"\n");
            fclose(f3);
            CHECK(KP_ProfileLoad(&loaded, s3_path) == 1, "load schema=3 opted-in cl_autorecord cfg");
            CHECK(loaded.enabled[i_clar] == 1 && KP_ProfileGetFloat(&loaded, i_clar) == 20.0f,
                  "schema=3 cl_autorecord=1 upgrades to 20-demo cap");
        }
    }
}

static int g_mock_server_state = 1;
static int mock_server_state (void) { return g_mock_server_state; }
static int g_mock_kpx_opts = 1;
static int g_mock_user_opt_out_timers = 0;

static int mock_local_cvar (const char *cvar, char *out, int out_size)
{
    static const struct { const char *k; const char *v; } locals[] = {
        { "sv_no_weapon_rng",  "1"    },
        { "sv_killer_armor",   "1"    },
        { "sv_item_timers",    "1"    },
        { "bm_team_grenades",  "1"    },
        { "bm_cash_particles", "1"    },
        { "bm_team_softcoll",  "1"    },
        { "sv_easy_ladders",   "1"    },
        { "sv_auto_balance",   "1"    },
        { "sv_team_outline",   "0"    },
        { "sv_respawn_time",   "4.5"  },
        { "sv_respawn_armor",  "25"   },
        { "cl_armor_puff",     "1"    },
        { "r_blood_lighting",  "1"    },
        { "cl_zoom_sens",      "1"    },
        { "s_ext_audio",       "1"    },
        { "cl_bag_view",       "0"    },
        { "crash_quick_nade",  "1"    },
        { "crash_team_outline","1"    },
        { "crash_kick",        "1"    },
        { "crash_sniper_hs",   "1"    },
        { "crash_easy_bomb",   "1"    },
        { "g_entity_scale",    "1"    },
        { "cl_crash_radar",    "1"    },
        { "cl_bot_icon",       "1"    },
        { "cl_chat_glow",      "1"    }
    };
    int i;
    if (_stricmp(cvar, "kp_client_kpx_opts") == 0)
    {
        if (out && out_size > 0)
        {
            strncpy(out, g_mock_kpx_opts ? "1" : "0", (size_t)out_size - 1);
            out[out_size - 1] = 0;
        }
        return 1;
    }
    if (g_mock_user_opt_out_timers
        && (_stricmp(cvar, "sv_item_timers") == 0
            || _stricmp(cvar, "bm_team_grenades") == 0
            || _stricmp(cvar, "sv_auto_balance") == 0
            || _stricmp(cvar, "g_entity_scale") == 0
            || _stricmp(cvar, "crash_easy_bomb") == 0))
    {
        if (out && out_size > 0)
        {
            strncpy(out, "0", (size_t)out_size - 1);
            out[out_size - 1] = 0;
        }
        return 1;
    }
    for (i = 0; i < (int)(sizeof(locals) / sizeof(locals[0])); i++)
    {
        if (_stricmp(cvar, locals[i].k) == 0)
        {
            if (out && out_size > 0)
            {
                strncpy(out, locals[i].v, (size_t)out_size - 1);
                out[out_size - 1] = 0;
            }
            return 1;
        }
    }
    return 0;
}

static void test_patched_preset_purity (void)
{
    /* PERMANENT ALLOWLIST: Patched preset MUST ONLY contain stock + MH Community Patch +
     * MonkeyMod 2.1 + kpded2 features — NEVER any KPX-exclusive feature. */
    static const char *const patched_allowlist[] = {
        /* Client: MH Community Patch */
        "r_hires",
        "gl_shadowstyle",
        "r_directional_lighting",
        "cl_adjustfov",
        "ogg_enable",
        "s_reverb",
        "s_models",
        "s_async",
        "cl_async",
        "net_compress",
        "sys_precisetiming",
        /* Gameplay: MonkeyMod 2.1 map entities */
        "dm_lightramp",
        "dm_cast_bum",
        "dm_jumppad_lock",
        "dm_props",
        "dm_modern_entities",
        /* kpded2 dedicated server */
        "sv_compress",
        "sv_compress_downloads",
        "sv_antilag",
        "sv_antiwallhack",
        "sv_autoidle",
        "allow_download_paks",
        "allow_download_pics",
        /* MonkeyMod 2.1 server */
        "antilag",
        "props"
    };
    const int allow_n = (int)(sizeof(patched_allowlist) / sizeof(patched_allowlist[0]));
    kp_profile_t van, pat, full, cust;
    int i, j, count = KP_FeatureCount();
    int van_on = 0, pat_on = 0;

    KP_ProfileInitPreset(&van, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
    KP_ProfileInitPreset(&pat, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
    KP_ProfileInitPreset(&full, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);

    for (i = 0; i < count; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        if (van.enabled[i])
        {
            van_on++;
            CHECK(_stricmp(f->cvar, "gl_pow2") == 0 || _stricmp(f->cvar, "m_interpolate") == 0,
                  "Vanilla preset must ONLY enable gl_pow2 and m_interpolate");
        }
        if (pat.enabled[i])
        {
            int allowed = 0;
            pat_on++;
            for (j = 0; j < allow_n; j++)
            {
                if (_stricmp(f->cvar, patched_allowlist[j]) == 0)
                {
                    allowed = 1;
                    break;
                }
            }
            if (!allowed)
                fprintf(stderr, "  OFFENDING PATCHED FEATURE: %s (%s)\n", f->cvar, f->label);
            CHECK(allowed == 1, "Patched preset must NEVER include any non-(stock + MH/MonkeyMod) feature");
            CHECK(f->sync != KP_SYNC_SERVER_OPT, "Patched preset must NEVER enable a KPX server_opt feature");
        }
    }
    CHECK(van_on == 2, "Vanilla preset has exactly 2 enabled features (gl_pow2, m_interpolate)");
    CHECK(pat_on == allow_n, "Patched preset matches exact stock + MH/MonkeyMod allowlist count");

    /* Verify exact Vanilla/Patched/Full-KPX values for newly gated renderer/audio/input/Wave 2 cvars */
    {
        char vbuf[32];
        int i_aniso = KP_FeatureFind("gl_anisotropy");
        int i_sh = KP_FeatureFind("gl_shadows");
        int i_shs = KP_FeatureFind("gl_shadowstyle");
        int i_dir = KP_FeatureFind("r_directional_lighting");
        int i_post = KP_FeatureFind("r_post");
        int i_rev = KP_FeatureFind("s_reverb");
        int i_mi = KP_FeatureFind("m_interpolate");
        int i_vrl = KP_FeatureFind("vr_laser");
        int i_hcs = KP_FeatureFind("cl_hitconfirm_sound");

        CHECK(i_aniso >= 0 && i_sh >= 0 && i_shs >= 0 && i_dir >= 0 && i_post >= 0 && i_rev >= 0 && i_mi >= 0 && i_vrl >= 0 && i_hcs >= 0,
              "all preset-purity renderer/audio/input/VR cvars registered");
        if (i_aniso >= 0)
        {
            KP_ProfileGetValue(&van, i_aniso, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "1") == 0, "Vanilla gl_anisotropy=1");
            KP_ProfileGetValue(&pat, i_aniso, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "1") == 0, "Patched gl_anisotropy=1");
            KP_ProfileGetValue(&full, i_aniso, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "16") == 0, "Full KPX gl_anisotropy=16");
        }
        if (i_sh >= 0)
        {
            KP_ProfileGetValue(&van, i_sh, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "0") == 0, "Vanilla gl_shadows=0");
            KP_ProfileGetValue(&pat, i_sh, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "0") == 0, "Patched gl_shadows=0");
            KP_ProfileGetValue(&full, i_sh, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "2") == 0, "Full KPX gl_shadows=2");
        }
        if (i_dir >= 0)
        {
            KP_ProfileGetValue(&van, i_dir, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "1") == 0, "Vanilla r_directional_lighting=1");
            KP_ProfileGetValue(&pat, i_dir, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "2") == 0, "Patched r_directional_lighting=2");
            KP_ProfileGetValue(&full, i_dir, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "2") == 0, "Full KPX r_directional_lighting=2");
        }
        if (i_rev >= 0)
        {
            KP_ProfileGetValue(&van, i_rev, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "1") == 0, "Vanilla s_reverb=1");
            KP_ProfileGetValue(&pat, i_rev, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "2") == 0, "Patched s_reverb=2");
            KP_ProfileGetValue(&full, i_rev, vbuf, sizeof(vbuf)); CHECK(strcmp(vbuf, "2") == 0, "Full KPX s_reverb=2");
        }
        if (i_mi >= 0)
            CHECK(van.enabled[i_mi] == 1 && pat.enabled[i_mi] == 0 && full.enabled[i_mi] == 0,
                  "m_interpolate is 1 in Vanilla and 0 in Patched/Full KPX");
        if (i_post >= 0)
            CHECK(van.enabled[i_post] == 0 && pat.enabled[i_post] == 0 && full.enabled[i_post] == 1,
                  "r_post is 0 in Vanilla/Patched and 1 in Full KPX");
        if (i_vrl >= 0)
            CHECK(van.enabled[i_vrl] == 0 && pat.enabled[i_vrl] == 0 && full.enabled[i_vrl] == 0,
                  "vr_laser defaults OFF (0) in all presets");
        if (i_hcs >= 0)
            CHECK(van.enabled[i_hcs] == 0 && pat.enabled[i_hcs] == 0 && full.enabled[i_hcs] == 0,
                  "cl_hitconfirm_sound defaults OFF (0) in all presets");
    }

    /* Explicit audit: EVERY KPX Crash, Wave 2, and client/server enhancement MUST be OFF in Patched & Vanilla */
    {
        static const char *const patched_must_be_off[] = {
            "kp_client_kpx_opts",
            "cl_kpxnet",
            "cl_interp_ring",
            "cl_pred_movers",
            "cl_hitconfirm_hud",
            "cl_hitconfirm_sound",
            "cl_autoreconnect",
            "cl_httpdl",
            "r_post",
            "r_dewobble",
            "r_alphalightmaps",
            "r_picblend",
            "r_lightkeephue",
            "r_glowpulse",
            "r_gunflashlight",
            "r_flashlight_volumetric",
            "r_hires_font",
            "r_worldfast",
            "r_worldtexarray",
            "cl_ragdoll_nogib",
            "sv_kpx_vr_cmds",
            "cl_crash_radar",
            "cl_crash_scope",
            "cl_crash_bomb_lower",
            "cl_crash_controls",
            "cl_crash_team_arms",
            "cl_crash_gman_vip",
            "cl_flashlight_model",
            "r_async",
            "r_finelightmaps",
            "r_md3",
            "cl_vote_menu",
            "cl_kill_highlight",
            "cl_kill_teamcolor",
            "cl_kill_stats",
            "cl_server_feed",
            "cl_bot_icon",
            "cl_chat_glow",
            "cl_hurt_indicator",
            "cl_flashlight_smooth",
            "cl_armor_puff",
            "cl_mp_hands",
            "cl_reload_anim",
            "crash_kick",
            "crash_team_outline",
            "crash_radar_teammates",
            "crash_pointblank_2x",
            "crash_melee_50",
            "crash_backstab",
            "crash_weap_order",
            "crash_round_hold",
            "jb_crash_bot_vip",
            "jb_crash_bot_bomb",
            "s_spatial_eq",
            "s_doppler"
        };
        int pi;
        for (pi = 0; pi < (int)(sizeof(patched_must_be_off) / sizeof(patched_must_be_off[0])); pi++)
        {
            int idx = KP_FeatureFind(patched_must_be_off[pi]);
            CHECK(idx >= 0, "audited KPX enhancement exists in registry");
            if (idx >= 0)
            {
                CHECK(pat.enabled[idx] == 0, "Patched preset keeps audited KPX enhancement OFF");
                CHECK(van.enabled[idx] == 0, "Vanilla preset keeps audited KPX enhancement OFF");
            }
        }
    }

    /* Verify KP_ProfileSave preserves kp_client_kpx_opts across Custom transitions (no F-06 Custom cliff!) */
    {
        const char *p_van  = "build-opt\\feattest\\purity_van.cfg";
        const char *p_pat  = "build-opt\\feattest\\purity_pat.cfg";
        const char *p_full = "build-opt\\feattest\\purity_full.cfg";
        const char *p_cust_pat  = "build-opt\\feattest\\purity_cust_pat.cfg";
        const char *p_cust_full = "build-opt\\feattest\\purity_cust_full.cfg";
        kp_profile_t cust_full;
        char buf[32768];
        FILE *fp;
        size_t n;

        cust = pat;
        cust.enabled[KP_FeatureFind("r_bloom")] = 1;
        KP_ProfileNormalize(&cust);
        CHECK(cust.preset == KP_PRESET_CUSTOM, "Patched + r_bloom becomes Custom");

        cust_full = full;
        cust_full.enabled[KP_FeatureFind("r_bloom")] = 0;
        KP_ProfileNormalize(&cust_full);
        CHECK(cust_full.preset == KP_PRESET_CUSTOM, "Full KPX - r_bloom becomes Custom");

        CHECK(KP_ProfileSave(&van, p_van) == 1, "save vanilla cfg");
        CHECK(KP_ProfileSave(&pat, p_pat) == 1, "save patched cfg");
        CHECK(KP_ProfileSave(&full, p_full) == 1, "save full kpx cfg");
        CHECK(KP_ProfileSave(&cust, p_cust_pat) == 1, "save patched-derived custom cfg");
        CHECK(KP_ProfileSave(&cust_full, p_cust_full) == 1, "save full-derived custom cfg");

        fp = fopen(p_van, "r");
        CHECK(fp != NULL, "read vanilla cfg");
        if (fp) {
            n = fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0; fclose(fp);
            CHECK(strstr(buf, "set kp_client_kpx_opts \"0\"") != NULL, "Vanilla emits kp_client_kpx_opts 0");
            CHECK(strstr(buf, "set gl_anisotropy \"1\"") != NULL, "Vanilla emits gl_anisotropy 1");
            CHECK(strstr(buf, "set m_interpolate \"1\"") != NULL, "Vanilla emits m_interpolate 1");
            CHECK(strstr(buf, "set cl_kpxnet \"0\"") != NULL, "Vanilla emits cl_kpxnet 0");
            CHECK(strstr(buf, "set r_worldfast \"0\"") != NULL, "Vanilla emits r_worldfast 0");
        }

        fp = fopen(p_pat, "r");
        CHECK(fp != NULL, "read patched cfg");
        if (fp) {
            n = fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0; fclose(fp);
            CHECK(strstr(buf, "set kp_client_kpx_opts \"0\"") != NULL, "Patched emits kp_client_kpx_opts 0");
            CHECK(strstr(buf, "set gl_anisotropy \"1\"") != NULL, "Patched emits gl_anisotropy 1");
            CHECK(strstr(buf, "set m_interpolate \"0\"") != NULL, "Patched emits m_interpolate 0");
            CHECK(strstr(buf, "set cl_kpxnet \"0\"") != NULL, "Patched emits cl_kpxnet 0");
            CHECK(strstr(buf, "set cl_crash_radar \"0\"") != NULL, "Patched emits cl_crash_radar 0");
            CHECK(strstr(buf, "set cl_crash_scope \"0\"") != NULL, "Patched emits cl_crash_scope 0");
            CHECK(strstr(buf, "cl_crash_hypov8_weapons") == NULL, "Patched does not emit omitted cl_crash_hypov8_weapons");
            CHECK(strstr(buf, "set cl_crash_team_arms \"0\"") != NULL, "Patched emits cl_crash_team_arms 0");
            CHECK(strstr(buf, "set cl_crash_gman_vip \"0\"") != NULL, "Patched emits cl_crash_gman_vip 0");
            CHECK(strstr(buf, "set cl_crash_bomb_lower \"0\"") != NULL, "Patched emits cl_crash_bomb_lower 0");
            CHECK(strstr(buf, "set cl_crash_controls \"0\"") != NULL, "Patched emits cl_crash_controls 0");
            CHECK(strstr(buf, "set crash_team_outline \"0\"") != NULL, "Patched emits crash_team_outline 0");
            CHECK(strstr(buf, "set crash_radar_teammates \"0\"") != NULL, "Patched emits crash_radar_teammates 0");
            CHECK(strstr(buf, "set crash_weap_order \"0\"") != NULL, "Patched emits crash_weap_order 0");
            CHECK(strstr(buf, "set crash_round_hold \"0\"") != NULL, "Patched emits crash_round_hold 0");
            CHECK(strstr(buf, "set cl_vote_menu \"0\"") != NULL, "Patched emits cl_vote_menu 0");
            CHECK(strstr(buf, "set cl_chat_glow \"0\"") != NULL, "Patched emits cl_chat_glow 0");
            CHECK(strstr(buf, "set s_spatial_eq \"0\"") != NULL, "Patched emits s_spatial_eq 0");
            CHECK(strstr(buf, "set s_doppler \"0\"") != NULL, "Patched emits s_doppler 0");
        }

        fp = fopen(p_full, "r");
        CHECK(fp != NULL, "read full cfg");
        if (fp) {
            n = fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0; fclose(fp);
            CHECK(strstr(buf, "set kp_client_kpx_opts \"1\"") != NULL, "Full KPX emits kp_client_kpx_opts 1");
            CHECK(strstr(buf, "set r_post \"1\"") != NULL, "Full KPX emits r_post 1");
            CHECK(strstr(buf, "set gl_anisotropy \"16\"") != NULL, "Full KPX emits gl_anisotropy 16");
            CHECK(strstr(buf, "set vr_laser \"0\"") != NULL, "Full KPX emits vr_laser 0");
            CHECK(strstr(buf, "cl_crash_hypov8_weapons") == NULL, "Full KPX does not emit omitted cl_crash_hypov8_weapons");
            CHECK(strstr(buf, "set cl_crash_gman_vip \"0\"") != NULL, "Full KPX defaults cl_crash_gman_vip 0");
            CHECK(strstr(buf, "set crash_team_outline \"0\"") != NULL, "Full KPX defaults crash_team_outline 0");
            CHECK(strstr(buf, "set jb_crash_bot_vip \"0\"") != NULL, "Full KPX defaults jb_crash_bot_vip 0");
            CHECK(strstr(buf, "set cl_crash_radar \"1\"") != NULL, "Full KPX enables cl_crash_radar 1");
            CHECK(strstr(buf, "set cl_crash_scope \"1\"") != NULL, "Full KPX enables cl_crash_scope 1");
            CHECK(strstr(buf, "set cl_crash_team_arms \"1\"") != NULL, "Full KPX enables cl_crash_team_arms 1");
            CHECK(strstr(buf, "set crash_radar_teammates \"1\"") != NULL, "Full KPX enables crash_radar_teammates 1");
            CHECK(strstr(buf, "set crash_weap_order \"1\"") != NULL, "Full KPX enables crash_weap_order 1");
            CHECK(strstr(buf, "set crash_round_hold \"1\"") != NULL, "Full KPX enables crash_round_hold 1");
            CHECK(strstr(buf, "set jb_crash_bot_bomb \"0\"") != NULL, "Full KPX defaults jb_crash_bot_bomb 0");
            CHECK(strstr(buf, "set cl_chat_glow \"1\"") != NULL, "Full KPX enables cl_chat_glow 1");
            CHECK(strstr(buf, "set s_spatial_eq \"1\"") != NULL, "Full KPX enables s_spatial_eq 1");
            CHECK(strstr(buf, "set s_doppler \"1\"") != NULL, "Full KPX enables s_doppler 1");
        }

        fp = fopen(p_cust_pat, "r");
        CHECK(fp != NULL, "read patched-derived custom cfg");
        if (fp) { n = fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0; fclose(fp); CHECK(strstr(buf, "set kp_client_kpx_opts \"0\"") != NULL, "Custom derived from Patched preserves kp_client_kpx_opts 0 (no cliff)"); }

        fp = fopen(p_cust_full, "r");
        CHECK(fp != NULL, "read full-derived custom cfg");
        if (fp) { n = fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0; fclose(fp); CHECK(strstr(buf, "set kp_client_kpx_opts \"1\"") != NULL, "Custom derived from Full KPX preserves kp_client_kpx_opts 1 (no cliff)"); }
    }
}

static void test_svopts_resolution (void)
{
    char rem[64];

    KP_OptSetHooks(mock_server_state, mock_local_cvar);
    KP_OptReset();

    /* 1. Offline / hosting (server_state != 0): always uses local cvars */
    g_mock_server_state = 1;
    CHECK(KP_OptIsRemoteKPX() == 0, "offline is not remote KPX");
    CHECK(KP_OptEnabled("sv_no_weapon_rng") == 1, "offline reads local server opt");
    CHECK(KP_OptEnabled("bm_team_softcoll") == 1, "offline reads local bagman server opt");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_time", 1.0f) - 4.5f)) < 0.001, "offline reads local numeric opt");
    CHECK(KP_OptEnabled("cl_armor_puff") == 1, "offline reads local client opt");
    CHECK(KP_OptEnabled("cl_bag_view") == 0, "offline reads local client opt OFF");

    /* 2. Connected to remote vanilla / non-KPX server: SERVER_OPT -> stock default, CLIENT -> local */
    g_mock_server_state = 0;
    CHECK(KP_OptIsRemoteKPX() == 0, "remote vanilla is not remote KPX");
    CHECK(KP_OptEnabled("sv_no_weapon_rng") == 0, "remote vanilla forces sv_no_weapon_rng to stock 0");
    CHECK(KP_OptEnabled("sv_killer_armor") == 0, "remote vanilla forces sv_killer_armor to stock 0");
    CHECK(KP_OptEnabled("sv_item_timers") == 0, "remote vanilla forces sv_item_timers to stock 0");
    CHECK(KP_OptEnabled("bm_team_softcoll") == 0, "remote vanilla forces bm_team_softcoll to stock 0");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_time", 1.0f) - 1.0f)) < 0.001, "remote vanilla forces sv_respawn_time to stock 1.0");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_armor", -1.0f) - (-1.0f))) < 0.001, "remote vanilla forces sv_respawn_armor to stock -1");
    CHECK(KP_OptEnabled("cl_armor_puff") == 1, "remote vanilla keeps client feature cl_armor_puff ON");
    CHECK(KP_OptEnabled("r_blood_lighting") == 1, "remote vanilla keeps client feature r_blood_lighting ON");
    CHECK(KP_OptEnabled("cl_zoom_sens") == 1, "remote vanilla keeps client feature cl_zoom_sens ON");
    CHECK(KP_OptEnabled("cl_crash_radar") == 1, "remote vanilla keeps client feature cl_crash_radar ON");
    CHECK(KP_OptEnabled("cl_bot_icon") == 1, "remote vanilla keeps client feature cl_bot_icon ON");
    CHECK(KP_OptEnabled("cl_chat_glow") == 1, "remote vanilla keeps client feature cl_chat_glow ON");
    CHECK(KP_OptEnabled("crash_quick_nade") == 0, "remote vanilla forces crash_quick_nade to stock 0");
    CHECK(KP_OptEnabled("crash_sniper_hs") == 0, "remote vanilla forces crash_sniper_hs to stock 0");
    CHECK(KP_OptEnabled("cl_bag_view") == 0, "remote vanilla keeps client feature cl_bag_view OFF");

    /* 3. Connected to remote KPX server: obeys server values, absent SERVER_OPT stays stock, CLIENT stays local */
    KP_OptApplyLine("sv_no_weapon_rng=1;sv_killer_armor=0;sv_item_timers=1;sv_respawn_time=2.5;sv_respawn_armor=15;");
    KP_OptApplyLine("bm_team_softcoll=1;crash_quick_nade=1;crash_sniper_hs=0;\n");
    KP_OptMarkSynced();
    CHECK(KP_OptIsRemoteKPX() == 1, "remote KPX detected after opts/optsend");
    CHECK(KP_OptGetRemote("sv_respawn_time", rem, sizeof(rem)) == 1 && strcmp(rem, "2.5") == 0, "KP_OptGetRemote returns server value");
    CHECK(KP_OptEnabled("sv_no_weapon_rng") == 1, "remote KPX obeys server ON");
    CHECK(KP_OptEnabled("sv_killer_armor") == 0, "remote KPX obeys server OFF even when local is ON");
    CHECK(KP_OptEnabled("sv_item_timers") == 1, "remote KPX obeys server sv_item_timers=1");
    CHECK(KP_OptEnabled("bm_team_softcoll") == 1, "remote KPX obeys server bm_team_softcoll=1");
    CHECK(KP_OptEnabled("crash_quick_nade") == 1, "remote KPX obeys server crash_quick_nade=1");
    CHECK(KP_OptEnabled("crash_sniper_hs") == 0, "remote KPX obeys server crash_sniper_hs=0 even when local is 1");
    CHECK(KP_OptEnabled("sv_melee_balance") == 0, "remote KPX absent server opt stays stock 0");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_time", 1.0f) - 2.5f)) < 0.001, "remote KPX obeys server numeric sv_respawn_time=2.5");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_armor", -1.0f) - 15.0f)) < 0.001, "remote KPX obeys server numeric sv_respawn_armor=15");
    CHECK(KP_OptEnabled("cl_armor_puff") == 1, "remote KPX keeps client feature cl_armor_puff");
    CHECK(KP_OptEnabled("cl_bot_icon") == 1, "remote KPX keeps client feature cl_bot_icon");
    CHECK(KP_OptEnabled("cl_chat_glow") == 1, "remote KPX keeps client feature cl_chat_glow");

    /* 4. Live update overrides existing key cleanly, then KP_OptReset clears state on disconnect */
    KP_OptApplyLine("sv_killer_armor=1;sv_respawn_time=0.5\n");
    CHECK(KP_OptEnabled("sv_killer_armor") == 1, "live opts update flips sv_killer_armor ON");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_time", 1.0f) - 0.5f)) < 0.001, "live opts update updates numeric");

    /* 4b. Patched / Vanilla (kp_client_kpx_opts=0) MUST NEVER enable ANY remote KPX server opt */
    KP_OptApplyLine("sv_item_timers=1;bm_team_grenades=1;bm_cash_particles=1;crash_team_outline=1;sv_team_outline=1;crash_kick=1;sv_auto_balance=2;sv_respawn_time=3.0;g_entity_scale=1;crash_easy_bomb=1;\n");
    KP_OptMarkSynced();
    g_mock_kpx_opts = 0;
    g_mock_user_opt_out_timers = 0;
    CHECK(KP_OptEnabled("sv_item_timers") == 0, "Patched blocks remote sv_item_timers=1");
    CHECK(KP_OptEnabled("bm_team_grenades") == 0, "Patched blocks remote bm_team_grenades=1");
    CHECK(KP_OptEnabled("bm_cash_particles") == 0, "Patched blocks remote bm_cash_particles=1");
    CHECK(KP_OptEnabled("crash_team_outline") == 0, "Patched blocks remote crash_team_outline=1");
    CHECK(KP_OptEnabled("sv_team_outline") == 0, "Patched blocks remote OFF-by-default sv_team_outline=1");
    CHECK(KP_OptEnabled("crash_kick") == 0, "Patched blocks remote crash_kick=1");
    CHECK(KP_OptEnabled("g_entity_scale") == 0, "Patched blocks remote g_entity_scale=1");
    CHECK(KP_OptEnabled("crash_easy_bomb") == 0, "Patched blocks remote crash_easy_bomb=1");
    CHECK(KP_OptGetFloat("sv_auto_balance", 0.0f) == 0.0f, "Patched blocks remote sv_auto_balance=2");
    CHECK(fabs((double)(KP_OptGetFloat("sv_respawn_time", 1.0f) - 1.0f)) < 0.001, "Patched blocks remote numeric sv_respawn_time");

    /* 4c. Full KPX / Custom user opt-out: defer to server, BUT never turn a KPX feature back ON if user has it OFF */
    g_mock_kpx_opts = 1;
    g_mock_user_opt_out_timers = 1;
    CHECK(KP_OptEnabled("sv_item_timers") == 0, "User opt-out keeps sv_item_timers OFF even when server has it ON");
    CHECK(KP_OptEnabled("bm_team_grenades") == 0, "User opt-out keeps bm_team_grenades OFF even when server has it ON");
    CHECK(KP_OptEnabled("g_entity_scale") == 0, "User opt-out keeps g_entity_scale OFF even when server has it ON (F-08)");
    CHECK(KP_OptEnabled("crash_easy_bomb") == 0, "User opt-out keeps crash_easy_bomb OFF even when server has it ON (F-08)");
    CHECK(KP_OptGetFloat("sv_auto_balance", 0.0f) == 0.0f, "User opt-out keeps sv_auto_balance OFF even when server has it ON");
    CHECK(KP_OptEnabled("bm_cash_particles") == 1, "Un-opted-out bm_cash_particles still obeys server ON");
    CHECK(KP_OptEnabled("crash_team_outline") == 1, "Un-opted-out crash_team_outline still obeys server ON");
    CHECK(KP_OptEnabled("sv_team_outline") == 1, "Full KPX still defers to server ON for OFF-by-default sv_team_outline");
    g_mock_user_opt_out_timers = 0;
    CHECK(KP_OptEnabled("sv_item_timers") == 1, "With local ON, sv_item_timers defers to server ON");
    CHECK(KP_OptEnabled("g_entity_scale") == 1, "With local ON, g_entity_scale defers to server ON");
    CHECK(KP_OptEnabled("crash_easy_bomb") == 1, "With local ON, crash_easy_bomb defers to server ON");
    CHECK(KP_OptGetFloat("sv_auto_balance", 0.0f) == 2.0f, "With local ON, sv_auto_balance defers to server mode=2");

    KP_OptReset();
    CHECK(KP_OptIsRemoteKPX() == 0, "KP_OptReset clears remote KPX flag");
    CHECK(KP_OptGetRemote("sv_respawn_time", rem, sizeof(rem)) == 0, "KP_OptReset clears override table");
    CHECK(KP_OptEnabled("sv_no_weapon_rng") == 0, "after reset while disconnected from KPX, falls back to stock on remote");

    /* 5. Auto-balance 3-mode (0=Off, 1=Per Map [default in Full KPX], 2=Per Round) profile preset + save/load round-trip */
    {
        kp_profile_t p, p2;
        int idx_ab = KP_FeatureFind("sv_auto_balance");
        char vbuf[32];
        const char *tmp_path = "feat_test_autobal.cfg";

        CHECK(idx_ab >= 0, "sv_auto_balance registered");
        KP_ProfileInitPreset(&p, KP_PRESET_VANILLA, KP_TARGET_KPDED2_KPX);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "0") == 0 && p.enabled[idx_ab] == 0, "Vanilla sets sv_auto_balance=0 (Off)");

        KP_ProfileInitPreset(&p, KP_PRESET_MODERN_ONLINE, KP_TARGET_KPDED2_KPX);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "0") == 0 && p.enabled[idx_ab] == 0, "Patched sets sv_auto_balance=0 (Off)");

        KP_ProfileInitPreset(&p, KP_PRESET_EXT_FULL, KP_TARGET_KPDED2_KPX);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "1") == 0 && p.enabled[idx_ab] == 1 && KP_ProfileDetectPreset(&p) == KP_PRESET_EXT_FULL,
              "Full KPX defaults sv_auto_balance=1 (Per Map)");

        KP_ProfileSetFloat(&p, idx_ab, 2.0f);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "2") == 0 && p.enabled[idx_ab] == 1 && KP_ProfileDetectPreset(&p) == KP_PRESET_CUSTOM,
              "Setting sv_auto_balance=2 (Per Round) marks Custom");

        CHECK(KP_ProfileSave(&p, tmp_path) == 1, "save autobal=2 profile");
        CHECK(KP_ProfileLoad(&p2, tmp_path) == 1, "load autobal=2 profile");
        KP_ProfileGetValue(&p2, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "2") == 0 && p2.enabled[idx_ab] == 1, "round-trip preserves sv_auto_balance=2");
        remove(tmp_path);

        KP_ProfileSetFloat(&p, idx_ab, 0.0f);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "0") == 0 && p.enabled[idx_ab] == 0, "Setting sv_auto_balance=0 clears enabled");

        KP_ProfileSetFloat(&p, idx_ab, 1.0f);
        KP_ProfileGetValue(&p, idx_ab, vbuf, sizeof(vbuf));
        CHECK(strcmp(vbuf, "1") == 0 && p.enabled[idx_ab] == 1 && KP_ProfileDetectPreset(&p) == KP_PRESET_EXT_FULL,
              "Returning sv_auto_balance=1 restores Full KPX preset");
    }

    /* 6. Workstream 3, entity _color & prediction client features: ON in Full KPX, OFF in Vanilla & Patched */
    {
        static const char *const ws3[] = { "r_painskins_fallback", "cl_crash_countdown", "cl_crash_last_alive", "r_entity_color", "cl_pred_movers", "cl_pred_crouch" };
        kp_profile_t pv, pp, pf;
        int k;

        KP_ProfileInitPreset(&pv, KP_PRESET_VANILLA, KP_TARGET_CLIENT);
        KP_ProfileInitPreset(&pp, KP_PRESET_MODERN_ONLINE, KP_TARGET_CLIENT);
        KP_ProfileInitPreset(&pf, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
        for (k = 0; k < 6; k++)
        {
            int idx = KP_FeatureFind(ws3[k]);
            CHECK(idx >= 0, "workstream 3 / entity_color feature registered");
            if (idx >= 0)
            {
                CHECK(pv.enabled[idx] == 0, "Vanilla disables client feature");
                CHECK(pp.enabled[idx] == 0, "Patched disables client feature");
                CHECK(pf.enabled[idx] == 1, "Full KPX enables client feature");
            }
        }
    }

    KP_OptSetHooks(NULL, NULL);
}

int main (void)
{
    test_registry_integrity();
    test_presets_and_normalization();
    test_patched_preset_purity();
    test_roundtrip_and_cli();
    test_v0422_features_and_numerics();
    test_svopts_resolution();

    if (g_fails == 0)
    {
        printf("feat_test: ALL PASSED (%d features checked)\n", KP_FeatureCount());
        return 0;
    }
    fprintf(stderr, "feat_test: %d FAILURE(S)\n", g_fails);
    return 1;
}
