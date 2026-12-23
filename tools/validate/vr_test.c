/*
 * vr_test.c: Offline unit tests for KPX OpenXR VR coordinate conversion, recentering,
 * asymmetric lens frustum planes, horizon HUD quad placement, and 32-bit OpenXR
 * runtime manifest parsing & win64->win32 sibling derivation.
 */
#include "kp_vr_math.h"
#include "kp_vr_xr.h"
#include "kp_vr_api.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        g_failures++; \
    } \
} while (0)

#define CHECK_NEAR(a, b, eps, msg) do { \
    double _da = (double)(a), _db = (double)(b); \
    if (isnan(_da) || isnan(_db) || fabs(_da - _db) > (eps)) { \
        fprintf(stderr, "FAIL: %s (got %.6f, expected %.6f, line %d)\n", (msg), _da, _db, __LINE__); \
        g_failures++; \
    } \
} while (0)

static kp_vr_quat_t quat_axis_angle(float ax, float ay, float az, float deg)
{
    double rad = (double)deg * (M_PI / 180.0) * 0.5;
    double s = sin(rad);
    double c = cos(rad);
    double len = sqrt((double)ax * ax + (double)ay * ay + (double)az * az);
    kp_vr_quat_t q;
    q.x = (float)(ax / len * s);
    q.y = (float)(ay / len * s);
    q.z = (float)(az / len * s);
    q.w = (float)c;
    return q;
}

static kp_vr_quat_t quat_mul(kp_vr_quat_t a, kp_vr_quat_t b)
{
    kp_vr_quat_t r;
    r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    r.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    r.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    r.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return r;
}

/* Exact copy of Quake2/Kingpin AngleVectors to verify round-trip */
static void kp_angle_vectors(const float angles[3], float fwd[3], float right[3], float up[3])
{
    double p = angles[0] * (M_PI / 180.0);
    double y = angles[1] * (M_PI / 180.0);
    double r = angles[2] * (M_PI / 180.0);
    double sp = sin(p), cp = cos(p);
    double sy = sin(y), cy = cos(y);
    double sr = sin(r), cr = cos(r);

    if (fwd) {
        fwd[0] = (float)(cp * cy);
        fwd[1] = (float)(cp * sy);
        fwd[2] = (float)(-sp);
    }
    if (right) {
        right[0] = (float)(-sr * sp * cy + cr * sy);
        right[1] = (float)(-sr * sp * sy - cr * cy);
        right[2] = (float)(-sr * cp);
    }
    if (up) {
        up[0] = (float)(cr * sp * cy + sr * sy);
        up[1] = (float)(cr * sp * sy - sr * cy);
        up[2] = (float)(cr * cp);
    }
}

static void test_abi_sizes(void)
{
    CHECK(sizeof(XrInstance) == 8, "XrInstance 8 bytes");
    CHECK(sizeof(XrSession) == 8, "XrSession 8 bytes");
    CHECK(sizeof(XrSpace) == 8, "XrSpace 8 bytes");
    CHECK(sizeof(XrSwapchain) == 8, "XrSwapchain 8 bytes");
    CHECK(sizeof(XrPosef) == 28, "XrPosef 28 bytes");
    CHECK(sizeof(XrFovf) == 16, "XrFovf 16 bytes");
    CHECK(sizeof(XrAction) == 8, "XrAction 8 bytes");
    CHECK(sizeof(XrActionSet) == 8, "XrActionSet 8 bytes");
    CHECK(sizeof(XrPath) == 8, "XrPath 8 bytes");
    CHECK(sizeof(XrActionSuggestedBinding) == 16, "XrActionSuggestedBinding 16 bytes");
    CHECK(sizeof(XrActionStateBoolean) == 32, "XrActionStateBoolean 32 bytes");
    CHECK(sizeof(XrActionStateFloat) == 32, "XrActionStateFloat 32 bytes");
    CHECK(sizeof(XrActionStateVector2f) == 40, "XrActionStateVector2f 40 bytes");
    CHECK(sizeof(XrHapticVibration) == 24, "XrHapticVibration 24 bytes");
    CHECK(sizeof(XrHapticActionInfo) == 24, "XrHapticActionInfo 24 bytes");
    CHECK(KP_VR_API_VERSION == 5, "KP_VR_API_VERSION == 5");
    CHECK(sizeof(kp_vr_hand_state_t) >= 88, "kp_vr_hand_state_t includes trackpad fields");
    CHECK(sizeof(XrEventDataReferenceSpaceChangePending) >= 64, "XrEventDataReferenceSpaceChangePending ABI size");
    CHECK(XR_MAKE_VERSION(1, 0, 34) == ((1ULL << 48) | 34ULL), "XR_MAKE_VERSION bit layout");
}

static void test_pos_mapping(void)
{
    kp_vr_vec3_t fwd_xr = { 0.0f, 0.0f, -1.0f };
    kp_vr_vec3_t right_xr = { 1.0f, 0.0f, 0.0f };
    kp_vr_vec3_t up_xr = { 0.0f, 1.0f, 0.0f };
    kp_vr_vec3_t kf = KP_VR_PosXrToKp(fwd_xr, 32.0f);
    kp_vr_vec3_t kr = KP_VR_PosXrToKp(right_xr, 32.0f);
    kp_vr_vec3_t ku = KP_VR_PosXrToKp(up_xr, 32.0f);

    CHECK_NEAR(kf.x, 32.0, 1e-5, "XR -Z -> KP +X");
    CHECK_NEAR(kf.y,  0.0, 1e-5, "XR -Z -> KP y=0");
    CHECK_NEAR(kf.z,  0.0, 1e-5, "XR -Z -> KP z=0");

    CHECK_NEAR(kr.x,   0.0, 1e-5, "XR +X -> KP x=0");
    CHECK_NEAR(kr.y, -32.0, 1e-5, "XR +X -> KP -Y (right)");
    CHECK_NEAR(kr.z,   0.0, 1e-5, "XR +X -> KP z=0");

    CHECK_NEAR(ku.x,  0.0, 1e-5, "XR +Y -> KP x=0");
    CHECK_NEAR(ku.y,  0.0, 1e-5, "XR +Y -> KP y=0");
    CHECK_NEAR(ku.z, 32.0, 1e-5, "XR +Y -> KP +Z (up)");
}

