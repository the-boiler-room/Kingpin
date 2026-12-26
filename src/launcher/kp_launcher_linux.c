/*
 * kp_launcher_linux.c -- Native Linux x86_64 GUI & CLI launcher for KPX (Kingpin Extended).
 *
 * Shares the exact same kp_features.c / kpx_version.c feature registry, presets,
 * profile serialization, and launch argument builder as Windows kpx_launcher.exe.
 * Renders a native X11 window with dynamically loaded Cairo (libcairo.so.2)
 * anti-aliased typography (falling back to a built-in bitmap font if Cairo is absent),
 * discovers Steam / Proton / Wine / GOG / Lutris Kingpin installs, and includes
 * a 1-click SHA-256 verified Linux auto-updater.
 */

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include "kp_features.h"
#include "kpx_version.h"
#include "kpx_sha256.h"
#include "kpx_banner_embed.h"
#include "kp_launcher_maps.h"
#include "../engine/linux/sys_crash.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* -------------------------------------------------------------------------
 * Minimal opaque Cairo C ABI loaded via dlopen("libcairo.so.2")
 * ------------------------------------------------------------------------- */
typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct {
    double x_bearing, y_bearing, width, height, x_advance, y_advance;
} kpx_cairo_text_extents_t;

typedef struct {
    void *lib;
    int   ok;
    cairo_surface_t *(*image_surface_create_for_data)(unsigned char *, int, int, int, int);
    cairo_t         *(*create)(cairo_surface_t *);
    void             (*destroy)(cairo_t *);
    void             (*surface_destroy)(cairo_surface_t *);
    void             (*surface_flush)(cairo_surface_t *);
    void             (*select_font_face)(cairo_t *, const char *, int, int);
    void             (*set_font_size)(cairo_t *, double);
    void             (*set_source_rgba)(cairo_t *, double, double, double, double);
    void             (*move_to)(cairo_t *, double, double);
    void             (*line_to)(cairo_t *, double, double);
    void             (*show_text)(cairo_t *, const char *);
    void             (*text_extents)(cairo_t *, const char *, kpx_cairo_text_extents_t *);
    void             (*rectangle)(cairo_t *, double, double, double, double);
    void             (*arc)(cairo_t *, double, double, double, double, double);
    void             (*new_sub_path)(cairo_t *);
    void             (*close_path)(cairo_t *);
    void             (*fill)(cairo_t *);
    void             (*stroke)(cairo_t *);
    void             (*set_line_width)(cairo_t *, double);
    void             (*save)(cairo_t *);
    void             (*restore)(cairo_t *);
    void             (*clip)(cairo_t *);
} kpx_cairo_t;

static kpx_cairo_t g_cairo;

static void InitCairo (void)
{
    const char *no_cairo = getenv("KPX_DISABLE_CAIRO");
    if (no_cairo && no_cairo[0] && strcmp(no_cairo, "0") != 0)
        return;
    if (g_cairo.lib)
        return;
    g_cairo.lib = dlopen("libcairo.so.2", RTLD_LAZY);
    if (!g_cairo.lib)
        return;

#define LOAD_CAIRO(field, sym) \
    do { g_cairo.field = dlsym(g_cairo.lib, sym); if (!g_cairo.field) { dlclose(g_cairo.lib); g_cairo.lib = NULL; return; } } while (0)

    LOAD_CAIRO(image_surface_create_for_data, "cairo_image_surface_create_for_data");
    LOAD_CAIRO(create,                        "cairo_create");
    LOAD_CAIRO(destroy,                       "cairo_destroy");
    LOAD_CAIRO(surface_destroy,               "cairo_surface_destroy");
    LOAD_CAIRO(surface_flush,                 "cairo_surface_flush");
    LOAD_CAIRO(select_font_face,              "cairo_select_font_face");
    LOAD_CAIRO(set_font_size,                 "cairo_set_font_size");
    LOAD_CAIRO(set_source_rgba,               "cairo_set_source_rgba");
    LOAD_CAIRO(move_to,                       "cairo_move_to");
    LOAD_CAIRO(line_to,                       "cairo_line_to");
    LOAD_CAIRO(show_text,                     "cairo_show_text");
    LOAD_CAIRO(text_extents,                  "cairo_text_extents");
    LOAD_CAIRO(rectangle,                     "cairo_rectangle");
    LOAD_CAIRO(arc,                           "cairo_arc");
    LOAD_CAIRO(new_sub_path,                  "cairo_new_sub_path");
    LOAD_CAIRO(close_path,                    "cairo_close_path");
    LOAD_CAIRO(fill,                          "cairo_fill");
    LOAD_CAIRO(stroke,                        "cairo_stroke");
    LOAD_CAIRO(set_line_width,                "cairo_set_line_width");
    LOAD_CAIRO(save,                          "cairo_save");
    LOAD_CAIRO(restore,                       "cairo_restore");
    LOAD_CAIRO(clip,                          "cairo_clip");
#undef LOAD_CAIRO
    g_cairo.ok = 1;
}

/* -------------------------------------------------------------------------
 * Utility helpers (strings, paths, filesystem, case-insensitive lookup)
 * ------------------------------------------------------------------------- */
static void CopyStr (char *dst, const char *src, size_t dst_sz)
{
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, dst_sz, "%s", src);
}

static void TrimStr (char *s)
{
    char *p = s;
    size_t n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
}

static int StrContainsCI (const char *hay, const char *needle)
{
    size_t nlen;
    if (!needle || !needle[0]) return 1;
    if (!hay) return 0;
    nlen = strlen(needle);
    for (; *hay; hay++)
    {
        if (strncasecmp(hay, needle, nlen) == 0)
            return 1;
    }
    return 0;
}

