/*
 * gl_vr.c: OpenXR 1.0 stereo renderer + transparent RGBA UI Quad Layer for KPX.
 *
 * Runs completely dormant (zero overhead, zero DLL loads) until GL_VR_Init()
 * is requested by the client (vr_enable 1). Dynamically discovers and binds the
 * active 32-bit OpenXR runtime (including SteamVR's steamxr_win64.json ->
 * steamxr_win32.json fallback -> bin\vrclient.dll) with zero external DLLs.
 */
#include "gl_local.h"
#include "gl_vr.h"
#include "gl_core.h"
#include "gl_glstate.h"
#include "gl_fx.h"
#include "../engine/qcommon/kp_vr_xr.h"

#ifdef _WIN32
#include "glw_win.h"
#include <winreg.h>
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- OpenGL FBO / sRGB / BlendFuncSeparate constants & procs ---- */
#define VRGL_FRAMEBUFFER              0x8D40
#define VRGL_READ_FRAMEBUFFER         0x8CA8
#define VRGL_DRAW_FRAMEBUFFER         0x8CA9
#define VRGL_RENDERBUFFER             0x8D41
#define VRGL_COLOR_ATTACHMENT0        0x8CE0
#define VRGL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define VRGL_DEPTH_ATTACHMENT         0x8D00
#define VRGL_DEPTH24_STENCIL8         0x88F0
#define VRGL_DEPTH_COMPONENT24        0x81A6
#define VRGL_FRAMEBUFFER_COMPLETE     0x8CD5
#define VRGL_SRGB8_ALPHA8             0x8C43
#define VRGL_RGBA8                    0x8058
#define VRGL_FRAMEBUFFER_SRGB         0x8DB9
#define VRGL_CLAMP_TO_EDGE            0x812F
#define VRGL_TEXTURE_MAX_ANISOTROPY   0x84FE