static void test_orientations(void)
{
    float fwd[3], right[3], up[3], ang[3];
    float rf[3], rr[3], ru[3];
    kp_vr_quat_t q;

    /* Identity */
    q.x = 0; q.y = 0; q.z = 0; q.w = 1;
    KP_VR_QuatXrToKpBasisAndAngles(q, 0.0f, fwd, right, up, ang);
    CHECK_NEAR(ang[0], 0.0, 1e-4, "identity pitch");
    CHECK_NEAR(ang[1], 0.0, 1e-4, "identity yaw");
    CHECK_NEAR(ang[2], 0.0, 1e-4, "identity roll");

    /* Turn 90 deg left in XR (+90 around +Y_xr) */
    q = quat_axis_angle(0, 1, 0, 90.0f);
    KP_VR_QuatXrToKpBasisAndAngles(q, 0.0f, fwd, right, up, ang);
    CHECK_NEAR(ang[0],  0.0, 1e-4, "left90 pitch");
    CHECK_NEAR(ang[1], 90.0, 1e-4, "left90 yaw");
    CHECK_NEAR(ang[2],  0.0, 1e-4, "left90 roll");
    CHECK_NEAR(fwd[1],  1.0, 1e-4, "left90 fwd=+Y");

    /* Look 45 deg UP in XR (+45 around +X_xr) -> KP pitch = -45 */
    q = quat_axis_angle(1, 0, 0, 45.0f);
    KP_VR_QuatXrToKpBasisAndAngles(q, 0.0f, fwd, right, up, ang);
    CHECK_NEAR(ang[0], -45.0, 1e-4, "look up 45 -> KP pitch -45");
    CHECK_NEAR(ang[1],   0.0, 1e-4, "look up 45 yaw");
    CHECK_NEAR(ang[2],   0.0, 1e-4, "look up 45 roll");

    /* Tilt right ear down 30 deg (-30 around +Z_xr) -> KP roll = +30 */
    q = quat_axis_angle(0, 0, 1, -30.0f);
    KP_VR_QuatXrToKpBasisAndAngles(q, 0.0f, fwd, right, up, ang);
    CHECK_NEAR(ang[0],  0.0, 1e-4, "roll30 pitch");
    CHECK_NEAR(ang[1],  0.0, 1e-4, "roll30 yaw");
    CHECK_NEAR(ang[2], 30.0, 1e-4, "roll30 -> KP roll +30");
    CHECK(right[2] < -0.49f, "roll30 right drops down");

    /* Compound arbitrary rotation + body yaw: verify AngleVectors round-trip matches basis exactly */
    q = quat_mul(quat_axis_angle(0, 1, 0, -37.5f),
                 quat_mul(quat_axis_angle(1, 0, 0, 22.0f),
                          quat_axis_angle(0, 0, 1, 18.0f)));
    KP_VR_QuatXrToKpBasisAndAngles(q, 125.0f, fwd, right, up, ang);
    kp_angle_vectors(ang, rf, rr, ru);
    CHECK_NEAR(fwd[0], rf[0], 1e-4, "compound fwd.x");
    CHECK_NEAR(fwd[1], rf[1], 1e-4, "compound fwd.y");
    CHECK_NEAR(fwd[2], rf[2], 1e-4, "compound fwd.z");
    CHECK_NEAR(right[0], rr[0], 1e-4, "compound right.x");
    CHECK_NEAR(right[1], rr[1], 1e-4, "compound right.y");
    CHECK_NEAR(right[2], rr[2], 1e-4, "compound right.z");
    CHECK_NEAR(up[0], ru[0], 1e-4, "compound up.x");
    CHECK_NEAR(up[1], ru[1], 1e-4, "compound up.y");
    CHECK_NEAR(up[2], ru[2], 1e-4, "compound up.z");

    /* Gimbal lock: looking straight up (+90 around +X_xr -> KP pitch -90) */
    q = quat_axis_angle(1, 0, 0, 90.0f);
    KP_VR_QuatXrToKpBasisAndAngles(q, 42.0f, fwd, right, up, ang);
    CHECK_NEAR(ang[0], -90.0, 1e-3, "straight up pitch");
    CHECK_NEAR(ang[1],  42.0, 1e-3, "straight up yaw preserved");
    CHECK_NEAR(ang[2],   0.0, 1e-3, "straight up roll 0");
}

