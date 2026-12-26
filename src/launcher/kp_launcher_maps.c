/*
 * kp_launcher_maps.c: Cross-platform map discovery, catalog metadata enrichment,
 * filtering, and multi-column sorting for the KPX Win32 & Linux launchers.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../engine/qcommon/cl_votecore.h"
#include "kp_launcher_maps.h"

#ifdef _WIN32
#define LMAP_PATH_MAX 512
#define LMAP_SEP '\\'
#else
#define LMAP_PATH_MAX 1024
#define LMAP_SEP '/'
#endif

static void LMapCopyStr (char *dst, const char *src, size_t cap)
{
    size_t n;
    if (!dst || cap == 0)
        return;
    if (!src)
    {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int LMapStrCaseCmp (const char *a, const char *b)
{
    unsigned char ca, cb;
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b)
    {
        ca = (unsigned char)tolower((unsigned char)*a);
        cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb)
            return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)tolower((unsigned char)*a) -
           (int)(unsigned char)tolower((unsigned char)*b);
}

static int LMapStrNCaseCmp (const char *a, const char *b, size_t n)
{
    size_t i;
    if (!a) a = "";
    if (!b) b = "";
    for (i = 0; i < n; i++)
    {
        unsigned char ca = (unsigned char)tolower((unsigned char)a[i]);
        unsigned char cb = (unsigned char)tolower((unsigned char)b[i]);
        if (ca != cb || ca == 0)
            return (int)ca - (int)cb;
    }
    return 0;
}

static int LMapHasExtCI (const char *name, const char *ext)
{
    size_t nlen, elen;
    if (!name || !ext)
        return 0;
    nlen = strlen(name);
    elen = strlen(ext);
    if (nlen <= elen)
        return 0;
    return LMapStrCaseCmp(name + nlen - elen, ext) == 0;
}

static int LMapContainsCI (const char *hay, const char *needle)
{
    size_t nlen;
    if (!needle || !needle[0])
        return 1;
    if (!hay || !hay[0])
        return 0;
    nlen = strlen(needle);
    while (*hay)
    {
        if (LMapStrNCaseCmp(hay, needle, nlen) == 0)
            return 1;
        hay++;
    }
    return 0;
}

static int LMapNameSafe (const char *name)
{
    const char *p;
    size_t len;
    if (!name || !name[0])
        return 0;
    len = strlen(name);
    if (len >= KP_LMAP_BSP_LEN)
        return 0;
    for (p = name; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c == '/' || c == '\\' || c == ':' || c == '"' || c == ';' ||
            c == '|' || c == '\t' || c <= ' ')
            return 0;
    }
    if (strstr(name, "..") != NULL)
        return 0;
    return 1;
}

static unsigned int LMapHashCI (const char *a, const char *b)
{
    unsigned int h = 2166136261u;
    const char *p;
    for (p = a ? a : ""; *p; p++)
    {
        h ^= (unsigned int)(unsigned char)tolower((unsigned char)*p);
        h *= 16777619u;
    }
    h ^= 0x1fu;
    h *= 16777619u;
    for (p = b ? b : ""; *p; p++)
    {
        h ^= (unsigned int)(unsigned char)tolower((unsigned char)*p);
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static unsigned int LMapReadU32LE (const unsigned char *p)
{
    return (unsigned int)p[0] |
           ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

#ifdef _WIN32
static unsigned int LMapFileTimeToUnix (FILETIME ft)
{
    unsigned long long ticks;
    ticks = ((unsigned long long)ft.dwHighDateTime << 32) |
            (unsigned long long)ft.dwLowDateTime;
    if (ticks <= 116444736000000000ULL)
        return 0u;
    ticks = (ticks - 116444736000000000ULL) / 10000000ULL;
    if (ticks > 0xFFFFFFFFULL)
        return 0u;
    return KP_Vote_SanitizeMtime((unsigned int)ticks);
}
#endif

/* -------------------------------------------------------------------------
 * Per-scan local play counts (merged from kpx_mapplays.dat files)
 * ------------------------------------------------------------------------- */
typedef struct {
    char bsp[KP_LMAP_BSP_LEN];
    int  plays;
} lmap_play_t;

typedef struct {
    lmap_play_t *items;
    int          count;
    int          cap;
    int         *buckets;
    int          bucket_cap;
} lmap_play_tbl_t;

static void PlayTblInit (lmap_play_tbl_t *t)
{
    memset(t, 0, sizeof(*t));
}

static void PlayTblFree (lmap_play_tbl_t *t)
{
    free(t->items);
    free(t->buckets);
    memset(t, 0, sizeof(*t));
}

