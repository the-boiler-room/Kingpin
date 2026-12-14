/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/*
 * cl_votecore.h: Pure, engine-independent core logic for on-demand voting:
 *   - Net-score majority tallying (+1 Yes, -1 No, 0 Abstain, spec exclusion from threshold,
 *     immediate pass and mathematical-impossibility termination)
 *   - Map list filtering by BSP name or map title (case-insensitive substring)
 *   - BSP entity lump worldspawn "message" & gamemode flag parsing
 *   - Legacy MonkeyMod vote message parsing
 */
#ifndef CL_VOTECORE_H
#define CL_VOTECORE_H

#ifdef __cplusplus
extern "C" {
#endif

#define KP_VOTE_MAX_VOTERS		256
#define KP_VOTE_MAX_MAPS		4096
#define KP_VOTE_MAX_SERVERS		256
#define KP_VOTE_BSP_LEN			64
#define KP_VOTE_TITLE_LEN		96
#define KP_VOTE_ADDR_LEN		64
#define KP_VOTE_SERVER_NAME_LEN	64
#define KP_VOTE_DESC_LEN		160
#define KP_VOTE_MOVE_DELAY_MS	3000

/* Per-voter choice */
#define KP_VOTE_NONE			0
#define KP_VOTE_YES				1
#define KP_VOTE_NO				2
#define KP_VOTE_ABSTAIN			3

/* Vote lifecycle status */
#define KP_VSTAT_IDLE			0
#define KP_VSTAT_ACTIVE			1
#define KP_VSTAT_PASSED			2
#define KP_VSTAT_FAILED			3
#define KP_VSTAT_TIMEOUT		4

/* Vote action kinds */
#define KP_VKIND_NONE			0
#define KP_VKIND_MAP			1
#define KP_VKIND_KICK			2
#define KP_VKIND_RESTART		3
#define KP_VKIND_SERVER			4
#define KP_VKIND_CVAR			5

/* BSP gamemode hint flags */
#define KP_MAPFLAG_SP			1
#define KP_MAPFLAG_DM			2
#define KP_MAPFLAG_BAGMAN		4

typedef struct
{
	int		connected;		/* non-zero if player slot is an eligible voter */
	int		is_spec;		/* non-zero if spectator (can vote, excluded from majority threshold) */
	int		choice;			/* KP_VOTE_NONE / YES / NO / ABSTAIN */
} kp_vote_voter_t;

typedef struct
{
	int		active_players;		/* connected non-spectator players */
	int		spec_players;		/* connected spectators */
	int		yes_count;			/* +1 each */
	int		no_count;			/* -1 each */
	int		abstain_count;		/*  0 each */
	int		unvoted_count;		/* connected voters (active + spec) with KP_VOTE_NONE */
	int		needed;				/* majority of active_players: (active_players / 2) + 1 (min 1) */
	int		score;				/* yes_count - no_count */
	int		yes_more_needed;	/* max(0, needed - score) */
	int		yes_total_needed;	/* needed + no_count */
	int		status;				/* KP_VSTAT_ACTIVE, KP_VSTAT_PASSED, or KP_VSTAT_FAILED */
} kp_vote_tally_t;

/* Evaluates current voter states under exact KPX net-score voting rules. */
void KP_Vote_ComputeTally (const kp_vote_voter_t *voters, int max_voters, kp_vote_tally_t *out);

typedef struct
{
	char	bsp[KP_VOTE_BSP_LEN];
	char	title[KP_VOTE_TITLE_LEN];
	int		flags;				/* KP_MAPFLAG_* */
} kp_vote_map_t;

/* Returns 1 if filter is empty or matches substring of m->bsp or m->title (case-insensitive). */
int KP_Vote_MapMatchesFilter (const kp_vote_map_t *m, const char *filter);

/* Populates out_indices with indices into maps[] matching filter. Returns count written. */
int KP_Vote_FilterMaps (const kp_vote_map_t *maps, int count, const char *filter, int *out_indices, int max_out);

typedef struct
{
	char	addr[KP_VOTE_ADDR_LEN];			/* "host:port" or "ip:port" */
	char	name[KP_VOTE_SERVER_NAME_LEN];	/* display hostname */
	char	map[32];						/* current map */
	char	gametype[32];					/* gametype label if reported */
	int		players;						/* current players (-1 if unknown) */
	int		maxplayers;						/* max players (-1 if unknown) */
	int		ping;							/* round-trip ms (-1 if unknown) */
} kp_vote_server_t;

/* Strict validator for vote-to-move server addresses (host[:port] or IPv4[:port], max 60 chars, zero stufftext injection). */
int KP_Vote_ServerAddrSafe (const char *addr);

/* Strict security validator for server-setting voting ("vote set <cvar> <value>"):
   blocks sensitive/admin/path/network/engine cvars and rejects command-injection characters. */
int KP_Vote_IsSafeServerCvar (const char *name, const char *value);

/* Parses "\x7fp vbotdbg <allowed> <mask_hex> <hud_on>" sideband state message.
   Returns 1 on valid vbotdbg command, 0 otherwise. */
int KP_Vote_ParseBotDbgCmd (const char *s, int *out_allowed, unsigned int *out_mask, int *out_hud);

/* Copies src into dst stripping control chars, quotes, semicolons, and collapsing whitespace. */
void KP_Vote_SanitizeText (const char *src, char *dst, int dst_size);

/* Returns 1 if filter is empty or matches substring of server name, addr, map, or gametype (case-insensitive). */
int KP_Vote_ServerMatchesFilter (const kp_vote_server_t *s, const char *filter);

/* Populates out_indices with indices into servers[] matching filter. Returns count written. */
int KP_Vote_FilterServers (const kp_vote_server_t *servers, int count, const char *filter, int *out_indices, int max_out);

/* Parses a BSP entity lump string to extract worldspawn's "message" and gamemode spawn flags. */
void KP_Vote_ParseEntLump (const char *ents, int len, char *out_title, int title_size, int *out_flags);

/* Legacy MonkeyMod print events for fallback HUD support */
#define KP_VLEG_NONE			0
#define KP_VLEG_START_MAP		1
#define KP_VLEG_START_ADMIN		2
#define KP_VLEG_PROGRESS		3
#define KP_VLEG_PASSED			4
#define KP_VLEG_FAILED			5

int KP_Vote_ParseLegacyPrint (const char *msg, char *out_desc, int desc_size, int *out_yes, int *out_total);

/* Parses an indented MonkeyMod/CompBots "maplist" response line (e.g. "   team_fucked_2018   team_japan")
   into 0..4 map BSP tokens. Returns number of tokens parsed (0 if line is not a maplist entry). */
int KP_Vote_ParseLegacyMapLine (const char *line, char out_maps[4][KP_VOTE_BSP_LEN]);

/* Parses a possibly multi-line MonkeyMod/CompBots "maplist" svc_print chunk while tolerating
   interleaved non-maplist PRINT_HIGH game messages (deposits, steals, joins).
   in_out_state: 1 = waiting for header, 2 = collecting rows.
   Returns number of map tokens appended to out_maps (up to max_out).
   Sets *out_consume = 1 when the chunk belonged to the maplist response (suppress console spam). */
int KP_Vote_ParseLegacyMapChunk (const char *msg, int *in_out_state,
	char (*out_maps)[KP_VOTE_BSP_LEN], int max_out,
	int *out_saw_header, int *out_saw_anymap, int *out_consume);

/* Returns 1 if the local player called the legacy MonkeyMod vote announced by msg. */
int KP_Vote_IsLegacyCaller (const char *msg, const char *local_name);

/* Returns 1 if F1/F2/F3 should be intercepted for quick-voting outside the F4 menu:
   only while a vote is active AND the local player has not voted yet (unlocking F1 scoreboard immediately once voted). */
int KP_Vote_ShouldInterceptVoteKey (int status, int my_vote);

/* Smooth ease-out curve in [0, 1] for lower-left panel slide animation. */
float KP_Vote_SlideEase (float t);

/* Converts raw captured-mouse counts into virtual vote-menu cursor pixels scaled by sensitivity. */
float KP_Vote_MouseSpeedScale (float sensitivity);

/* Whole seconds remaining (ceiling of remaining ms / 1000, clamped >= 0). */
int KP_Vote_RemainingSeconds (int msec_left, int elapsed_ms);

/* Returns 1 if the lower-left vote HUD panel should be slid IN, 0 to slide OUT:
   - Active + unvoted: visible (1)
   - Active + already voted: visible briefly for cast_hold_ms confirmation, then slides out (0)
   - Passed / Failed / Timeout: slides back in for result_hold_ms, then slides out (0) */
int KP_Vote_HudWantVisible (int status, int my_vote, int now_ms, int cast_ms, int cast_hold_ms,
	int end_ms, int result_hold_ms);

#ifdef __cplusplus
}
#endif

#endif /* CL_VOTECORE_H */
