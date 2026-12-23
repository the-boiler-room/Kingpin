/*
 * kp_vr_xr.h: Minimal self-contained Khronos OpenXR 1.0 + XR_KHR_opengl_enable
 * + OpenXR Loader-Runtime Negotiation ABI declarations for KPX (32-bit x86 / 64-bit).
 *
 * Avoids any external OpenXR SDK / openxr_loader.dll build or runtime dependency:
 * KPX can dynamically bind openxr_loader.dll if present OR negotiate directly with
 * the active OpenXR runtime DLL (e.g. SteamVR's 32-bit bin\vrclient.dll) via
 * xrNegotiateLoaderRuntimeInterface.
 */
#ifndef KP_VR_XR_H
#define KP_VR_XR_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define XRAPI_ATTR
#define XRAPI_CALL __stdcall
#define XRAPI_PTR  XRAPI_CALL
#else
#define XRAPI_ATTR
#define XRAPI_CALL
#define XRAPI_PTR
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t XrVersion;
typedef uint64_t XrFlags64;
typedef uint64_t XrSystemId;
typedef uint32_t XrBool32;
typedef uint64_t XrPath;
typedef int64_t  XrTime;
typedef int64_t  XrDuration;

/* On 32-bit platforms, OpenXR defines every object handle as uint64_t (8 bytes). */
#if defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__) || (defined(UINTPTR_MAX) && UINTPTR_MAX > 0xffffffffu)
#define KP_XR_DEFINE_HANDLE(obj) typedef struct obj##_T *obj
#define XR_NULL_HANDLE NULL
#else
#define KP_XR_DEFINE_HANDLE(obj) typedef uint64_t obj
#define XR_NULL_HANDLE 0ULL
#endif

KP_XR_DEFINE_HANDLE(XrInstance);
KP_XR_DEFINE_HANDLE(XrSession);
KP_XR_DEFINE_HANDLE(XrSpace);
KP_XR_DEFINE_HANDLE(XrAction);
KP_XR_DEFINE_HANDLE(XrSwapchain);
KP_XR_DEFINE_HANDLE(XrActionSet);

#define XR_NULL_SYSTEM_ID 0ULL
#define XR_NULL_PATH      0ULL
#define XR_TRUE           1u
#define XR_FALSE          0u

#define XR_INFINITE_DURATION    0x7fffffffffffffffLL
#define XR_NO_DURATION          0LL
#define XR_MIN_HAPTIC_DURATION  (-1LL)
#define XR_FREQUENCY_UNSPECIFIED 0.0f

#define XR_MAX_EXTENSION_NAME_SIZE    128
#define XR_MAX_API_LAYER_NAME_SIZE    256
#define XR_MAX_API_LAYER_DESCRIPTION_SIZE 256
#define XR_MAX_SYSTEM_NAME_SIZE       256
#define XR_MAX_APPLICATION_NAME_SIZE  128
#define XR_MAX_ENGINE_NAME_SIZE       128
#define XR_MAX_RUNTIME_NAME_SIZE      128
#define XR_MAX_PATH_LENGTH            256
#define XR_MAX_STRUCTURE_NAME_SIZE    64
#define XR_MAX_RESULT_STRING_SIZE     64
#define XR_MAX_ACTION_SET_NAME_SIZE   64
#define XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE 128
#define XR_MAX_ACTION_NAME_SIZE       64
#define XR_MAX_LOCALIZED_ACTION_NAME_SIZE 128

#define XR_MAKE_VERSION(major, minor, patch) \
    ((((uint64_t)(major) & 0xffffULL) << 48) | \
     (((uint64_t)(minor) & 0xffffULL) << 32) | \
     ((uint64_t)(patch) & 0xffffffffULL))

#define XR_VERSION_MAJOR(v) (uint16_t)(((uint64_t)(v) >> 48) & 0xffffULL)
#define XR_VERSION_MINOR(v) (uint16_t)(((uint64_t)(v) >> 32) & 0xffffULL)
#define XR_VERSION_PATCH(v) (uint32_t)((uint64_t)(v) & 0xffffffffULL)

#define XR_API_VERSION_1_0 XR_MAKE_VERSION(1, 0, 0)
#define XR_API_VERSION_1_0_34 XR_MAKE_VERSION(1, 0, 34)

#define XR_KHR_OPENGL_ENABLE_EXTENSION_NAME "XR_KHR_opengl_enable"

