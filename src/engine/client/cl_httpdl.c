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
 * cl_httpdl.c -- Native WinHTTP FastDL client with defense-in-depth anti-SSRF,
 *                manual per-redirect validation, streaming SHA-256 verification,
 *                and clean cancellation / UDP fallback.
 */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <process.h>
#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")
#endif
#endif

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cl_httpdl.h"
#include "../qcommon/sha256.h"

#ifdef _WIN32
#ifndef WINHTTP_OPTION_REDIRECT_POLICY
#define WINHTTP_OPTION_REDIRECT_POLICY 88
#endif
#ifndef WINHTTP_OPTION_REDIRECT_POLICY_NEVER
#define WINHTTP_OPTION_REDIRECT_POLICY_NEVER 0
#endif
#ifndef WINHTTP_OPTION_SECURE_PROTOCOLS
#define WINHTTP_OPTION_SECURE_PROTOCOLS 84
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 0x00000800
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

static void HttpDL_EnableModernTls (HINTERNET hSession)
{
	DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
	if (!WinHttpSetOption (hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos)))
	{
		protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
		WinHttpSetOption (hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
	}
}
#endif

typedef struct
{
	int            is_https;
	int            is_ipv6;
	uint16_t       port;
	char           host[256];            /* unbracketed host for getaddrinfo */
	char           host_winhttp[260];    /* bracketed for IPv6, plain otherwise */
	char           authority[280];       /* raw authority (host[:port] or [ipv6][:port]) */
	char           path[HTTPDL_MAX_URL_LEN];
} httpdl_parsed_url_t;

#ifdef _WIN32
/* Ablation 7c: Refcounted persistent WinHTTP session + per-origin keep-alive connection pool.
 * Pooled hSession and append-only hConnect slots stay alive across consecutive FastDL files
 * (avoiding WinHttpOpen/TCP/TLS handshakes per asset) while preserving E-03's strict lock
 * hierarchy (workers never acquire g_httpdl.cs; pool_cs & job_cs are independent leaf locks). */
#define HTTPDL_POOL_MAX_ORIGINS 4

typedef struct
{
	int         in_use;
	int         is_https;
	uint16_t    port;
	char        host_winhttp[260];
	HINTERNET   hConnect;
} httpdl_pool_conn_t;

typedef struct httpdl_pool_s
{
	volatile LONG       refcount;       /* 1 owned by g_httpdl.pool + 1 per job holding a ref */
	CRITICAL_SECTION    pool_cs;        /* leaf lock */
	HINTERNET           hSession;       /* persistent WinHTTP session */
	httpdl_pool_conn_t  conns[HTTPDL_POOL_MAX_ORIGINS];
} httpdl_pool_t;

/* E-03: Per-worker refcounted job state completely decoupled from g_httpdl.
 * The worker thread ONLY accesses its own httpdl_job_t and refcounted job->pool (never g_httpdl.cs),
 * so CL_HttpDL_Cancel() and CL_HttpDL_Shutdown() return immediately without blocking 5s
 * on getaddrinfo(), without UAF on g_httpdl.cs, and without dual-worker races. */
typedef struct httpdl_job_s
{
	volatile LONG       refcount;
	volatile LONG       cancel_flag;
	CRITICAL_SECTION    job_cs;
	HANDLE              thread;         /* owned exclusively by main thread */
	httpdl_pool_t       *pool;          /* refcounted shared session/connection pool */

	char                url[HTTPDL_MAX_URL_LEN];
	char                relpath[HTTPDL_MAX_RELPATH_LEN];
	char                destpath[512];
	char                tmppath[560];
	char                expected_sha[65];
	unsigned long long  expected_size;
	int                 allow_private;

	HINTERNET           active_session; /* non-pooled fallback only */
	HINTERNET           active_connect; /* non-pooled overflow origin only */
	HINTERNET           active_request; /* per-request handle closed immediately on Cancel */

	httpdl_poll_t       poll_state;
	unsigned long long  bytes_downloaded;
	unsigned long long  bytes_total;
	int                 percent;
	char                last_err[256];
	int                 mark_failed;
} httpdl_job_t;

static volatile LONG g_httpdl_live_workers = 0;
#endif

typedef struct
{
	int                 inited;
	int                 wsa_started;
#ifdef _WIN32
	CRITICAL_SECTION    cs;
	httpdl_job_t        *active_job;
	httpdl_pool_t       *pool;
	volatile LONG       job_seq;
#endif
	char                base_url[HTTPDL_MAX_URL_LEN];
	int                 has_base_url;
	int                 server_is_private;

	char                failed_files[HTTPDL_MAX_FAILED_CACHE][HTTPDL_MAX_RELPATH_LEN];
	int                 failed_count;
} httpdl_state_t;

static httpdl_state_t g_httpdl;

