/*
 * cl_vr.c: Client-side OpenXR VR controller, seated KB+M tracking, anti-wall-peek
 * clamping, and UI quad layer positioning for KPX.
 */
#define KPLOG_AREA LA_CLIENT
#include "client.h"
#include "cl_vr.h"
#include "cl_vote.h"
#include "cl_kpxmenu.h"

#include <math.h>
#include <string.h>

/* ---- VR Cvars ---- */
static cvar_t *vr_enable;
static cvar_t *vr_worldscale;
static cvar_t *vr_hud_dist;
static cvar_t *vr_hud_width;
static cvar_t *vr_gui_scale;
static cvar_t *vr_hud_follow;
static cvar_t *vr_menu_stationary;
static cvar_t *vr_comfort_nokick;
static cvar_t *vr_kbm_pitch;
static cvar_t *vr_turn_snap;
static cvar_t *vr_mirror;
static cvar_t *vr_max_lean;
/* Phase 2: Motion controllers, locomotion, laser, haptics, comfort vignette */
static cvar_t *vr_controllers;
static cvar_t *vr_handedness;
static cvar_t *vr_move_mode;
static cvar_t *vr_turn_speed;
static cvar_t *vr_laser;
static cvar_t *vr_haptics;
static cvar_t *vr_vignette;
static cvar_t *vr_gun_pitch;
static cvar_t *vr_melee_speed;

/* ---- Client VR State ---- */
static struct {
    const kp_vr_ref_t *api;
    int                active;
    int                init_failed;
    int                has_frame;
    kp_vr_frame_t      frame;

    kp_vr_recenter_t   recenter;
    int                want_recenter;

    /* Seated KB+M mouse aim state (body_yaw_rel relative to server delta_angles[YAW];
     * aim_pitch is world mouse pitch in [-89, 89]). Crosshair, gun, and WASD forward follow mouse;
     * HMD head tracking layers 6DOF free-look on top. */
    int                body_yaw_initialized;
    float              body_yaw_rel;
    float              aim_pitch;
    float              snap_accum;
    int                was_gameplay_1p;

    /* Latest recentered HMD head angles (relative to body_yaw) */
    float              hmd_rel_pitch;
    float              hmd_rel_yaw;
    float              hmd_rel_roll;
    int                hmd_angles_valid;

    /* Stationary menu quad anchor (horizon-level in LOCAL space while menu is open) */
    int                menu_was_open;
    kp_vr_pose_xr_t    menu_anchor_hmd;
    int                menu_locked_valid;

    /* Cutscene / Pawn-O-Matic / PM_FREEZE camera anchoring */
    int                in_cutscene;
    kp_vr_recenter_t   cut_recenter;
    int                want_cut_recenter;
    vec3_t             cut_last_org;
    float              cut_last_yaw;
    float              cut_last_pitch;

    /* Per-frame cached world poses (head center + left/right eyes) */
    int                world_poses_valid;
    vec3_t             last_base_org;
    vec3_t             last_base_angles;
    qboolean           last_allow_lean;
    qboolean           last_is_cutscene;
    vec3_t             head_org;
    vec3_t             head_angles;
    vec3_t             head_fwd;
    vec3_t             head_right;
    vec3_t             head_up;
    vec3_t             eye_org[2];
    vec3_t             eye_angles[2];
    vec3_t             aim_org;
    vec3_t             aim_angles;

    /* Phase 2: Tracked 6DOF hand poses in Kingpin world space */
    int                dom_pose_valid;
    vec3_t             dom_org;
    vec3_t             dom_angles;
    vec3_t             dom_fwd;
    vec3_t             dom_right;
    vec3_t             dom_up;

    int                off_pose_valid;
    vec3_t             off_org;
    vec3_t             off_angles;
    vec3_t             off_fwd;
    vec3_t             off_right;
    vec3_t             off_up;

    /* 3D weapon laser sight (computed from dominant hand pose) */
    int                laser_valid;
    int                laser_hit;
    vec3_t             laser_start;
    vec3_t             laser_end;

    /* Motion controller digital edge latches & continuous holds */
    int                prev_trigger[2];
    int                prev_grip[2];
    int                prev_stick_click[2];
    int                prev_a[2];
    int                prev_b[2];
    int                prev_menu[2];
    int                prev_tp_press[2];
    int                snap_latched;
    int                weap_latched;
    int                menu_nav_dir_y;
    int                menu_nav_dir_x;
    unsigned           menu_nav_next_y;
    unsigned           menu_nav_next_x;

    int                ctrl_attack_down;
    int                ctrl_activate_down;
    int                ctrl_jump_down;
    int                ctrl_crouch_toggle;
    int                ctrl_sneak_toggle;
    int                ctrl_fire_just_pressed;
    int                ctrl_menu_click_down;
    unsigned           ctrl_melee_attack_until;
    unsigned           off_b_press_ms;
    int                off_b_held_esc;
    unsigned           off_tp_cooldown_ms;
    int                server_vr_api;
    kp_vr_swipe_state_t dom_swipe;
    kp_vr_swipe_state_t off_swipe;
    kp_vr_swing_state_t dom_swing;
    float              ctrl_move_fwd;
    float              ctrl_move_side;
    float              last_smooth_turn_dps;
    unsigned           last_ctrl_ms;
    unsigned           last_tracked_ms;

    /* Damage haptic tracking & comfort vignette smoothing */
    int                last_health;
    int                last_health_valid;
    float              vignette_cur;

    /* Saved flat-screen display cvars for clean fallback if OpenXR init fails or VR exits */
    int                saved_flat_valid;
    float              saved_vid_fullscreen;
    float              saved_gl_multisample;
    char               saved_vid_size[64];
    int                fallback_active;
} cl_vr;

static float CL_VR_WrapAngle180(float a)
{
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

static const kp_vr_ref_t *CL_VR_GetRefAPI(void)
{
    if (cl_vr.api)
        return cl_vr.api;
    if (!re.GetVRInterface)
        return NULL;
    cl_vr.api = re.GetVRInterface();
    if (cl_vr.api && cl_vr.api->api_version != KP_VR_API_VERSION)
        cl_vr.api = NULL;
    return cl_vr.api;
}

static void CL_VR_ReleaseGameplayHolds(void)
{
    cl_vr.ctrl_attack_down = 0;
    cl_vr.ctrl_activate_down = 0;
    cl_vr.ctrl_jump_down = 0;
    cl_vr.ctrl_fire_just_pressed = 0;
    cl_vr.ctrl_melee_attack_until = 0;
    cl_vr.ctrl_move_fwd = 0.0f;
    cl_vr.ctrl_move_side = 0.0f;
    cl_vr.last_smooth_turn_dps = 0.0f;
}

static void CL_VR_ReleaseAllControllerHolds(void)
{
    CL_VR_ReleaseGameplayHolds();
    if (cl_vr.ctrl_menu_click_down) {
        cl_vr.ctrl_menu_click_down = 0;
        Key_Event(K_MOUSE1, false, Sys_Milliseconds());
    }
    cl_vr.ctrl_crouch_toggle = 0;
    cl_vr.ctrl_sneak_toggle = 0;
    cl_vr.off_b_press_ms = 0;
    cl_vr.off_b_held_esc = 0;
    memset(cl_vr.prev_trigger, 0, sizeof(cl_vr.prev_trigger));
    memset(cl_vr.prev_grip, 0, sizeof(cl_vr.prev_grip));
    memset(cl_vr.prev_stick_click, 0, sizeof(cl_vr.prev_stick_click));
    memset(cl_vr.prev_a, 0, sizeof(cl_vr.prev_a));
    memset(cl_vr.prev_b, 0, sizeof(cl_vr.prev_b));
    memset(cl_vr.prev_menu, 0, sizeof(cl_vr.prev_menu));
    memset(cl_vr.prev_tp_press, 0, sizeof(cl_vr.prev_tp_press));
    memset(&cl_vr.dom_swipe, 0, sizeof(cl_vr.dom_swipe));
    memset(&cl_vr.off_swipe, 0, sizeof(cl_vr.off_swipe));
    memset(&cl_vr.dom_swing, 0, sizeof(cl_vr.dom_swing));
    cl_vr.snap_latched = 0;
    cl_vr.weap_latched = 0;
    cl_vr.menu_nav_dir_y = 0;
    cl_vr.menu_nav_dir_x = 0;
}

void CL_VR_SetServerVRAPI(int enabled)
{
    cl_vr.server_vr_api = enabled ? 1 : 0;
}

void CL_VR_OnMapClear(void)
{
    CL_VR_ReleaseGameplayHolds();
    cl_vr.server_vr_api = 0;
    cl_vr.ctrl_sneak_toggle = 0;
    cl_vr.ctrl_crouch_toggle = 0;
    cl_vr.off_b_press_ms = 0;
    cl_vr.off_b_held_esc = 0;
    cl_vr.off_tp_cooldown_ms = 0;
    cl_vr.in_cutscene = 0;
    cl_vr.cut_recenter.valid = 0;
    cl_vr.want_cut_recenter = 0;
    VectorClear(cl_vr.cut_last_org);
    cl_vr.cut_last_yaw = 0.0f;
    cl_vr.cut_last_pitch = 0.0f;
    cl_vr.was_gameplay_1p = 0;
    cl_vr.body_yaw_initialized = 0;
    cl_vr.aim_pitch = 0.0f;
    cl_vr.snap_accum = 0.0f;
    cl_vr.world_poses_valid = 0;
    cl_vr.dom_pose_valid = 0;
    cl_vr.off_pose_valid = 0;
    cl_vr.laser_valid = 0;
    cl_vr.laser_hit = 0;
    cl_vr.last_health = 0;
    cl_vr.last_health_valid = 0;
    cl_vr.vignette_cur = 0.0f;
    cl_vr.menu_locked_valid = 0;
    memset(&cl_vr.dom_swipe, 0, sizeof(cl_vr.dom_swipe));
    memset(&cl_vr.off_swipe, 0, sizeof(cl_vr.off_swipe));
    memset(&cl_vr.dom_swing, 0, sizeof(cl_vr.dom_swing));
    if (cl_vr.active && cl_vr.api) {
        if (cl_vr.api->SetCrosshair)
            cl_vr.api->SetCrosshair(NULL);
        if (cl_vr.api->SetLaser)
            cl_vr.api->SetLaser(NULL);
        if (cl_vr.api->SetVignette)
            cl_vr.api->SetVignette(0.0f);
    }
}

static int CL_VR_HasServerVRAPI(void)
{
    if (cl_vr.server_vr_api)
        return 1;
    if (Com_ServerState() != 0 && Cvar_VariableValue("sv_kpx_vr_cmds") != 0.0f)
        return 1;
    return 0;
}

static int CL_VR_CurrentWeaponIsMelee(void)
{
    int idx = cl.frame.playerstate.gunindex;
    const char *mname = NULL;
    int p;

    if (cl.configstrings && idx > 0 && idx < CL_MAX_MODELS())
        mname = cl.configstrings[CL_CS_MODELS() + idx];
    if ((!mname || !mname[0]) && cl.configstrings) {
        for (p = 0; p < MAX_MODEL_PARTS; p++) {
            int midx = cl.frame.playerstate.model_parts[p].modelindex;
            if (midx > 0 && midx < CL_MAX_MODELS() && cl.configstrings[CL_CS_MODELS() + midx][0]) {
                mname = cl.configstrings[CL_CS_MODELS() + midx];
                break;
            }
        }
    }
    if (!mname || !mname[0])
        return 0;
    if (strstr(mname, "blakjak") || strstr(mname, "BLAKJAK")
        || strstr(mname, "crowbar") || strstr(mname, "CROWBAR"))
        return 1;
    return 0;
}

static int CL_VR_DomHand(void)
{
    return (vr_handedness && vr_handedness->value != 0.0f) ? KP_VR_HAND_LEFT : KP_VR_HAND_RIGHT;
}

static int CL_VR_OffHand(void)
{
    return 1 - CL_VR_DomHand();
}

int CL_VR_IsLeftHanded(void)
{
    return (vr_handedness && vr_handedness->value != 0.0f) ? 1 : 0;
}

int CL_VR_ControllersActive(void)
{
    if (!cl_vr.active || !cl_vr.has_frame || !cl_vr.frame.controllers_ready)
        return 0;
    if (vr_controllers && vr_controllers->value == 0.0f)
        return 0;
    return (cl_vr.frame.hands[0].aim_valid || cl_vr.frame.hands[0].grip_valid
            || cl_vr.frame.hands[1].aim_valid || cl_vr.frame.hands[1].grip_valid) ? 1 : 0;
}

void CL_VR_TriggerHaptic(int hand, float amplitude, float duration_sec, float frequency_hz)
{
    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->TriggerHaptic)
        return;
    if (vr_haptics && vr_haptics->value == 0.0f)
        return;
    if (vr_controllers && vr_controllers->value == 0.0f)
        return;
    cl_vr.api->TriggerHaptic(hand, amplitude, duration_sec, frequency_hz);
}

