/*
 * kpx_updater.c: Native WinHTTP + BCrypt SHA-256 1-click updater for KPX.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kpx_updater.h"
#include "../engine/qcommon/kpx_version.h"
#include "../engine/client/cl_inflate.h"

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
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
#ifndef ERROR_WINHTTP_SECURE_FAILURE
#define ERROR_WINHTTP_SECURE_FAILURE 12175
#endif

static void enable_modern_tls (HINTERNET hSession)
{
    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos)))
    {
        protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
    }
}

#define KPX_UPD_PATH_MAX 512

static void set_err (char *err, int err_size, const char *fmt, ...)
{
    va_list ap;
    if (!err || err_size <= 0)
        return;
    va_start(ap, fmt);
    _vsnprintf(err, (size_t)err_size, fmt, ap);
    va_end(ap);
    err[err_size - 1] = 0;
}

static int file_exists (const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static int dir_exists (const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY));
}

static void ensure_dir_tree (const char *path)
{
    char tmp[KPX_UPD_PATH_MAX];
    char *p;
    lstrcpynA(tmp, path, sizeof(tmp));
    for (p = tmp; *p; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            char ch = *p;
            if (p > tmp && p[-1] != ':')
            {
                *p = 0;
                CreateDirectoryA(tmp, NULL);
                *p = ch;
            }
        }
    }
    CreateDirectoryA(tmp, NULL);
}

static void delete_tree (const char *dir)
{
    char pattern[KPX_UPD_PATH_MAX], sub[KPX_UPD_PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    _snprintf(pattern, sizeof(pattern), "%s\\*", dir);
    pattern[sizeof(pattern) - 1] = 0;
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            _snprintf(sub, sizeof(sub), "%s\\%s", dir, fd.cFileName);
            sub[sizeof(sub) - 1] = 0;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                delete_tree(sub);
            else
            {
                SetFileAttributesA(sub, FILE_ATTRIBUTE_NORMAL);
                DeleteFileA(sub);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

const char *KPX_GetManifestUrlForChannel (int channel)
{
    if (channel == KPX_CHANNEL_BETA)
    {
        const char *env = getenv("KPX_BETA_MANIFEST_URL");
        if (env && env[0])
            return env;
        return KPX_BETA_MANIFEST_URL;
    }
    {
        const char *env = getenv("KPX_MANIFEST_URL");
        if (env && env[0])
            return env;
        return KPX_UPDATE_MANIFEST_URL;
    }
}

const char *KPX_GetManifestUrl (void)
{
    return KPX_GetManifestUrlForChannel(KPX_CHANNEL_STABLE);
}

int KPX_IsBetaVersion (const char *version)
{
    const char *dash;
    if (!version || !version[0])
        return 0;
    /* Any semver prerelease suffix (e.g. "-beta.1", "-rc1", "-alpha", "-dev", "-test") is non-stable. */
    dash = strchr(version, '-');
    return (dash != NULL && dash[1] != '\0') ? 1 : 0;
}

int KPX_IsBetaManifest (const kpx_manifest_t *m)
{
    if (!m)
        return 0;
    if (m->is_beta)
        return 1;
    if (m->channel[0] && _stricmp(m->channel, "beta") == 0)
        return 1;
    return KPX_IsBetaVersion(m->version);
}

int KPX_ShouldAutoUpdate (int channel, int auto_update_enabled, const kpx_manifest_t *m)
{
    if (!auto_update_enabled || !m)
        return 0;
    if (channel != KPX_CHANNEL_STABLE)
        return 0;
    if (KPX_IsBetaManifest(m))
        return 0;
    return (KPX_CompareSemVer(KPX_VERSION_STR, m->version) < 0) ? 1 : 0;
}

static int url_has_encoded_traversal (const char *s)
{
    const char *p;
    for (p = s; *p; p++)
    {
        if (p[0] == '%' && p[1] && p[2])
        {
            char h1 = (char)tolower((unsigned char)p[1]);
            char h2 = (char)tolower((unsigned char)p[2]);
            /* Reject %2f ('/'), %5c ('\\'), %00 (NUL) */
            if ((h1 == '2' && h2 == 'f') || (h1 == '5' && h2 == 'c') || (h1 == '0' && h2 == '0'))
                return 1;
            /* Reject %2e%2e or %2e. or .%2e */
            if (h1 == '2' && h2 == 'e')
            {
                if (p[3] == '.' || (p[3] == '%' && tolower((unsigned char)p[4]) == '2' && tolower((unsigned char)p[5]) == 'e'))
                    return 1;
                if (p > s && p[-1] == '.')
                    return 1;
            }
        }
    }
    return 0;
}

int KPX_IsValidUpdateUrl (const char *url, char *err, int err_size)
{
    const char *p, *host_start, *host_end, *path_start;
    int is_https = 0, is_http = 0;
    size_t len;

    if (!url || !url[0])
    {
        set_err(err, err_size, "Update URL is empty.");
        return 0;
    }
    len = strlen(url);
    if (len >= 512)
    {
        set_err(err, err_size, "Update URL exceeds maximum length.");
        return 0;
    }

    if (_strnicmp(url, "https://", 8) == 0)
    {
        is_https = 1;
        host_start = url + 8;
    }
    else if (_strnicmp(url, "http://", 7) == 0)
    {
        is_http = 1;
        host_start = url + 7;
    }
    else
    {
        set_err(err, err_size, "Update URL must use https://.");
        return 0;
    }

    for (p = url; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f)
        {
            set_err(err, err_size, "Update URL contains invalid whitespace or control characters.");
            return 0;
        }
        if (strchr(";|&`$()<>'\"\\*!{}", (char)c) != NULL)
        {
            set_err(err, err_size, "Update URL contains disallowed characters.");
            return 0;
        }
    }

    host_end = host_start;
    while (*host_end && *host_end != '/' && *host_end != '?' && *host_end != '#')
        host_end++;
    if (host_end == host_start)
    {
        set_err(err, err_size, "Update URL is missing a host.");
        return 0;
    }
    if (*host_start == '-' || *host_start == '.')
    {
        set_err(err, err_size, "Update URL has an invalid host.");
        return 0;
    }
    for (p = host_start; p < host_end; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c == '@')
        {
            set_err(err, err_size, "Update URL must not contain userinfo.");
            return 0;
        }
        if (!(isalnum(c) || c == '.' || c == '-' || c == ':'))
        {
            set_err(err, err_size, "Update URL host contains invalid characters.");
            return 0;
        }
    }

    if (is_http)
    {
        /* Plain http:// is strictly limited to IPv4 loopback (127.0.0.1[:port]) for offline test suites. */
        size_t hlen = (size_t)(host_end - host_start);
        int ok_loopback = 0;
        if (hlen == 9 && strncmp(host_start, "127.0.0.1", 9) == 0)
        {
            ok_loopback = 1;
        }
        else if (hlen > 10 && strncmp(host_start, "127.0.0.1:", 10) == 0)
        {
            const char *dp = host_start + 10;
            int digits = 0;
            ok_loopback = 1;
            while (dp < host_end)
            {
                if (!isdigit((unsigned char)*dp))
                {
                    ok_loopback = 0;
                    break;
                }
                digits++;
                dp++;
            }
            if (digits == 0 || digits > 5)
                ok_loopback = 0;
        }
        if (!ok_loopback)
        {
            set_err(err, err_size, "Update URL must use https:// (insecure http:// is not allowed).");
            return 0;
        }
    }
    (void)is_https;

    path_start = host_end;
    if (*path_start == '/')
    {
        const char *seg = path_start + 1;
        if (url_has_encoded_traversal(path_start))
        {
            set_err(err, err_size, "Update URL contains encoded path traversal.");
            return 0;
        }
        while (*seg && *seg != '?' && *seg != '#')
        {
            const char *seg_end = seg;
            size_t slen;
            while (*seg_end && *seg_end != '/' && *seg_end != '?' && *seg_end != '#')
                seg_end++;
            slen = (size_t)(seg_end - seg);
            if (slen == 2 && seg[0] == '.' && seg[1] == '.')
            {
                set_err(err, err_size, "Update URL contains path traversal ('..').");
                return 0;
            }
            seg = (*seg_end == '/') ? (seg_end + 1) : seg_end;
        }
    }

    return 1;
}

