/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_hudcore.h: Pure, engine-independent math and logic for:
 *   1. Smooth flashlight target matching & exponential smoothing
 *   2. Hurt direction indicator world-yaw extraction & edge gradient weights
 *   3. Player-relevant kill notification classification & 3-second top-pinning
 */
#ifndef CL_HUDCORE_H
#define CL_HUDCORE_H

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 1. Smooth Flashlight ---- */

typedef struct
{
	int		time_ms;
	float	origin[3];
	float	forward[3];
} cl_fl_pose_t;

/* Perpendicular distance from pt to forward ray (ray_org, ray_fwd).
   Writes projection distance along ray to *out_along if non-NULL. */
float CL_FL_RayPointDist (const float ray_org[3], const float ray_fwd[3], const float pt[3], float *out_along);

/* Returns 1 if server EF_FLASHLIGHT spot belongs to the local player, else 0. */
int CL_FL_MatchLocalSpot (const cl_fl_pose_t *hist, int hist_count, int now_ms, int max_age_ms,
	const float live_hit[3], int has_live_hit, const float spot[3],
	float best_other_dist, int was_local_active);

/* Exponentially smooths smooth_pos toward target_pos; snaps if farther than snap_dist. */
void CL_FL_SmoothStep (float smooth_pos[3], const float target_pos[3], float dt_sec, float tau_sec, float snap_dist);

/* Returns 1 iff entity slot `entnum` is a valid live remote player that may own a 3P flashlight
   (excludes local player, world/prop/NPC/EF_FLASHLIGHT entities beyond active maxclients, dead/non-solid). */
int CL_FL_IsOtherPlayerCandidate (int entnum, int local_entnum, int sv_max_clients, int engine_max_clients,
	int same_frame, int modelindex, int solid, unsigned int effects, unsigned int renderfx, int has_playerskin);

/* Protocol-32-safe EF_FLASHLIGHT owner tagging in unused s.frame (modelindex == 0). */
#define CL_FL_FRAME_MAGIC			0x4C00u
#define CL_FL_FRAME_MASK			0xFC00u
#define CL_FL_OWNER_MASK			0x03FFu

/* Decodes owner edict index (1..1023) from EF_FLASHLIGHT s.frame, or 0 if untagged. */
int CL_FL_DecodeSpotOwner (int s_frame);

/* Inserts or merges a snapshot EF_FLASHLIGHT spot into spots[0..max_spots-1].
   Tagged spots (owner > 0) deduplicate strictly by owner; untagged spots (owner == 0)
   collapse clusters within merge_dist units so Crash per-ucmd bursts never overflow FL_MAX_SPOTS.
   Returns 1 if inserted/updated, 0 if full. */
int CL_FL_MergeSpotCluster (float spots[][3], int owners[], int *count, int max_spots,
	const float origin[3], int owner, float merge_dist);

/* Computes how many milliseconds to shift wall-clock flashlight timers after a pause, synchronous
   screenshot encode, or single-frame hitch without masking genuine network timeouts. */
int CL_FL_ComputeStallShift (int raw_dt_ms, int pending_stall_ms, int is_paused, int was_paused, int local_missed);

/* Rate-independent (10 Hz .. 60 Hz) drop decision for an active local flashlight on servers without
   authoritative vrfl sync. Drops promptly on explicit recent_off; holds indefinitely while
   cull_likely (sky, alpha/grate, far PHS/area cull, or aiming up) and player didn't toggle off;
   only times out after sustained miss when staring at a close solid wall in the same area. */
int CL_FL_ShouldDropLocal (int missed_snaps, int unseen_ms, int recent_off, int cull_likely);

/* Brackets a monotonic ascending timestamp array `times[0..count-1]` around `render_ms`
   (never extrapolating backwards past times[0], clamping forward extrapolation to max_extrap_ms).
   Writes bracket indices [out_from_idx, out_to_idx] and interpolation factor *out_lerp.
   Returns 1 on success, 0 on invalid input. */
int CL_View_BracketTimes (const int *times, int count, double render_ms, float max_extrap_ms,
	int *out_from_idx, int *out_to_idx, float *out_lerp);

/* Rate-independent (10 Hz .. 60 Hz) drop decision for an external 3P player flashlight tracker. */
int CL_FL_ShouldDropExternal (int missed_snaps, int unseen_ms);

/* ---- 2. Hurt Direction Indicator ---- */

/* Wraps angle in degrees to (-180, +180]. */
float CL_Hurt_NormAngle180 (float deg);

