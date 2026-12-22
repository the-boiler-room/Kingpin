/*
 * cl_vr.c: Client-side OpenXR VR controller, seated KB+M tracking, anti-wall-peek
 * clamping, and UI quad layer positioning for KPX.
 */
#define KPLOG_AREA LA_CLIENT
#include "client.h"
#include "cl_vr.h"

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

static void CL_VR_Stop(void)
{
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
}

static int CL_VR_Start(void)
{
    const kp_vr_ref_t *api = CL_VR_GetRefAPI();
    if (!api || !api->Init) {
        Com_Printf("VR: active renderer does not expose OpenXR VR support (use ref_kpx.dll).\n");
        cl_vr.init_failed = 1;
        return 0;
    }

    if (!api->Init()) {
        cl_vr.init_failed = 1;
        cl_vr.active = 0;
        Com_Printf("VR: falling back to flat-screen mode (run 'vr_restart' after starting SteamVR).\n");
        return 0;
    }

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
    cl_vr.api = NULL;
    cl_vr.active = 0;
    cl_vr.has_frame = 0;
    cl_vr.init_failed = 0;
    cl_vr.hmd_angles_valid = 0;
    cl_vr.menu_locked_valid = 0;
    cl_vr.in_cutscene = 0;
    cl_vr.cut_recenter.valid = 0;
    cl_vr.want_cut_recenter = 0;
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
    }

    if (want && !cl_vr.active && !cl_vr.init_failed) {
        CL_VR_Start();
    } else if (!want && cl_vr.active) {
        CL_VR_Stop();
        Com_Printf("VR: disabled.\n");
    }
}

