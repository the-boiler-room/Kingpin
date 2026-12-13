/*
 * kpx_version.c: Shared KPX semver parser, comparator, and bounded kpx_minversion gate.
 */
#include "kpx_version.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static int parse_part (const char **pp, int *out_val)
{
    const char *p = *pp;
    int val = 0, digits = 0;

    while (*p && isdigit((unsigned char)*p))
    {
        if (val > 9999)
            return 0;
        val = val * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (digits == 0 || val > 9999)
        return 0;
    *pp = p;
    *out_val = val;
    return 1;
}

int KPX_ParseSemVer (const char *s, int *out_maj, int *out_min, int *out_pat)
{
    const char *p;
    int maj = 0, min = 0, pat = 0;

    if (!s)
        return 0;
    p = s;
    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p == 'v' || *p == 'V')
        p++;

    if (!parse_part(&p, &maj))
        return 0;
    if (*p != '.')
        return 0;
    p++;
    if (!parse_part(&p, &min))
        return 0;
    if (*p == '.')
    {
        p++;
        if (!parse_part(&p, &pat))
            return 0;
    }

    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p != '\0' && *p != '-' && *p != '+')
        return 0;

    if (out_maj) *out_maj = maj;
    if (out_min) *out_min = min;
    if (out_pat) *out_pat = pat;
    return 1;
}

int KPX_CompareSemVer (const char *a, const char *b)
{
    int a0, a1, a2, b0, b1, b2;

    if (!KPX_ParseSemVer(a, &a0, &a1, &a2) || !KPX_ParseSemVer(b, &b0, &b1, &b2))
        return 0;
    if (a0 != b0) return (a0 < b0) ? -1 : 1;
    if (a1 != b1) return (a1 < b1) ? -1 : 1;
    if (a2 != b2) return (a2 < b2) ? -1 : 1;
    return 0;
}

int KPX_CheckMinVersion (const char *current_ver, const char *server_min_ver, const char *latest_published_ver)
{
    int cur_maj, cur_min, cur_pat;
    int req_maj, req_min, req_pat;

    if (!server_min_ver || !server_min_ver[0])
        return 0;
    if (!KPX_ParseSemVer(server_min_ver, &req_maj, &req_min, &req_pat))
        return 0;
    if (!KPX_ParseSemVer(current_ver, &cur_maj, &cur_min, &cur_pat))
        return 0;

    if (latest_published_ver && KPX_ParseSemVer(latest_published_ver, NULL, NULL, NULL))
    {
        /* Anti-ban guard: ignore server values exceeding the highest actually published KPX release. */
        if (KPX_CompareSemVer(server_min_ver, latest_published_ver) > 0)
            return 0;
        /* Anyone already running the latest published release can never be locked out. */
        if (KPX_CompareSemVer(current_ver, latest_published_ver) >= 0)
            return 0;
    }
    else
    {
        /* Offline guard when no release manifest has been seen yet: reject absurd major jumps. */
        if (req_maj > cur_maj + 1 || req_maj >= 10)
            return 0;
    }

    return (KPX_CompareSemVer(current_ver, server_min_ver) < 0) ? 1 : 0;
}

typedef struct {
    char key[64];
    char cmd[256];
} kpx_cfg_bind_t;

static int kpx_ascii_stricmp (const char *a, const char *b)
{
    unsigned char ca, cb;
    while (*a || *b)
    {
        ca = (unsigned char)tolower((unsigned char)*a);
        cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb)
            return (ca < cb) ? -1 : 1;
        a++;
        b++;
    }
    return 0;
}

static char *read_cfg_file (const char *path, long *out_len)
{
    FILE *f;
    long sz;
    char *buf;
    size_t nr;

    if (out_len)
        *out_len = 0;
    f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    if (sz <= 64 || sz > 524288)
    {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return NULL;
    }
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf)
    {
        fclose(f);
        return NULL;
    }
    nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if ((long)nr != sz)
    {
        free(buf);
        return NULL;
    }
    buf[sz] = '\0';
    if (out_len)
        *out_len = sz;
    return buf;
}

