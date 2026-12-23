/*
 * kp_vr_math.c: Pure C VR coordinate conversion, recentering, asymmetric frustum,
 * and OpenXR runtime JSON helpers. Zero OpenGL/engine dependencies.
 */
#include "kp_vr_math.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define KP_VR_RAD2DEG (180.0 / M_PI)
#define KP_VR_DEG2RAD (M_PI / 180.0)

kp_vr_quat_t KP_VR_QuatNormalize(kp_vr_quat_t q)
{
    double len2 = (double)q.x * q.x + (double)q.y * q.y + (double)q.z * q.z + (double)q.w * q.w;
    if (len2 < 1e-12) {
        kp_vr_quat_t id = { 0.0f, 0.0f, 0.0f, 1.0f };
        return id;
    }
    {
        double inv = 1.0 / sqrt(len2);
        kp_vr_quat_t r;
        r.x = (float)(q.x * inv);
        r.y = (float)(q.y * inv);
        r.z = (float)(q.z * inv);
        r.w = (float)(q.w * inv);
        return r;
    }
}

kp_vr_vec3_t KP_VR_QuatRotateVec(kp_vr_quat_t q, kp_vr_vec3_t v)
{
    /* v' = v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v) */
    float tx = 2.0f * (q.y * v.z - q.z * v.y);
    float ty = 2.0f * (q.z * v.x - q.x * v.z);
    float tz = 2.0f * (q.x * v.y - q.y * v.x);
    kp_vr_vec3_t out;
    out.x = v.x + q.w * tx + (q.y * tz - q.z * ty);
    out.y = v.y + q.w * ty + (q.z * tx - q.x * tz);
    out.z = v.z + q.w * tz + (q.x * ty - q.y * tx);
    return out;
}

kp_vr_vec3_t KP_VR_PosXrToKp(kp_vr_vec3_t p_xr, float world_scale)
{
    kp_vr_vec3_t kp;
    kp.x = -p_xr.z * world_scale;
    kp.y = -p_xr.x * world_scale;
    kp.z =  p_xr.y * world_scale;
    return kp;
}

static void KP_VR_RotateZ(float v[3], double cos_a, double sin_a)
{
    double x = v[0] * cos_a - v[1] * sin_a;
    double y = v[0] * sin_a + v[1] * cos_a;
    v[0] = (float)x;
    v[1] = (float)y;
}

void KP_VR_QuatXrToKpBasisAndAngles(kp_vr_quat_t q_xr, float yaw_offset_deg,
                                    float out_fwd[3], float out_right[3], float out_up[3],
                                    float out_angles[3])
{
    kp_vr_quat_t q = KP_VR_QuatNormalize(q_xr);
    kp_vr_vec3_t xr_fwd   = {  0.0f,  0.0f, -1.0f };
    kp_vr_vec3_t xr_right = {  1.0f,  0.0f,  0.0f };
    kp_vr_vec3_t xr_up    = {  0.0f,  1.0f,  0.0f };
    kp_vr_vec3_t rf = KP_VR_QuatRotateVec(q, xr_fwd);
    kp_vr_vec3_t rr = KP_VR_QuatRotateVec(q, xr_right);
    kp_vr_vec3_t ru = KP_VR_QuatRotateVec(q, xr_up);
    float fwd[3], right[3], up[3];

    /* Isometric right-handed map: XR (+X right, +Y up, -Z fwd) -> KP (+X fwd, +Y left, +Z up) */
    fwd[0]   = -rf.z; fwd[1]   = -rf.x; fwd[2]   = rf.y;
    right[0] = -rr.z; right[1] = -rr.x; right[2] = rr.y;
    up[0]    = -ru.z; up[1]    = -ru.x; up[2]    = ru.y;

    if (yaw_offset_deg != 0.0f) {
        double rad = (double)yaw_offset_deg * KP_VR_DEG2RAD;
        double c = cos(rad);
        double s = sin(rad);
        KP_VR_RotateZ(fwd, c, s);
        KP_VR_RotateZ(right, c, s);
        KP_VR_RotateZ(up, c, s);
    }

    if (out_fwd)   { out_fwd[0]   = fwd[0];   out_fwd[1]   = fwd[1];   out_fwd[2]   = fwd[2]; }
    if (out_right) { out_right[0] = right[0]; out_right[1] = right[1]; out_right[2] = right[2]; }
    if (out_up)    { out_up[0]    = up[0];    out_up[1]    = up[1];    out_up[2]    = up[2]; }

    if (out_angles) {
        double pitch, yaw, roll;
        double horiz;

        horiz = sqrt((double)fwd[0] * fwd[0] + (double)fwd[1] * fwd[1]);
        pitch = atan2(-(double)fwd[2], horiz);

        if (horiz > 1e-4) {
            yaw  = atan2((double)fwd[1], (double)fwd[0]);
            /* left = -right => left.z = -right[2] = cos(pitch)*sin(roll), up.z = cos(pitch)*cos(roll) */
            roll = atan2(-(double)right[2], (double)up[2]);
        } else {
            /* Looking straight up or down: resolve yaw from right vector, roll = 0 */
            yaw  = atan2((double)right[0], -(double)right[1]);
            roll = 0.0;
        }

        out_angles[0] = (float)(pitch * KP_VR_RAD2DEG);
        out_angles[1] = (float)(yaw   * KP_VR_RAD2DEG);
        out_angles[2] = (float)(roll  * KP_VR_RAD2DEG);
    }
}