static int PlayTblRehash (lmap_play_tbl_t *t, int new_bcap)
{
    int *nb;
    int i, mask;
    nb = (int *)malloc((size_t)new_bcap * sizeof(int));
    if (!nb)
        return 0;
    for (i = 0; i < new_bcap; i++)
        nb[i] = -1;
    mask = new_bcap - 1;
    for (i = 0; i < t->count; i++)
    {
        unsigned int slot = LMapHashCI(t->items[i].bsp, "") & (unsigned int)mask;
        while (nb[slot] >= 0)
            slot = (slot + 1u) & (unsigned int)mask;
        nb[slot] = i;
    }
    free(t->buckets);
    t->buckets = nb;
    t->bucket_cap = new_bcap;
    return 1;
}

static void PlayTblAdd (lmap_play_tbl_t *t, const char *bsp, int plays)
{
    unsigned int mask, slot;
    if (!bsp || !bsp[0] || plays <= 0)
        return;
    if (t->bucket_cap == 0 || (t->count + 1) * 2 >= t->bucket_cap)
    {
        int nbcap = t->bucket_cap ? t->bucket_cap * 2 : 256;
        if (!PlayTblRehash(t, nbcap))
            return;
    }
    mask = (unsigned int)(t->bucket_cap - 1);
    slot = LMapHashCI(bsp, "") & mask;
    while (t->buckets[slot] >= 0)
    {
        int idx = t->buckets[slot];
        if (LMapStrCaseCmp(t->items[idx].bsp, bsp) == 0)
        {
            t->items[idx].plays += plays;
            return;
        }
        slot = (slot + 1u) & mask;
    }
    if (t->count >= t->cap)
    {
        int ncap = t->cap ? t->cap * 2 : 128;
        lmap_play_t *ni = (lmap_play_t *)realloc(t->items, (size_t)ncap * sizeof(lmap_play_t));
        if (!ni)
            return;
        t->items = ni;
        t->cap = ncap;
    }
    LMapCopyStr(t->items[t->count].bsp, bsp, sizeof(t->items[t->count].bsp));
    t->items[t->count].plays = plays;
    t->buckets[slot] = t->count;
    t->count++;
}

static int PlayTblGet (const lmap_play_tbl_t *t, const char *bsp)
{
    unsigned int mask, slot;
    if (!t || !t->buckets || t->bucket_cap == 0 || !bsp || !bsp[0])
        return 0;
    mask = (unsigned int)(t->bucket_cap - 1);
    slot = LMapHashCI(bsp, "") & mask;
    while (t->buckets[slot] >= 0)
    {
        int idx = t->buckets[slot];
        if (LMapStrCaseCmp(t->items[idx].bsp, bsp) == 0)
            return t->items[idx].plays;
        slot = (slot + 1u) & mask;
    }
    return 0;
}

static void LoadMapPlaysFile (lmap_play_tbl_t *t, const char *mod_full_path)
{
    char path[LMAP_PATH_MAX];
    char line[160];
    FILE *fp;

    if (!mod_full_path || !mod_full_path[0])
        return;
    snprintf(path, sizeof(path), "%s%ckpx_mapplays.dat", mod_full_path, LMAP_SEP);
    fp = fopen(path, "r");
    if (!fp)
        return;
    while (fgets(line, sizeof(line), fp))
    {
        char bsp[KP_LMAP_BSP_LEN];
        int cnt = 0;
        if (sscanf(line, "%63s %d", bsp, &cnt) == 2 && cnt > 0 && LMapNameSafe(bsp))
            PlayTblAdd(t, bsp, cnt);
    }
    fclose(fp);
}

/* -------------------------------------------------------------------------
 * Per-scan deduplication index on (bsp, rel_loc)
 * ------------------------------------------------------------------------- */
typedef struct {
    kp_lmap_list_t   *list;
    lmap_play_tbl_t  *plays;
    int              *buckets;
    int               bucket_cap;
    char            **seen_paths;
    int               seen_count;
    int               seen_cap;
    kp_lmap_cancel_fn should_cancel;
    void             *cancel_ctx;
    int               cancelled;
} lmap_scan_ctx_t;

static int ScanCtxShouldStop (lmap_scan_ctx_t *ctx)
{
    if (!ctx)
        return 0;
    if (ctx->cancelled)
        return 1;
    if (ctx->should_cancel && ctx->should_cancel(ctx->cancel_ctx))
    {
        ctx->cancelled = 1;
        return 1;
    }
    return 0;
}

static int ResolveCanonicalPath (const char *path, char *out, size_t out_cap)
{
    if (!path || !path[0] || !out || out_cap == 0)
        return 0;
#ifdef _WIN32
    {
        HANDLE h = CreateFileA(path, 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h != INVALID_HANDLE_VALUE)
        {
            DWORD n = GetFinalPathNameByHandleA(h, out, (DWORD)out_cap, FILE_NAME_NORMALIZED);
            CloseHandle(h);
            if (n > 0 && n < (DWORD)out_cap)
                return 1;
        }
        {
            DWORD n = GetFullPathNameA(path, (DWORD)out_cap, out, NULL);
            if (n > 0 && n < (DWORD)out_cap)
                return 1;
        }
        LMapCopyStr(out, path, out_cap);
        return 1;
    }
#else
    {
        char resolved[PATH_MAX];
        if (realpath(path, resolved) != NULL)
        {
            LMapCopyStr(out, resolved, out_cap);
            return 1;
        }
        LMapCopyStr(out, path, out_cap);
        return 1;
    }
#endif
}

