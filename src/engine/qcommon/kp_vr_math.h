/*
 * kp_vr_math.h: Pure C VR coordinate conversion, recentering, asymmetric frustum,
 * and OpenXR runtime manifest resolution helpers shared by ref_gl, kingpin.exe,
 * and offline unit tests.
 */
#ifndef KP_VR_MATH_H
#define KP_VR_MATH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kp_vr_quat_s {
    float x, y, z, w;
} kp_vr_quat_t;

typedef struct kp_vr_vec3_s {
    float x, y, z;
} kp_vr_vec3_t;

typedef struct kp_vr_fov_s {
    float angle_left;   /* radians (negative = left of center) */
    float angle_right;  /* radians (positive = right of center) */
    float angle_up;     /* radians (positive = above center) */
    float angle_down;   /* radians (negative = below center) */
} kp_vr_fov_t;

typedef struct kp_vr_pose_xr_s {
    kp_vr_quat_t ori;
    kp_vr_vec3_t pos;
} kp_vr_pose_xr_t;

typedef struct kp_vr_recenter_s {
    kp_vr_vec3_t ref_pos_xr;     /* XR LOCAL origin captured at recenter */
    float        ref_yaw_deg;    /* KP yaw (deg) captured at recenter */
    int          valid;
} kp_vr_recenter_t;

/* Normalize quaternion (returns identity if near-zero length). */
kp_vr_quat_t KP_VR_QuatNormalize(kp_vr_quat_t q);

/* Rotate a 3D vector by a unit quaternion. */
kp_vr_vec3_t KP_VR_QuatRotateVec(kp_vr_quat_t q, kp_vr_vec3_t v);

/* Convert a point/vector from OpenXR (+X right, +Y up, -Z fwd, meters)
 * to Kingpin (+X fwd, +Y left, +Z up, world units = meters * world_scale). */
kp_vr_vec3_t KP_VR_PosXrToKp(kp_vr_vec3_t p_xr, float world_scale);

/* Convert an OpenXR orientation + body yaw offset (degrees, CCW around KP +Z)
 * into Kingpin basis vectors (fwd, right, up) and Euler angles (pitch, yaw, roll in degrees).
 * Any output pointer may be NULL. */
void KP_VR_QuatXrToKpBasisAndAngles(kp_vr_quat_t q_xr, float yaw_offset_deg,
                                    float out_fwd[3], float out_right[3], float out_up[3],
                                    float out_angles[3]);

/* Capture a recenter reference from the current raw HMD pose in XR LOCAL space. */
void KP_VR_CaptureRecenter(kp_vr_recenter_t *rc, const kp_vr_pose_xr_t *raw_hmd);

/* Transform a raw XR LOCAL pose into a Kingpin local offset (units from player eye base)
 * and world orientation (pitch, yaw, roll in degrees), applying recenter + body_yaw_deg. */
void KP_VR_TransformPoseToKp(const kp_vr_pose_xr_t *raw_pose,
                             const kp_vr_recenter_t *rc,
                             float body_yaw_deg,
                             float world_scale,
                             float out_offset_kp[3],
                             float out_angles_kp[3],
                             float out_fwd[3],
                             float out_right[3],
                             float out_up[3]);

/* Compose a recentered XR pose on top of a full 3D Kingpin camera orientation
 * base_angles[3] = (pitch, yaw, roll in degrees) for cutscenes and fixed cameras.
 * When raw_pose matches rc (centered & level), out_angles_kp equals base_angles. */
void KP_VR_TransformPoseWithBaseAngles(const kp_vr_pose_xr_t *raw_pose,
                                       const kp_vr_recenter_t *rc,
                                       const float base_angles[3],
                                       float world_scale,
                                       float out_offset_kp[3],
                                       float out_angles_kp[3],
                                       float out_fwd[3],
                                       float out_right[3],
                                       float out_up[3]);

/* Convert OpenXR asymmetric FOV angles (radians) into glFrustum near-plane bounds. */
void KP_VR_FovToFrustumBounds(const kp_vr_fov_t *fov, double z_near,
                              double *xmin, double *xmax, double *ymin, double *ymax);

/* Compute the 4 inward-pointing unit frustum clip plane normals (LEFT, RIGHT, BOTTOM, TOP)
 * in Kingpin world space given camera basis (vpn, vright, vup) and asymmetric OpenXR FOV. */
void KP_VR_BuildAsymmetricFrustumNormals(const float vpn[3], const float vright[3], const float vup[3],
                                         const kp_vr_fov_t *fov,
                                         float out_normals[4][3]);

/* Build a horizon-level XR LOCAL pose in front of raw_hmd at distance_m meters (for floating UI quad). */
kp_vr_pose_xr_t KP_VR_BuildHudQuadPoseLocal(const kp_vr_pose_xr_t *raw_hmd, float distance_m);

/* Smoothly rescale a 2D analog thumbstick vector outside a radial deadzone (clamped to unit disc). */
void KP_VR_ApplyRadialDeadzone(float in_x, float in_y, float deadzone, float *out_x, float *out_y);