typedef enum XrResult {
    XR_SUCCESS = 0,
    XR_TIMEOUT_EXPIRED = 1,
    XR_SESSION_LOSS_PENDING = 3,
    XR_EVENT_UNAVAILABLE = 4,
    XR_SPACE_BOUNDS_UNAVAILABLE = 7,
    XR_SESSION_NOT_FOCUSED = 8,
    XR_FRAME_DISCARDED = 9,
    XR_ERROR_VALIDATION_FAILURE = -1,
    XR_ERROR_RUNTIME_FAILURE = -2,
    XR_ERROR_OUT_OF_MEMORY = -3,
    XR_ERROR_API_VERSION_UNSUPPORTED = -4,
    XR_ERROR_INITIALIZATION_FAILED = -6,
    XR_ERROR_FUNCTION_UNSUPPORTED = -7,
    XR_ERROR_FEATURE_UNSUPPORTED = -8,
    XR_ERROR_EXTENSION_NOT_PRESENT = -9,
    XR_ERROR_LIMIT_REACHED = -10,
    XR_ERROR_SIZE_INSUFFICIENT = -11,
    XR_ERROR_HANDLE_INVALID = -12,
    XR_ERROR_INSTANCE_LOST = -13,
    XR_ERROR_SESSION_RUNNING = -14,
    XR_ERROR_SESSION_NOT_RUNNING = -16,
    XR_ERROR_SESSION_LOST = -17,
    XR_ERROR_SYSTEM_INVALID = -18,
    XR_ERROR_PATH_INVALID = -19,
    XR_ERROR_PATH_COUNT_EXCEEDED = -20,
    XR_ERROR_PATH_FORMAT_INVALID = -21,
    XR_ERROR_PATH_UNSUPPORTED = -22,
    XR_ERROR_LAYER_INVALID = -23,
    XR_ERROR_LAYER_LIMIT_EXCEEDED = -24,
    XR_ERROR_SWAPCHAIN_RECT_INVALID = -25,
    XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED = -26,
    XR_ERROR_ACTION_TYPE_MISMATCH = -27,
    XR_ERROR_SESSION_NOT_READY = -28,
    XR_ERROR_SESSION_NOT_STOPPING = -29,
    XR_ERROR_TIME_INVALID = -30,
    XR_ERROR_REFERENCE_SPACE_UNSUPPORTED = -31,
    XR_ERROR_FILE_ACCESS_ERROR = -32,
    XR_ERROR_FILE_CONTENTS_INVALID = -33,
    XR_ERROR_FORM_FACTOR_UNSUPPORTED = -34,
    XR_ERROR_FORM_FACTOR_UNAVAILABLE = -35,
    XR_ERROR_API_LAYER_NOT_PRESENT = -36,
    XR_ERROR_CALL_ORDER_INVALID = -37,
    XR_ERROR_GRAPHICS_DEVICE_INVALID = -38,
    XR_ERROR_POSE_INVALID = -39,
    XR_ERROR_INDEX_OUT_OF_RANGE = -40,
    XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED = -41,
    XR_ERROR_ENVIRONMENT_BLEND_MODE_UNSUPPORTED = -42,
    XR_ERROR_NAME_DUPLICATED = -44,
    XR_ERROR_NAME_INVALID = -45,
    XR_ERROR_ACTIONSET_NOT_ATTACHED = -46,
    XR_ERROR_ACTIONSETS_ALREADY_ATTACHED = -47,
    XR_ERROR_LOCALIZED_NAME_DUPLICATED = -48,
    XR_ERROR_LOCALIZED_NAME_INVALID = -49,
    XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING = -50,
    XR_ERROR_RUNTIME_UNAVAILABLE = -51,
    XR_RESULT_MAX_ENUM = 0x7FFFFFFF
} XrResult;

#define XR_SUCCEEDED(result) ((result) >= 0)
#define XR_FAILED(result)    ((result) < 0)

typedef enum XrStructureType {
    XR_TYPE_UNKNOWN = 0,
    XR_TYPE_API_LAYER_PROPERTIES = 1,
    XR_TYPE_EXTENSION_PROPERTIES = 2,
    XR_TYPE_INSTANCE_CREATE_INFO = 3,
    XR_TYPE_SYSTEM_GET_INFO = 4,
    XR_TYPE_SYSTEM_PROPERTIES = 5,
    XR_TYPE_VIEW_LOCATE_INFO = 6,
    XR_TYPE_VIEW = 7,
    XR_TYPE_SESSION_CREATE_INFO = 8,
    XR_TYPE_SWAPCHAIN_CREATE_INFO = 9,
    XR_TYPE_SESSION_BEGIN_INFO = 10,
    XR_TYPE_VIEW_STATE = 11,
    XR_TYPE_FRAME_END_INFO = 12,
    XR_TYPE_HAPTIC_VIBRATION = 13,
    XR_TYPE_EVENT_DATA_BUFFER = 16,
    XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING = 17,
    XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED = 18,
    XR_TYPE_ACTION_STATE_BOOLEAN = 23,
    XR_TYPE_ACTION_STATE_FLOAT = 24,
    XR_TYPE_ACTION_STATE_VECTOR2F = 25,
    XR_TYPE_ACTION_STATE_POSE = 27,
    XR_TYPE_ACTION_SET_CREATE_INFO = 28,
    XR_TYPE_ACTION_CREATE_INFO = 29,
    XR_TYPE_INSTANCE_PROPERTIES = 32,
    XR_TYPE_FRAME_WAIT_INFO = 33,
    XR_TYPE_COMPOSITION_LAYER_PROJECTION = 35,
    XR_TYPE_COMPOSITION_LAYER_QUAD = 36,
    XR_TYPE_REFERENCE_SPACE_CREATE_INFO = 37,
    XR_TYPE_ACTION_SPACE_CREATE_INFO = 38,
    XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING = 40,
    XR_TYPE_VIEW_CONFIGURATION_VIEW = 41,
    XR_TYPE_SPACE_LOCATION = 42,
    XR_TYPE_SPACE_VELOCITY = 43,
    XR_TYPE_FRAME_STATE = 44,
    XR_TYPE_VIEW_CONFIGURATION_PROPERTIES = 45,
    XR_TYPE_FRAME_BEGIN_INFO = 46,
    XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW = 48,
    XR_TYPE_EVENT_DATA_EVENTS_LOST = 49,
    XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING = 51,
    XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED = 52,
    XR_TYPE_INTERACTION_PROFILE_STATE = 53,
    XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO = 55,
    XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO = 56,
    XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO = 57,
    XR_TYPE_ACTION_STATE_GET_INFO = 58,
    XR_TYPE_HAPTIC_ACTION_INFO = 59,
    XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO = 60,
    XR_TYPE_ACTIONS_SYNC_INFO = 61,
    XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO = 62,
    XR_TYPE_INPUT_SOURCE_LOCALIZED_NAME_GET_INFO = 63,
    XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR = 1000023000,
    XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR = 1000023004,
    XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR = 1000023005,
    XR_STRUCTURE_TYPE_MAX_ENUM = 0x7FFFFFFF
} XrStructureType;