/* Returns 1 if canonical path is newly seen and recorded, 0 if already scanned (e.g. junction/symlink). */
static int ScanCtxTryClaimPath (lmap_scan_ctx_t *ctx, const char *path)
{
    char canon[LMAP_PATH_MAX];
    int i;
    char *copy;

    if (!ResolveCanonicalPath(path, canon, sizeof(canon)))
        return 1;

    for (i = 0; i < ctx->seen_count; i++)
    {
#ifdef _WIN32
        if (LMapStrCaseCmp(ctx->seen_paths[i], canon) == 0)
            return 0;
#else
        if (strcmp(ctx->seen_paths[i], canon) == 0)
            return 0;
#endif
    }

    if (ctx->seen_count >= ctx->seen_cap)
    {
        int ncap = ctx->seen_cap ? ctx->seen_cap * 2 : 64;
        char **np = (char **)realloc(ctx->seen_paths, (size_t)ncap * sizeof(char *));
        if (!np)
            return 1;
        ctx->seen_paths = np;
        ctx->seen_cap = ncap;
    }
    copy = (char *)malloc(strlen(canon) + 1);
    if (copy)
    {
        strcpy(copy, canon);
        ctx->seen_paths[ctx->seen_count++] = copy;
    }
    return 1;
}

static void ScanCtxFreeSeenPaths (lmap_scan_ctx_t *ctx)
{
    int i;
    for (i = 0; i < ctx->seen_count; i++)
        free(ctx->seen_paths[i]);
    free(ctx->seen_paths);
    ctx->seen_paths = NULL;
    ctx->seen_count = 0;
    ctx->seen_cap = 0;
}

static int ScanCtxRehash (lmap_scan_ctx_t *ctx, int new_bcap)
{
    int *nb;
    int i, mask;
    nb = (int *)malloc((size_t)new_bcap * sizeof(int));
    if (!nb)
        return 0;
    for (i = 0; i < new_bcap; i++)
        nb[i] = -1;
    mask = new_bcap - 1;
    for (i = 0; i < ctx->list->count; i++)
    {
        unsigned int slot = LMapHashCI(ctx->list->items[i].bsp, ctx->list->items[i].rel_loc) & (unsigned int)mask;
        while (nb[slot] >= 0)
            slot = (slot + 1u) & (unsigned int)mask;
        nb[slot] = i;
    }
    free(ctx->buckets);
    ctx->buckets = nb;
    ctx->bucket_cap = new_bcap;
    return 1;
}

static void ScanCtxAddEntry (lmap_scan_ctx_t *ctx, const char *bsp, const char *rel_loc,
                             const char *mod_dir, unsigned int file_mtime, int from_pak)
{
    unsigned int mask, slot;
    kp_lmap_list_t *list = ctx->list;
    kp_vote_catalog_info_t cat;
    int in_cat;
    kp_lmap_entry_t *e;

    if (!LMapNameSafe(bsp) || !rel_loc || !rel_loc[0])
        return;

    if (ctx->bucket_cap == 0 || (list->count + 1) * 2 >= ctx->bucket_cap)
    {
        int nbcap = ctx->bucket_cap ? ctx->bucket_cap * 2 : 512;
        if (!ScanCtxRehash(ctx, nbcap))
            return;
    }

    mask = (unsigned int)(ctx->bucket_cap - 1);
    slot = LMapHashCI(bsp, rel_loc) & mask;
    while (ctx->buckets[slot] >= 0)
    {
        int idx = ctx->buckets[slot];
        if (LMapStrCaseCmp(list->items[idx].bsp, bsp) == 0 &&
            LMapStrCaseCmp(list->items[idx].rel_loc, rel_loc) == 0)
            return; /* already recorded */
        slot = (slot + 1u) & mask;
    }

    if (list->count >= list->cap)
    {
        int ncap = list->cap ? list->cap * 2 : 256;
        kp_lmap_entry_t *ni = (kp_lmap_entry_t *)realloc(list->items, (size_t)ncap * sizeof(kp_lmap_entry_t));
        if (!ni)
            return;
        list->items = ni;
        list->cap = ncap;
    }

    e = &list->items[list->count];
    memset(e, 0, sizeof(*e));
    LMapCopyStr(e->bsp, bsp, sizeof(e->bsp));
    LMapCopyStr(e->rel_loc, rel_loc, sizeof(e->rel_loc));
    LMapCopyStr(e->mod_dir, mod_dir ? mod_dir : "main", sizeof(e->mod_dir));
    e->from_pak = from_pak ? 1 : 0;

    memset(&cat, 0, sizeof(cat));
    in_cat = KP_Vote_LookupCatalog(bsp, &cat);
    if (in_cat && cat.title && cat.title[0])
        LMapCopyStr(e->title, cat.title, sizeof(e->title));

    e->plays = (in_cat ? cat.base_plays : 0) + PlayTblGet(ctx->plays, bsp);

    if (from_pak)
    {
        /* Individual PAK entries have no per-file timestamps: prefer canonical catalog date,
         * falling back to the enclosing .pak file's timestamp if unknown. */
        e->mtime = (in_cat && cat.base_mtime > 0u) ? KP_Vote_SanitizeMtime(cat.base_mtime) : 0u;
        if (e->mtime == 0u)
            e->mtime = KP_Vote_SanitizeMtime(file_mtime);
    }
    else
    {
        /* Loose .bsp: prefer the file's own modification timestamp, falling back to catalog date. */
        e->mtime = KP_Vote_SanitizeMtime(file_mtime);
        if (e->mtime == 0u && in_cat && cat.base_mtime > 0u)
            e->mtime = KP_Vote_SanitizeMtime(cat.base_mtime);
    }

    ctx->buckets[slot] = list->count;
    list->count++;
}

