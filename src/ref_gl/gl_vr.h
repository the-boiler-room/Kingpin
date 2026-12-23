/*
 * gl_vr.h: Internal ref_gl hooks for OpenXR stereo rendering and UI quad layer.
 */
#ifndef GL_VR_H
#define GL_VR_H

#include "../engine/qcommon/kp_vr_api.h"

/* Exported via refexport_t.GetVRInterface */
const kp_vr_ref_t *GL_VR_GetInterface(void);

/* Renderer internal queries (zero-cost inline/branch when VR is inactive) */
int          GL_VR_IsActive(void);
int          GL_VR_EyeActive(void);       /* 1 during BeginEye..EndEye */
int          GL_VR_EyeIndex(void);        /* 0 = left, 1 = right, -1 = none */
int          GL_VR_UIActive(void);        /* 1 during BeginUI..EndUI */
unsigned int GL_VR_CurrentFBO(void);      /* active VR eye/UI FBO, or 0 */
void         GL_VR_GetEyeSize(int *w, int *h);
void         GL_VR_GetUISize(int *w, int *h);
void         GL_VR_GetCurrentFov(kp_vr_fov_t *out_fov);
int          GL_VR_TryUIBlendFunc(unsigned int sfactor, unsigned int dfactor);
int          GL_VR_WantLeftHandedWeapon(void);
void         GL_VR_DrawWorldCrosshair(void);
void         GL_VR_DrawControllerVisuals(void);

/* Called from R_Shutdown BEFORE glimp->Shutdown() */
void         GL_VR_Shutdown(void);

#endif /* GL_VR_H */