void KP_VR_CaptureRecenter(kp_vr_recenter_t *rc, const kp_vr_pose_xr_t *raw_hmd)
{
    float angles[3];
    if (!rc || !raw_hmd)
        return;
    KP_VR_QuatXrToKpBasisAndAngles(raw_hmd->ori, 0.0f, NULL, NULL, NULL, angles);
    rc->ref_pos_xr = raw_hmd->pos;
    rc->ref_yaw_deg = angles[1];
    rc->valid = 1;
}

void KP_VR_TransformPoseToKp(const kp_vr_pose_xr_t *raw_pose,
                             const kp_vr_recenter_t *rc,
                             float body_yaw_deg,
                             float world_scale,
                             float out_offset_kp[3],
                             float out_angles_kp[3],
                             float out_fwd[3],
                             float out_right[3],
                             float out_up[3])
{
    float yaw_delta = body_yaw_deg;
    kp_vr_vec3_t delta_xr = raw_pose->pos;

    if (rc && rc->valid) {
        delta_xr.x -= rc->ref_pos_xr.x;
        delta_xr.y -= rc->ref_pos_xr.y;
        delta_xr.z -= rc->ref_pos_xr.z;
        yaw_delta -= rc->ref_yaw_deg;
    }

    if (out_offset_kp) {
        kp_vr_vec3_t kp = KP_VR_PosXrToKp(delta_xr, world_scale);
        float v[3] = { kp.x, kp.y, kp.z };
        if (yaw_delta != 0.0f) {
            double rad = (double)yaw_delta * KP_VR_DEG2RAD;
            KP_VR_RotateZ(v, cos(rad), sin(rad));
        }
        out_offset_kp[0] = v[0];
        out_offset_kp[1] = v[1];
        out_offset_kp[2] = v[2];
    }

    KP_VR_QuatXrToKpBasisAndAngles(raw_pose->ori, yaw_delta, out_fwd, out_right, out_up, out_angles_kp);
}

static void KP_VR_AngleVectors(const float angles[3], float fwd[3], float right[3], float up[3])
{
    double p = (double)angles[0] * KP_VR_DEG2RAD;
    double y = (double)angles[1] * KP_VR_DEG2RAD;
    double r = (double)angles[2] * KP_VR_DEG2RAD;
    double sp = sin(p), cp = cos(p);
    double sy = sin(y), cy = cos(y);
    double sr = sin(r), cr = cos(r);

    fwd[0]   = (float)(cp * cy);
    fwd[1]   = (float)(cp * sy);
    fwd[2]   = (float)(-sp);

    right[0] = (float)(-sr * sp * cy + cr * sy);
    right[1] = (float)(-sr * sp * sy - cr * cy);
    right[2] = (float)(-sr * cp);

    up[0]    = (float)(cr * sp * cy + sr * sy);
    up[1]    = (float)(cr * sp * sy - sr * cy);
    up[2]    = (float)(cr * cp);
}