static void   (APIENTRY *vr_glGenFramebuffers)(GLsizei, GLuint *);
static void   (APIENTRY *vr_glDeleteFramebuffers)(GLsizei, const GLuint *);
static void   (APIENTRY *vr_glBindFramebuffer)(GLenum, GLuint);
static void   (APIENTRY *vr_glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static void   (APIENTRY *vr_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static GLenum (APIENTRY *vr_glCheckFramebufferStatus)(GLenum);
static void   (APIENTRY *vr_glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static void   (APIENTRY *vr_glGenRenderbuffers)(GLsizei, GLuint *);
static void   (APIENTRY *vr_glDeleteRenderbuffers)(GLsizei, const GLuint *);
static void   (APIENTRY *vr_glBindRenderbuffer)(GLenum, GLuint);
static void   (APIENTRY *vr_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void   (APIENTRY *vr_glBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
static void   (APIENTRY *vr_glGenerateMipmap)(GLenum);

static int vr_gl_loaded = 0;

static int VR_LoadGLProcs(void)
{
    if (vr_gl_loaded)
        return 1;

#define VRLOAD(fn, name) (*(void **)&(fn) = QGL_GetProcAddress(name))
    VRLOAD(vr_glGenFramebuffers, "glGenFramebuffers");
    VRLOAD(vr_glDeleteFramebuffers, "glDeleteFramebuffers");
    VRLOAD(vr_glBindFramebuffer, "glBindFramebuffer");
    VRLOAD(vr_glFramebufferTexture2D, "glFramebufferTexture2D");
    VRLOAD(vr_glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
    VRLOAD(vr_glCheckFramebufferStatus, "glCheckFramebufferStatus");
    VRLOAD(vr_glBlitFramebuffer, "glBlitFramebuffer");
    VRLOAD(vr_glGenRenderbuffers, "glGenRenderbuffers");
    VRLOAD(vr_glDeleteRenderbuffers, "glDeleteRenderbuffers");
    VRLOAD(vr_glBindRenderbuffer, "glBindRenderbuffer");
    VRLOAD(vr_glRenderbufferStorage, "glRenderbufferStorage");
    VRLOAD(vr_glBlendFuncSeparate, "glBlendFuncSeparate");
    VRLOAD(vr_glGenerateMipmap, "glGenerateMipmap");

    if (!vr_glGenFramebuffers)       VRLOAD(vr_glGenFramebuffers, "glGenFramebuffersEXT");
    if (!vr_glDeleteFramebuffers)    VRLOAD(vr_glDeleteFramebuffers, "glDeleteFramebuffersEXT");
    if (!vr_glBindFramebuffer)       VRLOAD(vr_glBindFramebuffer, "glBindFramebufferEXT");
    if (!vr_glFramebufferTexture2D)  VRLOAD(vr_glFramebufferTexture2D, "glFramebufferTexture2DEXT");
    if (!vr_glFramebufferRenderbuffer) VRLOAD(vr_glFramebufferRenderbuffer, "glFramebufferRenderbufferEXT");
    if (!vr_glCheckFramebufferStatus) VRLOAD(vr_glCheckFramebufferStatus, "glCheckFramebufferStatusEXT");
    if (!vr_glBlitFramebuffer)       VRLOAD(vr_glBlitFramebuffer, "glBlitFramebufferEXT");
    if (!vr_glGenRenderbuffers)      VRLOAD(vr_glGenRenderbuffers, "glGenRenderbuffersEXT");
    if (!vr_glDeleteRenderbuffers)   VRLOAD(vr_glDeleteRenderbuffers, "glDeleteRenderbuffersEXT");
    if (!vr_glBindRenderbuffer)      VRLOAD(vr_glBindRenderbuffer, "glBindRenderbufferEXT");
    if (!vr_glRenderbufferStorage)   VRLOAD(vr_glRenderbufferStorage, "glRenderbufferStorageEXT");
    if (!vr_glBlendFuncSeparate)     VRLOAD(vr_glBlendFuncSeparate, "glBlendFuncSeparateEXT");
    if (!vr_glGenerateMipmap)        VRLOAD(vr_glGenerateMipmap, "glGenerateMipmapEXT");
#undef VRLOAD

    if (!vr_glGenFramebuffers || !vr_glDeleteFramebuffers || !vr_glBindFramebuffer
        || !vr_glFramebufferTexture2D || !vr_glFramebufferRenderbuffer
        || !vr_glCheckFramebufferStatus || !vr_glBlitFramebuffer
        || !vr_glGenRenderbuffers || !vr_glDeleteRenderbuffers
        || !vr_glBindRenderbuffer || !vr_glRenderbufferStorage) {
        return 0;
    }

    vr_gl_loaded = 1;
    return 1;
}

/* ---- OpenXR Swapchain Wrapper ---- */
#define VR_MAX_SC_IMAGES 16

typedef struct vr_swapchain_s {
    XrSwapchain                handle;
    int                        width;
    int                        height;
    uint32_t                   image_count;
    XrSwapchainImageOpenGLKHR  images[VR_MAX_SC_IMAGES];
    GLuint                     fbo;
    GLuint                     depth_rb;
    int                        has_stencil;
    int                        acquired;
    uint32_t                   acquired_index;
} vr_swapchain_t;

/* ---- OpenXR State ---- */
static struct {
    int            active;
    int            initialized;
    int            session_running;
    int            session_lost;
    XrSessionState session_state;

#ifdef _WIN32
    HMODULE        runtime_mod;
    int            used_loader_dll;
#endif
    PFN_xrGetInstanceProcAddr                xrGetInstanceProcAddr;
    PFN_xrEnumerateInstanceExtensionProperties xrEnumerateInstanceExtensionProperties;
    PFN_xrCreateInstance                     xrCreateInstance;
    PFN_xrDestroyInstance                    xrDestroyInstance;
    PFN_xrGetInstanceProperties              xrGetInstanceProperties;
    PFN_xrPollEvent                          xrPollEvent;
    PFN_xrGetSystem                          xrGetSystem;
    PFN_xrGetSystemProperties                xrGetSystemProperties;
    PFN_xrEnumerateViewConfigurationViews    xrEnumerateViewConfigurationViews;
    PFN_xrEnumerateEnvironmentBlendModes     xrEnumerateEnvironmentBlendModes;
    PFN_xrGetOpenGLGraphicsRequirementsKHR   xrGetOpenGLGraphicsRequirementsKHR;
    PFN_xrCreateSession                      xrCreateSession;
    PFN_xrDestroySession                     xrDestroySession;
    PFN_xrBeginSession                       xrBeginSession;
    PFN_xrEndSession                         xrEndSession;
    PFN_xrCreateReferenceSpace               xrCreateReferenceSpace;
    PFN_xrDestroySpace                       xrDestroySpace;
    PFN_xrLocateSpace                        xrLocateSpace;
    PFN_xrEnumerateSwapchainFormats          xrEnumerateSwapchainFormats;
    PFN_xrCreateSwapchain                    xrCreateSwapchain;
    PFN_xrDestroySwapchain                   xrDestroySwapchain;
    PFN_xrEnumerateSwapchainImages           xrEnumerateSwapchainImages;
    PFN_xrAcquireSwapchainImage              xrAcquireSwapchainImage;
    PFN_xrWaitSwapchainImage                 xrWaitSwapchainImage;
    PFN_xrReleaseSwapchainImage              xrReleaseSwapchainImage;
    PFN_xrWaitFrame                          xrWaitFrame;
    PFN_xrBeginFrame                         xrBeginFrame;
    PFN_xrEndFrame                           xrEndFrame;
    PFN_xrLocateViews                        xrLocateViews;
    PFN_xrStringToPath                       xrStringToPath;
    PFN_xrPathToString                       xrPathToString;
    PFN_xrCreateActionSet                    xrCreateActionSet;
    PFN_xrDestroyActionSet                   xrDestroyActionSet;
    PFN_xrCreateAction                       xrCreateAction;
    PFN_xrDestroyAction                      xrDestroyAction;
    PFN_xrSuggestInteractionProfileBindings  xrSuggestInteractionProfileBindings;
    PFN_xrAttachSessionActionSets            xrAttachSessionActionSets;
    PFN_xrGetCurrentInteractionProfile       xrGetCurrentInteractionProfile;
    PFN_xrGetActionStateBoolean              xrGetActionStateBoolean;
    PFN_xrGetActionStateFloat                xrGetActionStateFloat;
    PFN_xrGetActionStateVector2f             xrGetActionStateVector2f;
    PFN_xrGetActionStatePose                 xrGetActionStatePose;
    PFN_xrSyncActions                        xrSyncActions;
    PFN_xrCreateActionSpace                  xrCreateActionSpace;
    PFN_xrApplyHapticFeedback                xrApplyHapticFeedback;
    PFN_xrStopHapticFeedback                 xrStopHapticFeedback;

    XrInstance              instance;
    XrSystemId              system_id;
    XrSession               session;
    XrSpace                 local_space;
    XrSpace                 view_space;
    XrEnvironmentBlendMode  blend_mode;
    int64_t                 color_format;

    /* OpenXR 1.0 Action Set & Motion Controller State */
    int                     actions_ready;
    int                     hand_tracked[2];
    XrPath                  hand_paths[2];
    XrActionSet             action_set;
    XrAction                act_aim_pose;
    XrAction                act_grip_pose;
    XrAction                act_trigger;
    XrAction                act_trigger_click;
    XrAction                act_grip;
    XrAction                act_grip_click;
    XrAction                act_stick;
    XrAction                act_stick_click;
    XrAction                act_btn_a;
    XrAction                act_btn_b;
    XrAction                act_btn_menu;
    XrAction                act_trackpad;
    XrAction                act_trackpad_touch;
    XrAction                act_trackpad_force;
    XrAction                act_trackpad_click;
    XrAction                act_haptic;
    XrSpace                 aim_space[2];
    XrSpace                 grip_space[2];
    char                    interaction_profile[2][128];

    vr_swapchain_t          eye_sc[2];
    vr_swapchain_t          ui_sc;

    /* Dedicated GL FBO + RGBA8 texture for stationary world-locked menus rendered directly
     * into both stereo eyes (immune to SteamVR OpenXR quad-layer space-switching/tilt bugs). */
    GLuint                  menu_fbo;
    GLuint                  menu_tex;
    GLuint                  menu_depth_rb;
    int                     menu_has_stencil;
    int                     menu_w;
    int                     menu_h;
    int                     menu_has_mipmaps;

    /* Runtime recenter notification (SteamVR Reset Seated / Standing Position) */
    int                     recenter_pending;
    XrTime                  recenter_change_time;

    /* Per-frame state */
    int                     frame_begun;
    XrFrameState            frame_state;
    XrView                  xr_views[2];
    int                     views_valid;
    int                     eye_rendered[2];
    int                     ui_rendered;
    int                     ui_is_stationary;
    int                     menu_ready;
    kp_vr_ui_params_t       ui_params;
    kp_vr_crosshair_t       crosshair;
    kp_vr_laser_t           laser;
    kp_vr_menu_laser_t      menu_laser;
    float                   vignette_intensity;
    int                     mirror_blitted;

    /* Active pass flags queried by ref_gl */
    int                     current_eye;   /* -1 = none, 0 = left, 1 = right */
    int                     current_ui;    /* 0 = none, 1 = drawing 2D UI quad */
    GLuint                  current_fbo;

    /* Diagnostics */
    char                    runtime_name[128];
    char                    system_name[256];
    char                    manifest_path[260];
    char                    last_error[256];
} g_vr;

static void VR_SetError(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(g_vr.last_error, sizeof(g_vr.last_error) - 1, fmt, ap);
    g_vr.last_error[sizeof(g_vr.last_error) - 1] = '\0';
    va_end(ap);
    ri.Con_Printf(PRINT_ALL, "VR: %s\n", g_vr.last_error);
}

static int VR_LoadProc(const char *name, PFN_xrVoidFunction *out)
{
    XrResult r;
    *out = NULL;
    if (!g_vr.xrGetInstanceProcAddr)
        return 0;
    r = g_vr.xrGetInstanceProcAddr(g_vr.instance, name, out);
    return XR_SUCCEEDED(r) && (*out != NULL);
}

#ifdef _WIN32

static int VR_FileExistsA(const char *path)
{
    DWORD attr;
    if (!path || !path[0])
        return 0;
    attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static int VR_ReadRegStringA(HKEY root, const char *subkey, const char *value_name,
                             REGSAM extra_flags, char *out, size_t out_cap)
{
    HKEY hk = NULL;
    DWORD type = 0, sz = (DWORD)out_cap;
    LONG rc;

    if (!out || out_cap == 0)
        return 0;
    out[0] = '\0';

    rc = RegOpenKeyExA(root, subkey, 0, KEY_READ | extra_flags, &hk);
    if (rc != ERROR_SUCCESS)
        return 0;
    rc = RegQueryValueExA(hk, value_name, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(hk);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
        return 0;
    out[out_cap - 1] = '\0';
    return out[0] != '\0';
}

/* Discover best 32-bit OpenXR runtime JSON manifest on Windows. */
static int VR_FindRuntimeJson(char *out_json, size_t out_cap)
{
    char buf[512];
    char cand32[512];

    if (!out_json || out_cap == 0)
        return 0;
    out_json[0] = '\0';

    /* 1. Explicit XR_RUNTIME_JSON environment override */
    if (GetEnvironmentVariableA("XR_RUNTIME_JSON", buf, sizeof(buf)) > 0 && VR_FileExistsA(buf)) {
        _snprintf(out_json, out_cap, "%s", buf);
        out_json[out_cap - 1] = '\0';
        return 1;
    }

    /* 2. Native 32-bit OpenXR ActiveRuntime registry key (WOW6432Node on 64-bit Windows) */
    if (VR_ReadRegStringA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", "ActiveRuntime",
                          KEY_WOW64_32KEY, buf, sizeof(buf)) && VR_FileExistsA(buf)) {
        _snprintf(out_json, out_cap, "%s", buf);
        out_json[out_cap - 1] = '\0';
        return 1;
    }

    /* 3. 64-bit OpenXR ActiveRuntime key -> derive 32-bit sibling (e.g. steamxr_win64.json -> steamxr_win32.json) */
    if (VR_ReadRegStringA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", "ActiveRuntime",
                          KEY_WOW64_64KEY, buf, sizeof(buf))) {
        if (KP_VR_DeriveWin32RuntimeJson(buf, cand32, sizeof(cand32)) && VR_FileExistsA(cand32)) {
            _snprintf(out_json, out_cap, "%s", cand32);
            out_json[out_cap - 1] = '\0';
            return 1;
        }
        /* Some runtimes point directly to a universal/32-bit manifest */
        if (VR_FileExistsA(buf)) {
            _snprintf(out_json, out_cap, "%s", buf);
            out_json[out_cap - 1] = '\0';
            return 1;
        }
    }

    /* 4. Steam install path fallback for SteamVR 32-bit manifest */
    if (VR_ReadRegStringA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath",
                          0, buf, sizeof(buf))) {
        char *p;
        for (p = buf; *p; p++) {
            if (*p == '/') *p = '\\';
        }
        _snprintf(cand32, sizeof(cand32), "%s\\steamapps\\common\\SteamVR\\steamxr_win32.json", buf);
        cand32[sizeof(cand32) - 1] = '\0';
        if (VR_FileExistsA(cand32)) {
            _snprintf(out_json, out_cap, "%s", cand32);
            out_json[out_cap - 1] = '\0';
            return 1;
        }
    }

    /* 5. Default Program Files (x86) SteamVR path */
    {
        const char *def_steam = "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win32.json";
        if (VR_FileExistsA(def_steam)) {
            _snprintf(out_json, out_cap, "%s", def_steam);
            out_json[out_cap - 1] = '\0';
            return 1;
        }
    }

    return 0;
}

static int VR_LoadRuntime(void)
{
    char json_path[512];
    char lib_path[512];
    char rt_name[128];
    FILE *fp = NULL;
    char *json_buf = NULL;
    long fsize = 0;

    g_vr.runtime_mod = NULL;
    g_vr.used_loader_dll = 0;
    g_vr.xrGetInstanceProcAddr = NULL;
    g_vr.manifest_path[0] = '\0';
    g_vr.runtime_name[0] = '\0';

    if (VR_FindRuntimeJson(json_path, sizeof(json_path))) {
        _snprintf(g_vr.manifest_path, sizeof(g_vr.manifest_path), "%s", json_path);
        g_vr.manifest_path[sizeof(g_vr.manifest_path) - 1] = '\0';
    } else {
        json_path[0] = '\0';
    }

    /* Optional: if the user explicitly dropped a 32-bit openxr_loader.dll in the game dir, support it */
    {
        HMODULE loader = LoadLibraryA("openxr_loader.dll");
        if (loader) {
            PFN_xrGetInstanceProcAddr gipa = (PFN_xrGetInstanceProcAddr)GetProcAddress(loader, "xrGetInstanceProcAddr");
            if (gipa) {
                if (json_path[0]) {
                    char env_chk[8];
                    if (GetEnvironmentVariableA("XR_RUNTIME_JSON", env_chk, sizeof(env_chk)) == 0)
                        SetEnvironmentVariableA("XR_RUNTIME_JSON", json_path);
                }
                g_vr.runtime_mod = loader;
                g_vr.used_loader_dll = 1;
                g_vr.xrGetInstanceProcAddr = gipa;
                return 1;
            }
            FreeLibrary(loader);
        }
    }

    /* Zero-DLL direct path: parse active 32-bit OpenXR JSON and negotiate directly with runtime DLL */
    if (!json_path[0]) {
        VR_SetError("No 32-bit OpenXR runtime found (install/start SteamVR or set XR_RUNTIME_JSON)");
        return 0;
    }

    fp = fopen(json_path, "rb");
    if (!fp) {
        VR_SetError("Cannot open OpenXR manifest: %s", json_path);
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    fsize = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsize <= 0 || fsize > 1024 * 1024) {
        fclose(fp);
        VR_SetError("Invalid OpenXR manifest size: %s", json_path);
        return 0;
    }
    json_buf = (char *)malloc((size_t)fsize + 1);
    if (!json_buf) {
        fclose(fp);
        VR_SetError("Out of memory reading OpenXR manifest");
        return 0;
    }
    if (fread(json_buf, 1, (size_t)fsize, fp) != (size_t)fsize) {
        free(json_buf);
        fclose(fp);
        VR_SetError("Failed to read OpenXR manifest: %s", json_path);
        return 0;
    }
    json_buf[fsize] = '\0';
    fclose(fp);

    if (!KP_VR_ParseRuntimeJson(json_buf, json_path, lib_path, sizeof(lib_path), rt_name, sizeof(rt_name))) {
        free(json_buf);
        VR_SetError("Failed to parse library_path from OpenXR manifest: %s", json_path);
        return 0;
    }
    free(json_buf);

    if (rt_name[0]) {
        _snprintf(g_vr.runtime_name, sizeof(g_vr.runtime_name), "%s", rt_name);
        g_vr.runtime_name[sizeof(g_vr.runtime_name) - 1] = '\0';
    }

    g_vr.runtime_mod = LoadLibraryExA(lib_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_vr.runtime_mod) {
        VR_SetError("Failed to load 32-bit OpenXR runtime DLL: %s (err=%lu)", lib_path, (unsigned long)GetLastError());
        return 0;
    }

    {
        PFN_xrNegotiateLoaderRuntimeInterface negotiate =
            (PFN_xrNegotiateLoaderRuntimeInterface)GetProcAddress(g_vr.runtime_mod, "xrNegotiateLoaderRuntimeInterface");
        XrNegotiateLoaderInfo li;
        XrNegotiateRuntimeRequest rr;
        XrResult res;

        if (!negotiate) {
            FreeLibrary(g_vr.runtime_mod);
            g_vr.runtime_mod = NULL;
            VR_SetError("Runtime DLL missing xrNegotiateLoaderRuntimeInterface: %s", lib_path);
            return 0;
        }

        memset(&li, 0, sizeof(li));
        li.structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
        li.structVersion = XR_LOADER_INFO_STRUCT_VERSION;
        li.structSize = sizeof(li);
        li.minInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
        li.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
        li.minApiVersion = XR_MAKE_VERSION(1, 0, 0);
        li.maxApiVersion = XR_MAKE_VERSION(1, 1, 0x3ff);

        memset(&rr, 0, sizeof(rr));
        rr.structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST;
        rr.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION;
        rr.structSize = sizeof(rr);

        res = negotiate(&li, &rr);
        if (XR_FAILED(res) || !rr.getInstanceProcAddr) {
            FreeLibrary(g_vr.runtime_mod);
            g_vr.runtime_mod = NULL;
            VR_SetError("xrNegotiateLoaderRuntimeInterface failed (result=%d)", (int)res);
            return 0;
        }
        g_vr.xrGetInstanceProcAddr = rr.getInstanceProcAddr;
    }

    return 1;
}

#else

static int VR_LoadRuntime(void)
{
    VR_SetError("OpenXR renderer currently requires Win32");
    return 0;
}

#endif /* _WIN32 */

/* ---- Swapchain Allocation & Teardown ---- */

static void VR_DestroySwapchain(vr_swapchain_t *sc)
{
    if (!sc)
        return;
    if (sc->acquired && sc->handle != XR_NULL_HANDLE && g_vr.xrReleaseSwapchainImage) {
        XrSwapchainImageReleaseInfo ri_rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO, NULL };
        g_vr.xrReleaseSwapchainImage(sc->handle, &ri_rel);
        sc->acquired = 0;
    }
    if (sc->depth_rb && vr_glDeleteRenderbuffers) {
        vr_glDeleteRenderbuffers(1, &sc->depth_rb);
        sc->depth_rb = 0;
    }
    if (sc->fbo && vr_glDeleteFramebuffers) {
        vr_glDeleteFramebuffers(1, &sc->fbo);
        sc->fbo = 0;
    }
    if (sc->handle != XR_NULL_HANDLE && g_vr.xrDestroySwapchain) {
        g_vr.xrDestroySwapchain(sc->handle);
        sc->handle = XR_NULL_HANDLE;
    }
    memset(sc, 0, sizeof(*sc));
}

static int VR_CreateSwapchain(vr_swapchain_t *sc, int width, int height, int64_t format)
{
    XrSwapchainCreateInfo sci;
    XrResult res;
    uint32_t count = 0, i;

    memset(sc, 0, sizeof(*sc));
    memset(&sci, 0, sizeof(sci));
    sci.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
    sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
                   | XR_SWAPCHAIN_USAGE_SAMPLED_BIT
                   | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
    sci.format = format;
    sci.sampleCount = 1;
    sci.width = (uint32_t)width;
    sci.height = (uint32_t)height;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;

    res = g_vr.xrCreateSwapchain(g_vr.session, &sci, &sc->handle);
    if (XR_FAILED(res)) {
        VR_SetError("xrCreateSwapchain(%dx%d, fmt=0x%x) failed (%d)", width, height, (unsigned)format, (int)res);
        return 0;
    }

    res = g_vr.xrEnumerateSwapchainImages(sc->handle, 0, &count, NULL);
    if (XR_FAILED(res) || count == 0) {
        VR_SetError("xrEnumerateSwapchainImages count failed (%d)", (int)res);
        VR_DestroySwapchain(sc);
        return 0;
    }
    if (count > VR_MAX_SC_IMAGES)
        count = VR_MAX_SC_IMAGES;

    for (i = 0; i < count; i++) {
        sc->images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
        sc->images[i].next = NULL;
        sc->images[i].image = 0;
    }
    res = g_vr.xrEnumerateSwapchainImages(sc->handle, count, &count, (XrSwapchainImageBaseHeader *)sc->images);
    if (XR_FAILED(res)) {
        VR_SetError("xrEnumerateSwapchainImages failed (%d)", (int)res);
        VR_DestroySwapchain(sc);
        return 0;
    }

    sc->width = width;
    sc->height = height;
    sc->image_count = count;

    vr_glGenFramebuffers(1, &sc->fbo);
    vr_glGenRenderbuffers(1, &sc->depth_rb);
    vr_glBindRenderbuffer(VRGL_RENDERBUFFER, sc->depth_rb);
    while (qglGetError() != GL_NO_ERROR)
        ;
    vr_glRenderbufferStorage(VRGL_RENDERBUFFER, VRGL_DEPTH24_STENCIL8, width, height);
    if (qglGetError() == GL_NO_ERROR) {
        sc->has_stencil = 1;
    } else {
        vr_glRenderbufferStorage(VRGL_RENDERBUFFER, VRGL_DEPTH_COMPONENT24, width, height);
        sc->has_stencil = 0;
    }
    vr_glBindRenderbuffer(VRGL_RENDERBUFFER, 0);

    /* Validate completeness against image 0 */
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, sc->fbo);
    vr_glFramebufferTexture2D(VRGL_FRAMEBUFFER, VRGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc->images[0].image, 0);
    vr_glFramebufferRenderbuffer(VRGL_FRAMEBUFFER,
                                 sc->has_stencil ? VRGL_DEPTH_STENCIL_ATTACHMENT : VRGL_DEPTH_ATTACHMENT,
                                 VRGL_RENDERBUFFER, sc->depth_rb);
    if (vr_glCheckFramebufferStatus(VRGL_FRAMEBUFFER) != VRGL_FRAMEBUFFER_COMPLETE) {
        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
        VR_SetError("VR FBO incomplete for %dx%d swapchain", width, height);
        VR_DestroySwapchain(sc);
        return 0;
    }
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
    return 1;
}

static void VR_CalcUISize(int *out_w, int *out_h)
{
    int w = vid.width > 0 ? vid.width : 1280;
    int h = vid.height > 0 ? vid.height : 720;

    if (w > 1920) {
        h = (int)((double)h * (1920.0 / (double)w) + 0.5);
        w = 1920;
    }
    if (h > 1080) {
        w = (int)((double)w * (1080.0 / (double)h) + 0.5);
        h = 1080;
    }
    if (w < 640) w = 640;
    if (h < 480) h = 480;
    w &= ~3;
    h &= ~3;
    *out_w = w;
    *out_h = h;
}

/* ---- OpenXR Motion Controller Actions & Profiles ---- */

typedef struct vr_bind_spec_s {
    XrAction   *action;
    const char *path;
} vr_bind_spec_t;

static void VR_RefreshInteractionProfiles(void)
{
    int h;

    if (!g_vr.actions_ready || !g_vr.xrGetCurrentInteractionProfile || !g_vr.xrPathToString)
        return;

    for (h = 0; h < 2; h++) {
        XrInteractionProfileState ips;
        g_vr.interaction_profile[h][0] = '\0';
        if (g_vr.hand_paths[h] == XR_NULL_PATH)
            continue;
        memset(&ips, 0, sizeof(ips));
        ips.type = XR_TYPE_INTERACTION_PROFILE_STATE;
        if (XR_SUCCEEDED(g_vr.xrGetCurrentInteractionProfile(g_vr.session, g_vr.hand_paths[h], &ips))
            && ips.interactionProfile != XR_NULL_PATH) {
            uint32_t out_len = 0;
            g_vr.xrPathToString(g_vr.instance, ips.interactionProfile,
                                (uint32_t)sizeof(g_vr.interaction_profile[h]),
                                &out_len, g_vr.interaction_profile[h]);
            g_vr.interaction_profile[h][sizeof(g_vr.interaction_profile[h]) - 1] = '\0';
        }
    }
}

static void VR_SuggestProfile(const char *profile_path_str, const vr_bind_spec_t *specs, int count)
{
    XrPath profile_path = XR_NULL_PATH;
    XrActionSuggestedBinding bindings[48];
    XrInteractionProfileSuggestedBinding ipsb;
    int i, n = 0;

    if (!profile_path_str || !specs || count <= 0 || count > 48)
        return;
    if (XR_FAILED(g_vr.xrStringToPath(g_vr.instance, profile_path_str, &profile_path)))
        return;

    for (i = 0; i < count; i++) {
        XrPath bp = XR_NULL_PATH;
        if (!specs[i].action || *specs[i].action == XR_NULL_HANDLE || !specs[i].path)
            continue;
        if (XR_FAILED(g_vr.xrStringToPath(g_vr.instance, specs[i].path, &bp)))
            continue;
        bindings[n].action = *specs[i].action;
        bindings[n].binding = bp;
        n++;
    }
    if (n <= 0)
        return;

    memset(&ipsb, 0, sizeof(ipsb));
    ipsb.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
    ipsb.interactionProfile = profile_path;
    ipsb.countSuggestedBindings = (uint32_t)n;
    ipsb.suggestedBindings = bindings;
    g_vr.xrSuggestInteractionProfileBindings(g_vr.instance, &ipsb);
}

static int VR_CreateHandAction(XrActionType type, const char *name, const char *loc_name, XrAction *out_act)
{
    XrActionCreateInfo aci;
    memset(&aci, 0, sizeof(aci));
    aci.type = XR_TYPE_ACTION_CREATE_INFO;
    _snprintf(aci.actionName, sizeof(aci.actionName), "%s", name);
    aci.actionType = type;
    aci.countSubactionPaths = 2;
    aci.subactionPaths = g_vr.hand_paths;
    _snprintf(aci.localizedActionName, sizeof(aci.localizedActionName), "%s", loc_name);
    return XR_SUCCEEDED(g_vr.xrCreateAction(g_vr.action_set, &aci, out_act)) ? 1 : 0;
}

static void VR_DestroyActions(void)
{
    int h;
    for (h = 0; h < 2; h++) {
        if (g_vr.aim_space[h] != XR_NULL_HANDLE && g_vr.xrDestroySpace) {
            g_vr.xrDestroySpace(g_vr.aim_space[h]);
            g_vr.aim_space[h] = XR_NULL_HANDLE;
        }
        if (g_vr.grip_space[h] != XR_NULL_HANDLE && g_vr.xrDestroySpace) {
            g_vr.xrDestroySpace(g_vr.grip_space[h]);
            g_vr.grip_space[h] = XR_NULL_HANDLE;
        }
        g_vr.hand_tracked[h] = 0;
        g_vr.interaction_profile[h][0] = '\0';
    }
    if (g_vr.xrDestroyAction) {
        XrAction *acts[] = {
            &g_vr.act_aim_pose, &g_vr.act_grip_pose, &g_vr.act_trigger, &g_vr.act_trigger_click,
            &g_vr.act_grip, &g_vr.act_grip_click, &g_vr.act_stick, &g_vr.act_stick_click,
            &g_vr.act_btn_a, &g_vr.act_btn_b, &g_vr.act_btn_menu,
            &g_vr.act_trackpad, &g_vr.act_trackpad_touch, &g_vr.act_trackpad_force, &g_vr.act_trackpad_click,
            &g_vr.act_haptic
        };
        int i;
        for (i = 0; i < (int)(sizeof(acts) / sizeof(acts[0])); i++) {
            if (*acts[i] != XR_NULL_HANDLE) {
                g_vr.xrDestroyAction(*acts[i]);
                *acts[i] = XR_NULL_HANDLE;
            }
        }
    }
    if (g_vr.action_set != XR_NULL_HANDLE && g_vr.xrDestroyActionSet) {
        g_vr.xrDestroyActionSet(g_vr.action_set);
        g_vr.action_set = XR_NULL_HANDLE;
    }
    g_vr.actions_ready = 0;
}

static void VR_InitActions(void)
{
    XrActionSetCreateInfo asci;
    XrSessionActionSetsAttachInfo asai;
    int h;

    /* Load OpenXR 1.0 Action API (non-fatal if absent; HMD + KB+M still works) */
    if (!VR_LoadProc("xrStringToPath", (PFN_xrVoidFunction *)&g_vr.xrStringToPath)
        || !VR_LoadProc("xrPathToString", (PFN_xrVoidFunction *)&g_vr.xrPathToString)
        || !VR_LoadProc("xrCreateActionSet", (PFN_xrVoidFunction *)&g_vr.xrCreateActionSet)
        || !VR_LoadProc("xrDestroyActionSet", (PFN_xrVoidFunction *)&g_vr.xrDestroyActionSet)
        || !VR_LoadProc("xrCreateAction", (PFN_xrVoidFunction *)&g_vr.xrCreateAction)
        || !VR_LoadProc("xrDestroyAction", (PFN_xrVoidFunction *)&g_vr.xrDestroyAction)
        || !VR_LoadProc("xrSuggestInteractionProfileBindings", (PFN_xrVoidFunction *)&g_vr.xrSuggestInteractionProfileBindings)
        || !VR_LoadProc("xrAttachSessionActionSets", (PFN_xrVoidFunction *)&g_vr.xrAttachSessionActionSets)
        || !VR_LoadProc("xrGetCurrentInteractionProfile", (PFN_xrVoidFunction *)&g_vr.xrGetCurrentInteractionProfile)
        || !VR_LoadProc("xrGetActionStateBoolean", (PFN_xrVoidFunction *)&g_vr.xrGetActionStateBoolean)
        || !VR_LoadProc("xrGetActionStateFloat", (PFN_xrVoidFunction *)&g_vr.xrGetActionStateFloat)
        || !VR_LoadProc("xrGetActionStateVector2f", (PFN_xrVoidFunction *)&g_vr.xrGetActionStateVector2f)
        || !VR_LoadProc("xrGetActionStatePose", (PFN_xrVoidFunction *)&g_vr.xrGetActionStatePose)
        || !VR_LoadProc("xrSyncActions", (PFN_xrVoidFunction *)&g_vr.xrSyncActions)
        || !VR_LoadProc("xrCreateActionSpace", (PFN_xrVoidFunction *)&g_vr.xrCreateActionSpace)
        || !VR_LoadProc("xrApplyHapticFeedback", (PFN_xrVoidFunction *)&g_vr.xrApplyHapticFeedback)
        || !VR_LoadProc("xrStopHapticFeedback", (PFN_xrVoidFunction *)&g_vr.xrStopHapticFeedback)) {
        return;
    }

    if (XR_FAILED(g_vr.xrStringToPath(g_vr.instance, "/user/hand/left", &g_vr.hand_paths[0]))
        || XR_FAILED(g_vr.xrStringToPath(g_vr.instance, "/user/hand/right", &g_vr.hand_paths[1]))) {
        return;
    }

    memset(&asci, 0, sizeof(asci));
    asci.type = XR_TYPE_ACTION_SET_CREATE_INFO;
    _snprintf(asci.actionSetName, sizeof(asci.actionSetName), "kpx_gameplay");
    _snprintf(asci.localizedActionSetName, sizeof(asci.localizedActionSetName), "Kingpin KPX VR Controls");
    asci.priority = 0;
    if (XR_FAILED(g_vr.xrCreateActionSet(g_vr.instance, &asci, &g_vr.action_set)))
        return;

    if (!VR_CreateHandAction(XR_ACTION_TYPE_POSE_INPUT, "hand_aim", "Hand Aim Pose", &g_vr.act_aim_pose)
        || !VR_CreateHandAction(XR_ACTION_TYPE_POSE_INPUT, "hand_grip", "Hand Grip Pose", &g_vr.act_grip_pose)
        || !VR_CreateHandAction(XR_ACTION_TYPE_FLOAT_INPUT, "trigger", "Fire / Flashlight Trigger", &g_vr.act_trigger)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "trigger_click", "Select Click Trigger", &g_vr.act_trigger_click)
        || !VR_CreateHandAction(XR_ACTION_TYPE_FLOAT_INPUT, "grip", "Activate / Sneak Grip", &g_vr.act_grip)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "grip_click", "Activate / Sneak Grip Click", &g_vr.act_grip_click)
        || !VR_CreateHandAction(XR_ACTION_TYPE_VECTOR2F_INPUT, "thumbstick", "Move / Turn / Weapon Stick", &g_vr.act_stick)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "thumbstick_click", "Crouch / Recenter Click", &g_vr.act_stick_click)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_primary", "Jump / Sneak (A / X)", &g_vr.act_btn_a)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_secondary", "Activate-Reload / F1 Menu (B / Y)", &g_vr.act_btn_b)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_menu", "Pause Menu", &g_vr.act_btn_menu)
        || !VR_CreateHandAction(XR_ACTION_TYPE_VECTOR2F_INPUT, "trackpad", "Weapon Swipe / Speech Trackpad", &g_vr.act_trackpad)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "trackpad_touch", "Trackpad Touch", &g_vr.act_trackpad_touch)
        || !VR_CreateHandAction(XR_ACTION_TYPE_FLOAT_INPUT, "trackpad_force", "Trackpad Force", &g_vr.act_trackpad_force)
        || !VR_CreateHandAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "trackpad_click", "Trackpad Click", &g_vr.act_trackpad_click)
        || !VR_CreateHandAction(XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Controller Haptics", &g_vr.act_haptic)) {
        VR_DestroyActions();
        return;
    }

    /* 1. Valve Index Knuckles (trackpad has XY, /touch, /force — never /click per OpenXR 1.0 spec) */
    {
        const vr_bind_spec_t idx[] = {
            { &g_vr.act_aim_pose,       "/user/hand/left/input/aim/pose" },
            { &g_vr.act_aim_pose,       "/user/hand/right/input/aim/pose" },
            { &g_vr.act_grip_pose,      "/user/hand/left/input/grip/pose" },
            { &g_vr.act_grip_pose,      "/user/hand/right/input/grip/pose" },
            { &g_vr.act_trigger,        "/user/hand/left/input/trigger/value" },
            { &g_vr.act_trigger,        "/user/hand/right/input/trigger/value" },
            { &g_vr.act_grip,           "/user/hand/left/input/squeeze/value" },
            { &g_vr.act_grip,           "/user/hand/right/input/squeeze/value" },
            { &g_vr.act_stick,          "/user/hand/left/input/thumbstick" },
            { &g_vr.act_stick,          "/user/hand/right/input/thumbstick" },
            { &g_vr.act_stick_click,    "/user/hand/left/input/thumbstick/click" },
            { &g_vr.act_stick_click,    "/user/hand/right/input/thumbstick/click" },
            { &g_vr.act_btn_a,          "/user/hand/left/input/a/click" },
            { &g_vr.act_btn_a,          "/user/hand/right/input/a/click" },
            { &g_vr.act_btn_b,          "/user/hand/left/input/b/click" },
            { &g_vr.act_btn_b,          "/user/hand/right/input/b/click" },
            { &g_vr.act_trackpad,       "/user/hand/left/input/trackpad" },
            { &g_vr.act_trackpad,       "/user/hand/right/input/trackpad" },
            { &g_vr.act_trackpad_touch, "/user/hand/left/input/trackpad/touch" },
            { &g_vr.act_trackpad_touch, "/user/hand/right/input/trackpad/touch" },
            { &g_vr.act_trackpad_force, "/user/hand/left/input/trackpad/force" },
            { &g_vr.act_trackpad_force, "/user/hand/right/input/trackpad/force" },
            { &g_vr.act_haptic,         "/user/hand/left/output/haptic" },
            { &g_vr.act_haptic,         "/user/hand/right/output/haptic" }
        };
        VR_SuggestProfile("/interaction_profiles/valve/index_controller", idx, (int)(sizeof(idx) / sizeof(idx[0])));
    }

    /* 2. Oculus / Meta Touch */
    {
        const vr_bind_spec_t touch[] = {
            { &g_vr.act_aim_pose,    "/user/hand/left/input/aim/pose" },
            { &g_vr.act_aim_pose,    "/user/hand/right/input/aim/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/left/input/grip/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/right/input/grip/pose" },
            { &g_vr.act_trigger,     "/user/hand/left/input/trigger/value" },
            { &g_vr.act_trigger,     "/user/hand/right/input/trigger/value" },
            { &g_vr.act_grip,        "/user/hand/left/input/squeeze/value" },
            { &g_vr.act_grip,        "/user/hand/right/input/squeeze/value" },
            { &g_vr.act_stick,       "/user/hand/left/input/thumbstick" },
            { &g_vr.act_stick,       "/user/hand/right/input/thumbstick" },
            { &g_vr.act_stick_click, "/user/hand/left/input/thumbstick/click" },
            { &g_vr.act_stick_click, "/user/hand/right/input/thumbstick/click" },
            { &g_vr.act_btn_a,       "/user/hand/left/input/x/click" },
            { &g_vr.act_btn_a,       "/user/hand/right/input/a/click" },
            { &g_vr.act_btn_b,       "/user/hand/left/input/y/click" },
            { &g_vr.act_btn_b,       "/user/hand/right/input/b/click" },
            { &g_vr.act_btn_menu,    "/user/hand/left/input/menu/click" },
            { &g_vr.act_haptic,      "/user/hand/left/output/haptic" },
            { &g_vr.act_haptic,      "/user/hand/right/output/haptic" }
        };
        VR_SuggestProfile("/interaction_profiles/oculus/touch_controller", touch, (int)(sizeof(touch) / sizeof(touch[0])));
    }

    /* 3. HTC Vive Wands (strict bool-to-bool grip click) */
    {
        const vr_bind_spec_t vive[] = {
            { &g_vr.act_aim_pose,    "/user/hand/left/input/aim/pose" },
            { &g_vr.act_aim_pose,    "/user/hand/right/input/aim/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/left/input/grip/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/right/input/grip/pose" },
            { &g_vr.act_trigger,     "/user/hand/left/input/trigger/value" },
            { &g_vr.act_trigger,     "/user/hand/right/input/trigger/value" },
            { &g_vr.act_grip_click,  "/user/hand/left/input/squeeze/click" },
            { &g_vr.act_grip_click,  "/user/hand/right/input/squeeze/click" },
            { &g_vr.act_stick,       "/user/hand/left/input/trackpad" },
            { &g_vr.act_stick,       "/user/hand/right/input/trackpad" },
            { &g_vr.act_stick_click, "/user/hand/left/input/trackpad/click" },
            { &g_vr.act_stick_click, "/user/hand/right/input/trackpad/click" },
            { &g_vr.act_btn_menu,    "/user/hand/left/input/menu/click" },
            { &g_vr.act_btn_b,       "/user/hand/right/input/menu/click" },
            { &g_vr.act_haptic,      "/user/hand/left/output/haptic" },
            { &g_vr.act_haptic,      "/user/hand/right/output/haptic" }
        };
        VR_SuggestProfile("/interaction_profiles/htc/vive_controller", vive, (int)(sizeof(vive) / sizeof(vive[0])));
    }

    /* 4. Microsoft Windows Mixed Reality (strict bool-to-bool grip click) */
    {
        const vr_bind_spec_t wmr[] = {
            { &g_vr.act_aim_pose,    "/user/hand/left/input/aim/pose" },
            { &g_vr.act_aim_pose,    "/user/hand/right/input/aim/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/left/input/grip/pose" },
            { &g_vr.act_grip_pose,   "/user/hand/right/input/grip/pose" },
            { &g_vr.act_trigger,     "/user/hand/left/input/trigger/value" },
            { &g_vr.act_trigger,     "/user/hand/right/input/trigger/value" },
            { &g_vr.act_grip_click,  "/user/hand/left/input/squeeze/click" },
            { &g_vr.act_grip_click,  "/user/hand/right/input/squeeze/click" },
            { &g_vr.act_stick,       "/user/hand/left/input/thumbstick" },
            { &g_vr.act_stick,       "/user/hand/right/input/thumbstick" },
            { &g_vr.act_stick_click, "/user/hand/left/input/thumbstick/click" },
            { &g_vr.act_stick_click, "/user/hand/right/input/thumbstick/click" },
            { &g_vr.act_btn_a,          "/user/hand/left/input/trackpad/click" },
            { &g_vr.act_btn_a,          "/user/hand/right/input/trackpad/click" },
            { &g_vr.act_trackpad,       "/user/hand/left/input/trackpad" },
            { &g_vr.act_trackpad,       "/user/hand/right/input/trackpad" },
            { &g_vr.act_trackpad_touch, "/user/hand/left/input/trackpad/touch" },
            { &g_vr.act_trackpad_touch, "/user/hand/right/input/trackpad/touch" },
            { &g_vr.act_trackpad_click, "/user/hand/left/input/trackpad/click" },
            { &g_vr.act_trackpad_click, "/user/hand/right/input/trackpad/click" },
            { &g_vr.act_btn_menu,       "/user/hand/left/input/menu/click" },
            { &g_vr.act_btn_b,          "/user/hand/right/input/menu/click" },
            { &g_vr.act_haptic,      "/user/hand/left/output/haptic" },
            { &g_vr.act_haptic,      "/user/hand/right/output/haptic" }
        };
        VR_SuggestProfile("/interaction_profiles/microsoft/motion_controller", wmr, (int)(sizeof(wmr) / sizeof(wmr[0])));
    }

    /* 5. Universal Khronos Simple Controller fallback (strict bool-to-bool select click) */
    {
        const vr_bind_spec_t simple[] = {
            { &g_vr.act_aim_pose,      "/user/hand/left/input/aim/pose" },
            { &g_vr.act_aim_pose,      "/user/hand/right/input/aim/pose" },
            { &g_vr.act_grip_pose,     "/user/hand/left/input/grip/pose" },
            { &g_vr.act_grip_pose,     "/user/hand/right/input/grip/pose" },
            { &g_vr.act_trigger_click, "/user/hand/left/input/select/click" },
            { &g_vr.act_trigger_click, "/user/hand/right/input/select/click" },
            { &g_vr.act_btn_menu,      "/user/hand/left/input/menu/click" },
            { &g_vr.act_btn_b,         "/user/hand/right/input/menu/click" },
            { &g_vr.act_haptic,        "/user/hand/left/output/haptic" },
            { &g_vr.act_haptic,        "/user/hand/right/output/haptic" }
        };
        VR_SuggestProfile("/interaction_profiles/khr/simple_controller", simple, (int)(sizeof(simple) / sizeof(simple[0])));
    }

    for (h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo spci;
        memset(&spci, 0, sizeof(spci));
        spci.type = XR_TYPE_ACTION_SPACE_CREATE_INFO;
        spci.subactionPath = g_vr.hand_paths[h];
        spci.poseInActionSpace.orientation.w = 1.0f;

        spci.action = g_vr.act_aim_pose;
        if (XR_FAILED(g_vr.xrCreateActionSpace(g_vr.session, &spci, &g_vr.aim_space[h])))
            g_vr.aim_space[h] = XR_NULL_HANDLE;

        spci.action = g_vr.act_grip_pose;
        if (XR_FAILED(g_vr.xrCreateActionSpace(g_vr.session, &spci, &g_vr.grip_space[h])))
            g_vr.grip_space[h] = XR_NULL_HANDLE;
    }

    memset(&asai, 0, sizeof(asai));
    asai.type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO;
    asai.countActionSets = 1;
    asai.actionSets = &g_vr.action_set;
    if (XR_FAILED(g_vr.xrAttachSessionActionSets(g_vr.session, &asai))) {
        VR_DestroyActions();
        return;
    }

    g_vr.actions_ready = 1;
}