/* -------------------------------------------------------------------------
 * PAK archive reader (Quake 2 / Kingpin PACK format)
 * ------------------------------------------------------------------------- */
static void ScanPakFile (lmap_scan_ctx_t *ctx, const char *pak_full_path,
                         const char *mod_rel, const char *pak_name, unsigned int pak_mtime)
{
    FILE *fp;
    unsigned char hdr[12];
    long fsz_l;
    unsigned long fsz;
    unsigned int dirofs, dirlen, count, i;
    unsigned char *dirbuf;
    char rel_loc[KP_LMAP_LOC_LEN];

    fp = fopen(pak_full_path, "rb");
    if (!fp)
        return;

    if (fread(hdr, 1, 12, fp) != 12 || memcmp(hdr, "PACK", 4) != 0)
    {
        fclose(fp);
        return;
    }

    dirofs = LMapReadU32LE(hdr + 4);
    dirlen = LMapReadU32LE(hdr + 8);

    if (fseek(fp, 0, SEEK_END) != 0)
    {
        fclose(fp);
        return;
    }
    fsz_l = ftell(fp);
    if (fsz_l < 12L)
    {
        fclose(fp);
        return;
    }
    fsz = (unsigned long)fsz_l;

    if (dirlen == 0u || (dirlen % 64u) != 0u || dirlen > (16u * 1024u * 1024u) ||
        dirofs < 12u || (unsigned long)dirofs > fsz || (unsigned long)dirlen > fsz - (unsigned long)dirofs)
    {
        fclose(fp);
        return;
    }

    if (fseek(fp, (long)dirofs, SEEK_SET) != 0)
    {
        fclose(fp);
        return;
    }

    dirbuf = (unsigned char *)malloc(dirlen);
    if (!dirbuf)
    {
        fclose(fp);
        return;
    }
    if (fread(dirbuf, 1, dirlen, fp) != dirlen)
    {
        free(dirbuf);
        fclose(fp);
        return;
    }
    fclose(fp);

    snprintf(rel_loc, sizeof(rel_loc), "%s/%s", mod_rel, pak_name);
    rel_loc[sizeof(rel_loc) - 1] = '\0';

    count = dirlen / 64u;
    for (i = 0; i < count; i++)
    {
        const unsigned char *rec = dirbuf + (size_t)i * 64u;
        char ename[57];
        char *p;
        size_t len;

        if ((i & 63u) == 0u && ScanCtxShouldStop(ctx))
            break;

        memcpy(ename, rec, 56);
        ename[56] = '\0';
        for (p = ename; *p; p++)
        {
            if (*p == '\\')
                *p = '/';
        }
        if (LMapStrNCaseCmp(ename, "maps/", 5) != 0)
            continue;
        p = ename + 5;
        if (strchr(p, '/') != NULL)
            continue;
        if (!LMapHasExtCI(p, ".bsp"))
            continue;

        len = strlen(p);
        if (len <= 4 || len - 4 >= KP_LMAP_BSP_LEN)
            continue;
        p[len - 4] = '\0';

        ScanCtxAddEntry(ctx, p, rel_loc, mod_rel, pak_mtime, 1);
    }

    free(dirbuf);
}

/* -------------------------------------------------------------------------
 * Directory filtering & traversal (Win32 + POSIX)
 * ------------------------------------------------------------------------- */
