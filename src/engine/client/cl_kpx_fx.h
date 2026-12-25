/*
 * cl_kpx_fx.h: Client-side KPX gameplay visuals, sideband parsers, and HUD overlays.
 *
 * Covers:
 *   - "\x7Fp itm / itmc / escale / bmwin" sideband parsing
 *   - Protocol 32 uncapped entity scale sideband resolution
 *   - Lit brown/white armor impact puff (TE_SPLASH + SPLASH_ARMOR)
 *   - Visual 3-zone armor models on players with 3 wear states
 *   - First-person slung money bag carry indicator (Bagman)
 *   - Fluttering dollar bill particles (>= $100) + 1s fading ground decals
 *   - World-space item respawn cooldown wheels
 *   - End-of-game Bagman winner + MVP ("Louie's house") titlesafe banner
 *   - Per-frame KPX renderer visual state submission (blood lighting, team grenades, HMG muzzle)
 */
#ifndef CL_KPX_FX_H
#define CL_KPX_FX_H

/* Callers must include "client.h" before this header (matching cl_vote.h). */
#include "cl_hudcore.h"

void        CL_KPX_FX_Init (void);
void        CL_KPX_FX_Clear (void);
qboolean    CL_KPX_HandlePatchCmd (const char *cmd);

/* Protocol 32 uncapped entity scale sideband lookup (returns wire_scale if no override). */
float       CL_KPX_ResolveScale (int entnum, float wire_scale);

/* Lit brown/white puff on armor impact (TE_SPLASH with SPLASH_ARMOR). */
void        CL_KPX_ArmorImpact (vec3_t org, vec3_t dir, int count);

/* Visual armor models on players (3-zone wear states in s1->renderfx2 bits 17..25). */
void        CL_KPX_AddPlayerArmor (const entity_state_t *s1, const clientinfo_t *ci,
                const entity_t *base_ent, const vec3_t upper_offset,
                float upper_pitch, float upper_roll, qboolean upper_active);

/* First-person slung money bag on left side when carrying stolen bag. */
void        CL_KPX_AddViewBag (const player_state_t *ps, const player_state_t *ops);

/* Carrying >= $100 dollar bill flutter particles + 1s fading ground decals. */
void        CL_KPX_ObserveCashCarrier (const entity_state_t *s1, const vec3_t lerp_org);
void        CL_KPX_UpdateCashParticles (void);

/* Submit active world-space item cooldown wheels & KPX visual toggles to ref_gl before RenderFrame. */
void        CL_KPX_SubmitWorldWheels (void);
void        CL_KPX_SubmitRendererVisuals (void);

/* Crash binary & ASCII smooth high-FPS vector radar (Wave 2 svc_cradar / "\x7Fp cradar"). */
#define KPX_MAX_CRADAR_BLIPS	64

typedef struct
{
	int		type;	/* 0=teammate, 1=bomb carrier, 2=bomb, 3=VIP, 4=escape, 5=enemy, 6=bomb site, 7=team1(Crash), 8=team2(Mafia) */
	float	dx;
	float	dy;
	float	dz;
} cl_cradar_blip_t;

void        CL_KPX_SetBinaryCradar (float yaw_deg, float range_u, int flags, int count, const cl_cradar_blip_t *blips);

/* Wave 2 B5: instant server-authoritative hit confirmation cue (svc_hitconfirm). */
void        CL_KPX_OnHitConfirm (byte flags, int damage, byte weapon_id, byte seq8);
void        CL_KPX_DrawHitConfirm (void);

/* End-of-game Bagman winner + MVP titlesafe top-center banner. */
void        CL_KPX_DrawBagmanBanner (void);
int         CL_KPX_BagmanBannerBottomPx (void);

/* Crash client-side bomb lowering while planting / raising on retract / lowered drop. */
void        CL_KPX_ApplyBombLowerView (entity_t *gun, const player_state_t *ps);
void        CL_KPX_ApplyBombLowerWorld (const entity_state_t *s1, entity_t *ent);
int         CL_KPX_CrashLocalTeamBit (void);
qboolean    CL_KPX_IsCrashMode (void);
qboolean    CL_KPX_CrashScopeActive (void);
void        CL_KPX_DrawCrashScope (void);
void        CL_KPX_MaybeDrawLegacyLastAliveGlow (int x, int y, const char *dmstr_text);