typedef enum XrFormFactor {
    XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY = 1,
    XR_FORM_FACTOR_HANDHELD_DISPLAY = 2,
    XR_FORM_FACTOR_MAX_ENUM = 0x7FFFFFFF
} XrFormFactor;

typedef enum XrViewConfigurationType {
    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO = 1,
    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO = 2,
    XR_VIEW_CONFIGURATION_TYPE_MAX_ENUM = 0x7FFFFFFF
} XrViewConfigurationType;

typedef enum XrEnvironmentBlendMode {
    XR_ENVIRONMENT_BLEND_MODE_OPAQUE = 1,
    XR_ENVIRONMENT_BLEND_MODE_ADDITIVE = 2,
    XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND = 3,
    XR_ENVIRONMENT_BLEND_MODE_MAX_ENUM = 0x7FFFFFFF
} XrEnvironmentBlendMode;

typedef enum XrReferenceSpaceType {
    XR_REFERENCE_SPACE_TYPE_VIEW = 1,
    XR_REFERENCE_SPACE_TYPE_LOCAL = 2,
    XR_REFERENCE_SPACE_TYPE_STAGE = 3,
    XR_REFERENCE_SPACE_TYPE_MAX_ENUM = 0x7FFFFFFF
} XrReferenceSpaceType;

typedef enum XrSessionState {
    XR_SESSION_STATE_UNKNOWN = 0,
    XR_SESSION_STATE_IDLE = 1,
    XR_SESSION_STATE_READY = 2,
    XR_SESSION_STATE_SYNCHRONIZED = 3,
    XR_SESSION_STATE_VISIBLE = 4,
    XR_SESSION_STATE_FOCUSED = 5,
    XR_SESSION_STATE_STOPPING = 6,
    XR_SESSION_STATE_LOSS_PENDING = 7,
    XR_SESSION_STATE_EXITING = 8,
    XR_SESSION_STATE_MAX_ENUM = 0x7FFFFFFF
} XrSessionState;

typedef enum XrEyeVisibility {
    XR_EYE_VISIBILITY_BOTH = 0,
    XR_EYE_VISIBILITY_LEFT = 1,
    XR_EYE_VISIBILITY_RIGHT = 2,
    XR_EYE_VISIBILITY_MAX_ENUM = 0x7FFFFFFF
} XrEyeVisibility;

typedef enum XrActionType {
    XR_ACTION_TYPE_BOOLEAN_INPUT = 1,
    XR_ACTION_TYPE_FLOAT_INPUT = 2,
    XR_ACTION_TYPE_VECTOR2F_INPUT = 3,
    XR_ACTION_TYPE_POSE_INPUT = 4,
    XR_ACTION_TYPE_VIBRATION_OUTPUT = 100,
    XR_ACTION_TYPE_MAX_ENUM = 0x7FFFFFFF
} XrActionType;

typedef XrFlags64 XrInstanceCreateFlags;
typedef XrFlags64 XrSessionCreateFlags;
typedef XrFlags64 XrSwapchainCreateFlags;
typedef XrFlags64 XrSwapchainUsageFlags;
typedef XrFlags64 XrCompositionLayerFlags;
typedef XrFlags64 XrViewStateFlags;
typedef XrFlags64 XrSpaceLocationFlags;

#define XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT         0x00000001ULL
#define XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000002ULL
#define XR_SWAPCHAIN_USAGE_UNORDERED_ACCESS_BIT         0x00000004ULL
#define XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT             0x00000008ULL
#define XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT             0x00000010ULL
#define XR_SWAPCHAIN_USAGE_SAMPLED_BIT                  0x00000020ULL
#define XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT           0x00000040ULL