static void KP_VR_BasisToAngles(const float fwd[3], const float right[3], const float up[3], float out_angles[3])
{
    double pitch, yaw, roll;
    double horiz = sqrt((double)fwd[0] * fwd[0] + (double)fwd[1] * fwd[1]);

    pitch = atan2(-(double)fwd[2], horiz);
    if (horiz > 1e-4) {
        yaw  = atan2((double)fwd[1], (double)fwd[0]);
        roll = atan2(-(double)right[2], (double)up[2]);
    } else {
        yaw  = atan2((double)right[0], -(double)right[1]);
        roll = 0.0;
    }

    out_angles[0] = (float)(pitch * KP_VR_RAD2DEG);
    out_angles[1] = (float)(yaw   * KP_VR_RAD2DEG);
    out_angles[2] = (float)(roll  * KP_VR_RAD2DEG);
}

static void KP_VR_LocalToCamWorld(const float local[3],
                                  const float cf[3], const float cr[3], const float cu[3],
                                  float out[3])
{
    /* Local KP frame has +X = forward (cf), +Y = left (-cr), +Z = up (cu) */
    int i;
    for (i = 0; i < 3; i++)
        out[i] = local[0] * cf[i] - local[1] * cr[i] + local[2] * cu[i];
}

void KP_VR_TransformPoseWithBaseAngles(const kp_vr_pose_xr_t *raw_pose,
                                       const kp_vr_recenter_t *rc,
                                       const float base_angles[3],
                                       float world_scale,
                                       float out_offset_kp[3],
                                       float out_angles_kp[3],
                                       float out_fwd[3],
                                       float out_right[3],
                                       float out_up[3])
{
    float loc_off[3], loc_fwd[3], loc_right[3], loc_up[3];
    float cf[3], cr[3], cu[3];
    float wf[3], wr[3], wu[3];

    /* Compute HMD pose in recentered camera-local KP frame (body_yaw = 0) */
    KP_VR_TransformPoseToKp(raw_pose, rc, 0.0f, world_scale,
                            out_offset_kp ? loc_off : NULL, NULL,
                            loc_fwd, loc_right, loc_up);

    KP_VR_AngleVectors(base_angles, cf, cr, cu);

    if (out_offset_kp)
        KP_VR_LocalToCamWorld(loc_off, cf, cr, cu, out_offset_kp);

    KP_VR_LocalToCamWorld(loc_fwd,   cf, cr, cu, wf);
    KP_VR_LocalToCamWorld(loc_right, cf, cr, cu, wr);
    KP_VR_LocalToCamWorld(loc_up,    cf, cr, cu, wu);

    if (out_fwd)   { out_fwd[0]   = wf[0]; out_fwd[1]   = wf[1]; out_fwd[2]   = wf[2]; }
    if (out_right) { out_right[0] = wr[0]; out_right[1] = wr[1]; out_right[2] = wr[2]; }
    if (out_up)    { out_up[0]    = wu[0]; out_up[1]    = wu[1]; out_up[2]    = wu[2]; }

    if (out_angles_kp)
        KP_VR_BasisToAngles(wf, wr, wu, out_angles_kp);
}

void KP_VR_FovToFrustumBounds(const kp_vr_fov_t *fov, double z_near,
                              double *xmin, double *xmax, double *ymin, double *ymax)
{
    if (!fov)
        return;
    if (xmin) *xmin = z_near * tan((double)fov->angle_left);
    if (xmax) *xmax = z_near * tan((double)fov->angle_right);
    if (ymin) *ymin = z_near * tan((double)fov->angle_down);
    if (ymax) *ymax = z_near * tan((double)fov->angle_up);
}

static void KP_VR_Normalize3(float v[3])
{
    double len = sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
    if (len > 1e-12) {
        double inv = 1.0 / len;
        v[0] = (float)(v[0] * inv);
        v[1] = (float)(v[1] * inv);
        v[2] = (float)(v[2] * inv);
    }
}