static void CopyStrSafe (char *dst, size_t dst_sz, const char *src)
{
	size_t n;
	if (!dst || dst_sz == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	n = strlen (src);
	if (n >= dst_sz)
		n = dst_sz - 1;
	memcpy (dst, src, n);
	dst[n] = '\0';
}

static void FormatErr (char *err, int err_sz, const char *fmt, ...)
{
	va_list ap;
	if (!err || err_sz <= 0)
		return;
	va_start (ap, fmt);
#ifdef _WIN32
	_vsnprintf (err, (size_t)err_sz, fmt, ap);
#else
	vsnprintf (err, (size_t)err_sz, fmt, ap);
#endif
	va_end (ap);
	err[err_sz - 1] = '\0';
}

static int AsciiStrEqCI (const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		int ca = (unsigned char)*a++;
		int cb = (unsigned char)*b++;
		if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
		if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
		if (ca != cb)
			return 0;
	}
	return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static int IsAsciiLowerEqual (const char *a, size_t alen, const char *lit)
{
	size_t i;
	size_t llen = strlen (lit);
	if (alen != llen)
		return 0;
	for (i = 0; i < alen; i++)
	{
		int ca = (unsigned char)a[i];
		if (ca >= 'A' && ca <= 'Z')
			ca += 'a' - 'A';
		if (ca != (unsigned char)lit[i])
			return 0;
	}
	return 1;
}

static int EndsWithIgnoreCase (const char *s, size_t slen, const char *suffix)
{
	size_t suflen = strlen (suffix);
	if (slen < suflen)
		return 0;
	return IsAsciiLowerEqual (s + slen - suflen, suflen, suffix);
}

const char *CL_HttpDL_StatusString (httpdl_status_t st)
{
	switch (st)
	{
	case HTTPDL_OK:                return "ok";
	case HTTPDL_ERR_EMPTY:         return "empty";
	case HTTPDL_ERR_TOO_LONG:      return "too_long";
	case HTTPDL_ERR_BAD_CHAR:      return "bad_char";
	case HTTPDL_ERR_BAD_SCHEME:    return "bad_scheme";
	case HTTPDL_ERR_USERINFO:      return "userinfo_disallowed";
	case HTTPDL_ERR_QUERY_OR_FRAG: return "query_or_fragment_disallowed";
	case HTTPDL_ERR_BAD_HOST:      return "bad_host";
	case HTTPDL_ERR_PRIVATE_HOST:  return "private_or_reserved_host";
	case HTTPDL_ERR_BAD_PORT:      return "bad_port";
	case HTTPDL_ERR_BAD_PATH:      return "bad_path";
	case HTTPDL_ERR_BAD_HASH:      return "bad_sha256";
	case HTTPDL_ERR_DNS_FAILED:    return "dns_failed";
	case HTTPDL_ERR_REDIRECT_LOOP: return "redirect_limit_exceeded";
	case HTTPDL_ERR_HTTP_STATUS:   return "http_status_error";
	case HTTPDL_ERR_TOO_LARGE:     return "file_too_large";
	case HTTPDL_ERR_SIZE_MISMATCH: return "size_mismatch";
	case HTTPDL_ERR_HASH_MISMATCH: return "sha256_mismatch";
	case HTTPDL_ERR_IO:            return "disk_io_error";
	case HTTPDL_ERR_CANCELLED:     return "cancelled";
	case HTTPDL_ERR_NETWORK:       return "network_error";
	default:                       return "unknown";
	}
}

/* ============================================================================
 * IPv4 / IPv6 / Hostname / Path Defense-in-Depth Validation (SSRF Protection)
 * ============================================================================ */

static int IsPrivateIPv4U32 (uint32_t ip)
{
	unsigned int a = (ip >> 24) & 0xFFu;
	unsigned int b = (ip >> 16) & 0xFFu;
	unsigned int c = (ip >> 8) & 0xFFu;

	if (a == 0u)                              return 1; /* 0.0.0.0/8 */
	if (a == 10u)                             return 1; /* 10.0.0.0/8 (RFC1918) */
	if (a == 100u && b >= 64u && b <= 127u)   return 1; /* 100.64.0.0/10 (CGNAT) */
	if (a == 127u)                            return 1; /* 127.0.0.0/8 (loopback) */
	if (a == 169u && b == 254u)               return 1; /* 169.254.0.0/16 (link-local / metadata) */
	if (a == 172u && b >= 16u && b <= 31u)    return 1; /* 172.16.0.0/12 (RFC1918) */
	if (a == 192u && b == 168u)               return 1; /* 192.168.0.0/16 (RFC1918) */
	if (a == 192u && b == 0u && (c == 0u || c == 2u))
		return 1; /* 192.0.0.0/24, 192.0.2.0/24 */
	if (a == 198u && (b == 18u || b == 19u))  return 1; /* 198.18.0.0/15 (benchmark) */
	if (a >= 224u)                            return 1; /* multicast / reserved / broadcast */
	return 0;
}

int CL_HttpDL_IsPrivateAddress (const unsigned char ip4[4])
{
	uint32_t ip;
	if (!ip4)
		return 1;
	ip = ((uint32_t)ip4[0] << 24) | ((uint32_t)ip4[1] << 16)
		| ((uint32_t)ip4[2] << 8) | (uint32_t)ip4[3];
	return IsPrivateIPv4U32 (ip);
}

/* Strict dotted-quad IPv4 parser (rejects octal leading zeroes, hex, and integer shorthand). */
static int ParseStrictIPv4 (const char *host, size_t len, uint32_t *out_ip)
{
	uint32_t parts[4];
	int part_idx = 0;
	size_t i = 0;

	while (i < len && part_idx < 4)
	{
		size_t start = i;
		uint32_t val = 0;

		while (i < len && host[i] >= '0' && host[i] <= '9')
		{
			val = val * 10u + (uint32_t)(host[i] - '0');
			if (val > 255u)
				return 0;
			i++;
		}
		if (i == start)
			return 0;
		/* Reject leading zero like 0177.0.0.1 (octal SSRF bypass) */
		if ((i - start) > 1 && host[start] == '0')
			return 0;

		parts[part_idx++] = val;
		if (part_idx < 4)
		{
			if (i >= len || host[i] != '.')
				return 0;
			i++;
		}
	}

	if (part_idx != 4 || i != len)
		return 0;

	*out_ip = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
	return 1;
}

/* Detect obfuscated numeric IPv4 forms (decimal 2130706433, hex 0x7f000001, octal 0177.0.0.1). */
static int LooksLikeObfuscatedNumericHost (const char *host, size_t len)
{
	size_t i;
	int all_digits_or_dots = 1;

	if (len == 0)
		return 1;

	if (len >= 2 && host[0] == '0' && (host[1] == 'x' || host[1] == 'X'))
		return 1;

	for (i = 0; i < len; i++)
	{
		char c = host[i];
		if (!((c >= '0' && c <= '9') || c == '.'))
		{
			all_digits_or_dots = 0;
			break;
		}
	}
	if (all_digits_or_dots)
		return 1;

	/* Last label of a valid public DNS TLD is never purely numeric or 0x-prefixed. */
	{
		size_t last_dot = len;
		int last_all_num = 1;
		int last_hex_prefix = 0;
		size_t lstart, llen;

		for (i = len; i > 0; i--)
		{
			if (host[i - 1] == '.')
			{
				last_dot = i - 1;
				break;
			}
		}
		lstart = (last_dot == len) ? 0 : (last_dot + 1);
		llen = len - lstart;
		if (llen >= 2 && host[lstart] == '0' && (host[lstart + 1] == 'x' || host[lstart + 1] == 'X'))
			last_hex_prefix = 1;
		for (i = lstart; i < len; i++)
		{
			if (host[i] < '0' || host[i] > '9')
			{
				last_all_num = 0;
				break;
			}
		}
		if (llen > 0 && (last_all_num || last_hex_prefix))
			return 1;
	}

	return 0;
}

/* Parse IPv6 literal (without surrounding [...]) into 16 bytes for strict SSRF checking. */
static int ParseIPv6Bytes (const char *s, size_t len, unsigned char out[16])
{
	uint16_t words[8];
	int nwords = 0;
	int compress_at = -1;
	size_t i = 0;

	memset (words, 0, sizeof(words));
	memset (out, 0, 16);

	if (len < 2)
		return 0;

	if (s[0] == ':' && s[1] == ':')
	{
		compress_at = 0;
		i = 2;
		if (i == len)
			return 1; /* "::" */
	}

	while (i < len)
	{
		size_t start = i;
		uint32_t val = 0;
		int digits = 0;

		if (nwords >= 8)
			return 0;

		/* Trailing embedded IPv4 (e.g. ::ffff:127.0.0.1) */
		{
			size_t scan;
			int has_dot = 0;
			for (scan = i; scan < len && s[scan] != ':'; scan++)
			{
				if (s[scan] == '.')
				{
					has_dot = 1;
					break;
				}
			}
			if (has_dot)
			{
				uint32_t ip4 = 0;
				if (nwords > 6 || !ParseStrictIPv4 (s + i, len - i, &ip4))
					return 0;
				words[nwords++] = (uint16_t)((ip4 >> 16) & 0xFFFFu);
				words[nwords++] = (uint16_t)(ip4 & 0xFFFFu);
				i = len;
				break;
			}
		}

		while (i < len && s[i] != ':')
		{
			char c = s[i];
			uint32_t d;
			if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
			else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
			else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
			else return 0;
			if (++digits > 4)
				return 0;
			val = (val << 4) | d;
			i++;
		}
		if (i == start)
			return 0;

		words[nwords++] = (uint16_t)val;

		if (i < len)
		{
			if (s[i] != ':')
				return 0;
			i++;
			if (i == len)
				return 0; /* trailing single ':' */
			if (s[i] == ':')
			{
				if (compress_at >= 0)
					return 0; /* multiple "::" */
				compress_at = nwords;
				i++;
			}
		}
	}

	if (compress_at >= 0)
	{
		int zeros = 8 - nwords;
		int k;
		if (zeros < 1)
			return 0;
		for (k = nwords - 1; k >= compress_at; k--)
			words[k + zeros] = words[k];
		for (k = 0; k < zeros; k++)
			words[compress_at + k] = 0;
	}
	else if (nwords != 8)
	{
		return 0;
	}

	for (i = 0; i < 8; i++)
	{
		out[i * 2]     = (unsigned char)((words[i] >> 8) & 0xFFu);
		out[i * 2 + 1] = (unsigned char)(words[i] & 0xFFu);
	}
	return 1;
}

static int IsPrivateIPv6Bytes (const unsigned char ip6[16])
{
	int i;
	int all_zero_first_15 = 1;
	int zero_first_10 = 1;

	for (i = 0; i < 15; i++)
	{
		if (ip6[i] != 0)
			all_zero_first_15 = 0;
	}
	/* :: (unspecified) and ::1 (loopback) */
	if (all_zero_first_15 && (ip6[15] == 0 || ip6[15] == 1))
		return 1;

	/* fc00::/7 (unique local) */
	if ((ip6[0] & 0xFEu) == 0xFCu)
		return 1;

	/* fe80::/10 (link-local) and fec0::/10 (deprecated site-local) */
	if (ip6[0] == 0xFEu && ((ip6[1] & 0xC0u) == 0x80u || (ip6[1] & 0xC0u) == 0xC0u))
		return 1;

	/* ff00::/8 (multicast) */
	if (ip6[0] == 0xFFu)
		return 1;

	for (i = 0; i < 10; i++)
	{
		if (ip6[i] != 0)
			zero_first_10 = 0;
	}

	/* ::ffff:0:0/96 (IPv4-mapped IPv6) */
	if (zero_first_10 && ip6[10] == 0xFFu && ip6[11] == 0xFFu)
	{
		uint32_t ip4 = ((uint32_t)ip6[12] << 24) | ((uint32_t)ip6[13] << 16)
			| ((uint32_t)ip6[14] << 8) | (uint32_t)ip6[15];
		return IsPrivateIPv4U32 (ip4);
	}

	/* ::/96 (deprecated IPv4-compatible IPv6, e.g. [::127.0.0.1]) */
	if (zero_first_10 && ip6[10] == 0x00u && ip6[11] == 0x00u)
	{
		uint32_t ip4 = ((uint32_t)ip6[12] << 24) | ((uint32_t)ip6[13] << 16)
			| ((uint32_t)ip6[14] << 8) | (uint32_t)ip6[15];
		return IsPrivateIPv4U32 (ip4);
	}

	/* 64:ff9b::/96 (RFC 6052 well-known NAT64) & 64:ff9b:1::/48 (RFC 8215 local NAT64) */
	if (ip6[0] == 0x00u && ip6[1] == 0x64u && ip6[2] == 0xFFu && ip6[3] == 0x9Bu)
	{
		if (ip6[4] == 0x00u && ip6[5] == 0x01u)
			return 1;
		if (ip6[4] == 0u && ip6[5] == 0u && ip6[6] == 0u && ip6[7] == 0u
			&& ip6[8] == 0u && ip6[9] == 0u && ip6[10] == 0u && ip6[11] == 0u)
		{
			uint32_t ip4 = ((uint32_t)ip6[12] << 24) | ((uint32_t)ip6[13] << 16)
				| ((uint32_t)ip6[14] << 8) | (uint32_t)ip6[15];
			return IsPrivateIPv4U32 (ip4);
		}
	}

	/* 2002::/16 (RFC 3056 6to4, embedded IPv4 in bytes 2..5) */
	if (ip6[0] == 0x20u && ip6[1] == 0x02u)
	{
		uint32_t ip4 = ((uint32_t)ip6[2] << 24) | ((uint32_t)ip6[3] << 16)
			| ((uint32_t)ip6[4] << 8) | (uint32_t)ip6[5];
		return IsPrivateIPv4U32 (ip4);
	}

	return 0;
}

static int IsValidDnsHostname (const char *host, size_t len)
{
	size_t i = 0;
	size_t label_len = 0;

	if (len == 0 || len > 253)
		return 0;
	if (host[0] == '.' || host[len - 1] == '.')
		return 0;

	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)host[i];
		if (c == '.')
		{
			if (label_len == 0 || label_len > 63 || host[i - 1] == '-')
				return 0;
			label_len = 0;
		}
		else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '-')
		{
			if (label_len == 0 && c == '-')
				return 0;
			label_len++;
			if (label_len > 63)
				return 0;
		}
		else
		{
			return 0;
		}
	}

	if (label_len == 0 || host[len - 1] == '-')
		return 0;
	return 1;
}

static int IsPrivateHostname (const char *host, size_t len)
{
	if (IsAsciiLowerEqual (host, len, "localhost"))
		return 1;
	if (EndsWithIgnoreCase (host, len, ".localhost"))
		return 1;
	if (EndsWithIgnoreCase (host, len, ".local"))
		return 1;
	if (EndsWithIgnoreCase (host, len, ".internal"))
		return 1;
	if (IsAsciiLowerEqual (host, len, "metadata.google.internal"))
		return 1;
	return 0;
}

