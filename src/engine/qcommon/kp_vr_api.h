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

#define KP_VR_API_VERSION 3

typedef struct kp_vr_eye_view_s {
    kp_vr_pose_xr_t pose;       /* eye pose in XR LOCAL space */
    kp_vr_fov_t     fov;        /* asymmetric lens FOV in radians */
    int             width;      /* recommended swapchain eye width */
    int             height;     /* recommended swapchain eye height */
} kp_vr_eye_view_t;

typedef struct kp_vr_frame_s {
    int              session_active;    /* 1 when OpenXR session is running */
    int              should_render;     /* 1 when OpenXR wants stereo + UI layers rendered */
    int              poses_valid;       /* 1 when eye/head poses are valid this frame */
    int              session_lost;      /* 1 if runtime asked us to exit/tear down VR */
    int              recenter_requested;/* 1 if OpenXR runtime signaled seated/standing space recenter */
    int              eye_width;
    int              eye_height;
    int              ui_width;
    int              ui_height;
    kp_vr_pose_xr_t  head_pose;         /* midpoint head pose in XR LOCAL space */
    kp_vr_eye_view_t eyes[2];           /* 0 = left, 1 = right */
} kp_vr_frame_t;

typedef struct kp_vr_status_s {
    int  active;
    int  session_state;
    int  eye_width;
    int  eye_height;
    int  ui_width;
    int  ui_height;
    char runtime_name[128];
    char system_name[256];
    char manifest_path[260];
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
} kp_vr_ref_t;

#ifdef __cplusplus
}
#endif

#endif /* KP_VR_API_H */