int CL_VR_IsActive(void)
{
    CL_VR_CheckEnableCvar();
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
    if (vr_kbm_pitch && vr_kbm_pitch->value == 0.0f)
        return 0;
    return 1;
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
    int ix = 0, iy = 0;

    if (cl_vr.active && virt_w > 0 && virt_h > 0) {
        /* Pull left/right HUD elements ~18% inward and top/bottom ~6% inward into the
         * VR headset optical sweet spot while guaranteeing enough center clearance. */
        int max_ix = (virt_w - 480) / 2;
        int max_iy = (virt_h - 360) / 2;

        ix = (int)((float)virt_w * 0.18f + 0.5f);
        iy = (int)((float)virt_h * 0.06f + 0.5f);
        if (max_ix < 0) max_ix = 0;
        if (max_iy < 0) max_iy = 0;
        if (ix > max_ix) ix = max_ix;
        if (iy > max_iy) iy = max_iy;
    }

    if (out_x) *out_x = ix;
    if (out_y) *out_y = iy;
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
        }
        return 0;
    }

    if (cl_vr.frame.session_lost) {
        Com_Printf("VR: OpenXR session lost; returning to flat-screen mode.\n");
        CL_VR_Stop();
        Cvar_SetValue("vr_enable", 0.0f);
        if (vr_enable) vr_enable->modified = false;
        return 0;
    }

    cl_vr.has_frame = 1;
    if (cl_vr.frame.recenter_requested && cl_vr.frame.poses_valid)
        CL_VR_ApplyRecenterNow(1);
    CL_VR_UpdateHeadAnglesFromFrame();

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
    int follow;
    int pin_menu;
    float gui_scale;
    float hs;
    float hud_fac;

    if (!cl_vr.active || !cl_vr.api || !cl_vr.api->EndUI)
        return;

    gui_scale = vr_gui_scale ? vr_gui_scale->value : 2.0f;
    if (gui_scale < 0.5f) gui_scale = 0.5f;
    if (gui_scale > 3.5f) gui_scale = 3.5f;

    hs = Cvar_VariableValue("hudsize");
    if (hs < 0.0f)  hs = 0.0f;
    if (hs > 10.0f) hs = 10.0f;
    /* Visual Options 'hud size' (0..10, default 5) scales the physical VR UI quad (0.45x .. 0.93x,
     * ~81% of prior physical width across the slider so GUI sits comfortably inside VR FOV). */
    hud_fac = 0.45f + 0.048f * hs;

    memset(&params, 0, sizeof(params));
    params.distance_m = vr_hud_dist ? vr_hud_dist->value : 2.2f;
    params.width_m    = (vr_hud_width ? vr_hud_width->value : 2.0f) * gui_scale * hud_fac;
    follow            = vr_hud_follow ? (int)vr_hud_follow->value : 1;
    pin_menu          = (menu_open && ((vr_menu_stationary && vr_menu_stationary->value != 0.0f) || follow == 2 || follow == 0)) ? 1 : 0;

    if (pin_menu) {
        /* Stationary horizon-level menu quad in LOCAL space (stays put as you look around) */
        if (cl_vr.has_frame && cl_vr.frame.poses_valid) {
            if (!cl_vr.menu_was_open || !cl_vr.menu_locked_valid) {
                cl_vr.menu_anchor_hmd = cl_vr.frame.head_pose;
                cl_vr.menu_locked_valid = 1;
            }
        }
        if (cl_vr.menu_locked_valid) {
            params.follow_mode = 2;
            params.local_pose = KP_VR_BuildHudQuadPoseLocal(&cl_vr.menu_anchor_hmd, params.distance_m);
        } else {
            params.follow_mode = 1;
        }
    } else if (follow == 0 && cl_vr.recenter.valid) {
        /* Permanently horizon-locked straight ahead of recentered seated pose */
        kp_vr_pose_xr_t ref_hmd;
        float half_rad = (float)(cl_vr.recenter.ref_yaw_deg * (M_PI / 180.0)) * 0.5f;
        ref_hmd.pos = cl_vr.recenter.ref_pos_xr;
        ref_hmd.ori.x = 0.0f;
        ref_hmd.ori.y = sinf(half_rad);
        ref_hmd.ori.z = 0.0f;
        ref_hmd.ori.w = cosf(half_rad);
        params.follow_mode = 0;
        params.local_pose = KP_VR_BuildHudQuadPoseLocal(&ref_hmd, params.distance_m);
        cl_vr.menu_locked_valid = 0;
    } else {
        /* Gameplay HUD: crisp VIEW-space quad centered straight ahead */
        params.follow_mode = 1;
        cl_vr.menu_locked_valid = 0;
    }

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