static void VR_SyncControllers(kp_vr_frame_t *out)
{
    XrActiveActionSet aas;
    XrActionsSyncInfo asi;
    XrResult res;
    int h;

    out->controllers_ready = g_vr.actions_ready;
    g_vr.hand_tracked[0] = 0;
    g_vr.hand_tracked[1] = 0;

    if (!g_vr.actions_ready || g_vr.session_state != XR_SESSION_STATE_FOCUSED)
        return;

    aas.actionSet = g_vr.action_set;
    aas.subactionPath = XR_NULL_PATH;
    memset(&asi, 0, sizeof(asi));
    asi.type = XR_TYPE_ACTIONS_SYNC_INFO;
    asi.countActiveActionSets = 1;
    asi.activeActionSets = &aas;

    res = g_vr.xrSyncActions(g_vr.session, &asi);
    if (res != XR_SUCCESS)
        return;

    for (h = 0; h < 2; h++) {
        kp_vr_hand_state_t *hs = &out->hands[h];
        XrActionStateGetInfo gi;
        XrActionStatePose ps;
        XrActionStateFloat fs;
        XrActionStateVector2f v2s;
        XrActionStateBoolean bs;

        memset(&gi, 0, sizeof(gi));
        gi.type = XR_TYPE_ACTION_STATE_GET_INFO;
        gi.subactionPath = g_vr.hand_paths[h];

        /* Aim pose */
        if (g_vr.aim_space[h] != XR_NULL_HANDLE) {
            gi.action = g_vr.act_aim_pose;
            memset(&ps, 0, sizeof(ps));
            ps.type = XR_TYPE_ACTION_STATE_POSE;
            if (XR_SUCCEEDED(g_vr.xrGetActionStatePose(g_vr.session, &gi, &ps)) && ps.isActive) {
                XrSpaceLocation loc;
                memset(&loc, 0, sizeof(loc));
                loc.type = XR_TYPE_SPACE_LOCATION;
                if (XR_SUCCEEDED(g_vr.xrLocateSpace(g_vr.aim_space[h], g_vr.local_space,
                                                    g_vr.frame_state.predictedDisplayTime, &loc))
                    && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)
                    && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                    hs->aim_valid = 1;
                    hs->aim_pose.ori.x = loc.pose.orientation.x;
                    hs->aim_pose.ori.y = loc.pose.orientation.y;
                    hs->aim_pose.ori.z = loc.pose.orientation.z;
                    hs->aim_pose.ori.w = loc.pose.orientation.w;
                    hs->aim_pose.pos.x = loc.pose.position.x;
                    hs->aim_pose.pos.y = loc.pose.position.y;
                    hs->aim_pose.pos.z = loc.pose.position.z;
                }
            }
        }

        /* Grip pose */
        if (g_vr.grip_space[h] != XR_NULL_HANDLE) {
            gi.action = g_vr.act_grip_pose;
            memset(&ps, 0, sizeof(ps));
            ps.type = XR_TYPE_ACTION_STATE_POSE;
            if (XR_SUCCEEDED(g_vr.xrGetActionStatePose(g_vr.session, &gi, &ps)) && ps.isActive) {
                XrSpaceLocation loc;
                memset(&loc, 0, sizeof(loc));
                loc.type = XR_TYPE_SPACE_LOCATION;
                if (XR_SUCCEEDED(g_vr.xrLocateSpace(g_vr.grip_space[h], g_vr.local_space,
                                                    g_vr.frame_state.predictedDisplayTime, &loc))
                    && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)
                    && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                    hs->grip_valid = 1;
                    hs->grip_pose.ori.x = loc.pose.orientation.x;
                    hs->grip_pose.ori.y = loc.pose.orientation.y;
                    hs->grip_pose.ori.z = loc.pose.orientation.z;
                    hs->grip_pose.ori.w = loc.pose.orientation.w;
                    hs->grip_pose.pos.x = loc.pose.position.x;
                    hs->grip_pose.pos.y = loc.pose.position.y;
                    hs->grip_pose.pos.z = loc.pose.position.z;
                }
            }
        }

        g_vr.hand_tracked[h] = (hs->aim_valid || hs->grip_valid) ? 1 : 0;

        /* Analog trigger (+ boolean select fallback for Simple Controller) */
        gi.action = g_vr.act_trigger;
        memset(&fs, 0, sizeof(fs));
        fs.type = XR_TYPE_ACTION_STATE_FLOAT;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateFloat(g_vr.session, &gi, &fs)) && fs.isActive)
            hs->trigger = fs.currentState;
        gi.action = g_vr.act_trigger_click;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive && bs.currentState)
            hs->trigger = 1.0f;

        /* Analog grip / squeeze (+ boolean click for Vive / WMR) */
        gi.action = g_vr.act_grip;
        memset(&fs, 0, sizeof(fs));
        fs.type = XR_TYPE_ACTION_STATE_FLOAT;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateFloat(g_vr.session, &gi, &fs)) && fs.isActive)
            hs->grip = fs.currentState;
        gi.action = g_vr.act_grip_click;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive && bs.currentState)
            hs->grip = 1.0f;

        /* Thumbstick / trackpad 2D */
        gi.action = g_vr.act_stick;
        memset(&v2s, 0, sizeof(v2s));
        v2s.type = XR_TYPE_ACTION_STATE_VECTOR2F;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateVector2f(g_vr.session, &gi, &v2s)) && v2s.isActive) {
            hs->stick_x = v2s.currentState.x;
            hs->stick_y = v2s.currentState.y;
        }

        /* Stick click */
        gi.action = g_vr.act_stick_click;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->stick_click = bs.currentState ? 1 : 0;

        /* Primary button (A / X) */
        gi.action = g_vr.act_btn_a;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->btn_a = bs.currentState ? 1 : 0;

        /* Secondary button (B / Y) */
        gi.action = g_vr.act_btn_b;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->btn_b = bs.currentState ? 1 : 0;

        /* Menu button */
        gi.action = g_vr.act_btn_menu;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->btn_menu = bs.currentState ? 1 : 0;

        /* Trackpad 2D / touch / force / click (Valve Index pill + WMR) */
        gi.action = g_vr.act_trackpad;
        memset(&v2s, 0, sizeof(v2s));
        v2s.type = XR_TYPE_ACTION_STATE_VECTOR2F;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateVector2f(g_vr.session, &gi, &v2s)) && v2s.isActive) {
            hs->trackpad_x = v2s.currentState.x;
            hs->trackpad_y = v2s.currentState.y;
        }
        gi.action = g_vr.act_trackpad_touch;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->trackpad_touch = bs.currentState ? 1 : 0;
        gi.action = g_vr.act_trackpad_force;
        memset(&fs, 0, sizeof(fs));
        fs.type = XR_TYPE_ACTION_STATE_FLOAT;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateFloat(g_vr.session, &gi, &fs)) && fs.isActive)
            hs->trackpad_force = fs.currentState;
        gi.action = g_vr.act_trackpad_click;
        memset(&bs, 0, sizeof(bs));
        bs.type = XR_TYPE_ACTION_STATE_BOOLEAN;
        if (XR_SUCCEEDED(g_vr.xrGetActionStateBoolean(g_vr.session, &gi, &bs)) && bs.isActive)
            hs->trackpad_click = bs.currentState ? 1 : 0;
    }
}