static int FileExists (const char *path)
{
    struct stat st;
    return (path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

static int DirExists (const char *path)
{
    struct stat st;
    return (path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static int ExecExists (const char *path)
{
    return (path && path[0] && access(path, X_OK) == 0 && FileExists(path));
}

static int IsDirWritableLinux (const char *dir)
{
    struct stat st;
    char probe[PATH_MAX];
    int fd;

    if (!dir || !dir[0])
        return 0;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    /* Honor explicit read-only directory mode even when running under root/containers. */
    if ((st.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0)
        return 0;
    if (access(dir, W_OK | X_OK) != 0)
        return 0;
    snprintf(probe, sizeof(probe), "%s/.kpx_wprobe_XXXXXX", dir);
    fd = mkstemp(probe);
    if (fd < 0)
        return 0;
    close(fd);
    unlink(probe);
    return 1;
}

static int GetXdgKpxDataDir (char *out, size_t out_sz)
{
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");

    if (!out || out_sz == 0)
        return 0;
    out[0] = '\0';
    if (xdg && xdg[0] == '/')
    {
        char base[PATH_MAX];
        CopyStr(base, xdg, sizeof(base));
        while (strlen(base) > 1 && base[strlen(base) - 1] == '/')
            base[strlen(base) - 1] = '\0';
        snprintf(out, out_sz, "%s/kpx", base);
        return 1;
    }
    if (home && home[0])
    {
        char base[PATH_MAX];
        CopyStr(base, home, sizeof(base));
        while (strlen(base) > 1 && base[strlen(base) - 1] == '/')
            base[strlen(base) - 1] = '\0';
        snprintf(out, out_sz, "%s/.local/share/kpx", base);
        return 1;
    }
    snprintf(out, out_sz, "/tmp/kpx-%lu", (unsigned long)getuid());
    return 1;
}

static int CopyFilePosix (const char *src, const char *dst, mode_t mode)
{
    FILE *in = fopen(src, "rb");
    FILE *out;
    unsigned char buf[16384];
    size_t nr;
    int ok = 1;

    if (!in)
        return 0;
    out = fopen(dst, "wb");
    if (!out)
    {
        fclose(in);
        return 0;
    }
    while ((nr = fread(buf, 1, sizeof(buf), in)) > 0)
    {
        if (fwrite(buf, 1, nr, out) != nr)
        {
            ok = 0;
            break;
        }
    }
    if (ferror(in) || fflush(out) != 0 || ferror(out))
        ok = 0;
    fclose(in);
    if (fclose(out) != 0)
        ok = 0;
    if (!ok)
    {
        unlink(dst);
        return 0;
    }
    if (mode != 0)
        chmod(dst, mode);
    return 1;
}

static int RecoverZeroByteFileFromBakPosix (const char *path)
{
    struct stat st, bst;
    char bak[PATH_MAX];

    if (!path || !path[0])
        return 0;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
        return 0;

    snprintf(bak, sizeof(bak), "%s.bak", path);
    if (stat(bak, &bst) != 0 || !S_ISREG(bst.st_mode) || bst.st_size <= 0)
        return 0;

    return CopyFilePosix(bak, path, (bst.st_mode & 0777) ? (bst.st_mode & 0777) : 0644);
}

static int AtomicCommitFilePosix (const char *tmp_path, const char *dst_path)
{
    struct stat tst, dst;
    char bak[PATH_MAX];

    if (!tmp_path || !dst_path)
        return 0;
    if (stat(tmp_path, &tst) != 0 || !S_ISREG(tst.st_mode) || tst.st_size <= 0)
    {
        unlink(tmp_path);
        return 0;
    }

    snprintf(bak, sizeof(bak), "%s.bak", dst_path);
    if (stat(dst_path, &dst) == 0 && S_ISREG(dst.st_mode) && dst.st_size > 0)
        CopyFilePosix(dst_path, bak, (dst.st_mode & 0777) ? (dst.st_mode & 0777) : 0644);

    if (rename(tmp_path, dst_path) != 0)
    {
        unlink(tmp_path);
        return 0;
    }
    return 1;
}

static int SaveProfileAtomicPosix (const kp_profile_t *prof, const char *path)
{
    char tmp[PATH_MAX];

    if (!prof || !path || !path[0])
        return 0;
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    unlink(tmp);
    if (!KP_ProfileSave(prof, tmp))
    {
        unlink(tmp);
        return 0;
    }
    return AtomicCommitFilePosix(tmp, path);
}

static int LoadProfileWithRecoveryPosix (kp_profile_t *prof, const char *path)
{
    struct stat st;
    char bak[PATH_MAX];

    if (!prof || !path || !path[0])
        return 0;
    RecoverZeroByteFileFromBakPosix(path);
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
    {
        if (KP_ProfileLoad(prof, path))
            return 1;
    }
    snprintf(bak, sizeof(bak), "%s.bak", path);
    if (stat(bak, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
        return KP_ProfileLoad(prof, bak);
    return 0;
}

static void RemoveTreeRecursive (const char *path)
{
    struct stat st;
    if (!path || !path[0])
        return;
    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode))
    {
        DIR *d = opendir(path);
        if (d)
        {
            struct dirent *de;
            while ((de = readdir(d)) != NULL)
            {
                char child[PATH_MAX];
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                RemoveTreeRecursive(child);
            }
            closedir(d);
        }
        rmdir(path);
    }
    else
    {
        unlink(path);
    }
}

static void EnsureDirTree (const char *path)
{
    char tmp[PATH_MAX];
    char *p;
    CopyStr(tmp, path, sizeof(tmp));
    for (p = tmp + 1; *p; p++)
    {
        if (*p == '/')
        {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void StripTrailingSlashes (char *p)
{
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        p[--n] = '\0';
}

/* Resolve a relative sub-path (e.g. "main/pak0.pak") case-insensitively under base. */
static int ResolveCaseInsensitive (const char *base, const char *rel, char *out, size_t out_sz)
{
    char cur[PATH_MAX];
    char segs[PATH_MAX];
    char *tok, *saveptr = NULL;

    if (!base || !base[0] || !rel || !rel[0])
        return 0;
    CopyStr(cur, base, sizeof(cur));
    StripTrailingSlashes(cur);
    CopyStr(segs, rel, sizeof(segs));

    tok = strtok_r(segs, "/\\", &saveptr);
    while (tok)
    {
        char direct[PATH_MAX];
        struct stat st;
        snprintf(direct, sizeof(direct), "%s/%s", cur, tok);
        if (stat(direct, &st) == 0)
        {
            CopyStr(cur, direct, sizeof(cur));
        }
        else
        {
            DIR *d = opendir(cur);
            struct dirent *de;
            int found = 0;
            if (!d) return 0;
            while ((de = readdir(d)) != NULL)
            {
                if (strcasecmp(de->d_name, tok) == 0)
                {
                    char next[PATH_MAX];
                    snprintf(next, sizeof(next), "%s/%s", cur, de->d_name);
                    CopyStr(cur, next, sizeof(cur));
                    found = 1;
                    break;
                }
            }
            closedir(d);
            if (!found) return 0;
        }
        tok = strtok_r(NULL, "/\\", &saveptr);
    }

    if (out && out_sz > 0)
        CopyStr(out, cur, out_sz);
    return 1;
}

static int HasKingpinData (const char *dir)
{
    char p[PATH_MAX];
    return ResolveCaseInsensitive(dir, "main/pak0.pak", p, sizeof(p)) && FileExists(p);
}

static void LinuxToWinePath (const char *linux_path, char *out, size_t out_sz)
{
    char resolved[PATH_MAX];
    const char *src = linux_path;
    size_t i = 0;

    if (realpath(linux_path, resolved))
        src = resolved;

    if (out_sz < 4) return;
    out[0] = 'Z';
    out[1] = ':';
    i = 2;
    for (; *src && i + 1 < out_sz; src++)
        out[i++] = (*src == '/') ? '\\' : *src;
    out[i] = '\0';
}

/* -------------------------------------------------------------------------
 * Runner & Game Folder Discovery (Steam, Proton, GE-Proton, Wine, Custom)
 * ------------------------------------------------------------------------- */
typedef enum {
    RUNNER_AUTO = 0,
    RUNNER_PROTON,
    RUNNER_WINE,
    RUNNER_CUSTOM
} kpx_runner_kind_t;

typedef struct {
    kpx_runner_kind_t kind;
    char label[128];
    char path[PATH_MAX];
    char steam_root[PATH_MAX];
} kpx_runner_t;

#define MAX_RUNNERS 24
#define MAX_BASES   64
#define MAX_MODS    128

static kpx_runner_t g_runners[MAX_RUNNERS];
static int          g_runner_count = 0;
static int          g_runner_idx   = 0;
static char         g_custom_runner[256] = "wine";

static char         g_launcher_dir[PATH_MAX];
static char         g_self_exe[PATH_MAX];
static char         g_game_root[PATH_MAX];
static char         g_saved_win_game_root[PATH_MAX] = "";
static char         g_latest_ver[32] = KPX_VERSION_STR;
static char         g_manifest_url[512] = KPX_UPDATE_MANIFEST_URL;
static char         g_beta_manifest_url[512] = KPX_BETA_MANIFEST_URL;
static kp_profile_t g_prof;
static int          g_prof_dirty = 0;
static time_t       g_active_prof_mtime_sec = 0;
static long         g_active_prof_mtime_nsec = 0;
static int          g_have_active_prof_mtime = 0;

static int          g_auto_update = 1;
static int          g_beta_branch = 0;
static char         g_installed_beta_sha[65] = "";
static int          g_close_after_launch = 1;

static char         g_bases[MAX_BASES][64];
static int          g_base_count = 0;
static int          g_base_idx   = 0;

typedef struct {
    char rel[64];
    char type[32];
    char author[64];
    int  enabled;
} kpx_pack_entry_t;

static kpx_pack_entry_t g_packs[MAX_MODS];
static int              g_pack_count = 0;

static void GetLauncherDir (void)
{
    ssize_t n = readlink("/proc/self/exe", g_self_exe, sizeof(g_self_exe) - 1);
    if (n > 0)
    {
        char *sl;
        g_self_exe[n] = '\0';
        CopyStr(g_launcher_dir, g_self_exe, sizeof(g_launcher_dir));
        sl = strrchr(g_launcher_dir, '/');
        if (sl) *sl = '\0';
    }
    else
    {
        if (!getcwd(g_launcher_dir, sizeof(g_launcher_dir)))
            CopyStr(g_launcher_dir, ".", sizeof(g_launcher_dir));
        snprintf(g_self_exe, sizeof(g_self_exe), "%s/kpx_launcher", g_launcher_dir);
    }
}

static int IsSeparateInstallDir (void)
{
    char a[PATH_MAX], b[PATH_MAX];
    const char *pa = realpath(g_launcher_dir, a) ? a : g_launcher_dir;
    const char *pb = realpath(g_game_root, b) ? b : g_game_root;
    return strcmp(pa, pb) != 0;
}

/*
 * Resolve effective writable root for active.cfg / kp_writedir.
 * Returns 1 if kp_writedir must be passed (separate install OR read-only basedir/launcher dir),
 * or 0 when g_game_root itself is writable and used in-place.
 */
static int ResolveEffectiveWriteDirLinux (char *out, size_t out_sz, int create_dirs)
{
    if (!out || out_sz == 0)
        return 0;
    out[0] = '\0';

    if (IsSeparateInstallDir())
    {
        if (IsDirWritableLinux(g_launcher_dir))
        {
            CopyStr(out, g_launcher_dir, out_sz);
            return 1;
        }
        if (GetXdgKpxDataDir(out, out_sz))
        {
            if (create_dirs)
                EnsureDirTree(out);
            return 1;
        }
        CopyStr(out, g_launcher_dir, out_sz);
        return 1;
    }

    if (g_game_root[0] && IsDirWritableLinux(g_game_root))
    {
        CopyStr(out, g_game_root, out_sz);
        return 0;
    }

    if (GetXdgKpxDataDir(out, out_sz))
    {
        if (create_dirs)
            EnsureDirTree(out);
        return 1;
    }

    CopyStr(out, g_game_root, out_sz);
    return 0;
}

static void GetProfileRootDir (char *out, size_t out_sz)
{
    ResolveEffectiveWriteDirLinux(out, out_sz, 0);
}

static int FindInPath (const char *prog, char *out, size_t out_sz)
{
    const char *env = getenv("PATH");
    char copy[4096], *tok, *sp = NULL;
    if (!env || !prog || !prog[0]) return 0;
    CopyStr(copy, env, sizeof(copy));
    tok = strtok_r(copy, ":", &sp);
    while (tok)
    {
        char cand[PATH_MAX];
        snprintf(cand, sizeof(cand), "%s/%s", tok, prog);
        if (ExecExists(cand))
        {
            CopyStr(out, cand, out_sz);
            return 1;
        }
        tok = strtok_r(NULL, ":", &sp);
    }
    return 0;
}

static void AddRunnerUnique (kpx_runner_kind_t kind, const char *label, const char *path, const char *steam_root)
{
    int i;
    if (g_runner_count >= MAX_RUNNERS) return;
    for (i = 0; i < g_runner_count; i++)
    {
        if (g_runners[i].kind == kind && strcmp(g_runners[i].path, path) == 0)
            return;
    }
    g_runners[g_runner_count].kind = kind;
    CopyStr(g_runners[g_runner_count].label, label, sizeof(g_runners[0].label));
    CopyStr(g_runners[g_runner_count].path, path, sizeof(g_runners[0].path));
    CopyStr(g_runners[g_runner_count].steam_root, steam_root ? steam_root : "", sizeof(g_runners[0].steam_root));
    g_runner_count++;
}

static void ScanProtonDir (const char *parent_dir, const char *steam_root)
{
    DIR *d = opendir(parent_dir);
    struct dirent *de;
    if (!d) return;
    while ((de = readdir(d)) != NULL)
    {
        char cand[PATH_MAX], label[128];
        if (de->d_name[0] == '.') continue;
        if (!StrContainsCI(de->d_name, "proton")) continue;
        snprintf(cand, sizeof(cand), "%s/%s/proton", parent_dir, de->d_name);
        if (FileExists(cand))
        {
            snprintf(label, sizeof(label), "Proton: %s", de->d_name);
            AddRunnerUnique(RUNNER_PROTON, label, cand, steam_root);
        }
    }
    closedir(d);
}

static void AddSteamLibUnique (char libs[][PATH_MAX], int *lib_count, int max_libs, const char *path)
{
    char realp[PATH_MAX];
    const char *p;
    int i;

    if (!path || !path[0] || !DirExists(path))
        return;
    p = realpath(path, realp) ? realp : path;
    for (i = 0; i < *lib_count; i++)
    {
        if (strcmp(libs[i], p) == 0)
            return;
    }
    if (*lib_count < max_libs)
        CopyStr(libs[(*lib_count)++], p, PATH_MAX);
}

static void ParseLibraryFoldersVdf (const char *vdf_path, char libs[][PATH_MAX], int *lib_count, int max_libs)
{
    FILE *fp = fopen(vdf_path, "r");
    char line[1024];

    if (!fp)
        return;
    while (fgets(line, sizeof(line), fp))
    {
        char *p = strstr(line, "\"path\"");
        char *end;
        char lp[PATH_MAX];
        size_t i = 0;
        if (!p)
            continue;
        p += 6;
        p = strchr(p, '"');
        if (!p)
            continue;
        p++;
        end = p;
        while (*end && *end != '"')
        {
            if (*end == '\\' && end[1] == '\\')
            {
                if (i + 1 < sizeof(lp)) lp[i++] = '/';
                end += 2;
            }
            else
            {
                if (i + 1 < sizeof(lp)) lp[i++] = *end;
                end++;
            }
        }
        if (*end != '"' || i == 0)
            continue;
        lp[i] = '\0';
        StripTrailingSlashes(lp);
        AddSteamLibUnique(libs, lib_count, max_libs, lp);
    }
    fclose(fp);
}

static void ScanSteamMediaMount (const char *mount_dir, char libs[][PATH_MAX], int *lib_count, int max_libs)
{
    char cand[PATH_MAX];
    if (!mount_dir || !mount_dir[0] || !DirExists(mount_dir))
        return;
    snprintf(cand, sizeof(cand), "%s/steamapps", mount_dir);
    if (DirExists(cand))
        AddSteamLibUnique(libs, lib_count, max_libs, mount_dir);
    snprintf(cand, sizeof(cand), "%s/SteamLibrary/steamapps", mount_dir);
    if (DirExists(cand))
    {
        snprintf(cand, sizeof(cand), "%s/SteamLibrary", mount_dir);
        AddSteamLibUnique(libs, lib_count, max_libs, cand);
    }
}

static void CollectSteamLibraries (char libs[][PATH_MAX], int *lib_count, int max_libs, char steam_roots[][PATH_MAX], int *root_count, int max_roots)
{
    const char *home = getenv("HOME");
    const char *media_root = getenv("KPX_STEAM_MEDIA_ROOT");
    const char *candidates[4];
    int ci, ncand = 0;
    char buf0[PATH_MAX], buf1[PATH_MAX], buf2[PATH_MAX], buf3[PATH_MAX];

    *lib_count = 0;
    *root_count = 0;

    if (home && home[0])
    {
        snprintf(buf0, sizeof(buf0), "%s/.local/share/Steam", home);
        snprintf(buf1, sizeof(buf1), "%s/.steam/steam", home);
        snprintf(buf2, sizeof(buf2), "%s/.steam/root", home);
        snprintf(buf3, sizeof(buf3), "%s/.var/app/com.valvesoftware.Steam/.local/share/Steam", home);
        candidates[ncand++] = buf0;
        candidates[ncand++] = buf1;
        candidates[ncand++] = buf2;
        candidates[ncand++] = buf3;

        for (ci = 0; ci < ncand; ci++)
        {
            char realb[PATH_MAX], vdf[PATH_MAX];
            const char *sr;
            int i, dup = 0;
            if (!DirExists(candidates[ci])) continue;
            sr = realpath(candidates[ci], realb) ? realb : candidates[ci];
            for (i = 0; i < *root_count; i++)
                if (strcmp(steam_roots[i], sr) == 0) { dup = 1; break; }
            if (!dup && *root_count < max_roots)
                CopyStr(steam_roots[(*root_count)++], sr, PATH_MAX);

            AddSteamLibUnique(libs, lib_count, max_libs, sr);

            /* Parse libraryfolders.vdf (both steamapps/ and config/) for secondary drives & SD cards */
            snprintf(vdf, sizeof(vdf), "%s/steamapps/libraryfolders.vdf", sr);
            ParseLibraryFoldersVdf(vdf, libs, lib_count, max_libs);
            snprintf(vdf, sizeof(vdf), "%s/config/libraryfolders.vdf", sr);
            ParseLibraryFoldersVdf(vdf, libs, lib_count, max_libs);
        }
    }

    /* Steam Deck SD cards: /run/media/<mount> (SteamOS 3.4) and /run/media/<user>/<mount> (SteamOS 3.5+) */
    if (!media_root || !media_root[0])
        media_root = "/run/media";
    if (DirExists(media_root))
    {
        DIR *md = opendir(media_root);
        if (md)
        {
            struct dirent *de;
            while ((de = readdir(md)) != NULL)
            {
                char sub1[PATH_MAX];
                if (de->d_name[0] == '.') continue;
                snprintf(sub1, sizeof(sub1), "%s/%s", media_root, de->d_name);
                if (!DirExists(sub1)) continue;
                ScanSteamMediaMount(sub1, libs, lib_count, max_libs);

                /* Check 1 level deeper for /run/media/<user>/<volume> */
                {
                    DIR *ud = opendir(sub1);
                    if (ud)
                    {
                        struct dirent *ude;
                        while ((ude = readdir(ud)) != NULL)
                        {
                            char sub2[PATH_MAX];
                            if (ude->d_name[0] == '.') continue;
                            snprintf(sub2, sizeof(sub2), "%s/%s", sub1, ude->d_name);
                            if (DirExists(sub2))
                                ScanSteamMediaMount(sub2, libs, lib_count, max_libs);
                        }
                        closedir(ud);
                    }
                }
            }
            closedir(md);
        }
    }
}

static void DiscoverRunners (void)
{
    char libs[16][PATH_MAX], roots[8][PATH_MAX];
    int nlibs = 0, nroots = 0, i;
    char binp[PATH_MAX];

    g_runner_count = 0;
    AddRunnerUnique(RUNNER_AUTO, "Auto (Steam Proton / Wine)", "auto", "");

    CollectSteamLibraries(libs, &nlibs, 16, roots, &nroots, 8);
    for (i = 0; i < nlibs; i++)
    {
        char common[PATH_MAX];
        snprintf(common, sizeof(common), "%s/steamapps/common", libs[i]);
        ScanProtonDir(common, nroots > 0 ? roots[0] : libs[i]);
    }
    for (i = 0; i < nroots; i++)
    {
        char compat[PATH_MAX];
        snprintf(compat, sizeof(compat), "%s/compatibilitytools.d", roots[i]);
        ScanProtonDir(compat, roots[i]);
    }
    {
        const char *home = getenv("HOME");
        if (home && home[0])
        {
            char ge[PATH_MAX];
            snprintf(ge, sizeof(ge), "%s/.steam/root/compatibilitytools.d", home);
            ScanProtonDir(ge, nroots > 0 ? roots[0] : "");
        }
    }

    if (FindInPath("umu-run", binp, sizeof(binp)))
        AddRunnerUnique(RUNNER_WINE, "umu-run (Proton bridge)", binp, "");
    if (FindInPath("wine", binp, sizeof(binp)))
        AddRunnerUnique(RUNNER_WINE, "System Wine (wine)", binp, "");
    if (FindInPath("wine64", binp, sizeof(binp)))
        AddRunnerUnique(RUNNER_WINE, "System Wine64 (wine64)", binp, "");

    AddRunnerUnique(RUNNER_CUSTOM, "Custom runner command...", "custom", "");
}

static const kpx_runner_t *ResolveEffectiveRunner (void)
{
    int i;
    if (g_runner_idx < 0 || g_runner_idx >= g_runner_count)
        g_runner_idx = 0;
    if (g_runners[g_runner_idx].kind != RUNNER_AUTO)
        return &g_runners[g_runner_idx];

    /* Auto mode: if Steam Kingpin install or Proton available, prefer Proton Experimental / newest Proton */
    {
        int prefer_proton = StrContainsCI(g_game_root, "steamapps");
        int best_proton = -1;
        for (i = 1; i < g_runner_count; i++)
        {
            if (g_runners[i].kind != RUNNER_PROTON) continue;
            if (best_proton < 0) best_proton = i;
            if (StrContainsCI(g_runners[i].label, "Experimental"))
            {
                best_proton = i;
                break;
            }
            if (strcmp(g_runners[i].label, g_runners[best_proton].label) > 0)
                best_proton = i;
        }
        if (prefer_proton && best_proton >= 0)
            return &g_runners[best_proton];
        for (i = 1; i < g_runner_count; i++)
            if (g_runners[i].kind == RUNNER_WINE)
                return &g_runners[i];
        if (best_proton >= 0)
            return &g_runners[best_proton];
    }
    return &g_runners[g_runner_count - 1]; /* Custom fallback */
}

static int IsWindowsStylePath (const char *p)
{
    if (!p || !p[0])
        return 0;
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/' || p[2] == '\0'))
        return 1;
    if (p[0] == '\\' && p[1] == '\\')
        return 1;
    return 0;
}

static void GetLauncherIniWritePathLinux (char *out, size_t out_sz)
{
    char dir[PATH_MAX];
    if (IsDirWritableLinux(g_launcher_dir))
    {
        snprintf(out, out_sz, "%s/kpx_launcher.ini", g_launcher_dir);
        return;
    }
    if (GetXdgKpxDataDir(dir, sizeof(dir)))
    {
        EnsureDirTree(dir);
        snprintf(out, out_sz, "%s/kpx_launcher.ini", dir);
        return;
    }
    snprintf(out, out_sz, "%s/kpx_launcher.ini", g_launcher_dir);
}

static void SaveLauncherIni (void)
{
    char ini[PATH_MAX], tmp[PATH_MAX];
    FILE *fp;
    int ok;

    GetLauncherIniWritePathLinux(ini, sizeof(ini));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", ini, (long)getpid());
    fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "[launcher]\n");
    fprintf(fp, "game_root=%s\n", g_game_root);
    if (g_game_root[0])
        fprintf(fp, "game_root_linux=%s\n", g_game_root);
    if (g_saved_win_game_root[0])
        fprintf(fp, "game_root_win=%s\n", g_saved_win_game_root);
    if (g_latest_ver[0] && KPX_ParseSemVer(g_latest_ver, NULL, NULL, NULL))
        fprintf(fp, "latest_version=%s\n", g_latest_ver);
    fprintf(fp, "runner=%s\n", (g_runner_idx >= 0 && g_runner_idx < g_runner_count) ? g_runners[g_runner_idx].path : "auto");
    fprintf(fp, "custom_runner=%s\n", g_custom_runner);
    fprintf(fp, "auto_update=%d\n", g_auto_update ? 1 : 0);
    fprintf(fp, "beta_branch=%d\n", g_beta_branch ? 1 : 0);
    if (g_installed_beta_sha[0])
        fprintf(fp, "installed_beta_sha=%s\n", g_installed_beta_sha);
    fprintf(fp, "close_after_launch=%d\n", g_close_after_launch ? 1 : 0);
    ok = (fflush(fp) == 0 && !ferror(fp));
    if (fclose(fp) != 0)
        ok = 0;
    if (ok)
        AtomicCommitFilePosix(tmp, ini);
    else
        unlink(tmp);
}

static int ParseLauncherIniFileLinux (const char *ini_path)
{
    char line[PATH_MAX + 128], section[64], cand_root[PATH_MAX], cand_linux[PATH_MAX];
    FILE *fp;
    int saw_kv_or_sec = 0;

    if (!ini_path || !ini_path[0])
        return 0;
    RecoverZeroByteFileFromBakPosix(ini_path);
    fp = fopen(ini_path, "r");
    if (!fp)
        return 0;

    section[0] = '\0';
    cand_root[0] = '\0';
    cand_linux[0] = '\0';

    while (fgets(line, sizeof(line), fp))
    {
        char *eq;
        size_t len;

        TrimStr(line);
        if (!line[0] || line[0] == '#' || line[0] == ';' || (line[0] == '/' && line[1] == '/'))
            continue;

        len = strlen(line);
        if (line[0] == '[' && len >= 3 && line[len - 1] == ']')
        {
            size_t slen = len - 2;
            if (slen >= sizeof(section)) slen = sizeof(section) - 1;
            memcpy(section, line + 1, slen);
            section[slen] = '\0';
            TrimStr(section);
            saw_kv_or_sec = 1;
            continue;
        }

        eq = strchr(line, '=');
        if (!eq)
        {
            /* Legacy bare line-1 path (from older Windows kpx_launcher.ini) */
            if (!saw_kv_or_sec)
            {
                if (IsWindowsStylePath(line))
                    CopyStr(g_saved_win_game_root, line, sizeof(g_saved_win_game_root));
                else if (line[0] == '/')
                    CopyStr(cand_root, line, sizeof(cand_root));
            }
            continue;
        }

        saw_kv_or_sec = 1;
        {
            char key[64], val[PATH_MAX];
            size_t klen = (size_t)(eq - line), vlen;
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, line, klen);
            key[klen] = '\0';
            TrimStr(key);

            CopyStr(val, eq + 1, sizeof(val));
            TrimStr(val);
            vlen = strlen(val);
            if (vlen >= 2 && val[0] == '"' && val[vlen - 1] == '"')
            {
                memmove(val, val + 1, vlen - 2);
                val[vlen - 2] = '\0';
            }

            if (section[0] &&
                strcasecmp(section, "launcher") != 0 &&
                strcasecmp(section, "general") != 0 &&
                strcasecmp(section, "linux") != 0 &&
                strcasecmp(section, "windows") != 0)
                continue;

            if (strcasecmp(key, "game_root_linux") == 0 && val[0])
            {
                CopyStr(cand_linux, val, sizeof(cand_linux));
                StripTrailingSlashes(cand_linux);
            }
            else if (strcasecmp(key, "game_root_win") == 0 && val[0])
            {
                CopyStr(g_saved_win_game_root, val, sizeof(g_saved_win_game_root));
            }
            else if (strcasecmp(key, "game_root") == 0 && val[0])
            {
                if (IsWindowsStylePath(val))
                    CopyStr(g_saved_win_game_root, val, sizeof(g_saved_win_game_root));
                else
                {
                    CopyStr(cand_root, val, sizeof(cand_root));
                    StripTrailingSlashes(cand_root);
                }
            }
            else if (strcasecmp(key, "latest_version") == 0 &&
                     KPX_ParseSemVer(val, NULL, NULL, NULL))
            {
                CopyStr(g_latest_ver, val, sizeof(g_latest_ver));
            }
            else if (strcasecmp(key, "runner") == 0 && val[0])
            {
                int i;
                for (i = 0; i < g_runner_count; i++)
                {
                    if (strcmp(g_runners[i].path, val) == 0)
                    {
                        g_runner_idx = i;
                        break;
                    }
                }
            }
            else if (strcasecmp(key, "custom_runner") == 0 && val[0])
            {
                CopyStr(g_custom_runner, val, sizeof(g_custom_runner));
            }
            else if (strcasecmp(key, "auto_update") == 0)
            {
                g_auto_update = (atoi(val) != 0) ? 1 : 0;
            }
            else if (strcasecmp(key, "beta_branch") == 0)
            {
                g_beta_branch = (atoi(val) != 0) ? 1 : 0;
            }
            else if (strcasecmp(key, "installed_beta_sha") == 0 && strlen(val) == 64)
            {
                CopyStr(g_installed_beta_sha, val, sizeof(g_installed_beta_sha));
            }
            else if (strcasecmp(key, "close_after_launch") == 0)
            {
                g_close_after_launch = (atoi(val) != 0) ? 1 : 0;
            }
        }
    }
    fclose(fp);

    if (cand_linux[0])
    {
        CopyStr(g_game_root, cand_linux, sizeof(g_game_root));
        return 1;
    }
    if (cand_root[0])
    {
        CopyStr(g_game_root, cand_root, sizeof(g_game_root));
        return 1;
    }
    return 0;
}

static int LoadLauncherIni (void)
{
    char xdg_dir[PATH_MAX], xdg_ini[PATH_MAX], xdg_bak[PATH_MAX], local_ini[PATH_MAX];
    int ldir_writable = IsDirWritableLinux(g_launcher_dir);

    snprintf(local_ini, sizeof(local_ini), "%s/kpx_launcher.ini", g_launcher_dir);
    if (!ldir_writable && GetXdgKpxDataDir(xdg_dir, sizeof(xdg_dir)))
    {
        snprintf(xdg_ini, sizeof(xdg_ini), "%s/kpx_launcher.ini", xdg_dir);
        snprintf(xdg_bak, sizeof(xdg_bak), "%s/kpx_launcher.ini.bak", xdg_dir);
        if (FileExists(xdg_ini) || FileExists(xdg_bak))
            return ParseLauncherIniFileLinux(xdg_ini);
    }

    if (FileExists(local_ini))
        return ParseLauncherIniFileLinux(local_ini);
    {
        char local_bak[PATH_MAX];
        snprintf(local_bak, sizeof(local_bak), "%s.bak", local_ini);
        if (FileExists(local_bak))
            return ParseLauncherIniFileLinux(local_ini);
    }

    if (ldir_writable && GetXdgKpxDataDir(xdg_dir, sizeof(xdg_dir)))
    {
        snprintf(xdg_ini, sizeof(xdg_ini), "%s/kpx_launcher.ini", xdg_dir);
        if (FileExists(xdg_ini))
            return ParseLauncherIniFileLinux(xdg_ini);
    }
    return 0;
}

static void DetectInitialGameRoot (void)
{
    char libs[16][PATH_MAX], roots[8][PATH_MAX];
    int nlibs = 0, nroots = 0, i;
    const char *home = getenv("HOME");
    char cwd[PATH_MAX];

    if (LoadLauncherIni() && HasKingpinData(g_game_root))
        return;

    if (HasKingpinData(g_launcher_dir))
    {
        CopyStr(g_game_root, g_launcher_dir, sizeof(g_game_root));
        return;
    }
    if (getcwd(cwd, sizeof(cwd)) && HasKingpinData(cwd))
    {
        CopyStr(g_game_root, cwd, sizeof(g_game_root));
        return;
    }

    CollectSteamLibraries(libs, &nlibs, 16, roots, &nroots, 8);
    for (i = 0; i < nlibs; i++)
    {
        char cand[PATH_MAX];
        if (ResolveCaseInsensitive(libs[i], "steamapps/common/Kingpin", cand, sizeof(cand)) &&
            HasKingpinData(cand))
        {
            CopyStr(g_game_root, cand, sizeof(g_game_root));
            return;
        }
    }

    if (home && home[0])
    {
        const char *subs[] = {
            "Games/Kingpin", "Games/kingpin", "games/kingpin",
            "GOG Games/Kingpin - Life of Crime", "GOG Games/Kingpin",
            ".wine/drive_c/Games/Kingpin", ".wine/drive_c/Games/kingpin",
            ".wine/drive_c/GOG Games/Kingpin - Life of Crime",
            ".wine/drive_c/Program Files (x86)/Kingpin",
            ".wine/drive_c/Program Files/Kingpin",
            NULL
        };
        for (i = 0; subs[i]; i++)
        {
            char cand[PATH_MAX];
            snprintf(cand, sizeof(cand), "%s/%s", home, subs[i]);
            if (HasKingpinData(cand))
            {
                CopyStr(g_game_root, cand, sizeof(g_game_root));
                return;
            }
        }
    }

    if (!g_game_root[0])
        CopyStr(g_game_root, g_launcher_dir, sizeof(g_game_root));
}

/* -------------------------------------------------------------------------
 * Base Mods, Asset Packs & Profiles (shared format with Windows launcher)
 * ------------------------------------------------------------------------- */
static int DirHasGameDll (const char *dir)
{
    char p[PATH_MAX];
    return ResolveCaseInsensitive(dir, "gamex86.dll", p, sizeof(p))
        || ResolveCaseInsensitive(dir, "gamex86_kpx.dll", p, sizeof(p));
}

static int DirHasModAssets (const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    if (!d) return 0;
    while ((de = readdir(d)) != NULL)
    {
        const char *n = de->d_name;
        size_t len = strlen(n);
        if (n[0] == '.') continue;
        if (len > 4 && strcasecmp(n + len - 4, ".pak") == 0) { closedir(d); return 1; }
        if (strcasecmp(n, "maps") == 0 || strcasecmp(n, "models") == 0 || strcasecmp(n, "textures") == 0
            || strcasecmp(n, "sound") == 0 || strcasecmp(n, "pics") == 0 || strcasecmp(n, "hires") == 0
            || strcasecmp(n, "mod.ini") == 0)
        {
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

static void ReadModIniAuthor (const char *dir, char *out, size_t out_sz)
{
    char p[PATH_MAX], line[256];
    FILE *fp;
    out[0] = '\0';
    if (!ResolveCaseInsensitive(dir, "mod.ini", p, sizeof(p))) return;
    fp = fopen(p, "r");
    if (!fp) return;
    while (fgets(line, sizeof(line), fp))
    {
        TrimStr(line);
        if (strncasecmp(line, "author=", 7) == 0 || strncasecmp(line, "contributor=", 12) == 0)
        {
            const char *eq = strchr(line, '=');
            if (eq && eq[1])
            {
                CopyStr(out, eq + 1, out_sz);
                TrimStr(out);
                break;
            }
        }
    }
    fclose(fp);
}

static void AddBaseUnique (const char *name)
{
    int i;
    if (!name || !name[0] || g_base_count >= MAX_BASES) return;
    for (i = 0; i < g_base_count; i++)
        if (strcasecmp(g_bases[i], name) == 0) return;
    CopyStr(g_bases[g_base_count++], name, sizeof(g_bases[0]));
}

static void AddPackUnique (const char *rel, const char *type, const char *author)
{
    int i;
    if (!rel || !rel[0] || g_pack_count >= MAX_MODS) return;
    for (i = 0; i < g_pack_count; i++)
        if (strcasecmp(g_packs[i].rel, rel) == 0) return;
    CopyStr(g_packs[g_pack_count].rel, rel, sizeof(g_packs[0].rel));
    CopyStr(g_packs[g_pack_count].type, type, sizeof(g_packs[0].type));
    CopyStr(g_packs[g_pack_count].author, (author && author[0]) ? author : "Community", sizeof(g_packs[0].author));
    g_packs[g_pack_count].enabled = 0;
    g_pack_count++;
}

#define KPX_PACK_PRECEDENCE_HINT \
    "Check packs to stack in priority order (Bottom Wins: lower packs override higher ones via kp_packdirs)."

static int NormalizePackRelCandidate (const char *rel_in, char *out_rel, size_t out_sz)
{
    char tmp[128];
    size_t i = 0, len;
    const char *slash;

    if (!rel_in || !rel_in[0] || !out_rel || out_sz == 0)
        return 0;

    for (; rel_in[i] && i + 1 < sizeof(tmp); i++)
        tmp[i] = (rel_in[i] == '\\') ? '/' : rel_in[i];
    if (rel_in[i])
        return 0;
    tmp[i] = '\0';

    while (tmp[0] == '/')
        memmove(tmp, tmp + 1, strlen(tmp));
    len = strlen(tmp);
    while (len > 0 && tmp[len - 1] == '/')
        tmp[--len] = '\0';
    if (!tmp[0] || strstr(tmp, "..") != NULL)
        return 0;

    slash = strchr(tmp, '/');
    if (slash)
    {
        /* Only packs/<name> is allowed with a single slash, matching files.c kp_packdirs rules. */
        if (strncasecmp(tmp, "packs/", 6) != 0)
            return 0;
        if (!tmp[6] || strchr(tmp + 6, '/') != NULL)
            return 0;
        if (tmp[6] == '.')
            return 0;
        snprintf(out_rel, out_sz, "packs/%s", tmp + 6);
        return 1;
    }

    if (tmp[0] == '.' || strcasecmp(tmp, "main") == 0 || strcasecmp(tmp, "packs") == 0)
        return 0;
    CopyStr(out_rel, tmp, out_sz);
    return 1;
}

static int ResolvePickedPackRelPath (const char *picked, char *out_rel, size_t out_sz)
{
    char real_pick[PATH_MAX], write_root[PATH_MAX];
    const char *cand_roots[3];
    int nroots = 0, r;

    if (!picked || !picked[0] || !out_rel || out_sz == 0)
        return 0;

    if (!realpath(picked, real_pick))
    {
        CopyStr(real_pick, picked, sizeof(real_pick));
        StripTrailingSlashes(real_pick);
    }

    if (g_game_root[0])
        cand_roots[nroots++] = g_game_root;
    if (ResolveEffectiveWriteDirLinux(write_root, sizeof(write_root), 0) && write_root[0])
        cand_roots[nroots++] = write_root;
    if (g_launcher_dir[0])
        cand_roots[nroots++] = g_launcher_dir;

    for (r = 0; r < nroots; r++)
    {
        char real_root[PATH_MAX];
        size_t rlen;
        if (!realpath(cand_roots[r], real_root))
        {
            CopyStr(real_root, cand_roots[r], sizeof(real_root));
            StripTrailingSlashes(real_root);
        }
        rlen = strlen(real_root);
        if (rlen > 0 && strncmp(real_pick, real_root, rlen) == 0 && real_pick[rlen] == '/')
        {
            if (NormalizePackRelCandidate(real_pick + rlen + 1, out_rel, out_sz))
                return 1;
        }
    }
    return 0;
}

static void SyncPacksToProfile (void);

static int AddPackFromPickedDir (const char *picked, char *out_rel, size_t out_rel_sz, char *err, size_t err_sz)
{
    char rel[64], author[64];
    int i, found = -1;

    if (out_rel && out_rel_sz > 0)
        out_rel[0] = '\0';
    if (err && err_sz > 0)
        err[0] = '\0';

    if (!ResolvePickedPackRelPath(picked, rel, sizeof(rel)))
    {
        if (err && err_sz > 0)
            snprintf(err, err_sz, "Pack folder must be a subfolder or packs/<name> inside Kingpin folder.");
        return 0;
    }

    for (i = 0; i < g_pack_count; i++)
    {
        if (strcasecmp(g_packs[i].rel, rel) == 0)
        {
            found = i;
            break;
        }
    }
    if (found >= 0)
    {
        g_packs[found].enabled = 1;
    }
    else
    {
        author[0] = '\0';
        ReadModIniAuthor(picked, author, sizeof(author));
        AddPackUnique(rel, strncasecmp(rel, "packs/", 6) == 0 ? "Asset Pack" : "Custom Pack",
                      author[0] ? author : "User");
        if (g_pack_count > 0 && strcasecmp(g_packs[g_pack_count - 1].rel, rel) == 0)
            g_packs[g_pack_count - 1].enabled = 1;
    }

    SyncPacksToProfile();
    g_prof_dirty = 1;
    if (out_rel && out_rel_sz > 0)
        CopyStr(out_rel, rel, out_rel_sz);
    return 1;
}

static void ScanBasesAndPacks (void)
{
    char write_root[PATH_MAX];
    const char *roots[3];
    int nroots = 1, r, i;

    g_base_count = 0;
    g_pack_count = 0;
    AddBaseUnique("main");

    roots[0] = g_game_root;
    if (ResolveEffectiveWriteDirLinux(write_root, sizeof(write_root), 0) &&
        strcmp(write_root, g_game_root) != 0)
        roots[nroots++] = write_root;
    if (IsSeparateInstallDir() && strcmp(g_launcher_dir, write_root) != 0)
        roots[nroots++] = g_launcher_dir;

    /* First preserve any already-configured packs in profile order */
    for (i = 0; i < g_prof.num_packs; i++)
    {
        AddPackUnique(g_prof.pack_dirs[i], "Asset Pack", "Custom");
        if (g_pack_count > 0)
            g_packs[g_pack_count - 1].enabled = g_prof.pack_enabled[i] ? 1 : 0;
    }

    for (r = 0; r < nroots; r++)
    {
        DIR *d = opendir(roots[r]);
        struct dirent *de;
        if (!d) continue;
        while ((de = readdir(d)) != NULL)
        {
            char sub[PATH_MAX], author[64];
            if (de->d_name[0] == '.') continue;
            if (strcasecmp(de->d_name, "main") == 0 || strcasecmp(de->d_name, "packs") == 0
                || strcasecmp(de->d_name, "profiles") == 0
                || strcasecmp(de->d_name, "scrnshot") == 0 || strcasecmp(de->d_name, "demos") == 0
                || strcasecmp(de->d_name, "save") == 0 || strcasecmp(de->d_name, "docs") == 0)
                continue;
            snprintf(sub, sizeof(sub), "%s/%s", roots[r], de->d_name);
            if (!DirExists(sub)) continue;
            ReadModIniAuthor(sub, author, sizeof(author));
            if (DirHasGameDll(sub))
            {
                AddBaseUnique(de->d_name);
                AddPackUnique(de->d_name, "Gameplay Mod", author);
            }
            else if (DirHasModAssets(sub))
            {
                AddPackUnique(de->d_name, "Asset Pack", author);
            }
        }
        closedir(d);
    }

    /* Scan <root>/packs/ (matching engine files.c and Win32 launcher) */
    for (r = 0; r < nroots; r++)
    {
        char pdir[PATH_MAX];
        DIR *d;
        struct dirent *de;
        if (!ResolveCaseInsensitive(roots[r], "packs", pdir, sizeof(pdir))) continue;
        d = opendir(pdir);
        if (!d) continue;
        while ((de = readdir(d)) != NULL)
        {
            char sub[PATH_MAX], rel[64], author[64];
            if (de->d_name[0] == '.') continue;
            snprintf(sub, sizeof(sub), "%s/%s", pdir, de->d_name);
            if (!DirExists(sub)) continue;
            snprintf(rel, sizeof(rel), "packs/%s", de->d_name);
            ReadModIniAuthor(sub, author, sizeof(author));
            AddPackUnique(rel, "Asset Pack", author);
        }
        closedir(d);
    }

    g_base_idx = 0;
    for (i = 0; i < g_base_count; i++)
    {
        if (strcasecmp(g_bases[i], g_prof.gamedir) == 0)
        {
            g_base_idx = i;
            break;
        }
    }
}

static void SyncPacksToProfile (void)
{
    int i;
    g_prof.num_packs = 0;
    for (i = 0; i < g_pack_count && g_prof.num_packs < KP_MAX_PACKS; i++)
    {
        CopyStr(g_prof.pack_dirs[g_prof.num_packs], g_packs[i].rel, sizeof(g_prof.pack_dirs[0]));
        g_prof.pack_enabled[g_prof.num_packs] = g_packs[i].enabled ? 1 : 0;
        g_prof.num_packs++;
    }
    KP_ProfileNormalize(&g_prof);
}

static void ActiveProfilePath (char *out_full, size_t full_sz, char *out_rel, size_t rel_sz, int create_dirs)
{
    char root[PATH_MAX], pdir[PATH_MAX];
    const char *gd = g_prof.gamedir[0] ? g_prof.gamedir : "main";
    ResolveEffectiveWriteDirLinux(root, sizeof(root), create_dirs);
    snprintf(pdir, sizeof(pdir), "%s/%s/profiles", root, gd);
    if (create_dirs) EnsureDirTree(pdir);
    snprintf(out_full, full_sz, "%s/active.cfg", pdir);
    if (out_rel && rel_sz > 0)
        CopyStr(out_rel, "profiles/active.cfg", rel_sz);
}

static int StatProfileMtime (const char *path, time_t *out_sec, long *out_nsec)
{
    struct stat st;
    if (!path || !path[0] || stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return 0;
    *out_sec = st.st_mtim.tv_sec;
    *out_nsec = st.st_mtim.tv_nsec;
    return 1;
}

static int MtimeIsNewer (time_t a_sec, long a_nsec, time_t b_sec, long b_nsec)
{
    if (a_sec != b_sec)
        return a_sec > b_sec;
    return a_nsec > b_nsec;
}

static void ScanProfilesUnderRoot (const char *root, char *best_path, size_t best_sz,
                                   time_t *best_sec, long *best_nsec, int *have_best)
{
    char probe[PATH_MAX];
    time_t sec = 0;
    long nsec = 0;
    DIR *d;
    struct dirent *de;

    if (!root || !root[0])
        return;

    snprintf(probe, sizeof(probe), "%s/main/profiles/active.cfg", root);
    if (StatProfileMtime(probe, &sec, &nsec))
    {
        if (!*have_best || MtimeIsNewer(sec, nsec, *best_sec, *best_nsec))
        {
            CopyStr(best_path, probe, best_sz);
            *best_sec = sec;
            *best_nsec = nsec;
            *have_best = 1;
        }
    }

    d = opendir(root);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL)
    {
        if (de->d_name[0] == '.' || strcasecmp(de->d_name, "main") == 0)
            continue;
        snprintf(probe, sizeof(probe), "%s/%s/profiles/active.cfg", root, de->d_name);
        if (StatProfileMtime(probe, &sec, &nsec))
        {
            if (!*have_best || MtimeIsNewer(sec, nsec, *best_sec, *best_nsec))
            {
                CopyStr(best_path, probe, best_sz);
                *best_sec = sec;
                *best_nsec = nsec;
                *have_best = 1;
            }
        }
    }
    closedir(d);
}

static int FindNewestActiveProfile (char *best_path, size_t best_sz, time_t *out_sec, long *out_nsec)
{
    char root[PATH_MAX];
    int have_best = 0;

    if (!best_path || best_sz == 0 || !out_sec || !out_nsec)
        return 0;
    best_path[0] = '\0';
    *out_sec = 0;
    *out_nsec = 0;

    GetProfileRootDir(root, sizeof(root));
    ScanProfilesUnderRoot(root, best_path, best_sz, out_sec, out_nsec, &have_best);
    if (!have_best && g_game_root[0] && strcmp(root, g_game_root) != 0)
        ScanProfilesUnderRoot(g_game_root, best_path, best_sz, out_sec, out_nsec, &have_best);
    return have_best;
}

static void RecordActiveProfileMtime (void)
{
    char best_path[PATH_MAX];
    time_t sec = 0;
    long nsec = 0;

    if (FindNewestActiveProfile(best_path, sizeof(best_path), &sec, &nsec))
    {
        g_active_prof_mtime_sec = sec;
        g_active_prof_mtime_nsec = nsec;
        g_have_active_prof_mtime = 1;
    }
    else
    {
        g_active_prof_mtime_sec = 0;
        g_active_prof_mtime_nsec = 0;
        g_have_active_prof_mtime = 0;
    }
}

static int SaveLauncherStateProfile (void)
{
    char root[PATH_MAX], mdir[PATH_MAX], mfile[PATH_MAX];
    const char *gd = g_prof.gamedir[0] ? g_prof.gamedir : "main";
    int ok;

    if (!g_game_root[0] && !g_launcher_dir[0])
        return 0;

    ResolveEffectiveWriteDirLinux(root, sizeof(root), 1);
    snprintf(mdir, sizeof(mdir), "%s/main/profiles", root);
    EnsureDirTree(mdir);
    snprintf(mfile, sizeof(mfile), "%s/active.cfg", mdir);
    ok = SaveProfileAtomicPosix(&g_prof, mfile);

    if (strcasecmp(gd, "main") != 0)
    {
        char gdir_p[PATH_MAX], gfile[PATH_MAX];
        snprintf(gdir_p, sizeof(gdir_p), "%s/%s/profiles", root, gd);
        EnsureDirTree(gdir_p);
        snprintf(gfile, sizeof(gfile), "%s/active.cfg", gdir_p);
        if (!SaveProfileAtomicPosix(&g_prof, gfile))
            ok = 0;
    }

    if (ok)
    {
        g_prof_dirty = 0;
        RecordActiveProfileMtime();
    }
    return ok;
}

static void LoadStartupProfile (void)
{
    char prof_full[PATH_MAX];
    time_t sec = 0;
    long nsec = 0;
    int have_best;

    KP_ProfileInitPreset(&g_prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    have_best = FindNewestActiveProfile(prof_full, sizeof(prof_full), &sec, &nsec);
    if (have_best)
        LoadProfileWithRecoveryPosix(&g_prof, prof_full);
    if (!g_prof.gamedir[0])
        CopyStr(g_prof.gamedir, "main", sizeof(g_prof.gamedir));
    KP_ProfileNormalize(&g_prof);
    g_prof_dirty = 0;
    g_active_prof_mtime_sec = sec;
    g_active_prof_mtime_nsec = nsec;
    g_have_active_prof_mtime = have_best;
}

static int ResolveTargetBinary (kp_target_t target, const char *fallback_exe, char *out_path, size_t out_sz)
{
    const char *names[8] = { fallback_exe, NULL };
    int i;

    if (target == KP_TARGET_CLIENT || target == KP_TARGET_LISTEN)
    {
        names[0] = "kingpin_kpx.exe";
        names[1] = "kingpin.exe";
        names[2] = NULL;
    }
    else if (target == KP_TARGET_KPDED2_KPX)
    {
        names[0] = "kpxded2";
        names[1] = "kpxded2.exe";
        names[2] = "kpded2_kpx";
        names[3] = "kpded2_kpx.exe";
        names[4] = "kpded2";
        names[5] = "kpded2.exe";
        names[6] = NULL;
    }
    else if (target == KP_TARGET_KPDED2_STOCK)
    {
        names[0] = "kpded2";
        names[1] = "kpded2.exe";
        names[2] = NULL;
    }

    for (i = 0; i < 8 && names[i]; i++)
    {
        if (ResolveCaseInsensitive(g_launcher_dir, names[i], out_path, out_sz) && FileExists(out_path))
            return 1;
        if (ResolveCaseInsensitive(g_game_root, names[i], out_path, out_sz) && FileExists(out_path))
            return 1;
    }
    snprintf(out_path, out_sz, "%s/%s", g_launcher_dir, names[0] ? names[0] : "kingpin_kpx.exe");
    return 0;
}

static int SplitArgsTokens (const char *s, char **argv, int max_argv)
{
    int argc = 0;
    const char *p = s;

    while (*p && argc < max_argv)
    {
        char buf[1024];
        size_t len = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        while (*p && *p != ' ' && *p != '\t' && len + 1 < sizeof(buf))
        {
            if (*p == '"')
            {
                p++;
                while (*p && *p != '"' && len + 1 < sizeof(buf))
                    buf[len++] = *p++;
                if (*p == '"') p++;
            }
            else
            {
                buf[len++] = *p++;
            }
        }
        buf[len] = '\0';
        argv[argc++] = strdup(buf);
    }
    return argc;
}

static void ResolveProtonCompatDataPath (const kpx_runner_t *r, char *out, size_t out_sz, int create_fallback)
{
    char real_gr[PATH_MAX], cdata[PATH_MAX], xdg_dir[PATH_MAX];
    const char *env_cd = getenv("STEAM_COMPAT_DATA_PATH");
    char libs[16][PATH_MAX], roots[8][PATH_MAX];
    int nlibs = 0, nroots = 0, i;

    if (!out || out_sz == 0)
        return;
    out[0] = '\0';

    if (env_cd && env_cd[0])
    {
        CopyStr(out, env_cd, out_sz);
        return;
    }

    /* 1. Derive compatdata/38430 from the same Steam library as g_game_root (handles Steam Deck SD cards). */
    {
        const char *gr = realpath(g_game_root, real_gr) ? real_gr : g_game_root;
        const char *p = gr;
        while (*p)
        {
            if (strncasecmp(p, "/steamapps/common/", 18) == 0)
            {
                size_t lib_len = (size_t)(p - gr);
                if (lib_len > 0 && lib_len + 32 < sizeof(cdata))
                {
                    memcpy(cdata, gr, lib_len);
                    snprintf(cdata + lib_len, sizeof(cdata) - lib_len, "/steamapps/compatdata/38430");
                    if (DirExists(cdata))
                    {
                        CopyStr(out, cdata, out_sz);
                        return;
                    }
                }
                break;
            }
            p++;
        }
    }

    /* 2. Check all discovered Steam libraries (including /run/media/* SD cards and libraryfolders.vdf). */
    CollectSteamLibraries(libs, &nlibs, 16, roots, &nroots, 8);
    for (i = 0; i < nlibs; i++)
    {
        snprintf(cdata, sizeof(cdata), "%s/steamapps/compatdata/38430", libs[i]);
        if (DirExists(cdata))
        {
            CopyStr(out, cdata, out_sz);
            return;
        }
    }

    /* 3. Runner's primary Steam root. */
    if (r && r->steam_root[0])
    {
        snprintf(cdata, sizeof(cdata), "%s/steamapps/compatdata/38430", r->steam_root);
        if (DirExists(cdata))
        {
            CopyStr(out, cdata, out_sz);
            return;
        }
    }

    /* 4. Fallback isolated prefix inside XDG data dir. */
    if (GetXdgKpxDataDir(xdg_dir, sizeof(xdg_dir)))
    {
        snprintf(cdata, sizeof(cdata), "%s/compatdata", xdg_dir);
        if (create_fallback)
            EnsureDirTree(cdata);
        CopyStr(out, cdata, out_sz);
    }
}

static void BuildLaunchPreview (char *out, size_t out_sz)
{
    char exe[64], args[2048], exe_path[PATH_MAX], write_root[PATH_MAX], wdir[PATH_MAX];
    const kpx_runner_t *r = ResolveEffectiveRunner();
    const char *rlabel = (r->kind == RUNNER_CUSTOM) ? g_custom_runner : r->path;
    const char *latest_arg = KPX_ParseSemVer(g_latest_ver, NULL, NULL, NULL) ? g_latest_ver : KPX_VERSION_STR;
    int is_exe, use_writedir;

    KP_ProfileBuildArgs(&g_prof, "profiles/active.cfg", exe, sizeof(exe), args, sizeof(args));
    ResolveTargetBinary(g_prof.target, exe, exe_path, sizeof(exe_path));
    is_exe = (strlen(exe_path) > 4 && strcasecmp(exe_path + strlen(exe_path) - 4, ".exe") == 0);
    use_writedir = ResolveEffectiveWriteDirLinux(write_root, sizeof(write_root), 0);

    if (is_exe && r->kind == RUNNER_PROTON)
    {
        if (use_writedir && write_root[0])
        {
            LinuxToWinePath(write_root, wdir, sizeof(wdir));
            snprintf(out, out_sz, "\"%s\" run \"%s\" +set kp_writedir \"%s\" %s +set kpx_latest_version \"%s\"",
                     rlabel, exe_path, wdir, args, latest_arg);
        }
        else
            snprintf(out, out_sz, "\"%s\" run \"%s\" %s +set kpx_latest_version \"%s\"",
                     rlabel, exe_path, args, latest_arg);
    }
    else if (is_exe)
    {
        if (use_writedir && write_root[0])
        {
            LinuxToWinePath(write_root, wdir, sizeof(wdir));
            snprintf(out, out_sz, "%s \"%s\" +set kp_writedir \"%s\" %s +set kpx_latest_version \"%s\"",
                     rlabel[0] ? rlabel : "wine", exe_path, wdir, args, latest_arg);
        }
        else
            snprintf(out, out_sz, "%s \"%s\" %s +set kpx_latest_version \"%s\"",
                     rlabel[0] ? rlabel : "wine", exe_path, args, latest_arg);
    }
    else
    {
        snprintf(out, out_sz, "\"%s\" -nocwdcheck %s", exe_path, args);
    }
}

static int LaunchGame (int dry_run, char *err_out, size_t err_sz)
{
    char prof_full[PATH_MAX], prof_rel[64], exe[64], args[2048], exe_path[PATH_MAX];
    char write_root[PATH_MAX], wdir[PATH_MAX];
    char ref_probe[PATH_MAX], exe_dir[PATH_MAX];
    const kpx_runner_t *r = ResolveEffectiveRunner();
    const char *latest_arg = KPX_ParseSemVer(g_latest_ver, NULL, NULL, NULL) ? g_latest_ver : KPX_VERSION_STR;
    char *argv[128];
    int argc = 0, i, is_exe, use_writedir;

    err_out[0] = '\0';
    SaveLauncherIni();
    SyncPacksToProfile();

    if (!HasKingpinData(g_game_root))
    {
        snprintf(err_out, err_sz, "Kingpin files (main/pak0.pak) not found in %s", g_game_root);
        return 0;
    }

    use_writedir = ResolveEffectiveWriteDirLinux(write_root, sizeof(write_root), 1);
    ActiveProfilePath(prof_full, sizeof(prof_full), prof_rel, sizeof(prof_rel), 1);
    if (!SaveProfileAtomicPosix(&g_prof, prof_full))
    {
        snprintf(err_out, err_sz, "Could not save profile to %s", prof_full);
        return 0;
    }
    if (g_prof.gamedir[0] && strcasecmp(g_prof.gamedir, "main") != 0)
    {
        char mdir[PATH_MAX], mfile[PATH_MAX];
        snprintf(mdir, sizeof(mdir), "%s/main/profiles", write_root);
        EnsureDirTree(mdir);
        snprintf(mfile, sizeof(mfile), "%s/active.cfg", mdir);
        SaveProfileAtomicPosix(&g_prof, mfile);
    }
    g_prof_dirty = 0;
    RecordActiveProfileMtime();

    KP_ProfileBuildArgs(&g_prof, prof_rel, exe, sizeof(exe), args, sizeof(args));
    if (!ResolveTargetBinary(g_prof.target, exe, exe_path, sizeof(exe_path)))
    {
        const char *missing = (g_prof.target == KP_TARGET_KPDED2_KPX) ? "kpxded2" : exe;
        snprintf(err_out, err_sz, "Missing %s next to kpx_launcher or in %s", missing, g_game_root);
        return 0;
    }

    if (g_prof.target == KP_TARGET_CLIENT || g_prof.target == KP_TARGET_LISTEN)
    {
        char *sl;
        CopyStr(exe_dir, exe_path, sizeof(exe_dir));
        sl = strrchr(exe_dir, '/');
        if (sl) *sl = '\0';
        if (!ResolveCaseInsensitive(exe_dir, "ref_kpx.dll", ref_probe, sizeof(ref_probe)))
        {
            snprintf(err_out, err_sz, "Missing ref_kpx.dll next to %s", exe_path);
            return 0;
        }
    }

    is_exe = (strlen(exe_path) > 4 && strcasecmp(exe_path + strlen(exe_path) - 4, ".exe") == 0);
    if (is_exe)
    {
        if (r->kind == RUNNER_PROTON)
        {
            argv[argc++] = strdup("python3");
            argv[argc++] = strdup(r->path);
            argv[argc++] = strdup("run");
        }
        else if (r->kind == RUNNER_CUSTOM)
        {
            argc += SplitArgsTokens(g_custom_runner[0] ? g_custom_runner : "wine", argv + argc, 16);
        }
        else
        {
            argv[argc++] = strdup(r->path);
        }
    }
    argv[argc++] = strdup(exe_path);

    if (g_prof.target == KP_TARGET_KPDED2_KPX || g_prof.target == KP_TARGET_KPDED2_STOCK)
    {
        argv[argc++] = strdup("-nocwdcheck");
    }
    else if (use_writedir && write_root[0])
    {
        if (is_exe)
            LinuxToWinePath(write_root, wdir, sizeof(wdir));
        else
            CopyStr(wdir, write_root, sizeof(wdir));
        argv[argc++] = strdup("+set");
        argv[argc++] = strdup("kp_writedir");
        argv[argc++] = strdup(wdir);
    }

    argc += SplitArgsTokens(args, argv + argc, 96);
    if (g_prof.target == KP_TARGET_CLIENT || g_prof.target == KP_TARGET_LISTEN)
    {
        argv[argc++] = strdup("+set");
        argv[argc++] = strdup("kpx_latest_version");
        argv[argc++] = strdup(latest_arg);
    }
    argv[argc] = NULL;

    if (dry_run)
    {
        printf("CWD: %s\n", g_game_root);
        if (is_exe && r->kind == RUNNER_PROTON)
        {
            char cdata[PATH_MAX];
            ResolveProtonCompatDataPath(r, cdata, sizeof(cdata), 0);
            if (cdata[0])
                printf("COMPATDATA: %s\n", cdata);
        }
        printf("CMD:");
        for (i = 0; i < argc; i++)
            printf(" [%s]", argv[i]);
        printf("\n");
        for (i = 0; i < argc; i++) free(argv[i]);
        return 1;
    }

    {
        pid_t pid = fork();
        if (pid < 0)
        {
            snprintf(err_out, err_sz, "fork() failed: %s", strerror(errno));
            for (i = 0; i < argc; i++) free(argv[i]);
            return 0;
        }
        if (pid == 0)
        {
            pid_t grand;
            setsid();
            grand = fork();
            if (grand < 0) _exit(126);
            if (grand > 0) _exit(0);
            if (chdir(g_game_root) != 0) _exit(126);
            if (is_exe && r->kind == RUNNER_PROTON)
            {
                char cdata[PATH_MAX];
                if (r->steam_root[0])
                    setenv("STEAM_COMPAT_CLIENT_INSTALL_PATH", r->steam_root, 0);
                if (!getenv("STEAM_COMPAT_DATA_PATH"))
                {
                    ResolveProtonCompatDataPath(r, cdata, sizeof(cdata), 1);
                    if (cdata[0])
                        setenv("STEAM_COMPAT_DATA_PATH", cdata, 1);
                }
            }
            execvp(argv[0], argv);
            _exit(127);
        }
        waitpid(pid, NULL, 0);
    }

    for (i = 0; i < argc; i++) free(argv[i]);
    return 1;
}

/* -------------------------------------------------------------------------
 * Linux 1-Click Auto-Updater (curl + in-process SHA-256 + tar)
 * ------------------------------------------------------------------------- */
typedef struct {
    char     version[32];
    char     channel[16];
    int      is_beta;
    char     released[32];
    char     notes[256];
    char     url[512];
    char     sha256[65];
    uint64_t bytes;
} kpx_linux_manifest_t;

static pthread_mutex_t      g_upd_mu = PTHREAD_MUTEX_INITIALIZER;
static kpx_linux_manifest_t g_upd_man;
static int                  g_upd_busy = 0;
static int                  g_upd_available = 0;
static int                  g_upd_applied = 0;
static char                 g_upd_status[256] = "";
static int                  g_upd_dirty = 0;

/* Self-pipe used by background worker threads (maps scan / updater) to wake X11 select() immediately. */
static pthread_mutex_t      g_wake_mu = PTHREAD_MUTEX_INITIALIZER;
static int                  g_wake_pipe[2] = { -1, -1 };

static void InitWakePipe (void)
{
    int fds[2];
    pthread_mutex_lock(&g_wake_mu);
    if (g_wake_pipe[0] >= 0)
    {
        pthread_mutex_unlock(&g_wake_mu);
        return;
    }
    if (pipe(fds) == 0)
    {
        int i;
        for (i = 0; i < 2; i++)
        {
            int fl = fcntl(fds[i], F_GETFL, 0);
            if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
            fl = fcntl(fds[i], F_GETFD, 0);
            if (fl >= 0) fcntl(fds[i], F_SETFD, fl | FD_CLOEXEC);
        }
        g_wake_pipe[0] = fds[0];
        g_wake_pipe[1] = fds[1];
    }
    pthread_mutex_unlock(&g_wake_mu);
}

static void CloseWakePipe (void)
{
    pthread_mutex_lock(&g_wake_mu);
    if (g_wake_pipe[0] >= 0) { close(g_wake_pipe[0]); g_wake_pipe[0] = -1; }
    if (g_wake_pipe[1] >= 0) { close(g_wake_pipe[1]); g_wake_pipe[1] = -1; }
    pthread_mutex_unlock(&g_wake_mu);
}

static void WakeGuiLoop (void)
{
    pthread_mutex_lock(&g_wake_mu);
    if (g_wake_pipe[1] >= 0)
    {
        char b = 'W';
        ssize_t wr = write(g_wake_pipe[1], &b, 1);
        (void)wr;
    }
    pthread_mutex_unlock(&g_wake_mu);
}

static int DrainWakePipe (void)
{
    int got = 0;
    char buf[64];
    int rfd;

    pthread_mutex_lock(&g_wake_mu);
    rfd = g_wake_pipe[0];
    pthread_mutex_unlock(&g_wake_mu);
    if (rfd < 0)
        return 0;

    for (;;)
    {
        ssize_t n = read(rfd, buf, sizeof(buf));
        if (n > 0)
            got = 1;
        else if (n < 0 && errno == EINTR)
            continue;
        else
            break;
    }
    return got;
}

static int RunExecWait (char *const argv[])
{
    pid_t pid = fork();
    int status = 0;
    if (pid < 0) return -1;
    if (pid == 0)
    {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0)
        {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) return -1;
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int UrlHasEncodedTraversalLinux (const char *s)
{
    const char *p;
    for (p = s; *p; p++)
    {
        if (p[0] == '%' && p[1] && p[2])
        {
            char h1 = (char)tolower((unsigned char)p[1]);
            char h2 = (char)tolower((unsigned char)p[2]);
            if ((h1 == '2' && h2 == 'f') || (h1 == '5' && h2 == 'c') || (h1 == '0' && h2 == '0'))
                return 1;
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

static int ValidateUpdateUrlLinux (const char *url, int *out_allow_loopback, char *err, size_t err_sz)
{
    const char *p, *host_start, *host_end, *path_start;
    const char *env_lb = getenv("KPX_ALLOW_LOOPBACK_HTTP");
    int allow_lb = (env_lb && strcmp(env_lb, "1") == 0) ? 1 : 0;
    int is_http = 0;
    size_t len;

    if (out_allow_loopback)
        *out_allow_loopback = 0;
    if (!url || !url[0])
    {
        snprintf(err, err_sz, "Update URL is empty");
        return 0;
    }
    len = strlen(url);
    if (len >= 512)
    {
        snprintf(err, err_sz, "Update URL exceeds maximum length");
        return 0;
    }

    if (strncasecmp(url, "https://", 8) == 0)
    {
        host_start = url + 8;
    }
    else if (strncasecmp(url, "http://", 7) == 0)
    {
        if (!allow_lb)
        {
            snprintf(err, err_sz, "Update URL must use https:// (insecure http:// rejected)");
            return 0;
        }
        is_http = 1;
        host_start = url + 7;
    }
    else
    {
        snprintf(err, err_sz, "Update URL must use https://");
        return 0;
    }

    for (p = url; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f)
        {
            snprintf(err, err_sz, "Update URL contains whitespace or control characters");
            return 0;
        }
        if (strchr(";|&`$()<>'\"\\*!{}", (char)c) != NULL)
        {
            snprintf(err, err_sz, "Update URL contains disallowed shell metacharacters");
            return 0;
        }
    }

    host_end = host_start;
    while (*host_end && *host_end != '/' && *host_end != '?' && *host_end != '#')
        host_end++;
    if (host_end == host_start || *host_start == '-' || *host_start == '.')
    {
        snprintf(err, err_sz, "Update URL has invalid host");
        return 0;
    }
    for (p = host_start; p < host_end; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c == '@')
        {
            snprintf(err, err_sz, "Update URL must not contain userinfo");
            return 0;
        }
        if (!(isalnum(c) || c == '.' || c == '-' || c == ':'))
        {
            snprintf(err, err_sz, "Update URL host contains invalid characters");
            return 0;
        }
    }

    if (is_http)
    {
        size_t hlen = (size_t)(host_end - host_start);
        int ok_lb = 0;
        if (hlen == 9 && strncmp(host_start, "127.0.0.1", 9) == 0)
        {
            ok_lb = 1;
        }
        else if (hlen > 10 && strncmp(host_start, "127.0.0.1:", 10) == 0)
        {
            const char *dp = host_start + 10;
            int digits = 0;
            ok_lb = 1;
            while (dp < host_end)
            {
                if (!isdigit((unsigned char)*dp))
                {
                    ok_lb = 0;
                    break;
                }
                digits++;
                dp++;
            }
            if (digits == 0 || digits > 5)
                ok_lb = 0;
        }
        if (!ok_lb)
        {
            snprintf(err, err_sz, "Update URL must use https:// (non-loopback http:// rejected)");
            return 0;
        }
        if (out_allow_loopback)
            *out_allow_loopback = 1;
    }

    path_start = host_end;
    if (*path_start == '/')
    {
        const char *seg = path_start + 1;
        if (UrlHasEncodedTraversalLinux(path_start))
        {
            snprintf(err, err_sz, "Update URL contains encoded path traversal");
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
                snprintf(err, err_sz, "Update URL contains path traversal ('..')");
                return 0;
            }
            seg = (*seg_end == '/') ? (seg_end + 1) : seg_end;
        }
    }

    return 1;
}

static const char *JsonFindTopLevelKey (const char *json, const char *key)
{
    const char *p = json;
    size_t klen = strlen(key);
    int depth = 0;

    if (!json || !key || !key[0])
        return NULL;

    while (*p)
    {
        if (*p == '{' || *p == '[')
        {
            depth++;
            p++;
            continue;
        }
        if (*p == '}' || *p == ']')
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
                if (*p == '\\' && p[1]) p += 2;
                else p++;
            }
            s_end = p;
            if (*p == '"') p++;
            if (depth == 1 && (size_t)(s_end - s_start) == klen && memcmp(s_start, key, klen) == 0)
            {
                const char *q = p;
                while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
                if (*q == ':')
                {
                    q++;
                    while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
                    return q;
                }
            }
            continue;
        }
        p++;
    }
    return NULL;
}

static int JsonExtractString (const char *json, const char *key, char *out, size_t out_sz)
{
    const char *p = JsonFindTopLevelKey(json, key);
    const char *q;
    size_t i = 0;

    if (!p || *p != '"') return 0;
    p++;
    for (q = p; *q && *q != '"' && i + 1 < out_sz; q++)
    {
        if (*q == '\\' && q[1])
        {
            q++;
            if (*q == 'n') out[i++] = ' ';
            else if (*q == 'r') continue;
            else if (*q == 't') out[i++] = ' ';
            else out[i++] = *q;
        }
        else
            out[i++] = *q;
    }
    if (*q != '"') return 0;
    out[i] = '\0';
    return 1;
}

static int JsonExtractU64 (const char *json, const char *key, uint64_t *out)
{
    const char *p = JsonFindTopLevelKey(json, key);
    if (!p || !isdigit((unsigned char)*p)) return 0;
    *out = strtoull(p, NULL, 10);
    return 1;
}

static int FetchLinuxManifest (const char *url, kpx_linux_manifest_t *out, char *err, size_t err_sz)
{
    char tmpdir[PATH_MAX], tmp[PATH_MAX];
    const char *tmpdir_base = getenv("TMPDIR");
    int allow_lb = 0, i;
    FILE *fp;
    char buf[16384];
    size_t nr;

    memset(out, 0, sizeof(*out));
    if (!ValidateUpdateUrlLinux(url, &allow_lb, err, err_sz))
        return 0;

    if (!tmpdir_base || tmpdir_base[0] != '/')
        tmpdir_base = "/tmp";
    snprintf(tmpdir, sizeof(tmpdir), "%s/kpx_manifest_XXXXXX", tmpdir_base);
    if (!mkdtemp(tmpdir))
    {
        snprintf(err, err_sz, "Could not create secure temp directory");
        return 0;
    }
    chmod(tmpdir, 0700);
    snprintf(tmp, sizeof(tmp), "%s/manifest.json", tmpdir);

    {
        char *proto = allow_lb ? "=https,http" : "=https";
        char *argv[] = {
            "curl", "-fsSL",
            "--proto", proto,
            "--proto-redir", proto,
            "--connect-timeout", "8",
            "--max-time", "25",
            "-o", tmp,
            "--", (char *)url, NULL
        };
        if (RunExecWait(argv) != 0)
        {
            RemoveTreeRecursive(tmpdir);
            snprintf(err, err_sz, "Update check failed (curl unreachable)");
            return 0;
        }
    }
    fp = fopen(tmp, "rb");
    if (!fp)
    {
        RemoveTreeRecursive(tmpdir);
        snprintf(err, err_sz, "Could not read manifest");
        return 0;
    }
    nr = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    RemoveTreeRecursive(tmpdir);
    buf[nr] = '\0';

    if (!JsonExtractString(buf, "version", out->version, sizeof(out->version))
        || !KPX_ParseSemVer(out->version, NULL, NULL, NULL))
    {
        snprintf(err, err_sz, "Invalid version in manifest");
        return 0;
    }
    JsonExtractString(buf, "channel", out->channel, sizeof(out->channel));
    out->is_beta = ((out->channel[0] && strcasecmp(out->channel, "beta") == 0) ||
                    strchr(out->version, '-') != NULL) ? 1 : 0;
    JsonExtractString(buf, "released", out->released, sizeof(out->released));
    JsonExtractString(buf, "notes", out->notes, sizeof(out->notes));
    if (!JsonExtractString(buf, "linux_package_url", out->url, sizeof(out->url))
        || !JsonExtractString(buf, "linux_package_sha256", out->sha256, sizeof(out->sha256)))
    {
        snprintf(err, err_sz, "Manifest has no Linux package metadata");
        return 0;
    }
    if (!ValidateUpdateUrlLinux(out->url, NULL, err, err_sz))
        return 0;
    if (strlen(out->sha256) != 64)
    {
        snprintf(err, err_sz, "Manifest has invalid linux_package_sha256 length");
        return 0;
    }
    for (i = 0; i < 64; i++)
    {
        if (!isxdigit((unsigned char)out->sha256[i]))
        {
            snprintf(err, err_sz, "Manifest linux_package_sha256 is not hex");
            return 0;
        }
        out->sha256[i] = (char)tolower((unsigned char)out->sha256[i]);
    }
    JsonExtractU64(buf, "linux_package_bytes", &out->bytes);
    return 1;
}

static int NormalizeSafeLinuxUpdateRelPath (const char *rel, char *norm, size_t norm_sz, int *out_is_dir)
{
    size_t i = 0;
    const char *p, *seg;

    if (out_is_dir)
        *out_is_dir = 0;
    if (!rel || !rel[0] || !norm || norm_sz <= 1)
        return 0;

    while (rel[0] == '.' && rel[1] == '/')
        rel += 2;
    if (!rel[0])
        return 0;

    for (i = 0; rel[i]; i++)
    {
        unsigned char c = (unsigned char)rel[i];
        if (i + 1 >= norm_sz)
            return 0;
        if (c < 0x20 || c >= 0x7f || c == '\\' || c == ':')
            return 0;
        if (strchr("*?\"<>|;&`$'", (char)c) != NULL)
            return 0;
        norm[i] = (char)c;
    }
    norm[i] = '\0';

    if (norm[0] == '/')
        return 0;

    if (norm[i - 1] == '/')
    {
        if (out_is_dir)
            *out_is_dir = 1;
        while (i > 0 && norm[i - 1] == '/')
            norm[--i] = '\0';
        if (i == 0)
            return 0;
    }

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

static int IsSafeLinuxSubdirToken (const char *s, size_t len)
{
    size_t i;
    if (!s || len == 0 || len >= 64 || s[0] == '.')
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

static int IsAllowedLinuxKpxPakName (const char *name)
{
    size_t len, i;
    if (!name || strchr(name, '/') != NULL)
        return 0;
    len = strlen(name);
    if (len <= 8)
        return 0;
    if (strncasecmp(name, "kpx_", 4) != 0)
        return 0;
    if (strcasecmp(name + len - 4, ".pak") != 0)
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

static int IsAllowedLinuxUpdateDir (const char *rel)
{
    char norm[512];
    int is_dir = 0;
    if (!NormalizeSafeLinuxUpdateRelPath(rel, norm, sizeof(norm), &is_dir))
        return 0;
    if (strcasecmp(norm, "main") == 0 ||
        strcasecmp(norm, "mmod") == 0 ||
        strcasecmp(norm, "crash") == 0 ||
        strcasecmp(norm, "packs") == 0)
        return 1;
    if (strncasecmp(norm, "packs/", 6) == 0)
    {
        const char *sub = norm + 6;
        if (strchr(sub, '/') == NULL && IsSafeLinuxSubdirToken(sub, strlen(sub)))
            return 1;
    }
    return 0;
}

static int IsAllowedLinuxUpdateRelPath (const char *rel)
{
    static const char *const allowlist[] = {
        "kingpin_kpx.exe",
        "ref_kpx.dll",
        "ragdoll.dll",
        "gamex86_kpx.dll",
        "kpxded2",
        "kpxded2.exe",
        "kpded2_kpx",
        "kpded2_kpx.exe",
        "kpx_crash_stock_arms.pak",
        "kpx_crash_gman.pak",
        "README-KPX.txt",
        "README-KPX-Linux.txt",
        "kpx_launcher.png",
        "kpx_launcher.desktop",
        "kpx_launcher",
        "main/gamex86_kpx.dll",
        "mmod/gamex86_kpx.dll",
        "crash/gamex86_kpx.dll",
        NULL
    };
    char norm[512];
    const char *last_slash;
    int is_dir = 0, i;

    if (!NormalizeSafeLinuxUpdateRelPath(rel, norm, sizeof(norm), &is_dir) || is_dir)
        return 0;

    for (i = 0; allowlist[i]; i++)
    {
        if (strcmp(norm, allowlist[i]) == 0)
            return 1;
    }

    last_slash = strrchr(norm, '/');
    if (!last_slash)
        return IsAllowedLinuxKpxPakName(norm);
    {
        char dir_part[512];
        size_t dlen = (size_t)(last_slash - norm);
        if (dlen == 0 || dlen >= sizeof(dir_part))
            return 0;
        memcpy(dir_part, norm, dlen);
        dir_part[dlen] = '\0';
        if (IsAllowedLinuxUpdateDir(dir_part) && IsAllowedLinuxKpxPakName(last_slash + 1))
            return 1;
    }
    return 0;
}

static int RunExecCaptureLines (char *const argv[], char *out, size_t out_sz)
{
    int pfd[2];
    pid_t pid;
    ssize_t n;
    size_t total = 0;
    int status = 0;
    int truncated = 0;
    int read_err = 0;

    if (!out || out_sz == 0)
        return -1;
    out[0] = '\0';
    if (pipe(pfd) != 0)
        return -1;
    pid = fork();
    if (pid < 0)
    {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0)
    {
        int devnull = open("/dev/null", O_WRONLY);
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        close(pfd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    while (total + 1 < out_sz)
    {
        n = read(pfd[0], out + total, out_sz - 1 - total);
        if (n > 0)
            total += (size_t)n;
        else if (n < 0 && errno == EINTR)
            continue;
        else
        {
            if (n < 0)
                read_err = 1;
            break;
        }
    }
    /* Drain any excess so child cannot hang on SIGPIPE; fail closed if stdout exceeded out_sz - 1! */
    if (!read_err)
    {
        char drain[512];
        for (;;)
        {
            n = read(pfd[0], drain, sizeof(drain));
            if (n > 0)
                truncated = 1;
            else if (n < 0 && errno == EINTR)
                continue;
            else
            {
                if (n < 0)
                    read_err = 1;
                break;
            }
        }
    }
    close(pfd[0]);
    out[total] = '\0';
    while (waitpid(pid, &status, 0) < 0)
    {
        if (errno != EINTR)
            return -1;
    }
    if (truncated || read_err)
        return -1;
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

#define KPX_TAR_LIST_CAPTURE_MAX (256u * 1024u)

static int ValidateTarArchiveBeforeExtract (const char *archive, char *err, size_t err_sz)
{
    char *vbuf = NULL, *lbuf = NULL;
    char *tv_argv[] = { "tar", "-tvzf", (char *)archive, NULL };
    char *tz_argv[] = { "tar", "-tzf", (char *)archive, NULL };
    char *line, *sp = NULL;
    int file_count = 0;
    int ok = 0;

    vbuf = (char *)malloc(KPX_TAR_LIST_CAPTURE_MAX);
    lbuf = (char *)malloc(KPX_TAR_LIST_CAPTURE_MAX);
    if (!vbuf || !lbuf)
    {
        snprintf(err, err_sz, "Out of memory inspecting Linux update archive");
        goto done;
    }

    /* 1. Verify every tar entry is strictly a regular file ('-') or directory ('d') - reject symlinks/hardlinks/devices. */
    if (RunExecCaptureLines(tv_argv, vbuf, KPX_TAR_LIST_CAPTURE_MAX) != 0)
    {
        snprintf(err, err_sz, "Failed inspecting Linux update archive (corrupt or listing exceeds safety limit)");
        goto done;
    }
    line = strtok_r(vbuf, "\n", &sp);
    while (line)
    {
        if (line[0] && line[0] != '-' && line[0] != 'd')
        {
            snprintf(err, err_sz, "Update archive contains disallowed non-regular entry (symlink/special file)");
            goto done;
        }
        line = strtok_r(NULL, "\n", &sp);
    }

    /* 2. Verify every member path against strict path-traversal rejection and KPX allowlist before extracting. */
    if (RunExecCaptureLines(tz_argv, lbuf, KPX_TAR_LIST_CAPTURE_MAX) != 0)
    {
        snprintf(err, err_sz, "Failed listing Linux update archive (corrupt or listing exceeds safety limit)");
        goto done;
    }
    sp = NULL;
    line = strtok_r(lbuf, "\n", &sp);
    while (line)
    {
        char norm[512];
        int is_dir = 0;
        TrimStr(line);
        if (line[0] && strcmp(line, ".") != 0 && strcmp(line, "./") != 0)
        {
            if (!NormalizeSafeLinuxUpdateRelPath(line, norm, sizeof(norm), &is_dir))
            {
                snprintf(err, err_sz, "Unsafe or path-traversal entry in update archive: %s", line);
                goto done;
            }
            if (is_dir)
            {
                if (!IsAllowedLinuxUpdateDir(norm))
                {
                    snprintf(err, err_sz, "Update archive contains disallowed directory: %s", norm);
                    goto done;
                }
            }
            else
            {
                if (!IsAllowedLinuxUpdateRelPath(norm))
                {
                    snprintf(err, err_sz, "Update archive contains disallowed file: %s", norm);
                    goto done;
                }
                file_count++;
            }
        }
        line = strtok_r(NULL, "\n", &sp);
    }

    if (file_count == 0)
    {
        snprintf(err, err_sz, "Update archive contains no installable KPX files");
        goto done;
    }
    ok = 1;

done:
    free(vbuf);
    free(lbuf);
    return ok;
}

typedef struct {
    char   src_path[PATH_MAX];
    char   dst_path[PATH_MAX];
    char   tmp_path[PATH_MAX];
    char   bak_path[PATH_MAX];
    char   rel_path[512];
    mode_t orig_mode;
    int    existed;
    int    backed_up;
    int    installed;
} linux_stage_item_t;

#define MAX_LINUX_STAGE_ITEMS 64

static int CollectLinuxStageItems (const char *src_dir, const char *dst_dir, const char *rel_prefix,
                                   linux_stage_item_t *items, int *count, char *err, size_t err_sz)
{
    DIR *d = opendir(src_dir);
    struct dirent *de;

    if (!d)
    {
        snprintf(err, err_sz, "Could not open staged update directory");
        return 0;
    }
    while ((de = readdir(d)) != NULL)
    {
        char src_item[PATH_MAX], dst_item[PATH_MAX], rel_item[512];
        struct stat st;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (rel_prefix && rel_prefix[0])
            snprintf(rel_item, sizeof(rel_item), "%s/%s", rel_prefix, de->d_name);
        else
            CopyStr(rel_item, de->d_name, sizeof(rel_item));

        snprintf(src_item, sizeof(src_item), "%s/%s", src_dir, de->d_name);
        snprintf(dst_item, sizeof(dst_item), "%s/%s", dst_dir, de->d_name);

        if (lstat(src_item, &st) != 0)
        {
            closedir(d);
            snprintf(err, err_sz, "Failed stating staged file: %s", rel_item);
            return 0;
        }
        if (S_ISLNK(st.st_mode))
        {
            closedir(d);
            snprintf(err, err_sz, "Symlink rejected in update archive: %s", rel_item);
            return 0;
        }
        if (S_ISDIR(st.st_mode))
        {
            if (!IsAllowedLinuxUpdateDir(rel_item))
            {
                closedir(d);
                snprintf(err, err_sz, "Update archive contains disallowed directory: %s", rel_item);
                return 0;
            }
            if (!CollectLinuxStageItems(src_item, dst_item, rel_item, items, count, err, err_sz))
            {
                closedir(d);
                return 0;
            }
            continue;
        }
        if (!S_ISREG(st.st_mode))
        {
            closedir(d);
            snprintf(err, err_sz, "Non-regular file rejected in update archive: %s", rel_item);
            return 0;
        }
        if (!IsAllowedLinuxUpdateRelPath(rel_item))
        {
            closedir(d);
            snprintf(err, err_sz, "Update archive contains disallowed file: %s", rel_item);
            return 0;
        }
        if (*count >= MAX_LINUX_STAGE_ITEMS)
        {
            closedir(d);
            snprintf(err, err_sz, "Update archive contains too many files");
            return 0;
        }
        {
            linux_stage_item_t *it = &items[*count];
            memset(it, 0, sizeof(*it));
            CopyStr(it->src_path, src_item, sizeof(it->src_path));
            CopyStr(it->dst_path, dst_item, sizeof(it->dst_path));
            snprintf(it->tmp_path, sizeof(it->tmp_path), "%s.upd.new", dst_item);
            snprintf(it->bak_path, sizeof(it->bak_path), "%s.upd.bak", dst_item);
            CopyStr(it->rel_path, rel_item, sizeof(it->rel_path));
            (*count)++;
        }
    }
    closedir(d);
    return 1;
}

static int CmpLinuxStageItems (const void *a, const void *b)
{
    const linux_stage_item_t *ia = (const linux_stage_item_t *)a;
    const linux_stage_item_t *ib = (const linux_stage_item_t *)b;
    return strcmp(ia->rel_path, ib->rel_path);
}

static int ApplyLinuxUpdate (const kpx_linux_manifest_t *man, char *err, size_t err_sz)
{
    char work_dir[PATH_MAX], archive[PATH_MAX], stage[PATH_MAX], actual_sha[65];
    linux_stage_item_t *items = NULL;
    int allow_lb = 0, count = 0, i = 0, j, fd, ok = 0;

    if (!man || !ValidateUpdateUrlLinux(man->url, &allow_lb, err, err_sz))
        return 0;
    if (strlen(man->sha256) != 64)
    {
        snprintf(err, err_sz, "Invalid expected SHA-256 in manifest");
        return 0;
    }
    if (!IsDirWritableLinux(g_launcher_dir))
    {
        snprintf(err, err_sz, "Update failed: install folder %s is not writable", g_launcher_dir);
        return 0;
    }

    snprintf(work_dir, sizeof(work_dir), "%s/.kpx_upd_XXXXXX", g_launcher_dir);
    if (!mkdtemp(work_dir))
    {
        snprintf(err, err_sz, "Could not create update staging directory");
        return 0;
    }
    chmod(work_dir, 0700);

    snprintf(archive, sizeof(archive), "%s/pkg_XXXXXX", work_dir);
    fd = mkstemp(archive);
    if (fd < 0)
    {
        snprintf(err, err_sz, "Could not create temporary update archive file");
        goto cleanup;
    }
    close(fd);

    snprintf(stage, sizeof(stage), "%s/stage_XXXXXX", work_dir);
    if (!mkdtemp(stage))
    {
        snprintf(err, err_sz, "Could not create extraction directory");
        goto cleanup;
    }

    {
        char *proto = allow_lb ? "=https,http" : "=https";
        char *dl_argv[] = {
            "curl", "-fsSL",
            "--proto", proto,
            "--proto-redir", proto,
            "--connect-timeout", "10",
            "--max-time", "180",
            "-o", archive,
            "--", (char *)man->url, NULL
        };
        if (RunExecWait(dl_argv) != 0)
        {
            snprintf(err, err_sz, "Failed downloading Linux update archive");
            goto cleanup;
        }
    }

    if (!kpx_sha256_file_hex(archive, actual_sha) || strcasecmp(actual_sha, man->sha256) != 0)
    {
        snprintf(err, err_sz, "SHA-256 verification failed for update archive");
        goto cleanup;
    }

    if (!ValidateTarArchiveBeforeExtract(archive, err, err_sz))
        goto cleanup;

    {
        char *tar_argv[] = {
            "tar", "--no-same-owner", "--no-same-permissions",
            "-xzf", archive, "-C", stage, NULL
        };
        if (RunExecWait(tar_argv) != 0)
        {
            snprintf(err, err_sz, "Failed extracting Linux update archive");
            goto cleanup;
        }
    }
    unlink(archive);

    items = (linux_stage_item_t *)calloc(MAX_LINUX_STAGE_ITEMS, sizeof(linux_stage_item_t));
    if (!items)
    {
        snprintf(err, err_sz, "Out of memory staging Linux update");
        goto cleanup;
    }

    if (!CollectLinuxStageItems(stage, g_launcher_dir, "", items, &count, err, err_sz))
        goto cleanup;
    if (count == 0)
    {
        snprintf(err, err_sz, "Update archive contained no KPX files");
        goto cleanup;
    }
    if (count > 1)
        qsort(items, (size_t)count, sizeof(items[0]), CmpLinuxStageItems);

    /* Phase 3: Transactional .upd.bak backup and atomic rename per file, with full rollback on error. */
    for (i = 0; i < count; i++)
    {
        char parent[PATH_MAX], *sl;
        struct stat dst_st;
        mode_t target_mode = (strcmp(items[i].rel_path, "kpx_launcher") == 0 ||
                              strcmp(items[i].rel_path, "kpxded2") == 0 ||
                              strcmp(items[i].rel_path, "kpded2_kpx") == 0) ? 0755 : 0644;

        CopyStr(parent, items[i].dst_path, sizeof(parent));
        sl = strrchr(parent, '/');
        if (sl && sl != parent)
        {
            *sl = '\0';
            EnsureDirTree(parent);
        }

        chmod(items[i].src_path, target_mode);
        unlink(items[i].tmp_path);
        if (rename(items[i].src_path, items[i].tmp_path) != 0)
        {
            if (!CopyFilePosix(items[i].src_path, items[i].tmp_path, target_mode))
            {
                snprintf(err, err_sz, "Failed staging %s (%s)", items[i].rel_path, strerror(errno));
                goto rollback;
            }
        }

        if (lstat(items[i].dst_path, &dst_st) == 0)
        {
            if (S_ISREG(dst_st.st_mode))
            {
                items[i].existed = 1;
                items[i].orig_mode = dst_st.st_mode & 07777;
                unlink(items[i].bak_path);
                if (!CopyFilePosix(items[i].dst_path, items[i].bak_path,
                                   items[i].orig_mode ? items[i].orig_mode : 0644))
                {
                    unlink(items[i].tmp_path);
                    snprintf(err, err_sz, "Failed backing up %s (%s)", items[i].rel_path, strerror(errno));
                    goto rollback;
                }
                items[i].backed_up = 1;
            }
        }

        if (rename(items[i].tmp_path, items[i].dst_path) != 0)
        {
            int rerr = errno;
            unlink(items[i].tmp_path);
            if (items[i].backed_up)
            {
                unlink(items[i].bak_path);
                items[i].backed_up = 0;
            }
            snprintf(err, err_sz, "Failed replacing %s (%s)", items[i].rel_path, strerror(rerr));
            goto rollback;
        }
        items[i].installed = 1;
    }

    /* Phase 4: Commit succeeded - remove all .upd.bak backups. */
    for (j = 0; j < count; j++)
    {
        if (items[j].backed_up)
            unlink(items[j].bak_path);
    }
    ok = 1;
    goto cleanup;

rollback:
    for (j = i - 1; j >= 0; j--)
    {
        if (!items[j].installed)
            continue;
        if (items[j].existed && items[j].backed_up)
        {
            if (rename(items[j].bak_path, items[j].dst_path) != 0)
            {
                CopyFilePosix(items[j].bak_path, items[j].dst_path,
                              items[j].orig_mode ? items[j].orig_mode : 0644);
                unlink(items[j].bak_path);
            }
            else if (items[j].orig_mode)
            {
                chmod(items[j].dst_path, items[j].orig_mode);
            }
        }
        else if (!items[j].existed)
        {
            unlink(items[j].dst_path);
        }
    }
    for (j = 0; j < count; j++)
    {
        unlink(items[j].tmp_path);
        if (items[j].backed_up)
            unlink(items[j].bak_path);
    }

cleanup:
    free(items);
    RemoveTreeRecursive(work_dir);
    return ok;
}

static void *UpdateCheckThread (void *arg)
{
    int auto_apply = (int)(intptr_t)arg;
    kpx_linux_manifest_t man;
    char err[256];

    int is_beta_branch = g_beta_branch ? 1 : 0;
    const char *url = is_beta_branch ? g_beta_manifest_url : g_manifest_url;

    if (FetchLinuxManifest(url, &man, err, sizeof(err)))
    {
        int newer;
        int allow_auto;
        if (is_beta_branch)
            man.is_beta = 1;
        if (is_beta_branch)
            newer = (!g_installed_beta_sha[0] || strcasecmp(g_installed_beta_sha, man.sha256) != 0);
        else if (man.is_beta)
            newer = 0;
        else
            newer = (KPX_CompareSemVer(KPX_VERSION_STR, man.version) < 0) || (g_installed_beta_sha[0] != 0);
        /* Beta builds are strictly excluded from automatic updates */
        allow_auto = (auto_apply && !is_beta_branch && !man.is_beta &&
                      KPX_CompareSemVer(KPX_VERSION_STR, man.version) < 0);
        pthread_mutex_lock(&g_upd_mu);
        g_upd_man = man;
        if (!is_beta_branch && !man.is_beta)
            CopyStr(g_latest_ver, man.version, sizeof(g_latest_ver));
        g_upd_available = newer;
        if (newer && allow_auto)
        {
            snprintf(g_upd_status, sizeof(g_upd_status), "Downloading v%s...", man.version);
            g_upd_dirty = 1;
            pthread_mutex_unlock(&g_upd_mu);
            if (ApplyLinuxUpdate(&man, err, sizeof(err)))
            {
                pthread_mutex_lock(&g_upd_mu);
                g_installed_beta_sha[0] = 0;
                SaveLauncherIni();
                g_upd_applied = 1;
                g_upd_available = 0;
                snprintf(g_upd_status, sizeof(g_upd_status), "Updated to v%s (reopen launcher)", man.version);
            }
            else
            {
                pthread_mutex_lock(&g_upd_mu);
                CopyStr(g_upd_status, err, sizeof(g_upd_status));
            }
        }
        else if (newer)
        {
            snprintf(g_upd_status, sizeof(g_upd_status),
                     is_beta_branch ? "Beta v%s ready (manual)" : "Update v%s ready", man.version);
        }
        else
        {
            snprintf(g_upd_status, sizeof(g_upd_status),
                     is_beta_branch ? "Beta up to date" : "Up to date (v%s)", KPX_VERSION_STR);
        }
        g_upd_busy = 0;
        g_upd_dirty = 1;
        pthread_mutex_unlock(&g_upd_mu);
        WakeGuiLoop();
    }
    else
    {
        pthread_mutex_lock(&g_upd_mu);
        CopyStr(g_upd_status, err, sizeof(g_upd_status));
        g_upd_busy = 0;
        g_upd_dirty = 1;
        pthread_mutex_unlock(&g_upd_mu);
        WakeGuiLoop();
    }
    return NULL;
}

static void *UpdateApplyThread (void *arg)
{
    kpx_linux_manifest_t man;
    char err[256];
    (void)arg;
    pthread_mutex_lock(&g_upd_mu);
    man = g_upd_man;
    snprintf(g_upd_status, sizeof(g_upd_status), "Downloading %sv%s...", man.is_beta ? "Beta " : "", man.version);
    g_upd_dirty = 1;
    pthread_mutex_unlock(&g_upd_mu);
    WakeGuiLoop();

    if (ApplyLinuxUpdate(&man, err, sizeof(err)))
    {
        pthread_mutex_lock(&g_upd_mu);
        if (man.is_beta && man.sha256[0])
            CopyStr(g_installed_beta_sha, man.sha256, sizeof(g_installed_beta_sha));
        else
            g_installed_beta_sha[0] = 0;
        SaveLauncherIni();
        g_upd_applied = 1;
        g_upd_available = 0;
        snprintf(g_upd_status, sizeof(g_upd_status), "Updated to %sv%s (reopen launcher)",
                 man.is_beta ? "Beta " : "", man.version);
    }
    else
    {
        pthread_mutex_lock(&g_upd_mu);
        CopyStr(g_upd_status, err, sizeof(g_upd_status));
    }
    g_upd_busy = 0;
    g_upd_dirty = 1;
    pthread_mutex_unlock(&g_upd_mu);
    WakeGuiLoop();
    return NULL;
}

static void StartUpdateAction (int is_apply)
{
    pthread_t th;
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_busy) { pthread_mutex_unlock(&g_upd_mu); return; }
    g_upd_busy = 1;
    snprintf(g_upd_status, sizeof(g_upd_status),
             is_apply ? "Installing update..." : (g_beta_branch ? "Checking Beta..." : "Checking updates..."));
    g_upd_dirty = 1;
    pthread_mutex_unlock(&g_upd_mu);

    if (pthread_create(&th, NULL, is_apply ? UpdateApplyThread : UpdateCheckThread,
                       (void *)(intptr_t)(!is_apply && g_auto_update && !g_beta_branch)) == 0)
        pthread_detach(th);
    else
    {
        pthread_mutex_lock(&g_upd_mu);
        g_upd_busy = 0;
        pthread_mutex_unlock(&g_upd_mu);
    }
}

/* -------------------------------------------------------------------------
 * Native Linux Folder/File Pickers (kdialog / zenity)
 * ------------------------------------------------------------------------- */
static int RunPickerCmd (char *const argv[], char *out, size_t out_sz)
{
    int pfd[2];
    pid_t pid;
    char buf[PATH_MAX];
    ssize_t n = 0, total = 0;
    int status = 0;

    if (pipe(pfd) != 0) return 0;
    pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return 0; }
    if (pid == 0)
    {
        int devnull = open("/dev/null", O_WRONLY);
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        close(pfd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    while (total + 1 < (ssize_t)sizeof(buf) && (n = read(pfd[0], buf + total, sizeof(buf) - 1 - (size_t)total)) > 0)
        total += n;
    close(pfd[0]);
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || total <= 0)
        return 0;
    buf[total] = '\0';
    TrimStr(buf);
    if (!buf[0]) return 0;
    CopyStr(out, buf, out_sz);
    return 1;
}

static int PickDirectoryDialog (const char *title, const char *start_dir, char *out, size_t out_sz)
{
    char binp[PATH_MAX];
    if (FindInPath("kdialog", binp, sizeof(binp)))
    {
        char *argv[] = { "kdialog", "--getexistingdirectory", (char *)(start_dir && start_dir[0] ? start_dir : "."), "--title", (char *)title, NULL };
        return RunPickerCmd(argv, out, out_sz);
    }
    if (FindInPath("zenity", binp, sizeof(binp)))
    {
        char fn[PATH_MAX + 32];
        snprintf(fn, sizeof(fn), "--filename=%s/", (start_dir && start_dir[0]) ? start_dir : ".");
        char *argv[] = { "zenity", "--file-selection", "--directory", "--title", (char *)title, fn, NULL };
        return RunPickerCmd(argv, out, out_sz);
    }
    return 0;
}

static int PickFileDialog (const char *title, int save_mode, const char *start_path, char *out, size_t out_sz)
{
    char binp[PATH_MAX];
    if (FindInPath("kdialog", binp, sizeof(binp)))
    {
        char *argv[] = { "kdialog", save_mode ? "--getsavefilename" : "--getopenfilename",
                         (char *)(start_path && start_path[0] ? start_path : "."), "*.cfg", "--title", (char *)title, NULL };
        return RunPickerCmd(argv, out, out_sz);
    }
    if (FindInPath("zenity", binp, sizeof(binp)))
    {
        char fn[PATH_MAX + 32];
        snprintf(fn, sizeof(fn), "--filename=%s", (start_path && start_path[0]) ? start_path : "kpx_profile.cfg");
        if (save_mode)
        {
            char *argv[] = { "zenity", "--file-selection", "--save", "--confirm-overwrite", "--title", (char *)title, fn, NULL };
            return RunPickerCmd(argv, out, out_sz);
        }
        else
        {
            char *argv[] = { "zenity", "--file-selection", "--title", (char *)title, fn, NULL };
            return RunPickerCmd(argv, out, out_sz);
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * 32-bit BGRA Canvas + Cairo Drawing Primitives (Noir & Brass Theme)
 * ------------------------------------------------------------------------- */
typedef struct {
    int x, y, w, h;
} rect_t;

static int PtInRect (int px, int py, rect_t r)
{
    return (px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h);
}

typedef struct {
    unsigned char   *pixels;
    int              w, h;
    cairo_surface_t *surf;
    cairo_t         *cr;
} canvas_t;

static void CanvasResize (canvas_t *c, int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (c->pixels && c->w == w && c->h == h)
        return;
    if (c->cr) { g_cairo.destroy(c->cr); c->cr = NULL; }
    if (c->surf) { g_cairo.surface_destroy(c->surf); c->surf = NULL; }
    free(c->pixels);
    c->w = w;
    c->h = h;
    c->pixels = (unsigned char *)calloc((size_t)w * (size_t)h, 4);
    if (g_cairo.ok && c->pixels)
    {
        c->surf = g_cairo.image_surface_create_for_data(c->pixels, 0 /* CAIRO_FORMAT_ARGB32 */, w, h, w * 4);
        if (c->surf) c->cr = g_cairo.create(c->surf);
    }
}

static void CanvasDestroy (canvas_t *c)
{
    if (c->cr) g_cairo.destroy(c->cr);
    if (c->surf) g_cairo.surface_destroy(c->surf);
    free(c->pixels);
    memset(c, 0, sizeof(*c));
}

static void FillRectRGB (canvas_t *c, int x, int y, int w, int h, uint32_t rgb)
{
    if (c->cr)
    {
        g_cairo.set_source_rgba(c->cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0);
        g_cairo.rectangle(c->cr, x, y, w, h);
        g_cairo.fill(c->cr);
        return;
    }
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->w ? c->w : x + w;
    int y1 = y + h > c->h ? c->h : y + h;
    unsigned char b = (unsigned char)(rgb & 255);
    unsigned char g = (unsigned char)((rgb >> 8) & 255);
    unsigned char r = (unsigned char)((rgb >> 16) & 255);
    for (int yy = y0; yy < y1; yy++)
    {
        unsigned char *row = c->pixels + ((size_t)yy * (size_t)c->w + (size_t)x0) * 4;
        for (int xx = x0; xx < x1; xx++, row += 4)
        {
            row[0] = b; row[1] = g; row[2] = r; row[3] = 255;
        }
    }
}

static void RoundedPath (cairo_t *cr, double x, double y, double w, double h, double rad)
{
    double pi = 3.14159265358979323846;
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad > h * 0.5) rad = h * 0.5;
    g_cairo.new_sub_path(cr);
    g_cairo.arc(cr, x + w - rad, y + rad,     rad, -pi * 0.5, 0.0);
    g_cairo.arc(cr, x + w - rad, y + h - rad, rad, 0.0,       pi * 0.5);
    g_cairo.arc(cr, x + rad,     y + h - rad, rad, pi * 0.5,  pi);
    g_cairo.arc(cr, x + rad,     y + rad,     rad, pi,        pi * 1.5);
    g_cairo.close_path(cr);
}

static void DrawRoundBox (canvas_t *c, rect_t r, double rad, uint32_t fill_rgb, uint32_t border_rgb)
{
    if (c->cr)
    {
        RoundedPath(c->cr, r.x + 0.5, r.y + 0.5, r.w - 1.0, r.h - 1.0, rad);
        g_cairo.set_source_rgba(c->cr, ((fill_rgb >> 16) & 255) / 255.0, ((fill_rgb >> 8) & 255) / 255.0, (fill_rgb & 255) / 255.0, 1.0);
        g_cairo.fill(c->cr);
        if (border_rgb != 0xFFFFFFFFu)
        {
            RoundedPath(c->cr, r.x + 0.5, r.y + 0.5, r.w - 1.0, r.h - 1.0, rad);
            g_cairo.set_source_rgba(c->cr, ((border_rgb >> 16) & 255) / 255.0, ((border_rgb >> 8) & 255) / 255.0, (border_rgb & 255) / 255.0, 1.0);
            g_cairo.set_line_width(c->cr, 1.0);
            g_cairo.stroke(c->cr);
        }
        return;
    }
    FillRectRGB(c, r.x, r.y, r.w, r.h, fill_rgb);
    if (border_rgb != 0xFFFFFFFFu)
    {
        FillRectRGB(c, r.x, r.y, r.w, 1, border_rgb);
        FillRectRGB(c, r.x, r.y + r.h - 1, r.w, 1, border_rgb);
        FillRectRGB(c, r.x, r.y, 1, r.h, border_rgb);
        FillRectRGB(c, r.x + r.w - 1, r.y, 1, r.h, border_rgb);
    }
}

/* Built-in 8x8 ASCII bitmap font (0x20..0x7E) used whenever libcairo.so.2 is unavailable. */
static const uint8_t kpx_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 0x20 ' ' */
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* 0x21 '!' */
    {0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00}, /* 0x22 '"' */
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* 0x23 '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* 0x24 '$' */
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* 0x25 '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* 0x26 '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* 0x27 '\'' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* 0x28 '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* 0x29 ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* 0x2A '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* 0x2B '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* 0x2C ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* 0x2D '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* 0x2E '.' */
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* 0x2F '/' */
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* 0x30 '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* 0x31 '1' */
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, /* 0x32 '2' */
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* 0x33 '3' */
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, /* 0x34 '4' */
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* 0x35 '5' */
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, /* 0x36 '6' */
    {0x7E,0x66,0x0C,0x18,0x18,0x18,0x18,0x00}, /* 0x37 '7' */
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* 0x38 '8' */
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, /* 0x39 '9' */
    {0x00,0x00,0x18,0x18,0x00,0x18,0x18,0x00}, /* 0x3A ':' */
    {0x00,0x00,0x18,0x18,0x00,0x18,0x18,0x30}, /* 0x3B ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* 0x3C '<' */
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* 0x3D '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* 0x3E '>' */
    {0x3C,0x66,0x06,0x1C,0x18,0x00,0x18,0x00}, /* 0x3F '?' */
    {0x3C,0x66,0x6E,0x6E,0x60,0x62,0x3C,0x00}, /* 0x40 '@' */
    {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, /* 0x41 'A' */
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* 0x42 'B' */
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* 0x43 'C' */
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* 0x44 'D' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}, /* 0x45 'E' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}, /* 0x46 'F' */
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* 0x47 'G' */
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 0x48 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 0x49 'I' */
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* 0x4A 'J' */
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* 0x4B 'K' */
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* 0x4C 'L' */
    {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, /* 0x4D 'M' */
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* 0x4E 'N' */
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 0x4F 'O' */
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* 0x50 'P' */
    {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, /* 0x51 'Q' */
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* 0x52 'R' */
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* 0x53 'S' */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 0x54 'T' */
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 0x55 'U' */
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 0x56 'V' */
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* 0x57 'W' */
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* 0x58 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* 0x59 'Y' */
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* 0x5A 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* 0x5B '[' */
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* 0x5C '\\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* 0x5D ']' */
    {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}, /* 0x5E '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}, /* 0x5F '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* 0x60 '`' */
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, /* 0x61 'a' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, /* 0x62 'b' */
    {0x00,0x00,0x3C,0x60,0x60,0x60,0x3C,0x00}, /* 0x63 'c' */
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, /* 0x64 'd' */
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, /* 0x65 'e' */
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* 0x66 'f' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, /* 0x67 'g' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 0x68 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 0x69 'i' */
    {0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0x6C,0x38}, /* 0x6A 'j' */
    {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}, /* 0x6B 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 0x6C 'l' */
    {0x00,0x00,0xCC,0xFE,0xD6,0xC6,0xC6,0x00}, /* 0x6D 'm' */
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 0x6E 'n' */
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, /* 0x6F 'o' */
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, /* 0x70 'p' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, /* 0x71 'q' */
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, /* 0x72 'r' */
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, /* 0x73 's' */
    {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}, /* 0x74 't' */
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, /* 0x75 'u' */
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 0x76 'v' */
    {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, /* 0x77 'w' */
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, /* 0x78 'x' */
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, /* 0x79 'y' */
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, /* 0x7A 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* 0x7B '{' */
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, /* 0x7C '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* 0x7D '}' */
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}  /* 0x7E '~' */
};

static const uint8_t kpx_font8x8_middot[8] = {
    0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00
};

static void BitmapPutPixel (canvas_t *c, int px, int py, uint32_t rgb, int cx0, int cy0, int cx1, int cy1)
{
    unsigned char *d;
    if (!c || !c->pixels) return;
    if (px < cx0 || px >= cx1 || py < cy0 || py >= cy1) return;
    if (px < 0 || px >= c->w || py < 0 || py >= c->h) return;
    d = c->pixels + ((size_t)py * (size_t)c->w + (size_t)px) * 4;
    d[0] = (unsigned char)(rgb & 255);
    d[1] = (unsigned char)((rgb >> 8) & 255);
    d[2] = (unsigned char)((rgb >> 16) & 255);
    d[3] = 255;
}

static void DrawBitmapGlyph (canvas_t *c, const uint8_t glyph[8], int gx, int gy,
                             int scale, int bold, uint32_t rgb, int cx0, int cy0, int cx1, int cy1)
{
    int row, col, sx, sy;
    for (row = 0; row < 8; row++)
    {
        uint8_t bits = glyph[row];
        if (!bits) continue;
        for (col = 0; col < 8; col++)
        {
            if (!(bits & (uint8_t)(0x80u >> col)))
                continue;
            for (sy = 0; sy < scale; sy++)
            {
                for (sx = 0; sx < scale; sx++)
                {
                    int px = gx + col * scale + sx;
                    int py = gy + row * scale + sy;
                    BitmapPutPixel(c, px, py, rgb, cx0, cy0, cx1, cy1);
                    if (bold)
                        BitmapPutPixel(c, px + 1, py, rgb, cx0, cy0, cx1, cy1);
                }
            }
        }
    }
}

static int BitmapCountDisplayChars (const char *txt)
{
    const unsigned char *p = (const unsigned char *)txt;
    int n = 0;
    while (*p)
    {
        if (p[0] == 0xC2 && p[1] == 0xB7) { p += 2; n++; }
        else if ((p[0] & 0xC0) == 0x80) { p++; }
        else { p++; n++; }
    }
    return n;
}

static void DrawBitmapTextLine (canvas_t *c, const char *txt, int x, int y, int max_w, int max_h,
                                double size, int bold, uint32_t rgb, int align_center)
{
    int scale = (size >= 16.0) ? 2 : 1;
    int adv = (scale > 1) ? (8 * scale) : 7;
    int gh = 8 * scale;
    int cx0 = (max_w > 0) ? x : 0;
    int cy0 = (max_h > 0) ? y : 0;
    int cx1 = (max_w > 0) ? (x + max_w) : c->w;
    int cy1 = (max_h > 0) ? (y + max_h) : c->h;
    int tx = x;
    int ty = y + (max_h > 0 ? ((max_h - gh) / 2) : 0);
    const unsigned char *p = (const unsigned char *)txt;

    if (align_center && max_w > 0)
    {
        int total_w = BitmapCountDisplayChars(txt) * adv;
        if (total_w < max_w)
            tx = x + (max_w - total_w) / 2;
    }

    while (*p)
    {
        const uint8_t *glyph = NULL;
        if (p[0] == 0xC2 && p[1] == 0xB7)
        {
            glyph = kpx_font8x8_middot;
            p += 2;
        }
        else if ((p[0] & 0xC0) == 0x80)
        {
            p++;
            continue;
        }
        else
        {
            unsigned char ch = *p++;
            if (ch >= 0x20 && ch <= 0x7E)
                glyph = kpx_font8x8[ch - 0x20];
            else
                glyph = kpx_font8x8['?' - 0x20];
        }
        if (tx + 8 * scale > cx0 && tx < cx1)
            DrawBitmapGlyph(c, glyph, tx, ty, scale, bold, rgb, cx0, cy0, cx1, cy1);
        tx += adv;
        if (tx >= cx1)
            break;
    }
}

static void DrawTextClip (canvas_t *c, const char *txt, int x, int y, int max_w, int max_h,
                          double size, int bold, int mono, uint32_t rgb, int align_center)
{
    if (!txt || !txt[0] || !c || !c->pixels) return;
    if (!c->cr)
    {
        DrawBitmapTextLine(c, txt, x, y, max_w, max_h, size, bold, rgb, align_center);
        return;
    }
    g_cairo.save(c->cr);
    if (max_w > 0 && max_h > 0)
    {
        g_cairo.rectangle(c->cr, x, y, max_w, max_h);
        g_cairo.clip(c->cr);
    }
    g_cairo.select_font_face(c->cr, mono ? "Monospace" : "Sans", 0, bold ? 1 : 0);
    g_cairo.set_font_size(c->cr, size);
    g_cairo.set_source_rgba(c->cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0);
    {
        double tx = x;
        double ty = y + (max_h > 0 ? (max_h * 0.5 + size * 0.35) : size);
        if (align_center && max_w > 0)
        {
            kpx_cairo_text_extents_t ext;
            g_cairo.text_extents(c->cr, txt, &ext);
            tx = x + (max_w - ext.width) * 0.5 - ext.x_bearing;
        }
        g_cairo.move_to(c->cr, tx, ty);
        g_cairo.show_text(c->cr, txt);
    }
    g_cairo.restore(c->cr);
}

static void DrawWrappedText (canvas_t *c, const char *txt, rect_t box, double size, uint32_t rgb)
{
    char line[256];
    const char *p = txt;
    int ly = box.y + 2;
    int line_h = (int)(size * 1.45);
    if (!txt || !txt[0] || !c || !c->pixels) return;
    if (!c->cr)
    {
        int adv = 7;
        int max_chars = (box.w - 4) / adv;
        int lh = 12;
        if (max_chars < 4) max_chars = 4;
        while (*p && ly + 8 <= box.y + box.h + 2)
        {
            size_t len = 0, last_sp = 0;
            while (p[len] && p[len] != '\n' && len + 1 < sizeof(line))
            {
                if (p[len] == ' ') last_sp = len;
                if ((int)len >= max_chars)
                {
                    if (last_sp > 0) len = last_sp;
                    break;
                }
                len++;
            }
            memcpy(line, p, len);
            line[len] = '\0';
            DrawBitmapTextLine(c, line, box.x, ly, box.w, lh, 11.0, 0, rgb, 0);
            p += len;
            while (*p == ' ' || *p == '\n') p++;
            ly += lh;
        }
        return;
    }

    g_cairo.save(c->cr);
    g_cairo.rectangle(c->cr, box.x, box.y, box.w, box.h);
    g_cairo.clip(c->cr);
    g_cairo.select_font_face(c->cr, "Sans", 0, 0);
    g_cairo.set_font_size(c->cr, size);
    g_cairo.set_source_rgba(c->cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0);

    while (*p && ly + (int)size <= box.y + box.h + 4)
    {
        size_t len = 0, last_sp = 0;
        line[0] = '\0';
        while (p[len] && p[len] != '\n' && len + 1 < sizeof(line))
        {
            kpx_cairo_text_extents_t ext;
            line[len] = p[len];
            line[len + 1] = '\0';
            if (p[len] == ' ') last_sp = len;
            g_cairo.text_extents(c->cr, line, &ext);
            if (ext.x_advance > box.w - 4 && len > 0)
            {
                if (last_sp > 0)
                    len = last_sp;
                break;
            }
            len++;
        }
        line[len] = '\0';
        g_cairo.move_to(c->cr, box.x, ly + size);
        g_cairo.show_text(c->cr, line);
        p += len;
        while (*p == ' ' || *p == '\n') p++;
        ly += line_h;
    }
    g_cairo.restore(c->cr);
}

static void BlitBanner (canvas_t *c, int dx, int dy)
{
    int x, y;
    if (c->surf) g_cairo.surface_flush(c->surf);
    for (y = 0; y < KPX_BANNER_H; y++)
    {
        int py = dy + y;
        if (py < 0 || py >= c->h) continue;
        for (x = 0; x < KPX_BANNER_W; x++)
        {
            int px = dx + x;
            const unsigned char *s;
            unsigned char *d;
            if (px < 0 || px >= c->w) continue;
            s = kpx_banner_bgra + ((size_t)y * KPX_BANNER_W + (size_t)x) * 4;
            d = c->pixels + ((size_t)py * (size_t)c->w + (size_t)px) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
        }
    }
}

static void DrawCheckbox (canvas_t *c, rect_t r, int checked, int hover)
{
    uint32_t bg = checked ? 0xd8ae60 : (hover ? 0x2f3632 : 0x1e2320);
    uint32_t bd = checked ? 0xf0ca7c : (hover ? 0x707b74 : 0x454e48);
    DrawRoundBox(c, r, 3.0, bg, bd);
    if (checked && c->cr)
    {
        g_cairo.save(c->cr);
        g_cairo.set_source_rgba(c->cr, 0.08, 0.09, 0.08, 1.0);
        g_cairo.set_line_width(c->cr, 2.0);
        g_cairo.move_to(c->cr, r.x + r.w * 0.22, r.y + r.h * 0.52);
        g_cairo.line_to(c->cr, r.x + r.w * 0.43, r.y + r.h * 0.74);
        g_cairo.line_to(c->cr, r.x + r.w * 0.80, r.y + r.h * 0.26);
        g_cairo.stroke(c->cr);
        g_cairo.restore(c->cr);
    }
    else if (checked && c->pixels)
    {
        int k;
        for (k = 0; k < 4; k++)
        {
            BitmapPutPixel(c, r.x + 3 + k, r.y + 8 + k, 0x141714, r.x, r.y, r.x + r.w, r.y + r.h);
            BitmapPutPixel(c, r.x + 3 + k, r.y + 9 + k, 0x141714, r.x, r.y, r.x + r.w, r.y + r.h);
        }
        for (k = 0; k < 7; k++)
        {
            BitmapPutPixel(c, r.x + 6 + k, r.y + 11 - k, 0x141714, r.x, r.y, r.x + r.w, r.y + r.h);
            BitmapPutPixel(c, r.x + 6 + k, r.y + 12 - k, 0x141714, r.x, r.y, r.x + r.w, r.y + r.h);
        }
    }
}

static void DrawArrowDown (canvas_t *c, int cx, int cy, uint32_t rgb)
{
    if (!c->cr)
    {
        int row;
        for (row = 0; row < 5; row++)
        {
            int half = 4 - row;
            int dx;
            for (dx = -half; dx <= half; dx++)
                BitmapPutPixel(c, cx + dx, cy - 2 + row, rgb, 0, 0, c->w, c->h);
        }
        return;
    }
    g_cairo.save(c->cr);
    g_cairo.set_source_rgba(c->cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0);
    g_cairo.move_to(c->cr, cx - 4.0, cy - 2.0);
    g_cairo.line_to(c->cr, cx + 4.0, cy - 2.0);
    g_cairo.line_to(c->cr, cx,       cy + 3.0);
    g_cairo.close_path(c->cr);
    g_cairo.fill(c->cr);
    g_cairo.restore(c->cr);
}

static void DrawArrowUp (canvas_t *c, int cx, int cy, uint32_t rgb)
{
    if (!c->cr)
    {
        int row;
        for (row = 0; row < 5; row++)
        {
            int half = row;
            int dx;
            for (dx = -half; dx <= half; dx++)
                BitmapPutPixel(c, cx + dx, cy - 2 + row, rgb, 0, 0, c->w, c->h);
        }
        return;
    }
    g_cairo.save(c->cr);
    g_cairo.set_source_rgba(c->cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, 1.0);
    g_cairo.move_to(c->cr, cx - 4.0, cy + 2.0);
    g_cairo.line_to(c->cr, cx + 4.0, cy + 2.0);
    g_cairo.line_to(c->cr, cx,       cy - 3.0);
    g_cairo.close_path(c->cr);
    g_cairo.fill(c->cr);
    g_cairo.restore(c->cr);
}

static long long NowMonotonicMs (void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static kp_lmap_list_t g_maps;
static int g_maps_inited = 0;
static int g_maps_scanned = 0;
static int g_maps_scanning = 0;

static pthread_mutex_t g_maps_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_maps_cond = PTHREAD_COND_INITIALIZER;
static unsigned int    g_maps_scan_gen = 0;
static unsigned int    g_maps_committed_gen = 0;
static int             g_maps_closing = 0;
static int             g_maps_active_workers = 0;
static int             g_maps_ready = 0;
static unsigned int    g_maps_pending_gen = 0;
static kp_lmap_list_t  g_maps_pending;
static int             g_maps_pending_valid = 0;

typedef struct {
    unsigned int gen;
    char game_root[PATH_MAX];
    char extra_root[PATH_MAX];
} linux_maps_req_t;

/* -------------------------------------------------------------------------
 * UI State & Layout
 * ------------------------------------------------------------------------- */
enum {
    EDIT_NONE = 0,
    EDIT_GAMEDIR,
    EDIT_RUNNER_CUSTOM,
    EDIT_SEARCH,
    EDIT_MAP_SEARCH,
    EDIT_FEAT_VAL,
    EDIT_MAP,
    EDIT_MAXCLIENTS,
    EDIT_PORT,
    EDIT_EXTRA
};

enum {
    DD_NONE = 0,
    DD_RUNNER,
    DD_TARGET,
    DD_BASE,
    DD_PRESET
};

typedef struct {
    int  w, h;
    int  mx, my;
    int  active_tab;      /* 0 = Features, 1 = Packs, 2 = Maps */
    int  active_edit;
    int  open_dd;
    int  dd_scroll;
    int  feat_scroll;
    int  feat_sel;        /* index into filtered list */
    int  pack_scroll;
    int  pack_sel;
    int  map_scroll;
    int  map_sel;
    int  last_map_click_idx;
    long long last_map_click_ms;
    int  drag_sb;
    int  drag_sb_ofs;
    int  show_about;

    int  filtered[KP_MAX_FEATURES];
    int  filtered_count;

    char search_buf[64];
    char map_search_buf[64];
    char feat_val_buf[32];
    char map_buf[64];
    char maxc_buf[16];
    char port_buf[16];
    char extra_buf[256];

    char toast[256];
    int  toast_is_err;

    /* Computed hit rects per frame */
    rect_t r_upd_btn, r_info_btn, r_autoupd_chk, r_beta_chk;
    rect_t r_about_box, r_about_close;
    rect_t r_gamedir, r_browse_btn;
    rect_t r_runner_dd, r_runner_custom;
    rect_t r_target_dd, r_base_dd, r_preset_dd;
    rect_t r_tab_feat, r_tab_pack, r_tab_maps, r_search, r_map_ref;
    rect_t r_map_hdr[4];
    rect_t r_list_area, r_sb_track, r_sb_thumb;
    rect_t r_pack_up, r_pack_down, r_pack_add, r_pack_ref;
    rect_t r_feat_val, r_feat_set, r_feat_reset;
    rect_t r_map, r_maxc, r_port, r_extra;
    rect_t r_load_btn, r_save_btn, r_close_chk, r_launch_btn;
    rect_t r_dd_popup;
} ui_state_t;

static ui_state_t g_ui;

static void SetToast (const char *msg, int is_err)
{
    CopyStr(g_ui.toast, msg ? msg : "", sizeof(g_ui.toast));
    g_ui.toast_is_err = is_err;
}

static void SyncEditsFromProfile (void)
{
    CopyStr(g_ui.map_buf, g_prof.map, sizeof(g_ui.map_buf));
    snprintf(g_ui.maxc_buf, sizeof(g_ui.maxc_buf), "%d", g_prof.maxclients);
    snprintf(g_ui.port_buf, sizeof(g_ui.port_buf), "%d", g_prof.port);
    CopyStr(g_ui.extra_buf, g_prof.extra_args, sizeof(g_ui.extra_buf));
}

static void SyncProfileFromEdits (void)
{
    CopyStr(g_prof.map, g_ui.map_buf, sizeof(g_prof.map));
    TrimStr(g_prof.map);
    g_prof.maxclients = atoi(g_ui.maxc_buf);
    g_prof.port = atoi(g_ui.port_buf);
    CopyStr(g_prof.extra_args, g_ui.extra_buf, sizeof(g_prof.extra_args));
    TrimStr(g_prof.extra_args);
    KP_ProfileNormalize(&g_prof);
}

static void RebuildFilteredFeatures (void)
{
    int i, count = KP_FeatureCount();
    g_ui.filtered_count = 0;
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        if (!f) continue;
        if (g_ui.search_buf[0])
        {
            const char *p = g_ui.search_buf;
            int matched = 1;
            while (*p)
            {
                char tok[64];
                int tlen = 0;
                while (*p == ' ' || *p == '\t') p++;
                if (!*p) break;
                while (*p && *p != ' ' && *p != '\t' && tlen < (int)sizeof(tok) - 1)
                    tok[tlen++] = *p++;
                tok[tlen] = '\0';
                while (*p && *p != ' ' && *p != '\t') p++;
                if (!StrContainsCI(f->label, tok)
                    && !StrContainsCI(f->category, tok)
                    && !StrContainsCI(f->cvar, tok)
                    && !StrContainsCI(f->description, tok)
                    && !StrContainsCI(f->contributor, tok))
                {
                    matched = 0;
                    break;
                }
            }
            if (!matched)
                continue;
        }
        g_ui.filtered[g_ui.filtered_count++] = i;
    }
    if (g_ui.feat_sel >= g_ui.filtered_count)
        g_ui.feat_sel = g_ui.filtered_count > 0 ? g_ui.filtered_count - 1 : -1;
    if (g_ui.feat_sel < 0 && g_ui.filtered_count > 0)
        g_ui.feat_sel = 0;
    if (g_ui.feat_sel >= 0)
    {
        int fi = g_ui.filtered[g_ui.feat_sel];
        KP_ProfileGetValue(&g_prof, fi, g_ui.feat_val_buf, sizeof(g_ui.feat_val_buf));
    }
    else
        g_ui.feat_val_buf[0] = '\0';
}

static void RefreshLinuxMapView (void)
{
    if (!g_maps_inited)
        return;
    KP_LMaps_ApplyFilterAndSort(&g_maps, g_ui.map_search_buf);
    if (g_ui.map_sel >= g_maps.view_count)
        g_ui.map_sel = g_maps.view_count > 0 ? g_maps.view_count - 1 : -1;
    if (g_ui.map_sel < 0 && g_maps.view_count > 0)
        g_ui.map_sel = 0;
}

static int LinuxMapsScanCancel (void *ctx)
{
    unsigned int my_gen = *(const unsigned int *)ctx;
    int cancel;
    pthread_mutex_lock(&g_maps_mu);
    cancel = (g_maps_closing || g_maps_scan_gen != my_gen);
    pthread_mutex_unlock(&g_maps_mu);
    return cancel;
}

static void *MapsScanWorkerLinux (void *arg)
{
    linux_maps_req_t *req = (linux_maps_req_t *)arg;
    kp_lmap_list_t local;
    int rc;

    if (!req)
        return NULL;

    KP_LMaps_Init(&local);
    rc = KP_LMaps_ScanEx(&local, req->game_root,
                         req->extra_root[0] ? req->extra_root : NULL,
                         LinuxMapsScanCancel, &req->gen);

    pthread_mutex_lock(&g_maps_mu);
    if (rc >= 0 && !g_maps_closing && g_maps_scan_gen == req->gen)
    {
        if (g_maps_pending_valid)
            KP_LMaps_Free(&g_maps_pending);
        g_maps_pending = local;
        g_maps_pending_gen = req->gen;
        g_maps_pending_valid = 1;
        g_maps_ready = 1;
        g_maps_active_workers--;
        pthread_cond_broadcast(&g_maps_cond);
        pthread_mutex_unlock(&g_maps_mu);
        WakeGuiLoop();
    }
    else
    {
        g_maps_active_workers--;
        pthread_cond_broadcast(&g_maps_cond);
        pthread_mutex_unlock(&g_maps_mu);
        KP_LMaps_Free(&local);
    }

    free(req);
    return NULL;
}

static void InvalidateLinuxMapsCache (void)
{
    pthread_mutex_lock(&g_maps_mu);
    g_maps_scan_gen++;
    g_maps_ready = 0;
    if (g_maps_pending_valid)
    {
        KP_LMaps_Free(&g_maps_pending);
        g_maps_pending_valid = 0;
    }
    pthread_mutex_unlock(&g_maps_mu);

    g_maps_scanning = 0;
    g_maps_scanned = 0;
    if (g_maps_inited)
    {
        int sc = g_maps.sort_col, sd = g_maps.sort_desc;
        KP_LMaps_Free(&g_maps);
        KP_LMaps_Init(&g_maps);
        g_maps.sort_col = sc;
        g_maps.sort_desc = sd;
    }
    g_ui.map_scroll = 0;
    g_ui.map_sel = -1;
    g_ui.last_map_click_idx = -1;
}

static void StartAsyncMapsScanLinux (void)
{
    linux_maps_req_t *req;
    char extra_root[PATH_MAX];
    pthread_t th;

    if (!g_maps_inited)
    {
        KP_LMaps_Init(&g_maps);
        g_maps_inited = 1;
        g_ui.last_map_click_idx = -1;
    }

    req = (linux_maps_req_t *)calloc(1, sizeof(linux_maps_req_t));
    if (!req)
        return;
    CopyStr(req->game_root, g_game_root, sizeof(req->game_root));
    if (ResolveEffectiveWriteDirLinux(extra_root, sizeof(extra_root), 0) &&
        extra_root[0] && strcmp(extra_root, g_game_root) != 0)
        CopyStr(req->extra_root, extra_root, sizeof(req->extra_root));

    {
        int sc = g_maps.sort_col, sd = g_maps.sort_desc;
        KP_LMaps_Free(&g_maps);
        KP_LMaps_Init(&g_maps);
        g_maps.sort_col = sc;
        g_maps.sort_desc = sd;
    }
    g_ui.map_scroll = 0;
    g_ui.map_sel = -1;
    g_ui.last_map_click_idx = -1;

    pthread_mutex_lock(&g_maps_mu);
    g_maps_closing = 0;
    req->gen = ++g_maps_scan_gen;
    g_maps_ready = 0;
    if (g_maps_pending_valid)
    {
        KP_LMaps_Free(&g_maps_pending);
        g_maps_pending_valid = 0;
    }
    g_maps_active_workers++;
    pthread_mutex_unlock(&g_maps_mu);

    g_maps_scanning = 1;
    g_maps_scanned = 0;

    if (pthread_create(&th, NULL, MapsScanWorkerLinux, req) == 0)
    {
        pthread_detach(th);
        return;
    }

    /* Fallback to synchronous scan only if pthread_create fails. */
    pthread_mutex_lock(&g_maps_mu);
    g_maps_active_workers--;
    pthread_cond_broadcast(&g_maps_cond);
    pthread_mutex_unlock(&g_maps_mu);
    KP_LMaps_Scan(&g_maps, req->game_root, req->extra_root[0] ? req->extra_root : NULL);
    free(req);
    g_maps_scanning = 0;
    g_maps_scanned = 1;
    RefreshLinuxMapView();
}

static int PollAsyncMapsReady (void)
{
    kp_lmap_list_t ready_list;
    unsigned int ready_gen = 0;
    int got = 0;

    pthread_mutex_lock(&g_maps_mu);
    if (g_maps_ready && g_maps_pending_valid && g_maps_pending_gen == g_maps_scan_gen)
    {
        ready_list = g_maps_pending;
        ready_gen = g_maps_pending_gen;
        memset(&g_maps_pending, 0, sizeof(g_maps_pending));
        g_maps_pending_valid = 0;
        g_maps_ready = 0;
        got = 1;
    }
    pthread_mutex_unlock(&g_maps_mu);

    if (!got)
        return 0;

    if (!g_maps_inited)
    {
        KP_LMaps_Init(&g_maps);
        g_maps_inited = 1;
    }
    {
        int prev_col = g_maps.sort_col;
        int prev_desc = g_maps.sort_desc;
        KP_LMaps_Free(&g_maps);
        g_maps = ready_list;
        g_maps.sort_col = prev_col;
        g_maps.sort_desc = prev_desc;
    }
    g_maps_committed_gen = ready_gen;
    g_maps_scanning = 0;
    g_maps_scanned = 1;
    RefreshLinuxMapView();
    return 1;
}

static int WaitAsyncMapsLinux (int timeout_ms)
{
    struct timespec ts;
    int ready = 0;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L)
    {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&g_maps_mu);
    while (!g_maps_ready && g_maps_active_workers > 0)
    {
        if (pthread_cond_timedwait(&g_maps_cond, &g_maps_mu, &ts) == ETIMEDOUT)
            break;
    }
    ready = g_maps_ready;
    pthread_mutex_unlock(&g_maps_mu);
    return ready;
}

static int ShutdownAsyncMapsLinux (int timeout_ms)
{
    struct timespec ts;
    int clean;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L)
    {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&g_maps_mu);
    g_maps_closing = 1;
    g_maps_scan_gen++;
    g_maps_ready = 0;
    while (g_maps_active_workers > 0)
    {
        if (pthread_cond_timedwait(&g_maps_cond, &g_maps_mu, &ts) == ETIMEDOUT)
            break;
    }
    if (g_maps_pending_valid)
    {
        KP_LMaps_Free(&g_maps_pending);
        g_maps_pending_valid = 0;
    }
    clean = (g_maps_active_workers == 0);
    pthread_mutex_unlock(&g_maps_mu);

    g_maps_scanning = 0;
    if (g_maps_inited)
    {
        KP_LMaps_Free(&g_maps);
        g_maps_inited = 0;
        g_maps_scanned = 0;
    }
    return clean;
}

static void ApplySelectedLinuxMap (int view_idx)
{
    const kp_lmap_entry_t *e;
    char msg[256];
    if (view_idx < 0 || view_idx >= g_maps.view_count)
        return;
    e = &g_maps.items[g_maps.view[view_idx]];
    CopyStr(g_ui.map_buf, e->bsp, sizeof(g_ui.map_buf));
    if (g_prof.target == KP_TARGET_CLIENT)
        g_prof.target = KP_TARGET_LISTEN;
    SyncProfileFromEdits();
    g_prof_dirty = 1;
    snprintf(msg, sizeof(msg), "Map set to '%s' (%s)", e->bsp, e->rel_loc);
    SetToast(msg, 0);
}

static int GetDropdownCount (int dd)
{
    if (dd == DD_RUNNER) return g_runner_count;
    if (dd == DD_TARGET) return 4;
    if (dd == DD_BASE)   return g_base_count;
    if (dd == DD_PRESET) return 4;
    return 0;
}

static const char *GetDropdownItem (int dd, int idx)
{
    if (dd == DD_RUNNER && idx >= 0 && idx < g_runner_count) return g_runners[idx].label;
    if (dd == DD_TARGET && idx >= 0 && idx < 4) return KP_TargetName((kp_target_t)idx);
    if (dd == DD_BASE   && idx >= 0 && idx < g_base_count)   return g_bases[idx];
    if (dd == DD_PRESET && idx >= 0 && idx < 4) return KP_PresetName((kp_preset_t)idx);
    return "";
}

static int GetDropdownSelected (int dd)
{
    if (dd == DD_RUNNER) return g_runner_idx;
    if (dd == DD_TARGET) return (int)g_prof.target;
    if (dd == DD_BASE)   return g_base_idx;
    if (dd == DD_PRESET) return (int)KP_ProfileDetectPreset(&g_prof);
    return 0;
}

static void ApplyDropdownSelection (int dd, int idx)
{
    if (dd == DD_RUNNER && idx >= 0 && idx < g_runner_count)
    {
        g_runner_idx = idx;
        SaveLauncherIni();
    }
    else if (dd == DD_TARGET && idx >= 0 && idx < 4)
    {
        g_prof.target = (kp_target_t)idx;
        KP_ProfileNormalize(&g_prof);
        g_prof_dirty = 1;
    }
    else if (dd == DD_BASE && idx >= 0 && idx < g_base_count)
    {
        g_base_idx = idx;
        CopyStr(g_prof.gamedir, g_bases[idx], sizeof(g_prof.gamedir));
        KP_ProfileNormalize(&g_prof);
        g_prof_dirty = 1;
        InvalidateLinuxMapsCache();
        if (g_ui.active_tab == 2)
            StartAsyncMapsScanLinux();
    }
    else if (dd == DD_PRESET && idx >= 0 && idx < 4)
    {
        if ((kp_preset_t)idx != KP_PRESET_CUSTOM)
        {
            kp_target_t t = g_prof.target;
            char gd[64], map[64], extra[256];
            int mc = g_prof.maxclients, port = g_prof.port;
            char pack_dirs[KP_MAX_PACKS][64];
            unsigned char pack_en[KP_MAX_PACKS];
            int pc = g_prof.num_packs;
            CopyStr(gd, g_prof.gamedir, sizeof(gd));
            CopyStr(map, g_prof.map, sizeof(map));
            CopyStr(extra, g_prof.extra_args, sizeof(extra));
            memcpy(pack_dirs, g_prof.pack_dirs, sizeof(pack_dirs));
            memcpy(pack_en, g_prof.pack_enabled, sizeof(pack_en));

            KP_ProfileInitPreset(&g_prof, (kp_preset_t)idx, t);
            CopyStr(g_prof.gamedir, gd, sizeof(g_prof.gamedir));
            CopyStr(g_prof.map, map, sizeof(g_prof.map));
            CopyStr(g_prof.extra_args, extra, sizeof(g_prof.extra_args));
            g_prof.maxclients = mc;
            g_prof.port = port;
            g_prof.num_packs = pc;
            memcpy(g_prof.pack_dirs, pack_dirs, sizeof(pack_dirs));
            memcpy(g_prof.pack_enabled, pack_en, sizeof(pack_en));
            KP_ProfileNormalize(&g_prof);
            RebuildFilteredFeatures();
            g_prof_dirty = 1;
        }
    }
}

static char *GetActiveEditBuf (size_t *out_cap)
{
    switch (g_ui.active_edit)
    {
        case EDIT_GAMEDIR:       *out_cap = sizeof(g_game_root);      return g_game_root;
        case EDIT_RUNNER_CUSTOM: *out_cap = sizeof(g_custom_runner);  return g_custom_runner;
        case EDIT_SEARCH:        *out_cap = sizeof(g_ui.search_buf);     return g_ui.search_buf;
        case EDIT_MAP_SEARCH:    *out_cap = sizeof(g_ui.map_search_buf); return g_ui.map_search_buf;
        case EDIT_FEAT_VAL:      *out_cap = sizeof(g_ui.feat_val_buf);return g_ui.feat_val_buf;
        case EDIT_MAP:           *out_cap = sizeof(g_ui.map_buf);     return g_ui.map_buf;
        case EDIT_MAXCLIENTS:    *out_cap = sizeof(g_ui.maxc_buf);    return g_ui.maxc_buf;
        case EDIT_PORT:          *out_cap = sizeof(g_ui.port_buf);    return g_ui.port_buf;
        case EDIT_EXTRA:         *out_cap = sizeof(g_ui.extra_buf);   return g_ui.extra_buf;
        default:                 *out_cap = 0;                        return NULL;
    }
}

static void DrawInputBox (canvas_t *c, rect_t r, const char *val, const char *placeholder, int focused, int mono)
{
    uint32_t bg = focused ? 0x191f1c : 0x151917;
    uint32_t bd = focused ? 0xd8ae60 : 0x363e39;
    DrawRoundBox(c, r, 4.0, bg, bd);
    if (val && val[0])
    {
        char shown[512];
        if (focused)
            snprintf(shown, sizeof(shown), "%s|", val);
        else
            CopyStr(shown, val, sizeof(shown));
        DrawTextClip(c, shown, r.x + 8, r.y, r.w - 14, r.h, 12.5, 0, mono, 0xe8e3db, 0);
    }
    else if (focused)
    {
        DrawTextClip(c, "|", r.x + 8, r.y, r.w - 14, r.h, 12.5, 0, mono, 0xd8ae60, 0);
    }
    else if (placeholder && placeholder[0])
    {
        DrawTextClip(c, placeholder, r.x + 8, r.y, r.w - 14, r.h, 12.0, 0, mono, 0x6f7771, 0);
    }
}

static void DrawButton (canvas_t *c, rect_t r, const char *label, int primary, int hover)
{
    uint32_t bg, bd, fg;
    if (primary)
    {
        bg = hover ? 0xe6be70 : 0xd8ae60;
        bd = 0xf2cf84;
        fg = 0x111312;
    }
    else
    {
        bg = hover ? 0x2f3632 : 0x242a27;
        bd = hover ? 0x6e7871 : 0x3c453f;
        fg = 0xe8e3db;
    }
    DrawRoundBox(c, r, 4.0, bg, bd);
    DrawTextClip(c, label, r.x + 4, r.y, r.w - 8, r.h, primary ? 13.5 : 12.0, primary ? 1 : 0, 0, fg, 1);
}

static void DrawDropdownBox (canvas_t *c, rect_t r, const char *val, int open, int hover)
{
    uint32_t bg = open ? 0x2b312d : (hover ? 0x262c29 : 0x1d221f);
    uint32_t bd = open ? 0xd8ae60 : (hover ? 0x5c665f : 0x38413c);
    DrawRoundBox(c, r, 4.0, bg, bd);
    DrawTextClip(c, val, r.x + 8, r.y, r.w - 28, r.h, 12.0, 0, 0, 0xe8e3db, 0);
    DrawArrowDown(c, r.x + r.w - 13, r.y + r.h / 2, open ? 0xd8ae60 : 0x9aa39c);
}

static void RenderUI (canvas_t *c)
{
    int W = c->w, H = c->h;
    int pad = 16;
    int y;
    int row_h = 26;
    char upd_lbl[64], upd_stat[256];
    int upd_avail, upd_busy;

    pthread_mutex_lock(&g_upd_mu);
    upd_avail = g_upd_available;
    upd_busy  = g_upd_busy;
    CopyStr(upd_stat, g_upd_status, sizeof(upd_stat));
    if (upd_avail)
    {
        if (g_beta_branch)
            snprintf(upd_lbl, sizeof(upd_lbl), "%s Beta (v%s)",
                     g_installed_beta_sha[0] ? "Update" : "Install", g_upd_man.version);
        else
            snprintf(upd_lbl, sizeof(upd_lbl), "Update to v%s", g_upd_man.version);
    }
    else if (upd_busy)
        CopyStr(upd_lbl, "Checking...", sizeof(upd_lbl));
    else
        CopyStr(upd_lbl, g_beta_branch ? "Check Beta" : "Check Updates", sizeof(upd_lbl));
    pthread_mutex_unlock(&g_upd_mu);

    /* Background */
    FillRectRGB(c, 0, 0, W, H, 0x131615);

    /* Header bar */
    FillRectRGB(c, 0, 0, W, 70, 0x1a1e1c);
    FillRectRGB(c, 0, 69, W, 1, 0x343c37);
    DrawRoundBox(c, (rect_t){ pad - 1, 8, KPX_BANNER_W + 2, KPX_BANNER_H + 2 }, 2.0, 0x0e100f, 0x3e4640);
    BlitBanner(c, pad, 9);

    DrawTextClip(c, "KPX (Kingpin Extended)", pad + KPX_BANNER_W + 14, 10, 320, 26, 17.5, 1, 0, 0xf2ece1, 0);
    {
        char sub[128];
        snprintf(sub, sizeof(sub), "v%s  ·  Linux Launcher  ·  by Joyeuse", KPX_VERSION_STR);
        DrawTextClip(c, sub, pad + KPX_BANNER_W + 14, 37, 360, 20, 11.5, 0, 0, 0xa8b0a8, 0);
    }

    /* Update & info controls in header right (auto-size button so long beta strings never clip) */
    g_ui.r_info_btn = (rect_t){ W - pad - 26, 13, 26, 26 };
    {
        int upd_w = 134;
        int max_upd_w = W - (pad + KPX_BANNER_W + 14 + 270) - pad - 34;
        if (max_upd_w < 134) max_upd_w = 134;
        if (max_upd_w > 260) max_upd_w = 260;
        if (g_cairo.ok && c->cr)
        {
            kpx_cairo_text_extents_t ext;
            g_cairo.save(c->cr);
            g_cairo.select_font_face(c->cr, "Sans", 0, upd_avail ? 1 : 0);
            g_cairo.set_font_size(c->cr, upd_avail ? 13.5 : 12.0);
            g_cairo.text_extents(c->cr, upd_lbl, &ext);
            g_cairo.restore(c->cr);
            if ((int)ext.x_advance + 24 > upd_w)
                upd_w = (int)ext.x_advance + 24;
        }
        else
        {
            int est = (int)strlen(upd_lbl) * 8 + 20;
            if (est > upd_w) upd_w = est;
        }
        if (upd_w > max_upd_w) upd_w = max_upd_w;
        g_ui.r_upd_btn = (rect_t){ g_ui.r_info_btn.x - 8 - upd_w, 12, upd_w, 28 };
    }
    DrawButton(c, g_ui.r_upd_btn, upd_lbl, upd_avail, PtInRect(g_ui.mx, g_ui.my, g_ui.r_upd_btn));
    {
        int ihov = PtInRect(g_ui.mx, g_ui.my, g_ui.r_info_btn);
        if (c->cr)
        {
            double cx = g_ui.r_info_btn.x + g_ui.r_info_btn.w * 0.5;
            double cy = g_ui.r_info_btn.y + g_ui.r_info_btn.h * 0.5;
            double rad = g_ui.r_info_btn.w * 0.5 - 1.5;
            kpx_cairo_text_extents_t ext;
            g_cairo.save(c->cr);
            g_cairo.new_sub_path(c->cr);
            g_cairo.arc(c->cr, cx, cy, rad, 0.0, 6.283185307179586);
            g_cairo.close_path(c->cr);
            if (ihov || g_ui.show_about)
                g_cairo.set_source_rgba(c->cr, 0.24, 0.22, 0.16, 1.0);
            else
                g_cairo.set_source_rgba(c->cr, 0.16, 0.14, 0.11, 1.0);
            g_cairo.fill(c->cr);

            g_cairo.new_sub_path(c->cr);
            g_cairo.arc(c->cr, cx, cy, rad, 0.0, 6.283185307179586);
            g_cairo.close_path(c->cr);
            g_cairo.set_source_rgba(c->cr, 0.85, 0.68, 0.38, ihov ? 1.0 : 0.90);
            g_cairo.set_line_width(c->cr, 1.25);
            g_cairo.stroke(c->cr);

            g_cairo.select_font_face(c->cr, "Serif", 1, 1);
            g_cairo.set_font_size(c->cr, 14.5);
            g_cairo.text_extents(c->cr, "i", &ext);
            g_cairo.set_source_rgba(c->cr, 0.95, 0.87, 0.60, 1.0);
            g_cairo.move_to(c->cr, cx - ext.width * 0.5 - ext.x_bearing, cy + ext.height * 0.5 - 0.5);
            g_cairo.show_text(c->cr, "i");
            g_cairo.restore(c->cr);
        }
        else
        {
            DrawRoundBox(c, g_ui.r_info_btn, 13.0, ihov ? 0x3b3526 : 0x28231c, 0xd8ae60);
            DrawTextClip(c, "i", g_ui.r_info_btn.x, g_ui.r_info_btn.y, g_ui.r_info_btn.w, g_ui.r_info_btn.h, 13.0, 1, 0, 0xf2df9a, 1);
        }
    }

    g_ui.r_autoupd_chk = (rect_t){ W - pad - 134, 46, 16, 16 };
    DrawCheckbox(c, g_ui.r_autoupd_chk, g_auto_update, PtInRect(g_ui.mx, g_ui.my, g_ui.r_autoupd_chk));
    DrawTextClip(c, "Auto", g_ui.r_autoupd_chk.x + 20, 44, 44, 20, 11.5, 0, 0, 0xc4cbc4, 0);

    g_ui.r_beta_chk = (rect_t){ W - pad - 66, 46, 16, 16 };
    DrawCheckbox(c, g_ui.r_beta_chk, g_beta_branch, PtInRect(g_ui.mx, g_ui.my, g_ui.r_beta_chk));
    DrawTextClip(c, "Beta", g_ui.r_beta_chk.x + 20, 44, 46, 20, 11.5, 0, 0, g_beta_branch ? 0xd8ae60 : 0xc4cbc4, 0);

    if (upd_stat[0])
        DrawTextClip(c, upd_stat, W - pad - 350, 44, 205, 20, 11.0, 0, 0, upd_avail ? 0xd8ae60 : 0x8ea092, 0);

    /* Row 1: Kingpin Folder + Wine/Proton Runner */
    y = 82;
    {
        int left_w = (W - pad * 2 - 14) * 56 / 100;
        int right_x = pad + left_w + 14;
        int right_w = W - pad - right_x;
        int custom_on = (g_runner_idx >= 0 && g_runner_idx < g_runner_count && g_runners[g_runner_idx].kind == RUNNER_CUSTOM);

        DrawTextClip(c, "Kingpin Folder", pad, y, 160, 16, 11.5, 1, 0, 0xd8ae60, 0);
        DrawTextClip(c, "Wine / Proton Runner", right_x, y, 220, 16, 11.5, 1, 0, 0xd8ae60, 0);

        y += 18;
        g_ui.r_gamedir    = (rect_t){ pad, y, left_w - 88, 28 };
        g_ui.r_browse_btn = (rect_t){ pad + left_w - 82, y, 82, 28 };
        DrawInputBox(c, g_ui.r_gamedir, g_game_root, "/path/to/Kingpin", g_ui.active_edit == EDIT_GAMEDIR, 1);
        DrawButton(c, g_ui.r_browse_btn, "Browse...", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_browse_btn));

        if (custom_on)
        {
            g_ui.r_runner_dd     = (rect_t){ right_x, y, right_w / 2 - 4, 28 };
            g_ui.r_runner_custom = (rect_t){ right_x + right_w / 2 + 4, y, right_w - right_w / 2 - 4, 28 };
            DrawDropdownBox(c, g_ui.r_runner_dd, GetDropdownItem(DD_RUNNER, g_runner_idx),
                            g_ui.open_dd == DD_RUNNER, PtInRect(g_ui.mx, g_ui.my, g_ui.r_runner_dd));
            DrawInputBox(c, g_ui.r_runner_custom, g_custom_runner, "wine / gamemoderun wine",
                         g_ui.active_edit == EDIT_RUNNER_CUSTOM, 1);
        }
        else
        {
            g_ui.r_runner_dd     = (rect_t){ right_x, y, right_w, 28 };
            g_ui.r_runner_custom = (rect_t){ 0, 0, 0, 0 };
            DrawDropdownBox(c, g_ui.r_runner_dd, GetDropdownItem(DD_RUNNER, g_runner_idx),
                            g_ui.open_dd == DD_RUNNER, PtInRect(g_ui.mx, g_ui.my, g_ui.r_runner_dd));
        }
    }

    /* Row 2: Target | Gameplay Base | Preset */
    y += 38;
    {
        int avail = W - pad * 2 - 24;
        int w1 = avail * 33 / 100;
        int w2 = avail * 24 / 100;
        int x1 = pad;
        int x2 = x1 + w1 + 12;
        int x3 = x2 + w2 + 12;
        int w3 = W - pad - x3;

        DrawTextClip(c, "Target", x1, y, 120, 16, 11.5, 1, 0, 0xbec5be, 0);
        DrawTextClip(c, "Gameplay Base", x2, y, 160, 16, 11.5, 1, 0, 0xbec5be, 0);
        DrawTextClip(c, "Preset", x3, y, 120, 16, 11.5, 1, 0, 0xbec5be, 0);

        y += 18;
        g_ui.r_target_dd = (rect_t){ x1, y, w1, 28 };
        g_ui.r_base_dd   = (rect_t){ x2, y, w2, 28 };
        g_ui.r_preset_dd = (rect_t){ x3, y, w3, 28 };

        DrawDropdownBox(c, g_ui.r_target_dd, KP_TargetName(g_prof.target),
                        g_ui.open_dd == DD_TARGET, PtInRect(g_ui.mx, g_ui.my, g_ui.r_target_dd));
        DrawDropdownBox(c, g_ui.r_base_dd, g_base_idx < g_base_count ? g_bases[g_base_idx] : "main",
                        g_ui.open_dd == DD_BASE, PtInRect(g_ui.mx, g_ui.my, g_ui.r_base_dd));
        DrawDropdownBox(c, g_ui.r_preset_dd, KP_PresetName(KP_ProfileDetectPreset(&g_prof)),
                        g_ui.open_dd == DD_PRESET, PtInRect(g_ui.mx, g_ui.my, g_ui.r_preset_dd));
    }

    /* Tab bar + Filter search */
    y += 40;
    {
        char t1[48], t2[48], t3[48];
        snprintf(t1, sizeof(t1), "Features (%d)", KP_FeatureCount());
        snprintf(t2, sizeof(t2), "Mod / Asset Packs (%d)", g_pack_count);
        if (g_maps_scanning)
            CopyStr(t3, "Maps (...)", sizeof(t3));
        else if (g_maps_scanned)
            snprintf(t3, sizeof(t3), "Maps (%d)", g_maps.count);
        else
            CopyStr(t3, "Maps", sizeof(t3));
        g_ui.r_tab_feat = (rect_t){ pad, y, 138, 28 };
        g_ui.r_tab_pack = (rect_t){ pad + 144, y, 174, 28 };
        g_ui.r_tab_maps = (rect_t){ pad + 324, y, 132, 28 };

        DrawRoundBox(c, g_ui.r_tab_feat, 4.0, g_ui.active_tab == 0 ? 0x262c29 : 0x181c1a,
                     g_ui.active_tab == 0 ? 0xd8ae60 : 0x313934);
        DrawTextClip(c, t1, g_ui.r_tab_feat.x, g_ui.r_tab_feat.y, g_ui.r_tab_feat.w, g_ui.r_tab_feat.h,
                     12.0, g_ui.active_tab == 0, 0, g_ui.active_tab == 0 ? 0xf2d38a : 0x9aa39c, 1);

        DrawRoundBox(c, g_ui.r_tab_pack, 4.0, g_ui.active_tab == 1 ? 0x262c29 : 0x181c1a,
                     g_ui.active_tab == 1 ? 0xd8ae60 : 0x313934);
        DrawTextClip(c, t2, g_ui.r_tab_pack.x, g_ui.r_tab_pack.y, g_ui.r_tab_pack.w, g_ui.r_tab_pack.h,
                     12.0, g_ui.active_tab == 1, 0, g_ui.active_tab == 1 ? 0xf2d38a : 0x9aa39c, 1);

        DrawRoundBox(c, g_ui.r_tab_maps, 4.0, g_ui.active_tab == 2 ? 0x262c29 : 0x181c1a,
                     g_ui.active_tab == 2 ? 0xd8ae60 : 0x313934);
        DrawTextClip(c, t3, g_ui.r_tab_maps.x, g_ui.r_tab_maps.y, g_ui.r_tab_maps.w, g_ui.r_tab_maps.h,
                     12.0, g_ui.active_tab == 2, 0, g_ui.active_tab == 2 ? 0xf2d38a : 0x9aa39c, 1);

        if (g_ui.active_tab == 0)
        {
            g_ui.r_search  = (rect_t){ W - pad - 230, y, 230, 28 };
            g_ui.r_map_ref = (rect_t){ 0, 0, 0, 0 };
            DrawInputBox(c, g_ui.r_search, g_ui.search_buf, "Filter features or cvars...", g_ui.active_edit == EDIT_SEARCH, 0);
        }
        else if (g_ui.active_tab == 2)
        {
            g_ui.r_search  = (rect_t){ W - pad - 230, y, 230, 28 };
            g_ui.r_map_ref = (rect_t){ W - pad - 230 - 8 - 78, y, 78, 28 };
            DrawButton(c, g_ui.r_map_ref, "Refresh", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_map_ref));
            DrawInputBox(c, g_ui.r_search, g_ui.map_search_buf, "Filter maps or locations...", g_ui.active_edit == EDIT_MAP_SEARCH, 0);
        }
        else
        {
            g_ui.r_search  = (rect_t){ 0, 0, 0, 0 };
            g_ui.r_map_ref = (rect_t){ 0, 0, 0, 0 };
        }
    }

    /* Main List Panel */
    y += 34;
    {
        int bottom_reserved = 178;
        int list_h = H - y - bottom_reserved;
        int list_w = (g_ui.active_tab == 1) ? (W - pad * 2 - 134) : (W - pad * 2);
        if (list_h < 140) list_h = 140;

        g_ui.r_list_area = (rect_t){ pad, y, list_w, list_h };
        DrawRoundBox(c, g_ui.r_list_area, 4.0, 0x171b19, 0x353d38);

        /* Column header */
        FillRectRGB(c, pad + 1, y + 1, list_w - 2, 24, 0x202522);
        FillRectRGB(c, pad + 1, y + 25, list_w - 2, 1, 0x323a35);

        {
            int body_y = y + 26;
            int body_h = list_h - 27;
            int vis_rows = body_h / row_h;
            int sb_w = 12;
            int content_w = list_w - sb_w - 4;
            int total_rows = (g_ui.active_tab == 0) ? g_ui.filtered_count :
                             ((g_ui.active_tab == 1) ? g_pack_count : g_maps.view_count);
            int *pscroll = (g_ui.active_tab == 0) ? &g_ui.feat_scroll :
                           ((g_ui.active_tab == 1) ? &g_ui.pack_scroll : &g_ui.map_scroll);
            int max_scroll = total_rows > vis_rows ? (total_rows - vis_rows) : 0;
            int r;

            if (*pscroll < 0) *pscroll = 0;
            if (*pscroll > max_scroll) *pscroll = max_scroll;
            memset(g_ui.r_map_hdr, 0, sizeof(g_ui.r_map_hdr));

            if (g_ui.active_tab == 0)
            {
                int cx_chk = pad + 8;
                int cx_cat = pad + 36;
                int cx_lbl = pad + 132;
                int cx_val = pad + content_w - 340;
                int cx_app = pad + content_w - 274;
                int cx_aut = pad + content_w - 182;

                DrawTextClip(c, "On",          cx_chk, y + 2, 26,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Category",    cx_cat, y + 2, 92,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Feature",     cx_lbl, y + 2, cx_val - cx_lbl - 8, 20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Value",       cx_val, y + 2, 60,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Apply",       cx_app, y + 2, 86,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Author",      cx_aut, y + 2, 178, 20, 11.0, 1, 0, 0xa8b0a8, 0);

                for (r = 0; r < vis_rows && (*pscroll + r) < g_ui.filtered_count; r++)
                {
                    int idx = *pscroll + r;
                    int fi = g_ui.filtered[idx];
                    const kp_feature_t *f = KP_FeatureGet(fi);
                    int ry = body_y + r * row_h;
                    rect_t rr = { pad + 1, ry, content_w, row_h };
                    rect_t cb = { cx_chk + 2, ry + 5, 16, 16 };
                    int is_sel = (idx == g_ui.feat_sel);
                    int is_hov = PtInRect(g_ui.mx, g_ui.my, rr);
                    char vbuf[32];

                    if (is_sel)
                        FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x2c3228);
                    else if (is_hov)
                        FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x202623);
                    else if (r & 1)
                        FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x191e1b);

                    DrawCheckbox(c, cb, g_prof.enabled[fi] != 0, PtInRect(g_ui.mx, g_ui.my, cb));
                    KP_ProfileGetValue(&g_prof, fi, vbuf, sizeof(vbuf));
                    if (strcasecmp(f->cvar, "sv_auto_balance") == 0)
                    {
                        int m = atoi(vbuf);
                        snprintf(vbuf, sizeof(vbuf), "%s", (m <= 0) ? "Off" : ((m >= 2) ? "Per Round" : "Per Map"));
                    }
                    else if (strcasecmp(f->cvar, "cl_autorecord") == 0 || strcasecmp(f->cvar, "sv_autorecord") == 0)
                    {
                        int cap = atoi(vbuf);
                        if (cap == 0)
                            snprintf(vbuf, sizeof(vbuf), "Off");
                        else if (cap < 0)
                            snprintf(vbuf, sizeof(vbuf), "No Cap");
                        else
                            snprintf(vbuf, sizeof(vbuf), "%d", cap);
                    }
                    DrawTextClip(c, f->category,    cx_cat, ry, 92,  row_h, 11.5, 0, 0, 0x9aa39c, 0);
                    DrawTextClip(c, f->label,       cx_lbl, ry, cx_val - cx_lbl - 8, row_h, 12.0, is_sel, 0,
                                 g_prof.enabled[fi] ? 0xeee9df : 0x8d958e, 0);
                    DrawTextClip(c, vbuf,           cx_val, ry, 60,  row_h, 11.5, 0, 1,
                                 g_prof.enabled[fi] ? 0xd8ae60 : 0x727a74, 0);
                    DrawTextClip(c, KP_ApplyLabel(f->apply), cx_app, ry, 86, row_h, 11.0, 0, 0, 0x8c968e, 0);
                    DrawTextClip(c, f->contributor, cx_aut, ry, 178, row_h, 11.0, 0, 0, 0x8c968e, 0);
                }
                g_ui.r_pack_up = g_ui.r_pack_down = g_ui.r_pack_add = g_ui.r_pack_ref = (rect_t){0,0,0,0};
            }
            else if (g_ui.active_tab == 1)
            {
                int cx_chk = pad + 8;
                int cx_ord = pad + 36;
                int cx_rel = pad + 72;
                int cx_typ = pad + content_w - 210;
                int cx_aut = pad + content_w - 105;

                DrawTextClip(c, "On",                   cx_chk, y + 2, 26,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "#",                    cx_ord, y + 2, 32,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Folder (Bottom Wins)", cx_rel, y + 2, cx_typ - cx_rel - 8, 20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Type",                 cx_typ, y + 2, 98,  20, 11.0, 1, 0, 0xa8b0a8, 0);
                DrawTextClip(c, "Author",               cx_aut, y + 2, 100, 20, 11.0, 1, 0, 0xa8b0a8, 0);

                if (g_pack_count == 0)
                    DrawTextClip(c, "No additional mod or asset packs found in Kingpin folder.", pad + 16, body_y + 16, content_w - 24, 24, 12.0, 0, 0, 0x8a928c, 0);

                for (r = 0; r < vis_rows && (*pscroll + r) < g_pack_count; r++)
                {
                    int idx = *pscroll + r;
                    int ry = body_y + r * row_h;
                    rect_t rr = { pad + 1, ry, content_w, row_h };
                    rect_t cb = { cx_chk + 2, ry + 5, 16, 16 };
                    int is_sel = (idx == g_ui.pack_sel);
                    char ord[16];

                    if (is_sel) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x2c3228);
                    else if (PtInRect(g_ui.mx, g_ui.my, rr)) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x202623);
                    else if (r & 1) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x191e1b);

                    DrawCheckbox(c, cb, g_packs[idx].enabled, PtInRect(g_ui.mx, g_ui.my, cb));
                    snprintf(ord, sizeof(ord), "%d", idx + 1);
                    DrawTextClip(c, ord,                cx_ord, ry, 32, row_h, 11.5, 0, 1, 0x9aa39c, 0);
                    DrawTextClip(c, g_packs[idx].rel,   cx_rel, ry, cx_typ - cx_rel - 8, row_h, 12.0, is_sel, 1, 0xeee9df, 0);
                    DrawTextClip(c, g_packs[idx].type,  cx_typ, ry, 98, row_h, 11.5, 0, 0, 0xa0aba2, 0);
                    DrawTextClip(c, g_packs[idx].author,cx_aut, ry, 100, row_h, 11.5, 0, 0, 0x8c968e, 0);
                }

                /* Pack action buttons on the right */
                {
                    int bx = pad + list_w + 10;
                    int bw = W - pad - bx;
                    g_ui.r_pack_up   = (rect_t){ bx, y,       bw, 28 };
                    g_ui.r_pack_down = (rect_t){ bx, y + 36,  bw, 28 };
                    g_ui.r_pack_add  = (rect_t){ bx, y + 78,  bw, 28 };
                    g_ui.r_pack_ref  = (rect_t){ bx, y + 114, bw, 28 };
                    DrawButton(c, g_ui.r_pack_up,   "Move Up",       0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_pack_up));
                    DrawButton(c, g_ui.r_pack_down, "Move Down",     0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_pack_down));
                    DrawButton(c, g_ui.r_pack_add,  "Add Folder...", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_pack_add));
                    DrawButton(c, g_ui.r_pack_ref,  "Refresh",       0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_pack_ref));
                }
            }
            else
            {
                static const char *const col_names[4] = { "Map", "Location", "Popularity", "Date Added" };
                int cw0 = (content_w - 16) * 32 / 100;
                int cw1 = (content_w - 16) * 38 / 100;
                int cw2 = (content_w - 16) * 14 / 100;
                int cx[4], cw[4], ci;

                cx[0] = pad + 8;             cw[0] = cw0;
                cx[1] = cx[0] + cw[0];       cw[1] = cw1;
                cx[2] = cx[1] + cw[1];       cw[2] = cw2;
                cx[3] = cx[2] + cw[2];       cw[3] = pad + content_w - cx[3];

                for (ci = 0; ci < 4; ci++)
                {
                    int is_sort = (g_maps.sort_col == ci);
                    int hov;
                    g_ui.r_map_hdr[ci] = (rect_t){ cx[ci] - 4, y + 1, cw[ci], 24 };
                    hov = PtInRect(g_ui.mx, g_ui.my, g_ui.r_map_hdr[ci]);
                    if (hov)
                        FillRectRGB(c, g_ui.r_map_hdr[ci].x, g_ui.r_map_hdr[ci].y, g_ui.r_map_hdr[ci].w, g_ui.r_map_hdr[ci].h, 0x2a312c);
                    DrawTextClip(c, col_names[ci], cx[ci], y + 2, cw[ci] - 18, 20, 11.0, 1, 0,
                                 is_sort ? 0xd8ae60 : 0xa8b0a8, 0);
                    if (is_sort)
                    {
                        int ax = cx[ci] + cw[ci] - 14;
                        if (g_maps.sort_desc)
                            DrawArrowDown(c, ax, y + 12, 0xd8ae60);
                        else
                            DrawArrowUp(c, ax, y + 12, 0xd8ae60);
                    }
                }

                if (g_maps_scanning)
                    DrawTextClip(c, "Scanning maps...",
                                 pad + 16, body_y + 16, content_w - 24, 24, 12.5, 1, 0, 0xd8ae60, 0);
                else if (g_maps.view_count == 0)
                    DrawTextClip(c, g_maps.count == 0
                                    ? "No maps found in main or mod folders."
                                    : "No maps match the current filter.",
                                 pad + 16, body_y + 16, content_w - 24, 24, 12.0, 0, 0, 0x8a928c, 0);

                for (r = 0; !g_maps_scanning && r < vis_rows && (*pscroll + r) < g_maps.view_count; r++)
                {
                    int idx = *pscroll + r;
                    const kp_lmap_entry_t *me = &g_maps.items[g_maps.view[idx]];
                    int ry = body_y + r * row_h;
                    rect_t rr = { pad + 1, ry, content_w, row_h };
                    int is_sel = (idx == g_ui.map_sel);
                    char pbuf[24], dbuf[20];

                    if (is_sel) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x2c3228);
                    else if (PtInRect(g_ui.mx, g_ui.my, rr)) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x202623);
                    else if (r & 1) FillRectRGB(c, rr.x, rr.y, rr.w, rr.h, 0x191e1b);

                    snprintf(pbuf, sizeof(pbuf), "%d", me->plays);
                    KP_LMaps_FormatDate(me->mtime, dbuf, sizeof(dbuf));

                    DrawTextClip(c, me->bsp,     cx[0], ry, cw[0] - 8, row_h, 12.0, is_sel, 1, 0xeee9df, 0);
                    DrawTextClip(c, me->rel_loc, cx[1], ry, cw[1] - 8, row_h, 11.5, 0, 1, 0xa0aba2, 0);
                    DrawTextClip(c, pbuf,        cx[2], ry, cw[2] - 8, row_h, 11.5, 0, 1, me->plays > 0 ? 0xd8ae60 : 0x727a74, 0);
                    DrawTextClip(c, dbuf,        cx[3], ry, cw[3] - 8, row_h, 11.5, 0, 1, 0x9aa39c, 0);
                }

                g_ui.r_pack_up = g_ui.r_pack_down = g_ui.r_pack_add = g_ui.r_pack_ref = (rect_t){0,0,0,0};
            }

            /* Scrollbar */
            g_ui.r_sb_track = (rect_t){ pad + list_w - sb_w - 2, body_y + 2, sb_w, body_h - 4 };
            FillRectRGB(c, g_ui.r_sb_track.x, g_ui.r_sb_track.y, g_ui.r_sb_track.w, g_ui.r_sb_track.h, 0x121514);
            if (max_scroll > 0)
            {
                int th = (body_h - 4) * vis_rows / total_rows;
                int ty;
                if (th < 24) th = 24;
                ty = g_ui.r_sb_track.y + (g_ui.r_sb_track.h - th) * (*pscroll) / max_scroll;
                g_ui.r_sb_thumb = (rect_t){ g_ui.r_sb_track.x + 1, ty, sb_w - 2, th };
                DrawRoundBox(c, g_ui.r_sb_thumb, 3.0,
                             (g_ui.drag_sb || PtInRect(g_ui.mx, g_ui.my, g_ui.r_sb_thumb)) ? 0xd8ae60 : 0x454f49,
                             0xFFFFFFFFu);
            }
            else
                g_ui.r_sb_thumb = (rect_t){0, 0, 0, 0};
        }

        y += list_h + 10;
    }

    /* Feature description + numeric editor strip */
    {
        rect_t desc_box = { pad, y, W - pad * 2, 46 };
        const kp_feature_t *sel_f = (g_ui.active_tab == 0 && g_ui.feat_sel >= 0 && g_ui.feat_sel < g_ui.filtered_count)
                                    ? KP_FeatureGet(g_ui.filtered[g_ui.feat_sel]) : NULL;
        int is_num = (sel_f && KP_FeatureIsNumeric(sel_f));
        if (is_num) desc_box.w -= 248;

        DrawRoundBox(c, desc_box, 4.0, 0x181c1a, 0x2f3732);
        if (sel_f)
        {
            char full[600];
            snprintf(full, sizeof(full), "%s (%s): %s", sel_f->label, sel_f->cvar, sel_f->description);
            DrawWrappedText(c, full, (rect_t){ desc_box.x + 10, desc_box.y + 4, desc_box.w - 20, desc_box.h - 8 }, 11.5, 0xcfd6cf);
        }
        else if (g_ui.active_tab == 1)
        {
            DrawWrappedText(c, KPX_PACK_PRECEDENCE_HINT,
                            (rect_t){ desc_box.x + 10, desc_box.y + 10, desc_box.w - 20, desc_box.h - 14 }, 11.5, 0x9aa39c);
        }
        else if (g_ui.active_tab == 2)
        {
            if (g_maps_scanning)
            {
                DrawWrappedText(c, "Scanning maps in background...",
                                (rect_t){ desc_box.x + 10, desc_box.y + 10, desc_box.w - 20, desc_box.h - 14 }, 11.5, 0xd8ae60);
            }
            else if (g_ui.map_sel >= 0 && g_ui.map_sel < g_maps.view_count)
            {
                char full[600];
                KP_LMaps_FormatDetail(&g_maps.items[g_maps.view[g_ui.map_sel]], full, sizeof(full));
                DrawWrappedText(c, full, (rect_t){ desc_box.x + 10, desc_box.y + 4, desc_box.w - 20, desc_box.h - 8 }, 11.5, 0xcfd6cf);
            }
            else
            {
                DrawWrappedText(c, "Click column headers to sort. Double-click any map (or press Enter) to add it to the Map field below.",
                                (rect_t){ desc_box.x + 10, desc_box.y + 10, desc_box.w - 20, desc_box.h - 14 }, 11.5, 0x9aa39c);
            }
        }

        if (is_num)
        {
            int nx = desc_box.x + desc_box.w + 10;
            DrawTextClip(c, "Value:", nx, y + 2, 50, 16, 11.0, 1, 0, 0xd8ae60, 0);
            g_ui.r_feat_val   = (rect_t){ nx,       y + 18, 96, 26 };
            g_ui.r_feat_set   = (rect_t){ nx + 102, y + 18, 62, 26 };
            g_ui.r_feat_reset = (rect_t){ nx + 170, y + 18, 68, 26 };
            DrawInputBox(c, g_ui.r_feat_val, g_ui.feat_val_buf, "", g_ui.active_edit == EDIT_FEAT_VAL, 1);
            DrawButton(c, g_ui.r_feat_set,   "Set",   0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_feat_set));
            DrawButton(c, g_ui.r_feat_reset, "Reset", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_feat_reset));
        }
        else
            g_ui.r_feat_val = g_ui.r_feat_set = g_ui.r_feat_reset = (rect_t){0,0,0,0};
    }

    /* Launch options row */
    y += 54;
    {
        int x = pad;
        DrawTextClip(c, "Map:", x, y + 4, 34, 20, 11.5, 0, 0, 0x9aa39c, 0);
        g_ui.r_map = (rect_t){ x + 36, y, 130, 26 };
        DrawInputBox(c, g_ui.r_map, g_ui.map_buf, "(optional)", g_ui.active_edit == EDIT_MAP, 1);

        x += 176;
        DrawTextClip(c, "Max:", x, y + 4, 34, 20, 11.5, 0, 0, 0x9aa39c, 0);
        g_ui.r_maxc = (rect_t){ x + 36, y, 52, 26 };
        DrawInputBox(c, g_ui.r_maxc, g_ui.maxc_buf, "16", g_ui.active_edit == EDIT_MAXCLIENTS, 1);

        x += 98;
        DrawTextClip(c, "Port:", x, y + 4, 36, 20, 11.5, 0, 0, 0x9aa39c, 0);
        g_ui.r_port = (rect_t){ x + 38, y, 66, 26 };
        DrawInputBox(c, g_ui.r_port, g_ui.port_buf, "31510", g_ui.active_edit == EDIT_PORT, 1);

        x += 114;
        DrawTextClip(c, "Extra Args:", x, y + 4, 72, 20, 11.5, 0, 0, 0x9aa39c, 0);
        g_ui.r_extra = (rect_t){ x + 74, y, W - pad - (x + 74), 26 };
        DrawInputBox(c, g_ui.r_extra, g_ui.extra_buf, "+connect server:port ...", g_ui.active_edit == EDIT_EXTRA, 1);
    }

    /* Command preview line */
    y += 33;
    {
        char prev[1024];
        rect_t pr = { pad, y, W - pad * 2, 22 };
        BuildLaunchPreview(prev, sizeof(prev));
        DrawRoundBox(c, pr, 3.0, 0x111413, 0x282f2b);
        DrawTextClip(c, prev, pr.x + 8, pr.y, pr.w - 16, pr.h, 10.5, 0, 1, 0x869188, 0);
    }

    /* Footer action bar */
    y += 30;
    {
        g_ui.r_load_btn   = (rect_t){ pad,       y + 2, 116, 32 };
        g_ui.r_save_btn   = (rect_t){ pad + 124, y + 2, 116, 32 };
        g_ui.r_launch_btn = (rect_t){ W - pad - 168, y, 168, 36 };
        g_ui.r_close_chk  = (rect_t){ g_ui.r_launch_btn.x - 152, y + 10, 16, 16 };

        DrawButton(c, g_ui.r_load_btn, "Load Profile...", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_load_btn));
        DrawButton(c, g_ui.r_save_btn, "Save Profile...", 0, PtInRect(g_ui.mx, g_ui.my, g_ui.r_save_btn));

        DrawCheckbox(c, g_ui.r_close_chk, g_close_after_launch, PtInRect(g_ui.mx, g_ui.my, g_ui.r_close_chk));
        DrawTextClip(c, "Close after launch", g_ui.r_close_chk.x + 22, y + 8, 128, 20, 11.5, 0, 0, 0xc8cfc8, 0);

        DrawButton(c, g_ui.r_launch_btn, "LAUNCH GAME", 1, PtInRect(g_ui.mx, g_ui.my, g_ui.r_launch_btn));

        /* Status / toast message in center gap */
        if (g_ui.toast[0])
        {
            int tx = pad + 252;
            int tw = g_ui.r_close_chk.x - tx - 12;
            if (tw > 80)
                DrawTextClip(c, g_ui.toast, tx, y + 8, tw, 22, 11.5, 0, 0,
                             g_ui.toast_is_err ? 0xe07860 : 0x72c288, 0);
        }
    }

    /* Open Dropdown Popup Overlay */
    if (g_ui.open_dd != DD_NONE)
    {
        rect_t anchor = {0, 0, 0, 0};
        int cnt = GetDropdownCount(g_ui.open_dd);
        int vis = cnt > 8 ? 8 : cnt;
        int item_h = 26;
        int sel = GetDropdownSelected(g_ui.open_dd);
        int i;

        if (g_ui.open_dd == DD_RUNNER) anchor = g_ui.r_runner_dd;
        else if (g_ui.open_dd == DD_TARGET) anchor = g_ui.r_target_dd;
        else if (g_ui.open_dd == DD_BASE)   anchor = g_ui.r_base_dd;
        else if (g_ui.open_dd == DD_PRESET) anchor = g_ui.r_preset_dd;

        g_ui.r_dd_popup = (rect_t){ anchor.x, anchor.y + anchor.h + 2, anchor.w < 220 ? 220 : anchor.w, vis * item_h + 6 };
        if (g_ui.r_dd_popup.x + g_ui.r_dd_popup.w > W - 8)
            g_ui.r_dd_popup.x = W - 8 - g_ui.r_dd_popup.w;

        DrawRoundBox(c, g_ui.r_dd_popup, 4.0, 0x1d2220, 0xd8ae60);
        for (i = 0; i < vis && (g_ui.dd_scroll + i) < cnt; i++)
        {
            int ii = g_ui.dd_scroll + i;
            rect_t ir = { g_ui.r_dd_popup.x + 2, g_ui.r_dd_popup.y + 3 + i * item_h, g_ui.r_dd_popup.w - 4, item_h };
            int hov = PtInRect(g_ui.mx, g_ui.my, ir);
            if (hov) FillRectRGB(c, ir.x, ir.y, ir.w, ir.h, 0x323b34);
            else if (ii == sel) FillRectRGB(c, ir.x, ir.y, ir.w, ir.h, 0x262d27);
            DrawTextClip(c, GetDropdownItem(g_ui.open_dd, ii), ir.x + 8, ir.y, ir.w - 14, ir.h, 12.0,
                         ii == sel, 0, ii == sel ? 0xf2d38a : 0xe8e3db, 0);
        }
    }
    else
        g_ui.r_dd_popup = (rect_t){0, 0, 0, 0};

    /* Attributions / About modal overlay */
    if (g_ui.show_about)
    {
        int mw = 580, mh = 300;
        int mx = (W - mw) / 2, my = (H - mh) / 2;
        char hdr[96];
        static const char *const lines[] = {
            "Built on the work of the Kingpin community:",
            "  - Engine Source: Steve Carratt, SilentDuck & community",
            "  - kpded2 Dedicated Server: Monkey Harris (based on R1Q2)",
            "  - Monkey Mod (v2.1 beta): Monkey Harris, Tical & Snap",
            "  - C.R.A.S.H. (v0.6c2): TRAM Design, Monkey Harris & hypov8",
            "  - Kingpin (1999): Xatrix Entertainment (id Tech 2 / id Software)",
            NULL
        };
        int li, ly;

        if (c->cr)
        {
            g_cairo.save(c->cr);
            g_cairo.set_source_rgba(c->cr, 0.0, 0.0, 0.0, 0.62);
            g_cairo.rectangle(c->cr, 0, 0, W, H);
            g_cairo.fill(c->cr);
            g_cairo.restore(c->cr);
        }

        g_ui.r_about_box = (rect_t){ mx, my, mw, mh };
        DrawRoundBox(c, g_ui.r_about_box, 6.0, 0x1a1d1b, 0xd8ae60);
        FillRectRGB(c, mx + 1, my + 44, mw - 2, 1, 0x3a3428);

        snprintf(hdr, sizeof(hdr), "KPX (Kingpin Extended) v%s  -  Attributions", KPX_VERSION_STR);
        DrawTextClip(c, hdr, mx + 18, my + 10, mw - 36, 26, 14.5, 1, 0, 0xf2df9a, 0);
        DrawTextClip(c, "Created by Joyeuse", mx + 18, my + 54, mw - 36, 20, 12.5, 1, 0, 0xe8e3db, 0);

        ly = my + 84;
        for (li = 0; lines[li]; li++)
        {
            DrawTextClip(c, lines[li], mx + 18, ly, mw - 36, 20, 11.5, li == 0 ? 1 : 0, 0,
                         li == 0 ? 0xd8ae60 : 0xc8cfc8, 0);
            ly += (li == 0) ? 24 : 21;
        }

        DrawTextClip(c, "Website & downloads: " KPX_UPDATE_SITE_URL "kpx",
                     mx + 18, my + mh - 64, mw - 36, 20, 11.5, 0, 0, 0x8eb8d8, 0);

        g_ui.r_about_close = (rect_t){ mx + mw - 104, my + mh - 42, 86, 28 };
        DrawButton(c, g_ui.r_about_close, "Close", 1, PtInRect(g_ui.mx, g_ui.my, g_ui.r_about_close));
    }
    else
    {
        g_ui.r_about_box   = (rect_t){0, 0, 0, 0};
        g_ui.r_about_close = (rect_t){0, 0, 0, 0};
    }

    if (c->surf) g_cairo.surface_flush(c->surf);
}