void CL_VR_OnWeaponFire(int weapon, int silenced)
{
    int dom;
    float amp = 0.55f;
    float dur = 0.045f;

    if (!CL_VR_ControllersActive())
        return;
    dom = CL_VR_DomHand();

    switch (weapon) {
    case MZ_SHOTGUN:
    case MZ_SSHOTGUN:
        amp = 0.95f; dur = 0.095f;
        break;
    case MZ_ROCKET:
    case MZ_GRENADE:
        amp = 1.00f; dur = 0.120f;
        break;
    case MZ_RAILGUN:
        amp = 0.90f; dur = 0.085f;
        break;
    case MZ_BARMACHINEGUN:
    case MZ_BARMACHINEGUN2:
        amp = 0.72f; dur = 0.055f;
        break;
    case MZ_MACHINEGUN:
    case MZ_CHAINGUN1:
    case MZ_CHAINGUN2:
    case MZ_CHAINGUN3:
        amp = 0.52f; dur = 0.040f;
        break;
    case MZ_PISTOL:
    case MZ_PISTOL_DAMAGE_MOD:
        amp = 0.65f; dur = 0.050f;
        break;
    case MZ_SPISTOL:
        amp = 0.35f; dur = 0.032f;
        break;
    case MZ_BLACKJACK_SWING:
    case MZ_CROWBAR_SWING:
        amp = 0.30f; dur = 0.035f;
        break;
    case MZ_BLACKJACK_HIT:
    case MZ_CROWBAR_HIT:
        amp = 0.85f; dur = 0.080f;
        break;
    default:
        amp = 0.50f; dur = 0.045f;
        break;
    }

    if (silenced)
        amp *= 0.6f;

    CL_VR_TriggerHaptic(dom, amp, dur, 0.0f);
}

static void CL_VR_Stop(void)
{
    CL_VR_ReleaseAllControllerHolds();
    if (cl_vr.api && cl_vr.api->Shutdown && cl_vr.active)
        cl_vr.api->Shutdown();
    cl_vr.active = 0;
    cl_vr.has_frame = 0;
    cl_vr.hmd_angles_valid = 0;
    cl_vr.body_yaw_initialized = 0;
    cl_vr.aim_pitch = 0.0f;
    cl_vr.snap_accum = 0.0f;
    cl_vr.was_gameplay_1p = 0;
    cl_vr.menu_was_open = 0;
    cl_vr.menu_locked_valid = 0;
    cl_vr.in_cutscene = 0;
    cl_vr.cut_recenter.valid = 0;
    cl_vr.want_cut_recenter = 0;
    cl_vr.dom_pose_valid = 0;
    cl_vr.off_pose_valid = 0;
    cl_vr.laser_valid = 0;
    cl_vr.last_health_valid = 0;
    cl_vr.vignette_cur = 0.0f;
}

static void CL_VR_SaveFlatScreenCvars(void)
{
    cvar_t *cv_fs = Cvar_FindVar("vid_fullscreen");
    cvar_t *cv_sz = Cvar_FindVar("vid_size");
    cvar_t *cv_ms = Cvar_FindVar("gl_multisample");

    cl_vr.saved_vid_fullscreen = cv_fs ? cv_fs->value : 0.0f;
    Com_sprintf(cl_vr.saved_vid_size, sizeof(cl_vr.saved_vid_size), "%s",
                (cv_sz && cv_sz->string) ? cv_sz->string : "");
    cl_vr.saved_gl_multisample = cv_ms ? cv_ms->value : 0.0f;
    cl_vr.saved_flat_valid = 1;
}

static void CL_VR_RestoreFlatScreenMode(void)
{
    int need_restart = (Cvar_VariableValue("_vr_mode_applied") != 0.0f) ? 1 : 0;

    if (cl_vr.saved_flat_valid) {
        cvar_t *cv_fs = Cvar_FindVar("vid_fullscreen");
        cvar_t *cv_sz = Cvar_FindVar("vid_size");
        cvar_t *cv_ms = Cvar_FindVar("gl_multisample");

        if (cv_fs && cv_fs->value != cl_vr.saved_vid_fullscreen) {
            Cvar_SetValue("vid_fullscreen", cl_vr.saved_vid_fullscreen);
            cv_fs->modified = false;
            need_restart = 1;
        }
        if (cv_sz && strcmp(cv_sz->string, cl_vr.saved_vid_size) != 0) {
            Cvar_Set("vid_size", cl_vr.saved_vid_size);
            cv_sz->modified = false;
            need_restart = 1;
        }
        if (cv_ms && cv_ms->value != cl_vr.saved_gl_multisample) {
            Cvar_SetValue("gl_multisample", cl_vr.saved_gl_multisample);
            cv_ms->modified = false;
            need_restart = 1;
        }
    }

    if (need_restart) {
        cvar_t *cv_ref = Cvar_FindVar("vid_ref");
        if (cv_ref) {
            Com_Printf("VR: restoring flat-screen video mode (fullscreen/resolution/MSAA).\n");
            cv_ref->modified = true;
        }
    }
}

static int CL_VR_Start(void)
{
    const kp_vr_ref_t *api = CL_VR_GetRefAPI();

    if (!cl_vr.saved_flat_valid || Cvar_VariableValue("_vr_mode_applied") == 0.0f)
        CL_VR_SaveFlatScreenCvars();

    if (!api || !api->Init) {
        Com_Printf("VR: active renderer does not expose OpenXR VR support (use ref_kpx.dll).\n");
        cl_vr.init_failed = 1;
        cl_vr.fallback_active = 1;
        Cvar_Set("_vr_fallback", "1");
        CL_VR_RestoreFlatScreenMode();
        return 0;
    }

    if (!api->Init()) {
        cl_vr.init_failed = 1;
        cl_vr.active = 0;
        cl_vr.fallback_active = 1;
        Cvar_Set("_vr_fallback", "1");
        Com_Printf("VR: falling back to flat-screen mode (run 'vr_restart' after starting SteamVR).\n");
        CL_VR_RestoreFlatScreenMode();
        return 0;
    }

    cl_vr.fallback_active = 0;
    Cvar_Set("_vr_fallback", "0");
    cl_vr.active = 1;
    cl_vr.init_failed = 0;
    cl_vr.has_frame = 0;
    cl_vr.recenter.valid = 0;
    cl_vr.want_recenter = 1;
    cl_vr.body_yaw_rel = cl.viewangles[YAW];
    cl_vr.body_yaw_initialized = 1;
    cl_vr.aim_pitch = 0.0f;
    cl_vr.snap_accum = 0.0f;
    cl_vr.was_gameplay_1p = 0;
    cl_vr.hmd_rel_pitch = 0.0f;
    cl_vr.hmd_rel_yaw = 0.0f;
    cl_vr.hmd_rel_roll = 0.0f;
    cl_vr.hmd_angles_valid = 0;
    cl_vr.menu_was_open = 0;
    cl_vr.menu_locked_valid = 0;
    cl_vr.in_cutscene = 0;
    cl_vr.cut_recenter.valid = 0;
    cl_vr.want_cut_recenter = 0;
    Com_Printf("VR: active! Run 'vr_recenter' (e.g. bind f8 vr_recenter) to center seated view, 'vr_status' for info.\n");
    return 1;
}

static void CL_VR_ApplyRecenterNow(int from_runtime)
{
    if (!cl_vr.active)
        return;

    if (cl_vr.has_frame && cl_vr.frame.poses_valid) {
        /* Fold current gaze-to-crosshair yaw offset into body_yaw_rel so the 3D world does not
         * jump abruptly while the crosshair & forward direction snap directly in front of you. */
        if (!cl_vr.in_cutscene && cl_vr.hmd_angles_valid) {
            if (!cl_vr.body_yaw_initialized) {
                cl_vr.body_yaw_rel = cl.viewangles[YAW];
                cl_vr.body_yaw_initialized = 1;
            }
            cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + cl_vr.hmd_rel_yaw);
        }
        KP_VR_CaptureRecenter(&cl_vr.recenter, &cl_vr.frame.head_pose);
        cl_vr.want_recenter = 0;
        cl_vr.hmd_rel_yaw = 0.0f;
        if (!cl_vr.in_cutscene)
            cl_vr.aim_pitch = 0.0f;
        cl_vr.menu_locked_valid = 0;
        if (cl_vr.in_cutscene)
            KP_VR_CaptureRecenter(&cl_vr.cut_recenter, &cl_vr.frame.head_pose);
        cl_vr.want_cut_recenter = 0;
        CL_VR_SyncViewAngles();
        Com_Printf(from_runtime
                   ? "VR: recentered seated pose & crosshair (SteamVR recenter).\n"
                   : "VR: recentered seated pose & crosshair.\n");
    } else {
        cl_vr.want_recenter = 1;
        cl_vr.want_cut_recenter = 1;
        cl_vr.menu_locked_valid = 0;
        if (!from_runtime)
            Com_Printf("VR: recenter queued for next tracked pose.\n");
    }
}

void CL_VR_Recenter(void)
{
    CL_VR_ApplyRecenterNow(0);
}

static void CL_VR_Recenter_f(void)
{
    if (!cl_vr.active) {
        Com_Printf("VR: not active (set vr_enable 1 first).\n");
        return;
    }
    CL_VR_ApplyRecenterNow(0);
}

static void CL_VR_Restart_f(void)
{
    CL_VR_Stop();
    cl_vr.init_failed = 0;
    cl_vr.fallback_active = 0;
    Cvar_Set("_vr_fallback", "0");
    if (vr_enable && vr_enable->value == 0.0f)
        Cvar_SetValue("vr_enable", 1.0f);
    CL_VR_Start();
}

static const char *CL_VR_SessionStateName(int state)
{
    switch (state) {
    case 0: return "UNKNOWN";
    case 1: return "IDLE";
    case 2: return "READY";
    case 3: return "SYNCHRONIZED";
    case 4: return "VISIBLE";
    case 5: return "FOCUSED";
    case 6: return "STOPPING";
    case 7: return "LOSS_PENDING";
    case 8: return "EXITING";
    default: return "OTHER";
    }
}

static void CL_VR_Status_f(void)
{
    const kp_vr_ref_t *api = CL_VR_GetRefAPI();
    kp_vr_status_t st;

    if (!api || !api->GetStatus) {
        Com_Printf("VR: renderer has no VR interface.\n");
        return;
    }
    api->GetStatus(&st);
    Com_Printf("VR status:\n");
    Com_Printf("  vr_enable     : %d  (active=%d, session=%s)\n",
               vr_enable ? (int)vr_enable->value : 0, st.active, CL_VR_SessionStateName(st.session_state));
    if (st.runtime_name[0])
        Com_Printf("  runtime       : %s\n", st.runtime_name);
    if (st.system_name[0])
        Com_Printf("  headset       : %s\n", st.system_name);
    if (st.manifest_path[0])
        Com_Printf("  manifest      : %s\n", st.manifest_path);
    if (st.eye_width > 0)
        Com_Printf("  eye target    : %dx%d per eye (UI quad %dx%d)\n",
                   st.eye_width, st.eye_height, st.ui_width, st.ui_height);
    Com_Printf("  controllers   : ready=%d active=%d handedness=%s (L=%d R=%d)\n",
               st.controllers_ready, CL_VR_ControllersActive(),
               CL_VR_IsLeftHanded() ? "left" : "right",
               st.hand_tracked[0], st.hand_tracked[1]);
    if (st.interaction_profile[0][0])
        Com_Printf("  left profile  : %s\n", st.interaction_profile[0]);
    if (st.interaction_profile[1][0])
        Com_Printf("  right profile : %s\n", st.interaction_profile[1]);
    if (cl_vr.active && cl_vr.hmd_angles_valid)
        Com_Printf("  head angles   : pitch=%.1f yaw=%.1f roll=%.1f (body_yaw=%.1f)\n",
                   cl_vr.hmd_rel_pitch, cl_vr.hmd_rel_yaw, cl_vr.hmd_rel_roll, cl_vr.body_yaw_rel);
    if (st.last_error[0])
        Com_Printf("  last error    : %s\n", st.last_error);
}

