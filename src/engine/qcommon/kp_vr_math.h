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