/* Extracts world-space attack yaw from Kingpin's damage kick
   (d_roll > 0 = attacker right, d_pitch < 0 = attacker front).
   Returns 1 on success, 0 if kick is too small to determine direction. */
int CL_Hurt_YawFromKickDelta (float view_yaw, float d_pitch, float d_roll, float *out_attack_yaw);

/* Extracts world-space attack yaw from raw player_state_t.kick_angles after
   subtracting Kingpin's run_pitch/run_roll movement tilt and rejecting walking bob
   and local weapon recoil. Returns 1 on success, 0 if kick is noise/absent. */
int CL_Hurt_YawFromKickClean (float view_yaw, float kick_pitch, float kick_roll,
	const float vel[3], int recently_fired, float *out_attack_yaw);

/* Scores a world-space shooter/attacker candidate (muzzle flash, attack sound,
   flamethrower, or nearby hostile) relative to the victim.
   Returns > 0.0f if valid (higher = better match) and writes world attack yaw to *out_yaw.
   Returns <= 0.0f if candidate should be rejected (occluded, out of range, facing away). */
float CL_Hurt_ScoreShooter (const float victim_org[3], const float shooter_org[3],
	const float shooter_fwd[3], int has_fwd, int los_clear, int same_frame, int age_ms,
	int is_melee, int is_projectile, int has_blood_yaw, float blood_yaw, float *out_yaw);

/* Extracts world-space attack yaw pointing from victim_org toward source_org.
   Returns 1 on success, 0 if points coincide horizontally. */
int CL_Hurt_YawFromWorldPoints (const float victim_org[3], const float source_org[3], float *out_attack_yaw);

/* Computes relative screen angle in (-180, +180]:
   0 = front (top), +90 = right, -90 = left, +/-180 = behind (bottom). */
float CL_Hurt_RelativeAngle (float view_yaw, float attack_yaw);

/* Directional edge gradient weight in [0, 1] at a normalized screen border point
   (sample_x in [-1, 1] left..right, sample_y in [-1, 1] top..bottom). */
float CL_Hurt_EdgeWeight (float rel_deg, float sample_x, float sample_y);

/* Fade envelope alpha in [0, 1] for an indicator of age_ms out of duration_ms. */
float CL_Hurt_FadeAlpha (int age_ms, int duration_ms, float peak_intensity);

/* ---- 3. Player-Relevant Kill Notifications, Killer Stats & Server Feed ---- */

#define CL_NOTIFY_NORMAL		0
#define CL_NOTIFY_KILLER		1	/* local player scored the kill (yellow pill, dark text) */
#define CL_NOTIFY_VICTIM		2	/* local player was killed (pink pill, dark text) */
#define CL_NOTIFY_SERVER		3	/* non-death server message (routed to feed above chat) */
#define CL_NOTIFY_SUPPRESSED	4	/* folded inline into a death line (console scrollback only) */

#define CL_NOTIFY_PIN_MIN_MS	3000

#define CL_ARMOR_NONE			0
#define CL_ARMOR_LIGHT			1
#define CL_ARMOR_HEAVY			2

typedef struct
{
	char	killer_name[64];
	int		has_health;
	int		health;
	int		head_type;		/* CL_ARMOR_NONE / LIGHT (LH) / HEAVY (HH) */
	int		head_val;
	int		body_type;		/* CL_ARMOR_NONE / LIGHT (LB) / HEAVY (HB) */
	int		body_val;
	int		legs_type;		/* CL_ARMOR_NONE / LIGHT (LL) / HEAVY (HL) */
	int		legs_val;
} cl_kill_stats_t;

/* Parses a killer health and/or armor status line from MonkeyMod or KPX servers:
   - "<killer> had <N> health"
   - "<killer> had + <N>  LH <h>  HB <b>  HL <l>" (any subset)
   - "<killer> had LH <h>  LB <b>  LL <l>" (armor only)
   Returns 1 if valid (at least health or one positive armor piece), else 0. */
int CL_ParseKillerStats (const char *msg, cl_kill_stats_t *out);

/* Returns 1 if a server LA_GAME print is a death/obituary message belonging in the
   upper-left kill feed, or 0 if it is a non-death server message for the feed above chat. */
int CL_IsDeathMessage (const char *msg, int is_print_medium);

/* Returns 1 if a PRINT_CHAT server line is actually a player connection-status message
   (e.g. "<name> connected", "<name> connected from <country>", "<name> disconnected")
   that should route to the system message feed with its dark pill rather than chat. */
int CL_IsServerConnectMessage (const char *msg);

/* Classifies a PRINT_MEDIUM obituary line against the local player's name.
   Returns CL_NOTIFY_KILLER, CL_NOTIFY_VICTIM, or CL_NOTIFY_NORMAL. */