/* ---- Event Polling ---- */

static void VR_PollEvents(void)
{
    XrEventDataBuffer ev;

    if (!g_vr.xrPollEvent || g_vr.instance == XR_NULL_HANDLE)
        return;

    for (;;) {
        XrResult res;
        memset(&ev, 0, sizeof(ev));
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
        res = g_vr.xrPollEvent(g_vr.instance, &ev);
        if (res == XR_EVENT_UNAVAILABLE || XR_FAILED(res))
            break;

        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const XrEventDataSessionStateChanged *sc = (const XrEventDataSessionStateChanged *)&ev;
            g_vr.session_state = sc->state;

            if (sc->state == XR_SESSION_STATE_READY && !g_vr.session_running) {
                XrSessionBeginInfo bi;
                bi.type = XR_TYPE_SESSION_BEGIN_INFO;
                bi.next = NULL;
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(g_vr.xrBeginSession(g_vr.session, &bi))) {
                    g_vr.session_running = 1;
                    ri.Con_Printf(PRINT_ALL, "VR: OpenXR session started (%s - %s, %dx%d/eye)\n",
                                  g_vr.runtime_name, g_vr.system_name,
                                  g_vr.eye_sc[0].width, g_vr.eye_sc[0].height);
                }
            } else if (sc->state == XR_SESSION_STATE_STOPPING && g_vr.session_running) {
                g_vr.xrEndSession(g_vr.session);
                g_vr.session_running = 0;
            } else if (sc->state == XR_SESSION_STATE_FOCUSED) {
                VR_RefreshInteractionProfiles();
            } else if (sc->state == XR_SESSION_STATE_EXITING || sc->state == XR_SESSION_STATE_LOSS_PENDING) {
                g_vr.session_lost = 1;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
            VR_RefreshInteractionProfiles();
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            const XrEventDataReferenceSpaceChangePending *rscp =
                (const XrEventDataReferenceSpaceChangePending *)&ev;
            if (rscp->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL
                || rscp->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
                g_vr.recenter_pending = 1;
                g_vr.recenter_change_time = rscp->changeTime;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            g_vr.session_lost = 1;
        }
    }
}

/* ---- Public Lifecycle ---- */

void GL_VR_Shutdown(void)
{
    int was_active = g_vr.active || g_vr.initialized;

    g_vr.current_eye = -1;
    g_vr.current_ui = 0;
    g_vr.current_fbo = 0;

    if (vr_glBindFramebuffer && g_vr.initialized)
        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);

    VR_DestroySwapchain(&g_vr.eye_sc[0]);
    VR_DestroySwapchain(&g_vr.eye_sc[1]);
    VR_DestroySwapchain(&g_vr.ui_sc);

    if (g_vr.menu_depth_rb && vr_glDeleteRenderbuffers) {
        vr_glDeleteRenderbuffers(1, &g_vr.menu_depth_rb);
        g_vr.menu_depth_rb = 0;
    }
    if (g_vr.menu_fbo && vr_glDeleteFramebuffers) {
        vr_glDeleteFramebuffers(1, &g_vr.menu_fbo);
        g_vr.menu_fbo = 0;
    }
    if (g_vr.menu_tex) {
        qglDeleteTextures(1, &g_vr.menu_tex);
        g_vr.menu_tex = 0;
    }
    g_vr.menu_w = 0;
    g_vr.menu_h = 0;
    g_vr.menu_has_stencil = 0;
    g_vr.menu_has_mipmaps = 0;
    g_vr.menu_ready = 0;
    g_vr.ui_is_stationary = 0;
    g_vr.recenter_pending = 0;
    g_vr.recenter_change_time = 0;
    memset(&g_vr.laser, 0, sizeof(g_vr.laser));
    memset(&g_vr.menu_laser, 0, sizeof(g_vr.menu_laser));
    g_vr.vignette_intensity = 0.0f;

    VR_DestroyActions();

    if (g_vr.view_space != XR_NULL_HANDLE && g_vr.xrDestroySpace) {
        g_vr.xrDestroySpace(g_vr.view_space);
        g_vr.view_space = XR_NULL_HANDLE;
    }
    if (g_vr.local_space != XR_NULL_HANDLE && g_vr.xrDestroySpace) {
        g_vr.xrDestroySpace(g_vr.local_space);
        g_vr.local_space = XR_NULL_HANDLE;
    }
    if (g_vr.session != XR_NULL_HANDLE) {
        if (g_vr.session_running && g_vr.xrEndSession) {
            g_vr.xrEndSession(g_vr.session);
            g_vr.session_running = 0;
        }
        if (g_vr.xrDestroySession)
            g_vr.xrDestroySession(g_vr.session);
        g_vr.session = XR_NULL_HANDLE;
    }
    if (g_vr.instance != XR_NULL_HANDLE && g_vr.xrDestroyInstance) {
        g_vr.xrDestroyInstance(g_vr.instance);
        g_vr.instance = XR_NULL_HANDLE;
    }
#ifdef _WIN32
    if (g_vr.runtime_mod) {
        FreeLibrary(g_vr.runtime_mod);
        g_vr.runtime_mod = NULL;
    }
#endif

    g_vr.active = 0;
    g_vr.initialized = 0;
    g_vr.session_running = 0;
    g_vr.session_lost = 0;
    g_vr.frame_begun = 0;
    g_vr.session_state = XR_SESSION_STATE_UNKNOWN;
    g_vr.system_id = XR_NULL_SYSTEM_ID;
    g_vr.xrGetInstanceProcAddr = NULL;
    vr_gl_loaded = 0;

    /* Restore desktop swap interval when exiting VR */
    if (was_active && gl_swapinterval) {
        gl_swapinterval->modified = true;
        GL_UpdateSwapInterval();
    }
}