static void test_recenter_and_ipd(void)
{
    /* Simulate 1 base station rotated 35 deg off desk forward */
    kp_vr_pose_xr_t seated;
    kp_vr_recenter_t rc;
    float off[3], ang[3];
    double rad35 = 35.0 * (M_PI / 180.0);

    seated.ori = quat_axis_angle(0, 1, 0, 35.0f);
    seated.pos.x = 0.4f;
    seated.pos.y = 1.2f;
    seated.pos.z = -0.3f;

    memset(&rc, 0, sizeof(rc));
    KP_VR_CaptureRecenter(&rc, &seated);
    CHECK(rc.valid == 1, "recenter valid");
    CHECK_NEAR(rc.ref_yaw_deg, 35.0, 1e-3, "captured ref yaw 35 deg");

    /* At recentered pose, body_yaw = 0 -> zero offset, zero angles */
    KP_VR_TransformPoseToKp(&seated, &rc, 0.0f, 32.0f, off, ang, NULL, NULL, NULL);
    CHECK_NEAR(off[0], 0.0, 1e-4, "recentered off.x");
    CHECK_NEAR(off[1], 0.0, 1e-4, "recentered off.y");
    CHECK_NEAR(off[2], 0.0, 1e-4, "recentered off.z");
    CHECK_NEAR(ang[1], 0.0, 1e-4, "recentered yaw 0");

    /* Lean 0.5m forward along desk forward = (-sin35, 0, -cos35) in XR */
    {
        kp_vr_pose_xr_t leaned = seated;
        leaned.pos.x += (float)(-sin(rad35) * 0.5);
        leaned.pos.z += (float)(-cos(rad35) * 0.5);
        KP_VR_TransformPoseToKp(&leaned, &rc, 0.0f, 32.0f, off, ang, NULL, NULL, NULL);
        CHECK_NEAR(off[0], 16.0, 1e-3, "lean forward -> pure KP +X (16u)");
        CHECK_NEAR(off[1],  0.0, 1e-3, "lean forward -> KP Y=0");
        CHECK_NEAR(off[2],  0.0, 1e-3, "lean forward -> KP Z=0");
    }

    /* Stereo IPD 64mm along desk right (+cos35, 0, -sin35) with body_yaw = 90 deg (facing KP +Y) */
    {
        kp_vr_pose_xr_t left_eye = seated, right_eye = seated;
        float loff[3], roff[3];
        left_eye.pos.x  -= (float)(cos(rad35) * 0.032);
        left_eye.pos.z  -= (float)(-sin(rad35) * 0.032);
        right_eye.pos.x += (float)(cos(rad35) * 0.032);
        right_eye.pos.z += (float)(-sin(rad35) * 0.032);

        KP_VR_TransformPoseToKp(&left_eye,  &rc, 90.0f, 32.0f, loff, NULL, NULL, NULL, NULL);
        KP_VR_TransformPoseToKp(&right_eye, &rc, 90.0f, 32.0f, roff, NULL, NULL, NULL, NULL);
        /* Facing +Y (yaw 90), right is +X, so right_eye.x - left_eye.x == +0.064 * 32 = +2.048 */
        CHECK_NEAR(roff[0] - loff[0], 2.048, 1e-3, "stereo IPD along +X when body_yaw=90");
        CHECK_NEAR(roff[1] - loff[1], 0.0,   1e-3, "stereo IPD zero along forward +Y");
        CHECK_NEAR(roff[2] - loff[2], 0.0,   1e-3, "stereo IPD zero along up +Z");
    }
}

static float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void test_asymmetric_frustum(void)
{
    /* Realistic Valve Index left-eye asymmetric FOV (wider outward on left) */
    kp_vr_fov_t fov = { -0.95f, 0.78f, 0.92f, -0.96f };
    double xmin, xmax, ymin, ymax;
    float vpn[3] = { 1, 0, 0 };
    float vright[3] = { 0, -1, 0 };
    float vup[3] = { 0, 0, 1 };
    float normals[4][3];
    int i;

    KP_VR_FovToFrustumBounds(&fov, 4.0, &xmin, &xmax, &ymin, &ymax);
    CHECK(xmin < 0.0 && xmax > 0.0 && fabs(xmin) > fabs(xmax), "asymmetric horizontal bounds");
    CHECK(ymin < 0.0 && ymax > 0.0 && fabs(ymin) > fabs(ymax), "asymmetric vertical bounds");

    KP_VR_BuildAsymmetricFrustumNormals(vpn, vright, vup, &fov, normals);
    for (i = 0; i < 4; i++) {
        float len = sqrtf(dot3(normals[i], normals[i]));
        CHECK_NEAR(len, 1.0, 1e-5, "frustum normal unit length");
        CHECK(dot3(normals[i], vpn) > 0.1f, "vpn inside frustum plane");
    }

    /* Check rays just inside vs just outside each asymmetric edge */
    {
        float ray_in[3], ray_out[3];
        /* Left edge (angle_left = -0.95): s = tan(-0.95 + 0.01) inside, tan(-0.95 - 0.01) outside */
        float s_in = tanf(fov.angle_left + 0.01f), s_out = tanf(fov.angle_left - 0.01f);
        ray_in[0] = 1; ray_in[1] = -s_in; ray_in[2] = 0;
        ray_out[0] = 1; ray_out[1] = -s_out; ray_out[2] = 0;
        CHECK(dot3(normals[0], ray_in) > 0.0f, "left edge ray inside");
        CHECK(dot3(normals[0], ray_out) < 0.0f, "left edge ray outside");

        /* Right edge */
        s_in = tanf(fov.angle_right - 0.01f); s_out = tanf(fov.angle_right + 0.01f);
        ray_in[0] = 1; ray_in[1] = -s_in; ray_in[2] = 0;
        ray_out[0] = 1; ray_out[1] = -s_out; ray_out[2] = 0;
        CHECK(dot3(normals[1], ray_in) > 0.0f, "right edge ray inside");
        CHECK(dot3(normals[1], ray_out) < 0.0f, "right edge ray outside");

        /* Bottom edge */
        s_in = tanf(fov.angle_down + 0.01f); s_out = tanf(fov.angle_down - 0.01f);
        ray_in[0] = 1; ray_in[1] = 0; ray_in[2] = s_in;
        ray_out[0] = 1; ray_out[1] = 0; ray_out[2] = s_out;
        CHECK(dot3(normals[2], ray_in) > 0.0f, "bottom edge ray inside");
        CHECK(dot3(normals[2], ray_out) < 0.0f, "bottom edge ray outside");

        /* Top edge */
        s_in = tanf(fov.angle_up - 0.01f); s_out = tanf(fov.angle_up + 0.01f);
        ray_in[0] = 1; ray_in[1] = 0; ray_in[2] = s_in;
        ray_out[0] = 1; ray_out[1] = 0; ray_out[2] = s_out;
        CHECK(dot3(normals[3], ray_in) > 0.0f, "top edge ray inside");
        CHECK(dot3(normals[3], ray_out) < 0.0f, "top edge ray outside");
    }
}