void CL_VR_Init(void)
{
    memset(&cl_vr, 0, sizeof(cl_vr));

    vr_enable          = Cvar_Get("vr_enable", "0", CVAR_ARCHIVE);
    vr_worldscale      = Cvar_Get("vr_worldscale", "32.0", CVAR_ARCHIVE);
    vr_hud_dist        = Cvar_Get("vr_hud_dist", "2.2", CVAR_ARCHIVE);
    vr_hud_width       = Cvar_Get("vr_hud_width", "2.0", CVAR_ARCHIVE);
    vr_gui_scale       = Cvar_Get("vr_gui_scale", "2.0", CVAR_ARCHIVE);
    vr_hud_follow      = Cvar_Get("vr_hud_follow", "1", CVAR_ARCHIVE);
    vr_menu_stationary = Cvar_Get("vr_menu_stationary", "1", CVAR_ARCHIVE);
    vr_comfort_nokick  = Cvar_Get("vr_comfort_nokick", "1", CVAR_ARCHIVE);
    vr_kbm_pitch       = Cvar_Get("vr_kbm_pitch", "1", CVAR_ARCHIVE);
    vr_turn_snap       = Cvar_Get("vr_turn_snap", "0", CVAR_ARCHIVE);
    vr_mirror          = Cvar_Get("vr_mirror", "1", CVAR_ARCHIVE);
    vr_max_lean        = Cvar_Get("vr_max_lean", "24.0", CVAR_ARCHIVE);
    vr_controllers     = Cvar_Get("vr_controllers", "1", CVAR_ARCHIVE);
    vr_handedness      = Cvar_Get("vr_handedness", "0", CVAR_ARCHIVE);
    vr_move_mode       = Cvar_Get("vr_move_mode", "0", CVAR_ARCHIVE);
    vr_turn_speed      = Cvar_Get("vr_turn_speed", "150.0", CVAR_ARCHIVE);
    vr_laser           = Cvar_Get("vr_laser", "0", CVAR_ARCHIVE);
    vr_haptics         = Cvar_Get("vr_haptics", "1", CVAR_ARCHIVE);
    vr_vignette        = Cvar_Get("vr_vignette", "0.0", CVAR_ARCHIVE);
    vr_gun_pitch       = Cvar_Get("vr_gun_pitch", "0.0", CVAR_ARCHIVE);
    vr_melee_speed     = Cvar_Get("vr_melee_speed", "1.8", CVAR_ARCHIVE);

    Cvar_Get("_vr_fallback", "0", 0);
    Cvar_Get("_vr_mode_applied", "0", 0);
    CL_VR_SaveFlatScreenCvars();

    Cmd_AddCommand("vr_recenter", CL_VR_Recenter_f);
    Cmd_AddCommand("vr_restart", CL_VR_Restart_f);
    Cmd_AddCommand("vr_status", CL_VR_Status_f);
}

void CL_VR_Shutdown(void)
{
    CL_VR_Stop();
    cl_vr.api = NULL;
}

void CL_VR_OnRendererReload(void)
{
    /* Renderer already called GL_VR_Shutdown inside R_Shutdown; clear cached pointer and re-arm */
    CL_VR_ReleaseAllControllerHolds();
    cl_vr.api = NULL;
    cl_vr.active = 0;
    cl_vr.has_frame = 0;
    if (!cl_vr.fallback_active)
        cl_vr.init_failed = 0;
    cl_vr.hmd_angles_valid = 0;
    cl_vr.menu_locked_valid = 0;
    cl_vr.in_cutscene = 0;
    cl_vr.cut_recenter.valid = 0;
    cl_vr.want_cut_recenter = 0;
    cl_vr.dom_pose_valid = 0;
    cl_vr.off_pose_valid = 0;
    cl_vr.laser_valid = 0;
    cl_vr.last_health_valid = 0;
    cl_vr.vignette_cur = 0.0f;
}

static void CL_VR_CheckEnableCvar(void)
{
    int want;
    if (!vr_enable)
        return;

    want = (vr_enable->value != 0.0f) ? 1 : 0;
    if (vr_enable->modified) {
        vr_enable->modified = false;
        cl_vr.init_failed = 0;
        cl_vr.fallback_active = 0;
        Cvar_Set("_vr_fallback", "0");
    }

    if (want && !cl_vr.active && !cl_vr.init_failed) {
        CL_VR_Start();
    } else if (!want && (cl_vr.active || cl_vr.fallback_active || Cvar_VariableValue("_vr_mode_applied") != 0.0f)) {
        int was_active = cl_vr.active;
        CL_VR_Stop();
        cl_vr.fallback_active = 0;
        Cvar_Set("_vr_fallback", "0");
        CL_VR_RestoreFlatScreenMode();
        if (was_active)
            Com_Printf("VR: disabled.\n");
    }
}

void CL_VR_Frame(void)
{
    CL_VR_CheckEnableCvar();
}

int CL_VR_IsActive(void)
{
    return cl_vr.active && cl_vr.api && cl_vr.api->IsActive && cl_vr.api->IsActive();
}

int CL_VR_SuppressKick(void)
{
    return CL_VR_IsActive() && vr_comfort_nokick && vr_comfort_nokick->value != 0.0f;
}

void CL_VR_SyncViewAngles(void)
{
    float delta_pitch;
    float target_pitch;
    int decoupled;

    if (!cl_vr.active)
        return;
    if (cls.state != ca_active || cl.attractloop)
        return;
    if (cl.frame.playerstate.pmove.pm_type >= PM_DEAD)
        return;

    if (!cl_vr.body_yaw_initialized) {
        cl_vr.body_yaw_rel = cl.viewangles[YAW];
        cl_vr.body_yaw_initialized = 1;
    }

    delta_pitch = SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[PITCH]);
    if (delta_pitch > 180.0f)
        delta_pitch -= 360.0f;

    /* 6DOF motion controller aim: send converged dominant-hand aim ray directly to server */
    if (CL_VR_ControllersActive() && cl_vr.dom_pose_valid && cl_vr.last_allow_lean && !cl_vr.in_cutscene) {
        float delta_yaw = SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[YAW]);
        target_pitch = cl_vr.aim_angles[PITCH];
        if (target_pitch > 89.0f)  target_pitch = 89.0f;
        if (target_pitch < -89.0f) target_pitch = -89.0f;

        cl.viewangles[YAW]   = CL_VR_WrapAngle180(cl_vr.aim_angles[YAW] - delta_yaw);
        cl.viewangles[PITCH] = target_pitch - delta_pitch;
        cl.viewangles[ROLL]  = 0.0f;
        return;
    }

    decoupled = (!vr_kbm_pitch || vr_kbm_pitch->value != 0.0f) ? 1 : 0;
    if (decoupled) {
        /* KB+M decoupled mode: mouse controls crosshair, gun, and WASD movement direction;
         * HMD head tracking layers free-look on top without steering movement or aim. */
        target_pitch = cl_vr.aim_pitch;
        if (target_pitch > 89.0f)  target_pitch = 89.0f;
        if (target_pitch < -89.0f) target_pitch = -89.0f;

        cl.viewangles[YAW]   = CL_VR_WrapAngle180(cl_vr.body_yaw_rel);
        cl.viewangles[PITCH] = target_pitch - delta_pitch;
        cl.viewangles[ROLL]  = 0.0f;
    } else {
        if (!cl_vr.hmd_angles_valid)
            return;
        target_pitch = cl_vr.hmd_rel_pitch;
        if (target_pitch > 89.0f)  target_pitch = 89.0f;
        if (target_pitch < -89.0f) target_pitch = -89.0f;

        cl.viewangles[YAW]   = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + cl_vr.hmd_rel_yaw);
        cl.viewangles[PITCH] = target_pitch - delta_pitch;
        cl.viewangles[ROLL]  = 0.0f;
    }
}

void CL_VR_AddMouseLook(float dyaw_deg, float dpitch_deg)
{
    float snap;

    if (!cl_vr.active || cl_vr.in_cutscene)
        return;

    if (!cl_vr.body_yaw_initialized) {
        cl_vr.body_yaw_rel = cl.viewangles[YAW];
        cl_vr.body_yaw_initialized = 1;
    }

    snap = vr_turn_snap ? vr_turn_snap->value : 0.0f;
    if (snap >= 10.0f && snap <= 90.0f) {
        cl_vr.snap_accum += dyaw_deg;
        while (cl_vr.snap_accum >= snap) {
            cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + snap);
            cl_vr.snap_accum -= snap;
        }
        while (cl_vr.snap_accum <= -snap) {
            cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel - snap);
            cl_vr.snap_accum += snap;
        }
    } else {
        cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + dyaw_deg);
    }

    if (!vr_kbm_pitch || vr_kbm_pitch->value != 0.0f) {
        cl_vr.aim_pitch += dpitch_deg;
        if (cl_vr.aim_pitch > 89.0f)  cl_vr.aim_pitch = 89.0f;
        if (cl_vr.aim_pitch < -89.0f) cl_vr.aim_pitch = -89.0f;
    } else {
        cl_vr.aim_pitch = 0.0f;
    }

    CL_VR_SyncViewAngles();
}

int CL_VR_UsesWorldCrosshair(void)
{
    if (!cl_vr.active || !cl_vr.world_poses_valid)
        return 0;
    if (!cl_vr.last_allow_lean || cl_vr.in_cutscene)
        return 0;
    if (CL_VR_ControllersActive())
        return 1;
    if (vr_kbm_pitch && vr_kbm_pitch->value == 0.0f)
        return 0;
    return 1;
}

int CL_VR_GetDomHandPose(vec3_t out_org, vec3_t out_angles,
                         vec3_t out_fwd, vec3_t out_right, vec3_t out_up)
{
    if (!CL_VR_ControllersActive() || !cl_vr.dom_pose_valid || !cl_vr.last_allow_lean || cl_vr.in_cutscene)
        return 0;
    if (out_org)    VectorCopy(cl_vr.dom_org, out_org);
    if (out_angles) VectorCopy(cl_vr.dom_angles, out_angles);
    if (out_fwd)    VectorCopy(cl_vr.dom_fwd, out_fwd);
    if (out_right)  VectorCopy(cl_vr.dom_right, out_right);
    if (out_up)     VectorCopy(cl_vr.dom_up, out_up);
    return 1;
}

int CL_VR_GetOffHandPose(vec3_t out_org, vec3_t out_angles,
                         vec3_t out_fwd, vec3_t out_right, vec3_t out_up)
{
    if (!CL_VR_ControllersActive() || !cl_vr.off_pose_valid || !cl_vr.last_allow_lean || cl_vr.in_cutscene)
        return 0;
    if (out_org)    VectorCopy(cl_vr.off_org, out_org);
    if (out_angles) VectorCopy(cl_vr.off_angles, out_angles);
    if (out_fwd)    VectorCopy(cl_vr.off_fwd, out_fwd);
    if (out_right)  VectorCopy(cl_vr.off_right, out_right);
    if (out_up)     VectorCopy(cl_vr.off_up, out_up);
    return 1;
}

void CL_VR_UpdateControllerVisuals(void)
{
    kp_vr_laser_t lv;

    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->SetLaser)
        return;

    memset(&lv, 0, sizeof(lv));
    if (vr_laser && vr_laser->value != 0.0f
        && CL_VR_ControllersActive()
        && cl_vr.world_poses_valid
        && cl_vr.dom_pose_valid
        && cl_vr.laser_valid
        && cl_vr.last_allow_lean
        && !cl_vr.in_cutscene
        && cls.state == ca_active
        && !cl.attractloop
        && cl.frame.playerstate.pmove.pm_type < PM_DEAD)
    {
        lv.enabled = 1;
        VectorCopy(cl_vr.laser_start, lv.start);
        VectorCopy(cl_vr.laser_end, lv.end);
        lv.hit_valid = cl_vr.laser_hit ? 1 : 0;
        lv.rgba[0] = 1.0f;
        lv.rgba[1] = 0.12f;
        lv.rgba[2] = 0.10f;
        lv.rgba[3] = 0.85f;
    }
    cl_vr.api->SetLaser(&lv);
}