static const char *find_json_key (const char *json, const char *key)
{
    const char *p = json;
    size_t klen = strlen(key);
    int depth = 0;

    if (!json || !key || !key[0])
        return NULL;

    while (*p)
    {
        if (*p == '{')
        {
            depth++;
            p++;
            continue;
        }
        if (*p == '}')
        {
            if (depth > 0) depth--;
            p++;
            continue;
        }
        if (*p == '[')
        {
            depth++;
            p++;
            continue;
        }
        if (*p == ']')
        {
            if (depth > 0) depth--;
            p++;
            continue;
        }
        if (*p == '"')
        {
            const char *s_start = p + 1;
            const char *s_end;
            p++;
            while (*p && *p != '"')
            {
                if (*p == '\\' && p[1])
                    p += 2;
                else
                    p++;
            }
            s_end = p;
            if (*p == '"')
                p++;
            if (depth == 1 && (size_t)(s_end - s_start) == klen && memcmp(s_start, key, klen) == 0)
            {
                const char *q = p;
                while (*q && isspace((unsigned char)*q))
                    q++;
                if (*q == ':')
                {
                    q++;
                    while (*q && isspace((unsigned char)*q))
                        q++;
                    return q;
                }
            }
            continue;
        }
        p++;
    }
    return NULL;
}

static int parse_json_string (const char *val, char *out, int out_size)
{
    int n = 0;
    const char *p;
    if (!val || *val != '"')
        return 0;
    p = val + 1;
    while (*p && *p != '"')
    {
        char ch = *p++;
        if (ch == '\\' && *p)
        {
            char esc = *p++;
            if (esc == 'n') ch = ' ';
            else if (esc == 'r') continue;
            else if (esc == 't') ch = ' ';
            else ch = esc;
        }
        if (n + 1 < out_size)
            out[n++] = ch;
    }
    if (*p != '"')
        return 0;
    out[n] = 0;
    return 1;
}

static int parse_json_ulong (const char *val, unsigned long *out_val)
{
    const char *p = val;
    unsigned long v = 0;
    int digits = 0;
    if (!val)
        return 0;
    while (*p && isdigit((unsigned char)*p))
    {
        v = v * 10ul + (unsigned long)(*p - '0');
        p++;
        digits++;
    }
    if (digits == 0)
        return 0;
    *out_val = v;
    return 1;
}

int KPX_ParseManifestJSON (const char *json, kpx_manifest_t *out, char *err, int err_size)
{
    const char *v;
    int i;

    if (!json || !out)
    {
        set_err(err, err_size, "Invalid manifest arguments.");
        return 0;
    }
    memset(out, 0, sizeof(*out));

    v = find_json_key(json, "version");
    if (!parse_json_string(v, out->version, sizeof(out->version)) ||
        !KPX_ParseSemVer(out->version, NULL, NULL, NULL))
    {
        set_err(err, err_size, "Manifest missing valid 'version'.");
        return 0;
    }

    v = find_json_key(json, "package_url");
    if (!parse_json_string(v, out->package_url, sizeof(out->package_url)) ||
        !KPX_IsValidUpdateUrl(out->package_url, err, err_size))
    {
        if (!err || !err[0])
            set_err(err, err_size, "Manifest missing valid 'package_url'.");
        return 0;
    }

    v = find_json_key(json, "package_sha256");
    if (!parse_json_string(v, out->package_sha256, sizeof(out->package_sha256)) ||
        strlen(out->package_sha256) != 64)
    {
        set_err(err, err_size, "Manifest missing valid 64-char 'package_sha256'.");
        return 0;
    }
    for (i = 0; i < 64; i++)
    {
        if (!isxdigit((unsigned char)out->package_sha256[i]))
        {
            set_err(err, err_size, "Manifest 'package_sha256' contains non-hex characters.");
            return 0;
        }
        out->package_sha256[i] = (char)tolower((unsigned char)out->package_sha256[i]);
    }

    v = find_json_key(json, "channel");
    if (v)
        parse_json_string(v, out->channel, sizeof(out->channel));
    out->is_beta = ((out->channel[0] && _stricmp(out->channel, "beta") == 0) ||
                    KPX_IsBetaVersion(out->version)) ? 1 : 0;

    v = find_json_key(json, "released");
    if (v)
        parse_json_string(v, out->released, sizeof(out->released));

    v = find_json_key(json, "notes");
    if (v)
        parse_json_string(v, out->notes, sizeof(out->notes));

    v = find_json_key(json, "package_bytes");
    if (v)
        parse_json_ulong(v, &out->package_bytes);

    return 1;
}

static int http_fetch_internal (const char *url, char *out_buf, int buf_size, int *out_len,
                                const char *dest_path, kpx_progress_fn cb, void *ctx,
                                const char *if_none_match, char *out_etag, int etag_size, int *out_not_modified,
                                char *err, int err_size)
{
    wchar_t wurl[1024], whost[256], wpath[768], wtag[192], whdr[256], wetag[192];
    URL_COMPONENTSW uc;
    HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
    DWORD flags = 0, status = 0, status_sz = sizeof(status);
    DWORD content_len = 0, content_len_sz = sizeof(content_len);
    DWORD hdr_len = 0, wetag_bytes = 0;
    LPCWSTR add_hdrs = WINHTTP_NO_ADDITIONAL_HEADERS;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    int total_written = 0;
    int ok = 0;
    char chunk[32768];

    if (out_not_modified)
        *out_not_modified = 0;
    if (out_etag && etag_size > 0)
        out_etag[0] = 0;

    if (!KPX_IsValidUpdateUrl(url, err, err_size))
        return 0;

    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, (int)(sizeof(wurl) / sizeof(wurl[0]))))
    {
        set_err(err, err_size, "Invalid URL encoding.");
        return 0;
    }

    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = whost;
    uc.dwHostNameLength = (DWORD)(sizeof(whost) / sizeof(whost[0]));
    uc.lpszUrlPath = wpath;
    uc.dwUrlPathLength = (DWORD)(sizeof(wpath) / sizeof(wpath[0]));
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc))
    {
        set_err(err, err_size, "Invalid URL: %s", url);
        return 0;
    }

    hSession = WinHttpOpen(L"KPX-Launcher/" L"" KPX_VERSION_STR,
                           WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
    {
        hSession = WinHttpOpen(L"KPX-Launcher/" L"" KPX_VERSION_STR,
                               WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!hSession)
    {
        set_err(err, err_size, "WinHttpOpen failed (%lu).", GetLastError());
        goto cleanup;
    }

    WinHttpSetTimeouts(hSession, 5000, 5000, 15000, 30000);
    enable_modern_tls(hSession);

    hConnect = WinHttpConnect(hSession, whost, uc.nPort, 0);
    if (!hConnect)
    {
        set_err(err, err_size, "Could not connect to update server (%lu).", GetLastError());
        goto cleanup;
    }

    if (uc.nScheme == INTERNET_SCHEME_HTTPS)
        flags = WINHTTP_FLAG_SECURE;

    hRequest = WinHttpOpenRequest(hConnect, L"GET", wpath[0] ? wpath : L"/", NULL,
                                  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest)
    {
        set_err(err, err_size, "WinHttpOpenRequest failed (%lu).", GetLastError());
        goto cleanup;
    }

    if (if_none_match && if_none_match[0])
    {
        if (MultiByteToWideChar(CP_UTF8, 0, if_none_match, -1, wtag, (int)(sizeof(wtag) / sizeof(wtag[0]))))
        {
            wcscpy(whdr, L"If-None-Match: ");
            wcsncat(whdr, wtag, (sizeof(whdr) / sizeof(whdr[0])) - 18);
            wcscat(whdr, L"\r\n");
            whdr[(sizeof(whdr) / sizeof(whdr[0])) - 1] = 0;
            add_hdrs = whdr;
            hdr_len = (DWORD)-1L;
        }
    }

    if (!WinHttpSendRequest(hRequest, add_hdrs, hdr_len,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, NULL))
    {
        DWORD gle = GetLastError();
        if (gle == ERROR_WINHTTP_SECURE_FAILURE)
            set_err(err, err_size, "TLS handshake failed (%lu). On Windows 7, install Microsoft update KB3140245 for TLS 1.2.", gle);
        else
            set_err(err, err_size, "Network request failed (%lu).", gle);
        goto cleanup;
    }

    if (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX))
    {
        set_err(err, err_size, "Server returned invalid HTTP status.");
        goto cleanup;
    }
    if (status == 304 && out_not_modified)
    {
        *out_not_modified = 1;
        ok = 1;
        goto cleanup;
    }
    if (status != 200)
    {
        set_err(err, err_size, "Server returned HTTP %lu.", status);
        goto cleanup;
    }

    if (out_etag && etag_size > 1)
    {
        wetag_bytes = sizeof(wetag);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX,
                                wetag, &wetag_bytes, WINHTTP_NO_HEADER_INDEX))
        {
            WideCharToMultiByte(CP_UTF8, 0, wetag, -1, out_etag, etag_size, NULL, NULL);
            out_etag[etag_size - 1] = 0;
        }
    }

    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &content_len, &content_len_sz, WINHTTP_NO_HEADER_INDEX);

    if (dest_path)
    {
        hFile = CreateFileA(dest_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile == INVALID_HANDLE_VALUE)
        {
            set_err(err, err_size, "Cannot write temporary download file (%lu).", GetLastError());
            goto cleanup;
        }
    }

    for (;;)
    {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail))
        {
            set_err(err, err_size, "Download interrupted (%lu).", GetLastError());
            goto cleanup;
        }
        if (avail == 0)
            break;
        while (avail > 0)
        {
            DWORD want = (avail > sizeof(chunk)) ? (DWORD)sizeof(chunk) : avail;
            if (!WinHttpReadData(hRequest, chunk, want, &got) || got == 0)
            {
                if (GetLastError() != ERROR_SUCCESS)
                {
                    set_err(err, err_size, "Read failed (%lu).", GetLastError());
                    goto cleanup;
                }
                break;
            }
            if (dest_path)
            {
                DWORD wr = 0;
                if (!WriteFile(hFile, chunk, got, &wr, NULL) || wr != got)
                {
                    set_err(err, err_size, "Disk write error (%lu).", GetLastError());
                    goto cleanup;
                }
            }
            else if (out_buf)
            {
                if (total_written + (int)got >= buf_size)
                {
                    set_err(err, err_size, "Response exceeds buffer size.");
                    goto cleanup;
                }
                memcpy(out_buf + total_written, chunk, got);
            }
            total_written += (int)got;
            avail -= got;
            if (cb)
                cb((unsigned long)total_written, (unsigned long)content_len, "Downloading", ctx);
        }
    }

    if (out_buf && total_written < buf_size)
        out_buf[total_written] = 0;
    if (out_len)
        *out_len = total_written;
    ok = 1;