/* Crash melee kick (crash_kick): 1st-person kicking leg and 3rd-person kick animation state. */
typedef struct
{
	qboolean	whole_body;		/* true for 1-subobject models (stock & G-Man male_vip) -> cohesive jumping drop-kick */
	float		kick_deg;		/* right-leg pitch swing (-16..+84 deg) */
	float		lean_deg;		/* upper-body counterbalance lean (-2..+11 deg) */
	unsigned	leg_mask;		/* right-leg subobject bitmask when !whole_body */
	int			pose_frame;		/* straight forward-facing leg pose frame for isolated kicking leg */
	vec3_t		pose_hip;		/* right-thigh hip seam centroid at pose_frame */
	vec3_t		live_hip;		/* live right-hip seam centroid on pelvis obj 0 at current legs frame */
	vec3_t		live_waist;		/* live waist centroid on pelvis obj 0 at current body frame */
	float		jump_pitch;		/* whole-body flying kick backward pitch (deg) */
	float		jump_lift_z;	/* whole-body vertical jump arc (units) */
	float		jump_fwd;		/* whole-body forward lunge (units) */
	vec3_t		body_pivot;		/* local-space pivot for whole-body kick rotation */
	qboolean	use_jump_pose;	/* true during aerial phase of whole-body kick */
	int			jump_frame;		/* kung-fu stride pose frame for whole-body kick */
	float		jump_blend;		/* 0..1 blend from saved_frame into jump_frame */
} cl_kpx_kick3p_t;

void        CL_KPX_OnCrashKick (int entnum, int dur_ms, int hit_kind, qboolean hold_air);
void        CL_KPX_OnCrashKickEnd (int entnum, int retract_ms);
qboolean    CL_KPX_GetKickAnim (int entnum, float *out_kick_deg, float *out_lean_deg);
qboolean    CL_KPX_GetPlayerKickLegSpec (int pslot, unsigned *out_leg_mask, vec3_t out_hip);
qboolean    CL_KPX_EvalKick3P (int entnum, int pslot,
				int legs_frame, int legs_oldframe, float legs_backlerp,
				int body_frame, int body_oldframe, float body_backlerp,
				cl_kpx_kick3p_t *out);
void        CL_KPX_SolveEntityOriginForPivot (
				const vec3_t target_local, const vec3_t target_origin, const vec3_t target_angles,
				float target_scale, int target_rf2,
				const vec3_t src_local, const vec3_t src_angles,
				float src_scale, int src_rf2,
				vec3_t out_src_origin);
void        CL_KPX_AddViewKickLeg (const player_state_t *ps, const player_state_t *ops);
void        CL_KPX_ApplyKickViewWeapon (entity_t *gun);

/* Team color-coding for server notifications above chat (cl_server_feed). */
#define KPX_TEAMCOLOR_NONE   0
#define KPX_TEAMCOLOR_RED    1
#define KPX_TEAMCOLOR_BLUE   2
#define KPX_TEAMCOLOR_YELLOW 3

int         CL_KPX_TeamFromSkinString (const char *skin_cs);
int         CL_KPX_LocalPlayerTeam (qboolean allow_skin_fallback);
int         CL_KPX_ClassifyServerLineTeam (const char *line);
void        CL_KPX_ObserveServerLine (const char *line);
qboolean    CL_KPX_IsTeamStatusMessage (const char *msg);
int         CL_KPX_ResolveDeathNameSpans (const char *line, int line_len,
                const char *local_player_name, cl_obit_span_t out_spans[2]);
void        CL_KPX_OnCenterPrint (const char *str);
void        CL_KPX_FormatCenterPrint (const char *raw, char *out_buf, size_t out_sz, int *out_team_color);

/* Bot robot icon replacement for '+'-prefixed bot player names (cl_bot_icon). */
qboolean    CL_KPX_BotIconEnabled (void);
void        CL_KPX_RefreshClientCache (void);
qboolean    CL_KPX_IsBotPlayerName (const char *name);
qboolean    CL_KPX_IsBotPlusInText (const char *text, int pos, int len);
void        CL_KPX_DrawBotIcon (int x, int y, int size, float alpha);
int         CL_KPX_ConBotAdvance (int step);
int         CL_KPX_MeasureConText (const char *text, int len, int step,
                qboolean force_bot_lead, qboolean detect_bots);
int         CL_KPX_DrawConText (int x, int y, const char *text, int len, int step,
                int xor_mask, const float *rgb, float icon_alpha,
                qboolean force_bot_lead, qboolean detect_bots);
int         CL_KPX_MeasureScoreText (const char *s, float scale,
                qboolean force_bot_lead, qboolean detect_bots, qboolean absorb_pad);
int         CL_KPX_DrawScoreText (int x, int y, const char *s, const float *color,
                float scale, float alpha, qboolean force_bot_lead, qboolean detect_bots,
                qboolean absorb_pad);

#endif /* CL_KPX_FX_H */