static int GL_VR_Init(void)
{
    XrResult res;
    cvar_t *cv_ss;
    float ss = 1.0f;

    if (g_vr.active)
        return 1;

    GL_VR_Shutdown();
    memset(&g_vr, 0, sizeof(g_vr));
    g_vr.current_eye = -1;

    if (!VR_LoadGLProcs()) {
        VR_SetError("OpenGL FBO extensions missing (cannot create VR eye targets)");
        return 0;
    }

    if (!VR_LoadRuntime())
        return 0;

    /* Global OpenXR functions (instance == XR_NULL_HANDLE) */
    if (!VR_LoadProc("xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&g_vr.xrEnumerateInstanceExtensionProperties)
        || !VR_LoadProc("xrCreateInstance", (PFN_xrVoidFunction *)&g_vr.xrCreateInstance)) {
        VR_SetError("OpenXR runtime missing xrCreateInstance");
        GL_VR_Shutdown();
        return 0;
    }

    /* Check XR_KHR_opengl_enable extension support */
    {
        uint32_t ext_count = 0, i;
        int has_gl = 0;
        XrExtensionProperties *exts = NULL;

        res = g_vr.xrEnumerateInstanceExtensionProperties(NULL, 0, &ext_count, NULL);
        if (XR_FAILED(res) || ext_count == 0) {
            VR_SetError("xrEnumerateInstanceExtensionProperties failed (%d)", (int)res);
            GL_VR_Shutdown();
            return 0;
        }
        exts = (XrExtensionProperties *)calloc(ext_count, sizeof(XrExtensionProperties));
        if (!exts) {
            VR_SetError("Out of memory enumerating OpenXR extensions");
            GL_VR_Shutdown();
            return 0;
        }
        for (i = 0; i < ext_count; i++)
            exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
        res = g_vr.xrEnumerateInstanceExtensionProperties(NULL, ext_count, &ext_count, exts);
        if (XR_SUCCEEDED(res)) {
            for (i = 0; i < ext_count; i++) {
                if (strcmp(exts[i].extensionName, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME) == 0) {
                    has_gl = 1;
                    break;
                }
            }
        }
        free(exts);
        if (!has_gl) {
            VR_SetError("OpenXR runtime does not support %s", XR_KHR_OPENGL_ENABLE_EXTENSION_NAME);
            GL_VR_Shutdown();
            return 0;
        }
    }

    /* Create XrInstance */
    {
        const char *ext_names[1] = { XR_KHR_OPENGL_ENABLE_EXTENSION_NAME };
        XrInstanceCreateInfo ici;
        memset(&ici, 0, sizeof(ici));
        ici.type = XR_TYPE_INSTANCE_CREATE_INFO;
        _snprintf(ici.applicationInfo.applicationName, sizeof(ici.applicationInfo.applicationName), "Kingpin KPX");
        ici.applicationInfo.applicationVersion = 1;
        _snprintf(ici.applicationInfo.engineName, sizeof(ici.applicationInfo.engineName), "KPX");
        ici.applicationInfo.engineVersion = 1;
        ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        ici.enabledExtensionCount = 1;
        ici.enabledExtensionNames = ext_names;

        res = g_vr.xrCreateInstance(&ici, &g_vr.instance);
        if (XR_FAILED(res)) {
            VR_SetError("xrCreateInstance failed (%d) - is SteamVR running?", (int)res);
            GL_VR_Shutdown();
            return 0;
        }
    }

    /* Resolve instance functions */
    if (!VR_LoadProc("xrDestroyInstance", (PFN_xrVoidFunction *)&g_vr.xrDestroyInstance)
        || !VR_LoadProc("xrGetInstanceProperties", (PFN_xrVoidFunction *)&g_vr.xrGetInstanceProperties)
        || !VR_LoadProc("xrPollEvent", (PFN_xrVoidFunction *)&g_vr.xrPollEvent)
        || !VR_LoadProc("xrGetSystem", (PFN_xrVoidFunction *)&g_vr.xrGetSystem)
        || !VR_LoadProc("xrGetSystemProperties", (PFN_xrVoidFunction *)&g_vr.xrGetSystemProperties)
        || !VR_LoadProc("xrEnumerateViewConfigurationViews", (PFN_xrVoidFunction *)&g_vr.xrEnumerateViewConfigurationViews)
        || !VR_LoadProc("xrEnumerateEnvironmentBlendModes", (PFN_xrVoidFunction *)&g_vr.xrEnumerateEnvironmentBlendModes)
        || !VR_LoadProc("xrGetOpenGLGraphicsRequirementsKHR", (PFN_xrVoidFunction *)&g_vr.xrGetOpenGLGraphicsRequirementsKHR)
        || !VR_LoadProc("xrCreateSession", (PFN_xrVoidFunction *)&g_vr.xrCreateSession)
        || !VR_LoadProc("xrDestroySession", (PFN_xrVoidFunction *)&g_vr.xrDestroySession)
        || !VR_LoadProc("xrBeginSession", (PFN_xrVoidFunction *)&g_vr.xrBeginSession)
        || !VR_LoadProc("xrEndSession", (PFN_xrVoidFunction *)&g_vr.xrEndSession)
        || !VR_LoadProc("xrCreateReferenceSpace", (PFN_xrVoidFunction *)&g_vr.xrCreateReferenceSpace)
        || !VR_LoadProc("xrDestroySpace", (PFN_xrVoidFunction *)&g_vr.xrDestroySpace)
        || !VR_LoadProc("xrLocateSpace", (PFN_xrVoidFunction *)&g_vr.xrLocateSpace)
        || !VR_LoadProc("xrEnumerateSwapchainFormats", (PFN_xrVoidFunction *)&g_vr.xrEnumerateSwapchainFormats)
        || !VR_LoadProc("xrCreateSwapchain", (PFN_xrVoidFunction *)&g_vr.xrCreateSwapchain)
        || !VR_LoadProc("xrDestroySwapchain", (PFN_xrVoidFunction *)&g_vr.xrDestroySwapchain)
        || !VR_LoadProc("xrEnumerateSwapchainImages", (PFN_xrVoidFunction *)&g_vr.xrEnumerateSwapchainImages)
        || !VR_LoadProc("xrAcquireSwapchainImage", (PFN_xrVoidFunction *)&g_vr.xrAcquireSwapchainImage)
        || !VR_LoadProc("xrWaitSwapchainImage", (PFN_xrVoidFunction *)&g_vr.xrWaitSwapchainImage)
        || !VR_LoadProc("xrReleaseSwapchainImage", (PFN_xrVoidFunction *)&g_vr.xrReleaseSwapchainImage)
        || !VR_LoadProc("xrWaitFrame", (PFN_xrVoidFunction *)&g_vr.xrWaitFrame)
        || !VR_LoadProc("xrBeginFrame", (PFN_xrVoidFunction *)&g_vr.xrBeginFrame)
        || !VR_LoadProc("xrEndFrame", (PFN_xrVoidFunction *)&g_vr.xrEndFrame)
        || !VR_LoadProc("xrLocateViews", (PFN_xrVoidFunction *)&g_vr.xrLocateViews)) {
        VR_SetError("OpenXR runtime missing required core/OpenGL functions");
        GL_VR_Shutdown();
        return 0;
    }

    /* Query runtime name */
    {
        XrInstanceProperties ip;
        memset(&ip, 0, sizeof(ip));
        ip.type = XR_TYPE_INSTANCE_PROPERTIES;
        if (XR_SUCCEEDED(g_vr.xrGetInstanceProperties(g_vr.instance, &ip)) && ip.runtimeName[0]) {
            _snprintf(g_vr.runtime_name, sizeof(g_vr.runtime_name), "%s %u.%u.%u",
                      ip.runtimeName,
                      (unsigned)XR_VERSION_MAJOR(ip.runtimeVersion),
                      (unsigned)XR_VERSION_MINOR(ip.runtimeVersion),
                      (unsigned)XR_VERSION_PATCH(ip.runtimeVersion));
            g_vr.runtime_name[sizeof(g_vr.runtime_name) - 1] = '\0';
        }
    }

    /* Acquire HMD System */
    {
        XrSystemGetInfo sgi;
        XrSystemProperties sp;
        memset(&sgi, 0, sizeof(sgi));
        sgi.type = XR_TYPE_SYSTEM_GET_INFO;
        sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;

        res = g_vr.xrGetSystem(g_vr.instance, &sgi, &g_vr.system_id);
        if (XR_FAILED(res) || g_vr.system_id == XR_NULL_SYSTEM_ID) {
            VR_SetError("No VR headset detected (%d) - start SteamVR and wake headset", (int)res);
            GL_VR_Shutdown();
            return 0;
        }

        memset(&sp, 0, sizeof(sp));
        sp.type = XR_TYPE_SYSTEM_PROPERTIES;
        if (XR_SUCCEEDED(g_vr.xrGetSystemProperties(g_vr.instance, g_vr.system_id, &sp))) {
            _snprintf(g_vr.system_name, sizeof(g_vr.system_name), "%s", sp.systemName);
            g_vr.system_name[sizeof(g_vr.system_name) - 1] = '\0';
        }
    }

    /* Query environment blend mode (prefer OPAQUE) */
    {
        XrEnvironmentBlendMode modes[8];
        uint32_t mcount = 0, i;
        g_vr.blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        if (XR_SUCCEEDED(g_vr.xrEnumerateEnvironmentBlendModes(
                g_vr.instance, g_vr.system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                8, &mcount, modes)) && mcount > 0) {
            g_vr.blend_mode = modes[0];
            for (i = 0; i < mcount; i++) {
                if (modes[i] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE) {
                    g_vr.blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                    break;
                }
            }
        }
    }

    /* Mandatory per OpenXR spec BEFORE xrCreateSession */
    {
        XrGraphicsRequirementsOpenGLKHR reqs;
        memset(&reqs, 0, sizeof(reqs));
        reqs.type = XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR;
        res = g_vr.xrGetOpenGLGraphicsRequirementsKHR(g_vr.instance, g_vr.system_id, &reqs);
        if (XR_FAILED(res)) {
            VR_SetError("xrGetOpenGLGraphicsRequirementsKHR failed (%d)", (int)res);
            GL_VR_Shutdown();
            return 0;
        }
    }

    /* Create XrSession bound to the current OpenGL context */
#ifdef _WIN32
    {
        XrGraphicsBindingOpenGLWin32KHR glbind;
        XrSessionCreateInfo sci;
        HDC hdc = qwglGetCurrentDC ? qwglGetCurrentDC() : NULL;
        HGLRC hglrc = qwglGetCurrentContext ? qwglGetCurrentContext() : NULL;
        if (!hdc) hdc = glw_state.hDC;
        if (!hglrc) hglrc = glw_state.hGLRC;
        if (!hdc || !hglrc) {
            VR_SetError("No active Win32 OpenGL context available for OpenXR session");
            GL_VR_Shutdown();
            return 0;
        }

        memset(&glbind, 0, sizeof(glbind));
        glbind.type = XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR;
        glbind.hDC = hdc;
        glbind.hGLRC = hglrc;

        memset(&sci, 0, sizeof(sci));
        sci.type = XR_TYPE_SESSION_CREATE_INFO;
        sci.next = &glbind;
        sci.systemId = g_vr.system_id;

        res = g_vr.xrCreateSession(g_vr.instance, &sci, &g_vr.session);
        if (XR_FAILED(res)) {
            VR_SetError("xrCreateSession failed (%d)", (int)res);
            GL_VR_Shutdown();
            return 0;
        }
    }
#endif

    /* Create LOCAL and VIEW reference spaces */
    {
        XrReferenceSpaceCreateInfo rsci;
        memset(&rsci, 0, sizeof(rsci));
        rsci.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
        rsci.poseInReferenceSpace.orientation.w = 1.0f;

        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        res = g_vr.xrCreateReferenceSpace(g_vr.session, &rsci, &g_vr.local_space);
        if (XR_FAILED(res)) {
            VR_SetError("xrCreateReferenceSpace(LOCAL) failed (%d)", (int)res);
            GL_VR_Shutdown();
            return 0;
        }

        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        res = g_vr.xrCreateReferenceSpace(g_vr.session, &rsci, &g_vr.view_space);
        if (XR_FAILED(res)) {
            VR_SetError("xrCreateReferenceSpace(VIEW) failed (%d)", (int)res);
            GL_VR_Shutdown();
            return 0;
        }
    }

    /* Choose preferred GL color swapchain format (SRGB8_ALPHA8 preferred, RGBA8 fallback) */
    {
        uint32_t fmt_count = 0, i;
        int64_t fmts[64];
        g_vr.color_format = VRGL_SRGB8_ALPHA8;
        if (XR_SUCCEEDED(g_vr.xrEnumerateSwapchainFormats(g_vr.session, 64, &fmt_count, fmts)) && fmt_count > 0) {
            int found_srgb = 0, found_rgba = 0;
            for (i = 0; i < fmt_count; i++) {
                if (fmts[i] == VRGL_SRGB8_ALPHA8) found_srgb = 1;
                if (fmts[i] == VRGL_RGBA8)        found_rgba = 1;
            }
            if (found_srgb)      g_vr.color_format = VRGL_SRGB8_ALPHA8;
            else if (found_rgba) g_vr.color_format = VRGL_RGBA8;
            else                 g_vr.color_format = fmts[0];
        }
    }

    /* Query recommended stereo eye dimensions */
    cv_ss = ri.Cvar_Get("vr_supersample", "1.0", CVAR_ARCHIVE);
    if (cv_ss && cv_ss->value >= 0.5f && cv_ss->value <= 1.5f)
        ss = cv_ss->value;

    {
        XrViewConfigurationView views[2];
        uint32_t vcount = 0;
        int ew[2], eh[2], i;

        memset(views, 0, sizeof(views));
        views[0].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        views[1].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;

        res = g_vr.xrEnumerateViewConfigurationViews(
            g_vr.instance, g_vr.system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            2, &vcount, views);
        if (XR_FAILED(res) || vcount < 2) {
            VR_SetError("xrEnumerateViewConfigurationViews failed (%d, count=%u)", (int)res, (unsigned)vcount);
            GL_VR_Shutdown();
            return 0;
        }

        for (i = 0; i < 2; i++) {
            int w = (int)(views[i].recommendedImageRectWidth * ss + 0.5f);
            int h = (int)(views[i].recommendedImageRectHeight * ss + 0.5f);
            if (w < 320) w = 320;
            if (h < 320) h = 320;
            if (views[i].maxImageRectWidth > 0 && w > (int)views[i].maxImageRectWidth)
                w = (int)views[i].maxImageRectWidth;
            if (views[i].maxImageRectHeight > 0 && h > (int)views[i].maxImageRectHeight)
                h = (int)views[i].maxImageRectHeight;
            if (w > 4096) w = 4096;
            if (h > 4096) h = 4096;
            ew[i] = w & ~3;
            eh[i] = h & ~3;

            if (!VR_CreateSwapchain(&g_vr.eye_sc[i], ew[i], eh[i], g_vr.color_format)) {
                GL_VR_Shutdown();
                return 0;
            }
        }
    }

    /* Create dedicated transparent RGBA UI Quad swapchain + internal stationary-menu FBO */
    {
        int uw, uh;
        VR_CalcUISize(&uw, &uh);
        if (!VR_CreateSwapchain(&g_vr.ui_sc, uw, uh, g_vr.color_format)) {
            GL_VR_Shutdown();
            return 0;
        }

        /* Offscreen RGBA8 texture for stationary 3D menus drawn inside stereo eyes */
        qglGenTextures(1, &g_vr.menu_tex);
        qglBindTexture(GL_TEXTURE_2D, g_vr.menu_tex);
        gl_state.currenttextures[0] = (int)g_vr.menu_tex;
        qglTexImage2D(GL_TEXTURE_2D, 0, VRGL_RGBA8, uw, uh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, VRGL_CLAMP_TO_EDGE);
        qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, VRGL_CLAMP_TO_EDGE);
        qglBindTexture(GL_TEXTURE_2D, 0);
        gl_state.currenttextures[0] = 0;

        vr_glGenFramebuffers(1, &g_vr.menu_fbo);
        vr_glGenRenderbuffers(1, &g_vr.menu_depth_rb);
        vr_glBindRenderbuffer(VRGL_RENDERBUFFER, g_vr.menu_depth_rb);
        while (qglGetError() != GL_NO_ERROR)
            ;
        vr_glRenderbufferStorage(VRGL_RENDERBUFFER, VRGL_DEPTH24_STENCIL8, uw, uh);
        if (qglGetError() == GL_NO_ERROR) {
            g_vr.menu_has_stencil = 1;
        } else {
            vr_glRenderbufferStorage(VRGL_RENDERBUFFER, VRGL_DEPTH_COMPONENT24, uw, uh);
            g_vr.menu_has_stencil = 0;
        }
        vr_glBindRenderbuffer(VRGL_RENDERBUFFER, 0);

        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, g_vr.menu_fbo);
        vr_glFramebufferTexture2D(VRGL_FRAMEBUFFER, VRGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_vr.menu_tex, 0);
        vr_glFramebufferRenderbuffer(VRGL_FRAMEBUFFER,
                                     g_vr.menu_has_stencil ? VRGL_DEPTH_STENCIL_ATTACHMENT : VRGL_DEPTH_ATTACHMENT,
                                     VRGL_RENDERBUFFER, g_vr.menu_depth_rb);
        if (vr_glCheckFramebufferStatus(VRGL_FRAMEBUFFER) != VRGL_FRAMEBUFFER_COMPLETE) {
            vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
            VR_SetError("VR stationary menu FBO incomplete (%dx%d)", uw, uh);
            GL_VR_Shutdown();
            return 0;
        }
        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
        g_vr.menu_w = uw;
        g_vr.menu_h = uh;
    }

    g_vr.initialized = 1;
    g_vr.active = 1;
    g_vr.last_error[0] = '\0';

    /* Attach OpenXR 1.0 controller action sets (Index, Touch, Vive, WMR, Simple) */
    VR_InitActions();

    /* Disable desktop vsync so monitor refresh never throttles HMD xrWaitFrame() pacing */
    QGL_SetSwapInterval(0);

    /* Pump initial OpenXR events (SteamVR often posts IDLE -> READY immediately) */
    VR_PollEvents();

    return 1;
}