cleanup:
    if (hFile != INVALID_HANDLE_VALUE)
    {
        CloseHandle(hFile);
        if (!ok && dest_path)
            DeleteFileA(dest_path);
    }
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    return ok;
}

int KPX_HttpGetToBuffer (const char *url, char *out_buf, int buf_size, int *out_len, char *err, int err_size)
{
    if (!url || !out_buf || buf_size < 2)
    {
        set_err(err, err_size, "Invalid HTTP buffer arguments.");
        return 0;
    }
    return http_fetch_internal(url, out_buf, buf_size, out_len, NULL, NULL, NULL, NULL, NULL, 0, NULL, err, err_size);
}

int KPX_HttpDownloadToFile (const char *url, const char *dest_path, kpx_progress_fn cb, void *ctx, char *err, int err_size)
{
    if (!url || !dest_path)
    {
        set_err(err, err_size, "Invalid HTTP download arguments.");
        return 0;
    }
    return http_fetch_internal(url, NULL, 0, NULL, dest_path, cb, ctx, NULL, NULL, 0, NULL, err, err_size);
}

int KPX_Sha256FileHex (const char *path, char out_hex[65], char *err, int err_size)
{
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    DWORD hash_len = 0, hash_obj_len = 0, cb_data = 0;
    unsigned char *hash_obj = NULL;
    unsigned char digest[64];
    unsigned char buf[32768];
    NTSTATUS st;
    int ok = 0;
    static const char hex[] = "0123456789abcdef";
    DWORD i;

    st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (st < 0)
    {
        set_err(err, err_size, "BCryptOpenAlgorithmProvider failed (0x%08lx).", (unsigned long)st);
        goto cleanup;
    }
    st = BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_len, sizeof(hash_len), &cb_data, 0);
    if (st < 0 || hash_len != 32)
    {
        set_err(err, err_size, "Unexpected SHA-256 digest length.");
        goto cleanup;
    }
    /* Windows 7 requires a caller-allocated hash object buffer (NULL/0 was only added in Windows 8). */
    st = BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&hash_obj_len, sizeof(hash_obj_len), &cb_data, 0);
    if (st < 0 || hash_obj_len == 0 || hash_obj_len > 65536)
    {
        set_err(err, err_size, "BCryptGetProperty(BCRYPT_OBJECT_LENGTH) failed (0x%08lx).", (unsigned long)st);
        goto cleanup;
    }
    hash_obj = (unsigned char *)malloc(hash_obj_len);
    if (!hash_obj)
    {
        set_err(err, err_size, "Out of memory allocating SHA-256 context.");
        goto cleanup;
    }
    st = BCryptCreateHash(hAlg, &hHash, hash_obj, hash_obj_len, NULL, 0, 0);
    if (st < 0)
    {
        set_err(err, err_size, "BCryptCreateHash failed (0x%08lx).", (unsigned long)st);
        goto cleanup;
    }

    hFile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        set_err(err, err_size, "Cannot open file for hashing (%lu).", GetLastError());
        goto cleanup;
    }

    for (;;)
    {
        DWORD rd = 0;
        if (!ReadFile(hFile, buf, sizeof(buf), &rd, NULL))
        {
            set_err(err, err_size, "Read error while hashing (%lu).", GetLastError());
            goto cleanup;
        }
        if (rd == 0)
            break;
        st = BCryptHashData(hHash, buf, rd, 0);
        if (st < 0)
        {
            set_err(err, err_size, "BCryptHashData failed (0x%08lx).", (unsigned long)st);
            goto cleanup;
        }
    }

    st = BCryptFinishHash(hHash, digest, hash_len, 0);
    if (st < 0)
    {
        set_err(err, err_size, "BCryptFinishHash failed (0x%08lx).", (unsigned long)st);
        goto cleanup;
    }

    for (i = 0; i < 32; i++)
    {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0xf];
        out_hex[i * 2 + 1] = hex[digest[i] & 0xf];
    }
    out_hex[64] = 0;
    ok = 1;

cleanup:
    if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
    if (hHash) BCryptDestroyHash(hHash);
    if (hash_obj) free(hash_obj);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

