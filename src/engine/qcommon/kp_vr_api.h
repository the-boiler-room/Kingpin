/*
 * kp_vr_api.h: Shared OpenXR VR interface exported by ref_kpx.dll (via a single
 * append-only slot GetVRInterface on refexport_t) and consumed by kingpin_kpx.exe.
 *
 * Designed so Phase 1 (stereo HMD + UI Quad + seated KB+M) is self-contained and
 * Phase 2 (Index Knuckles 6DOF controllers, Action Sets, haptics) extends cleanly
 * via versioned fields without churning refexport_t.
 */
#ifndef KP_VR_API_H
#define KP_VR_API_H

#include "kp_vr_math.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KP_VR_API_VERSION 5

#define KP_VR_HAND_LEFT  0
#define KP_VR_HAND_RIGHT 1

typedef struct kp_vr_eye_view_s {
    kp_vr_pose_xr_t pose;       /* eye pose in XR LOCAL space */
    kp_vr_fov_t     fov;        /* asymmetric lens FOV in radians */
    int             width;      /* recommended swapchain eye width */
    int             height;     /* recommended swapchain eye height */
} kp_vr_eye_view_t;

typedef struct kp_vr_hand_state_s {
    int             aim_valid;      /* 1 when aim pose is located (orientation + position valid) */
    int             grip_valid;     /* 1 when grip pose is located */
    kp_vr_pose_xr_t aim_pose;       /* aim pose in XR LOCAL space */
    kp_vr_pose_xr_t grip_pose;      /* grip pose in XR LOCAL space */
    float           trigger;        /* 0..1 analog trigger pull */
    float           grip;           /* 0..1 analog grip/squeeze (or 0/1 on click-only grips) */
    float           stick_x;        /* -1..1 thumbstick/trackpad X */
    float           stick_y;        /* -1..1 thumbstick/trackpad Y */
    int             stick_click;    /* 0/1 thumbstick/trackpad click */
    int             btn_a;          /* 0/1 primary face button (A / X) */
    int             btn_b;          /* 0/1 secondary face button (B / Y) */
    int             btn_menu;       /* 0/1 dedicated menu button (Touch-L / Vive / WMR / Simple) */
    float           trackpad_x;     /* -1..1 trackpad X (Valve Index pill / WMR trackpad) */
    float           trackpad_y;     /* -1..1 trackpad Y (Valve Index pill / WMR trackpad) */
    int             trackpad_touch; /* 0/1 capacitive trackpad touch */
    float           trackpad_force; /* 0..1 trackpad press force (Index) or 0/1 click */
    int             trackpad_click; /* 0/1 trackpad digital click (Vive/WMR) */
} kp_vr_hand_state_t;

typedef struct kp_vr_frame_s {
    int                session_active;    /* 1 when OpenXR session is running */
    int                should_render;     /* 1 when OpenXR wants stereo + UI layers rendered */
    int                poses_valid;       /* 1 when eye/head poses are valid this frame */
    int                session_lost;      /* 1 if runtime asked us to exit/tear down VR */
    int                recenter_requested;/* 1 if OpenXR runtime signaled seated/standing space recenter */
    int                controllers_ready; /* 1 when OpenXR action sets are attached and synced */
    int                eye_width;
    int                eye_height;
    int                ui_width;
    int                ui_height;
    kp_vr_pose_xr_t    head_pose;         /* midpoint head pose in XR LOCAL space */
    kp_vr_eye_view_t   eyes[2];           /* 0 = left, 1 = right */
    kp_vr_hand_state_t hands[2];          /* 0 = left, 1 = right */
} kp_vr_frame_t;

typedef struct kp_vr_status_s {
    int  active;
    int  session_state;
    int  controllers_ready;
    int  hand_tracked[2];
    int  eye_width;
    int  eye_height;
    int  ui_width;
    int  ui_height;
    char runtime_name[128];
    char system_name[256];
    char manifest_path[260];
    char interaction_profile[2][128];
    char last_error[256];
} kp_vr_status_t;

typedef struct kp_vr_ui_params_s {
    int             follow_mode;    /* 0 = LOCAL recentered, 1 = VIEW (head-locked), 2 = LOCAL snapped pose */
    float           distance_m;     /* distance in meters (e.g. 2.2) */
    float           width_m;        /* physical quad width in meters (e.g. 2.0) */
    kp_vr_pose_xr_t local_pose;     /* used when follow_mode == 0 or 2 */
} kp_vr_ui_params_t;

typedef struct kp_vr_crosshair_s {
    int   enabled;
    float origin[3];    /* 3D world position on the mouse aim ray */
    float size_rad;     /* angular half-size tangent (world_half = dist * size_rad) */
    float rgba[4];      /* tint + alpha (respects crosshaircolor & crosshairalpha) */
    char  pic[64];      /* Kingpin crosshair pic name (e.g. "ch1") */
} kp_vr_crosshair_t;

typedef struct kp_vr_laser_s {
    int   enabled;          /* 1 = draw 3D gameplay weapon laser beam + dot */
    float start[3];         /* world start (dominant hand) */
    float end[3];           /* world hit/end point */
    int   hit_valid;        /* 1 = draw glowing hit dot at end */
    float rgba[4];          /* beam color & alpha */
    int   offhand_enabled;  /* 1 = draw compact 3D off-hand reticle/grip marker */
    float offhand_pos[3];
    float offhand_fwd[3];
    float offhand_right[3];
    float offhand_up[3];
} kp_vr_laser_t;

typedef struct kp_vr_menu_laser_s {
    int          enabled;   /* 1 = draw LOCAL-space pointer ray onto stationary 3D menu quad */
    kp_vr_vec3_t start_xr;
    kp_vr_vec3_t end_xr;
    int          hit_valid; /* 1 = draw bright cursor dot on menu quad at end_xr */
    float        rgba[4];
} kp_vr_menu_laser_t;

typedef struct kp_vr_ref_s {
    int  api_version;
    int  struct_size;

    /* Initialize / shut down the OpenXR session on the current GL context.
     * Init returns 1 on success, 0 on failure (check GetStatus().last_error). */
    int  (*Init)(void);
    void (*Shutdown)(void);
    int  (*IsActive)(void);

    /* Per-frame lifecycle (called from SCR_UpdateScreen when IsActive() == 1):
     *   BeginFrame -> [BeginEye(0)..EndEye(0), BeginEye(1)..EndEye(1), BeginUI..EndUI] -> EndFrame */
    int  (*BeginFrame)(kp_vr_frame_t *out_frame);
    int  (*BeginEye)(int eye_index);
    void (*EndEye)(int eye_index);
    int  (*BeginUI)(int stationary);
    void (*EndUI)(const kp_vr_ui_params_t *ui_params);
    void (*EndFrame)(int mirror_eye, int draw_mirror);

    /* Diagnostics snapshot */
    void (*GetStatus)(kp_vr_status_t *out_status);

    /* World-space 3D stereo crosshair anchored to mouse aim ray */
    void (*SetCrosshair)(const kp_vr_crosshair_t *ch);

    /* Phase 2: 3D controller laser/marker visuals, menu pointer, comfort vignette, haptics */
    void (*SetLaser)(const kp_vr_laser_t *laser);
    void (*SetMenuLaser)(const kp_vr_menu_laser_t *menu_laser);
    void (*SetVignette)(float intensity);
    void (*TriggerHaptic)(int hand, float amplitude, float duration_sec, float frequency_hz);
} kp_vr_ref_t;

#ifdef __cplusplus
}
#endif

#endif /* KP_VR_API_H */