static int DumpCanvasPPM (canvas_t *c, const char *path)
{
    FILE *fp = fopen(path, "wb");
    int i;
    if (!fp) return 0;
    fprintf(fp, "P6\n%d %d\n255\n", c->w, c->h);
    for (i = 0; i < c->w * c->h; i++)
    {
        unsigned char rgb[3] = { c->pixels[i * 4 + 2], c->pixels[i * 4 + 1], c->pixels[i * 4 + 0] };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 1;
}

/* -------------------------------------------------------------------------
 * Input Handling & X11 Event Loop
 * ------------------------------------------------------------------------- */
static int HandleClick (int x, int y, int *should_quit)
{
    /* Attributions modal takes top priority */
    if (g_ui.show_about)
    {
        if (PtInRect(x, y, g_ui.r_about_close) || !PtInRect(x, y, g_ui.r_about_box))
            g_ui.show_about = 0;
        return 1;
    }

    /* Dropdown popup takes priority */
    if (g_ui.open_dd != DD_NONE)
    {
        if (PtInRect(x, y, g_ui.r_dd_popup))
        {
            int idx = g_ui.dd_scroll + (y - g_ui.r_dd_popup.y - 3) / 26;
            if (idx >= 0 && idx < GetDropdownCount(g_ui.open_dd))
                ApplyDropdownSelection(g_ui.open_dd, idx);
            g_ui.open_dd = DD_NONE;
            return 1;
        }
        g_ui.open_dd = DD_NONE;
    }

    g_ui.active_edit = EDIT_NONE;

    /* Header update & info buttons */
    if (PtInRect(x, y, g_ui.r_info_btn))
    {
        g_ui.open_dd = DD_NONE;
        g_ui.show_about = !g_ui.show_about;
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_upd_btn))
    {
        int is_apply;
        pthread_mutex_lock(&g_upd_mu);
        is_apply = g_upd_available;
        pthread_mutex_unlock(&g_upd_mu);
        StartUpdateAction(is_apply);
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_autoupd_chk))
    {
        g_auto_update = !g_auto_update;
        SaveLauncherIni();
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_beta_chk))
    {
        g_beta_branch = !g_beta_branch;
        pthread_mutex_lock(&g_upd_mu);
        g_upd_available = 0;
        pthread_mutex_unlock(&g_upd_mu);
        SaveLauncherIni();
        StartUpdateAction(0);
        return 1;
    }

    /* Setup inputs & dropdowns */
    if (PtInRect(x, y, g_ui.r_gamedir)) { g_ui.active_edit = EDIT_GAMEDIR; return 1; }
    if (PtInRect(x, y, g_ui.r_browse_btn))
    {
        char picked[PATH_MAX];
        if (PickDirectoryDialog("Select Kingpin Folder", g_game_root, picked, sizeof(picked)))
        {
            CopyStr(g_game_root, picked, sizeof(g_game_root));
            StripTrailingSlashes(g_game_root);
            SaveLauncherIni();
            LoadStartupProfile();
            ScanBasesAndPacks();
            SyncEditsFromProfile();
            RebuildFilteredFeatures();
            InvalidateLinuxMapsCache();
            if (g_ui.active_tab == 2)
                StartAsyncMapsScanLinux();
            SetToast(HasKingpinData(g_game_root) ? "Kingpin folder updated." : "Warning: main/pak0.pak not found in folder.", !HasKingpinData(g_game_root));
        }
        else
        {
            g_ui.active_edit = EDIT_GAMEDIR;
            SetToast("Type Kingpin folder path or install kdialog/zenity.", 0);
        }
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_runner_dd)) { g_ui.open_dd = DD_RUNNER; g_ui.dd_scroll = 0; return 1; }
    if (g_ui.r_runner_custom.w > 0 && PtInRect(x, y, g_ui.r_runner_custom)) { g_ui.active_edit = EDIT_RUNNER_CUSTOM; return 1; }
    if (PtInRect(x, y, g_ui.r_target_dd)) { g_ui.open_dd = DD_TARGET; g_ui.dd_scroll = 0; return 1; }
    if (PtInRect(x, y, g_ui.r_base_dd))   { g_ui.open_dd = DD_BASE;   g_ui.dd_scroll = 0; return 1; }
    if (PtInRect(x, y, g_ui.r_preset_dd)) { g_ui.open_dd = DD_PRESET; g_ui.dd_scroll = 0; return 1; }

    /* Tabs & search */
    if (PtInRect(x, y, g_ui.r_tab_feat)) { g_ui.active_tab = 0; return 1; }
    if (PtInRect(x, y, g_ui.r_tab_pack)) { g_ui.active_tab = 1; return 1; }
    if (PtInRect(x, y, g_ui.r_tab_maps))
    {
        g_ui.active_tab = 2;
        if (!g_maps_scanned && !g_maps_scanning)
            StartAsyncMapsScanLinux();
        return 1;
    }
    if (g_ui.r_map_ref.w > 0 && PtInRect(x, y, g_ui.r_map_ref))
    {
        StartAsyncMapsScanLinux();
        SetToast("Scanning maps...", 0);
        return 1;
    }
    if (g_ui.r_search.w > 0 && PtInRect(x, y, g_ui.r_search))
    {
        g_ui.active_edit = (g_ui.active_tab == 2) ? EDIT_MAP_SEARCH : EDIT_SEARCH;
        return 1;
    }

    /* Maps column header sorting */
    if (g_ui.active_tab == 2)
    {
        int ci;
        for (ci = 0; ci < 4; ci++)
        {
            if (g_ui.r_map_hdr[ci].w > 0 && PtInRect(x, y, g_ui.r_map_hdr[ci]))
            {
                KP_LMaps_ToggleSortColumn(&g_maps, ci);
                RefreshLinuxMapView();
                g_ui.map_scroll = 0;
                g_ui.last_map_click_idx = -1;
                return 1;
            }
        }
    }

    /* Scrollbar drag */
    if (g_ui.r_sb_thumb.h > 0 && PtInRect(x, y, g_ui.r_sb_thumb))
    {
        g_ui.drag_sb = 1;
        g_ui.drag_sb_ofs = y - g_ui.r_sb_thumb.y;
        return 1;
    }

    /* List clicks */
    if (PtInRect(x, y, g_ui.r_list_area) && y >= g_ui.r_list_area.y + 26)
    {
        int row = (y - (g_ui.r_list_area.y + 26)) / 26;
        if (g_ui.active_tab == 0)
        {
            int idx = g_ui.feat_scroll + row;
            if (idx >= 0 && idx < g_ui.filtered_count)
            {
                int fi = g_ui.filtered[idx];
                g_ui.feat_sel = idx;
                if (x < g_ui.r_list_area.x + 34)
                {
                    const kp_feature_t *f = KP_FeatureGet(fi);
                    if (f && strcasecmp(f->cvar, "sv_auto_balance") == 0)
                        KP_ProfileSetFloat(&g_prof, fi, g_prof.enabled[fi] ? 0.0f : 1.0f);
                    else if (f && strcasecmp(f->cvar, "cl_autorecord") == 0)
                        KP_ProfileSetFloat(&g_prof, fi, g_prof.enabled[fi] ? 0.0f : 20.0f);
                    else if (f && strcasecmp(f->cvar, "sv_autorecord") == 0)
                        KP_ProfileSetFloat(&g_prof, fi, g_prof.enabled[fi] ? 0.0f : 50.0f);
                    else
                        g_prof.enabled[fi] = !g_prof.enabled[fi];
                    KP_ProfileNormalize(&g_prof);
                    g_prof_dirty = 1;
                }
                KP_ProfileGetValue(&g_prof, fi, g_ui.feat_val_buf, sizeof(g_ui.feat_val_buf));
                return 1;
            }
        }
        else if (g_ui.active_tab == 1)
        {
            int idx = g_ui.pack_scroll + row;
            if (idx >= 0 && idx < g_pack_count)
            {
                g_ui.pack_sel = idx;
                if (x < g_ui.r_list_area.x + 34)
                {
                    g_packs[idx].enabled = !g_packs[idx].enabled;
                    SyncPacksToProfile();
                    g_prof_dirty = 1;
                }
                return 1;
            }
        }
        else if (!g_maps_scanning)
        {
            int idx = g_ui.map_scroll + row;
            if (idx >= 0 && idx < g_maps.view_count)
            {
                long long now = NowMonotonicMs();
                g_ui.map_sel = idx;
                if (g_ui.last_map_click_idx == idx && (now - g_ui.last_map_click_ms) <= 450)
                {
                    ApplySelectedLinuxMap(idx);
                    g_ui.last_map_click_idx = -1;
                    g_ui.last_map_click_ms = 0;
                }
                else
                {
                    g_ui.last_map_click_idx = idx;
                    g_ui.last_map_click_ms = now;
                }
                return 1;
            }
        }
    }

    /* Pack buttons */
    if (g_ui.active_tab == 1)
    {
        if (PtInRect(x, y, g_ui.r_pack_up) && g_ui.pack_sel > 0 && g_ui.pack_sel < g_pack_count)
        {
            kpx_pack_entry_t tmp = g_packs[g_ui.pack_sel - 1];
            g_packs[g_ui.pack_sel - 1] = g_packs[g_ui.pack_sel];
            g_packs[g_ui.pack_sel] = tmp;
            g_ui.pack_sel--;
            SyncPacksToProfile();
            g_prof_dirty = 1;
            return 1;
        }
        if (PtInRect(x, y, g_ui.r_pack_down) && g_ui.pack_sel >= 0 && g_ui.pack_sel + 1 < g_pack_count)
        {
            kpx_pack_entry_t tmp = g_packs[g_ui.pack_sel + 1];
            g_packs[g_ui.pack_sel + 1] = g_packs[g_ui.pack_sel];
            g_packs[g_ui.pack_sel] = tmp;
            g_ui.pack_sel++;
            SyncPacksToProfile();
            g_prof_dirty = 1;
            return 1;
        }
        if (PtInRect(x, y, g_ui.r_pack_add))
        {
            char picked[PATH_MAX], rel[64], err[256];
            if (PickDirectoryDialog("Add Mod / Asset Pack Folder", g_game_root, picked, sizeof(picked)))
            {
                if (AddPackFromPickedDir(picked, rel, sizeof(rel), err, sizeof(err)))
                {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "Added pack '%s'.", rel);
                    SetToast(msg, 0);
                }
                else
                {
                    SetToast(err[0] ? err : "Invalid pack folder.", 1);
                }
            }
            return 1;
        }
        if (PtInRect(x, y, g_ui.r_pack_ref))
        {
            ScanBasesAndPacks();
            InvalidateLinuxMapsCache();
            SetToast("Refreshed mod and pack lists.", 0);
            return 1;
        }
    }

    /* Numeric feature controls */
    if (g_ui.r_feat_val.w > 0 && PtInRect(x, y, g_ui.r_feat_val)) { g_ui.active_edit = EDIT_FEAT_VAL; return 1; }
    if (g_ui.r_feat_set.w > 0 && PtInRect(x, y, g_ui.r_feat_set) && g_ui.feat_sel >= 0 && g_ui.feat_sel < g_ui.filtered_count)
    {
        int fi = g_ui.filtered[g_ui.feat_sel];
        KP_ProfileSetFloat(&g_prof, fi, (float)atof(g_ui.feat_val_buf));
        KP_ProfileNormalize(&g_prof);
        KP_ProfileGetValue(&g_prof, fi, g_ui.feat_val_buf, sizeof(g_ui.feat_val_buf));
        g_prof_dirty = 1;
        return 1;
    }
    if (g_ui.r_feat_reset.w > 0 && PtInRect(x, y, g_ui.r_feat_reset) && g_ui.feat_sel >= 0 && g_ui.feat_sel < g_ui.filtered_count)
    {
        int fi = g_ui.filtered[g_ui.feat_sel];
        KP_ProfileResetFeature(&g_prof, fi);
        KP_ProfileNormalize(&g_prof);
        KP_ProfileGetValue(&g_prof, fi, g_ui.feat_val_buf, sizeof(g_ui.feat_val_buf));
        g_prof_dirty = 1;
        return 1;
    }

    /* Launch options edits */
    if (PtInRect(x, y, g_ui.r_map))   { g_ui.active_edit = EDIT_MAP; return 1; }
    if (PtInRect(x, y, g_ui.r_maxc))  { g_ui.active_edit = EDIT_MAXCLIENTS; return 1; }
    if (PtInRect(x, y, g_ui.r_port))  { g_ui.active_edit = EDIT_PORT; return 1; }
    if (PtInRect(x, y, g_ui.r_extra)) { g_ui.active_edit = EDIT_EXTRA; return 1; }

    /* Footer controls */
    if (PtInRect(x, y, g_ui.r_close_chk))
    {
        g_close_after_launch = !g_close_after_launch;
        SaveLauncherIni();
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_load_btn))
    {
        char picked[PATH_MAX], start_dir[PATH_MAX];
        GetProfileRootDir(start_dir, sizeof(start_dir));
        if (PickFileDialog("Load KPX Profile", 0, start_dir, picked, sizeof(picked)))
        {
            if (LoadProfileWithRecoveryPosix(&g_prof, picked))
            {
                KP_ProfileNormalize(&g_prof);
                SyncEditsFromProfile();
                ScanBasesAndPacks();
                RebuildFilteredFeatures();
                g_prof_dirty = 1;
                SetToast("Loaded profile.", 0);
            }
            else
                SetToast("Failed to load profile.", 1);
        }
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_save_btn))
    {
        char picked[PATH_MAX], start_dir[PATH_MAX];
        SyncProfileFromEdits();
        SyncPacksToProfile();
        ResolveEffectiveWriteDirLinux(start_dir, sizeof(start_dir), 1);
        if (PickFileDialog("Save KPX Profile", 1, start_dir, picked, sizeof(picked)))
        {
            if (SaveProfileAtomicPosix(&g_prof, picked))
                SetToast("Saved profile.", 0);
            else
                SetToast("Failed to save profile.", 1);
        }
        return 1;
    }
    if (PtInRect(x, y, g_ui.r_launch_btn))
    {
        char err[256];
        SyncProfileFromEdits();
        if (LaunchGame(0, err, sizeof(err)))
        {
            SetToast("Launched KPX!", 0);
            if (g_close_after_launch)
                *should_quit = 1;
        }
        else
            SetToast(err, 1);
        return 1;
    }

    return 0;
}