#define XR_COMPOSITION_LAYER_CORRECT_CHROMATIC_ABERRATION_BIT 0x00000001ULL
#define XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT   0x00000002ULL
#define XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT        0x00000004ULL

#define XR_VIEW_STATE_ORIENTATION_VALID_BIT    0x00000001ULL
#define XR_VIEW_STATE_POSITION_VALID_BIT       0x00000002ULL
#define XR_VIEW_STATE_ORIENTATION_TRACKED_BIT  0x00000004ULL
#define XR_VIEW_STATE_POSITION_TRACKED_BIT     0x00000008ULL

#define XR_SPACE_LOCATION_ORIENTATION_VALID_BIT   0x00000001ULL
#define XR_SPACE_LOCATION_POSITION_VALID_BIT      0x00000002ULL
#define XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT 0x00000004ULL
#define XR_SPACE_LOCATION_POSITION_TRACKED_BIT    0x00000008ULL

typedef void (XRAPI_PTR *PFN_xrVoidFunction)(void);

typedef struct XrVector2f { float x, y; } XrVector2f;
typedef struct XrVector3f { float x, y, z; } XrVector3f;
typedef struct XrQuaternionf { float x, y, z, w; } XrQuaternionf;
typedef struct XrPosef { XrQuaternionf orientation; XrVector3f position; } XrPosef;
typedef struct XrOffset2Di { int32_t x, y; } XrOffset2Di;
typedef struct XrExtent2Di { int32_t width, height; } XrExtent2Di;
typedef struct XrExtent2Df { float width, height; } XrExtent2Df;
typedef struct XrRect2Di { XrOffset2Di offset; XrExtent2Di extent; } XrRect2Di;
typedef struct XrFovf { float angleLeft, angleRight, angleUp, angleDown; } XrFovf;

typedef struct XrExtensionProperties {
    XrStructureType type;
    void           *next;
    char            extensionName[XR_MAX_EXTENSION_NAME_SIZE];
    uint32_t        extensionVersion;
} XrExtensionProperties;

typedef struct XrApplicationInfo {
    char      applicationName[XR_MAX_APPLICATION_NAME_SIZE];
    uint32_t  applicationVersion;
    char      engineName[XR_MAX_ENGINE_NAME_SIZE];
    uint32_t  engineVersion;
    XrVersion apiVersion;
} XrApplicationInfo;

typedef struct XrInstanceCreateInfo {
    XrStructureType       type;
    const void           *next;
    XrInstanceCreateFlags createFlags;
    XrApplicationInfo     applicationInfo;
    uint32_t              enabledApiLayerCount;
    const char *const    *enabledApiLayerNames;
    uint32_t              enabledExtensionCount;
    const char *const    *enabledExtensionNames;
} XrInstanceCreateInfo;

typedef struct XrInstanceProperties {
    XrStructureType type;
    void           *next;
    XrVersion       runtimeVersion;
    char            runtimeName[XR_MAX_RUNTIME_NAME_SIZE];
} XrInstanceProperties;

typedef struct XrSystemGetInfo {
    XrStructureType type;
    const void     *next;
    XrFormFactor    formFactor;
} XrSystemGetInfo;

typedef struct XrSystemGraphicsProperties {
    uint32_t maxSwapchainImageHeight;
    uint32_t maxSwapchainImageWidth;
    uint32_t maxLayerCount;
} XrSystemGraphicsProperties;

typedef struct XrSystemTrackingProperties {
    XrBool32 orientationTracking;
    XrBool32 positionTracking;
} XrSystemTrackingProperties;

typedef struct XrSystemProperties {
    XrStructureType            type;
    void                      *next;
    XrSystemId                 systemId;
    uint32_t                   vendorId;
    char                       systemName[XR_MAX_SYSTEM_NAME_SIZE];
    XrSystemGraphicsProperties graphicsProperties;
    XrSystemTrackingProperties trackingProperties;
} XrSystemProperties;

typedef struct XrSessionCreateInfo {
    XrStructureType      type;
    const void          *next;
    XrSessionCreateFlags createFlags;
    XrSystemId           systemId;
} XrSessionCreateInfo;

typedef struct XrSessionBeginInfo {
    XrStructureType         type;
    const void             *next;
    XrViewConfigurationType primaryViewConfigurationType;
} XrSessionBeginInfo;

typedef struct XrReferenceSpaceCreateInfo {
    XrStructureType      type;
    const void          *next;
    XrReferenceSpaceType referenceSpaceType;
    XrPosef              poseInReferenceSpace;
} XrReferenceSpaceCreateInfo;

typedef struct XrViewConfigurationView {
    XrStructureType type;
    void           *next;
    uint32_t        recommendedImageRectWidth;
    uint32_t        maxImageRectWidth;
    uint32_t        recommendedImageRectHeight;
    uint32_t        maxImageRectHeight;
    uint32_t        recommendedSwapchainSampleCount;
    uint32_t        maxSwapchainSampleCount;
} XrViewConfigurationView;

