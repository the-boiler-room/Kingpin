/*
 * kp_svopts.c: Client-side remote KPX server-option override registry.
 *
 * Resolution rules for KP_OptGetFloat(cvar, stock_default):
 *   1. Offline / main menu / hosting (not connected to a remote server):
 *        returns local cvar float value (or stock_default if unset).
 *   2. Connected to a remote server:
 *        a) For KP_SYNC_SERVER_OPT features (all KPX-only synced server options):
 *           - If kp_client_kpx_opts is explicitly "0" (Vanilla or Patched preset):
 *               ALWAYS returns stock_default (never enables KPX options in Vanilla/Patched).
 *           - If the server is a remote KPX server and sent an override for cvar:
 *               Defers to the server setting, EXCEPT if this is a Full-KPX toggleable
 *               feature that the user has explicitly turned OFF locally (local == stock_default)
 *               while the server has it ON (remote != stock_default), in which case
 *               stock_default is returned (never force a KPX feature back ON for a user
 *               who turned it OFF).
 *           - Otherwise (vanilla server or key not sent):
 *               returns stock_default.
 *        b) For KP_SYNC_CLIENT features:
 *           - Always obeys local cvar value (or stock_default if unset).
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

static int kp_opt_user_opted_out (const kp_feature_t *f, const char *cvar, float stock_default, float rem_val, float *out_off_val)
{
    char loc_buf[64];

    if (!f || (f->preset_on_mask & (1u << KP_PRESET_EXT_FULL)) == 0u)
        return 0;
    if (!kp_opt_read_local_cvar(cvar, loc_buf, sizeof(loc_buf)))
        return 0;
    {
        float loc_val = (float)atof(loc_buf);
        float off_val = (f->val_off && f->val_off[0]) ? (float)atof(f->val_off) : stock_default;
        int has_distinct_off = (f->kind != KP_FEAT_FLOAT)
            || (f->val_default && f->val_default[0] && kp_opt_stricmp(f->val_off ? f->val_off : "0", f->val_default) != 0);
        if (has_distinct_off && loc_val == off_val && rem_val != off_val)
        {
            if (out_off_val)
                *out_off_val = off_val;
            return 1;
        }
    }
    return 0;
}

float KP_OptGetFloat (const char *cvar, float stock_default)
{
    char buf[64], loc_buf[64];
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

    idx = KP_FeatureFind(cvar);
    f = (idx >= 0) ? KP_FeatureGet(idx) : NULL;

    /* Connected to a remote server */
    if (f && f->sync == KP_SYNC_SERVER_OPT)
    {
        /* Vanilla / Patched presets (kp_client_kpx_opts=0) never enable KPX server options */
        if (kp_opt_read_local_cvar("kp_client_kpx_opts", loc_buf, sizeof(loc_buf)) && atof(loc_buf) == 0.0)
            return stock_default;

        if (g_remote_kpx && KP_OptGetRemote(cvar, buf, sizeof(buf)))
        {
            float rem_val = (float)atof(buf);
            float off_val = stock_default;
            /* Defer to server, BUT if the user explicitly turned a Full-KPX feature OFF
             * locally, never force it back ON when the server has it ON. */
            if (kp_opt_user_opted_out(f, cvar, stock_default, rem_val, &off_val))
                return off_val;
            return rem_val;
        }
        return stock_default;
    }

    if (g_remote_kpx && KP_OptGetRemote(cvar, buf, sizeof(buf)))
    {
        float rem_val;
        float off_val = stock_default;
        if (kp_opt_read_local_cvar("kp_client_kpx_opts", loc_buf, sizeof(loc_buf)) && atof(loc_buf) == 0.0)
            return stock_default;
        rem_val = (float)atof(buf);
        if (kp_opt_user_opted_out(f, cvar, stock_default, rem_val, &off_val))
            return off_val;
        return rem_val;
    }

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
