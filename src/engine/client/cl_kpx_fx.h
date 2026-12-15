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

/* End-of-game Bagman winner + MVP titlesafe top-center banner. */
void        CL_KPX_DrawBagmanBanner (void);
int         CL_KPX_BagmanBannerBottomPx (void);

/* Crash client-side bomb lowering while planting / raising on retract / lowered drop. */
void        CL_KPX_ApplyBombLowerView (entity_t *gun, const player_state_t *ps);
void        CL_KPX_ApplyBombLowerWorld (const entity_state_t *s1, entity_t *ent);
int         CL_KPX_CrashLocalTeamBit (void);
qboolean    CL_KPX_IsCrashMode (void);

/* Crash melee kick (crash_kick): 1st-person kicking leg and 3rd-person kick animation state. */
void        CL_KPX_OnCrashKick (int entnum, int dur_ms, int hit_kind);
qboolean    CL_KPX_GetKickAnim (int entnum, float *out_kick_deg, float *out_lean_deg);
qboolean    CL_KPX_GetPlayerKickLegSpec (int pslot, unsigned *out_leg_mask, vec3_t out_hip);
void        CL_KPX_AddViewKickLeg (const player_state_t *ps, const player_state_t *ops);
void        CL_KPX_ApplyKickViewWeapon (entity_t *gun);

/* Team color-coding for server notifications above chat (cl_server_feed). */
#define KPX_TEAMCOLOR_NONE   0
#define KPX_TEAMCOLOR_RED    1
#define KPX_TEAMCOLOR_BLUE   2
#define KPX_TEAMCOLOR_YELLOW 3

int         CL_KPX_ClassifyServerLineTeam (const char *line);
void        CL_KPX_ObserveServerLine (const char *line);
qboolean    CL_KPX_IsTeamStatusMessage (const char *msg);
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