static int probe_target_write_access (const char *path, DWORD *out_err)
{
    int attempt;
    if (out_err)
        *out_err = ERROR_SUCCESS;
    if (!path || !file_exists(path))
        return 1;
    for (attempt = 0; attempt < 6; attempt++)
    {
        HANDLE h = CreateFileA(path, GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD err;
        if (h != INVALID_HANDLE_VALUE)
        {
            CloseHandle(h);
            return 1;
        }
        err = GetLastError();
        if (out_err)
            *out_err = err;
        if (err != ERROR_SHARING_VIOLATION)
            return 0;
        if (attempt < 5)
            Sleep(120);
    }
    return 0;
}

int KPX_IsFileLockedByRunningProcess (const char *path)
{
    DWORD err = ERROR_SUCCESS;
    if (probe_target_write_access(path, &err))
        return 0;
    return (err == ERROR_SHARING_VIOLATION) ? 1 : 0;
}

int KPX_CheckForUpdateChannel (int channel,
                               const char *installed_beta_sha,
                               const char *if_none_match,
                               char *out_etag, int etag_size,
                               int *out_not_modified,
                               kpx_manifest_t *out_manifest,
                               int *out_has_update,
                               char *err, int err_size)
{
    char buf[16384];
    int len = 0;
    int not_mod = 0;
    kpx_manifest_t m;

    if (out_not_modified)
        *out_not_modified = 0;
    if (out_has_update)
        *out_has_update = 0;
    if (!out_manifest)
    {
        set_err(err, err_size, "Invalid manifest output pointer.");
        return 0;
    }

    if (!http_fetch_internal(KPX_GetManifestUrlForChannel(channel), buf, sizeof(buf), &len,
                             NULL, NULL, NULL,
                             if_none_match, out_etag, etag_size, &not_mod,
                             err, err_size))
        return 0;

    if (not_mod)
    {
        if (out_not_modified)
            *out_not_modified = 1;
        return 1;
    }

    memset(out_manifest, 0, sizeof(*out_manifest));
    if (!KPX_ParseManifestJSON(buf, &m, err, err_size))
        return 0;

    if (channel == KPX_CHANNEL_BETA)
    {
        m.is_beta = 1;
        if (!m.channel[0])
            lstrcpynA(m.channel, "beta", sizeof(m.channel));
    }

    *out_manifest = m;
    if (out_has_update)
    {
        if (channel == KPX_CHANNEL_BETA)
        {
            if (installed_beta_sha && installed_beta_sha[0])
                *out_has_update = (_stricmp(installed_beta_sha, m.package_sha256) != 0) ? 1 : 0;
            else
                *out_has_update = 1;
        }
        else
        {
            if (KPX_IsBetaManifest(&m))
                *out_has_update = 0;
            else if (KPX_CompareSemVer(KPX_VERSION_STR, m.version) < 0)
                *out_has_update = 1;
            else if (installed_beta_sha && installed_beta_sha[0])
                *out_has_update = 1; /* Allow manual switch back from Beta to Stable */
            else
                *out_has_update = 0;
        }
    }
    return 1;
}

int KPX_CheckForUpdateConditional (const char *if_none_match,
                                   char *out_etag, int etag_size,
                                   int *out_not_modified,
                                   kpx_manifest_t *out_manifest,
                                   int *out_has_update,
                                   char *err, int err_size)
{
    return KPX_CheckForUpdateChannel(KPX_CHANNEL_STABLE, NULL,
                                     if_none_match, out_etag, etag_size,
                                     out_not_modified, out_manifest,
                                     out_has_update, err, err_size);
}

int KPX_CheckForUpdate (kpx_manifest_t *out_manifest, int *out_has_update, char *err, int err_size)
{
    return KPX_CheckForUpdateConditional(NULL, NULL, 0, NULL, out_manifest, out_has_update, err, err_size);
}

static unsigned int g_crc32_tab[256];
static int g_crc32_ready = 0;

static void crc32_init_table (void)
{
    unsigned int i, j;
    if (g_crc32_ready)
        return;
    for (i = 0; i < 256; i++)
    {
        unsigned int c = i;
        for (j = 0; j < 8; j++)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc32_tab[i] = c;
    }
    g_crc32_ready = 1;
}

static unsigned int crc32_update (unsigned int crc, const unsigned char *buf, int len)
{
    int i;
    crc32_init_table();
    for (i = 0; i < len; i++)
        crc = g_crc32_tab[(crc ^ buf[i]) & 0xFFu] ^ (crc >> 8);
    return crc;
}

static unsigned short zip_rd16 (const unsigned char *p)
{
    return (unsigned short)((unsigned int)p[0] | ((unsigned int)p[1] << 8));
}

static unsigned int zip_rd32 (const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

typedef struct
{
    FILE          *f;
    unsigned int   crc;
    unsigned int   written;
    int            write_err;
} zip_sink_ctx_t;

static int zip_file_sink (void *ctx, const unsigned char *data, int len)
{
    zip_sink_ctx_t *s = (zip_sink_ctx_t *)ctx;
    if (!s || !s->f || len < 0)
        return 0;
    if (len == 0)
        return 1;
    if (fwrite(data, 1, (size_t)len, s->f) != (size_t)len)
    {
        s->write_err = 1;
        return 0;
    }
    s->crc = crc32_update(s->crc, data, len);
    s->written += (unsigned int)len;
    return 1;
}

static int zip_safe_rel_path (const char *raw, int raw_len, char *out, int out_size, int *out_is_dir)
{
    int i;
    const char *p, *seg;

    if (out_is_dir)
        *out_is_dir = 0;
    if (!raw || raw_len <= 0 || raw_len >= out_size)
        return 0;

    for (i = 0; i < raw_len; i++)
    {
        char ch = raw[i];
        if (ch == 0 || ch == ':')
            return 0;
        out[i] = (ch == '/') ? '\\' : ch;
    }
    out[raw_len] = 0;

    if (out[0] == '\\')
        return 0;

    if (out[raw_len - 1] == '\\')
    {
        if (out_is_dir)
            *out_is_dir = 1;
        out[raw_len - 1] = 0;
        if (!out[0])
            return 0;
    }

    p = out;
    while (*p)
    {
        size_t slen;
        seg = p;
        while (*p && *p != '\\')
            p++;
        slen = (size_t)(p - seg);
        if (slen == 0)
            return 0;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.')
            return 0;
        if (*p == '\\')
            p++;
    }
    return 1;
}

static int extract_zip_archive (const char *zip_path, const char *stage_dir, char *err, int err_size)
{
    FILE *zf = NULL;
    unsigned char *zbuf = NULL;
    inf_t *inf = NULL;
    long zlen_long = 0;
    unsigned int zsize, pos, min_pos;
    unsigned int cd_entries, cd_size, cd_offset, cd_end, off, idx;
    int found_eocd = 0, ok = 0;

    ensure_dir_tree(stage_dir);

    zf = fopen(zip_path, "rb");
    if (!zf)
    {
        set_err(err, err_size, "Could not open downloaded update archive.");
        return 0;
    }
    if (fseek(zf, 0, SEEK_END) != 0 || (zlen_long = ftell(zf)) <= 22 || zlen_long > 128 * 1024 * 1024L)
    {
        fclose(zf);
        set_err(err, err_size, "Update archive has invalid size.");
        return 0;
    }
    zsize = (unsigned int)zlen_long;
    if (fseek(zf, 0, SEEK_SET) != 0)
    {
        fclose(zf);
        set_err(err, err_size, "Could not seek update archive.");
        return 0;
    }
    zbuf = (unsigned char *)malloc(zsize);
    if (!zbuf)
    {
        fclose(zf);
        set_err(err, err_size, "Out of memory reading update archive.");
        return 0;
    }
    if (fread(zbuf, 1, zsize, zf) != zsize)
    {
        fclose(zf);
        free(zbuf);
        set_err(err, err_size, "Failed to read update archive.");
        return 0;
    }
    fclose(zf);
    zf = NULL;

    min_pos = (zsize > 22u + 65535u) ? (zsize - 22u - 65535u) : 0u;
    pos = zsize - 22u;
    for (;;)
    {
        if (zip_rd32(zbuf + pos) == 0x06054b50u)
        {
            unsigned int clen = zip_rd16(zbuf + pos + 20);
            if (pos + 22u + clen == zsize)
            {
                found_eocd = 1;
                break;
            }
        }
        if (pos == min_pos)
            break;
        pos--;
    }
    if (!found_eocd)
    {
        set_err(err, err_size, "Invalid ZIP directory footer.");
        goto done;
    }

    if (zip_rd16(zbuf + pos + 4) != 0 || zip_rd16(zbuf + pos + 6) != 0)
    {
        set_err(err, err_size, "Multi-disk ZIP archives are not supported.");
        goto done;
    }
    cd_entries = zip_rd16(zbuf + pos + 10);
    if (zip_rd16(zbuf + pos + 8) != cd_entries || cd_entries == 0)
    {
        set_err(err, err_size, "Update archive contains no entries.");
        goto done;
    }
    cd_size = zip_rd32(zbuf + pos + 12);
    cd_offset = zip_rd32(zbuf + pos + 16);
    if (cd_offset > pos || cd_size > pos - cd_offset)
    {
        set_err(err, err_size, "Corrupt ZIP central directory bounds.");
        goto done;
    }
    cd_end = cd_offset + cd_size;

    off = cd_offset;
    for (idx = 0; idx < cd_entries; idx++)
    {
        unsigned short flags, method, name_len, extra_len, comment_len, lh_nlen, lh_elen;
        unsigned int crc_exp, comp_size, uncomp_size, lh_off, data_off, crc_got;
        char rel[KPX_UPD_PATH_MAX], dst_path[KPX_UPD_PATH_MAX], *slash;
        int is_dir = 0, used = 0, inf_rc;
        FILE *out_f;
        zip_sink_ctx_t sctx;

        if (off > cd_end || cd_end - off < 46u || zip_rd32(zbuf + off) != 0x02014b50u)
        {
            set_err(err, err_size, "Corrupt ZIP central directory entry.");
            goto done;
        }
        flags       = zip_rd16(zbuf + off + 8);
        method      = zip_rd16(zbuf + off + 10);
        crc_exp     = zip_rd32(zbuf + off + 16);
        comp_size   = zip_rd32(zbuf + off + 20);
        uncomp_size = zip_rd32(zbuf + off + 24);
        name_len    = zip_rd16(zbuf + off + 28);
        extra_len   = zip_rd16(zbuf + off + 30);
        comment_len = zip_rd16(zbuf + off + 32);
        lh_off      = zip_rd32(zbuf + off + 42);

        if ((unsigned int)name_len + extra_len + comment_len > cd_end - (off + 46u))
        {
            set_err(err, err_size, "Corrupt ZIP entry header length.");
            goto done;
        }
        if (flags & 1u)
        {
            set_err(err, err_size, "Encrypted ZIP entries are not supported.");
            goto done;
        }
        if (!zip_safe_rel_path((const char *)(zbuf + off + 46u), name_len, rel, sizeof(rel), &is_dir))
        {
            set_err(err, err_size, "Unsafe or invalid path in update archive.");
            goto done;
        }
        off += 46u + name_len + extra_len + comment_len;

        if ((int)(strlen(stage_dir) + 1 + strlen(rel)) >= KPX_UPD_PATH_MAX)
        {
            set_err(err, err_size, "Archive path exceeds path limit.");
            goto done;
        }
        _snprintf(dst_path, sizeof(dst_path), "%s\\%s", stage_dir, rel);
        dst_path[sizeof(dst_path) - 1] = 0;

        if (is_dir)
        {
            ensure_dir_tree(dst_path);
            continue;
        }

        if (lh_off > cd_offset || cd_offset - lh_off < 30u || zip_rd32(zbuf + lh_off) != 0x04034b50u)
        {
            set_err(err, err_size, "Corrupt ZIP local file header.");
            goto done;
        }
        lh_nlen = zip_rd16(zbuf + lh_off + 26);
        lh_elen = zip_rd16(zbuf + lh_off + 28);
        if ((unsigned int)lh_nlen + lh_elen > cd_offset - (lh_off + 30u))
        {
            set_err(err, err_size, "ZIP local header extends past directory.");
            goto done;
        }
        data_off = lh_off + 30u + lh_nlen + lh_elen;
        if (comp_size > cd_offset - data_off)
        {
            set_err(err, err_size, "ZIP compressed entry extends past archive.");
            goto done;
        }

        slash = strrchr(dst_path, '\\');
        if (slash)
        {
            *slash = 0;
            ensure_dir_tree(dst_path);
            *slash = '\\';
        }

        out_f = fopen(dst_path, "wb");
        if (!out_f)
        {
            set_err(err, err_size, "Could not create staged file %s.", rel);
            goto done;
        }

        sctx.f = out_f;
        sctx.crc = 0xFFFFFFFFu;
        sctx.written = 0;
        sctx.write_err = 0;

        if (method == 0u)
        {
            if (comp_size != uncomp_size)
            {
                fclose(out_f);
                set_err(err, err_size, "Corrupt stored entry size for %s.", rel);
                goto done;
            }
            if (comp_size > 0u)
                zip_file_sink(&sctx, zbuf + data_off, (int)comp_size);
        }
        else if (method == 8u)
        {
            if (!inf)
            {
                inf = (inf_t *)malloc(sizeof(inf_t));
                if (!inf)
                {
                    fclose(out_f);
                    set_err(err, err_size, "Out of memory initializing ZIP inflater.");
                    goto done;
                }
            }
            Inf_Init(inf);
            inf_rc = Inf_Run(inf, zbuf + data_off, (int)comp_size, &used, 1, zip_file_sink, &sctx);
            if (inf_rc != INF_END)
            {
                fclose(out_f);
                set_err(err, err_size, "ZIP inflate failed for %s (%s).", rel, Inf_ErrorString(inf_rc));
                goto done;
            }
        }
        else
        {
            fclose(out_f);
            set_err(err, err_size, "Unsupported ZIP compression method %u for %s.", (unsigned)method, rel);
            goto done;
        }

        if (fclose(out_f) != 0 || sctx.write_err)
        {
            set_err(err, err_size, "Disk write error extracting %s.", rel);
            goto done;
        }

        crc_got = sctx.crc ^ 0xFFFFFFFFu;
        if (sctx.written != uncomp_size || crc_got != crc_exp)
        {
            set_err(err, err_size, "CRC/size mismatch extracting %s.", rel);
            goto done;
        }
    }

    ok = 1;

done:
    if (inf)
        free(inf);
    if (zbuf)
        free(zbuf);
    return ok;
}

static int normalize_safe_update_relpath (const char *rel, char *norm, int norm_size)
{
    int i;
    const char *p, *seg;

    if (!rel || !rel[0] || !norm || norm_size <= 1)
        return 0;

    for (i = 0; rel[i]; i++)
    {
        unsigned char c = (unsigned char)rel[i];
        if (i + 1 >= norm_size)
            return 0;
        if (c < 0x20 || c >= 0x7f || c == ':')
            return 0;
        if (strchr("*?\"<>|;&`$'", (char)c) != NULL)
            return 0;
        norm[i] = (c == '\\') ? '/' : (char)c;
    }
    norm[i] = 0;

    if (norm[0] == '/' || norm[i - 1] == '/')
        return 0;

    p = norm;
    while (*p)
    {
        size_t slen;
        seg = p;
        while (*p && *p != '/')
            p++;
        slen = (size_t)(p - seg);
        if (slen == 0)
            return 0;
        if ((slen == 1 && seg[0] == '.') || (slen == 2 && seg[0] == '.' && seg[1] == '.'))
            return 0;
        if (*p == '/')
            p++;
    }
    return 1;
}

static int is_safe_subdir_token (const char *s, size_t len)
{
    size_t i;
    if (!s || len == 0 || len >= 64)
        return 0;
    if (s[0] == '.')
        return 0;
    for (i = 0; i < len; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.'))
            return 0;
        if (c == '.' && i + 1 < len && s[i + 1] == '.')
            return 0;
    }
    return 1;
}

static int is_allowed_kpx_pak_name (const char *name)
{
    size_t len, i;
    if (!name || strchr(name, '/') != NULL || strchr(name, '\\') != NULL)
        return 0;
    len = strlen(name);
    /* Must match kpx_<1+ safe chars>.pak */
    if (len <= 8)
        return 0;
    if (_strnicmp(name, "kpx_", 4) != 0)
        return 0;
    if (_stricmp(name + len - 4, ".pak") != 0)
        return 0;
    for (i = 4; i < len - 4; i++)
    {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.'))
            return 0;
        if (c == '.' && i + 1 < len - 4 && name[i + 1] == '.')
            return 0;
    }
    return 1;
}

int KPX_IsAllowedUpdateDir (const char *rel)
{
    char norm[KPX_UPD_PATH_MAX];
    if (!normalize_safe_update_relpath(rel, norm, sizeof(norm)))
        return 0;
    if (_stricmp(norm, "main") == 0 ||
        _stricmp(norm, "mmod") == 0 ||
        _stricmp(norm, "crash") == 0 ||
        _stricmp(norm, "packs") == 0)
        return 1;
    if (_strnicmp(norm, "packs/", 6) == 0)
    {
        const char *sub = norm + 6;
        if (strchr(sub, '/') == NULL && is_safe_subdir_token(sub, strlen(sub)))
            return 1;
    }
    return 0;
}

int KPX_IsAllowedUpdateRelPath (const char *rel)
{
    static const char *const kpx_allowlist[] = {
        "kingpin_kpx.exe",
        "ref_kpx.dll",
        "ragdoll.dll",
        "gamex86_kpx.dll",
        "kpx_launcher.exe",
        "kpxded2.exe",
        "kpded2_kpx.exe",
        "README-KPX.txt",
        "kpx_crash_stock_arms.pak",
        "kpx_crash_gman.pak",
        "kingpin_kpx.pdb",
        "ref_kpx.pdb",
        "main/gamex86_kpx.dll",
        "mmod/gamex86_kpx.dll",
        "crash/gamex86_kpx.dll",
        NULL
    };
    char norm[KPX_UPD_PATH_MAX];
    const char *last_slash;
    int i;

    if (!normalize_safe_update_relpath(rel, norm, sizeof(norm)))
        return 0;

    for (i = 0; kpx_allowlist[i]; i++)
    {
        if (_stricmp(norm, kpx_allowlist[i]) == 0)
            return 1;
    }

    /* Allow kpx_*.pak at install root or inside allowed subdirectories (main/, mmod/, crash/, packs/, packs/<subpack>/). */
    last_slash = strrchr(norm, '/');
    if (!last_slash)
    {
        return is_allowed_kpx_pak_name(norm);
    }
    else
    {
        char dir_part[KPX_UPD_PATH_MAX];
        size_t dlen = (size_t)(last_slash - norm);
        if (dlen == 0 || dlen >= sizeof(dir_part))
            return 0;
        memcpy(dir_part, norm, dlen);
        dir_part[dlen] = 0;
        if (KPX_IsAllowedUpdateDir(dir_part) && is_allowed_kpx_pak_name(last_slash + 1))
            return 1;
    }
    return 0;
}

static int probe_update_targets_unlocked (const char *install_dir, char *err, int err_size)
{
    static const char *const targets[] = {
        "kingpin_kpx.exe",
        "kpxded2.exe",
        "kpded2_kpx.exe",
        "ref_kpx.dll",
        "ragdoll.dll",
        "gamex86_kpx.dll",
        "main\\gamex86_kpx.dll",
        "mmod\\gamex86_kpx.dll",
        "crash\\gamex86_kpx.dll",
        NULL
    };
    int i;

    for (i = 0; targets[i]; i++)
    {
        char path[KPX_UPD_PATH_MAX];
        DWORD lock_err = ERROR_SUCCESS;

        _snprintf(path, sizeof(path), "%s\\%s", install_dir, targets[i]);
        path[sizeof(path) - 1] = 0;
        if (!probe_target_write_access(path, &lock_err))
        {
            if (lock_err == ERROR_ACCESS_DENIED)
                set_err(err, err_size, "Cannot write to %s (access denied). Check folder permissions or Controlled Folder Access.", targets[i]);
            else if (lock_err == ERROR_SHARING_VIOLATION)
                set_err(err, err_size, "Please close Kingpin before updating (%s is in use).", targets[i]);
            else
                set_err(err, err_size, "Cannot access %s (%lu).", targets[i], lock_err);
            return 0;
        }
    }
    return 1;
}

typedef struct
{
    char src_path[KPX_UPD_PATH_MAX];
    char dst_path[KPX_UPD_PATH_MAX];
    char bak_path[KPX_UPD_PATH_MAX];
    char rel_path[KPX_UPD_PATH_MAX];
    int  existed;
    int  backed_up;
    int  installed;
    int  had_readonly;
} stage_item_t;

#define MAX_STAGE_ITEMS 64

static int move_file_with_retry (const char *src, const char *dst, DWORD *out_err)
{
    int attempt;
    DWORD move_err = ERROR_SUCCESS;

    if (out_err)
        *out_err = ERROR_SUCCESS;
    for (attempt = 0; attempt < 8; attempt++)
    {
        if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return 1;
        move_err = GetLastError();
        if (move_err != ERROR_SHARING_VIOLATION && move_err != ERROR_ACCESS_DENIED)
            break;
        if (attempt < 7)
            Sleep(150);
    }
    if (out_err)
        *out_err = move_err;
    return 0;
}

static int collect_stage_items (const char *src_dir, const char *dst_dir, const char *rel_prefix,
                                const char *skip_root_file,
                                stage_item_t *items, int *count,
                                char *err, int err_size)
{
    char pattern[KPX_UPD_PATH_MAX], src_item[KPX_UPD_PATH_MAX], dst_item[KPX_UPD_PATH_MAX], rel_item[KPX_UPD_PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    _snprintf(pattern, sizeof(pattern), "%s\\*", src_dir);
    pattern[sizeof(pattern) - 1] = 0;
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
    {
        if (!rel_prefix || !rel_prefix[0])
        {
            set_err(err, err_size, "Staged update directory is empty.");
            return 0;
        }
        return 1;
    }

    do
    {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;

        if (rel_prefix && rel_prefix[0])
            _snprintf(rel_item, sizeof(rel_item), "%s/%s", rel_prefix, fd.cFileName);
        else
            lstrcpynA(rel_item, fd.cFileName, sizeof(rel_item));
        rel_item[sizeof(rel_item) - 1] = 0;

        if ((int)(strlen(src_dir) + 1 + strlen(fd.cFileName)) >= KPX_UPD_PATH_MAX ||
            (int)(strlen(dst_dir) + 1 + strlen(fd.cFileName) + 10) >= KPX_UPD_PATH_MAX)
        {
            set_err(err, err_size, "Update path exceeds path limit for %s.", rel_item);
            FindClose(h);
            return 0;
        }
        _snprintf(src_item, sizeof(src_item), "%s\\%s", src_dir, fd.cFileName);
        src_item[sizeof(src_item) - 1] = 0;
        _snprintf(dst_item, sizeof(dst_item), "%s\\%s", dst_dir, fd.cFileName);
        dst_item[sizeof(dst_item) - 1] = 0;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (!KPX_IsAllowedUpdateDir(rel_item))
            {
                set_err(err, err_size, "Update archive contains disallowed directory: %s.", rel_item);
                FindClose(h);
                return 0;
            }
            if (!collect_stage_items(src_item, dst_item, rel_item, NULL, items, count, err, err_size))
            {
                FindClose(h);
                return 0;
            }
            continue;
        }

        if (!KPX_IsAllowedUpdateRelPath(rel_item))
        {
            set_err(err, err_size, "Update archive contains disallowed file: %s.", rel_item);
            FindClose(h);
            return 0;
        }

        if ((!rel_prefix || !rel_prefix[0]) && skip_root_file && _stricmp(fd.cFileName, skip_root_file) == 0)
            continue;

        if (*count >= MAX_STAGE_ITEMS)
        {
            set_err(err, err_size, "Update archive contains too many files.");
            FindClose(h);
            return 0;
        }

        {
            stage_item_t *it = &items[*count];
            memset(it, 0, sizeof(*it));
            lstrcpynA(it->src_path, src_item, sizeof(it->src_path));
            lstrcpynA(it->dst_path, dst_item, sizeof(it->dst_path));
            _snprintf(it->bak_path, sizeof(it->bak_path), "%s.upd.bak", dst_item);
            it->bak_path[sizeof(it->bak_path) - 1] = 0;
            lstrcpynA(it->rel_path, rel_item, sizeof(it->rel_path));
            (*count)++;
        }
    } while (FindNextFileA(h, &fd));

    FindClose(h);
    return 1;
}

static int stage_tree_to_install (const char *src_dir, const char *dst_dir, const char *skip_root_file,
                                  char *err, int err_size)
{
    stage_item_t *items;
    int count = 0;
    int i, j;

    items = (stage_item_t *)calloc(MAX_STAGE_ITEMS, sizeof(stage_item_t));
    if (!items)
    {
        set_err(err, err_size, "Out of memory staging update.");
        return 0;
    }

    /* Phase 1: Validate every staged path against the strict KPX allowlist before touching install_dir. */
    if (!collect_stage_items(src_dir, dst_dir, "", skip_root_file, items, &count, err, err_size))
    {
        free(items);
        return 0;
    }
    if (count == 0)
    {
        set_err(err, err_size, "Staged update directory has no installable files.");
        free(items);
        return 0;
    }

    /* Phase 2: Probe write locks on all core KPX binaries and every staged target before moving any file. */
    if (!probe_update_targets_unlocked(dst_dir, err, err_size))
    {
        free(items);
        return 0;
    }
    for (i = 0; i < count; i++)
    {
        DWORD lock_err = ERROR_SUCCESS;
        DWORD attr = GetFileAttributesA(items[i].dst_path);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) &&
            !(attr & FILE_ATTRIBUTE_READONLY))
        {
            if (!probe_target_write_access(items[i].dst_path, &lock_err))
            {
                if (lock_err == ERROR_ACCESS_DENIED)
                    set_err(err, err_size, "Cannot write to %s (access denied). Check folder permissions or Controlled Folder Access.", items[i].rel_path);
                else if (lock_err == ERROR_SHARING_VIOLATION)
                    set_err(err, err_size, "Please close Kingpin before updating (%s is in use).", items[i].rel_path);
                else
                    set_err(err, err_size, "Cannot access %s (%lu).", items[i].rel_path, lock_err);
                free(items);
                return 0;
            }
        }
    }

    /* Phase 3: Back up each overwritten target to <target>.upd.bak and atomically replace via .new. */
    ensure_dir_tree(dst_dir);
    for (i = 0; i < count; i++)
    {
        char tmp_item[KPX_UPD_PATH_MAX];
        char *slash;
        DWORD attr;
        DWORD move_err = ERROR_SUCCESS;

        slash = strrchr(items[i].dst_path, '\\');
        if (slash)
        {
            *slash = 0;
            ensure_dir_tree(items[i].dst_path);
            *slash = '\\';
        }

        _snprintf(tmp_item, sizeof(tmp_item), "%s.new", items[i].dst_path);
        tmp_item[sizeof(tmp_item) - 1] = 0;
        if (!CopyFileA(items[i].src_path, tmp_item, FALSE))
        {
            set_err(err, err_size, "Failed to stage %s (%lu).", items[i].rel_path, GetLastError());
            goto rollback;
        }

        attr = GetFileAttributesA(items[i].dst_path);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            items[i].existed = 1;
            if (attr & FILE_ATTRIBUTE_READONLY)
            {
                items[i].had_readonly = 1;
                SetFileAttributesA(items[i].dst_path, attr & ~FILE_ATTRIBUTE_READONLY);
            }
            SetFileAttributesA(items[i].bak_path, FILE_ATTRIBUTE_NORMAL);
            DeleteFileA(items[i].bak_path);
            if (!CopyFileA(items[i].dst_path, items[i].bak_path, FALSE))
            {
                DeleteFileA(tmp_item);
                if (items[i].had_readonly)
                    SetFileAttributesA(items[i].dst_path, attr);
                set_err(err, err_size, "Failed to back up %s before replacing (%lu).", items[i].rel_path, GetLastError());
                goto rollback;
            }
            items[i].backed_up = 1;
        }

        if (!move_file_with_retry(tmp_item, items[i].dst_path, &move_err))
        {
            DeleteFileA(tmp_item);
            if (items[i].backed_up)
            {
                SetFileAttributesA(items[i].bak_path, FILE_ATTRIBUTE_NORMAL);
                DeleteFileA(items[i].bak_path);
                items[i].backed_up = 0;
            }
            if (items[i].had_readonly)
                SetFileAttributesA(items[i].dst_path, attr);
            if (move_err == ERROR_ACCESS_DENIED)
                set_err(err, err_size, "Permission denied replacing %s (%lu). Check folder permissions or Controlled Folder Access.", items[i].rel_path, move_err);
            else if (move_err == ERROR_SHARING_VIOLATION)
                set_err(err, err_size, "Could not replace %s (%lu): file in use. Check Task Manager (Details) or antivirus scan.", items[i].rel_path, move_err);
            else
                set_err(err, err_size, "Could not replace %s (%lu).", items[i].rel_path, move_err);
            goto rollback;
        }

        items[i].installed = 1;
    }

    /* Phase 4: Full success - delete all .upd.bak backups. */
    for (j = 0; j < count; j++)
    {
        if (items[j].backed_up)
        {
            SetFileAttributesA(items[j].bak_path, FILE_ATTRIBUTE_NORMAL);
            DeleteFileA(items[j].bak_path);
        }
    }
    free(items);
    return 1;