/* Rotate a desired (forward, right) movement vector in move_yaw_deg space into Kingpin usercmd_t
 * (forwardmove, sidemove) relative to aim_yaw_deg so walking stays true while aiming off-axis. */
void KP_VR_ProjectMoveToAimYaw(float stick_fwd, float stick_right,
                               float move_yaw_deg, float aim_yaw_deg,
                               float *out_cmd_fwd, float *out_cmd_side);

/* Intersect a LOCAL-space controller aim ray against a gravity-upright stationary menu quad.
 * Returns 1 if the ray hits within [0,1]x[0,1] (u: left->right, v: top->bottom), 0 otherwise. */
int KP_VR_IntersectRayQuadLocal(const kp_vr_pose_xr_t *ray_pose_local,
                                const kp_vr_pose_xr_t *quad_pose_local,
                                float width_m, float height_m,
                                float *out_u, float *out_v,
                                float *out_dist_m, kp_vr_vec3_t *out_hit_xr);

/* Compute parallax-converged Kingpin server aim angles (pitch, yaw, 0) from player eye_org
 * to a hand-aimed world target_pt, falling back to fallback_angles if target_pt is behind eye. */
void KP_VR_ComputeConvergedAimAngles(const float eye_org[3],
                                     const float hand_org[3],
                                     const float hand_fwd[3],
                                     const float target_pt[3],
                                     const float fallback_angles[3],
                                     float out_angles[3]);

/* Extract Kingpin entity angles (PITCH, YAW, ROLL in degrees) so R_RotateForEntity
 * (Rz(yaw) * Ry(pitch) * Rx(-roll), with gl_rmdraw pitch negation) maps model (+X, +Y, +Z)
 * to world orthonormal basis (col0, col1, col2). Matches CL_FL_BasisToEntityAngles. */
void KP_VR_BasisToEntityAngles(const float col0[3], const float col1[3], const float col2[3],
                               float out_angles[3]);

/* Look up model-space grip anchor (gx, gy, gz) and 1:1 VR scale for a Kingpin 1P weapon model. */
void KP_VR_GetWeaponGripProfile(const char *model_name, float out_grip[3], float *out_scale);

/* Anchor Kingpin's eye-origin 1P weapon mesh cleanly onto a tracked 6DOF hand pose
 * using per-weapon model-space grip anchor and VR scale. */
void KP_VR_ComputeHandGunOriginForModel(const char *model_name,
                                        const float hand_org[3],
                                        const float hand_fwd[3],
                                        const float hand_right[3],
                                        const float hand_up[3],
                                        int left_handed,
                                        float out_gun_org[3],
                                        float *out_scale);

/* Anchor Kingpin's eye-origin 1P weapon mesh cleanly onto a tracked 6DOF hand pose (generic fallback). */
void KP_VR_ComputeHandGunOrigin(const float hand_org[3],
                                const float hand_fwd[3],
                                const float hand_right[3],
                                const float hand_up[3],
                                int left_handed,
                                float out_gun_org[3]);

/* Stateful vertical trackpad swipe detector (+1 = swipe up, -1 = swipe down, 0 = none). */
typedef struct kp_vr_swipe_state_s {
    int   active;
    float anchor_y;
    float last_y;
    float cooldown_sec;
} kp_vr_swipe_state_t;

int KP_VR_UpdateTrackpadSwipe(kp_vr_swipe_state_t *st, int touched, float tp_y, float dt_sec);

/* Stateful head-relative 6DOF melee swing detector (returns 1 on valid swing impulse). */
typedef struct kp_vr_swing_state_s {
    int          have_prev;
    int          armed;
    kp_vr_vec3_t prev_rel_hand;
    kp_vr_vec3_t prev_tip_fwd;
    kp_vr_vec3_t prev_tip_up;
    float        smooth_speed;
    float        arc_travel;
    float        cooldown_sec;
} kp_vr_swing_state_t;

int KP_VR_UpdateMeleeSwing(kp_vr_swing_state_t *st, int valid,
                           const kp_vr_pose_xr_t *hand_pose,
                           const kp_vr_vec3_t *head_pos,
                           float dt_sec, float speed_thresh_mps);

/* Parse the OpenXR runtime JSON manifest text and extract runtime.library_path,
 * resolving relative paths against json_path's parent directory.
 * Returns 1 on success, 0 on parse failure. */
int KP_VR_ParseRuntimeJson(const char *json_text, const char *json_path,
                           char *out_lib_path, size_t out_lib_cap,
                           char *out_runtime_name, size_t out_name_cap);

/* Given a 64-bit OpenXR manifest path (e.g. ...\steamxr_win64.json), produce a candidate
 * 32-bit sibling path (e.g. ...\steamxr_win32.json). Returns 1 if a 32-bit variant was formed. */
int KP_VR_DeriveWin32RuntimeJson(const char *win64_json_path,
                                 char *out_win32_path, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* KP_VR_MATH_H */