static int GL_VR_BeginFrame(kp_vr_frame_t *out)
{
    XrFrameWaitInfo fwi;
    XrFrameBeginInfo fbi;
    XrResult res;

    if (!out)
        return 0;
    memset(out, 0, sizeof(*out));
    if (!g_vr.active)
        return 0;

    g_vr.frame_begun = 0;
    g_vr.views_valid = 0;
    g_vr.eye_rendered[0] = 0;
    g_vr.eye_rendered[1] = 0;
    g_vr.ui_rendered = 0;
    g_vr.ui_is_stationary = 0;
    g_vr.menu_ready = 0;
    g_vr.mirror_blitted = 0;
    g_vr.current_eye = -1;
    g_vr.current_ui = 0;
    g_vr.current_fbo = 0;

    VR_PollEvents();

    out->session_lost = g_vr.session_lost;
    out->eye_width = g_vr.eye_sc[0].width;
    out->eye_height = g_vr.eye_sc[0].height;
    out->ui_width = g_vr.ui_sc.width;
    out->ui_height = g_vr.ui_sc.height;

    if (g_vr.session_lost || !g_vr.session_running) {
#ifdef _WIN32
        if (!g_vr.session_lost)
            Sleep(4);
#endif
        return 1;
    }

    out->session_active = 1;

    memset(&fwi, 0, sizeof(fwi));
    fwi.type = XR_TYPE_FRAME_WAIT_INFO;
    memset(&g_vr.frame_state, 0, sizeof(g_vr.frame_state));
    g_vr.frame_state.type = XR_TYPE_FRAME_STATE;

    res = g_vr.xrWaitFrame(g_vr.session, &fwi, &g_vr.frame_state);
    if (XR_FAILED(res)) {
        if (res == XR_ERROR_SESSION_LOST || res == XR_ERROR_INSTANCE_LOST)
            g_vr.session_lost = 1;
        out->session_lost = g_vr.session_lost;
        return 0;
    }

    memset(&fbi, 0, sizeof(fbi));
    fbi.type = XR_TYPE_FRAME_BEGIN_INFO;
    res = g_vr.xrBeginFrame(g_vr.session, &fbi);
    if (XR_FAILED(res)) {
        if (res == XR_ERROR_SESSION_LOST || res == XR_ERROR_INSTANCE_LOST)
            g_vr.session_lost = 1;
        out->session_lost = g_vr.session_lost;
        return 0;
    }
    g_vr.frame_begun = 1;
    out->should_render = g_vr.frame_state.shouldRender ? 1 : 0;

    if (g_vr.frame_state.shouldRender) {
        XrViewLocateInfo vli;
        XrViewState vs;
        uint32_t vcount = 0;
        int i;

        memset(&vli, 0, sizeof(vli));
        vli.type = XR_TYPE_VIEW_LOCATE_INFO;
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = g_vr.frame_state.predictedDisplayTime;
        vli.space = g_vr.local_space;

        memset(&vs, 0, sizeof(vs));
        vs.type = XR_TYPE_VIEW_STATE;

        memset(g_vr.xr_views, 0, sizeof(g_vr.xr_views));
        g_vr.xr_views[0].type = XR_TYPE_VIEW;
        g_vr.xr_views[1].type = XR_TYPE_VIEW;

        res = g_vr.xrLocateViews(g_vr.session, &vli, &vs, 2, &vcount, g_vr.xr_views);
        if (XR_SUCCEEDED(res) && vcount == 2
            && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)
            && (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
            g_vr.views_valid = 1;
            out->poses_valid = 1;

            for (i = 0; i < 2; i++) {
                out->eyes[i].pose.ori.x = g_vr.xr_views[i].pose.orientation.x;
                out->eyes[i].pose.ori.y = g_vr.xr_views[i].pose.orientation.y;
                out->eyes[i].pose.ori.z = g_vr.xr_views[i].pose.orientation.z;
                out->eyes[i].pose.ori.w = g_vr.xr_views[i].pose.orientation.w;
                out->eyes[i].pose.pos.x = g_vr.xr_views[i].pose.position.x;
                out->eyes[i].pose.pos.y = g_vr.xr_views[i].pose.position.y;
                out->eyes[i].pose.pos.z = g_vr.xr_views[i].pose.position.z;
                out->eyes[i].fov.angle_left  = g_vr.xr_views[i].fov.angleLeft;
                out->eyes[i].fov.angle_right = g_vr.xr_views[i].fov.angleRight;
                out->eyes[i].fov.angle_up    = g_vr.xr_views[i].fov.angleUp;
                out->eyes[i].fov.angle_down  = g_vr.xr_views[i].fov.angleDown;
                out->eyes[i].width  = g_vr.eye_sc[i].width;
                out->eyes[i].height = g_vr.eye_sc[i].height;
            }

            /* Head midpoint pose (position = exact eye midpoint; orientation = left eye / VIEW space) */
            out->head_pose.pos.x = 0.5f * (out->eyes[0].pose.pos.x + out->eyes[1].pose.pos.x);
            out->head_pose.pos.y = 0.5f * (out->eyes[0].pose.pos.y + out->eyes[1].pose.pos.y);
            out->head_pose.pos.z = 0.5f * (out->eyes[0].pose.pos.z + out->eyes[1].pose.pos.z);
            out->head_pose.ori   = out->eyes[0].pose.ori;

            if (g_vr.recenter_pending
                && (g_vr.recenter_change_time <= 0
                    || g_vr.frame_state.predictedDisplayTime >= g_vr.recenter_change_time)) {
                out->recenter_requested = 1;
                g_vr.recenter_pending = 0;
                g_vr.recenter_change_time = 0;
            }
        }
    }

    VR_SyncControllers(out);

    return 1;
}

static int VR_AcquireSwapchain(vr_swapchain_t *sc)
{
    XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO, NULL };
    XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, NULL, XR_INFINITE_DURATION };
    uint32_t idx = 0;

    if (sc->handle == XR_NULL_HANDLE || sc->acquired)
        return 0;
    if (XR_FAILED(g_vr.xrAcquireSwapchainImage(sc->handle, &ai, &idx)))
        return 0;
    if (idx >= sc->image_count)
        idx = 0;
    if (XR_FAILED(g_vr.xrWaitSwapchainImage(sc->handle, &wi))) {
        XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO, NULL };
        g_vr.xrReleaseSwapchainImage(sc->handle, &rel);
        return 0;
    }
    sc->acquired = 1;
    sc->acquired_index = idx;
    return 1;
}

static void VR_ReleaseSwapchain(vr_swapchain_t *sc)
{
    if (sc->acquired && sc->handle != XR_NULL_HANDLE) {
        XrSwapchainImageReleaseInfo rel = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO, NULL };
        g_vr.xrReleaseSwapchainImage(sc->handle, &rel);
        sc->acquired = 0;
    }
}

static void VR_ResetGLForTarget(GLuint fbo, GLuint tex, GLuint depth_rb, int has_stencil,
                                int w, int h, float cr, float cg, float cb, float ca)
{
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, fbo);
    vr_glFramebufferTexture2D(VRGL_FRAMEBUFFER, VRGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    vr_glFramebufferRenderbuffer(VRGL_FRAMEBUFFER,
                                 has_stencil ? VRGL_DEPTH_STENCIL_ATTACHMENT : VRGL_DEPTH_ATTACHMENT,
                                 VRGL_RENDERBUFFER, depth_rb);

    qglDisable(VRGL_FRAMEBUFFER_SRGB);
    qglDisable(GL_SCISSOR_TEST);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglDepthMask(GL_TRUE);
    qglClearColor(cr, cg, cb, ca);
    qglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | (has_stencil ? GL_STENCIL_BUFFER_BIT : 0));

    gldepthmin = 0.0f;
    gldepthmax = 1.0f;
    qglDepthFunc(GL_LEQUAL);
    qglDepthRange(0.0, 1.0);

    if (glcaps.entry_points)
        GLV_Reset();
    GL_EnableMultitexture(false);
    GL_SelectTexture(GL_TEXTURE0_SGIS);
    qglBindTexture(GL_TEXTURE_2D, 0);
    gl_state.currenttextures[0] = 0;

    qglViewport(0, 0, w, h);
}

static int GL_VR_BeginEye(int eye)
{
    vr_swapchain_t *sc;

    if (!g_vr.active || !g_vr.frame_begun || !g_vr.views_valid || eye < 0 || eye > 1)
        return 0;

    sc = &g_vr.eye_sc[eye];
    if (!VR_AcquireSwapchain(sc))
        return 0;

    g_vr.current_eye = eye;
    g_vr.current_ui = 0;
    g_vr.current_fbo = sc->fbo;

    VR_ResetGLForTarget(sc->fbo, sc->images[sc->acquired_index].image, sc->depth_rb, sc->has_stencil,
                        sc->width, sc->height, 0.0f, 0.0f, 0.0f, 1.0f);
    return 1;
}

static void VR_BlitEyeToMirror(vr_swapchain_t *sc)
{
    int dw = vid.width;
    int dh = vid.height;
    int sx0 = 0, sy0 = 0, sx1 = sc->width, sy1 = sc->height;
    float src_aspect, dst_aspect;

    if (dw <= 0 || dh <= 0 || sc->width <= 0 || sc->height <= 0)
        return;

    /* Center-crop source eye vertically/horizontally to fill desktop mirror without stretching */
    src_aspect = (float)sc->width / (float)sc->height;
    dst_aspect = (float)dw / (float)dh;
    if (dst_aspect > src_aspect) {
        int crop_h = (int)((float)sc->width / dst_aspect + 0.5f);
        if (crop_h > 0 && crop_h < sc->height) {
            int pad = (sc->height - crop_h) / 2;
            sy0 = pad;
            sy1 = pad + crop_h;
        }
    } else if (dst_aspect < src_aspect) {
        int crop_w = (int)((float)sc->height * dst_aspect + 0.5f);
        if (crop_w > 0 && crop_w < sc->width) {
            int pad = (sc->width - crop_w) / 2;
            sx0 = pad;
            sx1 = pad + crop_w;
        }
    }

    qglDisable(VRGL_FRAMEBUFFER_SRGB);
    qglDisable(GL_SCISSOR_TEST);
    vr_glBindFramebuffer(VRGL_READ_FRAMEBUFFER, sc->fbo);
    vr_glBindFramebuffer(VRGL_DRAW_FRAMEBUFFER, 0);
    vr_glBlitFramebuffer(sx0, sy0, sx1, sy1, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
    g_vr.mirror_blitted = 1;
}

static void VR_CompositeUIToMirror(GLuint ui_tex);

/*
 * Draw the stationary menu/UI texture as a true 3D gravity-upright stereo quad inside the
 * currently bound VR eye FBO using the exact OpenXR LOCAL-space eye pose and asymmetric lens FOV.
 * Because the quad is locked strictly upright (up = +Y_local) in LOCAL space alongside the 3D
 * projection layer, head roll/tilt/yaw/lean NEVER tilts or drags the menu.
 */
static void VR_DrawStationaryMenuInEye(int eye)
{
    vr_swapchain_t *sc;
    kp_vr_quat_t q_eye, q_quad;
    kp_vr_vec3_t p_eye, r, u, b;
    kp_vr_vec3_t xr_r = { 1.0f, 0.0f, 0.0f };
    kp_vr_vec3_t xr_u = { 0.0f, 1.0f, 0.0f };
    kp_vr_vec3_t xr_b = { 0.0f, 0.0f, 1.0f };
    kp_vr_vec3_t qright, c;
    kp_vr_fov_t fov;
    double xmin, xmax, ymin, ymax;
    float mv[16];
    float w_m, h_m, hw, hh, aspect;
    float bl[3], br[3], tr[3], tl[3];

    if (!g_vr.menu_ready || !g_vr.menu_tex || !g_vr.views_valid || eye < 0 || eye > 1)
        return;

    sc = &g_vr.eye_sc[eye];
    if (!sc->acquired)
        return;

    w_m = g_vr.ui_params.width_m;
    if (w_m < 0.4f)  w_m = 0.4f;
    if (w_m > 12.0f) w_m = 12.0f;
    aspect = (vid.width > 0 && vid.height > 0) ? ((float)vid.height / (float)vid.width) : (9.0f / 16.0f);
    h_m = w_m * aspect;
    hw = 0.5f * w_m;
    hh = 0.5f * h_m;

    q_eye.x = g_vr.xr_views[eye].pose.orientation.x;
    q_eye.y = g_vr.xr_views[eye].pose.orientation.y;
    q_eye.z = g_vr.xr_views[eye].pose.orientation.z;
    q_eye.w = g_vr.xr_views[eye].pose.orientation.w;
    q_eye = KP_VR_QuatNormalize(q_eye);
    p_eye.x = g_vr.xr_views[eye].pose.position.x;
    p_eye.y = g_vr.xr_views[eye].pose.position.y;
    p_eye.z = g_vr.xr_views[eye].pose.position.z;

    r = KP_VR_QuatRotateVec(q_eye, xr_r);
    u = KP_VR_QuatRotateVec(q_eye, xr_u);
    b = KP_VR_QuatRotateVec(q_eye, xr_b);

    /* OpenGL column-major inverse eye pose matrix: LOCAL space -> eye camera space */
    mv[0]  = r.x;  mv[1]  = u.x;  mv[2]  = b.x;  mv[3]  = 0.0f;
    mv[4]  = r.y;  mv[5]  = u.y;  mv[6]  = b.y;  mv[7]  = 0.0f;
    mv[8]  = r.z;  mv[9]  = u.z;  mv[10] = b.z;  mv[11] = 0.0f;
    mv[12] = -(r.x * p_eye.x + r.y * p_eye.y + r.z * p_eye.z);
    mv[13] = -(u.x * p_eye.x + u.y * p_eye.y + u.z * p_eye.z);
    mv[14] = -(b.x * p_eye.x + b.y * p_eye.y + b.z * p_eye.z);
    mv[15] = 1.0f;

    /* Quad corners in LOCAL space: strictly gravity-upright (+Y up, zero roll/pitch) */
    q_quad = KP_VR_QuatNormalize(g_vr.ui_params.local_pose.ori);
    qright = KP_VR_QuatRotateVec(q_quad, xr_r);
    c = g_vr.ui_params.local_pose.pos;

    bl[0] = c.x - hw * qright.x;  bl[1] = c.y - hh;  bl[2] = c.z - hw * qright.z;
    br[0] = c.x + hw * qright.x;  br[1] = c.y - hh;  br[2] = c.z + hw * qright.z;
    tr[0] = c.x + hw * qright.x;  tr[1] = c.y + hh;  tr[2] = c.z + hw * qright.z;
    tl[0] = c.x - hw * qright.x;  tl[1] = c.y + hh;  tl[2] = c.z - hw * qright.z;

    fov.angle_left  = g_vr.xr_views[eye].fov.angleLeft;
    fov.angle_right = g_vr.xr_views[eye].fov.angleRight;
    fov.angle_up    = g_vr.xr_views[eye].fov.angleUp;
    fov.angle_down  = g_vr.xr_views[eye].fov.angleDown;
    KP_VR_FovToFrustumBounds(&fov, 0.05, &xmin, &xmax, &ymin, &ymax);

    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, sc->fbo);
    vr_glFramebufferTexture2D(VRGL_FRAMEBUFFER, VRGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                              sc->images[sc->acquired_index].image, 0);

    qglDisable(VRGL_FRAMEBUFFER_SRGB);
    qglDisable(GL_SCISSOR_TEST);
    qglDisable(GL_DEPTH_TEST);
    qglDisable(GL_CULL_FACE);
    qglDisable(GL_ALPHA_TEST);
    qglDisable(GL_FOG);
    qglDepthMask(GL_FALSE);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglViewport(0, 0, sc->width, sc->height);

    qglMatrixMode(GL_PROJECTION);
    qglLoadIdentity();
    qglFrustum(xmin, xmax, ymin, ymax, 0.05, 50.0);
    qglMatrixMode(GL_MODELVIEW);
    qglLoadMatrixf(mv);

    if (glcaps.entry_points)
        GLV_Reset();
    GL_EnableMultitexture(false);
    GL_SelectTexture(GL_TEXTURE0_SGIS);
    qglEnable(GL_TEXTURE_2D);
    qglBindTexture(GL_TEXTURE_2D, g_vr.menu_tex);
    gl_state.currenttextures[0] = (int)g_vr.menu_tex;
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                     g_vr.menu_has_mipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, VRGL_CLAMP_TO_EDGE);
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, VRGL_CLAMP_TO_EDGE);
    if (glcaps.max_anisotropy >= 2.0f) {
        float aniso = glcaps.max_anisotropy > 8.0f ? 8.0f : glcaps.max_anisotropy;
        qglTexParameterf(GL_TEXTURE_2D, VRGL_TEXTURE_MAX_ANISOTROPY, aniso);
    }

    qglEnable(GL_BLEND);
    qglBlendFunc(vr_glBlendFuncSeparate ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    GL_TexEnv(GL_MODULATE);
    qglColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    qglBegin(GL_QUADS);
    qglTexCoord2f(0.0f, 0.0f); qglVertex3fv(bl);
    qglTexCoord2f(1.0f, 0.0f); qglVertex3fv(br);
    qglTexCoord2f(1.0f, 1.0f); qglVertex3fv(tr);
    qglTexCoord2f(0.0f, 1.0f); qglVertex3fv(tl);
    qglEnd();

    /* Draw LOCAL-space controller pointer laser directly onto the stationary menu quad */
    if (g_vr.menu_laser.enabled) {
        kp_vr_vec3_t s = g_vr.menu_laser.start_xr;
        kp_vr_vec3_t e = g_vr.menu_laser.end_xr;
        kp_vr_vec3_t d, side1, side2;
        float len, bw = 0.004f;
        float lr = g_vr.menu_laser.rgba[0];
        float lg = g_vr.menu_laser.rgba[1];
        float lb = g_vr.menu_laser.rgba[2];
        float la = g_vr.menu_laser.rgba[3];

        d.x = e.x - s.x; d.y = e.y - s.y; d.z = e.z - s.z;
        len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len > 0.01f) {
            kp_vr_vec3_t up_ref = { 0.0f, 1.0f, 0.0f };
            float inv = 1.0f / len;
            float slen;
            d.x *= inv; d.y *= inv; d.z *= inv;
            if (fabsf(d.y) > 0.95f) {
                up_ref.x = 1.0f; up_ref.y = 0.0f; up_ref.z = 0.0f;
            }
            side1.x = d.y * up_ref.z - d.z * up_ref.y;
            side1.y = d.z * up_ref.x - d.x * up_ref.z;
            side1.z = d.x * up_ref.y - d.y * up_ref.x;
            slen = sqrtf(side1.x * side1.x + side1.y * side1.y + side1.z * side1.z);
            if (slen > 1e-5f) {
                side1.x /= slen; side1.y /= slen; side1.z /= slen;
            }
            side2.x = d.y * side1.z - d.z * side1.y;
            side2.y = d.z * side1.x - d.x * side1.z;
            side2.z = d.x * side1.y - d.y * side1.x;

            qglDisable(GL_TEXTURE_2D);
            qglBlendFunc(GL_SRC_ALPHA, GL_ONE);
            qglColor4f(lr, lg, lb, la * 0.75f);
            qglBegin(GL_QUADS);
            qglVertex3f(s.x - side1.x * bw, s.y - side1.y * bw, s.z - side1.z * bw);
            qglVertex3f(s.x + side1.x * bw, s.y + side1.y * bw, s.z + side1.z * bw);
            qglVertex3f(e.x + side1.x * bw * 0.5f, e.y + side1.y * bw * 0.5f, e.z + side1.z * bw * 0.5f);
            qglVertex3f(e.x - side1.x * bw * 0.5f, e.y - side1.y * bw * 0.5f, e.z - side1.z * bw * 0.5f);

            qglVertex3f(s.x - side2.x * bw, s.y - side2.y * bw, s.z - side2.z * bw);
            qglVertex3f(s.x + side2.x * bw, s.y + side2.y * bw, s.z + side2.z * bw);
            qglVertex3f(e.x + side2.x * bw * 0.5f, e.y + side2.y * bw * 0.5f, e.z + side2.z * bw * 0.5f);
            qglVertex3f(e.x - side2.x * bw * 0.5f, e.y - side2.y * bw * 0.5f, e.z - side2.z * bw * 0.5f);
            qglEnd();

            if (g_vr.menu_laser.hit_valid) {
                float ds = 0.018f;
                int seg;
                qglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                qglColor4f(lr, lg, lb, 0.95f);
                qglBegin(GL_TRIANGLE_FAN);
                qglVertex3f(e.x, e.y, e.z);
                for (seg = 0; seg <= 12; seg++) {
                    float a = (float)seg * (float)(2.0 * M_PI / 12.0);
                    float ca = cosf(a) * ds;
                    float sa = sinf(a) * ds;
                    qglVertex3f(e.x + qright.x * ca, e.y + sa, e.z + qright.z * ca);
                }
                qglEnd();
            }
            qglEnable(GL_TEXTURE_2D);
        }
    }

    qglDepthMask(GL_TRUE);
    qglDisable(GL_BLEND);
    GL_TexEnv(GL_REPLACE);
    qglBindTexture(GL_TEXTURE_2D, 0);
    gl_state.currenttextures[0] = 0;
}