static int ShouldSkipTopLevelDir (const char *name)
{
    if (!name || !name[0])
        return 1;
    if (name[0] == '.' || name[0] == '_')
        return 1;
    if (LMapStrCaseCmp(name, "main") == 0 ||
        LMapStrCaseCmp(name, "packs") == 0 ||
        LMapStrCaseCmp(name, "profiles") == 0 ||
        LMapStrCaseCmp(name, "save") == 0 ||
        LMapStrCaseCmp(name, "scrnshot") == 0 ||
        LMapStrCaseCmp(name, "demos") == 0 ||
        LMapStrCaseCmp(name, "demo") == 0 ||
        LMapStrCaseCmp(name, "music") == 0 ||
        LMapStrCaseCmp(name, "pics") == 0 ||
        LMapStrCaseCmp(name, "packed") == 0 ||
        LMapStrCaseCmp(name, "img2wal") == 0 ||
        LMapStrCaseCmp(name, "joytools") == 0 ||
        LMapStrCaseCmp(name, "joy-report") == 0 ||
        LMapStrCaseCmp(name, "kp-refgl-reports") == 0 ||
        LMapStrNCaseCmp(name, "build", 5) == 0 ||
        LMapStrNCaseCmp(name, "kprad", 5) == 0)
        return 1;
    return 0;
}