void CL_VR_ApplyControllerMove(usercmd_t *cmd, int apply_buttons)
{
    if (!cmd || !CL_VR_ControllersActive())
        return;

    if (!apply_buttons) {
        float f_speed = cl_forwardspeed ? cl_forwardspeed->value : 160.0f;
        float s_speed = cl_sidespeed ? cl_sidespeed->value : 160.0f;
        float u_speed = cl_upspeed ? cl_upspeed->value : 200.0f;
        int is_run = ((cl_run && cl_run->value != 0.0f) ? 1 : 0) ^ (cl_vr.ctrl_sneak_toggle ? 1 : 0);
        /* Match Kingpin's 2.5x run scale (cl_forwardspeed=160 -> 400 >= pm_maxspeed 300) so full
         * analog thumbstick deflection always reaches full run speed while partial press scales smoothly. */
        float fwd_scale = is_run ? (f_speed * 2.5f) : f_speed;
        float side_scale = is_run ? (s_speed * 2.5f) : s_speed;
        int fm, sm, um;

        if (is_run) {
            if (fwd_scale < 400.0f)  fwd_scale = 400.0f;
            if (side_scale < 400.0f) side_scale = 400.0f;
        }
        fm = (int)cmd->forwardmove + (int)(cl_vr.ctrl_move_fwd * fwd_scale);
        sm = (int)cmd->sidemove    + (int)(cl_vr.ctrl_move_side * side_scale);
        um = (int)cmd->upmove;
        if (cl_vr.ctrl_jump_down)
            um += (int)(u_speed * (is_run ? 2.5f : 1.0f));
        else if (cl_vr.ctrl_crouch_toggle)
            um -= (int)u_speed;

        if (fm > 400)  fm = 400;
        if (fm < -400) fm = -400;
        if (sm > 400)  sm = 400;
        if (sm < -400) sm = -400;
        if (um > 400)  um = 400;
        if (um < -400) um = -400;

        cmd->forwardmove = (short)fm;
        cmd->sidemove    = (short)sm;
        cmd->upmove      = (short)um;
    } else {
        if (cl_vr.ctrl_attack_down || cl_vr.ctrl_fire_just_pressed
            || (cl_vr.ctrl_melee_attack_until != 0 && Sys_Milliseconds() < cl_vr.ctrl_melee_attack_until))
            cmd->buttons |= BUTTON_ATTACK;
        cl_vr.ctrl_fire_just_pressed = 0;

        if (cl_vr.ctrl_activate_down)
            cmd->buttons |= 4;  /* Kingpin +activate button bit */
    }
}

int CL_VR_ControllerHasInput(void)
{
    if (!CL_VR_ControllersActive())
        return 0;
    if (cl_vr.ctrl_attack_down || cl_vr.ctrl_activate_down || cl_vr.ctrl_jump_down
        || cl_vr.ctrl_crouch_toggle || cl_vr.ctrl_fire_just_pressed
        || (cl_vr.ctrl_melee_attack_until != 0 && Sys_Milliseconds() < cl_vr.ctrl_melee_attack_until))
        return 1;
    if (fabsf(cl_vr.ctrl_move_fwd) > 0.01f || fabsf(cl_vr.ctrl_move_side) > 0.01f)
        return 1;
    return 0;
}

int CL_VR_ControllerFirePressed(void)
{
    return (CL_VR_ControllersActive() && cl_vr.ctrl_fire_just_pressed) ? 1 : 0;
}

int CL_VR_GetAimPose(vec3_t out_org, vec3_t out_angles)
{
    if (!cl_vr.active || !cl_vr.world_poses_valid)
        return 0;
    if (out_org)
        VectorCopy(cl_vr.aim_org, out_org);
    if (out_angles)
        VectorCopy(cl_vr.aim_angles, out_angles);
    return 1;
}

int CL_VR_GetLaserTarget(vec3_t out_pt, int *out_hit)
{
    if (!cl_vr.active || !cl_vr.world_poses_valid || !cl_vr.laser_valid)
        return 0;
    if (out_pt)
        VectorCopy(cl_vr.laser_end, out_pt);
    if (out_hit)
        *out_hit = cl_vr.laser_hit ? 1 : 0;
    return 1;
}

void CL_VR_SetWorldCrosshair(const kp_vr_crosshair_t *ch)
{
    if (cl_vr.active && cl_vr.api && cl_vr.api->SetCrosshair)
        cl_vr.api->SetCrosshair(ch);
}

float CL_VR_CrosshairFixedDist(void)
{
    float scale = vr_worldscale ? vr_worldscale->value : 32.0f;
    float dist_m = vr_hud_dist ? vr_hud_dist->value : 2.2f;
    float dist_u;

    if (scale < 8.0f)   scale = 8.0f;
    if (scale > 128.0f) scale = 128.0f;
    if (dist_m < 1.5f)  dist_m = 1.5f;
    if (dist_m > 5.0f)  dist_m = 5.0f;

    /* Keep KBM crosshair at a fixed comfortable stereo convergence depth (~3m = 96u minimum)
     * so it never changes perceived size when approaching walls or objects. */
    dist_u = dist_m * scale;
    if (dist_u < 96.0f)
        dist_u = 96.0f;
    return dist_u;
}

void CL_VR_GetHudInset(int virt_w, int virt_h, int *out_x, int *out_y)
{
    /* Zero inward HUD inset: the VR UI quad already sits well inside the HMD lens FOV,
     * so placing HUD elements at the natural edges keeps corners clear and center unobstructed. */
    (void)virt_w;
    (void)virt_h;
    if (out_x) *out_x = 0;
    if (out_y) *out_y = 0;
}

void CL_VR_UpdateHeadAnglesFromFrame(void)
{
    float angles[3];

    if (!cl_vr.has_frame || !cl_vr.frame.poses_valid)
        return;

    if (cl_vr.want_recenter || !cl_vr.recenter.valid) {
        KP_VR_CaptureRecenter(&cl_vr.recenter, &cl_vr.frame.head_pose);
        cl_vr.want_recenter = 0;
    }

    KP_VR_TransformPoseToKp(&cl_vr.frame.head_pose, &cl_vr.recenter,
                            0.0f, 1.0f, NULL, angles, NULL, NULL, NULL);
    cl_vr.hmd_rel_pitch = angles[0];
    cl_vr.hmd_rel_yaw   = angles[1];
    cl_vr.hmd_rel_roll  = angles[2];
    cl_vr.hmd_angles_valid = 1;

    CL_VR_SyncViewAngles();
}

static void CL_VR_BuildUIParams(int menu_open, kp_vr_ui_params_t *out_params, float *out_w_m, float *out_h_m)
{
    int follow;
    int pin_menu;
    float gui_scale;
    float hs;
    float hud_fac;
    float aspect;

    gui_scale = vr_gui_scale ? vr_gui_scale->value : 2.0f;
    if (gui_scale < 0.5f) gui_scale = 0.5f;
    if (gui_scale > 3.5f) gui_scale = 3.5f;

    hs = Cvar_VariableValue("hudsize");
    if (hs < 0.0f)  hs = 0.0f;
    if (hs > 10.0f) hs = 10.0f;
    /* Visual Options 'hud size' (0..10, default 5) scales the physical VR UI quad (0.45x .. 0.93x,
     * ~81% of prior physical width across the slider so GUI sits comfortably inside VR FOV). */
    hud_fac = 0.45f + 0.048f * hs;

    memset(out_params, 0, sizeof(*out_params));
    out_params->distance_m = vr_hud_dist ? vr_hud_dist->value : 2.2f;
    /* Give the gameplay HUD quad a wider peripheral span (+20%) so portrait/health/ammo/cash
     * rest comfortably toward the corners, while keeping stationary menus compact for reading. */
    out_params->width_m    = (vr_hud_width ? vr_hud_width->value : 2.0f) * gui_scale * hud_fac
                           * (menu_open ? 1.0f : 1.20f);
    if (out_params->width_m < 0.4f)  out_params->width_m = 0.4f;
    if (out_params->width_m > 12.0f) out_params->width_m = 12.0f;

    follow   = vr_hud_follow ? (int)vr_hud_follow->value : 1;
    pin_menu = (menu_open && ((vr_menu_stationary && vr_menu_stationary->value != 0.0f) || follow == 2 || follow == 0)) ? 1 : 0;

    if (pin_menu) {
        if (cl_vr.has_frame && cl_vr.frame.poses_valid) {
            if (!cl_vr.menu_was_open || !cl_vr.menu_locked_valid) {
                cl_vr.menu_anchor_hmd = cl_vr.frame.head_pose;
                cl_vr.menu_locked_valid = 1;
            }
        }
        if (cl_vr.menu_locked_valid) {
            out_params->follow_mode = 2;
            out_params->local_pose = KP_VR_BuildHudQuadPoseLocal(&cl_vr.menu_anchor_hmd, out_params->distance_m);
        } else {
            out_params->follow_mode = 1;
        }
    } else if (follow == 0 && cl_vr.recenter.valid) {
        kp_vr_pose_xr_t ref_hmd;
        float half_rad = (float)(cl_vr.recenter.ref_yaw_deg * (M_PI / 180.0)) * 0.5f;
        ref_hmd.pos = cl_vr.recenter.ref_pos_xr;
        ref_hmd.ori.x = 0.0f;
        ref_hmd.ori.y = sinf(half_rad);
        ref_hmd.ori.z = 0.0f;
        ref_hmd.ori.w = cosf(half_rad);
        out_params->follow_mode = 0;
        out_params->local_pose = KP_VR_BuildHudQuadPoseLocal(&ref_hmd, out_params->distance_m);
        cl_vr.menu_locked_valid = 0;
    } else {
        out_params->follow_mode = 1;
        cl_vr.menu_locked_valid = 0;
    }

    aspect = (viddef.width > 0 && viddef.height > 0) ? ((float)viddef.height / (float)viddef.width) : (9.0f / 16.0f);
    if (out_w_m) *out_w_m = out_params->width_m;
    if (out_h_m) *out_h_m = out_params->width_m * aspect;
}