static void test_hud_quad_pose(void)
{
    kp_vr_pose_xr_t hmd, quad;
    /* Looking 90 deg left (+Y_xr) AND pitched 30 deg up (+X_xr) */
    hmd.ori = quat_mul(quat_axis_angle(0, 1, 0, 90.0f), quat_axis_angle(1, 0, 0, 30.0f));
    hmd.pos.x = 1.0f; hmd.pos.y = 1.5f; hmd.pos.z = 2.0f;

    quad = KP_VR_BuildHudQuadPoseLocal(&hmd, 2.2f);
    /* Horizon-level straight along -X_xr at distance 2.2m */
    CHECK_NEAR(quad.pos.x, 1.0 - 2.2, 1e-4, "quad placed 2.2m along -X_xr");
    CHECK_NEAR(quad.pos.y, 1.5,       1e-4, "quad stays level at eye Y");
    CHECK_NEAR(quad.pos.z, 2.0,       1e-4, "quad Z unchanged");
    CHECK_NEAR(quad.ori.x, 0.0,       1e-4, "quad zero pitch");
    CHECK_NEAR(quad.ori.z, 0.0,       1e-4, "quad zero roll");

    /* Even when HMD is heavily tilted/rolled (35 deg ear-to-shoulder + 20 deg down),
     * stationary menu quad stays strictly gravity-upright (zero roll, zero pitch). */
    hmd.ori = quat_mul(quat_axis_angle(0, 1, 0, -45.0f),
                       quat_mul(quat_axis_angle(1, 0, 0, -20.0f),
                                quat_axis_angle(0, 0, 1, 35.0f)));
    quad = KP_VR_BuildHudQuadPoseLocal(&hmd, 2.2f);
    CHECK_NEAR(quad.ori.x, 0.0, 1e-4, "rolled HMD -> stationary quad zero pitch");
    CHECK_NEAR(quad.ori.z, 0.0, 1e-4, "rolled HMD -> stationary quad zero roll");
    CHECK_NEAR(quad.pos.y, hmd.pos.y, 1e-4, "rolled HMD -> stationary quad level Y");
}

static void test_runtime_manifest(void)
{
    const char *steam_json =
        "{\n"
        "\t\"file_format_version\" : \"1.0.0\",\n"
        "\t\"runtime\" : {\n"
        "\t\t\"library_path\" : \"bin\\\\vrclient.dll\",\n"
        "\t\t\"name\": \"SteamVR\",\n"
        "\t\t\"VALVE_runtime_is_steamvr\" : true\n"
        "\t}\n"
        "}\n";
    char lib[260], name[128], w32[260];

    CHECK(KP_VR_DeriveWin32RuntimeJson(
        "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json",
        w32, sizeof(w32)) == 1, "derive steamxr_win32.json");
    CHECK(strcmp(w32, "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win32.json") == 0,
          "steamxr_win32.json exact path");

    CHECK(KP_VR_ParseRuntimeJson(steam_json, w32, lib, sizeof(lib), name, sizeof(name)) == 1,
          "parse SteamVR manifest");
    CHECK(strcmp(lib, "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\bin\\vrclient.dll") == 0,
          "resolved relative bin\\vrclient.dll");
    CHECK(strcmp(name, "SteamVR") == 0, "extracted runtime name");

    /* Absolute library_path */
    {
        const char *abs_json = "{ \"runtime\": { \"library_path\": \"D:\\\\XR\\\\my_runtime32.dll\" } }";
        CHECK(KP_VR_ParseRuntimeJson(abs_json, "C:\\ignored\\rt.json", lib, sizeof(lib), name, sizeof(name)) == 1,
              "parse absolute library_path");
        CHECK(strcmp(lib, "D:\\XR\\my_runtime32.dll") == 0, "preserved absolute library_path");
    }

    /* Missing library_path fails cleanly */
    CHECK(KP_VR_ParseRuntimeJson("{ \"runtime\": { \"name\": \"Empty\" } }", "C:\\a\\b.json",
                                 lib, sizeof(lib), name, sizeof(name)) == 0,
          "reject missing library_path");
}

static void test_cutscene_base_angles(void)
{
    /* Cutscene camera pitched DOWN 35 deg, yawed 140 deg, rolled 5 deg */
    float base_ang[3] = { 35.0f, 140.0f, 5.0f };
    kp_vr_pose_xr_t hmd;
    kp_vr_recenter_t rc;
    float off[3], ang[3], fwd[3], right[3], up[3];
    float ef[3], er[3], eu[3];

    /* Seated user facing 42 deg off base station */
    hmd.ori = quat_axis_angle(0, 1, 0, 42.0f);
    hmd.pos.x = 0.2f; hmd.pos.y = 1.1f; hmd.pos.z = -0.1f;
    memset(&rc, 0, sizeof(rc));
    KP_VR_CaptureRecenter(&rc, &hmd);

    /* Centered head -> exact cutscene (pitch=35, yaw=140, roll=5) */
    KP_VR_TransformPoseWithBaseAngles(&hmd, &rc, base_ang, 32.0f, off, ang, fwd, right, up);
    CHECK_NEAR(off[0], 0.0, 1e-4, "cutscene centered off.x");
    CHECK_NEAR(off[1], 0.0, 1e-4, "cutscene centered off.y");
    CHECK_NEAR(off[2], 0.0, 1e-4, "cutscene centered off.z");
    CHECK_NEAR(ang[0], 35.0, 1e-3, "cutscene centered pitch=35");
    CHECK_NEAR(ang[1], 140.0, 1e-3, "cutscene centered yaw=140");
    CHECK_NEAR(ang[2], 5.0, 1e-3, "cutscene centered roll=5");

    kp_angle_vectors(base_ang, ef, er, eu);
    CHECK_NEAR(fwd[0], ef[0], 1e-4, "cutscene fwd.x exact");
    CHECK_NEAR(fwd[1], ef[1], 1e-4, "cutscene fwd.y exact");
    CHECK_NEAR(fwd[2], ef[2], 1e-4, "cutscene fwd.z exact");

    /* Right eye (+0.032m along seated right) maps along cutscene camera's exact right vector */
    {
        kp_vr_pose_xr_t reye = hmd;
        double rad42 = 42.0 * (M_PI / 180.0);
        reye.pos.x += (float)(cos(rad42) * 0.032);
        reye.pos.z += (float)(-sin(rad42) * 0.032);
        KP_VR_TransformPoseWithBaseAngles(&reye, &rc, base_ang, 32.0f, off, NULL, NULL, NULL, NULL);
        CHECK_NEAR(off[0], er[0] * 1.024f, 1e-3, "cutscene right-eye IPD along cam right.x");
        CHECK_NEAR(off[1], er[1] * 1.024f, 1e-3, "cutscene right-eye IPD along cam right.y");
        CHECK_NEAR(off[2], er[2] * 1.024f, 1e-3, "cutscene right-eye IPD along cam right.z");
    }
}