typedef struct XrSwapchainCreateInfo {
    XrStructureType        type;
    const void            *next;
    XrSwapchainCreateFlags createFlags;
    XrSwapchainUsageFlags  usageFlags;
    int64_t                format;
    uint32_t               sampleCount;
    uint32_t               width;
    uint32_t               height;
    uint32_t               faceCount;
    uint32_t               arraySize;
    uint32_t               mipCount;
} XrSwapchainCreateInfo;

typedef struct XrSwapchainImageBaseHeader {
    XrStructureType type;
    void           *next;
} XrSwapchainImageBaseHeader;

typedef struct XrSwapchainImageOpenGLKHR {
    XrStructureType type;
    void           *next;
    uint32_t        image;
} XrSwapchainImageOpenGLKHR;

typedef struct XrGraphicsRequirementsOpenGLKHR {
    XrStructureType type;
    void           *next;
    XrVersion       minApiVersionSupported;
    XrVersion       maxApiVersionSupported;
} XrGraphicsRequirementsOpenGLKHR;

#ifdef _WIN32
typedef struct XrGraphicsBindingOpenGLWin32KHR {
    XrStructureType type;
    const void     *next;
    HDC             hDC;
    HGLRC           hGLRC;
} XrGraphicsBindingOpenGLWin32KHR;
#endif

typedef struct XrSwapchainImageAcquireInfo {
    XrStructureType type;
    const void     *next;
} XrSwapchainImageAcquireInfo;

typedef struct XrSwapchainImageWaitInfo {
    XrStructureType type;
    const void     *next;
    XrDuration      timeout;
} XrSwapchainImageWaitInfo;

typedef struct XrSwapchainImageReleaseInfo {
    XrStructureType type;
    const void     *next;
} XrSwapchainImageReleaseInfo;

typedef struct XrEventDataBaseHeader {
    XrStructureType type;
    const void     *next;
} XrEventDataBaseHeader;

typedef struct XrEventDataBuffer {
    XrStructureType type;
    const void     *next;
    uint8_t         varying[4000];
} XrEventDataBuffer;

typedef struct XrEventDataSessionStateChanged {
    XrStructureType type;
    const void     *next;
    XrSession       session;
    XrSessionState  state;
    XrTime          time;
} XrEventDataSessionStateChanged;

typedef struct XrEventDataInstanceLossPending {
    XrStructureType type;
    const void     *next;
    XrTime          lossTime;
} XrEventDataInstanceLossPending;

typedef struct XrEventDataReferenceSpaceChangePending {
    XrStructureType      type;
    const void          *next;
    XrSession            session;
    XrReferenceSpaceType referenceSpaceType;
    XrTime               changeTime;
    XrBool32             poseValid;
    XrPosef              poseInPreviousSpace;
} XrEventDataReferenceSpaceChangePending;

typedef struct XrEventDataInteractionProfileChanged {
    XrStructureType type;
    const void     *next;
    XrSession       session;
} XrEventDataInteractionProfileChanged;

typedef struct XrActionSetCreateInfo {
    XrStructureType type;
    const void     *next;
    char            actionSetName[XR_MAX_ACTION_SET_NAME_SIZE];
    char            localizedActionSetName[XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE];
    uint32_t        priority;
} XrActionSetCreateInfo;

typedef struct XrActionCreateInfo {
    XrStructureType type;
    const void     *next;
    char            actionName[XR_MAX_ACTION_NAME_SIZE];
    XrActionType    actionType;
    uint32_t        countSubactionPaths;
    const XrPath   *subactionPaths;
    char            localizedActionName[XR_MAX_LOCALIZED_ACTION_NAME_SIZE];
} XrActionCreateInfo;

typedef struct XrActionSuggestedBinding {
    XrAction action;
    XrPath   binding;
} XrActionSuggestedBinding;

typedef struct XrInteractionProfileSuggestedBinding {
    XrStructureType                 type;
    const void                     *next;
    XrPath                          interactionProfile;
    uint32_t                        countSuggestedBindings;
    const XrActionSuggestedBinding *suggestedBindings;
} XrInteractionProfileSuggestedBinding;

typedef struct XrSessionActionSetsAttachInfo {
    XrStructureType    type;
    const void        *next;
    uint32_t           countActionSets;
    const XrActionSet *actionSets;
} XrSessionActionSetsAttachInfo;

typedef struct XrActiveActionSet {
    XrActionSet actionSet;
    XrPath      subactionPath;
} XrActiveActionSet;

typedef struct XrActionsSyncInfo {
    XrStructureType          type;
    const void              *next;
    uint32_t                 countActiveActionSets;
    const XrActiveActionSet *activeActionSets;
} XrActionsSyncInfo;

typedef struct XrActionSpaceCreateInfo {
    XrStructureType type;
    const void     *next;
    XrAction        action;
    XrPath          subactionPath;
    XrPosef         poseInActionSpace;
} XrActionSpaceCreateInfo;

typedef struct XrActionStateGetInfo {
    XrStructureType type;
    const void     *next;
    XrAction        action;
    XrPath          subactionPath;
} XrActionStateGetInfo;

typedef struct XrActionStateBoolean {
    XrStructureType type;
    void           *next;
    XrBool32        currentState;
    XrBool32        changedSinceLastSync;
    XrTime          lastChangeTime;
    XrBool32        isActive;
} XrActionStateBoolean;