static void OnGuiClose (void)
{
    if (g_prof_dirty)
    {
        SyncProfileFromEdits();
        SyncPacksToProfile();
        SaveLauncherStateProfile();
    }
    SaveLauncherIni();
}

static int ReloadActiveProfileIfChanged (void)
{
    char best_path[PATH_MAX];
    time_t sec = 0;
    long nsec = 0;

    if (g_prof_dirty)
        return 0;
    if (!FindNewestActiveProfile(best_path, sizeof(best_path), &sec, &nsec))
        return 0;
    if (g_have_active_prof_mtime && !MtimeIsNewer(sec, nsec, g_active_prof_mtime_sec, g_active_prof_mtime_nsec))
        return 0;

    if (LoadProfileWithRecoveryPosix(&g_prof, best_path))
    {
        if (!g_prof.gamedir[0])
            CopyStr(g_prof.gamedir, "main", sizeof(g_prof.gamedir));
        KP_ProfileNormalize(&g_prof);
        g_active_prof_mtime_sec = sec;
        g_active_prof_mtime_nsec = nsec;
        g_have_active_prof_mtime = 1;
        g_prof_dirty = 0;
        ScanBasesAndPacks();
        SyncEditsFromProfile();
        RebuildFilteredFeatures();
        return 1;
    }
    return 0;
}