static void ScanSingleModFolder (lmap_scan_ctx_t *ctx, const char *mod_full_path, const char *mod_rel)
{
    char rel_maps[KP_LMAP_LOC_LEN];
#ifdef _WIN32
    char maps_dir[LMAP_PATH_MAX];
    char pat[LMAP_PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    DWORD mattr;
    unsigned int bsp_iter = 0;

    if (ScanCtxShouldStop(ctx))
        return;

    snprintf(rel_maps, sizeof(rel_maps), "%s/maps", mod_rel);
    rel_maps[sizeof(rel_maps) - 1] = '\0';

    /* 1. Loose BSP files under maps/ (skipping junctions/symlinks pointing to an already-scanned maps dir) */
    snprintf(maps_dir, sizeof(maps_dir), "%s\\maps", mod_full_path);
    maps_dir[sizeof(maps_dir) - 1] = '\0';
    mattr = GetFileAttributesA(maps_dir);
    if (mattr != INVALID_FILE_ATTRIBUTES && (mattr & FILE_ATTRIBUTE_DIRECTORY) &&
        ScanCtxTryClaimPath(ctx, maps_dir))
    {
        snprintf(pat, sizeof(pat), "%s\\*.bsp", maps_dir);
        pat[sizeof(pat) - 1] = '\0';
        h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (((bsp_iter++) & 15u) == 0u && ScanCtxShouldStop(ctx))
                    break;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && LMapHasExtCI(fd.cFileName, ".bsp"))
                {
                    char bsp[KP_LMAP_BSP_LEN];
                    size_t len = strlen(fd.cFileName);
                    if (len > 4 && len - 4 < sizeof(bsp))
                    {
                        memcpy(bsp, fd.cFileName, len - 4);
                        bsp[len - 4] = '\0';
                        ScanCtxAddEntry(ctx, bsp, rel_maps, mod_rel, LMapFileTimeToUnix(fd.ftLastWriteTime), 0);
                    }
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }

    if (ScanCtxShouldStop(ctx))
        return;

    /* 2. *.pak archives inside mod folder */
    snprintf(pat, sizeof(pat), "%s\\*.pak", mod_full_path);
    pat[sizeof(pat) - 1] = '\0';
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (ScanCtxShouldStop(ctx))
                break;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && LMapHasExtCI(fd.cFileName, ".pak"))
            {
                char pak_path[LMAP_PATH_MAX];
                snprintf(pak_path, sizeof(pak_path), "%s\\%s", mod_full_path, fd.cFileName);
                pak_path[sizeof(pak_path) - 1] = '\0';
                if (ScanCtxTryClaimPath(ctx, pak_path))
                    ScanPakFile(ctx, pak_path, mod_rel, fd.cFileName, LMapFileTimeToUnix(fd.ftLastWriteTime));
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d;
    struct dirent *de;

    if (ScanCtxShouldStop(ctx))
        return;

    snprintf(rel_maps, sizeof(rel_maps), "%s/maps", mod_rel);
    rel_maps[sizeof(rel_maps) - 1] = '\0';

    d = opendir(mod_full_path);
    if (!d)
        return;

    while ((de = readdir(d)) != NULL)
    {
        char child[LMAP_PATH_MAX];
        struct stat st;

        if (ScanCtxShouldStop(ctx))
            break;
        if (de->d_name[0] == '.')
            continue;
        snprintf(child, sizeof(child), "%s/%s", mod_full_path, de->d_name);
        if (stat(child, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode) && LMapStrCaseCmp(de->d_name, "maps") == 0)
        {
            if (ScanCtxTryClaimPath(ctx, child))
            {
                DIR *md = opendir(child);
                if (md)
                {
                    struct dirent *mde;
                    unsigned int bsp_iter = 0;
                    while ((mde = readdir(md)) != NULL)
                    {
                        char bpath[LMAP_PATH_MAX];
                        struct stat bst;
                        if (((bsp_iter++) & 15u) == 0u && ScanCtxShouldStop(ctx))
                            break;
                        if (mde->d_name[0] == '.' || !LMapHasExtCI(mde->d_name, ".bsp"))
                            continue;
                        snprintf(bpath, sizeof(bpath), "%s/%s", child, mde->d_name);
                        if (stat(bpath, &bst) == 0 && S_ISREG(bst.st_mode))
                        {
                            char bsp[KP_LMAP_BSP_LEN];
                            size_t len = strlen(mde->d_name);
                            if (len > 4 && len - 4 < sizeof(bsp))
                            {
                                memcpy(bsp, mde->d_name, len - 4);
                                bsp[len - 4] = '\0';
                                ScanCtxAddEntry(ctx, bsp, rel_maps, mod_rel,
                                                (bst.st_mtime > 0) ? (unsigned int)bst.st_mtime : 0u, 0);
                            }
                        }
                    }
                    closedir(md);
                }
            }
        }
        else if (S_ISREG(st.st_mode) && LMapHasExtCI(de->d_name, ".pak"))
        {
            if (ScanCtxTryClaimPath(ctx, child))
                ScanPakFile(ctx, child, mod_rel, de->d_name,
                            (st.st_mtime > 0) ? (unsigned int)st.st_mtime : 0u);
        }
    }
    closedir(d);
#endif
}

static void CollectRootPlays (lmap_play_tbl_t *plays, const char *root,
                              kp_lmap_cancel_fn should_cancel, void *cancel_ctx)
{
    char sub[LMAP_PATH_MAX];
#ifdef _WIN32
    char pat[LMAP_PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    if (!root || !root[0])
        return;
    if (should_cancel && should_cancel(cancel_ctx))
        return;

    snprintf(sub, sizeof(sub), "%s\\main", root);
    sub[sizeof(sub) - 1] = '\0';
    LoadMapPlaysFile(plays, sub);

    snprintf(pat, sizeof(pat), "%s\\*", root);
    pat[sizeof(pat) - 1] = '\0';
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (should_cancel && should_cancel(cancel_ctx))
                break;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !ShouldSkipTopLevelDir(fd.cFileName))
            {
                snprintf(sub, sizeof(sub), "%s\\%s", root, fd.cFileName);
                sub[sizeof(sub) - 1] = '\0';
                LoadMapPlaysFile(plays, sub);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d;
    struct dirent *de;

    if (!root || !root[0])
        return;
    if (should_cancel && should_cancel(cancel_ctx))
        return;

    d = opendir(root);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL)
    {
        struct stat st;
        if (should_cancel && should_cancel(cancel_ctx))
            break;
        if (de->d_name[0] == '.')
            continue;
        snprintf(sub, sizeof(sub), "%s/%s", root, de->d_name);
        if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        if (LMapStrCaseCmp(de->d_name, "main") == 0 || !ShouldSkipTopLevelDir(de->d_name))
            LoadMapPlaysFile(plays, sub);
    }
    closedir(d);
#endif
}

static void ScanRootDir (lmap_scan_ctx_t *ctx, const char *root)
{
    char sub[LMAP_PATH_MAX];
#ifdef _WIN32
    char pat[LMAP_PATH_MAX];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    DWORD attr;

    if (!root || !root[0] || ScanCtxShouldStop(ctx))
        return;

    /* 1. main */
    snprintf(sub, sizeof(sub), "%s\\main", root);
    sub[sizeof(sub) - 1] = '\0';
    attr = GetFileAttributesA(sub);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        ScanSingleModFolder(ctx, sub, "main");
    if (ScanCtxShouldStop(ctx))
        return;

    /* 2. Top-level mod directories */
    snprintf(pat, sizeof(pat), "%s\\*", root);
    pat[sizeof(pat) - 1] = '\0';
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (ScanCtxShouldStop(ctx))
                break;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !ShouldSkipTopLevelDir(fd.cFileName))
            {
                snprintf(sub, sizeof(sub), "%s\\%s", root, fd.cFileName);
                sub[sizeof(sub) - 1] = '\0';
                ScanSingleModFolder(ctx, sub, fd.cFileName);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (ScanCtxShouldStop(ctx))
        return;

    /* 3. packs/<subpack> directories */
    snprintf(pat, sizeof(pat), "%s\\packs\\*", root);
    pat[sizeof(pat) - 1] = '\0';
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (ScanCtxShouldStop(ctx))
                break;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' && fd.cFileName[0] != '_')
            {
                char mod_rel[KP_LMAP_MOD_LEN];
                snprintf(sub, sizeof(sub), "%s\\packs\\%s", root, fd.cFileName);
                sub[sizeof(sub) - 1] = '\0';
                snprintf(mod_rel, sizeof(mod_rel), "packs/%s", fd.cFileName);
                mod_rel[sizeof(mod_rel) - 1] = '\0';
                ScanSingleModFolder(ctx, sub, mod_rel);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d;
    struct dirent *de;

    if (!root || !root[0] || ScanCtxShouldStop(ctx))
        return;

    /* Pass 1: always scan main/MAIN first so mod symlinks pointing to main/maps dedup to main/maps. */
    d = opendir(root);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL)
    {
        struct stat st;
        if (ScanCtxShouldStop(ctx))
            break;
        if (de->d_name[0] == '.' || LMapStrCaseCmp(de->d_name, "main") != 0)
            continue;
        snprintf(sub, sizeof(sub), "%s/%s", root, de->d_name);
        if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode))
            ScanSingleModFolder(ctx, sub, "main");
    }
    if (ScanCtxShouldStop(ctx))
    {
        closedir(d);
        return;
    }
    rewinddir(d);

    /* Pass 2: mod folders and packs/<subpack>. */
    while ((de = readdir(d)) != NULL)
    {
        struct stat st;
        if (ScanCtxShouldStop(ctx))
            break;
        if (de->d_name[0] == '.' || LMapStrCaseCmp(de->d_name, "main") == 0)
            continue;
        snprintf(sub, sizeof(sub), "%s/%s", root, de->d_name);
        if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;

        if (LMapStrCaseCmp(de->d_name, "packs") == 0)
        {
            DIR *pd = opendir(sub);
            if (pd)
            {
                struct dirent *pde;
                while ((pde = readdir(pd)) != NULL)
                {
                    char psub[LMAP_PATH_MAX];
                    struct stat pst;
                    if (ScanCtxShouldStop(ctx))
                        break;
                    if (pde->d_name[0] == '.' || pde->d_name[0] == '_')
                        continue;
                    snprintf(psub, sizeof(psub), "%s/%s", sub, pde->d_name);
                    if (stat(psub, &pst) == 0 && S_ISDIR(pst.st_mode))
                    {
                        char mod_rel[KP_LMAP_MOD_LEN];
                        snprintf(mod_rel, sizeof(mod_rel), "packs/%s", pde->d_name);
                        mod_rel[sizeof(mod_rel) - 1] = '\0';
                        ScanSingleModFolder(ctx, psub, mod_rel);
                    }
                }
                closedir(pd);
            }
        }
        else if (!ShouldSkipTopLevelDir(de->d_name))
        {
            ScanSingleModFolder(ctx, sub, de->d_name);
        }
    }
    closedir(d);
