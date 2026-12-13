/*
 * kp_svopts.c: Client-side remote KPX server-option override registry.
 *
 * Resolution rules for KP_OptGetFloat(cvar, stock_default):
 *   1. Offline / main menu / hosting (not connected to a remote server):
 *        returns local cvar float value (or stock_default if unset).
 *   2. Connected to a remote KPX server:
 *        if the server sent an override for cvar, returns that float value.
 *        otherwise falls through to rule 3.
 *   3. Connected to a remote server (non-KPX or key not sent):
 *        if feature is KP_SYNC_SERVER_OPT -> returns stock_default.
 *        otherwise (KP_SYNC_CLIENT)       -> returns local cvar value (or stock_default).
 */
#include "kp_svopts.h"
#include "kp_features.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#ifndef KP_SVOPTS_STANDALONE
#include "qcommon.h"
extern int CL_IsRemoteConnected (void);
#endif

#define KP_MAX_REMOTE_OPTS  128

typedef struct {
    char    key[64];
    char    val[64];
} kp_remote_opt_t;

static kp_remote_opt_t          g_remote_opts[KP_MAX_REMOTE_OPTS];
static int                      g_num_remote_opts = 0;
static int                      g_remote_kpx = 0;

static kp_opt_serverstate_fn    g_hook_server_state = NULL;
static kp_opt_localcvar_fn      g_hook_local_cvar = NULL;

static int kp_opt_stricmp (const char *a, const char *b)
{
    unsigned char ca, cb;

    if (!a || !b)
        return a == b ? 0 : (a ? 1 : -1);
    while (*a || *b)
    {
        ca = (unsigned char)tolower((unsigned char)*a);
        cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb)
            return (int)ca - (int)cb;
        a++;
        b++;
    }
    return 0;
}

static void kp_opt_copy (char *dst, int dst_size, const char *src)
{
    size_t len;

    if (!dst || dst_size <= 0)
        return;
    if (!src)
    {
        dst[0] = 0;
        return;
    }
    len = strlen(src);
    if ((int)len >= dst_size)
        len = (size_t)(dst_size - 1);
    memcpy(dst, src, len);
    dst[len] = 0;
}

static int kp_opt_is_local_or_offline (void)
{
    if (g_hook_server_state)
        return g_hook_server_state() != 0 ? 1 : 0;
#ifndef KP_SVOPTS_STANDALONE
    return CL_IsRemoteConnected() ? 0 : 1;
#else
    return 1;
#endif
}

static int kp_opt_read_local_cvar (const char *cvar, char *out, int out_size)
{
    if (!cvar || !cvar[0])
        return 0;
    if (g_hook_local_cvar)
        return g_hook_local_cvar(cvar, out, out_size);
#ifndef KP_SVOPTS_STANDALONE
    {
        cvar_t *v = Cvar_FindVar((char *)cvar);
        if (!v || !v->string)
            return 0;
        if (out && out_size > 0)
            kp_opt_copy(out, out_size, v->string);
        return 1;
    }
#else
    return 0;
#endif
}

void KP_OptSetHooks (kp_opt_serverstate_fn server_state_fn, kp_opt_localcvar_fn local_cvar_fn)
{
    g_hook_server_state = server_state_fn;
    g_hook_local_cvar = local_cvar_fn;
}

void KP_OptReset (void)
{
    g_num_remote_opts = 0;
    g_remote_kpx = 0;
    memset(g_remote_opts, 0, sizeof(g_remote_opts));
}