static int RunGuiLoop (void)
{
    Display *dpy = XOpenDisplay(NULL);
    int screen;
    Window win;
    Atom wm_delete;
    GC gc;
    canvas_t canvas;
    int running = 1, need_redraw = 1;
    int xfd;

    if (!dpy)
    {
        fprintf(stderr, "kpx_launcher: cannot open X11 display (DISPLAY=%s). Use --help for CLI options.\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        return 1;
    }

    InitCairo();
    if (!g_cairo.ok)
        fprintf(stderr, "kpx_launcher: notice: libcairo.so.2 not found; using built-in bitmap font fallback\n");
    memset(&canvas, 0, sizeof(canvas));
    g_ui.w = 1020;
    g_ui.h = 710;

    screen = DefaultScreen(dpy);
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, screen), 60, 40, (unsigned)g_ui.w, (unsigned)g_ui.h, 0,
                              0x131615, 0x131615);
    {
        char title[128];
        XSizeHints hints;
        snprintf(title, sizeof(title), "KPX Launcher v%s (Linux)", KPX_VERSION_STR);
        XStoreName(dpy, win, title);
        memset(&hints, 0, sizeof(hints));
        hints.flags = PMinSize;
        hints.min_width = 840;
        hints.min_height = 580;
        XSetWMNormalHints(dpy, win, &hints);
    }

    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XSelectInput(dpy, win, ExposureMask | StructureNotifyMask | FocusChangeMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    gc = XCreateGC(dpy, win, 0, NULL);
    XMapWindow(dpy, win);
    XFlush(dpy);

    InitWakePipe();
    CanvasResize(&canvas, g_ui.w, g_ui.h);
    if (g_auto_update)
        StartUpdateAction(0);

    xfd = ConnectionNumber(dpy);
    while (running)
    {
        pthread_mutex_lock(&g_upd_mu);
        if (g_upd_dirty) { g_upd_dirty = 0; need_redraw = 1; }
        pthread_mutex_unlock(&g_upd_mu);

        if (PollAsyncMapsReady())
            need_redraw = 1;

        if (need_redraw)
        {
            XImage *img;
            RenderUI(&canvas);
            img = XCreateImage(dpy, DefaultVisual(dpy, screen), (unsigned)DefaultDepth(dpy, screen),
                               ZPixmap, 0, (char *)canvas.pixels, (unsigned)canvas.w, (unsigned)canvas.h, 32, canvas.w * 4);
            if (img)
            {
                XPutImage(dpy, win, gc, img, 0, 0, 0, 0, (unsigned)canvas.w, (unsigned)canvas.h);
                img->data = NULL;
                XDestroyImage(img);
            }
            XFlush(dpy);
            need_redraw = 0;
        }

        if (!XPending(dpy))
        {
            fd_set rfds;
            struct timeval tv = { 0, 100000 };
            int wfd;
            int maxfd = xfd;

            pthread_mutex_lock(&g_wake_mu);
            wfd = g_wake_pipe[0];
            pthread_mutex_unlock(&g_wake_mu);

            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            if (wfd >= 0)
            {
                FD_SET(wfd, &rfds);
                if (wfd > maxfd)
                    maxfd = wfd;
            }
            if (select(maxfd + 1, &rfds, NULL, NULL, &tv) > 0 && wfd >= 0 && FD_ISSET(wfd, &rfds))
                DrainWakePipe();
            continue;
        }

        while (XPending(dpy))
        {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_delete)
            {
                running = 0;
            }
            else if (ev.type == Expose)
            {
                need_redraw = 1;
            }
            else if (ev.type == FocusIn)
            {
                if (ReloadActiveProfileIfChanged())
                    need_redraw = 1;
            }
            else if (ev.type == ConfigureNotify)
            {
                if (ev.xconfigure.width != g_ui.w || ev.xconfigure.height != g_ui.h)
                {
                    g_ui.w = ev.xconfigure.width;
                    g_ui.h = ev.xconfigure.height;
                    CanvasResize(&canvas, g_ui.w, g_ui.h);
                    need_redraw = 1;
                }
            }
            else if (ev.type == MotionNotify)
            {
                g_ui.mx = ev.xmotion.x;
                g_ui.my = ev.xmotion.y;
                if (g_ui.drag_sb && g_ui.r_sb_track.h > g_ui.r_sb_thumb.h)
                {
                    int total_rows = (g_ui.active_tab == 0) ? g_ui.filtered_count :
                                     ((g_ui.active_tab == 1) ? g_pack_count : g_maps.view_count);
                    int vis_rows = (g_ui.r_list_area.h - 27) / 26;
                    int max_sc = total_rows > vis_rows ? (total_rows - vis_rows) : 0;
                    int rel_y = g_ui.my - g_ui.drag_sb_ofs - g_ui.r_sb_track.y;
                    int span = g_ui.r_sb_track.h - g_ui.r_sb_thumb.h;
                    int sc = span > 0 ? (rel_y * max_sc / span) : 0;
                    if (sc < 0) sc = 0;
                    if (sc > max_sc) sc = max_sc;
                    if (g_ui.active_tab == 0) g_ui.feat_scroll = sc;
                    else if (g_ui.active_tab == 1) g_ui.pack_scroll = sc;
                    else g_ui.map_scroll = sc;
                }
                need_redraw = 1;
            }
            else if (ev.type == ButtonRelease)
            {
                if (ev.xbutton.button == 1 && g_ui.drag_sb)
                {
                    g_ui.drag_sb = 0;
                    need_redraw = 1;
                }
            }
            else if (ev.type == ButtonPress)
            {
                g_ui.mx = ev.xbutton.x;
                g_ui.my = ev.xbutton.y;
                if (ev.xbutton.button == 4 || ev.xbutton.button == 5)
                {
                    int delta = (ev.xbutton.button == 4) ? -3 : 3;
                    if (g_ui.open_dd != DD_NONE)
                    {
                        int max_s = GetDropdownCount(g_ui.open_dd) - 8;
                        if (max_s < 0) max_s = 0;
                        g_ui.dd_scroll += (delta < 0 ? -1 : 1);
                        if (g_ui.dd_scroll < 0) g_ui.dd_scroll = 0;
                        if (g_ui.dd_scroll > max_s) g_ui.dd_scroll = max_s;
                    }
                    else if (g_ui.active_tab == 0)
                        g_ui.feat_scroll += delta;
                    else if (g_ui.active_tab == 1)
                        g_ui.pack_scroll += delta;
                    else
                        g_ui.map_scroll += delta;
                    need_redraw = 1;
                }
                else if (ev.xbutton.button == 1)
                {
                    int quit = 0;
                    HandleClick(ev.xbutton.x, ev.xbutton.y, &quit);
                    if (quit) running = 0;
                    need_redraw = 1;
                }
            }
            else if (ev.type == KeyPress)
            {
                KeySym ks;
                char kbuf[16];
                int kn = XLookupString(&ev.xkey, kbuf, sizeof(kbuf) - 1, &ks, NULL);
                kbuf[kn] = '\0';
                if (ks == XK_Escape)
                {
                    if (g_ui.show_about) g_ui.show_about = 0;
                    else if (g_ui.open_dd != DD_NONE) g_ui.open_dd = DD_NONE;
                    else g_ui.active_edit = EDIT_NONE;
                    need_redraw = 1;
                }
                else if (g_ui.show_about && (ks == XK_Return || ks == XK_KP_Enter))
                {
                    g_ui.show_about = 0;
                    need_redraw = 1;
                }
                else if (g_ui.active_edit != EDIT_NONE)
                {
                    size_t cap = 0;
                    char *eb = GetActiveEditBuf(&cap);
                    if (eb && cap > 1)
                    {
                        size_t len = strlen(eb);
                        if (ks == XK_BackSpace && len > 0)
                        {
                            eb[len - 1] = '\0';
                        }
                        else if (ks == XK_Return || ks == XK_KP_Enter)
                        {
                            if (g_ui.active_edit == EDIT_GAMEDIR)
                            {
                                StripTrailingSlashes(g_game_root);
                                SaveLauncherIni();
                                LoadStartupProfile();
                                ScanBasesAndPacks();
                                SyncEditsFromProfile();
                                RebuildFilteredFeatures();
                                InvalidateLinuxMapsCache();
                                if (g_ui.active_tab == 2)
                                    StartAsyncMapsScanLinux();
                            }
                            else if (g_ui.active_edit == EDIT_RUNNER_CUSTOM)
                                SaveLauncherIni();
                            else if (g_ui.active_edit == EDIT_FEAT_VAL && g_ui.feat_sel >= 0 && g_ui.feat_sel < g_ui.filtered_count)
                            {
                                int fi = g_ui.filtered[g_ui.feat_sel];
                                KP_ProfileSetFloat(&g_prof, fi, (float)atof(g_ui.feat_val_buf));
                                KP_ProfileNormalize(&g_prof);
                                KP_ProfileGetValue(&g_prof, fi, g_ui.feat_val_buf, sizeof(g_ui.feat_val_buf));
                                g_prof_dirty = 1;
                            }
                            else
                            {
                                SyncProfileFromEdits();
                                g_prof_dirty = 1;
                            }
                            g_ui.active_edit = EDIT_NONE;
                        }
                        else if ((ev.xkey.state & ControlMask) && (ks == XK_u || ks == XK_U))
                        {
                            eb[0] = '\0';
                        }
                        else if (kn == 1 && (unsigned char)kbuf[0] >= 32 && (unsigned char)kbuf[0] < 127 && len + 1 < cap)
                        {
                            eb[len] = kbuf[0];
                            eb[len + 1] = '\0';
                        }

                        if (g_ui.active_edit == EDIT_SEARCH)
                        {
                            g_ui.feat_scroll = 0;
                            RebuildFilteredFeatures();
                        }
                        else if (g_ui.active_edit == EDIT_MAP_SEARCH)
                        {
                            g_ui.map_scroll = 0;
                            RefreshLinuxMapView();
                        }
                        else if (g_ui.active_edit == EDIT_MAP || g_ui.active_edit == EDIT_MAXCLIENTS
                                 || g_ui.active_edit == EDIT_PORT || g_ui.active_edit == EDIT_EXTRA)
                        {
                            SyncProfileFromEdits();
                            g_prof_dirty = 1;
                        }
                        need_redraw = 1;
                    }
                }
                else if (g_ui.active_tab == 2 && !g_maps_scanning && (ks == XK_Return || ks == XK_KP_Enter) && g_ui.map_sel >= 0 && g_ui.map_sel < g_maps.view_count)
                {
                    ApplySelectedLinuxMap(g_ui.map_sel);
                    need_redraw = 1;
                }
            }
        }
    }

    ShutdownAsyncMapsLinux(1500);
    CloseWakePipe();
    OnGuiClose();
    CanvasDestroy(&canvas);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}