static httpdl_status_t ParseAndValidateUrl (const char *url, int allow_private,
	httpdl_parsed_url_t *out)
{
	size_t len, i, scheme_len, auth_len, host_len, port_len = 0;
	const char *authority_start, *path_start, *host_start;
	const char *port_start = NULL;
	int is_https = 0, is_ipv6 = 0;
	uint32_t port_val = 0;
	uint32_t ip4 = 0;

	if (out)
		memset (out, 0, sizeof(*out));

	if (!url || !url[0])
		return HTTPDL_ERR_EMPTY;

	len = strlen (url);
	if (len >= HTTPDL_MAX_URL_LEN)
		return HTTPDL_ERR_TOO_LONG;

	/* Reject control chars, whitespace, quotes, semicolons, backslashes, '$', angle brackets, high-bit bytes */
	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)url[i];
		if (c <= 32u || c >= 127u || c == '"' || c == '\'' || c == ';'
			|| c == '\\' || c == '<' || c == '>' || c == '$')
			return HTTPDL_ERR_BAD_CHAR;
		if (c == '?' || c == '#')
			return HTTPDL_ERR_QUERY_OR_FRAG;
	}

	/* Scheme allowlist: strictly http:// or https:// */
	if (len > 8 && IsAsciiLowerEqual (url, 8, "https://"))
	{
		scheme_len = 8;
		is_https = 1;
	}
	else if (len > 7 && IsAsciiLowerEqual (url, 7, "http://"))
	{
		scheme_len = 7;
		is_https = 0;
	}
	else
	{
		return HTTPDL_ERR_BAD_SCHEME;
	}

	authority_start = url + scheme_len;
	path_start = strchr (authority_start, '/');
	auth_len = path_start ? (size_t)(path_start - authority_start) : strlen (authority_start);
	if (auth_len == 0)
		return HTTPDL_ERR_BAD_HOST;

	/* Reject embedded credentials (user:pass@host) */
	for (i = 0; i < auth_len; i++)
	{
		if (authority_start[i] == '@')
			return HTTPDL_ERR_USERINFO;
	}

	if (authority_start[0] == '[')
	{
		const char *close_b = (const char *)memchr (authority_start, ']', auth_len);
		if (!close_b || close_b == authority_start + 1)
			return HTTPDL_ERR_BAD_HOST;
		is_ipv6 = 1;
		host_start = authority_start + 1;
		host_len = (size_t)(close_b - host_start);
		if ((size_t)(close_b + 1 - authority_start) < auth_len)
		{
			if (close_b[1] != ':')
				return HTTPDL_ERR_BAD_HOST;
			port_start = close_b + 2;
			port_len = auth_len - (size_t)(port_start - authority_start);
		}
	}
	else
	{
		const char *colon = (const char *)memchr (authority_start, ':', auth_len);
		host_start = authority_start;
		if (colon)
		{
			host_len = (size_t)(colon - authority_start);
			port_start = colon + 1;
			port_len = auth_len - host_len - 1;
		}
		else
		{
			host_len = auth_len;
		}
	}

	if (host_len == 0 || host_len >= 255)
		return HTTPDL_ERR_BAD_HOST;

	if (port_start)
	{
		if (port_len == 0 || port_len > 5)
			return HTTPDL_ERR_BAD_PORT;
		for (i = 0; i < port_len; i++)
		{
			if (port_start[i] < '0' || port_start[i] > '9')
				return HTTPDL_ERR_BAD_PORT;
			port_val = port_val * 10u + (uint32_t)(port_start[i] - '0');
		}
		if (port_val == 0 || port_val > 65535u)
			return HTTPDL_ERR_BAD_PORT;
	}
	else
	{
		port_val = is_https ? 443u : 80u;
	}

	if (is_ipv6)
	{
		unsigned char ip6[16];
		if (!ParseIPv6Bytes (host_start, host_len, ip6))
			return HTTPDL_ERR_BAD_HOST;
		if (!allow_private && IsPrivateIPv6Bytes (ip6))
			return HTTPDL_ERR_PRIVATE_HOST;
	}
	else if (ParseStrictIPv4 (host_start, host_len, &ip4))
	{
		if (!allow_private && IsPrivateIPv4U32 (ip4))
			return HTTPDL_ERR_PRIVATE_HOST;
	}
	else
	{
		if (LooksLikeObfuscatedNumericHost (host_start, host_len))
			return HTTPDL_ERR_BAD_HOST;
		if (!IsValidDnsHostname (host_start, host_len))
			return HTTPDL_ERR_BAD_HOST;
		if (!allow_private && IsPrivateHostname (host_start, host_len))
			return HTTPDL_ERR_PRIVATE_HOST;
	}

	/* Reject path traversal in URL path */
	if (path_start && strstr (path_start, "..") != NULL)
		return HTTPDL_ERR_BAD_PATH;

	if (out)
	{
		if (auth_len >= sizeof(out->authority))
			return HTTPDL_ERR_TOO_LONG;
		out->is_https = is_https;
		out->is_ipv6 = is_ipv6;
		out->port = (uint16_t)port_val;
		memcpy (out->host, host_start, host_len);
		out->host[host_len] = '\0';
		if (is_ipv6)
		{
			out->host_winhttp[0] = '[';
			memcpy (out->host_winhttp + 1, host_start, host_len);
			out->host_winhttp[1 + host_len] = ']';
			out->host_winhttp[2 + host_len] = '\0';
		}
		else
		{
			memcpy (out->host_winhttp, host_start, host_len);
			out->host_winhttp[host_len] = '\0';
		}
		memcpy (out->authority, authority_start, auth_len);
		out->authority[auth_len] = '\0';
		if (path_start && path_start[0])
			CopyStrSafe (out->path, sizeof(out->path), path_start);
		else
			CopyStrSafe (out->path, sizeof(out->path), "/");
	}

	return HTTPDL_OK;
}

httpdl_status_t CL_HttpDL_ValidateBaseUrl (const char *url, int allow_private,
	char *normalized_out, size_t normalized_size)
{
	httpdl_parsed_url_t parsed;
	httpdl_status_t st;
	size_t len, scheme_len, i;

	st = ParseAndValidateUrl (url, allow_private, &parsed);
	if (st != HTTPDL_OK)
		return st;

	if (normalized_out && normalized_size > 0)
	{
		int need_slash;
		size_t out_len;

		len = strlen (url);
		scheme_len = parsed.is_https ? 8u : 7u;
		need_slash = (url[len - 1] != '/');
		out_len = len + (need_slash ? 1u : 0u);
		if (out_len + 1u > normalized_size)
			return HTTPDL_ERR_TOO_LONG;

		memcpy (normalized_out, url, len);
		for (i = 0; i < scheme_len; i++)
		{
			if (normalized_out[i] >= 'A' && normalized_out[i] <= 'Z')
				normalized_out[i] = (char)(normalized_out[i] + ('a' - 'A'));
		}
		if (need_slash)
			normalized_out[len] = '/';
		normalized_out[out_len] = '\0';
	}

	return HTTPDL_OK;
}

static int IsReservedWinDeviceSegment (const char *seg, size_t len)
{
	size_t base_len = len;
	size_t i;

	for (i = 0; i < len; i++)
	{
		if (seg[i] == '.')
		{
			base_len = i;
			break;
		}
	}

	if (base_len == 3)
	{
		if (IsAsciiLowerEqual (seg, 3, "con")
			|| IsAsciiLowerEqual (seg, 3, "prn")
			|| IsAsciiLowerEqual (seg, 3, "aux")
			|| IsAsciiLowerEqual (seg, 3, "nul"))
			return 1;
	}
	else if (base_len == 4)
	{
		char d = seg[3];
		if (d >= '1' && d <= '9')
		{
			if (IsAsciiLowerEqual (seg, 3, "com") || IsAsciiLowerEqual (seg, 3, "lpt"))
				return 1;
		}
	}
	return 0;
}

static int HasBlockedExecutableExt (const char *path, size_t len)
{
	static const char *const blocked[] = {
		".exe", ".dll", ".so", ".dylib", ".bat", ".cmd",
		".ps1", ".sh", ".vbs", ".js", ".scr", ".com", ".msi", ".pif",
		".reg", ".sys", ".ocx", ".cpl", ".lnk", ".hta"
	};
	size_t i;

	for (i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++)
	{
		if (EndsWithIgnoreCase (path, len, blocked[i]))
			return 1;
	}
	return 0;
}

static int IsSafeModDirToken (const char *seg, size_t len)
{
	size_t i;

	if (len == 0 || len > 48)
		return 0;
	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)seg[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return 0;
	}
	if (IsReservedWinDeviceSegment (seg, len))
		return 0;
	if (IsAsciiLowerEqual (seg, len, "main"))
		return 0;
	return 1;
}

static httpdl_status_t ValidatePlainRelPath (const char *rel_path)
{
	size_t len, i;
	size_t seg_start = 0;

	if (!rel_path || !rel_path[0])
		return HTTPDL_ERR_EMPTY;

	len = strlen (rel_path);
	if (len >= HTTPDL_MAX_RELPATH_LEN)
		return HTTPDL_ERR_TOO_LONG;

	if (rel_path[0] == '/' || rel_path[0] == '\\' || rel_path[len - 1] == '/')
		return HTTPDL_ERR_BAD_PATH;

	if (strstr (rel_path, "..") != NULL)
		return HTTPDL_ERR_BAD_PATH;

	for (i = 0; i <= len; i++)
	{
		unsigned char c = (i < len) ? (unsigned char)rel_path[i] : (unsigned char)'/';
		if (i < len)
		{
			if (c <= 32u || c >= 127u || c == '\\' || c == ':' || c == '?' || c == '#'
				|| c == '$' || c == '@' || c == '"' || c == '\'' || c == ';'
				|| c == '*' || c == '<' || c == '>' || c == '|')
				return HTTPDL_ERR_BAD_PATH;
		}
		if (c == '/')
		{
			size_t seg_len = i - seg_start;
			const char *seg = rel_path + seg_start;
			if (seg_len == 0)
				return HTTPDL_ERR_BAD_PATH;
			if ((seg_len == 1 && seg[0] == '.') || (seg_len == 2 && seg[0] == '.' && seg[1] == '.'))
				return HTTPDL_ERR_BAD_PATH;
			if (seg[seg_len - 1] == '.' || seg[seg_len - 1] == ' ')
				return HTTPDL_ERR_BAD_PATH;
			if (IsReservedWinDeviceSegment (seg, seg_len))
				return HTTPDL_ERR_BAD_PATH;
			seg_start = i + 1;
		}
	}

	if (HasBlockedExecutableExt (rel_path, len))
		return HTTPDL_ERR_BAD_PATH;

	return HTTPDL_OK;
}