typedef struct XrActionStateFloat {
    XrStructureType type;
    void           *next;
    float           currentState;
    XrBool32        changedSinceLastSync;
    XrTime          lastChangeTime;
    XrBool32        isActive;
} XrActionStateFloat;

typedef struct XrActionStateVector2f {
    XrStructureType type;
    void           *next;
    XrVector2f      currentState;
    XrBool32        changedSinceLastSync;
    XrTime          lastChangeTime;
    XrBool32        isActive;
} XrActionStateVector2f;

typedef struct XrActionStatePose {
    XrStructureType type;
    void           *next;
    XrBool32        isActive;
} XrActionStatePose;

typedef struct XrHapticBaseHeader {
    XrStructureType type;
    const void     *next;
} XrHapticBaseHeader;

typedef struct XrHapticVibration {
    XrStructureType type;
    const void     *next;
    XrDuration      duration;
    float           frequency;
    float           amplitude;
} XrHapticVibration;

typedef struct XrHapticActionInfo {
    XrStructureType type;
    const void     *next;
    XrAction        action;
    XrPath          subactionPath;
} XrHapticActionInfo;

typedef struct XrInteractionProfileState {
    XrStructureType type;
    void           *next;
    XrPath          interactionProfile;
} XrInteractionProfileState;

typedef struct XrFrameWaitInfo {
    XrStructureType type;
    const void     *next;
} XrFrameWaitInfo;

typedef struct XrFrameState {
    XrStructureType type;
    void           *next;
    XrTime          predictedDisplayTime;
    XrDuration      predictedDisplayPeriod;
    XrBool32        shouldRender;
} XrFrameState;

typedef struct XrFrameBeginInfo {
    XrStructureType type;
    const void     *next;
} XrFrameBeginInfo;

typedef struct XrViewLocateInfo {
    XrStructureType         type;
    const void             *next;
    XrViewConfigurationType viewConfigurationType;
    XrTime                  displayTime;
    XrSpace                 space;
} XrViewLocateInfo;

typedef struct XrViewState {
    XrStructureType  type;
    void            *next;
    XrViewStateFlags viewStateFlags;
} XrViewState;

typedef struct XrView {
    XrStructureType type;
    void           *next;
    XrPosef         pose;
    XrFovf          fov;
} XrView;

typedef struct XrSpaceLocation {
    XrStructureType      type;
    void                *next;
    XrSpaceLocationFlags locationFlags;
    XrPosef              pose;
} XrSpaceLocation;

typedef struct XrSwapchainSubImage {
    XrSwapchain swapchain;
    XrRect2Di   imageRect;
    uint32_t    imageArrayIndex;
} XrSwapchainSubImage;

typedef struct XrCompositionLayerBaseHeader {
    XrStructureType         type;
    const void             *next;
    XrCompositionLayerFlags layerFlags;
    XrSpace                 space;
} XrCompositionLayerBaseHeader;

typedef struct XrCompositionLayerProjectionView {
    XrStructureType     type;
    const void         *next;
    XrPosef             pose;
    XrFovf              fov;
    XrSwapchainSubImage subImage;
} XrCompositionLayerProjectionView;

typedef struct XrCompositionLayerProjection {
    XrStructureType                         type;
    const void                             *next;
    XrCompositionLayerFlags                 layerFlags;
    XrSpace                                 space;
    uint32_t                                viewCount;
    const XrCompositionLayerProjectionView *views;
} XrCompositionLayerProjection;

typedef struct XrCompositionLayerQuad {
    XrStructureType         type;
    const void             *next;
    XrCompositionLayerFlags layerFlags;
    XrSpace                 space;
    XrEyeVisibility         eyeVisibility;
    XrSwapchainSubImage     subImage;
    XrPosef                 pose;
    XrExtent2Df             size;
} XrCompositionLayerQuad;

typedef struct XrFrameEndInfo {
    XrStructureType                           type;
    const void                               *next;
    XrTime                                    displayTime;
    XrEnvironmentBlendMode                    environmentBlendMode;
    uint32_t                                  layerCount;
    const XrCompositionLayerBaseHeader *const *layers;
} XrFrameEndInfo;

