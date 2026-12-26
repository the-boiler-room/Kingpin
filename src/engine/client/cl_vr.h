/*
 * cl_vr.h: Client-side OpenXR VR integration (stereo HMD + UI quad + seated KB+M
 * + 6DOF OpenXR motion controllers, laser menus, off-hand flashlight, haptics, comfort vignette).
 */
#ifndef CL_VR_H
#define CL_VR_H

#include "../qcommon/kp_vr_api.h"

void     CL_VR_Init(void);
void     CL_VR_Shutdown(void);
void     CL_VR_OnRendererReload(void);
void     CL_VR_SetServerVRAPI(int enabled);
void     CL_VR_OnMapClear(void);

/* Once-per-frame VR lifecycle update (handles vr_enable start/stop transitions) */
void     CL_VR_Frame(void);

/* Pure read-only query; returns 1 if VR session is active and driving rendering */
int      CL_VR_IsActive(void);
int      CL_VR_SuppressKick(void);

/* Motion controller state & handedness */
int      CL_VR_ControllersActive(void);
int      CL_VR_IsLeftHanded(void);
int      CL_VR_GetDomHandPose(vec3_t out_org, vec3_t out_angles,
                              vec3_t out_fwd, vec3_t out_right, vec3_t out_up);
int      CL_VR_GetOffHandPose(vec3_t out_org, vec3_t out_angles,
                              vec3_t out_fwd, vec3_t out_right, vec3_t out_up);
void     CL_VR_UpdateControllerVisuals(void);

/* Input integration (KB+M seated + 6DOF motion controllers) */
void     CL_VR_AddMouseLook(float dyaw_deg, float dpitch_deg);
void     CL_VR_SyncViewAngles(void);
void     CL_VR_Recenter(void);
void     CL_VR_ApplyControllerMove(usercmd_t *cmd, int apply_buttons);
int      CL_VR_ControllerHasInput(void);
int      CL_VR_ControllerFirePressed(void);
int      CL_VR_UsesWorldCrosshair(void);
int      CL_VR_GetAimPose(vec3_t out_org, vec3_t out_angles);
int      CL_VR_GetLaserTarget(vec3_t out_pt, int *out_hit);
void     CL_VR_SetWorldCrosshair(const kp_vr_crosshair_t *ch);
float    CL_VR_CrosshairFixedDist(void);
void     CL_VR_GetHudInset(int virt_w, int virt_h, int *out_x, int *out_y);

/* Haptic feedback */
void     CL_VR_TriggerHaptic(int hand, float amplitude, float duration_sec, float frequency_hz);
void     CL_VR_OnWeaponFire(int weapon, int silenced);

/* Frame lifecycle driven by SCR_UpdateScreen() when CL_VR_IsActive() == 1 */
int      CL_VR_BeginFrame(kp_vr_frame_t *out_frame);
int      CL_VR_BeginEye(int eye_index);
void     CL_VR_EndEye(int eye_index);
int      CL_VR_WantsStationaryUI(int menu_open);
int      CL_VR_BeginUI(int stationary);
void     CL_VR_EndUI(int menu_open);
void     CL_VR_EndFrame(void);

/* Compute wall-clamped 6DOF head, eye, and hand world poses from base player eye origin & angles */
void     CL_VR_ComputeWorldPoses(const vec3_t base_eye_org, const vec3_t base_world_angles,
                                 qboolean allow_lean, qboolean is_cutscene,
                                 vec3_t out_head_org, vec3_t out_head_angles,
                                 vec3_t out_eye_org[2], vec3_t out_eye_angles[2]);

/* Hooks for CL_CalcViewValues and V_RenderViewVR */
void     CL_VR_ApplyCalcViewValues(qboolean allow_lean, qboolean is_cutscene, qboolean force_cut_recenter);
void     CL_VR_RefreshPosesPaused(void);
void     CL_VR_ApplyEyeRefdef(int eye, refdef_t *rd);
void     CL_VR_RestoreHeadRefdef(refdef_t *rd, int x, int y, int width, int height);
void     CL_VR_UpdateHeadAnglesFromFrame(void);

#endif /* CL_VR_H */