static void CL_VR_ProcessControllers(void)
{
    unsigned now_ms = Sys_Milliseconds();
    float dt = 0.011f;
    int menu_open;
    int vote_or_kpx;
    int dom, off;
    const kp_vr_hand_state_t *hd, *ho;
    int trig_now[2], grip_now[2];
    int h;

    if (cl_vr.last_ctrl_ms != 0 && now_ms >= cl_vr.last_ctrl_ms) {
        unsigned dms = now_ms - cl_vr.last_ctrl_ms;
        if (dms > 100) dms = 100;
        dt = (float)dms * 0.001f;
    }
    cl_vr.last_ctrl_ms = now_ms;

    menu_open = (cls.key_dest == key_menu || cls.key_dest == key_console
                 || CL_Vote_IsMenuOpen() || CL_KPXMenu_IsOpen() || m_mainmenu_active) ? 1 : 0;
    vote_or_kpx = (CL_Vote_IsMenuOpen() || CL_KPXMenu_IsOpen()) ? 1 : 0;

    /* Damage haptic pulse (works regardless of menu/aim state whenever alive and controllers active) */
    if (cls.state == ca_active && !cl.attractloop && cl.frame.playerstate.pmove.pm_type < PM_DEAD) {
        int cur_hp = cl.frame.playerstate.stats[STAT_HEALTH];
        if (cl_vr.last_health_valid && cur_hp < cl_vr.last_health && cur_hp >= 0) {
            int dmg = cl_vr.last_health - cur_hp;
            float amp = 0.30f + (float)dmg * 0.018f;
            float dur = 0.08f + (float)dmg * 0.0015f;
            if (amp > 1.0f) amp = 1.0f;
            if (dur > 0.16f) dur = 0.16f;
            CL_VR_TriggerHaptic(KP_VR_HAND_LEFT, amp, dur, 0.0f);
            CL_VR_TriggerHaptic(KP_VR_HAND_RIGHT, amp, dur, 0.0f);
        }
        cl_vr.last_health = cur_hp;
        cl_vr.last_health_valid = 1;
    } else {
        cl_vr.last_health_valid = 0;
        cl_vr.ctrl_crouch_toggle = 0;
    }

    if (!CL_VR_ControllersActive()) {
        /* Immediately release live movement/attack holds; keep crouch & edge latches across brief
         * (< 250ms) single-base-station occlusions, then fully reset if controllers stay off. */
        CL_VR_ReleaseGameplayHolds();
        if (cl_vr.ctrl_menu_click_down) {
            cl_vr.ctrl_menu_click_down = 0;
            Key_Event(K_MOUSE1, false, now_ms);
        }
        if (cl_vr.last_tracked_ms == 0 || (now_ms - cl_vr.last_tracked_ms) > 250u)
            CL_VR_ReleaseAllControllerHolds();
        if (cl_vr.api && cl_vr.api->SetMenuLaser)
            cl_vr.api->SetMenuLaser(NULL);
        goto update_vignette;
    }
    cl_vr.last_tracked_ms = now_ms;

    dom = CL_VR_DomHand();
    off = CL_VR_OffHand();
    hd = &cl_vr.frame.hands[dom];
    ho = &cl_vr.frame.hands[off];

    /* Hysteresis thresholds for analog trigger and grip/squeeze */
    for (h = 0; h < 2; h++) {
        float tv = cl_vr.frame.hands[h].trigger;
        float gv = cl_vr.frame.hands[h].grip;
        trig_now[h] = cl_vr.prev_trigger[h] ? (tv > 0.35f) : (tv > 0.55f);
        grip_now[h] = cl_vr.prev_grip[h]    ? (gv > 0.40f) : (gv > 0.65f);
    }

    if (menu_open) {
        kp_vr_menu_laser_t ml;
        int pointer_hit = 0;
        float dsx = 0.0f, dsy = 0.0f;
        int nav_y = 0, nav_x = 0;

        CL_VR_ReleaseGameplayHolds();
        memset(&ml, 0, sizeof(ml));

        /* Cast LOCAL-space pointer ray from dominant hand onto stationary 3D menu quad */
        if (CL_VR_WantsStationaryUI(1) && hd->aim_valid) {
            kp_vr_ui_params_t uip;
            float qw = 0.0f, qh = 0.0f, u = 0.0f, v = 0.0f, dist_m = 0.0f;
            kp_vr_vec3_t hit_xr;

            CL_VR_BuildUIParams(1, &uip, &qw, &qh);
            if (uip.follow_mode == 2 || uip.follow_mode == 0) {
                ml.enabled = 1;
                ml.start_xr = hd->aim_pose.pos;
                if (KP_VR_IntersectRayQuadLocal(&hd->aim_pose, &uip.local_pose, qw, qh,
                                                &u, &v, &dist_m, &hit_xr)) {
                    int win_x = (int)(u * (float)viddef.width + 0.5f);
                    int win_y = (int)(v * (float)viddef.height + 0.5f);
                    if (win_x < 0) win_x = 0;
                    if (win_y < 0) win_y = 0;
                    if (win_x >= viddef.width)  win_x = viddef.width - 1;
                    if (win_y >= viddef.height) win_y = viddef.height - 1;

                    ml.end_xr = hit_xr;
                    ml.hit_valid = 1;
                    ml.rgba[0] = 0.45f; ml.rgba[1] = 0.92f; ml.rgba[2] = 1.0f; ml.rgba[3] = 0.95f;
                    pointer_hit = 1;

                    if (CL_Vote_IsMenuOpen())
                        CL_Vote_VRMousePos(win_x, win_y);
                    else if (CL_KPXMenu_IsOpen())
                        CL_KPXMenu_VRMousePos(win_x, win_y);
                } else {
                    kp_vr_vec3_t xr_fwd = { 0.0f, 0.0f, -1.0f };
                    kp_vr_vec3_t dir = KP_VR_QuatRotateVec(KP_VR_QuatNormalize(hd->aim_pose.ori), xr_fwd);
                    ml.end_xr.x = ml.start_xr.x + dir.x * 2.4f;
                    ml.end_xr.y = ml.start_xr.y + dir.y * 2.4f;
                    ml.end_xr.z = ml.start_xr.z + dir.z * 2.4f;
                    ml.hit_valid = 0;
                    ml.rgba[0] = 0.45f; ml.rgba[1] = 0.72f; ml.rgba[2] = 0.88f; ml.rgba[3] = 0.45f;
                }
            }
        }
        if (cl_vr.api && cl_vr.api->SetMenuLaser)
            cl_vr.api->SetMenuLaser(&ml);

        /* Trigger click: left-click on Vote-O-Matic / KPX Features when pointing, Enter on stock menus */
        if (vote_or_kpx && pointer_hit) {
            if (trig_now[dom] && !cl_vr.prev_trigger[dom]) {
                cl_vr.ctrl_menu_click_down = 1;
                Key_Event(K_MOUSE1, true, now_ms);
                CL_VR_TriggerHaptic(dom, 0.25f, 0.018f, 0.0f);
            } else if (!trig_now[dom] && cl_vr.ctrl_menu_click_down) {
                cl_vr.ctrl_menu_click_down = 0;
                Key_Event(K_MOUSE1, false, now_ms);
            }
        } else {
            if (cl_vr.ctrl_menu_click_down) {
                cl_vr.ctrl_menu_click_down = 0;
                Key_Event(K_MOUSE1, false, now_ms);
            }
            if (trig_now[dom] && !cl_vr.prev_trigger[dom]) {
                Key_Event(K_ENTER, true, now_ms);
                Key_Event(K_ENTER, false, now_ms);
                CL_VR_TriggerHaptic(dom, 0.25f, 0.018f, 0.0f);
            }
        }

        /* Stick navigation / scroll in menus */
        KP_VR_ApplyRadialDeadzone(hd->stick_x, hd->stick_y, 0.35f, &dsx, &dsy);
        if (dsy > 0.45f)       nav_y = 1;
        else if (dsy < -0.45f) nav_y = -1;
        if (dsx > 0.45f)       nav_x = 1;
        else if (dsx < -0.45f) nav_x = -1;

        if (nav_y != 0) {
            if (nav_y != cl_vr.menu_nav_dir_y || now_ms >= cl_vr.menu_nav_next_y) {
                int key = vote_or_kpx
                    ? (nav_y > 0 ? K_MWHEELUP : K_MWHEELDOWN)
                    : (nav_y > 0 ? K_UPARROW  : K_DOWNARROW);
                Key_Event(key, true, now_ms);
                Key_Event(key, false, now_ms);
                CL_VR_TriggerHaptic(dom, 0.14f, 0.012f, 0.0f);
                cl_vr.menu_nav_next_y = now_ms + (nav_y != cl_vr.menu_nav_dir_y ? 260u : 130u);
            }
        }
        cl_vr.menu_nav_dir_y = nav_y;

        if (nav_x != 0) {
            if (nav_x != cl_vr.menu_nav_dir_x || now_ms >= cl_vr.menu_nav_next_x) {
                int key = (nav_x > 0) ? K_RIGHTARROW : K_LEFTARROW;
                Key_Event(key, true, now_ms);
                Key_Event(key, false, now_ms);
                CL_VR_TriggerHaptic(dom, 0.14f, 0.012f, 0.0f);
                cl_vr.menu_nav_next_x = now_ms + (nav_x != cl_vr.menu_nav_dir_x ? 260u : 130u);
            }
        }
        cl_vr.menu_nav_dir_x = nav_x;

        /* Dominant A = Confirm; Dominant B / Off-hand B / Menu = Escape/Back; Off-hand A closes Vote */
        if (hd->btn_a && !cl_vr.prev_a[dom]) {
            Key_Event(K_ENTER, true, now_ms);
            Key_Event(K_ENTER, false, now_ms);
            CL_VR_TriggerHaptic(dom, 0.25f, 0.018f, 0.0f);
        }
        if ((hd->btn_b && !cl_vr.prev_b[dom])
            || (ho->btn_b && !cl_vr.prev_b[off])
            || (hd->btn_menu && !cl_vr.prev_menu[dom])
            || (ho->btn_menu && !cl_vr.prev_menu[off])
            || (CL_Vote_IsMenuOpen() && ho->btn_a && !cl_vr.prev_a[off])) {
            cl_vr.off_b_press_ms = 0;
            cl_vr.off_b_held_esc = 0;
            Key_Event(K_ESCAPE, true, now_ms);
            Key_Event(K_ESCAPE, false, now_ms);
            CL_VR_TriggerHaptic(dom, 0.22f, 0.018f, 0.0f);
        }
        if (hd->stick_click && !cl_vr.prev_stick_click[dom]) {
            CL_VR_ApplyRecenterNow(0);
            CL_VR_TriggerHaptic(dom, 0.25f, 0.025f, 0.0f);
        }
        memset(&cl_vr.dom_swipe, 0, sizeof(cl_vr.dom_swipe));
        memset(&cl_vr.off_swipe, 0, sizeof(cl_vr.off_swipe));
        memset(&cl_vr.dom_swing, 0, sizeof(cl_vr.dom_swing));
    } else {
        /* Gameplay mode */
        float osx = 0.0f, osy = 0.0f;
        float dsx = 0.0f, dsy = 0.0f;
        float snap;
        int tp_press_now[2];

        if (cl_vr.ctrl_menu_click_down) {
            cl_vr.ctrl_menu_click_down = 0;
            Key_Event(K_MOUSE1, false, now_ms);
        }
        if (cl_vr.api && cl_vr.api->SetMenuLaser)
            cl_vr.api->SetMenuLaser(NULL);
        cl_vr.menu_nav_dir_y = 0;
        cl_vr.menu_nav_dir_x = 0;

        for (h = 0; h < 2; h++) {
            float fv = cl_vr.frame.hands[h].trackpad_force;
            tp_press_now[h] = (cl_vr.frame.hands[h].trackpad_click
                || (cl_vr.prev_tp_press[h] ? (fv > 0.15f) : (fv > 0.28f))) ? 1 : 0;
        }

        /* Dedicated Menu button (Touch/Vive/WMR) -> Pause/ESC immediately */
        if ((ho->btn_menu && !cl_vr.prev_menu[off])
            || (hd->btn_menu && !cl_vr.prev_menu[dom])) {
            Key_Event(K_ESCAPE, true, now_ms);
            Key_Event(K_ESCAPE, false, now_ms);
            CL_VR_TriggerHaptic(off, 0.22f, 0.018f, 0.0f);
        }

        /* Off-hand B (Left B): short tap -> F1 menu (notepad / DM stats), hold >= 450ms -> ESC pause menu */
        if (ho->btn_b && !cl_vr.prev_b[off]) {
            cl_vr.off_b_press_ms = now_ms ? now_ms : 1u;
            cl_vr.off_b_held_esc = 0;
        } else if (ho->btn_b && cl_vr.off_b_press_ms != 0 && !cl_vr.off_b_held_esc
                   && (now_ms - cl_vr.off_b_press_ms) >= 450u) {
            cl_vr.off_b_held_esc = 1;
            Key_Event(K_ESCAPE, true, now_ms);
            Key_Event(K_ESCAPE, false, now_ms);
            CL_VR_TriggerHaptic(off, 0.30f, 0.030f, 0.0f);
        } else if (!ho->btn_b && cl_vr.prev_b[off] && cl_vr.off_b_press_ms != 0) {
            if (!cl_vr.off_b_held_esc && cls.state == ca_active && !cl.attractloop) {
                Cbuf_AddText("cmd help\n");
                CL_VR_TriggerHaptic(off, 0.20f, 0.018f, 0.0f);
            }
            cl_vr.off_b_press_ms = 0;
            cl_vr.off_b_held_esc = 0;
        }

        if (cls.state == ca_active && !cl.attractloop && !cl_vr.in_cutscene) {
            int dom_tp_touch = (hd->trackpad_touch || hd->trackpad_force > 0.08f) ? 1 : 0;
            int dom_swipe_dir;
            int is_melee_weap = CL_VR_CurrentWeaponIsMelee();

            /* Dominant Trigger -> Fire (+attack) for firearms. When holding Pipe or Crowbar
             * in 6DOF motion mode, suppress canned trigger swing animations (swing physically instead). */
            if (is_melee_weap) {
                cl_vr.ctrl_attack_down = 0;
                cl_vr.ctrl_fire_just_pressed = 0;
            } else {
                if (trig_now[dom] && !cl_vr.prev_trigger[dom]) {
                    cl_vr.ctrl_fire_just_pressed = 1;
                    CL_NetStats_FirePressed(false);
                }
                cl_vr.ctrl_attack_down = trig_now[dom];
            }
            cl_vr.ctrl_activate_down = 0;

            /* Dominant A -> Jump */
            cl_vr.ctrl_jump_down = hd->btn_a ? 1 : 0;

            /* Dominant B -> Context-sensitive Activate (falls back to Reload if nothing to activate) */
            if (hd->btn_b && !cl_vr.prev_b[dom]) {
                if (CL_VR_HasServerVRAPI()) {
                    Cbuf_AddText("vr_act_or_reload\n");
                } else if (CL_VR_CurrentWeaponIsMelee()) {
                    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                    MSG_WriteString(&cls.netchan.message, "+activate");
                } else {
                    Cbuf_AddText("reload\n");
                }
                CL_VR_TriggerHaptic(dom, 0.28f, 0.024f, 0.0f);
            }

            /* Dominant Stick Click -> Holster / Unholster weapon */
            if (hd->stick_click && !cl_vr.prev_stick_click[dom]) {
                Cbuf_AddText("holster\n");
                CL_VR_TriggerHaptic(dom, 0.25f, 0.022f, 0.0f);
            }

            /* Dominant Stick X -> Snap or Smooth Turn (Dominant Stick Y intentionally unbound) */
            KP_VR_ApplyRadialDeadzone(hd->stick_x, hd->stick_y, 0.20f, &dsx, &dsy);
            (void)dsy;
            snap = vr_turn_snap ? vr_turn_snap->value : 0.0f;
            cl_vr.last_smooth_turn_dps = 0.0f;
            if (!cl_vr.body_yaw_initialized) {
                cl_vr.body_yaw_rel = cl.viewangles[YAW];
                cl_vr.body_yaw_initialized = 1;
            }
            if (snap >= 10.0f && snap <= 90.0f) {
                if (fabsf(dsx) > 0.60f) {
                    if (!cl_vr.snap_latched) {
                        cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + (dsx > 0.0f ? -snap : snap));
                        cl_vr.snap_latched = 1;
                        CL_VR_TriggerHaptic(dom, 0.22f, 0.016f, 0.0f);
                    }
                } else if (fabsf(dsx) < 0.30f) {
                    cl_vr.snap_latched = 0;
                }
            } else {
                float speed = vr_turn_speed ? vr_turn_speed->value : 150.0f;
                if (speed < 30.0f)  speed = 30.0f;
                if (speed > 420.0f) speed = 420.0f;
                if (fabsf(dsx) > 0.01f) {
                    float dps = -dsx * speed;
                    cl_vr.body_yaw_rel = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + dps * dt);
                    cl_vr.last_smooth_turn_dps = fabsf(dps);
                }
            }

            /* Dominant Trackpad Swipe Up -> Next Weapon, Swipe Down -> Previous Weapon */
            dom_swipe_dir = KP_VR_UpdateTrackpadSwipe(&cl_vr.dom_swipe, dom_tp_touch, hd->trackpad_y, dt);
            if (dom_swipe_dir > 0) {
                Cbuf_AddText("weapnext\n");
                CL_VR_TriggerHaptic(dom, 0.22f, 0.018f, 0.0f);
            } else if (dom_swipe_dir < 0) {
                Cbuf_AddText("weapprev\n");
                CL_VR_TriggerHaptic(dom, 0.22f, 0.018f, 0.0f);
            }

            /* Off-Hand Trigger -> Give Order / Attack That Guy (pointing at goon or enemy target),
             * otherwise defaults to Flashlight toggle */
            if (trig_now[off] && !cl_vr.prev_trigger[off]) {
                if (CL_VR_HasServerVRAPI()) {
                    float p = cl_vr.off_pose_valid ? cl_vr.off_angles[PITCH] : cl_vr.aim_angles[PITCH];
                    float y = cl_vr.off_pose_valid ? cl_vr.off_angles[YAW]   : cl_vr.aim_angles[YAW];
                    Cbuf_AddText(va("vr_left_trigger %.1f %.1f\n", p, y));
                } else {
                    Cbuf_AddText("flashlight\n");
                }
                CL_VR_TriggerHaptic(off, 0.32f, 0.024f, 0.0f);
            }

            /* Off-Hand Trackpad Press Up -> Positive (key1), Press Down -> Negative (key3).
             * Press-only (no accidental swipe fires when sliding/lifting thumb on Index trackpad). */
            if (now_ms >= cl_vr.off_tp_cooldown_ms && tp_press_now[off] && !cl_vr.prev_tp_press[off]) {
                int speech_dir = 0;
                if (ho->trackpad_y > 0.12f)       speech_dir = 1;
                else if (ho->trackpad_y < -0.12f) speech_dir = -1;
                if (speech_dir > 0) {
                    Cbuf_AddText("key1\n");
                    CL_VR_TriggerHaptic(off, 0.20f, 0.018f, 0.0f);
                    cl_vr.off_tp_cooldown_ms = now_ms + 320u;
                } else if (speech_dir < 0) {
                    Cbuf_AddText("key3\n");
                    CL_VR_TriggerHaptic(off, 0.20f, 0.018f, 0.0f);
                    cl_vr.off_tp_cooldown_ms = now_ms + 320u;
                }
            }

            /* Off-Hand Stick Click -> Crouch Toggle */
            if (ho->stick_click && !cl_vr.prev_stick_click[off]) {
                cl_vr.ctrl_crouch_toggle = !cl_vr.ctrl_crouch_toggle;
                CL_VR_TriggerHaptic(off, 0.20f, 0.018f, 0.0f);
            }

            /* Off-Hand A -> Sneak Toggle (replaces Index grip squeeze which was always engaged) */
            if (ho->btn_a && !cl_vr.prev_a[off]) {
                cl_vr.ctrl_sneak_toggle = !cl_vr.ctrl_sneak_toggle;
                CL_VR_TriggerHaptic(off, 0.20f, 0.018f, 0.0f);
            }

            /* Off-Hand Stick X/Y -> Smooth Analog Locomotion projected into Dominant Aim Yaw */
            KP_VR_ApplyRadialDeadzone(ho->stick_x, ho->stick_y, 0.18f, &osx, &osy);
            if (fabsf(osx) > 0.001f || fabsf(osy) > 0.001f) {
                float move_yaw;
                float aim_yaw = cl_vr.world_poses_valid ? cl_vr.aim_angles[YAW] : cl_vr.body_yaw_rel;
                int head_dir = (vr_move_mode && vr_move_mode->value != 0.0f) ? 1 : 0;

                if (!head_dir && cl_vr.off_pose_valid)
                    move_yaw = cl_vr.off_angles[YAW];
                else if (cl_vr.world_poses_valid)
                    move_yaw = cl_vr.head_angles[YAW];
                else
                    move_yaw = aim_yaw;

                KP_VR_ProjectMoveToAimYaw(osy, osx, move_yaw, aim_yaw,
                                          &cl_vr.ctrl_move_fwd, &cl_vr.ctrl_move_side);
            } else {
                cl_vr.ctrl_move_fwd = 0.0f;
                cl_vr.ctrl_move_side = 0.0f;
            }

            /* Dominant Hand 6DOF Motion Melee Swing (pipe-level hit with any weapon; crowbar keeps bonus).
             * Pass head gaze angles + hand offset from player body so fast sideways swings hit
             * enemies directly in front of the player even at nose-to-nose range. */
            if (cl.frame.playerstate.pmove.pm_type < PM_DEAD && cl.frame.playerstate.stats[STAT_HEALTH] > 0) {
                const kp_vr_pose_xr_t *hp = hd->aim_valid ? &hd->aim_pose : &hd->grip_pose;
                int hand_ok = (hd->aim_valid || hd->grip_valid) && cl_vr.frame.poses_valid;
                float thresh = vr_melee_speed ? vr_melee_speed->value : 1.8f;
                if (KP_VR_UpdateMeleeSwing(&cl_vr.dom_swing, hand_ok, hp,
                                           &cl_vr.frame.head_pose.pos, dt, thresh)) {
                    if (CL_VR_HasServerVRAPI()) {
                        float sp = cl_vr.world_poses_valid ? cl_vr.head_angles[PITCH] : cl_vr.aim_angles[PITCH];
                        float sy = cl_vr.world_poses_valid ? cl_vr.head_angles[YAW]   : cl_vr.aim_angles[YAW];
                        float hx = 0.0f, hy = 0.0f, hz = 24.0f;
                        if (cl_vr.dom_pose_valid) {
                            hx = cl_vr.dom_org[0] - cl.predicted_origin[0];
                            hy = cl_vr.dom_org[1] - cl.predicted_origin[1];
                            hz = cl_vr.dom_org[2] - cl.predicted_origin[2];
                        }
                        Cbuf_AddText(va("vr_melee %.1f %.1f %.1f %.1f %.1f\n", sp, sy, hx, hy, hz));
                        CL_VR_TriggerHaptic(dom, 0.45f, 0.040f, 0.0f);
                    } else if (is_melee_weap) {
                        cl_vr.ctrl_melee_attack_until = now_ms + 120u;
                        CL_VR_TriggerHaptic(dom, 0.40f, 0.035f, 0.0f);
                    }
                }
            } else {
                memset(&cl_vr.dom_swing, 0, sizeof(cl_vr.dom_swing));
            }
        } else {
            CL_VR_ReleaseGameplayHolds();
            memset(&cl_vr.dom_swipe, 0, sizeof(cl_vr.dom_swipe));
            memset(&cl_vr.off_swipe, 0, sizeof(cl_vr.off_swipe));
            memset(&cl_vr.dom_swing, 0, sizeof(cl_vr.dom_swing));
        }

        cl_vr.prev_tp_press[0] = tp_press_now[0];
        cl_vr.prev_tp_press[1] = tp_press_now[1];
    }

    for (h = 0; h < 2; h++) {
        cl_vr.prev_trigger[h]     = trig_now[h];
        cl_vr.prev_grip[h]        = grip_now[h];
        cl_vr.prev_stick_click[h] = cl_vr.frame.hands[h].stick_click;
        cl_vr.prev_a[h]           = cl_vr.frame.hands[h].btn_a;
        cl_vr.prev_b[h]           = cl_vr.frame.hands[h].btn_b;
        cl_vr.prev_menu[h]        = cl_vr.frame.hands[h].btn_menu;
    }