#endif
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */
void KP_LMaps_Init (kp_lmap_list_t *list)
{
    if (!list)
        return;
    memset(list, 0, sizeof(*list));
    list->sort_col = KP_LMAP_SORT_NAME;
    list->sort_desc = 0;
}

void KP_LMaps_Free (kp_lmap_list_t *list)
{
    if (!list)
        return;
    free(list->items);
    free(list->view);
    memset(list, 0, sizeof(*list));
}

int KP_LMaps_ScanEx (kp_lmap_list_t *list, const char *game_root, const char *extra_root,
                     kp_lmap_cancel_fn should_cancel, void *cancel_ctx)
{
    lmap_play_tbl_t plays;
    lmap_scan_ctx_t ctx;
    int same_roots = 0;

    if (!list)
        return 0;

    list->count = 0;
    list->view_count = 0;

    if (!game_root || !game_root[0])
        return 0;
    if (should_cancel && should_cancel(cancel_ctx))
        return -1;

    if (extra_root && extra_root[0] && LMapStrCaseCmp(game_root, extra_root) == 0)
        same_roots = 1;

    PlayTblInit(&plays);
    CollectRootPlays(&plays, game_root, should_cancel, cancel_ctx);
    if (extra_root && extra_root[0] && !same_roots)
        CollectRootPlays(&plays, extra_root, should_cancel, cancel_ctx);

    memset(&ctx, 0, sizeof(ctx));
    ctx.list = list;
    ctx.plays = &plays;
    ctx.should_cancel = should_cancel;
    ctx.cancel_ctx = cancel_ctx;

    if (!ScanCtxShouldStop(&ctx))
        ScanRootDir(&ctx, game_root);
    if (extra_root && extra_root[0] && !same_roots && !ScanCtxShouldStop(&ctx))
        ScanRootDir(&ctx, extra_root);

    ScanCtxFreeSeenPaths(&ctx);
    free(ctx.buckets);
    PlayTblFree(&plays);
    return ctx.cancelled ? -1 : list->count;
}

int KP_LMaps_Scan (kp_lmap_list_t *list, const char *game_root, const char *extra_root)
{
    return KP_LMaps_ScanEx(list, game_root, extra_root, NULL, NULL);
}