void KP_VR_BuildAsymmetricFrustumNormals(const float vpn[3], const float vright[3], const float vup[3],
                                         const kp_vr_fov_t *fov,
                                         float out_normals[4][3])
{
    /*
     * In Kingpin camera space:
     *   ray(s, t) = vpn + s * vright + t * vup
     *   visible region: tan(angle_left) <= s <= tan(angle_right)
     *                   tan(angle_down) <= t <= tan(angle_up)
     *
     * Inward plane normals (dot(n, ray) >= 0 inside frustum):
     *   LEFT   (s >= tanL): n0 = -tanL * vpn + vright   (since -tanL*1 + tanL = 0, and -tanL > 0 -> +vpn + vright)
     *   RIGHT  (s <= tanR): n1 =  tanR * vpn - vright   (since  tanR*1 - tanR = 0, and  tanR > 0 -> +vpn - vright)
     *   BOTTOM (t >= tanD): n2 = -tanD * vpn + vup
     *   TOP    (t <= tanU): n3 =  tanU * vpn - vup
     */
    float tanL = (float)tan((double)fov->angle_left);
    float tanR = (float)tan((double)fov->angle_right);
    float tanU = (float)tan((double)fov->angle_up);
    float tanD = (float)tan((double)fov->angle_down);
    int i;

    for (i = 0; i < 3; i++) {
        out_normals[0][i] = -tanL * vpn[i] + vright[i];
        out_normals[1][i] =  tanR * vpn[i] - vright[i];
        out_normals[2][i] = -tanD * vpn[i] + vup[i];
        out_normals[3][i] =  tanU * vpn[i] - vup[i];
    }
    for (i = 0; i < 4; i++)
        KP_VR_Normalize3(out_normals[i]);
}

kp_vr_pose_xr_t KP_VR_BuildHudQuadPoseLocal(const kp_vr_pose_xr_t *raw_hmd, float distance_m)
{
    kp_vr_pose_xr_t out;
    kp_vr_quat_t q = KP_VR_QuatNormalize(raw_hmd->ori);
    kp_vr_vec3_t xr_fwd = { 0.0f, 0.0f, -1.0f };
    kp_vr_vec3_t rf = KP_VR_QuatRotateVec(q, xr_fwd);
    double horiz = sqrt((double)rf.x * rf.x + (double)rf.z * rf.z);
    double yaw_xr = 0.0; /* rotation around +Y_xr: 0 faces -Z */
    float fx = 0.0f, fz = -1.0f;

    if (horiz > 1e-4) {
        fx = (float)(rf.x / horiz);
        fz = (float)(rf.z / horiz);
        /* For +yaw around +Y_xr, rotated (0,0,-1) is (-sin(yaw), 0, -cos(yaw)) */
        yaw_xr = atan2(-(double)fx, -(double)fz);
    }

    out.ori.x = 0.0f;
    out.ori.y = (float)sin(yaw_xr * 0.5);
    out.ori.z = 0.0f;
    out.ori.w = (float)cos(yaw_xr * 0.5);

    out.pos.x = raw_hmd->pos.x + fx * distance_m;
    out.pos.y = raw_hmd->pos.y;
    out.pos.z = raw_hmd->pos.z + fz * distance_m;
    return out;
}

void KP_VR_ApplyRadialDeadzone(float in_x, float in_y, float deadzone, float *out_x, float *out_y)
{
    double mag = sqrt((double)in_x * in_x + (double)in_y * in_y);
    float rx = 0.0f, ry = 0.0f;

    if (deadzone < 0.0f)  deadzone = 0.0f;
    if (deadzone > 0.95f) deadzone = 0.95f;

    if (mag > (double)deadzone && mag > 1e-6) {
        double scaled = (mag - (double)deadzone) / (1.0 - (double)deadzone);
        if (scaled > 1.0)
            scaled = 1.0;
        rx = (float)((in_x / mag) * scaled);
        ry = (float)((in_y / mag) * scaled);
    }

    if (out_x) *out_x = rx;
    if (out_y) *out_y = ry;
}