update_vignette:
    if (cl_vr.api && cl_vr.api->SetVignette) {
        float vig_max = vr_vignette ? vr_vignette->value : 0.0f;
        float target = 0.0f;
        if (vig_max > 0.01f && !menu_open && cls.state == ca_active && !cl_vr.in_cutscene) {
            float vx = (float)cl.frame.playerstate.pmove.velocity[0] * 0.125f;
            float vy = (float)cl.frame.playerstate.pmove.velocity[1] * 0.125f;
            float speed_norm = sqrtf(vx * vx + vy * vy) / 280.0f;
            float stick_norm = sqrtf(cl_vr.ctrl_move_fwd * cl_vr.ctrl_move_fwd
                                     + cl_vr.ctrl_move_side * cl_vr.ctrl_move_side);
            float turn_norm = cl_vr.last_smooth_turn_dps / 160.0f;
            float motion = speed_norm;
            if (stick_norm > motion) motion = stick_norm;
            if (turn_norm > motion)  motion = turn_norm;
            if (motion > 1.0f)       motion = 1.0f;
            if (vig_max > 1.0f)      vig_max = 1.0f;
            target = motion * vig_max;
        }
        if (target > cl_vr.vignette_cur) {
            cl_vr.vignette_cur += (target - cl_vr.vignette_cur) * (dt * 10.0f > 1.0f ? 1.0f : dt * 10.0f);
        } else {
            cl_vr.vignette_cur += (target - cl_vr.vignette_cur) * (dt * 5.0f > 1.0f ? 1.0f : dt * 5.0f);
        }
        if (cl_vr.vignette_cur < 0.004f)
            cl_vr.vignette_cur = 0.0f;
        cl_vr.api->SetVignette(cl_vr.vignette_cur);
    }
}

int CL_VR_BeginFrame(kp_vr_frame_t *out_frame)
{
    if (!CL_VR_IsActive())
        return 0;

    if (!cl_vr.api->BeginFrame(&cl_vr.frame)) {
        if (cl_vr.frame.session_lost) {
            Com_Printf("VR: OpenXR session ended by runtime; returning to flat-screen mode.\n");
            CL_VR_Stop();
            Cvar_SetValue("vr_enable", 0.0f);
            if (vr_enable) vr_enable->modified = false;
            Cvar_Set("_vr_fallback", "0");
            CL_VR_RestoreFlatScreenMode();
        }
        return 0;
    }

    if (cl_vr.frame.session_lost) {
        Com_Printf("VR: OpenXR session lost; returning to flat-screen mode.\n");
        CL_VR_Stop();
        Cvar_SetValue("vr_enable", 0.0f);
        if (vr_enable) vr_enable->modified = false;
        Cvar_Set("_vr_fallback", "0");
        CL_VR_RestoreFlatScreenMode();
        return 0;
    }

    cl_vr.has_frame = 1;
    if (cl_vr.frame.recenter_requested && cl_vr.frame.poses_valid)
        CL_VR_ApplyRecenterNow(1);
    CL_VR_UpdateHeadAnglesFromFrame();
    CL_VR_ProcessControllers();

    if (out_frame)
        *out_frame = cl_vr.frame;
    return 1;
}

int CL_VR_BeginEye(int eye_index)
{
    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->BeginEye)
        return 0;
    return cl_vr.api->BeginEye(eye_index);
}

void CL_VR_EndEye(int eye_index)
{
    if (cl_vr.active && cl_vr.api && cl_vr.api->EndEye)
        cl_vr.api->EndEye(eye_index);
}