/* ---- Core & Extension Function Pointer Typedefs ---- */
typedef XrResult (XRAPI_PTR *PFN_xrGetInstanceProcAddr)(XrInstance instance, const char *name, PFN_xrVoidFunction *function);
typedef XrResult (XRAPI_PTR *PFN_xrEnumerateInstanceExtensionProperties)(const char *layerName, uint32_t propertyCapacityInput, uint32_t *propertyCountOutput, XrExtensionProperties *properties);
typedef XrResult (XRAPI_PTR *PFN_xrCreateInstance)(const XrInstanceCreateInfo *createInfo, XrInstance *instance);
typedef XrResult (XRAPI_PTR *PFN_xrDestroyInstance)(XrInstance instance);
typedef XrResult (XRAPI_PTR *PFN_xrGetInstanceProperties)(XrInstance instance, XrInstanceProperties *instanceProperties);
typedef XrResult (XRAPI_PTR *PFN_xrPollEvent)(XrInstance instance, XrEventDataBuffer *eventData);
typedef XrResult (XRAPI_PTR *PFN_xrResultToString)(XrInstance instance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]);
typedef XrResult (XRAPI_PTR *PFN_xrGetSystem)(XrInstance instance, const XrSystemGetInfo *getInfo, XrSystemId *systemId);
typedef XrResult (XRAPI_PTR *PFN_xrGetSystemProperties)(XrInstance instance, XrSystemId systemId, XrSystemProperties *properties);
typedef XrResult (XRAPI_PTR *PFN_xrEnumerateViewConfigurationViews)(XrInstance instance, XrSystemId systemId, XrViewConfigurationType viewConfigurationType, uint32_t viewCapacityInput, uint32_t *viewCountOutput, XrViewConfigurationView *views);
typedef XrResult (XRAPI_PTR *PFN_xrEnumerateEnvironmentBlendModes)(XrInstance instance, XrSystemId systemId, XrViewConfigurationType viewConfigurationType, uint32_t environmentBlendModeCapacityInput, uint32_t *environmentBlendModeCountOutput, XrEnvironmentBlendMode *environmentBlendModes);
typedef XrResult (XRAPI_PTR *PFN_xrGetOpenGLGraphicsRequirementsKHR)(XrInstance instance, XrSystemId systemId, XrGraphicsRequirementsOpenGLKHR *graphicsRequirements);
typedef XrResult (XRAPI_PTR *PFN_xrCreateSession)(XrInstance instance, const XrSessionCreateInfo *createInfo, XrSession *session);
typedef XrResult (XRAPI_PTR *PFN_xrDestroySession)(XrSession session);
typedef XrResult (XRAPI_PTR *PFN_xrBeginSession)(XrSession session, const XrSessionBeginInfo *beginInfo);
typedef XrResult (XRAPI_PTR *PFN_xrEndSession)(XrSession session);
typedef XrResult (XRAPI_PTR *PFN_xrCreateReferenceSpace)(XrSession session, const XrReferenceSpaceCreateInfo *createInfo, XrSpace *space);
typedef XrResult (XRAPI_PTR *PFN_xrDestroySpace)(XrSpace space);
typedef XrResult (XRAPI_PTR *PFN_xrLocateSpace)(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation *location);
typedef XrResult (XRAPI_PTR *PFN_xrEnumerateSwapchainFormats)(XrSession session, uint32_t formatCapacityInput, uint32_t *formatCountOutput, int64_t *formats);
typedef XrResult (XRAPI_PTR *PFN_xrCreateSwapchain)(XrSession session, const XrSwapchainCreateInfo *createInfo, XrSwapchain *swapchain);
typedef XrResult (XRAPI_PTR *PFN_xrDestroySwapchain)(XrSwapchain swapchain);
typedef XrResult (XRAPI_PTR *PFN_xrEnumerateSwapchainImages)(XrSwapchain swapchain, uint32_t imageCapacityInput, uint32_t *imageCountOutput, XrSwapchainImageBaseHeader *images);
typedef XrResult (XRAPI_PTR *PFN_xrAcquireSwapchainImage)(XrSwapchain swapchain, const XrSwapchainImageAcquireInfo *acquireInfo, uint32_t *index);
typedef XrResult (XRAPI_PTR *PFN_xrWaitSwapchainImage)(XrSwapchain swapchain, const XrSwapchainImageWaitInfo *waitInfo);
typedef XrResult (XRAPI_PTR *PFN_xrReleaseSwapchainImage)(XrSwapchain swapchain, const XrSwapchainImageReleaseInfo *releaseInfo);
typedef XrResult (XRAPI_PTR *PFN_xrWaitFrame)(XrSession session, const XrFrameWaitInfo *frameWaitInfo, XrFrameState *frameState);
typedef XrResult (XRAPI_PTR *PFN_xrBeginFrame)(XrSession session, const XrFrameBeginInfo *frameBeginInfo);
typedef XrResult (XRAPI_PTR *PFN_xrEndFrame)(XrSession session, const XrFrameEndInfo *frameEndInfo);
typedef XrResult (XRAPI_PTR *PFN_xrLocateViews)(XrSession session, const XrViewLocateInfo *viewLocateInfo, XrViewState *viewState, uint32_t viewCapacityInput, uint32_t *viewCountOutput, XrView *views);
typedef XrResult (XRAPI_PTR *PFN_xrStringToPath)(XrInstance instance, const char *pathString, XrPath *path);
typedef XrResult (XRAPI_PTR *PFN_xrPathToString)(XrInstance instance, XrPath path, uint32_t bufferCapacityInput, uint32_t *bufferCountOutput, char *buffer);
typedef XrResult (XRAPI_PTR *PFN_xrCreateActionSet)(XrInstance instance, const XrActionSetCreateInfo *createInfo, XrActionSet *actionSet);
typedef XrResult (XRAPI_PTR *PFN_xrDestroyActionSet)(XrActionSet actionSet);
typedef XrResult (XRAPI_PTR *PFN_xrCreateAction)(XrActionSet actionSet, const XrActionCreateInfo *createInfo, XrAction *action);
typedef XrResult (XRAPI_PTR *PFN_xrDestroyAction)(XrAction action);
typedef XrResult (XRAPI_PTR *PFN_xrSuggestInteractionProfileBindings)(XrInstance instance, const XrInteractionProfileSuggestedBinding *suggestedBindings);
typedef XrResult (XRAPI_PTR *PFN_xrAttachSessionActionSets)(XrSession session, const XrSessionActionSetsAttachInfo *attachInfo);
typedef XrResult (XRAPI_PTR *PFN_xrGetCurrentInteractionProfile)(XrSession session, XrPath topLevelUserPath, XrInteractionProfileState *interactionProfile);
typedef XrResult (XRAPI_PTR *PFN_xrGetActionStateBoolean)(XrSession session, const XrActionStateGetInfo *getInfo, XrActionStateBoolean *state);
typedef XrResult (XRAPI_PTR *PFN_xrGetActionStateFloat)(XrSession session, const XrActionStateGetInfo *getInfo, XrActionStateFloat *state);
typedef XrResult (XRAPI_PTR *PFN_xrGetActionStateVector2f)(XrSession session, const XrActionStateGetInfo *getInfo, XrActionStateVector2f *state);
typedef XrResult (XRAPI_PTR *PFN_xrGetActionStatePose)(XrSession session, const XrActionStateGetInfo *getInfo, XrActionStatePose *state);
typedef XrResult (XRAPI_PTR *PFN_xrSyncActions)(XrSession session, const XrActionsSyncInfo *syncInfo);
typedef XrResult (XRAPI_PTR *PFN_xrCreateActionSpace)(XrSession session, const XrActionSpaceCreateInfo *createInfo, XrSpace *space);
typedef XrResult (XRAPI_PTR *PFN_xrApplyHapticFeedback)(XrSession session, const XrHapticActionInfo *hapticActionInfo, const XrHapticBaseHeader *hapticFeedback);
typedef XrResult (XRAPI_PTR *PFN_xrStopHapticFeedback)(XrSession session, const XrHapticActionInfo *hapticActionInfo);

