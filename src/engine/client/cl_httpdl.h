/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/
/*
 * cl_httpdl.h -- Native WinHTTP HTTP/HTTPS FastDL client with defense-in-depth
 *                anti-SSRF (static + post-DNS + per-redirect), SHA-256 verification,
 *                and clean automatic UDP fallback.
 *
 * No engine-global dependencies: cl_parse.c / cl_main.c and standalone unit tests
 * both link against this module directly.
 */
#ifndef CL_HTTPDL_H
#define CL_HTTPDL_H

#include <stddef.h>
#include <stdint.h>

#define HTTPDL_MAX_URL_LEN          512
#define HTTPDL_MAX_RELPATH_LEN      256
#define HTTPDL_MAX_DOWNLOAD_BYTES   (256ULL * 1024ULL * 1024ULL)
#define HTTPDL_MAX_REDIRECTS        5
#define HTTPDL_CONNECT_TIMEOUT_MS   5000
#define HTTPDL_RECV_TIMEOUT_MS      15000
#define HTTPDL_MAX_FAILED_CACHE     256

typedef enum
{
	HTTPDL_CMD_INVALID = 0,
	HTTPDL_CMD_BASE    = 1,
	HTTPDL_CMD_GET     = 2
} httpdl_cmd_t;

typedef enum
{
	HTTPDL_POLL_IDLE    = 0,
	HTTPDL_POLL_RUNNING = 1,
	HTTPDL_POLL_DONE    = 2,
	HTTPDL_POLL_FAILED  = 3
} httpdl_poll_t;

typedef enum
{
	HTTPDL_OK = 0,
	HTTPDL_ERR_EMPTY,
	HTTPDL_ERR_TOO_LONG,
	HTTPDL_ERR_BAD_CHAR,
	HTTPDL_ERR_BAD_SCHEME,
	HTTPDL_ERR_USERINFO,
	HTTPDL_ERR_QUERY_OR_FRAG,
	HTTPDL_ERR_BAD_HOST,
	HTTPDL_ERR_PRIVATE_HOST,
	HTTPDL_ERR_BAD_PORT,
	HTTPDL_ERR_BAD_PATH,
	HTTPDL_ERR_BAD_HASH,
	HTTPDL_ERR_DNS_FAILED,
	HTTPDL_ERR_REDIRECT_LOOP,
	HTTPDL_ERR_HTTP_STATUS,
	HTTPDL_ERR_TOO_LARGE,
	HTTPDL_ERR_SIZE_MISMATCH,
	HTTPDL_ERR_HASH_MISMATCH,
	HTTPDL_ERR_IO,
	HTTPDL_ERR_CANCELLED,
	HTTPDL_ERR_NETWORK
} httpdl_status_t;

/* Lifecycle: Init at client startup, Reset on disconnect/map-change/ESC, Shutdown at exit. */
void CL_HttpDL_Init (void);
void CL_HttpDL_Shutdown (void);
void CL_HttpDL_Reset (void);

/* Returns 1 if an IPv4 address belongs to a private/loopback/link-local/CGNAT/reserved range. */
int CL_HttpDL_IsPrivateAddress (const unsigned char ip4[4]);

/* Human-readable short status string. */
const char *CL_HttpDL_StatusString (httpdl_status_t st);

/* Defense-in-depth static validators (mirroring kpxded2/server/sv_httpdl.c + modstack @moddir/). */
httpdl_status_t CL_HttpDL_ValidateBaseUrl (const char *url, int allow_private,
	char *normalized_out, size_t normalized_size);
httpdl_status_t CL_HttpDL_ValidateRelPath (const char *rel_path);
httpdl_status_t CL_HttpDL_ValidateSha256 (const char *sha256_hex);
httpdl_status_t CL_HttpDL_BuildFileUrl (const char *base_url, const char *rel_path,
	int allow_private, char *out_url, size_t out_size);
httpdl_status_t CL_HttpDL_ResolveRedirectUrl (const char *current_url, const char *location,
	int allow_private, char *out_url, size_t out_size);

/* Post-DNS SSRF check: resolves host via getaddrinfo and validates every returned IPv4/IPv6 address. */
httpdl_status_t CL_HttpDL_ValidateResolvedHost (const char *host, int allow_private);

/*
 * Parses the trimmed arguments of a "\x7Fp httpdl <args>" server directive.
 * - "base <url>": validates and stores the normalized base URL and server_is_private; returns HTTPDL_CMD_BASE.
 * - "get <rel_path> <size> [<sha256>]": validates fields, fills optional outputs, returns HTTPDL_CMD_GET.
 * - Anything malformed or containing '$'/quotes/';'/'\\'/control chars returns HTTPDL_CMD_INVALID.
 */
httpdl_cmd_t CL_HttpDL_HandlePatchArgs (const char *args, int server_is_private,
	char *out_get_relpath, int relpath_sz,
	unsigned long long *out_get_size,
	char *out_get_sha256, int sha_sz);

/* Per-connection state helpers. */
int CL_HttpDL_HasBaseUrl (void);
const char *CL_HttpDL_GetBaseUrl (void);
int CL_HttpDL_IsFailed (const char *rel_path);
void CL_HttpDL_MarkFailed (const char *rel_path);

/*
 * Starts an asynchronous background download of rel_path from the active base_url into dest_path
 * (streamed to "<dest_path>.http.tmp", SHA-256 verified when expected_sha256 is non-empty,
 * size verified when expected_size > 0, and atomically moved into dest_path on completion).
 * Returns 1 if started, or 0 immediately on validation/state failure (caller falls back to UDP).
 */
int CL_HttpDL_Start (const char *rel_path, const char *dest_path,
	unsigned long long expected_size, const char *expected_sha256,
	char *out_err, int err_sz);

/* Cancels any active background download, unblocks WinHTTP cleanly, joins worker thread, and removes .tmp. */
void CL_HttpDL_Cancel (void);

/* Returns 1 while a download is running or has a terminal result awaiting CL_HttpDL_Poll(). */
int CL_HttpDL_IsActive (void);

/*
 * Polls the active download state:
 * - HTTPDL_POLL_IDLE:    nothing active
 * - HTTPDL_POLL_RUNNING: download in progress (*out_percent in 0..99)
 * - HTTPDL_POLL_DONE:    verified file installed atomically at dest_path (*out_percent = 100); resets to IDLE
 * - HTTPDL_POLL_FAILED:  .tmp already deleted, rel_path cached as failed for this connection,
 *                        out_err populated; resets to IDLE so caller can fall back to UDP immediately.
 */
httpdl_poll_t CL_HttpDL_Poll (int *out_percent, char *out_err, int err_sz);

/* Progress / current target inspection for HUD/status display. */
void CL_HttpDL_GetProgress (unsigned long long *out_downloaded, unsigned long long *out_total, int *out_percent);
int CL_HttpDL_GetCurrentFile (char *out_relpath, int relpath_sz, char *out_destpath, int destpath_sz);

#endif /* CL_HTTPDL_H */