void CL_VR_ComputeWorldPoses(const vec3_t base_eye_org, const vec3_t base_world_angles,
                             qboolean allow_lean, qboolean is_cutscene,
                             vec3_t out_head_org, vec3_t out_head_angles,
                             vec3_t out_eye_org[2], vec3_t out_eye_angles[2])
{
    float scale = vr_worldscale ? vr_worldscale->value : 32.0f;
    float max_lean = vr_max_lean ? vr_max_lean->value : 24.0f;
    float raw_head_off[3] = { 0, 0, 0 };
    float head_off[3] = { 0, 0, 0 };
    float body_world_yaw;
    float pitch_offset = 0.0f;
    const kp_vr_recenter_t *rc;
    float eye_pad = is_cutscene ? 1.5f : 2.5f;
    int i;

    if (scale < 8.0f)   scale = 8.0f;
    if (scale > 128.0f) scale = 128.0f;
    if (max_lean < 0.0f)  max_lean = 0.0f;
    if (max_lean > 36.0f) max_lean = 36.0f;

    rc = (is_cutscene && cl_vr.cut_recenter.valid) ? &cl_vr.cut_recenter : &cl_vr.recenter;

    /* For active 1P gameplay, derive body_world_yaw from body_yaw_rel + delta_angles[YAW];
     * for cutscenes / Pawn-O-Matic / dead / chasecam / demos, anchor to the camera's full
     * (pitch, yaw) while keeping world-up horizon level for VR comfort. */
    if (allow_lean && !is_cutscene && cl_vr.body_yaw_initialized) {
        float delta_yaw = SHORT2ANGLE(cl.frame.playerstate.pmove.delta_angles[YAW]);
        body_world_yaw = CL_VR_WrapAngle180(cl_vr.body_yaw_rel + delta_yaw);
        if (!vr_kbm_pitch || vr_kbm_pitch->value != 0.0f)
            pitch_offset = cl_vr.aim_pitch;
    } else {
        body_world_yaw = base_world_angles[YAW];
        pitch_offset = base_world_angles[PITCH];
    }

    /* Record exact mouse-controlled aim origin & angles for 3D stereo crosshair, weapon, and flashlight */
    VectorCopy(base_eye_org, cl_vr.aim_org);
    VectorSet(cl_vr.aim_angles, pitch_offset, body_world_yaw, 0.0f);

    if (!cl_vr.has_frame || !cl_vr.frame.poses_valid) {
        VectorCopy(base_eye_org, out_head_org);
        VectorSet(out_head_angles, pitch_offset, body_world_yaw, 0.0f);
        for (i = 0; i < 2; i++) {
            VectorCopy(base_eye_org, out_eye_org[i]);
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

        VectorAdd(base_eye_org, head_off, target_head);
        CL_VR_WallClampPoint(base_eye_org, target_head, 4.5f, out_head_org);
    } else {
        VectorCopy(base_eye_org, out_head_org);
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
}

void CL_VR_ApplyCalcViewValues(qboolean allow_lean, qboolean is_cutscene, qboolean force_cut_recenter)
{
    if (!cl_vr.active)
        return;

    if (is_cutscene) {
        int need_cut_rc = 0;
        if (!cl_vr.in_cutscene || !cl_vr.cut_recenter.valid || cl_vr.want_cut_recenter || force_cut_recenter) {
            need_cut_rc = 1;
        } else {
            vec3_t d;
            float dyaw = fabsf(CL_VR_WrapAngle180(cl.refdef.viewangles[YAW] - cl_vr.cut_last_yaw));
            float dpitch = fabsf(cl.refdef.viewangles[PITCH] - cl_vr.cut_last_pitch);
            VectorSubtract(cl.refdef.vieworg, cl_vr.cut_last_org, d);
            if (VectorLength(d) > 24.0f || dyaw > 35.0f || dpitch > 25.0f)
                need_cut_rc = 1;
        }
        if (need_cut_rc) {
            if (cl_vr.has_frame && cl_vr.frame.poses_valid) {
                KP_VR_CaptureRecenter(&cl_vr.cut_recenter, &cl_vr.frame.head_pose);
                cl_vr.want_cut_recenter = 0;
            } else {
                cl_vr.want_cut_recenter = 1;
            }
        }
        cl_vr.in_cutscene = 1;
        VectorCopy(cl.refdef.vieworg, cl_vr.cut_last_org);
        cl_vr.cut_last_yaw = cl.refdef.viewangles[YAW];
        cl_vr.cut_last_pitch = cl.refdef.viewangles[PITCH];
    } else if (cl_vr.in_cutscene) {
        /* Exiting cutscene/Pawn-O-Matic: re-anchor seated HMD pose so gameplay resumes dead-ahead */
        cl_vr.in_cutscene = 0;
        cl_vr.cut_recenter.valid = 0;
        cl_vr.want_cut_recenter = 0;
        cl_vr.body_yaw_rel = cl.viewangles[YAW];
        cl_vr.body_yaw_initialized = 1;
        cl_vr.aim_pitch = 0.0f;
        cl_vr.snap_accum = 0.0f;
        if (cl_vr.has_frame && cl_vr.frame.poses_valid) {
            KP_VR_CaptureRecenter(&cl_vr.recenter, &cl_vr.frame.head_pose);
            cl_vr.want_recenter = 0;
            cl_vr.hmd_rel_yaw = 0.0f;
        } else {
            cl_vr.want_recenter = 1;
        }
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