/* -------------------------------------------------------------------------
 * CLI Entry Point
 * ------------------------------------------------------------------------- */
static void PrintUsage (void)
{
    printf("KPX (Kingpin Extended) Linux Launcher v%s\n"
           "Usage: kpx_launcher [options]\n"
           "  (no args)              Open native X11 GUI launcher\n"
           "  --version              Print KPX version and feature count\n"
           "  --list-runners         List detected Steam Proton / Wine runners\n"
           "  --list-packs           List discovered mod/asset packs and override order\n"
           "  --add-pack <dir>       Add a mod/asset pack folder inside Kingpin root and save\n"
           "  --gamedir <path>       Set Kingpin install directory\n"
           "  --runner <cmd|auto>    Set Wine/Proton runner command\n"
           "  --preset <name>        Select preset: vanilla | patched | full\n"
           "  --launch               Launch KPX directly via Wine/Proton\n"
           "  --dry-run              Print resolved launch command without executing\n"
           "  --manifest-url <url>   Override update manifest URL\n"
           "  --check-update         Check manifest for Linux updates\n"
           "  --apply-update         Download, SHA-256 verify, and apply Linux update\n"
           "  --tab <0|1|2>          Initial tab for --dump-screenshot (0=Features,1=Packs,2=Maps)\n"
           "  --dump-screenshot <f>  Render GUI to a PPM image file and exit\n"
           "  --help                 Show this help\n",
           KPX_VERSION_STR);
}