int CL_ObitClassify (const char *msg, const char *player_name);

typedef struct
{
	const char	*name;
	int			team_color;		/* KPX_TEAMCOLOR_NONE / RED / BLUE / YELLOW */
} cl_obit_player_t;

typedef struct
{
	int			start;
	int			len;
	int			team_color;
} cl_obit_span_t;

/* Resolves up to 2 player-name spans (victim, killer) in a teamplay death message
   for team-colored rendering. Returns 0 if local_player_name is involved as either
   victim or killer, or if no player names have a team color. */
int CL_ObitResolveNameSpans (const char *line, int line_len,
	const char *local_player_name,
	const cl_obit_player_t *players, int num_players,
	cl_obit_span_t out_spans[2]);

typedef struct
{
	int		line_id;
	int		age_ms;
	int		kind;		/* CL_NOTIFY_NORMAL / KILLER / VICTIM */
} cl_notify_cand_t;

/* Selects up to max_visible lines (chronological order) from chronological candidates,
   pinning player-relevant lines (kind != 0) at the top until age_ms >= pin_min_ms and
   extending their lifetime to highlight_life_ms. Returns count written to out_ids. */
int CL_NotifySelectLines (const cl_notify_cand_t *cands, int count, int max_visible,
	int normal_life_ms, int highlight_life_ms, int pin_min_ms, int *out_ids);

/* ---- 4. Crash Pre-Round Hold Countdown & Last-Alive Team Counter Glow ---- */

/* Evaluates live pre-round hold countdown state.
   Returns 1 while active (live_rem_ms > 0), writing:
     *out_disp_sec : integer seconds remaining (ceil: 3, 2, 1)
     *out_frac     : remaining fraction in (0, 1] for progress bar
     *out_pop      : tick-change accent pulse in [0, 1] for crisp digit emphasis
   Returns 0 when expired or invalid (instant teardown, zero ghost frames). */
int CL_CrashHold_Eval (int rem_ms, int total_ms, int elapsed_ms,
	int *out_disp_sec, float *out_frac, float *out_pop);

/* Evaluates whether the Crash last-player-alive fast pulsing glow should render
   behind the local team's "1" alive counter.
   Returns 1 only when in Crash, enabled, alive (PM_NORMAL + health > 0 + visible HUD),
   on team 1 or 2 (not spectating), round active, alive_ally == 1, and contested
   (alive_enemy > 0 || bomb_planted). Writes smooth 3.0 Hz pulse in [0, 1] to *out_pulse. */
int CL_CrashLastAlive_Eval (int is_crash, int enabled, int is_alive_normal,
	int local_team, int alive_ally, int alive_enemy, int bomb_planted, int round_over,
	int realtime_ms, float *out_pulse);

/* Parses Crash legacy statusbar alive counter string "<ally> v <enemy>" (strict).
   Returns 1 on exact match, else 0. */
int CL_CrashParseLegacyAlivePair (const char *str, int *out_ally, int *out_enemy);

/* ---- 5. Bot Player Name & Inline '+' Icon Detection ---- */

/* Returns 1 if name is a KPX/JoyBots '+'-prefixed bot name ('+' followed by printable non-space). */
int CL_BotIsPlayerName (const char *name);

/* Returns 1 if text[pos] ('+') is the leading '+' of a known bot name in bot_names[],
   handling alive chat, dead/team/spec tag prefixes like "(dead)+Bot", ":(dead)+Bot",
   "(TEAM)+Bot", "[dead]+Bot", "+(dead)Bot", radio "(+Bot):RADIO:", killfeed, and
   12/13-char scoreboard truncation, while rejecting math/normal '+' strings. */
int CL_BotIsPlusInText (const char *text, int pos, int len,
	const char *const *bot_names, int num_bots);

/* ---- 6. Crash Vector Radar Visibility & Spectator Flags ---- */

#define CL_CRADAR_FLAG_TEAM1		0x01
#define CL_CRADAR_FLAG_TEAM2		0x02
#define CL_CRADAR_FLAG_BOMB_PLANTED	0x04
#define CL_CRADAR_FLAG_BOMB_CARRY	0x08
#define CL_CRADAR_FLAG_VIP_MAP		0x10
#define CL_CRADAR_FLAG_SPECTATOR	0x20	/* viewer is spectating (dead teammate or team-0 spec) */
#define CL_CRADAR_FLAG_CHASING		0x40	/* spectator is chasing a live player */
#define CL_CRADAR_FLAG_COUNTS		0x80	/* bits 8..15 = left count, bits 16..23 = right count */