int CL_VR_WantsStationaryUI(int menu_open)
{
    int follow;
    int pin_menu;

    if (!cl_vr.active)
        return 0;

    follow = vr_hud_follow ? (int)vr_hud_follow->value : 1;
    pin_menu = (menu_open && ((vr_menu_stationary && vr_menu_stationary->value != 0.0f) || follow == 2 || follow == 0)) ? 1 : 0;
    if (pin_menu)
        return 1;
    if (follow == 0 && cl_vr.recenter.valid)
        return 1;
    return 0;
}

int CL_VR_BeginUI(int stationary)
{
    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->BeginUI)
        return 0;
    return cl_vr.api->BeginUI(stationary);
}

void CL_VR_EndUI(int menu_open)
{
    kp_vr_ui_params_t params;

    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->EndUI)
        return;

    CL_VR_BuildUIParams(menu_open, &params, NULL, NULL);
    cl_vr.menu_was_open = menu_open ? 1 : 0;
    cl_vr.api->EndUI(&params);
}

void CL_VR_EndFrame(void)
{
    int draw_mirror = (!vr_mirror || vr_mirror->value != 0.0f) && !Sys_IsMinimized();
    if (cl_vr.active && cl_vr.api && cl_vr.api->EndFrame)
        cl_vr.api->EndFrame(0, draw_mirror);
}

/*
 * Wall-clamp a 3D eye/head movement from 'start' to 'target' against solid world brushes
 * so HMD positional lean never peeks through walls or clips the near plane into cover.
 */
static void CL_VR_WallClampPoint(const vec3_t start, const vec3_t target, float pad, vec3_t out)
{
    vec3_t mins, maxs;
    trace_t tr;

    if (!cl.model_clip[1]) {
        VectorCopy(target, out);
        return;
    }

    mins[0] = -pad; mins[1] = -pad; mins[2] = -pad;
    maxs[0] =  pad; maxs[1] =  pad; maxs[2] =  pad;

    tr = CM_BoxTrace((float *)start, (float *)target, mins, maxs, 0, MASK_SOLID);
    if (tr.startsolid) {
        VectorCopy(start, out);
    } else {
        VectorCopy(tr.endpos, out);
    }
}

/*
 * Compensate narrow telephoto cutscene FOVs (e.g. sr1 intro cam_2 deadticks=10 deg) in VR:
 * since VR lenses keep true wide-angle stereo FOV, dollying forward to eye-level portrait
 * distance in front of the framed actor (and aiming directly at their face instead of tilting
 * steeply upward into the sky/fence) reproduces the intended close-up comfortably in VR.
 */
static void CL_VR_ApplyCutsceneTelephotoDolly(const vec3_t base_org, const vec3_t base_angles,
                                            float fov_deg, vec3_t out_org, vec3_t out_angles)
{
    vec3_t fwd, end, mins = { -2.0f, -2.0f, -2.0f }, maxs = { 2.0f, 2.0f, 2.0f };
    vec3_t wall_mins = { -4.0f, -4.0f, -4.0f }, wall_maxs = { 4.0f, 4.0f, 4.0f };
    trace_t tr, wtr;
    float subject_dist = 0.0f, target_dist, advance;
    int best_actor_found = 0;
    float best_actor_perp2 = 1e9f;
    float best_actor_along = 1e9f;
    vec3_t best_actor_org = { 0.0f, 0.0f, 0.0f };
    double half_cut_rad, half_vr_rad;
    int pnum;

    VectorCopy(base_org, out_org);
    VectorCopy(base_angles, out_angles);
    if (!cl.model_clip[1] || fov_deg <= 4.0f || fov_deg >= 72.0f)
        return;

    AngleVectors((float *)base_angles, fwd, NULL, NULL);

    /* Find the humanoid actor closest to the telephoto camera's intended sightline.
     * Check both chest (+20u) and head (+36u) heights so rising/crouching actors match cleanly. */
    for (pnum = 0; pnum < cl.frame.num_entities; pnum++) {
        entity_state_t *s1 = &cl_parse_entities[(cl.frame.parse_entities + pnum) & cl_parse_entities_mask];
        centity_t *cent;
        vec3_t pt1, pt2, to1, to2;
        float along1, along2, perp2_1, perp2_2, along, perp2;

        if (s1->number < 1 || s1->number >= CL_MAX_EDICTS() || s1->number == cl.playernum + 1)
            continue;
        cent = &cl_entities[s1->number];
        if (cent->serverframe != cl.frame.serverframe)
            continue;
        if (cent->current.solid == 0 || cent->current.solid == 31 || cent->current.num_parts <= 0)
            continue;

        VectorCopy(cent->lerp_origin, pt1); pt1[2] += 20.0f;
        VectorCopy(cent->lerp_origin, pt2); pt2[2] += 36.0f;
        VectorSubtract(pt1, base_org, to1);
        VectorSubtract(pt2, base_org, to2);
        along1 = DotProduct(to1, fwd);
        along2 = DotProduct(to2, fwd);
        perp2_1 = DotProduct(to1, to1) - along1 * along1;
        perp2_2 = DotProduct(to2, to2) - along2 * along2;
        if (perp2_2 < perp2_1) {
            along = along2;
            perp2 = perp2_2;
        } else {
            along = along1;
            perp2 = perp2_1;
        }
        if (along < 36.0f || along > 640.0f)
            continue;
        if (perp2 > 48.0f * 48.0f)
            continue;
        if (!best_actor_found || perp2 < best_actor_perp2) {
            best_actor_found = 1;
            best_actor_perp2 = perp2;
            best_actor_along = along;
            VectorCopy(cent->lerp_origin, best_actor_org);
        }
    }

    half_cut_rad = (double)fov_deg * (M_PI / 360.0);
    half_vr_rad  = 38.0 * (M_PI / 180.0);

    if (best_actor_found) {
        vec3_t actor_head, back_xy, cand_org, look_dir;
        float horiz_len;

        VectorCopy(best_actor_org, actor_head);
        actor_head[2] += 34.0f; /* standing actor face/chin level (e.g. sr1 IntroGuy head) */

        target_dist = (float)((double)best_actor_along * tan(half_cut_rad) / tan(half_vr_rad));
        if (target_dist < 24.0f)
            target_dist = 24.0f;
        if (target_dist > 44.0f)
            target_dist = 44.0f;
        if (target_dist >= best_actor_along)
            return;

        /* Position VR camera at comfortable portrait distance & eye level along the horizontal
         * approach direction from the original camera, aimed directly at the actor's face. */
        back_xy[0] = base_org[0] - actor_head[0];
        back_xy[1] = base_org[1] - actor_head[1];
        back_xy[2] = 0.0f;
        horiz_len = VectorNormalize(back_xy);
        if (horiz_len < 0.01f) {
            back_xy[0] = -fwd[0];
            back_xy[1] = -fwd[1];
            back_xy[2] = 0.0f;
            if (VectorNormalize(back_xy) < 0.01f)
                return;
        }

        VectorMA(actor_head, target_dist, back_xy, cand_org);
        cand_org[2] = actor_head[2] - 2.0f;

        wtr = CM_BoxTrace(actor_head, cand_org, wall_mins, wall_maxs, 0, MASK_SOLID);
        if (!wtr.startsolid)
            VectorCopy(wtr.endpos, out_org);
        else
            VectorCopy(cand_org, out_org);

        VectorSubtract(actor_head, out_org, look_dir);
        if (VectorNormalize(look_dir) > 0.01f) {
            vectoangles(look_dir, out_angles);
            out_angles[PITCH] = CL_VR_WrapAngle180(out_angles[PITCH]);
            out_angles[YAW]   = CL_VR_WrapAngle180(out_angles[YAW]);
            out_angles[ROLL]  = 0.0f;
        }
        return;
    }

    VectorMA(base_org, 1024.0f, fwd, end);
    tr = CM_BoxTrace((float *)base_org, end, mins, maxs, 0, MASK_SHOT);
    if (tr.fraction < 1.0f)
        tr.ent = (struct edict_s *)1;
    CL_ClipMoveToEntities((float *)base_org, mins, maxs, end, &tr, MASK_SHOT, cl.playernum + 1);
    if (tr.startsolid || tr.fraction >= 0.999f)
        return;
    subject_dist = tr.fraction * 1024.0f;

    if (subject_dist <= 40.0f)
        return;

    target_dist = (float)((double)subject_dist * tan(half_cut_rad) / tan(half_vr_rad));
    if (target_dist < 26.0f)
        target_dist = 26.0f;
    if (target_dist >= subject_dist)
        return;

    advance = subject_dist - target_dist;
    if (advance > subject_dist * 0.65f)
        advance = subject_dist * 0.65f;
    VectorMA(base_org, advance, fwd, end);
    wtr = CM_BoxTrace((float *)base_org, end, wall_mins, wall_maxs, 0, MASK_SOLID);
    if (!wtr.startsolid)
        VectorCopy(wtr.endpos, out_org);
}