static void test_radial_deadzone(void)
{
    float ox, oy;

    KP_VR_ApplyRadialDeadzone(0.10f, -0.10f, 0.20f, &ox, &oy);
    CHECK_NEAR(ox, 0.0, 1e-5, "inside deadzone -> x=0");
    CHECK_NEAR(oy, 0.0, 1e-5, "inside deadzone -> y=0");

    KP_VR_ApplyRadialDeadzone(0.60f, 0.0f, 0.20f, &ox, &oy);
    CHECK_NEAR(ox, 0.50, 1e-5, "halfway outside 0.2 deadzone -> 0.5");
    CHECK_NEAR(oy, 0.00, 1e-5, "axis-aligned y=0");

    /* Corner (1,1) clamped to unit circle radius 1.0 */
    KP_VR_ApplyRadialDeadzone(1.0f, 1.0f, 0.20f, &ox, &oy);
    CHECK_NEAR(sqrt((double)ox * ox + (double)oy * oy), 1.0, 1e-5, "diagonal clamped to unit disc");
    CHECK_NEAR(ox, oy, 1e-5, "diagonal x == y");
}

static void test_move_projection_to_aim_yaw(void)
{
    float cf, cs;

    /* Same yaw: stick forward stays forward, right stays right */
    KP_VR_ProjectMoveToAimYaw(1.0f, 0.0f, 45.0f, 45.0f, &cf, &cs);
    CHECK_NEAR(cf, 1.0, 1e-5, "aligned fwd=1");
    CHECK_NEAR(cs, 0.0, 1e-5, "aligned side=0");

    /* Aim straight +X (0), walk +Y (move_yaw = +90): stick fwd -> left strafe (side = -1) */
    KP_VR_ProjectMoveToAimYaw(1.0f, 0.0f, 90.0f, 0.0f, &cf, &cs);
    CHECK_NEAR(cf,  0.0, 1e-5, "move+90 aim0 -> cmd_fwd=0");
    CHECK_NEAR(cs, -1.0, 1e-5, "move+90 aim0 -> cmd_side=-1 (left)");

    /* Aim straight +X (0), walk -Y (move_yaw = -90): stick fwd -> right strafe (side = +1) */
    KP_VR_ProjectMoveToAimYaw(1.0f, 0.0f, -90.0f, 0.0f, &cf, &cs);
    CHECK_NEAR(cf, 0.0, 1e-5, "move-90 aim0 -> cmd_fwd=0");
    CHECK_NEAR(cs, 1.0, 1e-5, "move-90 aim0 -> cmd_side=+1 (right)");

    /* Arbitrary oblique angle: verify reconstructed world velocity matches desired world velocity */
    {
        double my = 123.0 * (M_PI / 180.0);
        double ay = -41.0 * (M_PI / 180.0);
        float sf = 0.7f, sr = -0.4f;
        double want_wx = sf * cos(my) + sr * sin(my);
        double want_wy = sf * sin(my) - sr * cos(my);
        double got_wx, got_wy;

        KP_VR_ProjectMoveToAimYaw(sf, sr, 123.0f, -41.0f, &cf, &cs);
        got_wx = cf * cos(ay) + cs * sin(ay);
        got_wy = cf * sin(ay) - cs * cos(ay);
        CHECK_NEAR(got_wx, want_wx, 1e-5, "oblique world vel X preserved");
        CHECK_NEAR(got_wy, want_wy, 1e-5, "oblique world vel Y preserved");
    }
}