static void VR_DrawComfortVignetteInEye(int eye)
{
    vr_swapchain_t *sc;
    float intensity = g_vr.vignette_intensity;
    float r_in, r_out = 1.48f;
    int seg;

    if (intensity <= 0.005f || eye < 0 || eye > 1)
        return;
    if (intensity > 1.0f)
        intensity = 1.0f;

    sc = &g_vr.eye_sc[eye];
    if (!sc->acquired)
        return;

    /* Shrink clear inner circle from 1.10 down to 0.48 NDC radius based on comfort strength */
    r_in = 1.12f - 0.64f * intensity;
    if (r_in < 0.38f)
        r_in = 0.38f;

    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, sc->fbo);
    vr_glFramebufferTexture2D(VRGL_FRAMEBUFFER, VRGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                              sc->images[sc->acquired_index].image, 0);

    qglDisable(VRGL_FRAMEBUFFER_SRGB);
    qglDisable(GL_SCISSOR_TEST);
    qglDisable(GL_DEPTH_TEST);
    qglDisable(GL_CULL_FACE);
    qglDisable(GL_ALPHA_TEST);
    qglDisable(GL_FOG);
    qglDisable(GL_TEXTURE_2D);
    qglDepthMask(GL_FALSE);
    qglViewport(0, 0, sc->width, sc->height);

    qglMatrixMode(GL_PROJECTION);
    qglLoadIdentity();
    qglMatrixMode(GL_MODELVIEW);
    qglLoadIdentity();

    if (glcaps.entry_points)
        GLV_Reset();
    qglEnable(GL_BLEND);
    qglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    qglShadeModel(GL_SMOOTH);

    qglBegin(GL_TRIANGLE_STRIP);
    for (seg = 0; seg <= 32; seg++) {
        float a = (float)seg * (float)(2.0 * M_PI / 32.0);
        float c = cosf(a), s = sinf(a);
        qglColor4f(0.0f, 0.0f, 0.0f, 0.0f);
        qglVertex2f(c * r_in, s * r_in);
        qglColor4f(0.0f, 0.0f, 0.0f, 0.96f * intensity);
        qglVertex2f(c * r_out, s * r_out);
    }
    qglEnd();

    qglShadeModel(GL_FLAT);
    qglDisable(GL_BLEND);
    qglEnable(GL_TEXTURE_2D);
    qglDepthMask(GL_TRUE);
    qglColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

static void GL_VR_EndEye(int eye)
{
    vr_swapchain_t *sc;

    if (!g_vr.active || eye < 0 || eye > 1)
        return;
    sc = &g_vr.eye_sc[eye];
    if (!sc->acquired)
        return;

    g_vr.current_eye = -1;
    g_vr.current_fbo = 0;

    /* Blit left eye to desktop mirror BEFORE drawing 3D menu quad into eye (so mirror gets
     * clean world + flat clickable 2D menu overlay, while HMD gets true 3D stereo menu). */
    if (eye == 0) {
        VR_BlitEyeToMirror(sc);
        if (g_vr.menu_ready)
            VR_CompositeUIToMirror(g_vr.menu_tex);
    }

    if (g_vr.menu_ready)
        VR_DrawStationaryMenuInEye(eye);
    if (g_vr.vignette_intensity > 0.005f)
        VR_DrawComfortVignetteInEye(eye);

    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
    VR_ReleaseSwapchain(sc);
    g_vr.eye_rendered[eye] = 1;
}

static int GL_VR_BeginUI(int stationary)
{
    if (!g_vr.active || !g_vr.frame_begun)
        return 0;

    if (stationary) {
        if (!g_vr.menu_fbo || !g_vr.menu_tex)
            return 0;
        g_vr.current_eye = -1;
        g_vr.current_ui = 1;
        g_vr.ui_is_stationary = 1;
        g_vr.menu_ready = 0;
        g_vr.current_fbo = g_vr.menu_fbo;

        VR_ResetGLForTarget(g_vr.menu_fbo, g_vr.menu_tex, g_vr.menu_depth_rb, g_vr.menu_has_stencil,
                            g_vr.menu_w, g_vr.menu_h, 0.0f, 0.0f, 0.0f, 0.0f);
        R_SetGL2D();
        return 1;
    }

    {
        vr_swapchain_t *sc = &g_vr.ui_sc;
        if (!VR_AcquireSwapchain(sc))
            return 0;

        g_vr.current_eye = -1;
        g_vr.current_ui = 1;
        g_vr.ui_is_stationary = 0;
        g_vr.current_fbo = sc->fbo;

        /* Clear to fully transparent (alpha = 0) so the 3D VR world shows behind the HUD quad */
        VR_ResetGLForTarget(sc->fbo, sc->images[sc->acquired_index].image, sc->depth_rb, sc->has_stencil,
                            sc->width, sc->height, 0.0f, 0.0f, 0.0f, 0.0f);
        R_SetGL2D();
        return 1;
    }
}

static void VR_CompositeUIToMirror(GLuint ui_tex)
{
    if (vid.width <= 0 || vid.height <= 0 || ui_tex == 0)
        return;

    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
    qglDisable(VRGL_FRAMEBUFFER_SRGB);
    qglDisable(GL_SCISSOR_TEST);
    qglDisable(GL_DEPTH_TEST);
    qglDisable(GL_CULL_FACE);
    qglDisable(GL_ALPHA_TEST);
    qglViewport(0, 0, vid.width, vid.height);
    qglMatrixMode(GL_PROJECTION);
    qglLoadIdentity();
    qglOrtho(0, vid.width, vid.height, 0, -1, 1);
    qglMatrixMode(GL_MODELVIEW);
    qglLoadIdentity();

    if (glcaps.entry_points)
        GLV_Reset();
    GL_EnableMultitexture(false);
    GL_SelectTexture(GL_TEXTURE0_SGIS);
    qglEnable(GL_TEXTURE_2D);
    qglBindTexture(GL_TEXTURE_2D, ui_tex);
    gl_state.currenttextures[0] = (int)ui_tex;
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    qglEnable(GL_BLEND);
    /* UI quad texture holds premultiplied RGBA when glBlendFuncSeparate was active */
    qglBlendFunc(vr_glBlendFuncSeparate ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    GL_TexEnv(GL_MODULATE);
    qglColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    /* OpenGL FBO v=1 is screen top (y=0), v=0 is screen bottom (y=vid.height) */
    qglBegin(GL_QUADS);
    qglTexCoord2f(0.0f, 1.0f); qglVertex2f(0.0f, 0.0f);
    qglTexCoord2f(1.0f, 1.0f); qglVertex2f((float)vid.width, 0.0f);
    qglTexCoord2f(1.0f, 0.0f); qglVertex2f((float)vid.width, (float)vid.height);
    qglTexCoord2f(0.0f, 0.0f); qglVertex2f(0.0f, (float)vid.height);
    qglEnd();

    qglDisable(GL_BLEND);
    GL_TexEnv(GL_REPLACE);
    qglBindTexture(GL_TEXTURE_2D, 0);
    gl_state.currenttextures[0] = 0;
}

static void GL_VR_EndUI(const kp_vr_ui_params_t *ui_params)
{
    if (!g_vr.active || !g_vr.current_ui)
        return;

    if (ui_params) {
        g_vr.ui_params = *ui_params;
    } else {
        memset(&g_vr.ui_params, 0, sizeof(g_vr.ui_params));
        g_vr.ui_params.follow_mode = 1;
        g_vr.ui_params.distance_m = 2.2f;
        g_vr.ui_params.width_m = 2.0f;
    }

    g_vr.current_ui = 0;
    g_vr.current_fbo = 0;
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);

    if (g_vr.ui_is_stationary) {
        if (vr_glGenerateMipmap && g_vr.menu_tex) {
            qglBindTexture(GL_TEXTURE_2D, g_vr.menu_tex);
            gl_state.currenttextures[0] = (int)g_vr.menu_tex;
            vr_glGenerateMipmap(GL_TEXTURE_2D);
            qglBindTexture(GL_TEXTURE_2D, 0);
            gl_state.currenttextures[0] = 0;
            g_vr.menu_has_mipmaps = 1;
        } else {
            g_vr.menu_has_mipmaps = 0;
        }
        g_vr.menu_ready = 1;
        return;
    }

    {
        vr_swapchain_t *sc = &g_vr.ui_sc;
        GLuint ui_tex;

        if (!sc->acquired)
            return;

        /* If we weren't in a 3D map (e.g. main menu/console), clear desktop mirror behind UI */
        if (!g_vr.mirror_blitted) {
            vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
            qglDisable(GL_SCISSOR_TEST);
            qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            qglClear(GL_COLOR_BUFFER_BIT);
            g_vr.mirror_blitted = 1;
        }

        /* Composite UI quad onto desktop mirror BEFORE releasing swapchain image */
        ui_tex = sc->images[sc->acquired_index].image;
        VR_CompositeUIToMirror(ui_tex);

        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
        VR_ReleaseSwapchain(sc);
        g_vr.ui_rendered = 1;
    }
}

static void GL_VR_EndFrame(int mirror_eye, int draw_mirror)
{
    XrCompositionLayerProjection proj;
    XrCompositionLayerProjectionView proj_views[2];
    XrCompositionLayerQuad quad;
    const XrCompositionLayerBaseHeader *layers[2];
    uint32_t layer_count = 0;
    XrFrameEndInfo fei;
    (void)mirror_eye;

    if (!g_vr.active)
        return;

    g_vr.current_eye = -1;
    g_vr.current_ui = 0;
    g_vr.current_fbo = 0;
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);

    if (g_vr.frame_begun) {
        if (g_vr.frame_state.shouldRender && g_vr.eye_rendered[0] && g_vr.eye_rendered[1] && g_vr.views_valid) {
            int i;
            memset(&proj, 0, sizeof(proj));
            memset(proj_views, 0, sizeof(proj_views));
            for (i = 0; i < 2; i++) {
                proj_views[i].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                proj_views[i].pose = g_vr.xr_views[i].pose;
                proj_views[i].fov  = g_vr.xr_views[i].fov;
                proj_views[i].subImage.swapchain = g_vr.eye_sc[i].handle;
                proj_views[i].subImage.imageRect.offset.x = 0;
                proj_views[i].subImage.imageRect.offset.y = 0;
                proj_views[i].subImage.imageRect.extent.width  = g_vr.eye_sc[i].width;
                proj_views[i].subImage.imageRect.extent.height = g_vr.eye_sc[i].height;
                proj_views[i].subImage.imageArrayIndex = 0;
            }
            proj.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
            proj.layerFlags = 0;
            proj.space = g_vr.local_space;
            proj.viewCount = 2;
            proj.views = proj_views;
            layers[layer_count++] = (const XrCompositionLayerBaseHeader *)&proj;
        }

        if (g_vr.frame_state.shouldRender && g_vr.ui_rendered && !g_vr.menu_ready) {
            float dist = g_vr.ui_params.distance_m;
            float w_m  = g_vr.ui_params.width_m;
            float aspect = (vid.width > 0 && vid.height > 0) ? ((float)vid.height / (float)vid.width) : (9.0f / 16.0f);

            if (dist < 0.5f) dist = 0.5f;
            if (dist > 8.0f) dist = 8.0f;
            if (w_m < 0.4f)  w_m = 0.4f;
            if (w_m > 12.0f) w_m = 12.0f;

            memset(&quad, 0, sizeof(quad));
            quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
            quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            if (!vr_glBlendFuncSeparate)
                quad.layerFlags |= XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quad.subImage.swapchain = g_vr.ui_sc.handle;
            quad.subImage.imageRect.offset.x = 0;
            quad.subImage.imageRect.offset.y = 0;
            quad.subImage.imageRect.extent.width  = g_vr.ui_sc.width;
            quad.subImage.imageRect.extent.height = g_vr.ui_sc.height;
            quad.subImage.imageArrayIndex = 0;
            quad.size.width  = w_m;
            quad.size.height = w_m * aspect;

            if (g_vr.ui_params.follow_mode == 1) {
                /* Head-locked in VIEW space, centered straight ahead */
                quad.space = g_vr.view_space;
                quad.pose.orientation.x = 0.0f;
                quad.pose.orientation.y = 0.0f;
                quad.pose.orientation.z = 0.0f;
                quad.pose.orientation.w = 1.0f;
                quad.pose.position.x = 0.0f;
                quad.pose.position.y = 0.0f;
                quad.pose.position.z = -dist;
            } else {
                /* Horizon-locked in LOCAL space */
                quad.space = g_vr.local_space;
                quad.pose.orientation.x = g_vr.ui_params.local_pose.ori.x;
                quad.pose.orientation.y = g_vr.ui_params.local_pose.ori.y;
                quad.pose.orientation.z = g_vr.ui_params.local_pose.ori.z;
                quad.pose.orientation.w = g_vr.ui_params.local_pose.ori.w;
                quad.pose.position.x = g_vr.ui_params.local_pose.pos.x;
                quad.pose.position.y = g_vr.ui_params.local_pose.pos.y;
                quad.pose.position.z = g_vr.ui_params.local_pose.pos.z;
            }

            layers[layer_count++] = (const XrCompositionLayerBaseHeader *)&quad;
        }

        memset(&fei, 0, sizeof(fei));
        fei.type = XR_TYPE_FRAME_END_INFO;
        fei.displayTime = g_vr.frame_state.predictedDisplayTime;
        fei.environmentBlendMode = g_vr.blend_mode;
        fei.layerCount = layer_count;
        fei.layers = layer_count > 0 ? layers : NULL;

        g_vr.xrEndFrame(g_vr.session, &fei);
        g_vr.frame_begun = 0;
    }

    /* Re-sync GL state after OpenXR compositor submission */
    vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
    if (glcaps.entry_points)
        GLV_Reset();
    gl_state.currenttextures[0] = 0;

    /* Fallback mirror composite if stationary menu rendered while eye poses weren't valid yet */
    if (draw_mirror && !g_vr.mirror_blitted && g_vr.menu_ready && g_vr.menu_tex) {
        vr_glBindFramebuffer(VRGL_FRAMEBUFFER, 0);
        qglDisable(GL_SCISSOR_TEST);
        qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        qglClear(GL_COLOR_BUFFER_BIT);
        VR_CompositeUIToMirror(g_vr.menu_tex);
        g_vr.mirror_blitted = 1;
    }

    /* Present desktop mirror window (non-blocking since swap interval = 0 in VR) */
    if (draw_mirror && g_vr.mirror_blitted) {
        glimp->EndFrame();
    }
}