void KP_VR_ProjectMoveToAimYaw(float stick_fwd, float stick_right,
                               float move_yaw_deg, float aim_yaw_deg,
                               float *out_cmd_fwd, float *out_cmd_side)
{
    /* In Kingpin (+X fwd, +Y left, +Yaw CCW):
     *   V_world = stick_fwd * F(move_yaw) + stick_right * R(move_yaw)
     *   dot(V, F(aim_yaw)) =  stick_fwd * cos(d) + stick_right * sin(d)
     *   dot(V, R(aim_yaw)) = -stick_fwd * sin(d) + stick_right * cos(d), where d = move_yaw - aim_yaw */
    double d_rad = (double)(move_yaw_deg - aim_yaw_deg) * KP_VR_DEG2RAD;
    double c = cos(d_rad);
    double s = sin(d_rad);
    float cf = (float)((double)stick_fwd * c + (double)stick_right * s);
    float cs = (float)(-(double)stick_fwd * s + (double)stick_right * c);

    if (out_cmd_fwd)  *out_cmd_fwd  = cf;
    if (out_cmd_side) *out_cmd_side = cs;
}

int KP_VR_IntersectRayQuadLocal(const kp_vr_pose_xr_t *ray_pose_local,
                                const kp_vr_pose_xr_t *quad_pose_local,
                                float width_m, float height_m,
                                float *out_u, float *out_v,
                                float *out_dist_m, kp_vr_vec3_t *out_hit_xr)
{
    kp_vr_quat_t q_ray, q_quad;
    kp_vr_vec3_t xr_fwd = { 0.0f, 0.0f, -1.0f };
    kp_vr_vec3_t xr_right = { 1.0f, 0.0f, 0.0f };
    kp_vr_vec3_t ray_dir, quad_fwd, quad_right;
    double denom, numer, t;
    float hx, hy, hz, dx, dy, dz;
    float x_local, u, v;

    if (!ray_pose_local || !quad_pose_local || width_m <= 1e-4f || height_m <= 1e-4f)
        return 0;

    q_ray  = KP_VR_QuatNormalize(ray_pose_local->ori);
    q_quad = KP_VR_QuatNormalize(quad_pose_local->ori);

    ray_dir    = KP_VR_QuatRotateVec(q_ray, xr_fwd);
    quad_fwd   = KP_VR_QuatRotateVec(q_quad, xr_fwd);
    quad_right = KP_VR_QuatRotateVec(q_quad, xr_right);

    /* Plane normal is quad_fwd (pointing away from viewer); require ray heading toward front face */
    denom = (double)ray_dir.x * quad_fwd.x + (double)ray_dir.y * quad_fwd.y + (double)ray_dir.z * quad_fwd.z;
    if (denom <= 1e-4)
        return 0;

    numer = ((double)quad_pose_local->pos.x - ray_pose_local->pos.x) * quad_fwd.x
          + ((double)quad_pose_local->pos.y - ray_pose_local->pos.y) * quad_fwd.y
          + ((double)quad_pose_local->pos.z - ray_pose_local->pos.z) * quad_fwd.z;
    t = numer / denom;
    if (t < 0.05 || t > 20.0)
        return 0;

    hx = (float)((double)ray_pose_local->pos.x + t * ray_dir.x);
    hy = (float)((double)ray_pose_local->pos.y + t * ray_dir.y);
    hz = (float)((double)ray_pose_local->pos.z + t * ray_dir.z);

    dx = hx - quad_pose_local->pos.x;
    dy = hy - quad_pose_local->pos.y;
    dz = hz - quad_pose_local->pos.z;

    /* Quad is strictly gravity-upright (+Y up, right = quad_right) matching VR_DrawStationaryMenuInEye */
    x_local = dx * quad_right.x + dy * quad_right.y + dz * quad_right.z;
    u = 0.5f + x_local / width_m;
    v = 0.5f - dy / height_m;

    if (out_dist_m) *out_dist_m = (float)t;
    if (out_hit_xr) {
        out_hit_xr->x = hx;
        out_hit_xr->y = hy;
        out_hit_xr->z = hz;
    }

    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
        return 0;

    if (out_u) *out_u = u;
    if (out_v) *out_v = v;
    return 1;
}