rollback:
    for (j = i - 1; j >= 0; j--)
    {
        if (!items[j].installed)
            continue;
        if (items[j].existed && items[j].backed_up)
        {
            DWORD rerr = ERROR_SUCCESS;
            SetFileAttributesA(items[j].dst_path, FILE_ATTRIBUTE_NORMAL);
            if (move_file_with_retry(items[j].bak_path, items[j].dst_path, &rerr) && items[j].had_readonly)
            {
                DWORD cur = GetFileAttributesA(items[j].dst_path);
                if (cur != INVALID_FILE_ATTRIBUTES)
                    SetFileAttributesA(items[j].dst_path, cur | FILE_ATTRIBUTE_READONLY);
            }
        }
        else if (!items[j].existed)
        {
            SetFileAttributesA(items[j].dst_path, FILE_ATTRIBUTE_NORMAL);
            DeleteFileA(items[j].dst_path);
        }
    }
    free(items);
    return 0;
}

static int apply_staged_zip_internal (const char *zip_path, const char *expected_sha256,
                                      const char *stage_dir, const char *install_dir,
                                      const char *current_launcher_exe,
                                      kpx_progress_fn cb, void *ctx, char *err, int err_size)
{
    char payload_root[KPX_UPD_PATH_MAX], probe_exe[KPX_UPD_PATH_MAX], probe_dll[KPX_UPD_PATH_MAX];
    char sha_got[65];
    const char *launcher_base = NULL;

    if (cb)
        cb(1, 1, "Verifying SHA-256", ctx);
    if (!KPX_Sha256FileHex(zip_path, sha_got, err, err_size))
        return 0;
    if (!expected_sha256 || strlen(expected_sha256) != 64 || _stricmp(sha_got, expected_sha256) != 0)
    {
        set_err(err, err_size, "Download verification failed (SHA-256 mismatch).");
        return 0;
    }

    if (cb)
        cb(1, 1, "Extracting update", ctx);
    if (!extract_zip_archive(zip_path, stage_dir, err, err_size))
        return 0;

    lstrcpynA(payload_root, stage_dir, sizeof(payload_root));
    _snprintf(probe_exe, sizeof(probe_exe), "%s\\kingpin_kpx.exe", payload_root);
    probe_exe[sizeof(probe_exe) - 1] = 0;
    _snprintf(probe_dll, sizeof(probe_dll), "%s\\ref_kpx.dll", payload_root);
    probe_dll[sizeof(probe_dll) - 1] = 0;
    if (!file_exists(probe_exe) || !file_exists(probe_dll))
    {
        set_err(err, err_size, "Update archive is missing kingpin_kpx.exe or ref_kpx.dll.");
        return 0;
    }

    if (current_launcher_exe && current_launcher_exe[0])
    {
        const char *slash = strrchr(current_launcher_exe, '\\');
        launcher_base = slash ? (slash + 1) : current_launcher_exe;
    }

    if (cb)
        cb(1, 1, "Installing files", ctx);
    if (!stage_tree_to_install(payload_root, install_dir, launcher_base, err, err_size))
        return 0;

    if (current_launcher_exe && current_launcher_exe[0])
    {
        char staged_launcher[KPX_UPD_PATH_MAX], old_exe[KPX_UPD_PATH_MAX];
        char staged_sha[65], cur_sha[65], sha_err[128];
        int already_current = 0;

        _snprintf(staged_launcher, sizeof(staged_launcher), "%s\\%s", payload_root, launcher_base);
        staged_launcher[sizeof(staged_launcher) - 1] = 0;
        if (!file_exists(staged_launcher))
        {
            _snprintf(staged_launcher, sizeof(staged_launcher), "%s\\kpx_launcher.exe", payload_root);
            staged_launcher[sizeof(staged_launcher) - 1] = 0;
        }
        if (file_exists(staged_launcher))
        {
            if (file_exists(current_launcher_exe) &&
                KPX_Sha256FileHex(staged_launcher, staged_sha, sha_err, sizeof(sha_err)) &&
                KPX_Sha256FileHex(current_launcher_exe, cur_sha, sha_err, sizeof(sha_err)) &&
                _stricmp(staged_sha, cur_sha) == 0)
            {
                already_current = 1;
            }
            if (!already_current)
            {
                int attempt, slot;
                int moved = 0;
                DWORD move_err = ERROR_SUCCESS;
                unsigned long pid = (unsigned long)GetCurrentProcessId();

                _snprintf(old_exe, sizeof(old_exe), "%s.old", current_launcher_exe);
                old_exe[sizeof(old_exe) - 1] = 0;
                DeleteFileA(old_exe);
                for (attempt = 0; attempt < 5; attempt++)
                {
                    if (MoveFileExA(current_launcher_exe, old_exe, MOVEFILE_REPLACE_EXISTING))
                    {
                        moved = 1;
                        break;
                    }
                    move_err = GetLastError();
                    if (move_err != ERROR_SHARING_VIOLATION && move_err != ERROR_ACCESS_DENIED)
                        break;
                    if (file_exists(old_exe))
                        break;
                    if (attempt < 4)
                        Sleep(120);
                }
                if (!moved && (move_err == ERROR_ACCESS_DENIED || move_err == ERROR_SHARING_VIOLATION))
                {
                    for (slot = 0; slot < 8 && !moved; slot++)
                    {
                        if (slot == 0)
                            _snprintf(old_exe, sizeof(old_exe), "%s.old.%lu", current_launcher_exe, pid);
                        else
                            _snprintf(old_exe, sizeof(old_exe), "%s.old.%lu.%d", current_launcher_exe, pid, slot);
                        old_exe[sizeof(old_exe) - 1] = 0;
                        DeleteFileA(old_exe);
                        if (MoveFileExA(current_launcher_exe, old_exe, MOVEFILE_REPLACE_EXISTING))
                        {
                            moved = 1;
                            break;
                        }
                        move_err = GetLastError();
                    }
                }
                if (!moved)
                {
                    set_err(err, err_size, "Could not rename running launcher for update (%lu).", move_err);
                    return 0;
                }
                if (!CopyFileA(staged_launcher, current_launcher_exe, FALSE))
                {
                    MoveFileExA(old_exe, current_launcher_exe, MOVEFILE_REPLACE_EXISTING);
                    set_err(err, err_size, "Could not install updated launcher (%lu).", GetLastError());
                    return 0;
                }
            }
        }
    }

    return 1;
}