httpdl_status_t CL_HttpDL_ValidateRelPath (const char *rel_path)
{
	size_t len;

	if (!rel_path || !rel_path[0])
		return HTTPDL_ERR_EMPTY;

	len = strlen (rel_path);
	if (len >= HTTPDL_MAX_RELPATH_LEN)
		return HTTPDL_ERR_TOO_LONG;

	/* Modstack "@<moddir>/<rel_path>" (and "@packs/<name>/<rel_path>") */
	if (rel_path[0] == '@')
	{
		const char *p = rel_path + 1;
		const char *s1 = strchr (p, '/');
		size_t mlen;

		if (!s1 || s1 == p || !s1[1])
			return HTTPDL_ERR_BAD_PATH;
		mlen = (size_t)(s1 - p);

		if (IsAsciiLowerEqual (p, mlen, "packs"))
		{
			const char *p2 = s1 + 1;
			const char *s2 = strchr (p2, '/');
			size_t p2len;
			if (!s2 || s2 == p2 || !s2[1])
				return HTTPDL_ERR_BAD_PATH;
			p2len = (size_t)(s2 - p2);
			if (!IsSafeModDirToken (p2, p2len) || IsAsciiLowerEqual (p2, p2len, "packs"))
				return HTTPDL_ERR_BAD_PATH;
			return ValidatePlainRelPath (s2 + 1);
		}

		if (!IsSafeModDirToken (p, mlen))
			return HTTPDL_ERR_BAD_PATH;
		return ValidatePlainRelPath (s1 + 1);
	}

	return ValidatePlainRelPath (rel_path);
}

httpdl_status_t CL_HttpDL_ValidateSha256 (const char *sha256_hex)
{
	size_t i;

	if (!sha256_hex || !sha256_hex[0])
		return HTTPDL_OK;

	if (strlen (sha256_hex) != 64)
		return HTTPDL_ERR_BAD_HASH;

	for (i = 0; i < 64; i++)
	{
		char c = sha256_hex[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			return HTTPDL_ERR_BAD_HASH;
	}
	return HTTPDL_OK;
}

httpdl_status_t CL_HttpDL_BuildFileUrl (const char *base_url, const char *rel_path,
	int allow_private, char *out_url, size_t out_size)
{
	char norm_base[HTTPDL_MAX_URL_LEN];
	httpdl_status_t st;
	const char *url_rel;
	size_t blen, plen;

	st = CL_HttpDL_ValidateBaseUrl (base_url, allow_private, norm_base, sizeof(norm_base));
	if (st != HTTPDL_OK)
		return st;

	st = CL_HttpDL_ValidateRelPath (rel_path);
	if (st != HTTPDL_OK)
		return st;

	/* Map "@<moddir>/<rel_path>" -> "<normalized_base_url><moddir>/<rel_path>" */
	url_rel = (rel_path[0] == '@') ? (rel_path + 1) : rel_path;

	blen = strlen (norm_base);
	plen = strlen (url_rel);
	if (blen + plen >= HTTPDL_MAX_URL_LEN || blen + plen + 1u > out_size)
		return HTTPDL_ERR_TOO_LONG;

	if (out_url && out_size > 0)
	{
		memcpy (out_url, norm_base, blen);
		memcpy (out_url + blen, url_rel, plen + 1u);
	}
	return HTTPDL_OK;
}

httpdl_status_t CL_HttpDL_ResolveRedirectUrl (const char *current_url, const char *location,
	int allow_private, char *out_url, size_t out_size)
{
	httpdl_parsed_url_t cur_parsed, next_parsed;
	httpdl_status_t st;
	char candidate[HTTPDL_MAX_URL_LEN];
	size_t loc_len, i;
	const char *scheme_str;

	if (!current_url || !location || !location[0])
		return HTTPDL_ERR_EMPTY;

	st = ParseAndValidateUrl (current_url, allow_private, &cur_parsed);
	if (st != HTTPDL_OK)
		return st;

	loc_len = strlen (location);
	if (loc_len >= HTTPDL_MAX_URL_LEN)
		return HTTPDL_ERR_TOO_LONG;

	for (i = 0; i < loc_len; i++)
	{
		unsigned char c = (unsigned char)location[i];
		if (c <= 32u || c >= 127u || c == '"' || c == '\'' || c == ';'
			|| c == '\\' || c == '<' || c == '>' || c == '$')
			return HTTPDL_ERR_BAD_CHAR;
		if (c == '?' || c == '#')
			return HTTPDL_ERR_QUERY_OR_FRAG;
	}

	scheme_str = cur_parsed.is_https ? "https" : "http";

	if ((loc_len > 8 && IsAsciiLowerEqual (location, 8, "https://"))
		|| (loc_len > 7 && IsAsciiLowerEqual (location, 7, "http://")))
	{
		CopyStrSafe (candidate, sizeof(candidate), location);
	}
	else if (loc_len > 2 && location[0] == '/' && location[1] == '/')
	{
		int n = snprintf (candidate, sizeof(candidate), "%s:%s", scheme_str, location);
		if (n <= 0 || (size_t)n >= sizeof(candidate))
			return HTTPDL_ERR_TOO_LONG;
	}
	else if (location[0] == '/')
	{
		int n = snprintf (candidate, sizeof(candidate), "%s://%s%s", scheme_str, cur_parsed.authority, location);
		if (n <= 0 || (size_t)n >= sizeof(candidate))
			return HTTPDL_ERR_TOO_LONG;
	}
	else
	{
		/* Any explicit non-HTTP(S) scheme like "file:...", "ftp:...", "gopher:..." is rejected */
		const char *colon = strchr (location, ':');
		const char *slash = strchr (location, '/');
		const char *last_slash;
		size_t dir_len;
		int n;

		if (colon && (!slash || colon < slash))
			return HTTPDL_ERR_BAD_SCHEME;

		last_slash = strrchr (cur_parsed.path, '/');
		dir_len = last_slash ? (size_t)(last_slash - cur_parsed.path + 1) : 1u;
		n = snprintf (candidate, sizeof(candidate), "%s://%s%.*s%s",
			scheme_str, cur_parsed.authority, (int)dir_len, cur_parsed.path, location);
		if (n <= 0 || (size_t)n >= sizeof(candidate))
			return HTTPDL_ERR_TOO_LONG;
	}

	st = ParseAndValidateUrl (candidate, allow_private, &next_parsed);
	if (st != HTTPDL_OK)
		return st;

	/* Never downgrade an HTTPS FastDL session to plaintext HTTP via redirect */
	if (cur_parsed.is_https && !next_parsed.is_https)
		return HTTPDL_ERR_BAD_SCHEME;

	/* Normalize scheme to lowercase */
	{
		size_t clen = strlen (candidate);
		size_t slen = next_parsed.is_https ? 8u : 7u;
		if (clen + 1u > out_size)
			return HTTPDL_ERR_TOO_LONG;
		if (out_url && out_size > 0)
		{
			memcpy (out_url, candidate, clen + 1u);
			for (i = 0; i < slen; i++)
			{
				if (out_url[i] >= 'A' && out_url[i] <= 'Z')
					out_url[i] = (char)(out_url[i] + ('a' - 'A'));
			}
		}
	}

	return HTTPDL_OK;
}

/* ============================================================================
 * Lifecycle & Winsock/WinHTTP Threading
 * ============================================================================ */

static void EnsureInitialized (void)
{
	if (g_httpdl.inited)
		return;
	memset (&g_httpdl, 0, sizeof(g_httpdl));
#ifdef _WIN32
	InitializeCriticalSection (&g_httpdl.cs);
	{
		WSADATA wsa;
		if (WSAStartup (MAKEWORD (2, 2), &wsa) == 0)
			g_httpdl.wsa_started = 1;
	}
#endif
	g_httpdl.inited = 1;
}

void CL_HttpDL_Init (void)
{
	EnsureInitialized ();
}

void CL_HttpDL_Shutdown (void)
{
	if (!g_httpdl.inited)
		return;
	CL_HttpDL_Reset ();
#ifdef _WIN32
	/* Only tear down Winsock if no detached DNS worker thread is still executing getaddrinfo(). */
	if (g_httpdl.wsa_started && InterlockedCompareExchange (&g_httpdl_live_workers, 0, 0) == 0)
	{
		WSACleanup ();
		g_httpdl.wsa_started = 0;
	}
	/* Safe: worker threads only touch their own refcounted job->job_cs, never g_httpdl.cs. */
	DeleteCriticalSection (&g_httpdl.cs);
#endif
	memset (&g_httpdl, 0, sizeof(g_httpdl));
}

static httpdl_status_t ValidateResolvedHostCore (const char *host, int allow_private)
{
#ifdef _WIN32
	struct addrinfo hints;
	struct addrinfo *res = NULL;
	struct addrinfo *ai;
	int rc;
	int saw_addr = 0;

	if (!host || !host[0])
		return HTTPDL_ERR_BAD_HOST;

	memset (&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;

	rc = getaddrinfo (host, NULL, &hints, &res);
	if (rc != 0 || !res)
		return HTTPDL_ERR_DNS_FAILED;

	for (ai = res; ai != NULL; ai = ai->ai_next)
	{
		if (ai->ai_family == AF_INET && ai->ai_addrlen >= (int)sizeof(struct sockaddr_in))
		{
			const struct sockaddr_in *sin = (const struct sockaddr_in *)ai->ai_addr;
			const unsigned char *b = (const unsigned char *)&sin->sin_addr;
			saw_addr = 1;
			if (!allow_private && CL_HttpDL_IsPrivateAddress (b))
			{
				freeaddrinfo (res);
				return HTTPDL_ERR_PRIVATE_HOST;
			}
		}
		else if (ai->ai_family == AF_INET6 && ai->ai_addrlen >= (int)sizeof(struct sockaddr_in6))
		{
			const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)ai->ai_addr;
			const unsigned char *b6 = (const unsigned char *)&sin6->sin6_addr;
			saw_addr = 1;
			if (!allow_private && IsPrivateIPv6Bytes (b6))
			{
				freeaddrinfo (res);
				return HTTPDL_ERR_PRIVATE_HOST;
			}
		}
	}

	freeaddrinfo (res);
	return saw_addr ? HTTPDL_OK : HTTPDL_ERR_DNS_FAILED;
#else
	(void)host;
	(void)allow_private;
	return HTTPDL_OK;
#endif
}

httpdl_status_t CL_HttpDL_ValidateResolvedHost (const char *host, int allow_private)
{
	EnsureInitialized ();
	return ValidateResolvedHostCore (host, allow_private);
}

static void MarkFailedLocked (const char *rel_path)
{
	int i;
	if (!rel_path || !rel_path[0])
		return;
	for (i = 0; i < g_httpdl.failed_count; i++)
	{
		if (AsciiStrEqCI (g_httpdl.failed_files[i], rel_path))
			return;
	}
	if (g_httpdl.failed_count < HTTPDL_MAX_FAILED_CACHE)
	{
		CopyStrSafe (g_httpdl.failed_files[g_httpdl.failed_count],
			sizeof(g_httpdl.failed_files[0]), rel_path);
		g_httpdl.failed_count++;
	}
}

void CL_HttpDL_MarkFailed (const char *rel_path)
{
	EnsureInitialized ();
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
#endif
	MarkFailedLocked (rel_path);
#ifdef _WIN32
	LeaveCriticalSection (&g_httpdl.cs);
#endif
}

int CL_HttpDL_IsFailed (const char *rel_path)
{
	int i, found = 0;
	if (!rel_path || !rel_path[0] || !g_httpdl.inited)
		return 0;
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
#endif
	for (i = 0; i < g_httpdl.failed_count; i++)
	{
		if (AsciiStrEqCI (g_httpdl.failed_files[i], rel_path))
		{
			found = 1;
			break;
		}
	}
#ifdef _WIN32
	LeaveCriticalSection (&g_httpdl.cs);
#endif
	return found;
}

int CL_HttpDL_HasBaseUrl (void)
{
	int has;
	if (!g_httpdl.inited)
		return 0;
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
#endif
	has = g_httpdl.has_base_url;
#ifdef _WIN32
	LeaveCriticalSection (&g_httpdl.cs);
#endif
	return has;
}

const char *CL_HttpDL_GetBaseUrl (void)
{
	if (!g_httpdl.inited || !g_httpdl.has_base_url)
		return "";
	return g_httpdl.base_url;
}

/* ============================================================================
 * Patch Command Parser ("\x7Fp httpdl base ..." / "\x7Fp httpdl get ...")
 * ============================================================================ */

static int ParseStrictU64 (const char *s, unsigned long long *out_val)
{
	unsigned long long v = 0;
	size_t i = 0;

	if (!s || !s[0])
		return 0;
	while (s[i])
	{
		unsigned int d;
		if (s[i] < '0' || s[i] > '9')
			return 0;
		d = (unsigned int)(s[i] - '0');
		if (v > (HTTPDL_MAX_DOWNLOAD_BYTES - d) / 10ULL)
			return 0;
		v = v * 10ULL + d;
		i++;
	}
	*out_val = v;
	return 1;
}

httpdl_cmd_t CL_HttpDL_HandlePatchArgs (const char *args, int server_is_private,
	char *out_get_relpath, int relpath_sz,
	unsigned long long *out_get_size,
	char *out_get_sha256, int sha_sz)
{
	char buf[1024];
	char *tok[4];
	int ntok = 0;
	size_t len, i;
	char *p;

	EnsureInitialized ();

	if (out_get_relpath && relpath_sz > 0) out_get_relpath[0] = '\0';
	if (out_get_size) *out_get_size = 0;
	if (out_get_sha256 && sha_sz > 0) out_get_sha256[0] = '\0';

	if (!args || !args[0])
		return HTTPDL_CMD_INVALID;

	len = strlen (args);
	if (len >= sizeof(buf))
		return HTTPDL_CMD_INVALID;

	memcpy (buf, args, len + 1u);

	/* Strip trailing CR/LF and trailing ASCII spaces only */
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
		buf[--len] = '\0';

	/* Reject any control chars, high-bit bytes, '$', quotes, ';', '\\', '<', '>' anywhere in payload */
	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)buf[i];
		if (c <= 31u || c >= 127u || c == '$' || c == '"' || c == '\''
			|| c == ';' || c == '\\' || c == '<' || c == '>')
			return HTTPDL_CMD_INVALID;
	}

	p = buf;
	while (*p)
	{
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		if (ntok >= 4)
			return HTTPDL_CMD_INVALID;
		tok[ntok++] = p;
		while (*p && *p != ' ')
			p++;
		if (*p == ' ')
			*p++ = '\0';
	}

	if (ntok == 0)
		return HTTPDL_CMD_INVALID;

	if (strcmp (tok[0], "base") == 0)
	{
		char norm_base[HTTPDL_MAX_URL_LEN];
		if (ntok != 2)
			return HTTPDL_CMD_INVALID;
		if (CL_HttpDL_ValidateBaseUrl (tok[1], server_is_private ? 1 : 0, norm_base, sizeof(norm_base)) != HTTPDL_OK)
			return HTTPDL_CMD_INVALID;

#ifdef _WIN32
		EnterCriticalSection (&g_httpdl.cs);
#endif
		CopyStrSafe (g_httpdl.base_url, sizeof(g_httpdl.base_url), norm_base);
		g_httpdl.has_base_url = 1;
		g_httpdl.server_is_private = server_is_private ? 1 : 0;
#ifdef _WIN32
		LeaveCriticalSection (&g_httpdl.cs);
#endif
		return HTTPDL_CMD_BASE;
	}

	if (strcmp (tok[0], "get") == 0)
	{
		unsigned long long sz = 0;
		char lower_sha[65];

		if (ntok != 3 && ntok != 4)
			return HTTPDL_CMD_INVALID;

		if (CL_HttpDL_ValidateRelPath (tok[1]) != HTTPDL_OK)
			return HTTPDL_CMD_INVALID;

		if (!ParseStrictU64 (tok[2], &sz))
			return HTTPDL_CMD_INVALID;

		lower_sha[0] = '\0';
		if (ntok == 4)
		{
			int k;
			if (!tok[3][0] || CL_HttpDL_ValidateSha256 (tok[3]) != HTTPDL_OK)
				return HTTPDL_CMD_INVALID;
			for (k = 0; k < 64; k++)
			{
				char c = tok[3][k];
				lower_sha[k] = (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
			}
			lower_sha[64] = '\0';
		}

		if (out_get_relpath && relpath_sz > 0)
		{
			if (strlen (tok[1]) >= (size_t)relpath_sz)
				return HTTPDL_CMD_INVALID;
			CopyStrSafe (out_get_relpath, (size_t)relpath_sz, tok[1]);
		}
		if (out_get_size)
			*out_get_size = sz;
		if (out_get_sha256 && sha_sz > 0)
		{
			if (lower_sha[0] && (size_t)sha_sz < 65u)
				return HTTPDL_CMD_INVALID;
			CopyStrSafe (out_get_sha256, (size_t)sha_sz, lower_sha);
		}
		return HTTPDL_CMD_GET;
	}

	return HTTPDL_CMD_INVALID;
}