int main (int argc, char **argv)
{
    int i;
    int do_launch = 0, dry_run = 0, do_list_runners = 0, do_list_packs = 0;
    int do_check_upd = 0, do_apply_upd = 0, do_test_close_save = 0, do_test_async_maps = 0;
    int init_tab = 0;
    const char *dump_ppm = NULL;
    const char *add_pack_dir = NULL;
    const char *opt_gamedir = NULL;
    const char *opt_runner = NULL;
    const char *opt_preset = NULL;

    /* Fast path: --version and --help exit immediately before any disk scan or X11 init (< 50 ms). */
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0)
        {
            PrintUsage();
            return 0;
        }
        if (strcmp(argv[i], "--version") == 0)
        {
            printf("KPX v%s (Linux launcher, %d features)\n", KPX_VERSION_STR, KP_FeatureCount());
            return 0;
        }
    }

    /* Parse remaining CLI options before expensive filesystem/runner scans. */
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--list-runners") == 0)
            do_list_runners = 1;
        else if (strcmp(argv[i], "--list-packs") == 0)
            do_list_packs = 1;
        else if (strcmp(argv[i], "--add-pack") == 0 && i + 1 < argc)
            add_pack_dir = argv[++i];
        else if (strcmp(argv[i], "--gamedir") == 0 && i + 1 < argc)
            opt_gamedir = argv[++i];
        else if (strcmp(argv[i], "--runner") == 0 && i + 1 < argc)
            opt_runner = argv[++i];
        else if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc)
            opt_preset = argv[++i];
        else if (strcmp(argv[i], "--manifest-url") == 0 && i + 1 < argc)
            CopyStr(g_manifest_url, argv[++i], sizeof(g_manifest_url));
        else if (strcmp(argv[i], "--launch") == 0)
            do_launch = 1;
        else if (strcmp(argv[i], "--dry-run") == 0)
        {
            do_launch = 1;
            dry_run = 1;
        }
        else if (strcmp(argv[i], "--check-update") == 0)
            do_check_upd = 1;
        else if (strcmp(argv[i], "--apply-update") == 0)
            do_apply_upd = 1;
        else if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc)
        {
            init_tab = atoi(argv[++i]);
            if (init_tab < 0 || init_tab > 2) init_tab = 0;
        }
        else if (strcmp(argv[i], "--dump-screenshot") == 0 && i + 1 < argc)
            dump_ppm = argv[++i];
        else if (strcmp(argv[i], "--test-close-save") == 0)
            do_test_close_save = 1;
        else if (strcmp(argv[i], "--test-async-maps") == 0)
            do_test_async_maps = 1;
    }

    GetLauncherDir();
    {
        char crash_dir[PATH_MAX], xdg_dir[PATH_MAX];
        if (IsDirWritableLinux(g_launcher_dir))
            snprintf(crash_dir, sizeof(crash_dir), "%s/kpx_crash", g_launcher_dir);
        else if (GetXdgKpxDataDir(xdg_dir, sizeof(xdg_dir)))
        {
            EnsureDirTree(xdg_dir);
            snprintf(crash_dir, sizeof(crash_dir), "%s/kpx_crash", xdg_dir);
        }
        else
            snprintf(crash_dir, sizeof(crash_dir), "/tmp/kpx_crash_%lu", (unsigned long)getuid());
        Sys_InstallLinuxCrashHandler(crash_dir, "kpx-launcher", NULL);
        Sys_LinuxCrashLog("kpx_launcher startup");
    }

    if (do_list_runners)
    {
        DiscoverRunners();
        for (i = 0; i < g_runner_count; i++)
            printf("[%d] %s (%s)\n", i, g_runners[i].label, g_runners[i].path);
        return 0;
    }

    if (do_check_upd || do_apply_upd)
    {
        kpx_linux_manifest_t man;
        char err[256];
        if (!FetchLinuxManifest(g_manifest_url, &man, err, sizeof(err)))
        {
            fprintf(stderr, "ERROR: %s\n", err);
            return 1;
        }
        printf("CURRENT=%s REMOTE=%s NEWER=%d URL=%s SHA256=%s BYTES=%llu\n",
               KPX_VERSION_STR, man.version,
               KPX_CompareSemVer(KPX_VERSION_STR, man.version) < 0 ? 1 : 0,
               man.url, man.sha256, (unsigned long long)man.bytes);
        if (do_apply_upd)
        {
            if (!ApplyLinuxUpdate(&man, err, sizeof(err)))
            {
                fprintf(stderr, "ERROR: %s\n", err);
                return 1;
            }
            printf("APPLIED=%s\n", man.version);
        }
        return 0;
    }

    DiscoverRunners();
    DetectInitialGameRoot();
    if (opt_gamedir && opt_gamedir[0])
    {
        CopyStr(g_game_root, opt_gamedir, sizeof(g_game_root));
        StripTrailingSlashes(g_game_root);
    }
    if (opt_runner && opt_runner[0])
    {
        if (strcasecmp(opt_runner, "auto") == 0)
            g_runner_idx = 0;
        else
        {
            g_runner_idx = g_runner_count - 1;
            CopyStr(g_custom_runner, opt_runner, sizeof(g_custom_runner));
        }
    }
    {
        char log_line[256];
        snprintf(log_line, sizeof(log_line), "game_root=%s", g_game_root);
        Sys_LinuxCrashLog(log_line);
    }
    LoadStartupProfile();
    ScanBasesAndPacks();
    SyncEditsFromProfile();
    RebuildFilteredFeatures();

    if (opt_preset && opt_preset[0])
    {
        if (strcasecmp(opt_preset, "vanilla") == 0) ApplyDropdownSelection(DD_PRESET, KP_PRESET_VANILLA);
        else if (strcasecmp(opt_preset, "patched") == 0) ApplyDropdownSelection(DD_PRESET, KP_PRESET_MODERN_ONLINE);
        else if (strcasecmp(opt_preset, "full") == 0) ApplyDropdownSelection(DD_PRESET, KP_PRESET_EXT_FULL);
        SyncEditsFromProfile();
    }

    if (add_pack_dir)
    {
        char rel[64], err[256];
        if (!AddPackFromPickedDir(add_pack_dir, rel, sizeof(rel), err, sizeof(err)))
        {
            fprintf(stderr, "ERROR: %s\n", err);
            return 1;
        }
        if (!SaveLauncherStateProfile())
        {
            fprintf(stderr, "ERROR: Failed saving active profile after adding pack '%s'\n", rel);
            return 1;
        }
        printf("ADDED_PACK=%s\n", rel);
        return 0;
    }

    if (do_list_packs)
    {
        printf("HINT=%s\n", KPX_PACK_PRECEDENCE_HINT);
        for (i = 0; i < g_pack_count; i++)
            printf("%d\t%s\t%s\n", g_packs[i].enabled ? 1 : 0, g_packs[i].rel, g_packs[i].type);
        return 0;
    }

    if (do_test_close_save)
    {
        g_prof_dirty = 1;
        OnGuiClose();
        return 0;
    }

    if (do_test_async_maps)
    {
        canvas_t c;
        long long t0, switch_ms;
        unsigned int target_gen;
        int wake_ok = 0, gen_cancel_ok = 0, shutdown_ok = 0;
        long long deadline;

        InitWakePipe();
        InitCairo();
        memset(&c, 0, sizeof(c));
        g_ui.w = 1020;
        g_ui.h = 710;
        g_ui.active_tab = 2;
        CanvasResize(&c, g_ui.w, g_ui.h);

        /* 1. Measure non-blocking Maps tab switch latency and render placeholder state. */
        t0 = NowMonotonicMs();
        StartAsyncMapsScanLinux();
        switch_ms = NowMonotonicMs() - t0;
        RenderUI(&c);

        /* 2. Immediately supersede gen 1 with gen 2 to verify cooperative cancellation + generation guard. */
        StartAsyncMapsScanLinux();
        pthread_mutex_lock(&g_maps_mu);
        target_gen = g_maps_scan_gen;
        pthread_mutex_unlock(&g_maps_mu);

        /* 3. Wait via wake-pipe select() until latest generation finishes, wakes pipe, and commits. */
        deadline = NowMonotonicMs() + 5000;
        {
            int committed = 0;
            while (NowMonotonicMs() < deadline && (!committed || !wake_ok))
            {
                fd_set rfds;
                struct timeval tv = { 0, 100000 };
                int wfd;
                if (!committed && PollAsyncMapsReady())
                    committed = 1;
                if (!wake_ok && DrainWakePipe())
                    wake_ok = 1;
                if (committed && wake_ok)
                    break;
                pthread_mutex_lock(&g_wake_mu);
                wfd = g_wake_pipe[0];
                pthread_mutex_unlock(&g_wake_mu);
                if (wfd >= 0)
                {
                    FD_ZERO(&rfds);
                    FD_SET(wfd, &rfds);
                    if (select(wfd + 1, &rfds, NULL, NULL, &tv) > 0 && FD_ISSET(wfd, &rfds))
                    {
                        if (DrainWakePipe())
                            wake_ok = 1;
                    }
                }
                else
                {
                    WaitAsyncMapsLinux(100);
                }
                if (!committed && PollAsyncMapsReady())
                    committed = 1;
            }
        }

        gen_cancel_ok = (g_maps_scanned && !g_maps_scanning && g_maps_committed_gen == target_gen && target_gen >= 2) ? 1 : 0;
        RenderUI(&c);

        printf("ASYNC_SWITCH_MS=%lld\n", switch_ms);
        printf("ASYNC_GEN_CANCEL_OK=%d\n", gen_cancel_ok);
        printf("ASYNC_WAKE_PIPE_OK=%d\n", wake_ok);
        printf("ASYNC_MAPS_COUNT=%d\n", g_maps.count);
        printf("ASYNC_VIEW_COUNT=%d\n", g_maps.view_count);
        printf("ASYNC_FIRST_MAP=%s\n", (g_maps.view_count > 0) ? g_maps.items[g_maps.view[0]].bsp : "");
        printf("ASYNC_LAST_MAP=%s\n", (g_maps.view_count > 0) ? g_maps.items[g_maps.view[g_maps.view_count - 1]].bsp : "");

        /* 4. Start another scan and immediately shut down to verify clean cancellation & teardown. */
        StartAsyncMapsScanLinux();
        shutdown_ok = ShutdownAsyncMapsLinux(2000);
        printf("ASYNC_SHUTDOWN_OK=%d\n", shutdown_ok);

        CanvasDestroy(&c);
        CloseWakePipe();
        return (gen_cancel_ok && wake_ok && shutdown_ok) ? 0 : 1;
    }

    if (dump_ppm)
    {
        canvas_t c;
        int ok_dump;
        memset(&c, 0, sizeof(c));
        InitCairo();
        g_ui.w = 1020;
        g_ui.h = 710;
        g_ui.active_tab = init_tab;
        if (init_tab == 2 && !g_maps_scanned)
        {
            StartAsyncMapsScanLinux();
            WaitAsyncMapsLinux(5000);
            PollAsyncMapsReady();
        }
        CanvasResize(&c, g_ui.w, g_ui.h);
        RenderUI(&c);
        ok_dump = DumpCanvasPPM(&c, dump_ppm);
        if (init_tab == 2)
            ShutdownAsyncMapsLinux(1500);
        CanvasDestroy(&c);
        if (!ok_dump)
        {
            fprintf(stderr, "Failed writing %s\n", dump_ppm);
            return 1;
        }
        return 0;
    }

    if (do_launch)
    {
        char err[256];
        if (!LaunchGame(dry_run, err, sizeof(err)))
        {
            fprintf(stderr, "ERROR: %s\n", err);
            return 1;
        }
        return 0;
    }

    return RunGuiLoop();
}