static const kp_lmap_list_t *s_lmap_sort_ctx = NULL;

static int LMapViewCmp (const void *pa, const void *pb)
{
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const kp_lmap_entry_t *a = &s_lmap_sort_ctx->items[ia];
    const kp_lmap_entry_t *b = &s_lmap_sort_ctx->items[ib];
    int col = s_lmap_sort_ctx->sort_col;
    int desc = s_lmap_sort_ctx->sort_desc;
    int cmp = 0;

    if (col == KP_LMAP_SORT_LOC)
    {
        cmp = LMapStrCaseCmp(a->rel_loc, b->rel_loc);
        if (cmp != 0)
            return desc ? -cmp : cmp;
    }
    else if (col == KP_LMAP_SORT_PLAYS)
    {
        if (a->plays != b->plays)
        {
            cmp = (a->plays < b->plays) ? -1 : 1;
            return desc ? -cmp : cmp;
        }
    }
    else if (col == KP_LMAP_SORT_DATE)
    {
        /* Keep unknown dates (0) at the bottom in both ascending and descending orders. */
        if (a->mtime == 0u && b->mtime != 0u)
            return 1;
        if (a->mtime != 0u && b->mtime == 0u)
            return -1;
        if (a->mtime != b->mtime)
        {
            cmp = (a->mtime < b->mtime) ? -1 : 1;
            return desc ? -cmp : cmp;
        }
    }
    else /* KP_LMAP_SORT_NAME */
    {
        cmp = LMapStrCaseCmp(a->bsp, b->bsp);
        if (cmp != 0)
            return desc ? -cmp : cmp;
        return LMapStrCaseCmp(a->rel_loc, b->rel_loc);
    }

    /* Deterministic tie-break: map name ascending, then relative location ascending. */
    cmp = LMapStrCaseCmp(a->bsp, b->bsp);
    if (cmp != 0)
        return cmp;
    return LMapStrCaseCmp(a->rel_loc, b->rel_loc);
}

int KP_LMaps_ApplyFilterAndSort (kp_lmap_list_t *list, const char *filter)
{
    int i, need;

    if (!list)
        return 0;

    list->view_count = 0;
    if (list->count <= 0)
        return 0;

    need = list->count;
    if (need > list->view_cap)
    {
        int *nv = (int *)realloc(list->view, (size_t)need * sizeof(int));
        if (!nv)
            return 0;
        list->view = nv;
        list->view_cap = need;
    }

    for (i = 0; i < list->count; i++)
    {
        const kp_lmap_entry_t *e = &list->items[i];
        if (filter && filter[0])
        {
            if (!LMapContainsCI(e->bsp, filter) &&
                !LMapContainsCI(e->title, filter) &&
                !LMapContainsCI(e->rel_loc, filter))
                continue;
        }
        list->view[list->view_count++] = i;
    }

    if (list->view_count > 1)
    {
        s_lmap_sort_ctx = list;
        qsort(list->view, (size_t)list->view_count, sizeof(int), LMapViewCmp);
        s_lmap_sort_ctx = NULL;
    }

    return list->view_count;
}

void KP_LMaps_ToggleSortColumn (kp_lmap_list_t *list, int col)
{
    if (!list)
        return;
    if (col < KP_LMAP_SORT_NAME || col > KP_LMAP_SORT_DATE)
        col = KP_LMAP_SORT_NAME;

    if (list->sort_col == col)
    {
        list->sort_desc = list->sort_desc ? 0 : 1;
    }
    else
    {
        list->sort_col = col;
        /* Popularity and Date Added default to descending (highest / newest first). */
        list->sort_desc = (col == KP_LMAP_SORT_PLAYS || col == KP_LMAP_SORT_DATE) ? 1 : 0;
    }
}

void KP_LMaps_FormatDate (unsigned int mtime, char *out, int out_size)
{
    if (!out || out_size <= 0)
        return;
    KP_Vote_FormatMapDate(mtime, out, out_size);
    if (!out[0] && out_size >= 2)
    {
        out[0] = '-';
        out[1] = '\0';
    }
}

void KP_LMaps_FormatDetail (const kp_lmap_entry_t *e, char *out, int out_size)
{
    char dbuf[16];
    if (!out || out_size <= 0)
        return;
    if (!e)
    {
        out[0] = '\0';
        return;
    }
    KP_LMaps_FormatDate(e->mtime, dbuf, sizeof(dbuf));
    if (e->title[0])
        snprintf(out, (size_t)out_size, "%s - \"%s\" | %s | Plays: %d | Date: %s (Double-click to set Map)",
                 e->bsp, e->title, e->rel_loc, e->plays, dbuf);
    else
        snprintf(out, (size_t)out_size, "%s | %s | Plays: %d | Date: %s (Double-click to set Map)",
                 e->bsp, e->rel_loc, e->plays, dbuf);
    out[out_size - 1] = '\0';
}