void KP_VR_ComputeConvergedAimAngles(const float eye_org[3],
                                     const float hand_org[3],
                                     const float hand_fwd[3],
                                     const float target_pt[3],
                                     const float fallback_angles[3],
                                     float out_angles[3])
{
    double dx, dy, dz, len, proj, horiz;
    (void)hand_org;

    if (!out_angles)
        return;

    if (!eye_org || !hand_fwd || !target_pt) {
        if (fallback_angles) {
            out_angles[0] = fallback_angles[0];
            out_angles[1] = fallback_angles[1];
            out_angles[2] = 0.0f;
        }
        return;
    }

    dx = (double)target_pt[0] - (double)eye_org[0];
    dy = (double)target_pt[1] - (double)eye_org[1];
    dz = (double)target_pt[2] - (double)eye_org[2];
    len = sqrt(dx * dx + dy * dy + dz * dz);
    proj = dx * hand_fwd[0] + dy * hand_fwd[1] + dz * hand_fwd[2];

    if (len < 32.0 || proj < 24.0) {
        if (fallback_angles) {
            out_angles[0] = fallback_angles[0];
            out_angles[1] = fallback_angles[1];
            out_angles[2] = 0.0f;
        }
        return;
    }

    horiz = sqrt(dx * dx + dy * dy);
    out_angles[0] = (float)(atan2(-dz, horiz) * KP_VR_RAD2DEG);
    if (out_angles[0] > 89.0f)  out_angles[0] = 89.0f;
    if (out_angles[0] < -89.0f) out_angles[0] = -89.0f;
    if (horiz > 1e-4)
        out_angles[1] = (float)(atan2(dy, dx) * KP_VR_RAD2DEG);
    else
        out_angles[1] = fallback_angles ? fallback_angles[1] : 0.0f;
    out_angles[2] = 0.0f;
}

void KP_VR_ComputeHandGunOrigin(const float hand_org[3],
                                const float hand_fwd[3],
                                const float hand_right[3],
                                const float hand_up[3],
                                int left_handed,
                                float out_gun_org[3])
{
    /* Kingpin's v_*.mdx view weapons have their origin at the player eye, with the handle/grip
     * roughly 9u forward, 4.5u right (or -4.5u mirrored left), and 6.5u down from origin.
     * Shifting gun.origin back by (-9u fwd, -4.5u right, +6.5u up) seats the grip right in the hand. */
    float side = left_handed ? 4.5f : -4.5f;
    int i;

    if (!hand_org || !hand_fwd || !hand_right || !hand_up || !out_gun_org)
        return;

    for (i = 0; i < 3; i++) {
        out_gun_org[i] = hand_org[i]
                       - 9.0f * hand_fwd[i]
                       + side * hand_right[i]
                       + 6.5f * hand_up[i];
    }
}

/* ---- Minimal OpenXR runtime manifest JSON parser ---- */

static const char *kp_vr_find_json_string(const char *json, const char *key,
                                          char *out, size_t out_cap)
{
    char needle[128];
    const char *p = json;
    size_t klen;

    if (!json || !key || !out || out_cap == 0)
        return NULL;
    out[0] = '\0';
    klen = strlen(key);
    if (klen + 3 >= sizeof(needle))
        return NULL;
    needle[0] = '"';
    memcpy(needle + 1, key, klen);
    needle[klen + 1] = '"';
    needle[klen + 2] = '\0';

    while ((p = strstr(p, needle)) != NULL) {
        const char *q = p + klen + 2;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q != ':') {
            p += klen + 2;
            continue;
        }
        q++;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q != '"') {
            p += klen + 2;
            continue;
        }
        q++;
        {
            size_t len = 0;
            while (*q && *q != '"') {
                char c = *q++;
                if (c == '\\' && *q) {
                    char esc = *q++;
                    if (esc == '\\' || esc == '"' || esc == '/')
                        c = esc;
                    else if (esc == 't')
                        c = '\t';
                    else if (esc == 'n')
                        c = '\n';
                    else
                        c = esc;
                }
                if (len + 1 < out_cap)
                    out[len++] = c;
            }
            out[len] = '\0';
            if (*q == '"')
                return out;
        }
        return NULL;
    }
    return NULL;
}