static void test_menu_ray_quad_intersection(void)
{
    kp_vr_pose_xr_t hmd, quad, ray;
    kp_vr_vec3_t hit;
    float u = -1.0f, v = -1.0f, dist = 0.0f;
    float qw = 2.0f, qh = 1.0f;

    /* Quad centered at (0, 1.5, -2.0) facing +Z_xr (user at origin looking -Z_xr) */
    hmd.ori = quat_axis_angle(0, 1, 0, 0.0f);
    hmd.pos.x = 0.0f; hmd.pos.y = 1.5f; hmd.pos.z = 0.0f;
    quad = KP_VR_BuildHudQuadPoseLocal(&hmd, 2.0f);

    /* Ray from origin straight along -Z hits exact center (0.5, 0.5) at dist=2.0m */
    ray = hmd;
    CHECK(KP_VR_IntersectRayQuadLocal(&ray, &quad, qw, qh, &u, &v, &dist, &hit) == 1, "center ray hits quad");
    CHECK_NEAR(u, 0.5, 1e-4, "center hit u=0.5");
    CHECK_NEAR(v, 0.5, 1e-4, "center hit v=0.5");
    CHECK_NEAR(dist, 2.0, 1e-4, "center hit dist=2.0m");
    CHECK_NEAR(hit.z, -2.0, 1e-4, "center hit z=-2.0m");

    /* Ray shifted to top-left quadrant (-0.5m X, +0.25m Y) -> u=0.25, v=0.25 */
    ray.pos.x = -0.5f; ray.pos.y = 1.75f; ray.pos.z = 0.0f;
    CHECK(KP_VR_IntersectRayQuadLocal(&ray, &quad, qw, qh, &u, &v, &dist, &hit) == 1, "top-left ray hits quad");
    CHECK_NEAR(u, 0.25, 1e-4, "top-left hit u=0.25");
    CHECK_NEAR(v, 0.25, 1e-4, "top-left hit v=0.25");

    /* Ray outside quad bounds (x = +1.5m > hw=1.0m) -> miss */
    ray.pos.x = 1.5f; ray.pos.y = 1.5f; ray.pos.z = 0.0f;
    CHECK(KP_VR_IntersectRayQuadLocal(&ray, &quad, qw, qh, &u, &v, &dist, &hit) == 0, "outside right edge misses");

    /* Ray pointing away from quad (yawed 180 deg) -> miss */
    ray = hmd;
    ray.ori = quat_axis_angle(0, 1, 0, 180.0f);
    CHECK(KP_VR_IntersectRayQuadLocal(&ray, &quad, qw, qh, &u, &v, &dist, &hit) == 0, "backward ray misses");

    /* Rotated quad (HMD facing 90 deg left -> quad along -X_xr at (-2.0, 1.5, 0)) */
    hmd.ori = quat_axis_angle(0, 1, 0, 90.0f);
    quad = KP_VR_BuildHudQuadPoseLocal(&hmd, 2.0f);
    ray = hmd;
    CHECK(KP_VR_IntersectRayQuadLocal(&ray, &quad, qw, qh, &u, &v, &dist, &hit) == 1, "rotated quad center hit");
    CHECK_NEAR(u, 0.5, 1e-4, "rotated quad u=0.5");
    CHECK_NEAR(v, 0.5, 1e-4, "rotated quad v=0.5");
    CHECK_NEAR(dist, 2.0, 1e-4, "rotated quad dist=2.0m");
}

static void test_converged_aim_and_hand_gun(void)
{
    float eye[3] = { 0.0f, 0.0f, 0.0f };
    float hand[3] = { 10.0f, -10.0f, -8.0f };
    float hand_fwd[3] = { 1.0f, 0.0f, 0.0f };
    float hand_right[3] = { 0.0f, -1.0f, 0.0f };
    float hand_up[3] = { 0.0f, 0.0f, 1.0f };
    float fallback[3] = { 0.0f, 0.0f, 0.0f };
    float target[3] = { 110.0f, -10.0f, -8.0f }; /* 100u straight ahead of right hand */
    float ang[3], cf[3];
    float gun_r[3], gun_l[3];

    KP_VR_ComputeConvergedAimAngles(eye, hand, hand_fwd, target, fallback, ang);
    /* Verify eye ray along converged ang passes straight through target */
    kp_angle_vectors(ang, cf, NULL, NULL);
    {
        double dist = sqrt(110.0 * 110.0 + 10.0 * 10.0 + 8.0 * 8.0);
        CHECK_NEAR(cf[0] * dist, target[0], 1e-3, "converged ray X hits laser dot");
        CHECK_NEAR(cf[1] * dist, target[1], 1e-3, "converged ray Y hits laser dot");
        CHECK_NEAR(cf[2] * dist, target[2], 1e-3, "converged ray Z hits laser dot");
    }

    /* Close-range target (18u ahead of eye, off-axis to right hand) still converges accurately */
    {
        float close_t[3] = { 18.0f, -6.0f, -4.0f };
        KP_VR_ComputeConvergedAimAngles(eye, hand, hand_fwd, close_t, fallback, ang);
        kp_angle_vectors(ang, cf, NULL, NULL);
        {
            double dist = sqrt(18.0 * 18.0 + 6.0 * 6.0 + 4.0 * 4.0);
            CHECK_NEAR(cf[0] * dist, close_t[0], 1e-3, "close-range converged ray X hits target");
            CHECK_NEAR(cf[1] * dist, close_t[1], 1e-3, "close-range converged ray Y hits target");
            CHECK_NEAR(cf[2] * dist, close_t[2], 1e-3, "close-range converged ray Z hits target");
        }
    }

    /* Target behind eye -> cleanly returns fallback hand angles */
    {
        float behind[3] = { -10.0f, 0.0f, 0.0f };
        float fb[3] = { -12.0f, 33.0f, 5.0f };
        KP_VR_ComputeConvergedAimAngles(eye, hand, hand_fwd, behind, fb, ang);
        CHECK_NEAR(ang[0], -12.0, 1e-4, "behind-eye fallback pitch");
        CHECK_NEAR(ang[1],  33.0, 1e-4, "behind-eye fallback yaw");
        CHECK_NEAR(ang[2],   0.0, 1e-4, "converged roll always 0");
    }

    /* Hand gun origin right vs left symmetry */
    KP_VR_ComputeHandGunOrigin(hand, hand_fwd, hand_right, hand_up, 0, gun_r);
    KP_VR_ComputeHandGunOrigin(hand, hand_fwd, hand_right, hand_up, 1, gun_l);
    CHECK_NEAR(gun_r[0], gun_l[0], 1e-5, "gun origin forward symmetric");
    CHECK_NEAR(gun_r[2], gun_l[2], 1e-5, "gun origin up symmetric");
    CHECK_NEAR((gun_r[1] - hand[1]) + (gun_l[1] - hand[1]), 0.0, 1e-5, "gun origin side mirrors across hand");
}