int KPX_ApplyUpdateZipFile (const char *zip_path, const char *expected_sha256,
                            const char *install_dir, const char *current_launcher_exe,
                            kpx_progress_fn cb, void *ctx, char *err, int err_size)
{
    char tmp_base[KPX_UPD_PATH_MAX], work_dir[KPX_UPD_PATH_MAX], stage_dir[KPX_UPD_PATH_MAX];
    int ok = 0;

    if (!zip_path || !zip_path[0] || !install_dir || !install_dir[0])
    {
        set_err(err, err_size, "Invalid update arguments.");
        return 0;
    }
    if (!probe_update_targets_unlocked(install_dir, err, err_size))
        return 0;
    if (!GetTempPathA(sizeof(tmp_base), tmp_base))
    {
        set_err(err, err_size, "Could not locate temporary folder.");
        return 0;
    }
    _snprintf(work_dir, sizeof(work_dir), "%skpx_update_%lu_%lu",
              tmp_base, (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    work_dir[sizeof(work_dir) - 1] = 0;
    ensure_dir_tree(work_dir);

    _snprintf(stage_dir, sizeof(stage_dir), "%s\\stage", work_dir);
    stage_dir[sizeof(stage_dir) - 1] = 0;

    ok = apply_staged_zip_internal(zip_path, expected_sha256, stage_dir, install_dir,
                                   current_launcher_exe, cb, ctx, err, err_size);

    if (dir_exists(work_dir))
        delete_tree(work_dir);
    return ok;
}

int KPX_ApplyUpdateZip (const kpx_manifest_t *m, const char *install_dir, const char *current_launcher_exe,
                        kpx_progress_fn cb, void *ctx, char *err, int err_size)
{
    char tmp_base[KPX_UPD_PATH_MAX], work_dir[KPX_UPD_PATH_MAX], zip_path[KPX_UPD_PATH_MAX], stage_dir[KPX_UPD_PATH_MAX];
    int ok = 0;

    if (!m || !install_dir || !install_dir[0])
    {
        set_err(err, err_size, "Invalid update target directory.");
        return 0;
    }
    if (!KPX_IsValidUpdateUrl(m->package_url, err, err_size))
        return 0;

    if (!probe_update_targets_unlocked(install_dir, err, err_size))
        return 0;

    if (!GetTempPathA(sizeof(tmp_base), tmp_base))
    {
        set_err(err, err_size, "Could not locate temporary folder.");
        return 0;
    }
    _snprintf(work_dir, sizeof(work_dir), "%skpx_update_%lu_%lu",
              tmp_base, (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    work_dir[sizeof(work_dir) - 1] = 0;
    ensure_dir_tree(work_dir);

    _snprintf(zip_path, sizeof(zip_path), "%s\\update.zip", work_dir);
    zip_path[sizeof(zip_path) - 1] = 0;
    _snprintf(stage_dir, sizeof(stage_dir), "%s\\stage", work_dir);
    stage_dir[sizeof(stage_dir) - 1] = 0;

    if (!KPX_HttpDownloadToFile(m->package_url, zip_path, cb, ctx, err, err_size))
        goto cleanup;

    ok = apply_staged_zip_internal(zip_path, m->package_sha256, stage_dir, install_dir,
                                   current_launcher_exe, cb, ctx, err, err_size);

cleanup:
    if (dir_exists(work_dir))
        delete_tree(work_dir);
    return ok;
}

void KPX_CleanupOldLauncher (const char *current_launcher_exe)
{
    char dir[KPX_UPD_PATH_MAX], pattern[KPX_UPD_PATH_MAX], item[KPX_UPD_PATH_MAX];
    const char *slash, *base;
    size_t base_len;
    int pass;

    if (!current_launcher_exe || !current_launcher_exe[0])
        return;

    slash = strrchr(current_launcher_exe, '\\');
    if (slash)
    {
        size_t dlen = (size_t)(slash - current_launcher_exe);
        if (dlen >= sizeof(dir))
            return;
        memcpy(dir, current_launcher_exe, dlen);
        dir[dlen] = 0;
        base = slash + 1;
    }
    else
    {
        dir[0] = 0;
        base = current_launcher_exe;
    }
    base_len = strlen(base);

    _snprintf(pattern, sizeof(pattern), "%s.old*", current_launcher_exe);
    pattern[sizeof(pattern) - 1] = 0;

    for (pass = 0; pass < 5; pass++)
    {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        int any_locked = 0;

        if (h == INVALID_HANDLE_VALUE)
            return;
        do
        {
            const char *suf;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            if (_strnicmp(fd.cFileName, base, base_len) != 0)
                continue;
            suf = fd.cFileName + base_len;
            if (_stricmp(suf, ".old") != 0 && _strnicmp(suf, ".old.", 5) != 0)
                continue;

            if (dir[0])
                _snprintf(item, sizeof(item), "%s\\%s", dir, fd.cFileName);
            else
                lstrcpynA(item, fd.cFileName, sizeof(item));
            item[sizeof(item) - 1] = 0;

            if (!DeleteFileA(item))
            {
                DWORD err = GetLastError();
                if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION)
                    any_locked = 1;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);

        if (!any_locked)
            return;
        if (pass < 4)
            Sleep(60);
    }
}
