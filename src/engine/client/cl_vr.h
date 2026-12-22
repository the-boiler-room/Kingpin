/*
 * cl_vr.h: Client-side OpenXR VR integration (Phase 1: stereo HMD + UI quad + seated KB+M).
 */
#ifndef CL_VR_H
#define CL_VR_H

#include "../qcommon/kp_vr_api.h"

void     CL_VR_Init(void);
void     CL_VR_Shutdown(void);
void     CL_VR_OnRendererReload(void);

/* Per-frame check for vr_enable toggles; returns 1 if VR session is active and should drive rendering */
int      CL_VR_IsActive(void);
int      CL_VR_SuppressKick(void);

/* Seated KB+M input routing when VR is active */
void     CL_VR_AddMouseLook(float dyaw_deg, float dpitch_deg);
void     CL_VR_SyncViewAngles(void);
void     CL_VR_Recenter(void);
int      CL_VR_UsesWorldCrosshair(void);
int      CL_VR_GetAimPose(vec3_t out_org, vec3_t out_angles);
void     CL_VR_SetWorldCrosshair(const kp_vr_crosshair_t *ch);
float    CL_VR_CrosshairFixedDist(void);
void     CL_VR_GetHudInset(int virt_w, int virt_h, int *out_x, int *out_y);

/* Frame lifecycle driven by SCR_UpdateScreen() when CL_VR_IsActive() == 1 */
int      CL_VR_BeginFrame(kp_vr_frame_t *out_frame);
int      CL_VR_BeginEye(int eye_index);
void     CL_VR_EndEye(int eye_index);
int      CL_VR_WantsStationaryUI(int menu_open);
int      CL_VR_BeginUI(int stationary);
void     CL_VR_EndUI(int menu_open);
void     CL_VR_EndFrame(void);

/* Compute wall-clamped 6DOF head and per-eye world poses from base player eye origin & angles */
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