/* Exact R_RotateForEntity matrix columns (Rz(yaw) * Ry(pitch) * Rx(-roll)) */
static void entity_rotate_columns(const float angles[3], float col0[3], float col1[3], float col2[3])
{
    double p = angles[0] * (M_PI / 180.0);
    double y = angles[1] * (M_PI / 180.0);
    double r = -angles[2] * (M_PI / 180.0);
    double cp = cos(p), sp = sin(p);
    double cy = cos(y), sy = sin(y);
    double cr = cos(r), sr = sin(r);

    col0[0] = (float)(cy * cp);
    col0[1] = (float)(sy * cp);
    col0[2] = (float)(-sp);

    col1[0] = (float)(cy * sp * sr - sy * cr);
    col1[1] = (float)(sy * sp * sr + cy * cr);
    col1[2] = (float)(cp * sr);

    col2[0] = (float)(cy * sp * cr + sy * sr);
    col2[1] = (float)(sy * sp * cr - cy * sr);
    col2[2] = (float)(cp * cr);
}

static void test_basis_to_entity_angles(void)
{
    /* Sweep arbitrary wrist rotations (pitch, yaw, roll) and verify KP_VR_BasisToEntityAngles
     * reproduces the exact orthonormal basis when fed into R_RotateForEntity. */
    static const float cases[][4] = {
        {   0.0f,   0.0f,   0.0f,   0.0f },
        {  35.0f,  25.0f, -20.0f,  90.0f },
        { -60.0f, -40.0f,  55.0f, 180.0f },
        { 140.0f,  75.0f, -80.0f, -45.0f },
        {  20.0f, -82.0f,  30.0f,  15.0f },
        {   0.0f,  90.0f,   0.0f,  33.0f }, /* gimbal lock straight up */
        {   0.0f, -90.0f,   0.0f, -51.0f }  /* gimbal lock straight down */
    };
    int ci;
    for (ci = 0; ci < (int)(sizeof(cases) / sizeof(cases[0])); ci++) {
        kp_vr_quat_t q = quat_mul(quat_axis_angle(0, 1, 0, cases[ci][0]),
                         quat_mul(quat_axis_angle(1, 0, 0, cases[ci][1]),
                                  quat_axis_angle(0, 0, 1, cases[ci][2])));
        float fwd[3], right[3], up[3], left[3], ang[3];
        float c0[3], c1[3], c2[3];
        KP_VR_QuatXrToKpBasisAndAngles(q, cases[ci][3], fwd, right, up, NULL);
        left[0] = -right[0]; left[1] = -right[1]; left[2] = -right[2];
        KP_VR_BasisToEntityAngles(fwd, left, up, ang);
        entity_rotate_columns(ang, c0, c1, c2);
        CHECK_NEAR(c0[0], fwd[0],  1e-3, "entity basis col0.x == hand_fwd.x");
        CHECK_NEAR(c0[1], fwd[1],  1e-3, "entity basis col0.y == hand_fwd.y");
        CHECK_NEAR(c0[2], fwd[2],  1e-3, "entity basis col0.z == hand_fwd.z");
        CHECK_NEAR(c1[0], left[0], 1e-3, "entity basis col1.x == -hand_right.x");
        CHECK_NEAR(c1[1], left[1], 1e-3, "entity basis col1.y == -hand_right.y");
        CHECK_NEAR(c1[2], left[2], 1e-3, "entity basis col1.z == -hand_right.z");
        CHECK_NEAR(c2[0], up[0],   1e-3, "entity basis col2.x == hand_up.x");
        CHECK_NEAR(c2[1], up[1],   1e-3, "entity basis col2.y == hand_up.y");
        CHECK_NEAR(c2[2], up[2],   1e-3, "entity basis col2.z == hand_up.z");
    }
}

static void test_weapon_grip_profiles(void)
{
    static const char *models[] = {
        "models/weapons/v_blakjak/tris.mdx",
        "models/weapons/v_crowbar/tris.mdx",
        "models/weapons/v_colt/tris.mdx",
        "models/weapons/v_silencer/tris.mdx",
        "models/weapons/v_shotgun/tris.mdx",
        "models/weapons/v_tomgun/tris.mdx",
        "models/weapons/v_hmg/tris.mdx",
        "models/weapons/v_grenade_launcher/tris.mdx",
        "models/weapons/v_rocket_launcher/tris.mdx",
        "models/weapons/v_flamethrower/tris.mdx"
    };
    kp_vr_quat_t q = quat_mul(quat_axis_angle(0, 1, 0, 28.0f),
                     quat_mul(quat_axis_angle(1, 0, 0, -18.0f),
                              quat_axis_angle(0, 0, 1, 14.0f)));
    float hand[3] = { 12.0f, -8.0f, 30.0f };
    float fwd[3], right[3], up[3];
    int i;

    KP_VR_QuatXrToKpBasisAndAngles(q, 55.0f, fwd, right, up, NULL);

    for (i = 0; i < (int)(sizeof(models) / sizeof(models[0])); i++) {
        float grip[3], scale = 0.0f, org_r[3], org_l[3], world_grip[3];
        int k;
        KP_VR_GetWeaponGripProfile(models[i], grip, &scale);
        CHECK(scale >= 0.30f && scale <= 1.05f, "weapon VR scale in sane range");

        /* Right-handed: org_r + scale*(grip.x*fwd + grip.y*(-right) + grip.z*up) == hand */
        KP_VR_ComputeHandGunOriginForModel(models[i], hand, fwd, right, up, 0, org_r, &scale);
        for (k = 0; k < 3; k++) {
            world_grip[k] = org_r[k] + scale * (grip[0] * fwd[k] - grip[1] * right[k] + grip[2] * up[k]);
            CHECK_NEAR(world_grip[k], hand[k], 1e-4, "RH weapon grip lands exactly at hand origin");
        }

        /* Left-handed (mirrored Y): org_l + scale*(grip.x*fwd - grip.y*(-right) + grip.z*up) == hand */
        KP_VR_ComputeHandGunOriginForModel(models[i], hand, fwd, right, up, 1, org_l, &scale);
        for (k = 0; k < 3; k++) {
            world_grip[k] = org_l[k] + scale * (grip[0] * fwd[k] + grip[1] * right[k] + grip[2] * up[k]);
            CHECK_NEAR(world_grip[k], hand[k], 1e-4, "LH mirrored weapon grip lands exactly at hand origin");
        }
    }
}