/* ---- OpenXR Loader <-> Runtime Negotiation Interface (openxr_loader_negotiation.h) ---- */
typedef enum XrLoaderInterfaceStructs {
    XR_LOADER_INTERFACE_STRUCT_UNINTIALIZED = 0,
    XR_LOADER_INTERFACE_STRUCT_LOADER_INFO = 1,
    XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST = 2,
    XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST = 3,
    XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO = 4,
    XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO = 5
} XrLoaderInterfaceStructs;

#define XR_CURRENT_LOADER_RUNTIME_VERSION 1u
#define XR_LOADER_INFO_STRUCT_VERSION     1u
#define XR_RUNTIME_INFO_STRUCT_VERSION    1u

typedef struct XrNegotiateLoaderInfo {
    XrLoaderInterfaceStructs structType;
    uint32_t                 structVersion;
    size_t                   structSize;
    uint32_t                 minInterfaceVersion;
    uint32_t                 maxInterfaceVersion;
    XrVersion                minApiVersion;
    XrVersion                maxApiVersion;
} XrNegotiateLoaderInfo;

typedef struct XrNegotiateRuntimeRequest {
    XrLoaderInterfaceStructs  structType;
    uint32_t                  structVersion;
    size_t                    structSize;
    uint32_t                  runtimeInterfaceVersion;
    XrVersion                 runtimeApiVersion;
    PFN_xrGetInstanceProcAddr getInstanceProcAddr;
} XrNegotiateRuntimeRequest;

typedef XrResult (XRAPI_PTR *PFN_xrNegotiateLoaderRuntimeInterface)(
    const XrNegotiateLoaderInfo *loaderInfo,
    XrNegotiateRuntimeRequest   *runtimeRequest);

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(XrInstance) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrSession) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrSwapchain) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrSpace) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrAction) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrActionSet) == 8, "OpenXR handle must be 8 bytes");
_Static_assert(sizeof(XrPath) == 8, "OpenXR path must be 8 bytes");
_Static_assert(sizeof(XrPosef) == 28, "XrPosef must be 7 floats");
_Static_assert(sizeof(XrFovf) == 16, "XrFovf must be 4 floats");
_Static_assert(sizeof(XrActionSuggestedBinding) == 16, "XrActionSuggestedBinding ABI size");
_Static_assert(sizeof(XrActionStateBoolean) == 32, "XrActionStateBoolean ABI size");
_Static_assert(sizeof(XrActionStateFloat) == 32, "XrActionStateFloat ABI size");
_Static_assert(sizeof(XrActionStateVector2f) == 40, "XrActionStateVector2f ABI size");
_Static_assert(sizeof(XrHapticVibration) == 24, "XrHapticVibration ABI size");
_Static_assert(sizeof(XrHapticActionInfo) == 24, "XrHapticActionInfo ABI size");
#endif

#ifdef __cplusplus
}
#endif

#endif /* KP_VR_XR_H */