/* Evaluates whether the Crash vector radar should draw this frame.
   Allows alive play (PM_NORMAL), free-cam/dead spectating (PM_SPECTATOR / PM_DEAD),
   and chasecam spectating (PM_FREEZE when actively chasing), while hiding on
   endgame intermission (non-chase PM_FREEZE), hidden HUD, winner banner, or timeout. */
int CL_CrashRadar_ShouldDraw (int opt_enabled, int kpx_opts_enabled,
	int radar_valid, int age_ms, int timeout_ms,
	int is_active, int frame_valid, int hide_hud,
	int is_pm_freeze, int is_chase_pmove, int cradar_flags,
	int has_winner_banner);

/* ---- 6b. Bagman End-of-Match Winner Banner Intermission Gating ---- */

#define CL_BMLAYOUT_HAS_SCOREBOARD		0x01	/* layout contains Bagman team scoreboard (tscore/teampic) */
#define CL_BMLAYOUT_NON_INTERMISSION	0x02	/* layout contains chase, respawn, pregame, team-join, or transient hud prompt */

/* Parses a Quake2/Kingpin layout string and returns CL_BMLAYOUT_* classification flags. */
int CL_BagmanLayout_Classify (const char *layout);

/* Determines whether the Bagman end-of-match winner banner should display this frame.
   Prevents premature banners during chase-cam spectating, gibbed deaths, pregame/team-join,
   no-spec spectator freeze, deposit popups, and mid-demo layouts while preserving both
   authoritative \x7Fp bmwin intermissions and vanilla/3rd-party Bagman intermission fallbacks. */
int CL_BagmanBanner_ShouldShow (int has_bmwin, int is_bagman, int opt_enabled,
	int is_active, int frame_valid, int is_pm_freeze, int is_demo,
	int pm_flags_no_pred, int pm_time, int max_clients,
	int gunindex, int layout_bit1, int hide_hud, int health,
	int is_intermission_darken, int layout_flags);

/* ---- 7. Bindable Vote Keys (F1-F4 defaults; situational non-exclusive F1-F3) ---- */

typedef enum
{
	CL_VKEY_MENU = 0,		/* default F4 — mutually exclusive with regular binds */
	CL_VKEY_YES = 1,		/* default F1 — situational (shared with regular binds) */
	CL_VKEY_NO = 2,			/* default F2 — situational (shared with regular binds) */
	CL_VKEY_ABSTAIN = 3,	/* default F3 — situational (shared with regular binds) */
	CL_VKEY_COUNT = 4
} cl_vote_key_slot_t;

/* Maps a Customize Controls bind command ("votemenu", "vote_yes", "vote_no", "vote_abstain")
   to cl_vote_key_slot_t, or -1 for any regular command. */
int CL_VoteKey_SlotFromCmd (const char *cmd);

/* Returns 1 for situational vote keys (Yes/No/Abstain) that coexist with regular game binds,
   or 0 for Vote Menu (mutually exclusive with regular game binds). */
int CL_VoteKey_IsSituational (int slot);

/* Normalizes a keynum (upper ASCII A..Z -> lower a..z) and validates it for vote binding.
   Rejects reserved keys (ESCAPE=27, backtick/tilde, <=0, >=256). Returns normalized keynum or -1. */
int CL_VoteKey_Normalize (int keynum);

/* Assigns keynum to vote_keys[slot], clearing any other vote slot using keynum.
   Writes *out_clear_regular = 1 for CL_VKEY_MENU, 0 for situational slots (Yes/No/Abstain).
   Returns 1 on success, 0 if slot or keynum is invalid. */
int CL_VoteKey_Assign (int vote_keys[CL_VKEY_COUNT], int slot, int keynum, int *out_clear_regular);

/* Updates vote_keys[] when a regular (non-vote) action is bound to keynum:
   clears CL_VKEY_MENU if it used keynum, while strictly preserving situational Yes/No/Abstain.
   Returns 1 if any vote slot was cleared, else 0. */
int CL_VoteKey_OnRegularBound (int vote_keys[CL_VKEY_COUNT], int keynum);

/* Formats a compact HUD keycap label (e.g. "f1" -> "F1", "y" -> "Y", "MOUSE4" -> "M4",
   "MWHEELUP" -> "MWU", "SPACE" -> "SPC") for Active Vote buttons and close hints. */
void CL_VoteKey_FormatHudLabel (const char *raw_keyname, char *out, int out_sz);

#ifdef __cplusplus
}
#endif

#endif /* CL_HUDCORE_H */