void CL_VR_ComputeWorldPoses(const vec3_t base_eye_org, const vec3_t base_world_angles,
                             qboolean allow_lean, qboolean is_cutscene,
                             vec3_t out_head_org, vec3_t out_head_angles,
                             vec3_t out_eye_org[2], vec3_t out_eye_angles[2])
{
    float scale = vr_worldscale ? vr_worldscale->value : 32.0f;
    float max_lean = vr_max_lean ? vr_max_lean->value : 24.0f;
    float raw_head_off[3] = { 0, 0, 0 };
    float head_off[3] = { 0, 0, 0 };
    vec3_t eff_base_org;
    vec3_t norm_base_angles;
    vec3_t eff_base_angles;
    float body_world_yaw;
    float pitch_offset = 0.0f;
    const kp_vr_recenter_t *rc;
    float eye_pad = is_cutscene ? 1.5f : 2.5f;
    int i;

    if (scale < 8.0f)   scale = 8.0f;
    if (scale > 128.0f) scale = 128.0f;
    if (max_lean < 0.0f)  max_lean = 0.0f;
    if (max_lean > 36.0f) max_lean = 36.0f;

    /* Always anchor cutscenes to the player's calibrated room/seated forward reference
     * rather than capturing momentary glances across camera cuts (which mis-aims cam_2/cam_3). */
    rc = &cl_vr.recenter;

    norm_base_angles[PITCH] = CL_VR_WrapAngle180(base_world_angles[PITCH]);
    norm_base_angles[YAW]   = CL_VR_WrapAngle180(base_world_angles[YAW]);
    norm_base_angles[ROLL]  = CL_VR_WrapAngle180(base_world_angles[ROLL]);

    VectorCopy(base_eye_org, eff_base_org);
    VectorCopy(norm_base_angles, eff_base_angles);
    if (is_cutscene) {
        float cut_fov = (cl.frame.playerstate.fov > 1.0f) ? cl.frame.playerstate.fov : cl.refdef.fov_x;
        CL_VR_ApplyCutsceneTelephotoDolly(base_eye_org, norm_base_angles, cut_fov, eff_base_org, eff_base_angles);
    }

    /* For active 1P gameplay, derive body_world_yaw from body_yaw_rel + delta_angles[YAW];
     * for cutscenes / Pawn-O-Matic / dead / chasecam / demos, anchor to the camera's full
     * (pitch, yaw) while keeping world-up horizon level for VR comfort. */
    if (allow_lean && !is_cutscene && cl_vr.body_yaw_initialized) {
        float delta_yaw = SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[YAW]);
        body_world_yaw = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + delta_yaw);
        if (!CL_VR_ControllersActive() && (!vr_kbm_pitch || vr_kbm_pitch->value != 0.0f))
            pitch_offset = cl_vr.aim_pitch;
    } else {
        body_world_yaw = eff_base_angles[YAW];
        pitch_offset = eff_base_angles[PITCH];
        if (pitch_offset > 89.0f)  pitch_offset = 89.0f;
        if (pitch_offset < -89.0f) pitch_offset = -89.0f;
    }

    /* Default aim origin & angles (overridden below when 6DOF dominant controller is tracked) */
    VectorCopy(eff_base_org, cl_vr.aim_org);
    VectorSet(cl_vr.aim_angles, pitch_offset, body_world_yaw, 0.0f);
    cl_vr.dom_pose_valid = 0;
    cl_vr.off_pose_valid = 0;
    cl_vr.laser_valid = 0;
    cl_vr.laser_hit = 0;

    if (!cl_vr.has_frame || !cl_vr.frame.poses_valid) {
        VectorCopy(eff_base_org, out_head_org);
        VectorSet(out_head_angles, pitch_offset, body_world_yaw, 0.0f);
        for (i = 0; i < 2; i++) {
            VectorCopy(eff_base_org, out_eye_org[i]);
            VectorCopy(out_head_angles, out_eye_angles[i]);
        }
        return;
    }

    KP_VR_TransformPoseToKp(&cl_vr.frame.head_pose, rc,
                            body_world_yaw, scale,
                            raw_head_off, out_head_angles, NULL, NULL, NULL);
    VectorCopy(raw_head_off, head_off);

    /* Apply cutscene/camera pitch (or optional KB+M pitch bias) identically to head & eyes */
    if (pitch_offset != 0.0f) {
        out_head_angles[0] += pitch_offset;
        if (out_head_angles[0] > 89.0f)  out_head_angles[0] = 89.0f;
        if (out_head_angles[0] < -89.0f) out_head_angles[0] = -89.0f;
    }

    /* Clamp physical HMD head lean radius + vertical reach, then trace against solid world brushes */
    if (allow_lean && !is_cutscene && max_lean > 0.0f) {
        vec3_t target_head;
        float horiz = sqrtf(head_off[0] * head_off[0] + head_off[1] * head_off[1]);
        if (horiz > max_lean && horiz > 1e-4f) {
            float k = max_lean / horiz;
            head_off[0] *= k;
            head_off[1] *= k;
        }
        if (head_off[2] > 16.0f)  head_off[2] = 16.0f;
        if (head_off[2] < -20.0f) head_off[2] = -20.0f;

        VectorAdd(eff_base_org, head_off, target_head);
        CL_VR_WallClampPoint(eff_base_org, target_head, 4.5f, out_head_org);
    } else {
        VectorCopy(eff_base_org, out_head_org);
    }

    /* Compute each eye's exact 6DOF pose (preserving true stereo IPD from clamped head origin) */
    for (i = 0; i < 2; i++) {
        vec3_t raw_eye_off_unclamped;
        vec3_t ipd_delta;
        vec3_t target_eye;

        KP_VR_TransformPoseToKp(&cl_vr.frame.eyes[i].pose, rc,
                                body_world_yaw, scale,
                                raw_eye_off_unclamped, out_eye_angles[i], NULL, NULL, NULL);

        if (pitch_offset != 0.0f) {
            out_eye_angles[i][0] += pitch_offset;
            if (out_eye_angles[i][0] > 89.0f)  out_eye_angles[i][0] = 89.0f;
            if (out_eye_angles[i][0] < -89.0f) out_eye_angles[i][0] = -89.0f;
        }

        VectorSubtract(raw_eye_off_unclamped, raw_head_off, ipd_delta);
        VectorAdd(out_head_org, ipd_delta, target_eye);
        CL_VR_WallClampPoint(out_head_org, target_eye, eye_pad, out_eye_org[i]);
    }

    /* Phase 2: Transform tracked 6DOF controller hands into wall-clamped world poses
     * and compute zero-parallax laser-converged server aim angles. */
    if (allow_lean && !is_cutscene && CL_VR_ControllersActive()) {
        int dom = CL_VR_DomHand();
        int off = CL_VR_OffHand();
        const kp_vr_hand_state_t *hd = &cl_vr.frame.hands[dom];
        const kp_vr_hand_state_t *ho = &cl_vr.frame.hands[off];
        float gun_pitch = vr_gun_pitch ? vr_gun_pitch->value : 0.0f;

        if (hd->aim_valid || hd->grip_valid) {
            const kp_vr_pose_xr_t *hp = hd->aim_valid ? &hd->aim_pose : &hd->grip_pose;
            vec3_t raw_h, h_delta, target_h, trace_end;
            float dlen;

            KP_VR_TransformPoseToKp(hp, rc, body_world_yaw, scale,
                                    raw_h, cl_vr.dom_angles,
                                    cl_vr.dom_fwd, cl_vr.dom_right, cl_vr.dom_up);
            if (gun_pitch != 0.0f) {
                cl_vr.dom_angles[PITCH] += gun_pitch;
                if (cl_vr.dom_angles[PITCH] > 89.0f)  cl_vr.dom_angles[PITCH] = 89.0f;
                if (cl_vr.dom_angles[PITCH] < -89.0f) cl_vr.dom_angles[PITCH] = -89.0f;
                AngleVectors(cl_vr.dom_angles, cl_vr.dom_fwd, cl_vr.dom_right, cl_vr.dom_up);
            }

            VectorSubtract(raw_h, raw_head_off, h_delta);
            dlen = VectorLength(h_delta);
            if (dlen > 56.0f && dlen > 1e-4f)
                VectorScale(h_delta, 56.0f / dlen, h_delta);
            VectorAdd(out_head_org, h_delta, target_h);
            CL_VR_WallClampPoint(out_head_org, target_h, 2.0f, cl_vr.dom_org);
            cl_vr.dom_pose_valid = 1;

            /* Trace world + entity aim ray from dominant hand to exact hit surface (world brushes,
             * bmodels, enemies, and players) so crosshair and bullets converge dead-center on targets. */
            VectorCopy(cl_vr.dom_org, cl_vr.laser_start);
            VectorMA(cl_vr.dom_org, 4096.0f, cl_vr.dom_fwd, trace_end);
            if (cl.model_clip[1]) {
                vec3_t zero_v = { 0.0f, 0.0f, 0.0f };
                trace_t tr = CM_BoxTrace(cl_vr.dom_org, trace_end, zero_v, zero_v, 0, MASK_SHOT);
                if (tr.fraction < 1.0f)
                    tr.ent = (struct edict_s *)1;
                CL_ClipMoveToEntities(cl_vr.dom_org, zero_v, zero_v, trace_end, &tr, MASK_SHOT, cl.playernum + 1);
                VectorCopy(tr.endpos, cl_vr.laser_end);
                cl_vr.laser_hit = (tr.fraction < 1.0f && !tr.startsolid) ? 1 : 0;
            } else {
                VectorCopy(trace_end, cl_vr.laser_end);
                cl_vr.laser_hit = 0;
            }
            cl_vr.laser_valid = 1;

            /* Converge server shot angles from exact server hitscan origin (viewheight - 1.5u) -> laser_end
             * so shots hit dead-center on the VR crosshair at close, mid, and long range. */
            {
                vec3_t shot_org;
                VectorCopy(base_eye_org, shot_org);
                shot_org[2] -= 1.5f;
                KP_VR_ComputeConvergedAimAngles(shot_org, cl_vr.dom_org, cl_vr.dom_fwd,
                                                cl_vr.laser_end, cl_vr.dom_angles, cl_vr.aim_angles);
            }
        }

        if (ho->aim_valid || ho->grip_valid) {
            const kp_vr_pose_xr_t *hp = ho->aim_valid ? &ho->aim_pose : &ho->grip_pose;
            vec3_t raw_h, h_delta, target_h;
            float dlen;

            KP_VR_TransformPoseToKp(hp, rc, body_world_yaw, scale,
                                    raw_h, cl_vr.off_angles,
                                    cl_vr.off_fwd, cl_vr.off_right, cl_vr.off_up);
            VectorSubtract(raw_h, raw_head_off, h_delta);
            dlen = VectorLength(h_delta);
            if (dlen > 56.0f && dlen > 1e-4f)
                VectorScale(h_delta, 56.0f / dlen, h_delta);
            VectorAdd(out_head_org, h_delta, target_h);
            CL_VR_WallClampPoint(out_head_org, target_h, 2.0f, cl_vr.off_org);
            cl_vr.off_pose_valid = 1;
        }
    }
}

void CL_VR_ApplyCalcViewValues(qboolean allow_lean, qboolean is_cutscene, qboolean force_cut_recenter)
{
    (void)force_cut_recenter;

    if (!cl_vr.active)
        return;

    if (is_cutscene) {
        /* Ensure seated/room forward reference exists on the first frame, but do NOT overwrite
         * it on subsequent camera cuts (cam_1 -> cam_2 -> cam_3) so natural head glances never
         * mis-aim the next cutscene camera. */
        if (!cl_vr.recenter.valid && cl_vr.has_frame && cl_vr.frame.poses_valid) {
            KP_VR_CaptureRecenter(&cl_vr.recenter, &cl_vr.frame.head_pose);
            cl_vr.want_recenter = 0;
        }
        cl_vr.in_cutscene = 1;
        VectorCopy(cl.refdef.vieworg, cl_vr.cut_last_org);
        cl_vr.cut_last_yaw = cl.refdef.viewangles[YAW];
        cl_vr.cut_last_pitch = cl.refdef.viewangles[PITCH];
    } else if (cl_vr.in_cutscene) {
        /* Exiting cutscene/Pawn-O-Matic: preserve calibrated room forward reference and snap
         * gameplay body yaw cleanly to the server's post-cutscene player heading. */
        cl_vr.in_cutscene = 0;
        cl_vr.cut_recenter.valid = 0;
        cl_vr.want_cut_recenter = 0;
        cl_vr.body_yaw_rel = cl.viewangles[YAW];
        cl_vr.body_yaw_initialized = 1;
        cl_vr.aim_pitch = 0.0f;
        cl_vr.snap_accum = 0.0f;
    }

    if (allow_lean && !is_cutscene) {
        if (!cl_vr.was_gameplay_1p) {
            /* Fresh spawn / respawn into 1P gameplay: start aiming level straight ahead */
            cl_vr.aim_pitch = 0.0f;
            cl_vr.body_yaw_rel = cl.viewangles[YAW];
            cl_vr.body_yaw_initialized = 1;
            cl_vr.was_gameplay_1p = 1;
        }
    } else {
        cl_vr.was_gameplay_1p = 0;
    }

    VectorCopy(cl.refdef.vieworg, cl_vr.last_base_org);
    VectorCopy(cl.refdef.viewangles, cl_vr.last_base_angles);
    cl_vr.last_allow_lean = allow_lean;
    cl_vr.last_is_cutscene = is_cutscene;

    CL_VR_ComputeWorldPoses(cl_vr.last_base_org, cl_vr.last_base_angles, allow_lean, is_cutscene,
                            cl_vr.head_org, cl_vr.head_angles,
                            cl_vr.eye_org, cl_vr.eye_angles);
    cl_vr.world_poses_valid = 1;
    if (CL_VR_ControllersActive() && cl_vr.dom_pose_valid)
        CL_VR_SyncViewAngles();

    VectorCopy(cl_vr.head_org, cl.refdef.vieworg);
    VectorCopy(cl_vr.head_angles, cl.refdef.viewangles);
    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
    VectorCopy(cl.v_forward, cl_vr.head_fwd);
    VectorCopy(cl.v_right, cl_vr.head_right);
    VectorCopy(cl.v_up, cl_vr.head_up);
}

void CL_VR_RefreshPosesPaused(void)
{
    if (!cl_vr.active || !cl_vr.world_poses_valid)
        return;

    CL_VR_ComputeWorldPoses(cl_vr.last_base_org, cl_vr.last_base_angles,
                            cl_vr.last_allow_lean, cl_vr.last_is_cutscene,
                            cl_vr.head_org, cl_vr.head_angles,
                            cl_vr.eye_org, cl_vr.eye_angles);
    AngleVectors(cl_vr.head_angles, cl_vr.head_fwd, cl_vr.head_right, cl_vr.head_up);
}

void CL_VR_ApplyEyeRefdef(int eye, refdef_t *rd)
{
    if (!cl_vr.active || !rd || eye < 0 || eye > 1)
        return;

    rd->x = 0;
    rd->y = 0;
    rd->width  = cl_vr.frame.eyes[eye].width > 0 ? cl_vr.frame.eyes[eye].width : cl_vr.frame.eye_width;
    rd->height = cl_vr.frame.eyes[eye].height > 0 ? cl_vr.frame.eyes[eye].height : cl_vr.frame.eye_height;

    if (cl_vr.world_poses_valid) {
        VectorCopy(cl_vr.eye_org[eye], rd->vieworg);
        VectorCopy(cl_vr.eye_angles[eye], rd->viewangles);
        /* Keep the 1/16 anti-node-line offset from V_RenderView */
        rd->vieworg[0] += 1.0f / 16.0f;
        rd->vieworg[1] += 1.0f / 16.0f;
        rd->vieworg[2] += 1.0f / 16.0f;
    }
}

void CL_VR_RestoreHeadRefdef(refdef_t *rd, int x, int y, int width, int height)
{
    if (!rd)
        return;
    rd->x = x;
    rd->y = y;
    rd->width = width;
    rd->height = height;
    if (cl_vr.world_poses_valid) {
        VectorCopy(cl_vr.head_org, rd->vieworg);
        VectorCopy(cl_vr.head_angles, rd->viewangles);
        VectorCopy(cl_vr.head_fwd, cl.v_forward);
        VectorCopy(cl_vr.head_right, cl.v_right);
        VectorCopy(cl_vr.head_up, cl.v_up);
    }
}
