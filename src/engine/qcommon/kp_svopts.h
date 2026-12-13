/*
 * kp_svopts.h: Client-side remote KPX server-option override registry.
 *
 * Keeps the user's archived local cvars untouched while obeying remote KPX
 * servers for KP_SYNC_SERVER_OPT features, falling back to stock vanilla
 * defaults on non-KPX servers, and using local feature cvars when offline/hosting.
 */
#ifndef KP_SVOPTS_H
#define KP_SVOPTS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Clear all remote overrides (call on CL_ClearState / CL_Disconnect). */
void    KP_OptReset (void);

/* Parse one "\x7Fp opts k1=v1;k2=v2;..." payload string from a remote KPX server. */
void    KP_OptApplyLine (const char *payload);

/* Mark that the remote server finished sending initial options ("\x7Fp optsend"). */
void    KP_OptMarkSynced (void);

/* Returns 1 if connected to a remote server that sent KPX options, else 0. */
int     KP_OptIsRemoteKPX (void);

/* If a remote server sent an override for cvar, copies it to out (if non-NULL) and returns 1. */
int     KP_OptGetRemote (const char *cvar, char *out, int out_size);

/* Resolve effective float value for a feature cvar:
 *  - Hosting / offline (Com_ServerState() != 0): local cvar value (or stock_default if unset).
 *  - Remote KPX server with key: server's float value.
 *  - Remote non-KPX server (or key not sent):
 *      KP_SYNC_SERVER_OPT -> stock_default
 *      KP_SYNC_CLIENT     -> local cvar value (or stock_default if unset)
 */
float   KP_OptGetFloat (const char *cvar, float stock_default);

/* Convenience boolean check (effective value != 0 -> 1, else 0). */
int     KP_OptEnabled (const char *cvar);

/* Optional dependency injection hooks for standalone unit tests (feat_test.exe). */
typedef int (*kp_opt_serverstate_fn) (void);
typedef int (*kp_opt_localcvar_fn) (const char *cvar, char *out, int out_size);
void    KP_OptSetHooks (kp_opt_serverstate_fn server_state_fn, kp_opt_localcvar_fn local_cvar_fn);

#ifdef __cplusplus
}
#endif

#endif /* KP_SVOPTS_H */