static void GL_VR_GetStatus(kp_vr_status_t *out)
{
    int h;
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->active = g_vr.active;
    out->session_state = (int)g_vr.session_state;
    out->controllers_ready = g_vr.actions_ready;
    out->hand_tracked[0] = g_vr.hand_tracked[0];
    out->hand_tracked[1] = g_vr.hand_tracked[1];
    out->eye_width = g_vr.eye_sc[0].width;
    out->eye_height = g_vr.eye_sc[0].height;
    out->ui_width = g_vr.ui_sc.width;
    out->ui_height = g_vr.ui_sc.height;
    _snprintf(out->runtime_name, sizeof(out->runtime_name), "%s", g_vr.runtime_name);
    _snprintf(out->system_name, sizeof(out->system_name), "%s", g_vr.system_name);
    _snprintf(out->manifest_path, sizeof(out->manifest_path), "%s", g_vr.manifest_path);
    for (h = 0; h < 2; h++)
        _snprintf(out->interaction_profile[h], sizeof(out->interaction_profile[h]), "%s", g_vr.interaction_profile[h]);
    _snprintf(out->last_error, sizeof(out->last_error), "%s", g_vr.last_error);
}

static void GL_VR_SetLaser(const kp_vr_laser_t *laser)
{
    if (!laser) {
        memset(&g_vr.laser, 0, sizeof(g_vr.laser));
        return;
    }
    g_vr.laser = *laser;
}

static void GL_VR_SetMenuLaser(const kp_vr_menu_laser_t *menu_laser)
{
    if (!menu_laser) {
        memset(&g_vr.menu_laser, 0, sizeof(g_vr.menu_laser));
        return;
    }
    g_vr.menu_laser = *menu_laser;
}

static void GL_VR_SetVignette(float intensity)
{
    if (intensity < 0.0f) intensity = 0.0f;
    if (intensity > 1.0f) intensity = 1.0f;
    g_vr.vignette_intensity = intensity;
}

static void GL_VR_TriggerHaptic(int hand, float amplitude, float duration_sec, float frequency_hz)
{
    XrHapticActionInfo hai;
    XrHapticVibration vib;

    if (!g_vr.active || !g_vr.actions_ready || !g_vr.xrApplyHapticFeedback)
        return;
    if (g_vr.session_state != XR_SESSION_STATE_FOCUSED)
        return;
    if (hand < 0 || hand > 1 || g_vr.hand_paths[hand] == XR_NULL_PATH || g_vr.act_haptic == XR_NULL_HANDLE)
        return;

    if (amplitude <= 0.0f)
        return;
    if (amplitude > 1.0f)
        amplitude = 1.0f;
    if (duration_sec < 0.005f)
        duration_sec = 0.005f;
    if (duration_sec > 1.0f)
        duration_sec = 1.0f;

    memset(&hai, 0, sizeof(hai));
    hai.type = XR_TYPE_HAPTIC_ACTION_INFO;
    hai.action = g_vr.act_haptic;
    hai.subactionPath = g_vr.hand_paths[hand];

    memset(&vib, 0, sizeof(vib));
    vib.type = XR_TYPE_HAPTIC_VIBRATION;
    vib.duration = (XrDuration)((double)duration_sec * 1e9);
    vib.frequency = (frequency_hz > 0.0f) ? frequency_hz : XR_FREQUENCY_UNSPECIFIED;
    vib.amplitude = amplitude;

    g_vr.xrApplyHapticFeedback(g_vr.session, &hai, (const XrHapticBaseHeader *)&vib);
}

static void GL_VR_SetCrosshair(const kp_vr_crosshair_t *ch)
{
    if (!ch) {
        memset(&g_vr.crosshair, 0, sizeof(g_vr.crosshair));
        return;
    }
    g_vr.crosshair = *ch;
    g_vr.crosshair.pic[sizeof(g_vr.crosshair.pic) - 1] = '\0';
}

void GL_VR_DrawWorldCrosshair(void)
{
    extern qboolean R_FogOn(void);
    image_t *img;
    vec3_t to_ch, bl, tl, tr, br;
    float dist, hw, hh;
    float r, g, b, a;
    qboolean fog_on;

    if (!g_vr.active || !GL_VR_EyeActive() || !g_vr.crosshair.enabled)
        return;
    if (r_newrefdef.rdflags & RDF_NOWORLDMODEL)
        return;

    img = g_vr.crosshair.pic[0] ? Draw_FindPic(g_vr.crosshair.pic) : NULL;
    if (!img)
        return;

    VectorSubtract(g_vr.crosshair.origin, r_origin, to_ch);
    dist = VectorLength(to_ch);
    if (dist < 4.0f)
        return;
    if (DotProduct(to_ch, vpn) <= 0.0f)
        return;

    hw = dist * g_vr.crosshair.size_rad;
    hh = hw * ((img->width > 0 && img->height > 0) ? ((float)img->height / (float)img->width) : 1.0f);

    VectorMA(g_vr.crosshair.origin, -hw, vright, bl); VectorMA(bl, -hh, vup, bl);
    VectorMA(g_vr.crosshair.origin, -hw, vright, tl); VectorMA(tl,  hh, vup, tl);
    VectorMA(g_vr.crosshair.origin,  hw, vright, tr); VectorMA(tr,  hh, vup, tr);
    VectorMA(g_vr.crosshair.origin,  hw, vright, br); VectorMA(br, -hh, vup, br);

    r = g_vr.crosshair.rgba[0];
    g = g_vr.crosshair.rgba[1];
    b = g_vr.crosshair.rgba[2];
    a = g_vr.crosshair.rgba[3];
    fog_on = R_FogOn();

    FX_Begin("vr_crosshair");
    if (fog_on)
        FX_Disable(GL_FOG);
    FX_Disable(GL_DEPTH_TEST);
    FX_Disable(GL_CULL_FACE);
    FX_Disable(GL_ALPHA_TEST);
    FX_DepthMask(0);
    FX_Enable(GL_TEXTURE_2D);
    FX_Enable(GL_BLEND);
    FX_BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    FX_TexEnv(GL_MODULATE);
    FX_Bind(img->texnum);
    FX_Color4f(r, g, b, a);
    FX_BeginPrim(FXP_QUADIDX, FXV_F);
    FX_TexCoord2f(img->sl, img->th); FX_Vertex3fv(bl);
    FX_TexCoord2f(img->sl, img->tl); FX_Vertex3fv(tl);
    FX_TexCoord2f(img->sh, img->tl); FX_Vertex3fv(tr);
    FX_TexCoord2f(img->sh, img->th); FX_Vertex3fv(br);
    FX_EndPrim();
    FX_DepthMask(1);
    FX_Enable(GL_DEPTH_TEST);
    FX_Disable(GL_BLEND);
    FX_Enable(GL_CULL_FACE);
    FX_TexEnv(GL_REPLACE);
    FX_Color4f(1.0f, 1.0f, 1.0f, 1.0f);
    if (fog_on)
        FX_Enable(GL_FOG);
    FX_End();
}

void GL_VR_DrawControllerVisuals(void)
{
    extern qboolean R_FogOn(void);
    qboolean fog_on;

    if (!g_vr.active || !GL_VR_EyeActive())
        return;
    if (!g_vr.laser.enabled && !g_vr.laser.offhand_enabled)
        return;
    if (r_newrefdef.rdflags & RDF_NOWORLDMODEL)
        return;

    fog_on = R_FogOn();
    FX_Begin("vr_controllers");
    if (fog_on)
        FX_Disable(GL_FOG);
    FX_Enable(GL_DEPTH_TEST);
    FX_Disable(GL_CULL_FACE);
    FX_Disable(GL_ALPHA_TEST);
    FX_Disable(GL_TEXTURE_2D);
    FX_DepthMask(0);
    FX_Enable(GL_BLEND);

    /* 1. 3D Weapon Laser Sight + Target Dot */
    if (g_vr.laser.enabled) {
        vec3_t dir, s1, s2, up_ref, v0, v1, v2, v3;
        float len, bw0 = 0.22f, bw1 = 0.14f;
        float r = g_vr.laser.rgba[0];
        float g = g_vr.laser.rgba[1];
        float b = g_vr.laser.rgba[2];
        float a = g_vr.laser.rgba[3];

        VectorSubtract(g_vr.laser.end, g_vr.laser.start, dir);
        len = VectorLength(dir);
        if (len > 1.0f) {
            VectorScale(dir, 1.0f / len, dir);
            if (fabsf(dir[2]) < 0.95f)
                VectorSet(up_ref, 0.0f, 0.0f, 1.0f);
            else
                VectorSet(up_ref, 1.0f, 0.0f, 0.0f);
            CrossProduct(dir, up_ref, s1);
            VectorNormalize(s1);
            CrossProduct(dir, s1, s2);
            VectorNormalize(s2);

            FX_BlendFunc(GL_SRC_ALPHA, GL_ONE);
            FX_Color4f(r, g, b, a * 0.55f);
            FX_BeginPrim(FXP_QUADIDX, FXV_F);

            VectorMA(g_vr.laser.start, -bw0, s1, v0);
            VectorMA(g_vr.laser.start,  bw0, s1, v1);
            VectorMA(g_vr.laser.end,    bw1, s1, v2);
            VectorMA(g_vr.laser.end,   -bw1, s1, v3);
            FX_Vertex3fv(v0); FX_Vertex3fv(v1); FX_Vertex3fv(v2); FX_Vertex3fv(v3);

            VectorMA(g_vr.laser.start, -bw0, s2, v0);
            VectorMA(g_vr.laser.start,  bw0, s2, v1);
            VectorMA(g_vr.laser.end,    bw1, s2, v2);
            VectorMA(g_vr.laser.end,   -bw1, s2, v3);
            FX_Vertex3fv(v0); FX_Vertex3fv(v1); FX_Vertex3fv(v2); FX_Vertex3fv(v3);
            FX_EndPrim();

            if (g_vr.laser.hit_valid) {
                vec3_t to_dot, bl, tl, tr, br;
                float ddist, rad;
                VectorSubtract(g_vr.laser.end, r_origin, to_dot);
                ddist = VectorLength(to_dot);
                if (ddist > 4.0f && DotProduct(to_dot, vpn) > 0.0f) {
                    /* Pull dot slightly toward camera so it never z-fights against the hit wall */
                    vec3_t dot_pos;
                    VectorMA(g_vr.laser.end, -1.2f, dir, dot_pos);
                    rad = ddist * 0.0055f;
                    if (rad < 0.45f) rad = 0.45f;
                    if (rad > 5.0f)  rad = 5.0f;

                    FX_Color4f(r, g, b, a);
                    FX_BeginPrim(FXP_QUADIDX, FXV_F);
                    VectorMA(dot_pos, -rad, vright, bl); VectorMA(bl, -rad, vup, bl);
                    VectorMA(dot_pos, -rad, vright, tl); VectorMA(tl,  rad, vup, tl);
                    VectorMA(dot_pos,  rad, vright, tr); VectorMA(tr,  rad, vup, tr);
                    VectorMA(dot_pos,  rad, vright, br); VectorMA(br, -rad, vup, br);
                    FX_Vertex3fv(bl); FX_Vertex3fv(tl); FX_Vertex3fv(tr); FX_Vertex3fv(br);
                    FX_EndPrim();
                }
            }
        }
    }

    /* 2. Compact 3D Off-Hand Controller Marker (wrist chevron so off-hand position is always visible) */
    if (g_vr.laser.offhand_enabled) {
        vec3_t tip, back_l, back_r, back_u, back_d;
        float *p = g_vr.laser.offhand_pos;
        float *f = g_vr.laser.offhand_fwd;
        float *rt = g_vr.laser.offhand_right;
        float *u = g_vr.laser.offhand_up;

        VectorMA(p,  2.8f, f, tip);
        VectorMA(p, -1.2f, f, back_l); VectorMA(back_l, -1.1f, rt, back_l);
        VectorMA(p, -1.2f, f, back_r); VectorMA(back_r,  1.1f, rt, back_r);
        VectorMA(p, -1.2f, f, back_u); VectorMA(back_u,  0.9f, u,  back_u);
        VectorMA(p, -1.2f, f, back_d); VectorMA(back_d, -0.9f, u,  back_d);

        FX_BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        FX_Color4f(0.85f, 0.72f, 0.35f, 0.55f);
        FX_BeginPrim(FXP_QUADIDX, FXV_F);
        FX_Vertex3fv(tip); FX_Vertex3fv(back_r); FX_Vertex3fv(back_l); FX_Vertex3fv(tip);
        FX_Vertex3fv(tip); FX_Vertex3fv(back_u); FX_Vertex3fv(back_d); FX_Vertex3fv(tip);
        FX_EndPrim();
    }

    FX_DepthMask(1);
    FX_Enable(GL_TEXTURE_2D);
    FX_Disable(GL_BLEND);
    FX_Enable(GL_CULL_FACE);
    FX_Color4f(1.0f, 1.0f, 1.0f, 1.0f);
    if (fog_on)
        FX_Enable(GL_FOG);
    FX_End();
}

/* ---- Internal Renderer Queries ---- */

int GL_VR_IsActive(void)
{
    return g_vr.active;
}

int GL_VR_EyeActive(void)
{
    return g_vr.active && g_vr.current_eye >= 0;
}

int GL_VR_EyeIndex(void)
{
    return g_vr.active ? g_vr.current_eye : -1;
}

int GL_VR_UIActive(void)
{
    return g_vr.active && g_vr.current_ui != 0;
}

unsigned int GL_VR_CurrentFBO(void)
{
    return g_vr.active ? (unsigned int)g_vr.current_fbo : 0u;
}

void GL_VR_GetEyeSize(int *w, int *h)
{
    int idx = g_vr.current_eye >= 0 ? g_vr.current_eye : 0;
    if (w) *w = g_vr.eye_sc[idx].width;
    if (h) *h = g_vr.eye_sc[idx].height;
}

void GL_VR_GetUISize(int *w, int *h)
{
    if (w) *w = g_vr.ui_sc.width;
    if (h) *h = g_vr.ui_sc.height;
}

void GL_VR_GetCurrentFov(kp_vr_fov_t *out_fov)
{
    int idx = g_vr.current_eye >= 0 ? g_vr.current_eye : 0;
    if (!out_fov)
        return;
    out_fov->angle_left  = g_vr.xr_views[idx].fov.angleLeft;
    out_fov->angle_right = g_vr.xr_views[idx].fov.angleRight;
    out_fov->angle_up    = g_vr.xr_views[idx].fov.angleUp;
    out_fov->angle_down  = g_vr.xr_views[idx].fov.angleDown;
}

int GL_VR_TryUIBlendFunc(unsigned int sfactor, unsigned int dfactor)
{
    if (!g_vr.active || !g_vr.current_ui || !vr_glBlendFuncSeparate)
        return 0;
    if (sfactor == GL_SRC_ALPHA && dfactor == GL_ONE_MINUS_SRC_ALPHA) {
        /* Premultiplied-alpha Porter-Duff OVER for transparent OpenXR UI Quad */
        vr_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        return 1;
    }
    return 0;
}

int GL_VR_WantLeftHandedWeapon(void)
{
    cvar_t *cv;
    if (!g_vr.active)
        return 0;
    cv = ri.Cvar_Get("vr_handedness", "0", CVAR_ARCHIVE);
    return (cv && cv->value != 0.0f) ? 1 : 0;
}

static const kp_vr_ref_t g_vr_ref_api = {
    KP_VR_API_VERSION,
    (int)sizeof(kp_vr_ref_t),
    GL_VR_Init,
    GL_VR_Shutdown,
    GL_VR_IsActive,
    GL_VR_BeginFrame,
    GL_VR_BeginEye,
    GL_VR_EndEye,
    GL_VR_BeginUI,
    GL_VR_EndUI,
    GL_VR_EndFrame,
    GL_VR_GetStatus,
    GL_VR_SetCrosshair,
    GL_VR_SetLaser,
    GL_VR_SetMenuLaser,
    GL_VR_SetVignette,
    GL_VR_TriggerHaptic
};

const kp_vr_ref_t *GL_VR_GetInterface(void)
{
    return &g_vr_ref_api;
}