static int parse_bind_line (const char *line, size_t line_len, char *key, size_t key_cap, char *cmd, size_t cmd_cap)
{
    const char *p = line;
    const char *end = line + line_len;
    size_t klen = 0, clen = 0;

    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if ((size_t)(end - p) < 5)
        return 0;
    if ((tolower((unsigned char)p[0]) != 'b') ||
        (tolower((unsigned char)p[1]) != 'i') ||
        (tolower((unsigned char)p[2]) != 'n') ||
        (tolower((unsigned char)p[3]) != 'd') ||
        (p[4] != ' ' && p[4] != '\t'))
        return 0;
    p += 5;

    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if (p >= end)
        return 0;

    if (*p == '"')
    {
        p++;
        while (p < end && *p != '"' && *p != '\r' && *p != '\n')
        {
            if (klen + 1 < key_cap)
                key[klen++] = *p;
            p++;
        }
        if (p < end && *p == '"')
            p++;
    }
    else
    {
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        {
            if (klen + 1 < key_cap)
                key[klen++] = *p;
            p++;
        }
    }
    key[klen] = '\0';
    if (klen == 0)
        return 0;

    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if (p >= end || *p == '\r' || *p == '\n')
        return 0;

    if (*p == '"')
    {
        p++;
        while (p < end && *p != '"' && *p != '\r' && *p != '\n')
        {
            if (clen + 1 < cmd_cap)
                cmd[clen++] = *p;
            p++;
        }
    }
    else
    {
        const char *stop = p;
        while (stop < end && *stop != '\r' && *stop != '\n')
            stop++;
        while (stop > p && (stop[-1] == ' ' || stop[-1] == '\t'))
            stop--;
        while (p < stop)
        {
            if (clen + 1 < cmd_cap)
                cmd[clen++] = *p;
            p++;
        }
    }
    while (clen > 0 && (cmd[clen - 1] == ' ' || cmd[clen - 1] == '\t'))
        clen--;
    cmd[clen] = '\0';
    return 1;
}

static int crash_cmd_bit (const char *cmd)
{
    if (kpx_ascii_stricmp(cmd, "use automatic") == 0)  return 0x01;
    if (kpx_ascii_stricmp(cmd, "use rifle") == 0)      return 0x02;
    if (kpx_ascii_stricmp(cmd, "use projectile") == 0) return 0x04;
    if (kpx_ascii_stricmp(cmd, "use sniper") == 0)     return 0x08;
    if (kpx_ascii_stricmp(cmd, "use mk98") == 0)       return 0x10;
    return 0;
}

static int count_crash_signature_cmds (const char *buf)
{
    const char *p = buf;
    int mask = 0, count = 0, bit;

    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p + 1) : strlen(p);
        char key[64], cmd[256];
        if (parse_bind_line(p, len, key, sizeof(key), cmd, sizeof(cmd)))
            mask |= crash_cmd_bit(cmd);
        p += len;
    }
    for (bit = 0; bit < 5; bit++)
    {
        if (mask & (1 << bit))
            count++;
    }
    return count;
}

static int is_crash_leaked_bind (const char *key, const char *cmd)
{
    if (crash_cmd_bit(cmd) != 0)
        return 1;
    if (kpx_ascii_stricmp(cmd, "drop molotov;wait;drop grenade") == 0 ||
        kpx_ascii_stricmp(cmd, "radio") == 0 ||
        kpx_ascii_stricmp(cmd, "radiomenu") == 0)
        return 1;
    if (kpx_ascii_stricmp(cmd, "use defuse;wait;use bomb") == 0 &&
        (kpx_ascii_stricmp(key, "0") == 0 || kpx_ascii_stricmp(key, "9") == 0))
        return 1;
    if (kpx_ascii_stricmp(cmd, "scope") == 0 && kpx_ascii_stricmp(key, "z") == 0)
        return 1;
    return 0;
}

static const char *stock_default_for_key (const char *key)
{
    if (kpx_ascii_stricmp(key, "4") == 0)  return "use tommygun";
    if (kpx_ascii_stricmp(key, "5") == 0)  return "use heavy machinegun";
    if (kpx_ascii_stricmp(key, "6") == 0)  return "use grenade launcher";
    if (kpx_ascii_stricmp(key, "7") == 0)  return "use bazooka";
    if (kpx_ascii_stricmp(key, "8") == 0)  return "use flamethrower";
    if (kpx_ascii_stricmp(key, "z") == 0)  return "weapprev";
    if (kpx_ascii_stricmp(key, "F2") == 0) return "menu_savegame";
    if (kpx_ascii_stricmp(key, "F3") == 0) return "menu_loadgame";
    return NULL;
}