static void test_trackpad_swipe(void)
{
    kp_vr_swipe_state_t st;
    int ev;
    memset(&st, 0, sizeof(st));

    /* Touch down and stay still -> no swipe */
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, -0.40f, 0.011f) == 0, "touch down no swipe");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, -0.25f, 0.011f) == 0, "small thumb jitter no swipe");

    /* Swipe UP beyond +0.34 threshold -> +1 */
    ev = KP_VR_UpdateTrackpadSwipe(&st, 1, 0.02f, 0.011f);
    CHECK(ev == 1, "swipe up emits +1");

    /* Immediate continuation within cooldown -> 0 */
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.45f, 0.011f) == 0, "cooldown suppresses immediate double trigger");

    /* Advance past cooldown (0.22s) and swipe UP again -> +1 */
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.46f, 0.25f) == 0, "cooldown expires cleanly");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.85f, 0.011f) == 1, "second swipe up emits +1");

    /* Valve Index release snap-to-zero before touch clears -> MUST NOT fire false reverse swipe */
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.85f, 0.25f) == 0, "cooldown expires while holding top");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.0f, 0.011f) == 0, "release zero-snap ignored");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 0, 0.0f, 0.011f) == 0, "release clears cleanly");

    /* Arrival zero frame before real touch coord -> MUST NOT fire false swipe */
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.0f, 0.011f) == 0, "arrival zero ignored");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.50f, 0.011f) == 0, "re-anchor on first real coord");
    CHECK(KP_VR_UpdateTrackpadSwipe(&st, 1, 0.05f, 0.011f) == -1, "swipe down emits -1");
}

static void test_melee_swing(void)
{
    kp_vr_swing_state_t st;
    kp_vr_pose_xr_t hand;
    kp_vr_vec3_t head = { 0.0f, 1.6f, 0.0f };
    int i, fired = 0;

    memset(&st, 0, sizeof(st));
    hand.ori = quat_axis_angle(0, 1, 0, 0.0f);
    hand.pos.x = 0.25f; hand.pos.y = 1.25f; hand.pos.z = -0.35f;

    /* 1. Walking/running forward at 5 m/s (head + hand move together) -> NEVER triggers */
    for (i = 0; i < 30; i++) {
        head.z -= 0.055f;
        hand.pos.z -= 0.055f;
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f))
            fired++;
    }
    CHECK(fired == 0, "running forward without arm swing does not trigger melee");

    /* 2. Slow aiming motion (0.4 m/s) -> NEVER triggers */
    for (i = 0; i < 20; i++) {
        hand.pos.x += 0.0044f;
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f))
            fired++;
    }
    CHECK(fired == 0, "slow aiming does not trigger melee");

    /* 3. Single-frame tracking glitch teleports (35cm and 15cm in 11ms) -> rejected */
    hand.pos.x += 0.35f;
    CHECK(KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f) == 0, "single-frame 35cm tracking teleport rejected");
    hand.pos.x += 0.15f;
    CHECK(KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f) == 0, "single-frame 15cm tracking glitch rejected");

    /* 4. Deliberate crisp swing across 22cm over ~8 frames (~3.0 m/s) -> triggers exactly once */
    hand.pos.x = head.x + 0.30f;
    KP_VR_UpdateMeleeSwing(&st, 0, &hand, &head, 0.011f, 2.3f); /* reset valid */
    KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f); /* seed prev */
    fired = 0;
    for (i = 0; i < 10; i++) {
        hand.pos.x -= 0.036f; /* 3.27 m/s lateral swing */
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f))
            fired++;
    }
    CHECK(fired == 1, "deliberate arm swing triggers exactly once");

    /* 5. Still swinging right after trigger (inside 0.45s cooldown) -> suppressed */
    fired = 0;
    for (i = 0; i < 10; i++) {
        hand.pos.x -= 0.036f;
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f))
            fired++;
    }
    CHECK(fired == 0, "cooldown suppresses double-fire on follow-through");

    /* 6. Come to rest past cooldown to re-arm, then swing back -> triggers again */
    for (i = 0; i < 50; i++) {
        KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f);
    }
    fired = 0;
    for (i = 0; i < 10; i++) {
        hand.pos.x += 0.036f;
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.3f))
            fired++;
    }
    /* 7. Compact seated pistol-whip swing (~1.9 m/s over ~12cm) with archived 2.2 threshold -> triggers */
    for (i = 0; i < 50; i++) {
        KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.2f);
    }
    fired = 0;
    for (i = 0; i < 8; i++) {
        hand.pos.x -= 0.021f; /* ~1.91 m/s compact seated swing */
        if (KP_VR_UpdateMeleeSwing(&st, 1, &hand, &head, 0.011f, 2.2f))
            fired++;
    }
    CHECK(fired == 1, "compact seated 1.9 m/s swing triggers cleanly with archived 2.2 threshold");
}

int main(void)
{
    test_abi_sizes();
    test_pos_mapping();
    test_orientations();
    test_recenter_and_ipd();
    test_asymmetric_frustum();
    test_hud_quad_pose();
    test_runtime_manifest();
    test_cutscene_base_angles();
    test_radial_deadzone();
    test_move_projection_to_aim_yaw();
    test_menu_ray_quad_intersection();
    test_converged_aim_and_hand_gun();
    test_basis_to_entity_angles();
    test_weapon_grip_profiles();
    test_trackpad_swipe();
    test_melee_swing();

    if (g_failures == 0) {
        printf("vr_test: ALL TESTS PASSED\n");
        return 0;
    }
    fprintf(stderr, "vr_test: %d FAILURE(S)\n", g_failures);
    return 1;
}