/* ============================================================================
 * WinHTTP Background Download Worker
 * ============================================================================ */

#ifdef _WIN32

static void HttpDL_PoolRelease (httpdl_pool_t *pool)
{
	int i;

	if (!pool)
		return;
	if (InterlockedDecrement (&pool->refcount) == 0)
	{
		for (i = 0; i < HTTPDL_POOL_MAX_ORIGINS; i++)
		{
			if (pool->conns[i].in_use && pool->conns[i].hConnect)
			{
				WinHttpCloseHandle (pool->conns[i].hConnect);
				pool->conns[i].hConnect = NULL;
				pool->conns[i].in_use = 0;
			}
		}
		if (pool->hSession)
		{
			WinHttpCloseHandle (pool->hSession);
			pool->hSession = NULL;
		}
		DeleteCriticalSection (&pool->pool_cs);
		free (pool);
	}
}

/* Main thread (under g_httpdl.cs): acquire a refcounted pool handle without doing WinHTTP I/O on main thread */
static httpdl_pool_t *HttpDL_PoolAcquireLocked (void)
{
	if (!g_httpdl.pool)
	{
		httpdl_pool_t *pool = (httpdl_pool_t *)calloc (1, sizeof(*pool));
		if (!pool)
			return NULL;
		pool->refcount = 1; /* owned by g_httpdl.pool */
		InitializeCriticalSection (&pool->pool_cs);
		g_httpdl.pool = pool;
	}
	InterlockedIncrement (&g_httpdl.pool->refcount);
	return g_httpdl.pool;
}