static int parse_clean_ref_file (const char *path, kpx_cfg_bind_t *binds, int max_binds, int *out_count)
{
    char *buf;
    const char *p;
    int count = 0;

    *out_count = 0;
    buf = read_cfg_file(path, NULL);
    if (!buf)
        return 0;
    if (count_crash_signature_cmds(buf) >= 2)
    {
        free(buf);
        return 0;
    }

    p = buf;
    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p + 1) : strlen(p);
        char key[64], cmd[256];
        if (parse_bind_line(p, len, key, sizeof(key), cmd, sizeof(cmd)) && cmd[0] != '\0')
        {
            int i, found = 0;
            for (i = 0; i < count; i++)
            {
                if (kpx_ascii_stricmp(binds[i].key, key) == 0)
                {
                    snprintf(binds[i].cmd, sizeof(binds[i].cmd), "%s", cmd);
                    found = 1;
                    break;
                }
            }
            if (!found && count < max_binds)
            {
                snprintf(binds[count].key, sizeof(binds[count].key), "%s", key);
                snprintf(binds[count].cmd, sizeof(binds[count].cmd), "%s", cmd);
                count++;
            }
        }
        p += len;
    }

    free(buf);
    *out_count = count;
    return 1;
}

static const char *find_ref_bind (const kpx_cfg_bind_t *binds, int count, const char *key)
{
    int i;
    for (i = 0; i < count; i++)
    {
        if (kpx_ascii_stricmp(binds[i].key, key) == 0)
            return binds[i].cmd;
    }
    return NULL;
}

int KPX_HealPollutedMainKpxConfig (const char *gamedir)
{
    char cfg_path[512], stock_path[512], bak_path[512], tmp_path[512];
    char *buf;
    long orig_sz = 0;
    kpx_cfg_bind_t *refs = NULL;
    int ref_count = 0;
    FILE *out;
    const char *p;
    int write_ok = 1;
    int use_crlf;

    if (!gamedir || !gamedir[0])
        return 0;

    snprintf(cfg_path, sizeof(cfg_path), "%s/kpx_config.cfg", gamedir);
    buf = read_cfg_file(cfg_path, &orig_sz);
    if (!buf)
        return 0;

    if (count_crash_signature_cmds(buf) < 2)
    {
        free(buf);
        return 0;
    }

    refs = (kpx_cfg_bind_t *)calloc(256, sizeof(*refs));
    if (!refs)
    {
        free(buf);
        return 0;
    }

    snprintf(stock_path, sizeof(stock_path), "%s/config.cfg", gamedir);
    if (!parse_clean_ref_file(stock_path, refs, 256, &ref_count))
    {
        snprintf(bak_path, sizeof(bak_path), "%s/kpx_config.cfg.bak", gamedir);
        parse_clean_ref_file(bak_path, refs, 256, &ref_count);
    }

    snprintf(tmp_path, sizeof(tmp_path), "%s/kpx_config.cfg.heal.tmp", gamedir);
    out = fopen(tmp_path, "wb");
    if (!out)
    {
        free(refs);
        free(buf);
        return 0;
    }

    use_crlf = (strstr(buf, "\r\n") != NULL);
    p = buf;
    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p + 1) : strlen(p);
        char key[64], cmd[256];

        if (parse_bind_line(p, len, key, sizeof(key), cmd, sizeof(cmd)) &&
            is_crash_leaked_bind(key, cmd))
        {
            const char *clean = find_ref_bind(refs, ref_count, key);
            if (!clean || !clean[0])
                clean = stock_default_for_key(key);
            if (clean && clean[0])
            {
                if (fprintf(out, "bind %s \"%s\"%s", key, clean, use_crlf ? "\r\n" : "\n") < 0)
                {
                    write_ok = 0;
                    break;
                }
            }
        }
        else
        {
            if (fwrite(p, 1, len, out) != len)
            {
                write_ok = 0;
                break;
            }
        }
        p += len;
    }

    if (ferror(out))
        write_ok = 0;
    if (fclose(out) != 0)
        write_ok = 0;
    free(refs);
    free(buf);

    if (!write_ok)
    {
        remove(tmp_path);
        return 0;
    }

#ifdef _WIN32
    if (!MoveFileExA(tmp_path, cfg_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        remove(tmp_path);
        return 0;
    }
#else
    remove(cfg_path);
    if (rename(tmp_path, cfg_path) != 0)
    {
        remove(tmp_path);
        return 0;
    }
#endif
    return 1;
}