static int kp_vr_is_abs_path(const char *path)
{
    if (!path || !path[0])
        return 0;
    if (path[0] == '\\' || path[0] == '/')
        return 1;
    if (isalpha((unsigned char)path[0]) && path[1] == ':')
        return 1;
    return 0;
}

int KP_VR_ParseRuntimeJson(const char *json_text, const char *json_path,
                           char *out_lib_path, size_t out_lib_cap,
                           char *out_runtime_name, size_t out_name_cap)
{
    char raw_lib[512];
    const char *runtime_obj;

    if (out_lib_path && out_lib_cap > 0)
        out_lib_path[0] = '\0';
    if (out_runtime_name && out_name_cap > 0)
        out_runtime_name[0] = '\0';
    if (!json_text || !out_lib_path || out_lib_cap == 0)
        return 0;

    runtime_obj = strstr(json_text, "\"runtime\"");
    if (!runtime_obj)
        runtime_obj = json_text;

    if (!kp_vr_find_json_string(runtime_obj, "library_path", raw_lib, sizeof(raw_lib)) || !raw_lib[0])
        return 0;

    if (out_runtime_name && out_name_cap > 0)
        kp_vr_find_json_string(runtime_obj, "name", out_runtime_name, out_name_cap);

    if (kp_vr_is_abs_path(raw_lib) || !json_path || !json_path[0]) {
        snprintf(out_lib_path, out_lib_cap, "%s", raw_lib);
        return 1;
    }

    /* Resolve relative to json_path's parent directory */
    {
        const char *slash1 = strrchr(json_path, '\\');
        const char *slash2 = strrchr(json_path, '/');
        const char *sep = slash1 > slash2 ? slash1 : slash2;
        if (!sep) {
            snprintf(out_lib_path, out_lib_cap, "%s", raw_lib);
        } else {
            size_t dir_len = (size_t)(sep - json_path);
            char join = (*sep == '/') ? '/' : '\\';
            if (dir_len + 1 + strlen(raw_lib) + 1 > out_lib_cap)
                return 0;
            memcpy(out_lib_path, json_path, dir_len);
            out_lib_path[dir_len] = join;
            strcpy(out_lib_path + dir_len + 1, raw_lib);
        }
    }
    return 1;
}

static const char *kp_vr_stristr(const char *hay, const char *needle)
{
    size_t nlen;
    if (!hay || !needle || !needle[0])
        return NULL;
    nlen = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nlen && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen)
            return hay;
    }
    return NULL;
}

int KP_VR_DeriveWin32RuntimeJson(const char *win64_json_path,
                                 char *out_win32_path, size_t out_cap)
{
    static const struct { const char *from; const char *to; } kSubs[] = {
        { "steamxr_win64.json", "steamxr_win32.json" },
        { "_win64.json",        "_win32.json" },
        { "_x64.json",          "_x86.json" },
        { "-x64.json",          "-x86.json" },
        { "_64.json",           "_32.json" },
        { "-64.json",           "-32.json" }
    };
    size_t i;

    if (!win64_json_path || !out_win32_path || out_cap == 0)
        return 0;
    out_win32_path[0] = '\0';

    for (i = 0; i < sizeof(kSubs) / sizeof(kSubs[0]); i++) {
        const char *hit = kp_vr_stristr(win64_json_path, kSubs[i].from);
        if (hit) {
            size_t prefix_len = (size_t)(hit - win64_json_path);
            size_t from_len = strlen(kSubs[i].from);
            size_t to_len = strlen(kSubs[i].to);
            const char *tail = hit + from_len;
            size_t tail_len = strlen(tail);
            if (prefix_len + to_len + tail_len + 1 > out_cap)
                return 0;
            memcpy(out_win32_path, win64_json_path, prefix_len);
            memcpy(out_win32_path + prefix_len, kSubs[i].to, to_len);
            memcpy(out_win32_path + prefix_len + to_len, tail, tail_len + 1);
            return 1;
        }
    }
    return 0;
}