/* Worker thread: lazily open persistent hSession and reuse/cache keep-alive hConnect per (scheme, host, port) */
static int HttpDL_PoolGetConnect (httpdl_pool_t *pool, const httpdl_parsed_url_t *parsed,
	const wchar_t *whost, HINTERNET *out_connect, int *out_pooled, char *err, int err_sz)
{
	HINTERNET hSession = NULL;
	HINTERNET hConn = NULL;
	int i, free_idx = -1;

	*out_connect = NULL;
	*out_pooled = 0;
	if (!pool)
		return 0;

	EnterCriticalSection (&pool->pool_cs);
	if (!pool->hSession)
	{
		/* Use NO_PROXY so outbound connections honor our post-DNS SSRF validation directly */
		HINTERNET s = WinHttpOpen (L"KPX-FastDL/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
			WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
		if (!s)
		{
			DWORD gle = GetLastError ();
			LeaveCriticalSection (&pool->pool_cs);
			FormatErr (err, err_sz, "WinHttpOpen failed (%lu)", gle);
			return 0;
		}
		WinHttpSetTimeouts (s,
			HTTPDL_CONNECT_TIMEOUT_MS,
			HTTPDL_CONNECT_TIMEOUT_MS,
			HTTPDL_CONNECT_TIMEOUT_MS,
			HTTPDL_RECV_TIMEOUT_MS);
		HttpDL_EnableModernTls (s);
		pool->hSession = s;
	}
	for (i = 0; i < HTTPDL_POOL_MAX_ORIGINS; i++)
	{
		if (pool->conns[i].in_use
			&& pool->conns[i].is_https == parsed->is_https
			&& pool->conns[i].port == parsed->port
			&& AsciiStrEqCI (pool->conns[i].host_winhttp, parsed->host_winhttp))
		{
			*out_connect = pool->conns[i].hConnect;
			*out_pooled = 1;
			LeaveCriticalSection (&pool->pool_cs);
			return 1;
		}
	}
	hSession = pool->hSession;
	LeaveCriticalSection (&pool->pool_cs);

	hConn = WinHttpConnect (hSession, whost, (INTERNET_PORT)parsed->port, 0);
	if (!hConn)
	{
		FormatErr (err, err_sz, "HTTP connect failed (%lu)", GetLastError ());
		return 0;
	}

	EnterCriticalSection (&pool->pool_cs);
	for (i = 0; i < HTTPDL_POOL_MAX_ORIGINS; i++)
	{
		if (pool->conns[i].in_use
			&& pool->conns[i].is_https == parsed->is_https
			&& pool->conns[i].port == parsed->port
			&& AsciiStrEqCI (pool->conns[i].host_winhttp, parsed->host_winhttp))
		{
			*out_connect = pool->conns[i].hConnect;
			*out_pooled = 1;
			LeaveCriticalSection (&pool->pool_cs);
			WinHttpCloseHandle (hConn);
			return 1;
		}
		if (!pool->conns[i].in_use && free_idx < 0)
			free_idx = i;
	}
	if (free_idx >= 0)
	{
		pool->conns[free_idx].in_use = 1;
		pool->conns[free_idx].is_https = parsed->is_https;
		pool->conns[free_idx].port = parsed->port;
		CopyStrSafe (pool->conns[free_idx].host_winhttp,
			sizeof(pool->conns[free_idx].host_winhttp), parsed->host_winhttp);
		pool->conns[free_idx].hConnect = hConn;
		*out_connect = hConn;
		*out_pooled = 1;
	}
	else
	{
		/* Rare >4 distinct origins in one session: caller owns & closes this non-pooled hConnect */
		*out_connect = hConn;
		*out_pooled = 0;
	}
	LeaveCriticalSection (&pool->pool_cs);
	return 1;
}

static void HttpDL_JobRelease (httpdl_job_t *job)
{
	if (!job)
		return;
	if (InterlockedDecrement (&job->refcount) == 0)
	{
		HttpDL_PoolRelease (job->pool);
		job->pool = NULL;
		DeleteCriticalSection (&job->job_cs);
		free (job);
	}
}

static void HttpDL_CloseJobHandles (httpdl_job_t *job)
{
	HINTERNET hReq = NULL, hConn = NULL, hSess = NULL;

	if (!job)
		return;
	EnterCriticalSection (&job->job_cs);
	hReq = job->active_request;   job->active_request = NULL;
	hConn = job->active_connect;  job->active_connect = NULL;
	hSess = job->active_session;  job->active_session = NULL;
	LeaveCriticalSection (&job->job_cs);

	if (hReq)  WinHttpCloseHandle (hReq);
	if (hConn) WinHttpCloseHandle (hConn);
	if (hSess) WinHttpCloseHandle (hSess);
}

static void EnsureParentDirsWin32 (const char *file_path)
{
	char tmp[512];
	char *p;

	CopyStrSafe (tmp, sizeof(tmp), file_path);
	for (p = tmp; *p; p++)
	{
		if (*p == '/' || *p == '\\')
		{
			char ch = *p;
			if (p > tmp && p[-1] != ':')
			{
				*p = '\0';
				CreateDirectoryA (tmp, NULL);
				*p = ch;
			}
		}
	}
}

static int ParseWideContentLength (const wchar_t *s, unsigned long long *out_len)
{
	unsigned long long v = 0;
	int digits = 0;

	if (!s)
		return 0;
	while (*s == L' ' || *s == L'\t')
		s++;
	while (*s >= L'0' && *s <= L'9')
	{
		unsigned int d = (unsigned int)(*s - L'0');
		if (v > (0xFFFFFFFFFFFFFFFFULL - d) / 10ULL)
			return 0;
		v = v * 10ULL + d;
		digits++;
		s++;
	}
	while (*s == L' ' || *s == L'\t')
		s++;
	if (digits == 0 || *s != L'\0')
		return 0;
	*out_len = v;
	return 1;
}

static unsigned __stdcall HttpDL_WorkerThread (void *arg)
{
	httpdl_job_t *job = (httpdl_job_t *)arg;
	char cur_url[HTTPDL_MAX_URL_LEN];
	char dest_path[512];
	char tmp_path[560];
	char expected_sha[65];
	unsigned long long expected_size;
	int allow_private;

	char err[256];
	int redirects = 0;
	int ok = 0;
	int cancelled = 0;
	HANDLE hFile = INVALID_HANDLE_VALUE;
	unsigned char chunk[32768];
	sha256_t sha;

	err[0] = '\0';
	if (!job)
	{
		InterlockedDecrement (&g_httpdl_live_workers);
		return 0;
	}

	CopyStrSafe (cur_url, sizeof(cur_url), job->url);
	CopyStrSafe (dest_path, sizeof(dest_path), job->destpath);
	CopyStrSafe (tmp_path, sizeof(tmp_path), job->tmppath);
	CopyStrSafe (expected_sha, sizeof(expected_sha), job->expected_sha);
	expected_size = job->expected_size;
	allow_private = job->allow_private;

	for (;;)
	{
		httpdl_parsed_url_t parsed;
		httpdl_status_t st;
		wchar_t whost[264], wpath[HTTPDL_MAX_URL_LEN];
		HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
		DWORD flags = 0, redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		DWORD status = 0, status_sz = sizeof(status);
		wchar_t wcl[64];
		DWORD wcl_bytes = sizeof(wcl);
		int has_content_length = 0;
		unsigned long long content_length = 0;
		unsigned long long total_written = 0;
		unsigned long long prog_total = 0;

		if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
		{
			cancelled = 1;
			FormatErr (err, sizeof(err), "HTTP download cancelled");
			goto finish;
		}

		st = ParseAndValidateUrl (cur_url, allow_private, &parsed);
		if (st != HTTPDL_OK)
		{
			FormatErr (err, sizeof(err), "Blocked HTTP URL (%s)", CL_HttpDL_StatusString (st));
			goto finish;
		}

		/* Mandatory post-DNS SSRF verification BEFORE connecting (and on every redirect) */
		st = ValidateResolvedHostCore (parsed.host, allow_private);
		if (st != HTTPDL_OK)
		{
			FormatErr (err, sizeof(err), "Blocked HTTP host after DNS (%s)", CL_HttpDL_StatusString (st));
			goto finish;
		}

		if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
		{
			cancelled = 1;
			FormatErr (err, sizeof(err), "HTTP download cancelled");
			goto finish;
		}

		if (!MultiByteToWideChar (CP_UTF8, 0, parsed.host_winhttp, -1, whost, (int)(sizeof(whost) / sizeof(whost[0])))
			|| !MultiByteToWideChar (CP_UTF8, 0, parsed.path, -1, wpath, (int)(sizeof(wpath) / sizeof(wpath[0]))))
		{
			FormatErr (err, sizeof(err), "Invalid UTF-8 URL");
			goto finish;
		}

		/* Ablation 7c: Reuse persistent refcounted WinHTTP session + per-origin keep-alive connection */
		if (job->pool)
		{
			int connect_is_pooled = 0;
			if (!HttpDL_PoolGetConnect (job->pool, &parsed, whost, &hConnect, &connect_is_pooled, err, sizeof(err)))
				goto finish;

			if (!connect_is_pooled)
			{
				EnterCriticalSection (&job->job_cs);
				if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
				{
					LeaveCriticalSection (&job->job_cs);
					WinHttpCloseHandle (hConnect);
					cancelled = 1;
					FormatErr (err, sizeof(err), "HTTP download cancelled");
					goto finish;
				}
				job->active_connect = hConnect;
				LeaveCriticalSection (&job->job_cs);
			}
		}
		else
		{
			/* Fallback if pool allocation was unavailable */
			hSession = WinHttpOpen (L"KPX-FastDL/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
				WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
			if (!hSession)
			{
				FormatErr (err, sizeof(err), "WinHttpOpen failed (%lu)", GetLastError ());
				goto finish;
			}
			WinHttpSetTimeouts (hSession,
				HTTPDL_CONNECT_TIMEOUT_MS,
				HTTPDL_CONNECT_TIMEOUT_MS,
				HTTPDL_CONNECT_TIMEOUT_MS,
				HTTPDL_RECV_TIMEOUT_MS);
			HttpDL_EnableModernTls (hSession);

			EnterCriticalSection (&job->job_cs);
			if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
			{
				LeaveCriticalSection (&job->job_cs);
				WinHttpCloseHandle (hSession);
				cancelled = 1;
				FormatErr (err, sizeof(err), "HTTP download cancelled");
				goto finish;
			}
			job->active_session = hSession;
			LeaveCriticalSection (&job->job_cs);

			hConnect = WinHttpConnect (hSession, whost, (INTERNET_PORT)parsed.port, 0);
			if (!hConnect)
			{
				FormatErr (err, sizeof(err), "HTTP connect failed (%lu)", GetLastError ());
				goto finish;
			}

			EnterCriticalSection (&job->job_cs);
			if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
			{
				LeaveCriticalSection (&job->job_cs);
				WinHttpCloseHandle (hConnect);
				cancelled = 1;
				FormatErr (err, sizeof(err), "HTTP download cancelled");
				goto finish;
			}
			job->active_connect = hConnect;
			LeaveCriticalSection (&job->job_cs);
		}

		if (parsed.is_https)
			flags |= WINHTTP_FLAG_SECURE;

		hRequest = WinHttpOpenRequest (hConnect, L"GET", wpath[0] ? wpath : L"/",
			NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
		if (!hRequest)
		{
			FormatErr (err, sizeof(err), "WinHttpOpenRequest failed (%lu)", GetLastError ());
			goto finish;
		}

		EnterCriticalSection (&job->job_cs);
		if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
		{
			LeaveCriticalSection (&job->job_cs);
			WinHttpCloseHandle (hRequest);
			cancelled = 1;
			FormatErr (err, sizeof(err), "HTTP download cancelled");
			goto finish;
		}
		job->active_request = hRequest;
		LeaveCriticalSection (&job->job_cs);

		/* Disable automatic redirects so EVERY redirect goes through full SSRF + scheme checks */
		if (!WinHttpSetOption (hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy)))
		{
			FormatErr (err, sizeof(err), "Failed to disable HTTP auto-redirect (%lu)", GetLastError ());
			goto finish;
		}

		if (!WinHttpSendRequest (hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
				WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
			|| !WinHttpReceiveResponse (hRequest, NULL))
		{
			if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
			{
				cancelled = 1;
				FormatErr (err, sizeof(err), "HTTP download cancelled");
			}
			else
			{
				DWORD gle = GetLastError ();
				if (gle == ERROR_WINHTTP_SECURE_FAILURE)
					FormatErr (err, sizeof(err), "HTTP TLS handshake failed (%lu; on Windows 7 install KB3140245 for TLS 1.2)", (unsigned long)gle);
				else
					FormatErr (err, sizeof(err), "HTTP request failed (%lu)", (unsigned long)gle);
			}
			goto finish;
		}

		if (!WinHttpQueryHeaders (hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
				WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX))
		{
			FormatErr (err, sizeof(err), "Invalid HTTP status header");
			goto finish;
		}

		/* Manual redirect handling (up to HTTPDL_MAX_REDIRECTS) */
		if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
		{
			wchar_t wloc[HTTPDL_MAX_URL_LEN];
			DWORD wloc_bytes = sizeof(wloc) - sizeof(wchar_t);
			char loc_utf8[HTTPDL_MAX_URL_LEN];
			char next_url[HTTPDL_MAX_URL_LEN];

			if (++redirects > HTTPDL_MAX_REDIRECTS)
			{
				FormatErr (err, sizeof(err), "Too many HTTP redirects (>%d)", HTTPDL_MAX_REDIRECTS);
				goto finish;
			}
			memset (wloc, 0, sizeof(wloc));
			if (!WinHttpQueryHeaders (hRequest, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
					wloc, &wloc_bytes, WINHTTP_NO_HEADER_INDEX))
			{
				FormatErr (err, sizeof(err), "HTTP %lu redirect missing Location header", (unsigned long)status);
				goto finish;
			}
			if (!WideCharToMultiByte (CP_UTF8, 0, wloc, -1, loc_utf8, sizeof(loc_utf8), NULL, NULL))
			{
				FormatErr (err, sizeof(err), "Invalid redirect Location encoding");
				goto finish;
			}
			loc_utf8[sizeof(loc_utf8) - 1] = '\0';

			HttpDL_CloseJobHandles (job);

			st = CL_HttpDL_ResolveRedirectUrl (cur_url, loc_utf8, allow_private, next_url, sizeof(next_url));
			if (st != HTTPDL_OK)
			{
				FormatErr (err, sizeof(err), "Blocked HTTP redirect (%s)", CL_HttpDL_StatusString (st));
				goto finish;
			}
			CopyStrSafe (cur_url, sizeof(cur_url), next_url);
			continue;
		}

		if (status != 200)
		{
			FormatErr (err, sizeof(err), "HTTP %lu", (unsigned long)status);
			goto finish;
		}

		/* Parse Content-Length strictly as 64-bit unsigned integer to avoid 32-bit overflow bypass */
		memset (wcl, 0, sizeof(wcl));
		wcl_bytes = sizeof(wcl) - sizeof(wchar_t);
		if (WinHttpQueryHeaders (hRequest, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
				wcl, &wcl_bytes, WINHTTP_NO_HEADER_INDEX))
		{
			if (!ParseWideContentLength (wcl, &content_length))
			{
				FormatErr (err, sizeof(err), "Invalid Content-Length header");
				goto finish;
			}
			has_content_length = 1;
			if (content_length > HTTPDL_MAX_DOWNLOAD_BYTES)
			{
				FormatErr (err, sizeof(err), "HTTP Content-Length exceeds %llu byte cap",
					(unsigned long long)HTTPDL_MAX_DOWNLOAD_BYTES);
				goto finish;
			}
			if (expected_size > 0 && content_length != expected_size)
			{
				FormatErr (err, sizeof(err), "HTTP Content-Length %llu != expected %llu",
					content_length, expected_size);
				goto finish;
			}
		}

		prog_total = expected_size > 0 ? expected_size : (has_content_length ? content_length : 0ULL);
		EnterCriticalSection (&job->job_cs);
		job->bytes_downloaded = 0;
		job->bytes_total = prog_total;
		job->percent = 0;
		LeaveCriticalSection (&job->job_cs);

		EnsureParentDirsWin32 (dest_path);
		hFile = CreateFileA (tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (hFile == INVALID_HANDLE_VALUE)
		{
			FormatErr (err, sizeof(err), "Cannot create temp file (%lu)", GetLastError ());
			goto finish;
		}

		SHA256_Init (&sha);

		for (;;)
		{
			DWORD avail = 0;

			if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
			{
				cancelled = 1;
				FormatErr (err, sizeof(err), "HTTP download cancelled");
				goto finish;
			}

			if (!WinHttpQueryDataAvailable (hRequest, &avail))
			{
				if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
				{
					cancelled = 1;
					FormatErr (err, sizeof(err), "HTTP download cancelled");
				}
				else
				{
					FormatErr (err, sizeof(err), "HTTP read stall/error (%lu)", GetLastError ());
				}
				goto finish;
			}
			if (avail == 0)
				break;

			while (avail > 0)
			{
				DWORD want = (avail > (DWORD)sizeof(chunk)) ? (DWORD)sizeof(chunk) : avail;
				DWORD got = 0;
				DWORD wr = 0;

				if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
				{
					cancelled = 1;
					FormatErr (err, sizeof(err), "HTTP download cancelled");
					goto finish;
				}

				if (!WinHttpReadData (hRequest, chunk, want, &got))
				{
					if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
					{
						cancelled = 1;
						FormatErr (err, sizeof(err), "HTTP download cancelled");
					}
					else
					{
						FormatErr (err, sizeof(err), "HTTP read failed (%lu)", GetLastError ());
					}
					goto finish;
				}
				if (got == 0)
					break;

				if ((unsigned long long)got > HTTPDL_MAX_DOWNLOAD_BYTES - total_written)
				{
					FormatErr (err, sizeof(err), "HTTP stream exceeded %llu byte cap",
						(unsigned long long)HTTPDL_MAX_DOWNLOAD_BYTES);
					goto finish;
				}
				if (expected_size > 0 && total_written + (unsigned long long)got > expected_size)
				{
					FormatErr (err, sizeof(err), "HTTP stream exceeded expected size %llu", expected_size);
					goto finish;
				}

				if (!WriteFile (hFile, chunk, got, &wr, NULL) || wr != got)
				{
					FormatErr (err, sizeof(err), "Disk write failed (%lu)", GetLastError ());
					goto finish;
				}

				SHA256_Update (&sha, chunk, (size_t)got);
				total_written += (unsigned long long)got;
				avail -= got;

				{
					int pct = 0;
					if (prog_total > 0)
					{
						pct = (int)((total_written * 100ULL) / prog_total);
						if (pct > 99) pct = 99;
					}
					EnterCriticalSection (&job->job_cs);
					job->bytes_downloaded = total_written;
					job->percent = pct;
					LeaveCriticalSection (&job->job_cs);
				}
			}
		}

		CloseHandle (hFile);
		hFile = INVALID_HANDLE_VALUE;

		if (InterlockedCompareExchange (&job->cancel_flag, 0, 0) != 0)
		{
			cancelled = 1;
			FormatErr (err, sizeof(err), "HTTP download cancelled");
			goto finish;
		}

		if (has_content_length && total_written != content_length)
		{
			FormatErr (err, sizeof(err), "Truncated HTTP body (%llu of %llu bytes)",
				total_written, content_length);
			goto finish;
		}
		if (expected_size > 0 && total_written != expected_size)
		{
			FormatErr (err, sizeof(err), "Size mismatch (%llu bytes, expected %llu)",
				total_written, expected_size);
			goto finish;
		}
		if (expected_sha[0])
		{
			char actual_sha[SHA256_HEX];
			SHA256_Hex (&sha, actual_sha);
			if (!AsciiStrEqCI (actual_sha, expected_sha))
			{
				FormatErr (err, sizeof(err), "SHA-256 mismatch (got %s)", actual_sha);
				goto finish;
			}
		}

		if (!MoveFileExA (tmp_path, dest_path, MOVEFILE_REPLACE_EXISTING))
		{
			FormatErr (err, sizeof(err), "Atomic install failed (%lu)", GetLastError ());
			goto finish;
		}

		ok = 1;
		break;
	}

finish:
	if (hFile != INVALID_HANDLE_VALUE)
	{
		CloseHandle (hFile);
		hFile = INVALID_HANDLE_VALUE;
	}
	HttpDL_CloseJobHandles (job);
	if (!ok)
		DeleteFileA (tmp_path);

	EnterCriticalSection (&job->job_cs);
	if (ok)
	{
		job->percent = 100;
		job->last_err[0] = '\0';
		job->mark_failed = 0;
		job->poll_state = HTTPDL_POLL_DONE;
	}
	else
	{
		job->mark_failed = cancelled ? 0 : 1;
		CopyStrSafe (job->last_err, sizeof(job->last_err), err[0] ? err : "HTTP download failed");
		job->poll_state = cancelled ? HTTPDL_POLL_IDLE : HTTPDL_POLL_FAILED;
	}
	LeaveCriticalSection (&job->job_cs);

	HttpDL_JobRelease (job);
	InterlockedDecrement (&g_httpdl_live_workers);
	return 0;
}

#endif /* _WIN32 */

int CL_HttpDL_Start (const char *rel_path, const char *dest_path,
	unsigned long long expected_size, const char *expected_sha256,
	char *out_err, int err_sz)
{
#ifdef _WIN32
	char base_copy[HTTPDL_MAX_URL_LEN];
	char full_url[HTTPDL_MAX_URL_LEN];
	char tmp_path[560];
	char lower_sha[65];
	int allow_private = 0;
	httpdl_status_t st;
	httpdl_job_t *job;
	LONG seq;
	uintptr_t th;

	EnsureInitialized ();
	if (out_err && err_sz > 0)
		out_err[0] = '\0';

	if (!rel_path || !rel_path[0] || !dest_path || !dest_path[0])
	{
		FormatErr (out_err, err_sz, "Invalid HTTP download arguments");
		return 0;
	}
	if (strlen (dest_path) >= sizeof(((httpdl_job_t *)0)->destpath) || strlen (dest_path) + 28u >= sizeof(tmp_path))
	{
		FormatErr (out_err, err_sz, "Destination path too long");
		return 0;
	}
	if (expected_size > HTTPDL_MAX_DOWNLOAD_BYTES)
	{
		FormatErr (out_err, err_sz, "Expected file size exceeds 256 MiB cap");
		return 0;
	}
	st = CL_HttpDL_ValidateSha256 (expected_sha256);
	if (st != HTTPDL_OK)
	{
		FormatErr (out_err, err_sz, "Invalid expected SHA-256");
		return 0;
	}

	lower_sha[0] = '\0';
	if (expected_sha256 && expected_sha256[0])
	{
		int i;
		for (i = 0; i < 64; i++)
		{
			char c = expected_sha256[i];
			lower_sha[i] = (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
		}
		lower_sha[64] = '\0';
	}

	EnterCriticalSection (&g_httpdl.cs);
	if (!g_httpdl.has_base_url)
	{
		LeaveCriticalSection (&g_httpdl.cs);
		FormatErr (out_err, err_sz, "No HTTP FastDL base URL announced");
		return 0;
	}
	if (g_httpdl.active_job != NULL)
	{
		LeaveCriticalSection (&g_httpdl.cs);
		FormatErr (out_err, err_sz, "HTTP download already active");
		return 0;
	}
	/* Skip files that already failed over HTTP during this connection */
	{
		int i;
		for (i = 0; i < g_httpdl.failed_count; i++)
		{
			if (AsciiStrEqCI (g_httpdl.failed_files[i], rel_path))
			{
				LeaveCriticalSection (&g_httpdl.cs);
				FormatErr (out_err, err_sz, "File previously failed over HTTP");
				return 0;
			}
		}
	}
	CopyStrSafe (base_copy, sizeof(base_copy), g_httpdl.base_url);
	allow_private = g_httpdl.server_is_private;
	LeaveCriticalSection (&g_httpdl.cs);

	st = CL_HttpDL_BuildFileUrl (base_copy, rel_path, allow_private, full_url, sizeof(full_url));
	if (st != HTTPDL_OK)
	{
		FormatErr (out_err, err_sz, "Blocked HTTP file URL (%s)", CL_HttpDL_StatusString (st));
		return 0;
	}

	seq = InterlockedIncrement (&g_httpdl.job_seq);
	snprintf (tmp_path, sizeof(tmp_path), "%s.http.%lu.tmp", dest_path, (unsigned long)seq);
	tmp_path[sizeof(tmp_path) - 1] = '\0';

	job = (httpdl_job_t *)calloc (1, sizeof(*job));
	if (!job)
	{
		FormatErr (out_err, err_sz, "Out of memory starting HTTP download");
		return 0;
	}
	job->refcount = 2; /* 1 for g_httpdl.active_job, 1 for HttpDL_WorkerThread */
	job->cancel_flag = 0;
	InitializeCriticalSection (&job->job_cs);
	CopyStrSafe (job->url, sizeof(job->url), full_url);
	CopyStrSafe (job->relpath, sizeof(job->relpath), rel_path);
	CopyStrSafe (job->destpath, sizeof(job->destpath), dest_path);
	CopyStrSafe (job->tmppath, sizeof(job->tmppath), tmp_path);
	CopyStrSafe (job->expected_sha, sizeof(job->expected_sha), lower_sha);
	job->expected_size = expected_size;
	job->allow_private = allow_private;
	job->bytes_total = expected_size;
	job->poll_state = HTTPDL_POLL_RUNNING;

	EnterCriticalSection (&g_httpdl.cs);
	if (g_httpdl.active_job != NULL)
	{
		LeaveCriticalSection (&g_httpdl.cs);
		DeleteCriticalSection (&job->job_cs);
		free (job);
		FormatErr (out_err, err_sz, "HTTP download already active");
		return 0;
	}
	job->pool = HttpDL_PoolAcquireLocked ();
	InterlockedIncrement (&g_httpdl_live_workers);
	th = _beginthreadex (NULL, 0, HttpDL_WorkerThread, job, 0, NULL);
	if (th == 0)
	{
		httpdl_pool_t *rel_pool = job->pool;
		job->pool = NULL;
		InterlockedDecrement (&g_httpdl_live_workers);
		LeaveCriticalSection (&g_httpdl.cs);
		HttpDL_PoolRelease (rel_pool);
		DeleteCriticalSection (&job->job_cs);
		free (job);
		FormatErr (out_err, err_sz, "Failed to start HTTP worker thread");
		return 0;
	}
	job->thread = (HANDLE)th;
	g_httpdl.active_job = job;
	LeaveCriticalSection (&g_httpdl.cs);
	return 1;
#else
	(void)rel_path; (void)dest_path; (void)expected_size; (void)expected_sha256;
	FormatErr (out_err, err_sz, "HTTP FastDL WinHTTP backend unavailable on this platform");
	return 0;
#endif
}

void CL_HttpDL_Cancel (void)
{
#ifdef _WIN32
	httpdl_job_t *job = NULL;
	HANDLE th = NULL;

	if (!g_httpdl.inited)
		return;

	EnterCriticalSection (&g_httpdl.cs);
	job = g_httpdl.active_job;
	g_httpdl.active_job = NULL;
	LeaveCriticalSection (&g_httpdl.cs);

	if (!job)
		return;

	/* Signal cancel and close active WinHTTP handles immediately; never block 5s on getaddrinfo(). */
	InterlockedExchange (&job->cancel_flag, 1);
	HttpDL_CloseJobHandles (job);

	th = job->thread;
	job->thread = NULL;
	if (th)
	{
		/* Tiny bounded reap for fast cancellations; detached DNS threads self-clean via refcount. */
		WaitForSingleObject (th, 25);
		CloseHandle (th);
	}

	HttpDL_JobRelease (job);
#endif
}

void CL_HttpDL_Reset (void)
{
#ifdef _WIN32
	httpdl_pool_t *old_pool = NULL;
#endif
	if (!g_httpdl.inited)
		return;
	CL_HttpDL_Cancel ();
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
	old_pool = g_httpdl.pool;
	g_httpdl.pool = NULL;
#endif
	g_httpdl.base_url[0] = '\0';
	g_httpdl.has_base_url = 0;
	g_httpdl.server_is_private = 0;
	g_httpdl.failed_count = 0;
#ifdef _WIN32
	LeaveCriticalSection (&g_httpdl.cs);
	HttpDL_PoolRelease (old_pool);
#endif
}

int CL_HttpDL_IsActive (void)
{
	int active = 0;
	if (!g_httpdl.inited)
		return 0;
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
	if (g_httpdl.active_job)
	{
		EnterCriticalSection (&g_httpdl.active_job->job_cs);
		active = (g_httpdl.active_job->poll_state != HTTPDL_POLL_IDLE) ? 1 : 0;
		LeaveCriticalSection (&g_httpdl.active_job->job_cs);
	}
	LeaveCriticalSection (&g_httpdl.cs);
#endif
	return active;
}

httpdl_poll_t CL_HttpDL_Poll (int *out_percent, char *out_err, int err_sz)
{
	httpdl_poll_t st = HTTPDL_POLL_IDLE;
#ifdef _WIN32
	httpdl_job_t *done_job = NULL;
	HANDLE finished_th = NULL;
#endif

	if (out_percent) *out_percent = 0;
	if (out_err && err_sz > 0) out_err[0] = '\0';

	if (!g_httpdl.inited)
		return HTTPDL_POLL_IDLE;

#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
	if (g_httpdl.active_job)
	{
		httpdl_job_t *job = g_httpdl.active_job;
		int mark_failed = 0;

		EnterCriticalSection (&job->job_cs);
		st = job->poll_state;
		if (out_percent)
			*out_percent = job->percent;
		if (st == HTTPDL_POLL_FAILED && out_err && err_sz > 0)
			CopyStrSafe (out_err, (size_t)err_sz, job->last_err);
		mark_failed = job->mark_failed;
		LeaveCriticalSection (&job->job_cs);

		if (st == HTTPDL_POLL_DONE || st == HTTPDL_POLL_FAILED || st == HTTPDL_POLL_IDLE)
		{
			if (st == HTTPDL_POLL_FAILED && mark_failed)
				MarkFailedLocked (job->relpath);
			done_job = job;
			g_httpdl.active_job = NULL;
			finished_th = done_job->thread;
			done_job->thread = NULL;
		}
	}
	LeaveCriticalSection (&g_httpdl.cs);
	if (finished_th)
	{
		WaitForSingleObject (finished_th, 50);
		CloseHandle (finished_th);
	}
	if (done_job)
		HttpDL_JobRelease (done_job);
#endif
	return st;
}

void CL_HttpDL_GetProgress (unsigned long long *out_downloaded, unsigned long long *out_total, int *out_percent)
{
	if (out_downloaded) *out_downloaded = 0;
	if (out_total) *out_total = 0;
	if (out_percent) *out_percent = 0;
	if (!g_httpdl.inited)
		return;
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
	if (g_httpdl.active_job)
	{
		EnterCriticalSection (&g_httpdl.active_job->job_cs);
		if (out_downloaded) *out_downloaded = g_httpdl.active_job->bytes_downloaded;
		if (out_total) *out_total = g_httpdl.active_job->bytes_total;
		if (out_percent) *out_percent = g_httpdl.active_job->percent;
		LeaveCriticalSection (&g_httpdl.active_job->job_cs);
	}
	LeaveCriticalSection (&g_httpdl.cs);
#endif
}

int CL_HttpDL_GetCurrentFile (char *out_relpath, int relpath_sz, char *out_destpath, int destpath_sz)
{
	int active = 0;
	if (out_relpath && relpath_sz > 0) out_relpath[0] = '\0';
	if (out_destpath && destpath_sz > 0) out_destpath[0] = '\0';
	if (!g_httpdl.inited)
		return 0;
#ifdef _WIN32
	EnterCriticalSection (&g_httpdl.cs);
	if (g_httpdl.active_job)
	{
		httpdl_job_t *job = g_httpdl.active_job;
		EnterCriticalSection (&job->job_cs);
		active = (job->poll_state != HTTPDL_POLL_IDLE) ? 1 : 0;
		LeaveCriticalSection (&job->job_cs);
		if (active)
		{
			if (out_relpath && relpath_sz > 0)
				CopyStrSafe (out_relpath, (size_t)relpath_sz, job->relpath);
			if (out_destpath && destpath_sz > 0)
				CopyStrSafe (out_destpath, (size_t)destpath_sz, job->destpath);
		}
	}
	LeaveCriticalSection (&g_httpdl.cs);
#endif
	return active;
}