static void kp_opt_set_remote (const char *key, const char *val)
{
    int i;

    if (!key || !key[0] || !val)
        return;
    for (i = 0; i < g_num_remote_opts; i++)
    {
        if (kp_opt_stricmp(g_remote_opts[i].key, key) == 0)
        {
            kp_opt_copy(g_remote_opts[i].val, sizeof(g_remote_opts[i].val), val);
            return;
        }
    }
    if (g_num_remote_opts < KP_MAX_REMOTE_OPTS)
    {
        kp_opt_copy(g_remote_opts[g_num_remote_opts].key, sizeof(g_remote_opts[0].key), key);
        kp_opt_copy(g_remote_opts[g_num_remote_opts].val, sizeof(g_remote_opts[0].val), val);
        g_num_remote_opts++;
    }
}

void KP_OptApplyLine (const char *payload)
{
    const char *p;

    if (!payload)
        return;
    g_remote_kpx = 1;

    p = payload;
    while (*p)
    {
        char key[64], val[64];
        int ki = 0, vi = 0;

        while (*p == ' ' || *p == '\t' || *p == ';' || *p == '\r' || *p == '\n')
            p++;
        if (!*p)
            break;

        while (*p && *p != '=' && *p != ';' && *p != '\r' && *p != '\n')
        {
            if (ki < (int)sizeof(key) - 1 && *p != ' ' && *p != '\t')
                key[ki++] = *p;
            p++;
        }
        key[ki] = 0;

        if (*p == '=')
        {
            p++;
            while (*p && *p != ';' && *p != '\r' && *p != '\n')
            {
                if (vi < (int)sizeof(val) - 1 && *p != ' ' && *p != '\t')
                    val[vi++] = *p;
                p++;
            }
            val[vi] = 0;
            if (key[0])
                kp_opt_set_remote(key, val);
        }
        else
        {
            while (*p && *p != ';' && *p != '\r' && *p != '\n')
                p++;
        }
        if (*p == ';')
            p++;
    }
}

void KP_OptMarkSynced (void)
{
    g_remote_kpx = 1;
}

int KP_OptIsRemoteKPX (void)
{
    if (kp_opt_is_local_or_offline())
        return 0;
    return g_remote_kpx ? 1 : 0;
}

int KP_OptGetRemote (const char *cvar, char *out, int out_size)
{
    int i;

    if (!cvar || !cvar[0] || kp_opt_is_local_or_offline() || !g_remote_kpx)
        return 0;
    for (i = 0; i < g_num_remote_opts; i++)
    {
        if (kp_opt_stricmp(g_remote_opts[i].key, cvar) == 0)
        {
            if (out && out_size > 0)
                kp_opt_copy(out, out_size, g_remote_opts[i].val);
            return 1;
        }
    }
    return 0;
}

float KP_OptGetFloat (const char *cvar, float stock_default)
{
    char buf[64];
    int idx;
    const kp_feature_t *f;

    if (!cvar || !cvar[0])
        return stock_default;

    if (kp_opt_is_local_or_offline())
    {
        if (kp_opt_read_local_cvar(cvar, buf, sizeof(buf)))
            return (float)atof(buf);
        return stock_default;
    }

    /* Connected to a remote server */
    if (g_remote_kpx && KP_OptGetRemote(cvar, buf, sizeof(buf)))
        return (float)atof(buf);

    idx = KP_FeatureFind(cvar);
    f = (idx >= 0) ? KP_FeatureGet(idx) : NULL;
    if (f && f->sync == KP_SYNC_SERVER_OPT)
        return stock_default;

    /* Client-only feature: always obey local setting even on vanilla servers */
    if (kp_opt_read_local_cvar(cvar, buf, sizeof(buf)))
        return (float)atof(buf);
    return stock_default;
}

int KP_OptEnabled (const char *cvar)
{
    int idx;
    const kp_feature_t *f;
    float stock_default = 0.0f;

    if (!cvar || !cvar[0])
        return 0;

    idx = KP_FeatureFind(cvar);
    f = (idx >= 0) ? KP_FeatureGet(idx) : NULL;
    if (f && f->val_off)
        stock_default = (float)atof(f->val_off);

    return (KP_OptGetFloat(cvar, stock_default) != 0.0f) ? 1 : 0;
}
